#undef NDEBUG
#include <cassert>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#include "app_model.hh"

using namespace cf;
namespace fs = std::filesystem;

static std::string tmp(const char* n) { std::string d = std::string(CF_TEST_TMP) + "/" + n; fs::remove_all(d); fs::create_directories(d); return d; }
static bool waitFor(AppModel& m, int ms = 8000) {
    for (int i = 0; i < ms / 20; ++i) { if (m.poll()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
    return false;
}

int main() {
    setenv("STUB_DURATION", "0.5", 1);
    std::string root = tmp("model");
    { std::ofstream(root + "/engines.json") << "{\"schema_version\":1,\"engines\":[{\"id\":\"stub\",\"command\":[\"" CF_STUB_ENGINE "\"]}]}"; }
    std::atomic<int> wakes{0};
    AppModel m(root, CF_DATA_DIR, [&] { wakes++; });
    std::string err; assert(m.init(&err));
    assert(m.screen == Screen::Productions && m.productions().empty());

    // both built-in templates are offered as plain data, with no special handling
    auto tpls = m.templates();
    assert(tpls.size() == 2);
    std::sort(tpls.begin(), tpls.end(), [](auto& a, auto& b) { return a.id < b.id; });   // the UI lists by name; the test addresses by id
    assert(tpls[0].id == "clock-es24" && tpls[1].id == "singer-demo" && tpls[0].clips == 34);

    // importing asks for what is missing instead of guessing
    m.beginImport(tpls[0].path);
    assert(m.draft.open && m.draft.error.empty() && m.draft.placeholderKeys == std::vector<std::string>{"lead"});
    assert(m.draft.engines[(size_t)m.draft.engineIdx] == "builtin");
    m.commitImport();                                             // no performer name yet
    assert(m.productions().empty() && m.messageSev == Severity::Flag);
    m.draft.names[0] = "Ana";
    m.draft.engineIdx = (int)(std::find(m.draft.engines.begin(), m.draft.engines.end(), "stub") - m.draft.engines.begin());
    m.commitImport();
    assert(m.productions().size() == 1 && m.productionId == "clock-es24" && m.screen == Screen::Record && m.selectedClip == "son_las");

    // a template whose engine is not installed stops, names the problem, and lets the user choose another
    m.beginImport(tpls[1].path);
    m.draft.names[0] = "Marta"; m.draft.productionId = "singer-demo";
    m.draft.refresh(m.lib().installed(m.engines().ids()));
    assert(m.draft.engines[(size_t)m.draft.engineIdx] == "external" && m.draft.unmet.size() == 1);
    size_t before = m.productions().size();
    m.commitImport();
    assert(m.productions().size() == before && m.draft.open);       // nothing was written, the draft is still there
    m.draft.engineIdx = (int)(std::find(m.draft.engines.begin(), m.draft.engines.end(), "stub") - m.draft.engines.begin());
    m.commitImport();
    assert(m.productions().size() == 2 && m.productionId == "singer-demo");
    m.selectProduction("clock-es24");
    assert(m.performerId == "Ana");

    // ready to record: the engine is chosen, settings checked
    m.settings.sampleRate = 48000; m.settings.bitDepth = 24; m.settings.channels = 1;
    assert(m.prepare() && m.plan.ready && m.engineInUse() == "stub");
    assert(m.startRecording() && m.recording());
    assert(!m.startRecording());                                   // already recording
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    assert(m.elapsedSec() > 0.04);
    m.stopRecording();
    assert(!m.recording() && m.finishing());
    assert(waitFor(m) && wakes > 0);
    assert(m.lastTake.ok && m.lastTake.takeNo == 1 && m.lastTakeClip == "son_las" && m.lastTake.bitExact);
    assert(m.nextClip() == "cero");
    assert(m.takesOf("son_las").size() == 1);

    // takes: choose, approve, a rejected take cannot be chosen
    auto t1 = m.takesOf("son_las")[0];
    m.choose(t1.id); m.setStatus(t1.id, "approved");
    assert(m.takesOf("son_las")[0].chosen && m.takesOf("son_las")[0].status == "approved");
    m.selectNextClip(); assert(m.selectedClip == "cero");
    assert(m.startRecording()); m.stopRecording(); assert(waitFor(m));
    auto t2 = m.takesOf("cero")[0];
    m.setStatus(t2.id, "rejected"); m.choose(t2.id);
    assert(!m.takesOf("cero")[0].chosen && m.messageSev == Severity::Warn);

    // inventory columns and progress
    int missing = 0, approved = 0, recorded = 0;
    for (auto& c : m.cards()) { missing += c.column == "missing"; approved += c.column == "approved"; recorded += c.column == "recorded"; }
    assert(approved == 1 && recorded == 0 && missing == 33);   // 29 required plus the 4 optional whole phrases, which are on the board but not counted as missing
    Progress p = m.overall(); assert(p.total == 30 && p.recorded == 1 && p.approved == 1 && p.missing == 29);
    m.categoryFilter = "connector"; assert(m.cards().size() == 1); m.categoryFilter.clear();
    assert(!m.byCategory().empty() && m.byPerformer().size() == 1);
    assert(m.guidance().find("Always \"Son las\"") != std::string::npos);

    // verification and export from the model
    m.runVerify(true); assert(m.haveReport && m.report.errors > 0);
    m.exportNow(); assert(fs::exists(root + "/exports/clock-es24/manifest.json") && fs::exists(root + "/exports/clock-es24/report.md"));

    // switching production is refused while recording
    assert(m.startRecording()); assert(!m.selectProduction("singer-demo")); m.stopRecording(); assert(waitFor(m));

    // engine unavailable: say so, offer the fallback, and do nothing until the user accepts
    {
        std::string root2 = tmp("model2");
        setenv("STUB_UNHEALTHY", "1", 1);
        { std::ofstream(root2 + "/engines.json") << "{\"schema_version\":1,\"engines\":[{\"id\":\"stub\",\"command\":[\"" CF_STUB_ENGINE "\"]},{\"id\":\"backup\",\"command\":[\"" CF_STUB_ENGINE "\"]}]}"; }
        AppModel m2(root2, CF_DATA_DIR, [] {});
        assert(m2.init(&err));
        assert(m2.engines().get("stub")->health().state == HealthState::Unavailable);   // this engine process now exists, unhealthy
        unsetenv("STUB_UNHEALTHY");                                                       // the backup starts healthy
        m2.beginImport(tpls[0].path); m2.draft.names[0] = "Ana";
        m2.draft.engineIdx = (int)(std::find(m2.draft.engines.begin(), m2.draft.engines.end(), "stub") - m2.draft.engines.begin());
        m2.commitImport();
        { auto p = *m2.lib().store->production("clock-es24"); p.fallbackEngineId = "backup"; m2.lib().store->putProduction(p); }
        m2.selectProduction("clock-es24");
        assert(m2.engines().get("backup")->health().state == HealthState::Ok);
        m2.settings.sampleRate = 48000; m2.settings.bitDepth = 24; m2.settings.channels = 1;
        assert(!m2.prepare() && m2.plan.selection.primaryUnavailable && m2.plan.selection.fallbackId == "backup" && m2.plan.selection.fallbackHealthy);
        assert(!m2.startRecording() && m2.lib().store->takes("clock-es24").empty());
        assert(m2.acceptFallback() && m2.engineInUse() == "backup");
        assert(m2.startRecording()); m2.stopRecording(); assert(waitFor(m2));
        assert(m2.lib().store->takes("clock-es24")[0].engineId == "backup");
    }
    // the drop folder, through the model
    {
        m.setWatching(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        assert(m.watching());
        m.setWatching(false); assert(!m.watching());
    }
    std::puts("model_test: all passed");
    return 0;
}
