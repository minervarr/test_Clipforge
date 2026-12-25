#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include "align.hh"
#include "align_take.hh"
#include "process_engine.hh"
#include "recording.hh"
#include "sha256.hh"

using namespace cf;
namespace fs = std::filesystem;

// A band-limited "room": a few dozen unrelated tones. Evaluated at any real time, so a fractional delay or a
// slightly fast clock is exact rather than approximated.
struct Room {
    std::vector<double> f, a, ph;
    explicit Room(unsigned seed = 7, int n = 70) {
        std::mt19937 g(seed); std::uniform_real_distribution<double> uf(80, 9000), ua(0.2, 1.0), up(0, 6.2831853);
        for (int i = 0; i < n; ++i) { f.push_back(uf(g)); a.push_back(ua(g)); ph.push_back(up(g)); }
    }
    double at(double t) const { double s = 0; for (size_t i = 0; i < f.size(); ++i) s += a[i] * std::sin(2 * M_PI * f[i] * t + ph[i]); return s / (double)f.size() * 4.0; }
};
// A device that began recording `startSec` into the room, with a clock `ppm` fast, plus its own noise.
static Pcm device(const Room& r, int rate, double sec, double startSec, double ppm, double gain, unsigned seed) {
    Pcm p; p.rate = rate; p.channels = 1; p.bits = 24; p.frames = (int64_t)(sec * rate);
    std::mt19937 g(seed); std::normal_distribution<double> nd(0, 0.002);
    for (int64_t m = 0; m < p.frames; ++m) {
        double t = startSec + (double)m / (rate * (1.0 + ppm * 1e-6));
        double v = gain * r.at(t) + nd(g);
        p.samples.push_back((int32_t)std::lrint(std::max(-0.99, std::min(0.99, v)) * 8388607.0));
    }
    return p;
}
static std::string tmp(const char* n) { std::string d = std::string(CF_TEST_TMP) + "/" + n; fs::remove_all(d); fs::create_directories(d); return d; }

int main() {
    Room room;
    const int R = 48000;

    // 1. Known whole-sample offset. The stamps are wrong by 1.7 ms; correlation must find the truth.
    {
        const double D = 1234;
        Pcm A = device(room, R, 6, 0, 0, 1.0, 1), B = device(room, R, 6, D / R, 0, 0.7, 2);
        AlignReport rep = alignTracks({{"A", &A, 1000000000LL}, {"B", &B, 1000000000LL + (int64_t)(D / R * 1e9) + 1700000}});
        assert(rep.ok && rep.reference == "A");
        const auto& b = rep.devices[1];
        assert(b.method == "xcorr" && b.offsetSamples == 1234 && std::fabs(b.offsetFraction) < 0.05 && b.confidence > 0.5);
        assert(!b.driftMeasured && rep.devices[0].reference && rep.devices[0].offsetSamples == 0);
        assert(b.residualSamples < 0.1);   // one window, no drift claimed: only the rounding left
    }
    // 2. Sub-sample offset: the integer shift rounds, the fraction is reported.
    {
        const double D = 1234.4;
        Pcm A = device(room, R, 6, 0, 0, 1.0, 3), B = device(room, R, 6, D / R, 0, 1.0, 4);
        AlignReport rep = alignTracks({{"A", &A, 0}, {"B", &B, (int64_t)(D / R * 1e9)}});
        const auto& b = rep.devices[1];
        assert(b.offsetSamples == 1234 && std::fabs(b.offsetFraction - 0.4) < 0.15);
    }
    // 3. Stamps unknown: the search is around zero and still finds the offset.
    {
        Pcm A = device(room, R, 6, 0, 0, 1.0, 5), B = device(room, R, 6, 700.0 / R, 0, 1.0, 6);
        AlignReport rep = alignTracks({{"A", &A, -1}, {"B", &B, -1}});
        assert(rep.devices[1].offsetSamples == 700 && rep.devices[1].note.find("no start stamps") != std::string::npos);
    }
    // 4. Drift: B's clock runs 40 ppm fast over a 20 s take. Measured within 2 ppm.
    Pcm A20 = device(room, R, 20, 0, 0, 1.0, 8), B20 = device(room, R, 20, 500.0 / R, 40, 0.9, 9);
    {
        AlignReport rep = alignTracks({{"A", &A20, 0}, {"B", &B20, (int64_t)(500.0 / R * 1e9)}});
        const auto& b = rep.devices[1];
        assert(b.driftMeasured && std::fabs(b.driftPpm - 40) < 2.0);
        assert(std::fabs((double)b.offsetSamples - 500) <= 1);
        // uncorrected, 40 ppm over ~15 s between windows is hundreds of samples apart from nothing but tens: it must be reported, not hidden
        assert(b.residualSamples > 5);
        assert(b.residualCorrected < 0.6);
    }
    // 5. Lossless shift: the copy minus its pad IS the master. Drift correction: ALTERED, and it works.
    {
        Pcm S = shiftedCopy(B20, 500);
        assert(S.frames == B20.frames + 500);
        Pcm tail = S; tail.samples.erase(tail.samples.begin(), tail.samples.begin() + 500); tail.frames = B20.frames;
        assert(pcmSha256(tail) == pcmSha256(B20));
        for (int i = 0; i < 500; ++i) assert(S.samples[(size_t)i] == 0);

        std::string err;
        Pcm C = driftCorrectedCopy(B20, 40, 500, &err);
        assert(C.frames > 0 && pcmSha256(C) != pcmSha256(S));
        assert(std::llabs(C.frames - (500 + (int64_t)std::llround(B20.frames * (1 - 40e-6)))) <= 3);   // 40 ppm fewer samples
        // after correction the two devices agree: no measurable drift, aligned to well under a sample
        AlignReport rep = alignTracks({{"A", &A20, -1}, {"B", &C, -1}});
        assert(rep.devices[1].driftMeasured && std::fabs(rep.devices[1].driftPpm) < 1.5);
        assert(rep.devices[1].offsetSamples == 0 || rep.devices[1].offsetSamples == 1);   // the pad of 500 already lined it up
    }
    // 6. A whole take through the library: ingest two device files, align, derived copies, operations, findings.
    {
        setenv("STUB_DEVICES", "2", 1); setenv("STUB_OFFSET", "480", 1); setenv("STUB_DURATION", "3", 1);
        std::string err; auto lib = Library::open(tmp("take"), CF_DATA_DIR, &err); assert(lib);
        Bundle b = loadBundle(readBundle(std::string(CF_DATA_DIR) + "/templates/clock-es24"));
        ImportOptions io; io.performerNames = {{"lead", "Ana"}}; io.engine = "stub"; io.validationProfile = "multimic"; io.installed = lib->installed({"builtin", "stub"});
        assert(importTemplate(*lib->store, lib->root, b, io).ok);
        {   // the override carried the real profile, not the template's voice profile
            std::ifstream f(lib->root + "/productions/clock-es24/validation.json"); std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            assert(t.find("\"multimic\"") != std::string::npos && t.find("max_drift_ppm_warn") != std::string::npos);
        }
        EngineRegistry reg; reg.add(std::make_shared<ProcessEngine>("stub", std::vector<std::string>{CF_STUB_ENGINE}));
        Settings s; s.sampleRate = 48000; s.bitDepth = 24; s.channels = 1; s.devices = {"stub0", "stub1"};
        Recorder rec(*lib, reg); rec.autoAlign = false;
        Plan pl = rec.prepare("clock-es24", "Ana", s); assert(pl.ready);
        assert(rec.begin("son_las").ok()); IngestResult r; assert(rec.end(&r).ok());
        // before alignment the multimic profile asks for it
        bool warned = false; for (auto& f : r.findings) warned |= f.rule == "alignment" && f.severity == Severity::Warn; assert(warned);
        auto before = lib->store->takeFiles(r.takeId);
        std::string h0 = sha256File(before[0].path), h1 = sha256File(before[1].path);

        AlignTakeResult ar = alignTake(*lib, r.takeId);
        assert(ar.ok && ar.report.reference == "stub0");
        auto al = lib->store->alignments(r.takeId);
        assert(al.size() == 2);
        const Alignment& a1 = al[1];
        assert(a1.deviceId == "stub1" && a1.offsetSamples == 480 && a1.method == "xcorr" && a1.residualSamples < 1.0 && a1.confidence > 0.5);
        assert(al[0].offsetSamples == 0);
        assert(fs::exists(a1.derivedPath) && a1.derivedPath.find("/derived/") != std::string::npos);
        // derived copy: 480 frames of silence, then the master
        Pcm d1 = readFlac(a1.derivedPath), m1 = readFlac(before[1].path);
        assert(d1.frames == m1.frames + 480);
        for (int i = 0; i < 480; ++i) assert(d1.samples[(size_t)i] == 0);
        assert(std::equal(m1.samples.begin(), m1.samples.end(), d1.samples.begin() + 480));
        // masters are exactly as they were, and read-only
        assert(sha256File(before[0].path) == h0 && sha256File(before[1].path) == h1);
        auto ops = lib->store->operations(r.takeId);
        assert(ops.size() == 2 && ops[0].kind == "align_shift" && ops[0].lossless && ops[1].lossless);
        // the profile is now satisfied: alignment is recorded and within a sample
        auto f = lib->store->findings(r.takeId);
        for (auto& [rule, sev, msg] : f) assert(!(rule.rfind("alignment", 0) == 0));
        // a master that changed on disk is refused
        fs::permissions(before[0].path, fs::perms::owner_write, fs::perm_options::add);
        { std::fstream f2(before[0].path, std::ios::in | std::ios::out | std::ios::binary); f2.seekp(20000); f2.put('\x55'); }
        AlignTakeResult bad = alignTake(*lib, r.takeId);
        // refused either by the FLAC frame CRC or by the recorded hash; either way no aligned copy is made from a changed master
        assert(!bad.ok && (bad.error.find("no longer matches") != std::string::npos || bad.error.find("cannot read") != std::string::npos));
        // by default a multi-interface take is aligned the moment it is stored
        Recorder auto_(*lib, reg); assert(auto_.prepare("clock-es24", "Ana", s).ready);
        assert(auto_.begin("cero").ok()); IngestResult r2; assert(auto_.end(&r2).ok());
        assert(r2.aligned && r2.alignError.empty() && lib->store->alignments(r2.takeId).size() == 2 && lib->store->alignments(r2.takeId)[1].offsetSamples == 480);
        for (auto& f : r2.findings) assert(f.rule.rfind("alignment", 0) != 0);
        unsetenv("STUB_DEVICES"); unsetenv("STUB_OFFSET"); unsetenv("STUB_DURATION");
    }
    // 7. One device cannot be aligned.
    { Pcm A = device(room, R, 2, 0, 0, 1, 1); assert(!alignTracks({{"A", &A, 0}}).ok); }
    std::puts("align_test: all passed");
    return 0;
}
