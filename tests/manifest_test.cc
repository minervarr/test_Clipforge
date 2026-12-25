#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sqlite3.h>
#include <sstream>
#include "manifest.hh"
#include "process_engine.hh"
#include "recording.hh"
#include "sha256.hh"
#include "watcher.hh"

using namespace cf;
using nlohmann::json;
namespace fs = std::filesystem;

static std::string tmp(const char* n) { std::string d = std::string(CF_TEST_TMP) + "/" + n; fs::remove_all(d); fs::create_directories(d); return d; }
static std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); std::ostringstream o; o << f.rdbuf(); return o.str(); }
static int count(const VerifyReport& r, const char* kind, const char* sev = nullptr) { int n = 0; for (auto& i : r.issues) n += i.kind == kind && (!sev || i.severity == sev); return n; }
static const json* clip(const json& m, const char* id) { for (auto& c : m["clips"]) if (c["clip_id"] == id) return &c; return nullptr; }

int main() {
    setenv("STUB_DURATION", "0.4", 1);
    std::string err; auto lib = Library::open(tmp("manifest"), CF_DATA_DIR, &err); assert(lib);
    Bundle b = loadBundle(readBundle(std::string(CF_DATA_DIR) + "/templates/clock-es24"));
    ImportOptions io; io.performerNames = {{"lead", "Ana"}}; io.engine = "stub"; io.installed = lib->installed({"builtin", "stub"});
    assert(importTemplate(*lib->store, lib->root, b, io).ok);
    EngineRegistry reg; reg.add(std::make_shared<ProcessEngine>("stub", std::vector<std::string>{CF_STUB_ENGINE}));
    Settings s; s.sampleRate = 48000; s.bitDepth = 24; s.channels = 1;
    Recorder rec(*lib, reg); assert(rec.prepare("clock-es24", "Ana", s).ready);
    auto take = [&](const char* id) { assert(rec.begin(id).ok()); IngestResult r; assert(rec.end(&r).ok()); return r.takeId; };

    int64_t son1 = take("son_las"), son2 = take("son_las");
    int64_t cero = take("cero"), horas = take("horas"), yy = take("y"), cm = take("cero_minutos");
    take("quince");
    assert(lib->store->chooseTake(son2)); lib->store->setTakeStatus(son2, "approved");
    assert(lib->store->chooseTake(horas)); assert(lib->store->chooseTake(yy)); assert(lib->store->chooseTake(cm));
    // 'cero' stays unchosen; 'quince' is rejected; son_las take 1 is the unchosen alternative
    lib->store->setTakeStatus(lib->store->takes("clock-es24", "quince")[0].id, "rejected");
    // chosen cero for the alternate-sequence check comes after the unchosen assertion below
    (void)son1; (void)cero;

    // an imported WAV: engine 'import', loss unknown
    {
        Pcm p; p.rate = 48000; p.channels = 1; p.bits = 24; p.frames = 24000; p.samples.assign(24000, 100000);
        for (int i = 0; i < 24000; ++i) p.samples[(size_t)i] = (int32_t)(80000.0 * std::sin(i * 0.05));
        std::string W = lib->root + "/watch/clock-es24_Ana_word_treinta__take01.flac";
        assert(writeFlac(W, p)); fs::last_write_time(W, fs::file_time_type::clock::now() - std::chrono::seconds(10));
        Watcher w(*lib); w.scanOnce();
    }

    json m = buildManifest(*lib, "clock-es24");
    assert(m["manifest_version"] == 1 && m["production"]["locale"].is_null());
    const json* sl = clip(m, "son_las"); assert(sl && (*sl)["status"] == "ready" && (*sl)["take"]["take_no"] == 2 && (*sl)["take_count"] == 2);
    assert((*sl)["take"]["status"] == "approved" && (*sl)["take"]["engine_id"] == "stub" && (*sl)["take"]["bit_exact"] == true);
    const json& f0 = (*sl)["take"]["files"][0];
    assert(f0["path"].get<std::string>().rfind("productions/clock-es24/performers/Ana/raw/", 0) == 0);   // relative to the library root
    assert(f0["sha256_pcm"].get<std::string>().size() == 64 && f0["lost_bytes"] == 0 && f0["bit_exact"] == true && f0["format"] == "flac");
    assert((*clip(m, "cero"))["status"] == "no_chosen_take");
    assert((*clip(m, "quince"))["status"] == "missing");                      // its only take was rejected
    assert((*clip(m, "dos"))["status"] == "missing");
    assert((*clip(m, "quince_minutos"))["status"] == "not_recorded_optional");
    const json* tr = clip(m, "treinta");
    assert((*tr)["status"] == "no_chosen_take" && (*tr)["take"].is_null());   // imported but nobody chose it

    // determinism: same state, same bytes, in the manifest and in the exported files
    assert(m.dump() == buildManifest(*lib, "clock-es24").dump());
    std::string d1 = exportProduction(*lib, "clock-es24");
    std::string j1 = slurp(d1 + "/manifest.json"), c1 = slurp(d1 + "/manifest.csv"), r1 = slurp(d1 + "/report.md");
    exportProduction(*lib, "clock-es24");
    assert(j1 == slurp(d1 + "/manifest.json") && c1 == slurp(d1 + "/manifest.csv") && r1 == slurp(d1 + "/report.md"));
    assert(j1.find("generated") == std::string::npos && j1.find("20") != std::string::npos);   // no timestamp field
    assert(c1.rfind("clip_id,category,prompt,performer,alias_of,status,take_no", 0) == 0);
    { std::istringstream is(c1); std::string l; int rows = 0; while (std::getline(is, l)) ++rows; assert(rows == 1 + 34); }
    assert(c1.find("son_las,connector,Son las,Ana,,ready,2,approved,stub") != std::string::npos);

    // imported takes never claim bit-exactness
    assert(lib->store->setTakeStatus(lib->store->takes("clock-es24", "treinta")[0].id, "recorded"));
    lib->store->chooseTake(lib->store->takes("clock-es24", "treinta")[0].id);
    json m2 = buildManifest(*lib, "clock-es24");
    assert((*clip(m2, "treinta"))["take"]["bit_exact"].is_null() && (*clip(m2, "treinta"))["take"]["files"][0]["lost_bytes"].is_null());

    // the spec's sequences use the whole phrase only when all of its clips are ready
    lib->store->chooseTake(cero);
    json m3 = buildManifest(*lib, "clock-es24");
    assert(m3["spec"]["sequences"].size() == 96);
    bool found = false;
    for (auto& q : m3["spec"]["sequences"]) if (q["keys"]["HORA"] == "00" && q["keys"]["MINUTOS"] == "00") {
        found = true; assert(q["uses_alternates"] == true && q["clips"].size() == 5 && q["clips"][4] == "cero_minutos"); }
    assert(found);
    for (auto& q : m3["spec"]["sequences"]) if (q["keys"]["HORA"] == "00" && q["keys"]["MINUTOS"] == "15") assert(q["uses_alternates"] == false && q["clips"].size() == 6);

    // verification report
    VerifyReport vr = verifyProduction(*lib, "clock-es24");
    assert(count(vr, "missing_clip", "error") > 20);
    assert(count(vr, "engine_differs", "info") >= 1);            // the imported take
    assert(count(vr, "not_bit_exact") >= 1);
    assert(count(vr, "spec_missing_from_inventory") == 0 && count(vr, "unused_by_spec") == 0 && count(vr, "duplicate_take_number") == 0);
    assert(vr.errors > 0);

    // a clip recorded but never chosen is a warning
    lib->store->setTakeStatus(lib->store->takes("clock-es24", "treinta")[0].id, "rejected");
    lib->store->chooseTake(cero);
    int64_t extra = take("una"); (void)extra;
    VerifyReport vr2 = verifyProduction(*lib, "clock-es24");
    assert(count(vr2, "no_chosen_take", "warning") >= 1);

    // clips the spec uses but the inventory lacks, and clips in the inventory the spec never uses
    sqlite3_exec(lib->store->raw(), "DELETE FROM clipdef WHERE id='quince' AND production_id='clock-es24'", nullptr, nullptr, nullptr);
    ClipDef stray; stray.id = "stray"; stray.productionId = "clock-es24"; stray.prompt = "stray"; lib->store->putClipDef(stray);
    VerifyReport vr3 = verifyProduction(*lib, "clock-es24");
    assert(count(vr3, "spec_missing_from_inventory", "error") == 1 && count(vr3, "unused_by_spec", "warning") == 1);

    // a master that changed is found by the deep check and missed by the quick one; a missing file is found by both
    auto sf = lib->store->takeFiles(son2)[0];
    fs::permissions(sf.path, fs::perms::owner_write, fs::perm_options::add);
    { std::fstream f(sf.path, std::ios::in | std::ios::out | std::ios::binary); f.seekp(2000); char c; f.seekg(2000); f.get(c); f.seekp(2000); f.put((char)(c ^ 0x7f)); }
    assert(count(verifyProduction(*lib, "clock-es24", {false}), "master_changed") == 0);
    assert(count(verifyProduction(*lib, "clock-es24", {true}), "master_changed", "error") == 1);
    fs::remove(lib->store->takeFiles(horas)[0].path);
    assert(count(verifyProduction(*lib, "clock-es24", {false}), "master_missing", "error") == 1);

    // an alias resolves to its target's chosen take
    ClipDef al; al.id = "son_las_dup"; al.productionId = "clock-es24"; al.aliasOf = "son_las"; al.prompt = "Son las"; lib->store->putClipDef(al);
    json m4 = buildManifest(*lib, "clock-es24");
    const json* ac = clip(m4, "son_las_dup"); assert(ac && (*ac)["status"] == "ready" && (*ac)["alias_of"] == "son_las" && (*ac)["take"]["take_no"] == 2);
    // the report is readable text with every section
    std::string md = reportMarkdown(vr3, m4);
    for (const char* h : {"## Missing clips", "## Clips with no chosen take", "## Clips failing validation", "## Referenced by the spec but absent", "## In the inventory but unused",
                          "## Takes recorded with a different engine", "## Takes that cannot be called bit-exact"}) assert(md.find(h) != std::string::npos);
    std::puts("manifest_test: all passed");
    return 0;
}
