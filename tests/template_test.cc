#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <filesystem>
#include "library.hh"
#include "sha256.hh"
#include "spec.hh"
#include "template.hh"

using nlohmann::json;
using namespace cf;
namespace fs = std::filesystem;

static std::string tmp(const char* n) {
    std::string d = std::string(CF_TEST_TMP) + "/" + n;
    fs::remove_all(d); fs::create_directories(d); return d;
}
static std::unique_ptr<Library> lib(const char* n) {
    std::string err; auto l = Library::open(tmp(n), CF_DATA_DIR, &err); assert(l && err.empty()); return l;
}
static ImportOptions opts(Library& l, std::map<std::string, std::string> names) {
    ImportOptions o; o.performerNames = std::move(names); o.installed = l.installed({"builtin"}); return o;
}
static Bundle load(const char* tpl) { return loadBundle(readBundle(std::string(CF_DATA_DIR) + "/templates/" + tpl)); }
static void expectFail(const FileSet& f, const char* needle) {
    try { loadBundle(f); } catch (const TemplateError& e) { assert(std::string(e.what()).find(needle) != std::string::npos); return; }
    assert(!"expected the bundle to be rejected");
}

int main() {
    // The clock imports through the generic path and covers the whole spec.
    {
        auto l = lib("clock");
        Bundle b = load("clock-es24");
        ImportResult r = importTemplate(*l->store, l->root, b, opts(*l, {{"lead", "Ana"}}));
        assert(r.ok && r.productionId == "clock-es24" && r.nextClip == "son_las" && r.nextPerformer == "Ana");
        auto defs = l->store->clipDefs("clock-es24");
        assert(defs.size() == 34);
        assert(l->store->progress("clock-es24").total == 30);   // the whole-phrase clips are optional
        assert(l->store->production("clock-es24")->locale.empty());   // locale unspecified, as the brief says
        Spec spec = loadSpec(json::parse(b.files.at("spec.json")));
        std::set<std::string> have; for (auto& d : defs) have.insert(d.id);
        assert(undefinedClips(spec, have).empty());
        assert(enumerate(spec, "time").size() == 24 * 4);
        assert(missingClips(spec, have, true).size() == 0);
        std::string err;
        auto t = resolve(spec, "time", {{"HORA", "21"}, {"MINUTOS", "45"}}, false, &err);
        assert((t == std::vector<std::string>{"son_las", "veintiuna", "horas", "y", "cuarenta", "y", "cinco", "minutos"}));
        // cero, quince and cinco do double duty: one clip serves hour and minute
        auto h0 = resolve(spec, "time", {{"HORA", "00"}, {"MINUTOS", "00"}}, false, &err);
        assert(h0[1] == "cero" && h0[4] == "cero");
        assert(fs::exists(l->root + "/productions/clock-es24/spec.json") && fs::exists(l->root + "/productions/clock-es24/performers/Ana/raw"));
        // importing the same id twice is refused, not overwritten
        assert(!importTemplate(*l->store, l->root, b, opts(*l, {{"lead", "Ana"}})).ok);
    }
    // A placeholder with no name stops the import and writes nothing.
    {
        auto l = lib("ph");
        ImportResult r = importTemplate(*l->store, l->root, load("clock-es24"), opts(*l, {}));
        assert(!r.ok && r.unresolvedPlaceholders == std::vector<std::string>{"lead"});
        assert(l->store->productions().empty() && !fs::exists(l->root + "/productions/clock-es24"));
    }
    // The singer demo: a free list, music profile. Its engine is not installed, so import asks instead of guessing.
    {
        auto l = lib("singer");
        Bundle b = load("singer-demo");
        ImportResult r = importTemplate(*l->store, l->root, b, opts(*l, {{"singer", "Marta"}}));
        assert(!r.ok && r.unmet.size() == 1 && r.unmet[0].find("external") != std::string::npos);
        assert(l->store->productions().empty());
        ImportOptions o = opts(*l, {{"singer", "Marta"}}); o.engine = "builtin";   // the user's explicit choice
        r = importTemplate(*l->store, l->root, b, o);
        assert(r.ok && l->store->production("singer-demo")->engineId == "builtin");
        assert(l->store->production("singer-demo")->validationProfile == "music");
        auto d = l->store->clipDefs("singer-demo");
        assert(d.size() == 8 && d[0].performerId == "Marta" && d[0].category == "note");
        assert(json::parse(d[0].credits).value("source_work", "") == "Track 3");
        // an unknown profile override stops the import
        auto l2 = lib("singer2");
        ImportOptions o2 = opts(*l2, {{"singer", "M"}}); o2.engine = "builtin"; o2.validationProfile = "nonexistent";
        r = importTemplate(*l2->store, l2->root, b, o2);
        assert(!r.ok && r.unmet.size() == 1);
    }
    // Round trip: export then import gives the same production.
    {
        auto a = lib("rt_a");
        Bundle b = load("clock-es24");
        assert(importTemplate(*a->store, a->root, b, opts(*a, {{"lead", "Ana"}})).ok);
        FileSet ex = exportTemplate(*a->store, a->root, "clock-es24");
        std::string zip = tmp("zips") + "/clock.zip";
        writeZip(zip, ex);
        Bundle b2 = loadBundle(readBundle(zip));   // includes the sha256 check
        auto c = lib("rt_b");
        ImportResult r = importTemplate(*c->store, c->root, b2, opts(*c, {{"lead", "Ana"}}));
        assert(r.ok);
        auto da = a->store->clipDefs("clock-es24"), dc = c->store->clipDefs("clock-es24");
        assert(da.size() == dc.size());
        for (size_t i = 0; i < da.size(); ++i)
            assert(da[i].id == dc[i].id && da[i].prompt == dc[i].prompt && da[i].category == dc[i].category &&
                   da[i].performerId == dc[i].performerId && da[i].optional == dc[i].optional &&
                   da[i].minDurMs == dc[i].minDurMs && da[i].maxDurMs == dc[i].maxDurMs);
        auto pa = *a->store->production("clock-es24"), pc = *c->store->production("clock-es24");
        assert(pa.name == pc.name && pa.namingPattern == pc.namingPattern && pa.validationProfile == pc.validationProfile && pa.engineId == pc.engineId);
        for (const char* f : {"spec.json", "validation.json", "guidance.md"})
            assert(readBundle(a->root + "/productions/clock-es24").at(f) == readBundle(c->root + "/productions/clock-es24").at(f));
        // the archive is reproducible
        std::string zip2 = tmp("zips2") + "/clock.zip";
        writeZip(zip2, exportTemplate(*c->store, c->root, "clock-es24"));
        assert(sha256File(zip) == sha256File(zip2));
    }
    // Rejections: damaged, newer, malformed, or inconsistent bundles never import.
    {
        FileSet good = readBundle(std::string(CF_DATA_DIR) + "/templates/clock-es24");
        FileSet f = good; f["spec.json"] += " ";
        { // hashes only apply when listed; list them, then tamper
            FileSet h = good; json m = json::parse(h["template.json"]);
            m["sha256"] = {{"spec.json", sha256Hex(h["spec.json"].data(), h["spec.json"].size())}};
            h["template.json"] = m.dump(); loadBundle(h);
            h["spec.json"] += " "; expectFail(h, "hash mismatch");
        }
        f = good; { json m = json::parse(f["template.json"]); m["schema_version"] = 2; f["template.json"] = m.dump(); }
        expectFail(f, "schema_version");
        f = good; f.erase("spec.json"); expectFail(f, "missing spec.json");
        f = good; f["clipdefs.csv"] = "id,colour\nx,red\n"; expectFail(f, "unknown column");
        f = good; { std::string& c = f["clipdefs.csv"]; auto at = c.find("quince_minutos"); c.replace(at, 14, "quince_MINUTOS"); }
        expectFail(f, "missing from the inventory");
        f = good; { json v = json::parse(f["validation.json"]); v["levels"]["extra"] = 1; f["validation.json"] = v.dump(); }
        expectFail(f, "unknown key");
        f = good; f["clipdefs.csv"] += "dos,word,dos duplicado,,,,,,,,,,,,\n"; expectFail(f, "duplicate clip id");
        f = good; f["clipdefs.csv"] += "x,word,x,,,,nope,,,,,,,,\n"; expectFail(f, "unknown clip");
        f = good; { json s = json::parse(f["spec.json"]); s["required"].push_back("es_la"); f["spec.json"] = s.dump(); }
        expectFail(f, "missing from the inventory");   // referenced but absent
        f = good; { json m = json::parse(f["template.json"]); m["defaults"]["naming_pattern"] = "{id}"; f["template.json"] = m.dump(); }
        expectFail(f, "naming_pattern");
        // an unsafe path in a zip is refused
        FileSet evil = good; evil["../escape.txt"] = "x";
        std::string z = tmp("evil") + "/e.zip";
        try { writeZip(z, evil); readBundle(z); assert(false); } catch (const TemplateError& e) { assert(std::string(e.what()).find("unsafe") != std::string::npos); }
    }
    std::puts("template_test: all passed");
    return 0;
}
