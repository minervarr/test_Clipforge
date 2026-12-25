#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#include "sha256.hh"
#include "watcher.hh"

using namespace cf;
namespace fs = std::filesystem;

static std::string tmp(const char* n) { std::string d = std::string(CF_TEST_TMP) + "/" + n; fs::remove_all(d); fs::create_directories(d); return d; }
static Pcm tone(int rate, int bits, double sec) {
    Pcm p; p.rate = rate; p.channels = 1; p.bits = bits; p.frames = (int64_t)(rate * sec);
    for (int64_t i = 0; i < p.frames; ++i) p.samples.push_back((int32_t)std::lrint(0.3 * (double)((1LL << (bits - 1)) - 1) * std::sin(2 * M_PI * 440.0 * (double)i / rate)));
    return p;
}
static void put32(std::ofstream& f, uint32_t v) { f.write((const char*)&v, 4); }
static void put16(std::ofstream& f, uint16_t v) { f.write((const char*)&v, 2); }
static void writeWav(const std::string& path, const Pcm& p, int tag = 1) {   // tag 3 = float, for the refusal test
    std::ofstream f(path, std::ios::binary);
    const int bytes = tag == 3 ? 4 : (p.bits + 7) / 8;
    uint32_t dlen = (uint32_t)(p.samples.size() * (size_t)bytes);
    f.write("RIFF", 4); put32(f, 36 + dlen); f.write("WAVEfmt ", 8); put32(f, 16); put16(f, (uint16_t)tag); put16(f, (uint16_t)p.channels);
    put32(f, (uint32_t)p.rate); put32(f, (uint32_t)(p.rate * p.channels * bytes)); put16(f, (uint16_t)(p.channels * bytes)); put16(f, (uint16_t)(bytes * 8));
    f.write("data", 4); put32(f, dlen);
    for (int32_t s : p.samples) { if (tag == 3) { float x = (float)s / 8388608.f; f.write((const char*)&x, 4); } else f.write((const char*)&s, (size_t)bytes); }
}
static void age(const std::string& path) { fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::seconds(10)); }

int main() {
    std::string err; auto lib = Library::open(tmp("watch"), CF_DATA_DIR, &err); assert(lib);
    Bundle b = loadBundle(readBundle(std::string(CF_DATA_DIR) + "/templates/clock-es24"));
    ImportOptions io; io.performerNames = {{"lead", "Ana"}}; io.installed = lib->installed({"builtin"});
    assert(importTemplate(*lib->store, lib->root, b, io).ok);
    const std::string W = lib->root + "/watch";

    // name matching, with a long id that starts with a shorter one
    {
        NameMatch m = matchFileName(*lib, "clock-es24_Ana_phrase_cuarenta_y_cinco_minutos__take03.wav");
        assert(m.ok && m.clipId == "cuarenta_y_cinco_minutos" && m.performerId == "Ana" && m.takeInName == 3);
        m = matchFileName(*lib, "clock-es24_Ana_word_cuarenta__take01.flac");
        assert(m.ok && m.clipId == "cuarenta");
        assert(!matchFileName(*lib, "clock-es24_Ana_phrase_cuarenta__take01.wav").ok);   // wrong category for that clip
        assert(!matchFileName(*lib, "clock-es24_Nobody_word_cero__take01.wav").ok);
        assert(!matchFileName(*lib, "garbage.wav").ok);
    }
    // import: a WAV kept as a WAV, a FLAC, and files that must be left alone
    Pcm t24 = tone(48000, 24, 0.8);
    writeWav(W + "/clock-es24_Ana_connector_son_las__take07.wav", t24);
    std::string wavHash = sha256File(W + "/clock-es24_Ana_connector_son_las__take07.wav");
    assert(writeFlac(W + "/clock-es24_Ana_word_horas__take01.flac", tone(48000, 24, 0.5)));
    writeWav(W + "/garbage.wav", t24);
    writeWav(W + "/clock-es24_Ana_word_cero__take01.wav", t24, 3);   // float
    { std::ofstream(W + "/notes.txt") << "hello"; }
    for (auto& e : fs::directory_iterator(W)) age(e.path().string());

    Watcher w(*lib);
    auto ev = w.scanOnce();
    int imported = 0; for (auto& e : ev) imported += e.imported;
    assert(imported == 2);
    auto takes = lib->store->takes("clock-es24");
    assert(takes.size() == 2);
    auto son = lib->store->takes("clock-es24", "son_las"); assert(son.size() == 1 && son[0].takeNo == 1 && son[0].engineId == "import");
    auto files = lib->store->takeFiles(son[0].id); assert(files.size() == 1);
    assert(files[0].path.size() > 4 && files[0].path.substr(files[0].path.size() - 4) == ".wav");   // kept as it came
    assert(files[0].path.find("son_las__take01.wav") != std::string::npos);                       // numbered by the library, not by the name
    assert(sha256File(files[0].path) == wavHash);                                                   // the master is the very same bytes
    assert(files[0].lostBytes == -1 && files[0].bitDepth == 24 && files[0].channels == 1);
    assert(!fs::exists(W + "/clock-es24_Ana_connector_son_las__take07.wav"));
    assert(lib->store->take(son[0].id)->notes.find("imported from") != std::string::npos);
    // an import never claims bit-exactness: loss is unknown
    bool unk = false; for (auto& [r, s, m] : lib->store->findings(son[0].id)) unk |= r == "loss.unknown"; assert(unk);

    // the leftovers are still there, each reported once with a reason
    assert(fs::exists(W + "/garbage.wav") && fs::exists(W + "/notes.txt") && fs::exists(W + "/clock-es24_Ana_word_cero__take01.wav"));
    bool sawFloat = false, sawName = false;
    for (auto& e : ev) { sawFloat |= e.message.find("float WAV") != std::string::npos; sawName |= e.message.find("matches no production") != std::string::npos; }
    assert(sawFloat && sawName);
    assert(w.scanOnce().empty());   // nothing new, nothing repeated

    // live: a file moved into the folder is imported through inotify
    std::atomic<bool> stop{false}; std::atomic<int> got{0}; std::string msg;
    std::thread th([&] { w.run(stop, [&](const WatchEvent& e) { if (e.imported) { msg = e.message; got++; } }); });
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::string staging = lib->root + "/incoming.flac";
    assert(writeFlac(staging, tone(96000, 24, 0.5)));
    fs::rename(staging, W + "/clock-es24_Ana_word_y__take02.flac");
    for (int i = 0; i < 60 && !got; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    stop = true; th.join();
    assert(got == 1 && msg.find("clock-es24/y take") != std::string::npos);
    assert(lib->store->takes("clock-es24", "y").size() == 1);
    // 96 kHz is accepted by the voice profile but 48 kHz is preferred: it is a warning, not a rejection
    auto yf = lib->store->findings(lib->store->takes("clock-es24", "y")[0].id);
    bool pref = false; for (auto& [r, s, m] : yf) pref |= r == "format.sample_rate" && s == "warn"; assert(pref);
    std::puts("watch_test: all passed");
    return 0;
}
