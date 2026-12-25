#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <fstream>
#include "process_engine.hh"
#include "recording.hh"
#include "sha256.hh"

using namespace cf;
namespace fs = std::filesystem;

static std::string tmp(const char* n) { std::string d = std::string(CF_TEST_TMP) + "/" + n; fs::remove_all(d); fs::create_directories(d); return d; }
static std::shared_ptr<ProcessEngine> stub(const char* id = "stub") { return std::make_shared<ProcessEngine>(id, std::vector<std::string>{CF_STUB_ENGINE}); }
static void env(const char* k, const char* v) { if (v) setenv(k, v, 1); else unsetenv(k); }
static void clean() { for (const char* k : {"STUB_DEVICES", "STUB_OFFSET", "STUB_LOSS", "STUB_SCHEMA", "STUB_UNHEALTHY", "STUB_DURATION"}) unsetenv(k); }

static std::unique_ptr<Library> clockLib(const char* n, const char* engine = "stub", const char* fallback = "") {
    std::string err; auto l = Library::open(tmp(n), CF_DATA_DIR, &err); assert(l);
    Bundle b = loadBundle(readBundle(std::string(CF_DATA_DIR) + "/templates/clock-es24"));
    ImportOptions o; o.performerNames = {{"lead", "Ana"}}; o.engine = engine; o.installed = l->installed({"builtin", "stub"});
    ImportResult r = importTemplate(*l->store, l->root, b, o); assert(r.ok);
    if (*fallback) { auto p = *l->store->production("clock-es24"); p.fallbackEngineId = fallback; l->store->putProduction(p); }
    return l;
}
static Settings voice() { Settings s; s.sampleRate = 48000; s.bitDepth = 24; s.channels = 1; return s; }

int main() {
    clean();
    // contract: hello, capabilities, probe, health
    {
        auto e = stub();
        assert(e->health().state == HealthState::Ok && e->version() == "0.1");
        Capabilities c = e->capabilities();
        assert(c.sampleRates.size() == 2 && c.lossReporting && !c.multiDevice);
        Probe p = e->probe(); assert(p.available && p.devices.size() == 1 && p.devices[0].id == "stub0");
    }
    // a newer schema, a missing executable, and an unhealthy engine are all "unavailable", with a reason
    {
        env("STUB_SCHEMA", "2"); auto e = stub(); Health h = e->health();
        assert(h.state == HealthState::Unavailable && h.reason.find("schema_version 2") != std::string::npos);
        clean();
        ProcessEngine none("none", {"/nonexistent/engine"}); h = none.health();
        assert(h.state == HealthState::Unavailable && h.reason.find("cannot start") != std::string::npos);
        env("STUB_UNHEALTHY", "1"); auto u = stub(); assert(u->health().state == HealthState::Unavailable); clean();
    }
    // settings are checked, never adjusted
    {
        auto e = stub(); Capabilities c = e->capabilities();
        Profile voice24 = loadProfile(nlohmann::json::parse(std::ifstream(std::string(CF_DATA_DIR) + "/profiles/voice.json")));
        assert(checkSettings(voice24, c, voice()).empty());
        Settings s = voice(); s.sampleRate = 44100; assert(checkSettings(voice24, c, s).size() >= 1);
        s = voice(); s.channels = 2; assert(!checkSettings(voice24, c, s).empty());   // profile wants mono
        s = voice(); s.dither = "triangular"; assert(!checkSettings(voice24, c, s).empty());
        s = voice(); s.devices = {"a", "b"}; assert(!checkSettings(voice24, c, s).empty());   // single-device engine
        s = voice(); s.monitoring = true; assert(!checkSettings(voice24, c, s).empty());
    }
    // the whole flow: record, ingest, validate, number takes, keep masters untouched
    {
        auto l = clockLib("flow");
        EngineRegistry reg; reg.add(stub());
        env("STUB_DURATION", "0.6");   // read when the engine process starts
        Recorder rec(*l, reg);
        Plan plan = rec.prepare("clock-es24", "Ana", voice());
        assert(plan.ready && plan.selection.engine && !plan.selection.primaryUnavailable);
        assert(rec.nextClip() == "son_las");
        assert(rec.begin("son_las").ok() && rec.recording());
        IngestResult r; Status s = rec.end(&r);
        assert(s.ok() && r.ok && r.takeNo == 1 && r.bitExact);
        auto takes = l->store->takes("clock-es24", "son_las");
        assert(takes.size() == 1 && takes[0].engineId == "stub" && takes[0].status == "recorded" && takes[0].sessionId == rec.sessionId());
        auto files = l->store->takeFiles(takes[0].id);
        assert(files.size() == 1);
        const TakeFile& f = files[0];
        assert(f.path.find("/productions/clock-es24/performers/Ana/raw/clock-es24_Ana_connector_son_las__take01.flac") != std::string::npos);
        assert(f.sampleRate == 48000 && f.bitDepth == 24 && f.channels == 1 && f.lostBytes == 0 && f.badPackets == 0);
        assert(f.durationMs > 590 && f.durationMs < 610 && f.sha256Pcm.size() == 64);
        assert(fs::exists(f.path) && (fs::status(f.path).permissions() & fs::perms::owner_write) == fs::perms::none);   // read-only master
        assert(!fs::exists(std::string(CF_TEST_TMP) + "/flow/productions/clock-es24/.staging/son_las__stub0.flac"));   // moved, not copied
        assert(l->store->progress("clock-es24", "Ana").recorded == 1);
        assert(rec.nextClip() == "cero");
        // second take of the same clip is take02, the first is untouched
        std::string before = sha256File(f.path);
        assert(rec.begin("son_las").ok()); IngestResult r2; assert(rec.end(&r2).ok() && r2.takeNo == 2);
        assert(sha256File(f.path) == before);
        // a clip is addressed by clip id only: aliases cannot be recorded
        ClipDef al; al.id = "alias_x"; al.productionId = "clock-es24"; al.aliasOf = "cero"; l->store->putClipDef(al);
        assert(!ingestTake(*l, "clock-es24", "alias_x", "Ana", "stub", 0, {}).ok);
        assert(!ingestTake(*l, "clock-es24", "nope", "Ana", "stub", 0, {}).ok);
        assert(!ingestTake(*l, "clock-es24", "cero", "Nobody", "stub", 0, {}).ok);
        clean();
    }
    // reported loss is a flag, and the take is not bit-exact
    {
        auto l = clockLib("loss"); EngineRegistry reg; reg.add(stub());
        env("STUB_LOSS", "7"); env("STUB_DURATION", "0.5");
        Recorder rec(*l, reg); assert(rec.prepare("clock-es24", "Ana", voice()).ready);
        assert(rec.begin("son_las").ok()); IngestResult r; assert(rec.end(&r).ok());
        assert(!r.bitExact && r.worst == Severity::Flag);
        bool found = false; for (auto& f : r.findings) found |= f.rule == "loss" && f.severity == Severity::Flag; assert(found);
        assert(l->store->progress("clock-es24").flagged == 1);
        clean();
    }
    // loss counters that were never reported are "unknown", never bit-exact
    {
        auto l = clockLib("unknown"); env("STUB_DURATION", "0.5");
        auto e = stub(); Handle h = 0; assert(e->start("son_las", "Ana", voice(), tmp("unknown_stage"), &h).ok());
        StopResult sr; assert(e->stop(h, &sr).ok());
        sr.files[0].lostBytes = -1; sr.files[0].badPackets = -1;
        IngestResult r = ingestTake(*l, "clock-es24", "son_las", "Ana", "stub", 0, sr.files);
        assert(r.ok && !r.bitExact);
        bool unk = false; for (auto& f : r.findings) unk |= f.rule == "loss.unknown"; assert(unk);
        clean();
    }
    // an unavailable engine is reported and the fallback is only offered; nothing records until the user accepts
    {
        auto l = clockLib("fallback", "stub", "backup");
        EngineRegistry reg;
        env("STUB_UNHEALTHY", "1");
        auto bad = stub(); assert(bad->health().state == HealthState::Unavailable);   // the process now exists, unhealthy
        env("STUB_UNHEALTHY", nullptr); env("STUB_DURATION", "0.5");
        reg.add(bad); reg.add(stub("backup"));
        Recorder rec(*l, reg);
        Plan p = rec.prepare("clock-es24", "Ana", voice());
        assert(!p.ready && p.selection.primaryUnavailable && p.selection.fallbackId == "backup" && p.selection.fallbackHealthy);
        assert(!p.selection.reason.empty());
        assert(!rec.begin("son_las").ok());        // nothing happens without an explicit choice
        assert(l->store->takes("clock-es24").empty());
        assert(rec.useFallback() && rec.engineId() == "backup");
        assert(rec.begin("son_las").ok()); IngestResult r; assert(rec.end(&r).ok());
        assert(l->store->takes("clock-es24")[0].engineId == "backup");   // provenance records the engine actually used
        // no fallback configured: nothing to accept
        EngineRegistry empty; Recorder r2(*l, empty);
        Plan p2 = r2.prepare("clock-es24", "Ana", voice());
        assert(!p2.ready && p2.selection.primaryUnavailable && !r2.useFallback());
        clean();
    }
    // several interfaces: one file per device, never mixed, device in the name
    {
        env("STUB_DEVICES", "2"); env("STUB_DURATION", "0.5");
        auto l = clockLib("multi"); EngineRegistry reg; reg.add(stub());
        Settings s = voice(); s.devices = {"stub0", "stub1"};
        Recorder rec(*l, reg); assert(rec.prepare("clock-es24", "Ana", s).ready);
        assert(rec.begin("son_las").ok()); IngestResult r; assert(rec.end(&r).ok());
        auto files = l->store->takeFiles(r.takeId);
        assert(files.size() == 2 && files[0].deviceId == "stub0" && files[1].deviceId == "stub1");
        assert(files[0].path.find("__take01__stub0.flac") != std::string::npos);
        assert(files[0].sha256Pcm != "" && files[0].durationMs > 490);
        clean();
    }
    std::puts("engine_test: all passed");
    return 0;
}
