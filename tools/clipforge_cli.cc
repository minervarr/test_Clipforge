// clipforge: command line. Everything the UI does goes through the same core.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include "library.hh"
#include "align_take.hh"
#include "manifest.hh"
#include "recording.hh"
#include "watcher.hh"
#include <csignal>
#include "registry_config.hh"
#include <chrono>
#include <thread>
#include "sha256.hh"

#ifndef CF_DATA_DIR
#define CF_DATA_DIR "."
#endif
namespace fs = std::filesystem;
using namespace cf;

static int usage() {
    std::fputs(
        "usage: clipforge [--root DIR] <command>\n"
        "  template import <zip|folder> [--id ID] [--performer KEY=Name]... [--profile P] [--engine E] [--naming PATTERN]\n"
        "  template pack <folder> <out.zip>      add the sha256 list and write a deterministic zip\n"
        "  template export <production> <out.zip> [--id NEWID]\n"
        "  production list | status <production>\n"
        "  engine list | probe [id]\n"
        "  record <production> <performer> [--clip ID] [--seconds N] [--device ID]... [--use-fallback]\n"
        "  takes <production>\n"
        "  take approve|reject|choose <take-id> | note <take-id> <text>\n"
        "  align <take-id> [--correct-drift]      align the device files of a multi-interface take (derived/, masters untouched)\n"
        "  watch [--once]                          import files dropped into <root>/watch (inotify)\n"
        "  progress <production>                   overall, per performer, per category\n"
        "  verify <production> [--quick]           verification report; exit 1 on errors\n"
        "  export <production>                     manifest.json, manifest.csv, report.md into <root>/exports/<production>\n"
        "default root: $CLIPFORGE_ROOT or ~/Clipforge\n", stderr);
    return 2;
}

int main(int argc, char** argv) {
    std::vector<std::string> a(argv + 1, argv + argc);
    std::string root = std::getenv("CLIPFORGE_ROOT") ? std::getenv("CLIPFORGE_ROOT") : std::string(std::getenv("HOME") ? std::getenv("HOME") : ".") + "/Clipforge";
    const char* dd = std::getenv("CLIPFORGE_DATA");
    std::string dataDir = dd ? dd : CF_DATA_DIR;
    if (a.size() >= 2 && a[0] == "--root") { root = a[1]; a.erase(a.begin(), a.begin() + 2); }
    if (a.empty()) return usage();
    auto opt = [&](const char* k, std::string& out) {
        for (size_t i = 0; i + 1 < a.size(); ++i) if (a[i] == k) { out = a[i + 1]; a.erase(a.begin() + i, a.begin() + i + 2); return true; }
        return false;
    };
    try {
        if (a[0] == "template" && a.size() >= 2 && a[1] == "pack" && a.size() == 4) {
            FileSet f = readBundle(a[2]);
            auto meta = nlohmann::json::parse(f.at("template.json"));
            nlohmann::json h = nlohmann::json::object();
            for (auto& [n, d] : f) if (n != "template.json") h[n] = sha256Hex(d.data(), d.size());
            meta["sha256"] = h;
            f["template.json"] = meta.dump(2) + "\n";
            loadBundle(f);   // refuse to pack something that would not import
            writeZip(a[3], f);
            std::printf("wrote %s (%zu files)\n", a[3].c_str(), f.size());
            return 0;
        }
        std::string err;
        std::string prof, eng, naming, id, perf;
        if (a[0] == "template" && a.size() >= 2 && a[1] == "import") {
            std::map<std::string, std::string> names;
            while (opt("--performer", perf)) { auto eq = perf.find('='); if (eq == std::string::npos) return usage(); names[perf.substr(0, eq)] = perf.substr(eq + 1); }
            opt("--profile", prof); opt("--engine", eng); opt("--naming", naming); opt("--id", id);
            if (a.size() != 3) return usage();
            auto lib = Library::open(root, dataDir, &err);
            if (!lib) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
            Bundle b = loadBundle(readBundle(a[2]));
            ImportOptions o; o.productionId = id; o.performerNames = names; o.validationProfile = prof; o.engine = eng; o.namingPattern = naming;
            EngineRegistry reg; loadEngines(root, reg);
            o.installed = lib->installed(reg.ids());
            ImportResult r = importTemplate(*lib->store, root, b, o);
            if (!r.ok) {
                std::fprintf(stderr, "import stopped: %s\n", r.error.c_str());
                for (auto& u : r.unmet) std::fprintf(stderr, "  unmet: %s (choose another with --profile / --engine, or install it)\n", u.c_str());
                for (auto& k : r.unresolvedPlaceholders) std::fprintf(stderr, "  needs a name: --performer %s=\"Name\"\n", k.c_str());
                return 1;
            }
            std::printf("imported '%s'\n", r.productionId.c_str());
            if (!r.nextClip.empty()) std::printf("next clip to record: %s (performer %s)\n", r.nextClip.c_str(), r.nextPerformer.c_str());
            return 0;
        }
        auto lib = Library::open(root, dataDir, &err);
        if (!lib) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        if (a[0] == "template" && a.size() >= 2 && a[1] == "export") {
            opt("--id", id);
            if (a.size() != 4) return usage();
            writeZip(a[3], exportTemplate(*lib->store, root, a[2], id));
            std::printf("wrote %s\n", a[3].c_str());
            return 0;
        }
        EngineRegistry engines;
        for (auto& w : loadEngines(root, engines)) std::fprintf(stderr, "note: %s\n", w.c_str());
        if (a[0] == "engine" && a.size() >= 2 && a[1] == "list") {
            for (auto& id : engines.ids()) {
                auto e = engines.get(id); Health h = e->health(); Capabilities c = e->capabilities();
                std::printf("%s\t%s\t%s\n", id.c_str(), h.state == HealthState::Ok ? "ok" : h.state == HealthState::Degraded ? "degraded" : "unavailable", h.reason.c_str());
                std::printf("    rates:"); for (int r : c.sampleRates) std::printf(" %d", r);
                std::printf("  bits:"); for (int b : c.bitDepths) std::printf(" %d", b);
                std::printf("  channels: %d..%d  multi-device: %s  loss reporting: %s\n", c.channelsMin, c.channelsMax, c.multiDevice ? "yes" : "no", c.lossReporting ? "yes" : "no");
            }
            return 0;
        }
        if (a[0] == "engine" && a.size() >= 2 && a[1] == "probe") {
            for (auto& id : engines.ids()) {
                if (a.size() > 2 && a[2] != id) continue;
                Probe p = engines.get(id)->probe();
                std::printf("%s: %s\n", id.c_str(), p.available ? "available" : "no devices");
                for (auto& d : p.devices) std::printf("    %s\t%s\t%d ch\n", d.id.c_str(), d.label.c_str(), d.channels);
            }
            return 0;
        }
        if (a[0] == "takes" && a.size() == 2) {
            for (auto& t : lib->store->takes(a[1])) {
                auto fl = lib->store->findings(t.id); std::string worst = "ok";
                for (auto& [r, sv, m] : fl) if (sv == "flag" || (sv == "warn" && worst == "ok")) worst = sv;
                std::printf("%lld\t%s\ttake%02d\t%s\t%s%s\t%s\n", (long long)t.id, t.clipId.c_str(), t.takeNo, t.performerId.c_str(), t.status.c_str(), t.chosen ? "*" : "", worst.c_str());
            }
            return 0;
        }
        if (a[0] == "take" && a.size() >= 3) {
            int64_t id = std::atoll(a[2].c_str());
            if (!lib->store->take(id)) { std::fprintf(stderr, "no take %lld\n", (long long)id); return 1; }
            bool ok = false;
            if (a[1] == "approve") ok = lib->store->setTakeStatus(id, "approved");
            else if (a[1] == "reject") ok = lib->store->setTakeStatus(id, "rejected");
            else if (a[1] == "choose") ok = lib->store->chooseTake(id);
            else if (a[1] == "note" && a.size() == 4) ok = lib->store->setTakeNotes(id, a[3]);
            if (!ok) { std::fprintf(stderr, "not done (a rejected take cannot be chosen)\n"); return 1; }
            return 0;
        }
        if (a[0] == "align" && a.size() >= 2) {
            AlignTakeOptions ao;
            for (size_t i = 2; i < a.size(); ++i) if (a[i] == "--correct-drift") ao.correctDrift = true;
            AlignTakeResult r = alignTake(*lib, std::atoll(a[1].c_str()), ao);
            if (!r.ok) { std::fprintf(stderr, "alignment failed: %s\n", r.error.c_str()); return 1; }
            std::printf("reference: %s\n", r.report.reference.c_str());
            for (auto& d : r.report.devices)
                std::printf("  %s  %s  offset %lld samples (%+.2f)  drift %s%.2f ppm  confidence %.2f  residual %.2f samples%s%s\n", d.id.c_str(), d.method.c_str(), (long long)d.offsetSamples, d.offsetFraction,
                            d.driftMeasured ? "" : "~", d.driftPpm, d.confidence, d.residualSamples, d.note.empty() ? "" : "  | ", d.note.c_str());
            for (auto& p : r.derivedPaths) std::printf("  wrote %s\n", p.c_str());
            return 0;
        }
        if (a[0] == "watch") {
            Watcher w(*lib);
            auto show = [](const WatchEvent& e) { std::printf("%s  %s: %s\n", e.imported ? "imported" : "left     ", e.path.c_str(), e.message.c_str()); std::fflush(stdout); };
            if (a.size() > 1 && a[1] == "--once") { for (auto& e : w.scanOnce()) show(e); return 0; }
            static std::atomic<bool> stop{false};
            std::signal(SIGINT, [](int) { stop = true; }); std::signal(SIGTERM, [](int) { stop = true; });
            std::printf("watching %s (Ctrl-C to stop)\n", (root + "/watch").c_str());
            w.run(stop, show);
            return 0;
        }
        if (a[0] == "progress" && a.size() == 2) {
            auto line = [](const std::string& label, const Progress& p) { std::printf("%-22s total %3d  recorded %3d  approved %3d  flagged %3d  missing %3d\n", label.c_str(), p.total, p.recorded, p.approved, p.flagged, p.missing); };
            line("overall", lib->store->progress(a[1]));
            for (auto& pf : lib->store->performers(a[1])) line("performer " + pf.id, lib->store->progress(a[1], pf.id));
            for (auto& c : lib->store->categories(a[1])) line("category " + c, lib->store->progress(a[1], "", c));
            return 0;
        }
        if ((a[0] == "verify" || a[0] == "export") && a.size() >= 2) {
            VerifyOptions vo; for (size_t i = 2; i < a.size(); ++i) if (a[i] == "--quick") vo.deep = false;
            if (!lib->store->production(a[1])) { std::fprintf(stderr, "no production '%s'\n", a[1].c_str()); return 1; }
            VerifyReport rep;
            if (a[0] == "export") { std::string dir = exportProduction(*lib, a[1], &rep, vo); std::printf("wrote %s/{manifest.json,manifest.csv,report.md}\n", dir.c_str()); }
            else { rep = verifyProduction(*lib, a[1], vo); std::fputs(reportMarkdown(rep, buildManifest(*lib, a[1])).c_str(), stdout); }
            std::printf("%d error(s), %d warning(s)\n", rep.errors, rep.warnings);
            return a[0] == "verify" && rep.errors ? 1 : 0;   // an export always writes; the report says what is still wrong
        }
        if (a[0] == "record") {
            std::string clip, secs = "5", dev;
            opt("--clip", clip); opt("--seconds", secs);
            Settings settings; while (opt("--device", dev)) settings.devices.push_back(dev);
            bool useFallback = false;
            for (size_t i = 0; i < a.size(); ++i) if (a[i] == "--use-fallback") { useFallback = true; a.erase(a.begin() + i); break; }
            if (a.size() != 3) return usage();
            auto prod = lib->store->production(a[1]);
            Recorder rec(*lib, engines);
            Plan plan = rec.prepare(a[1], a[2], settings);
            if (plan.selection.primaryUnavailable) {
                std::fprintf(stderr, "engine '%s' is unavailable: %s\n", prod ? prod->engineId.c_str() : "?", plan.selection.reason.c_str());
                if (plan.selection.fallbackId.empty()) return 3;
                if (!plan.selection.fallbackHealthy) { std::fprintf(stderr, "the configured fallback '%s' is not usable either\n", plan.selection.fallbackId.c_str()); return 3; }
                if (!useFallback) { std::fprintf(stderr, "nothing was recorded. Fallback '%s' is configured; re-run with --use-fallback to record with it.\n", plan.selection.fallbackId.c_str()); return 3; }
                if (!rec.useFallback()) { std::fprintf(stderr, "fallback '%s' cannot meet the profile\n", plan.selection.fallbackId.c_str()); return 3; }
                std::fprintf(stderr, "recording with the fallback engine '%s' (you asked for it)\n", rec.engineId().c_str());
            } else if (!plan.ready) {
                for (auto& p : plan.problems) std::fprintf(stderr, "cannot record: %s\n", p.c_str());
                return 3;
            }
            if (clip.empty()) clip = rec.nextClip();
            if (clip.empty()) { std::puts("every clip has a take"); return 0; }
            std::printf("recording '%s' for %s s with engine '%s'...\n", clip.c_str(), secs.c_str(), rec.engineId().c_str());
            Status st = rec.begin(clip);
            if (!st.ok()) { std::fprintf(stderr, "cannot start: %s (%s)\n", st.message.c_str(), engineErrName(st.err)); return 1; }
            std::this_thread::sleep_for(std::chrono::milliseconds((int)(std::atof(secs.c_str()) * 1000)));
            IngestResult r; st = rec.end(&r);
            if (!st.ok()) { std::fprintf(stderr, "recording failed: %s\n", st.message.c_str()); return 1; }
            std::printf("take %d stored. %s\n", r.takeNo, r.bitExact ? "Loss counters are zero." : "NOT bit-exact: loss counters are not all zero or were not reported.");
            for (auto& f : r.findings) std::printf("  [%s] %s: %s\n", severityName(f.severity), f.rule.c_str(), f.message.c_str());
            for (auto& f : lib->store->takeFiles(r.takeId)) std::printf("  %s  %d Hz %d-bit %d ch  %.2f s  peak %.1f dBFS  tp %.1f  lost %lld bad %lld\n", f.path.c_str(), f.sampleRate, f.bitDepth, f.channels, f.durationMs / 1000.0, f.peakDbfs, f.truePeakDbfs, (long long)f.lostBytes, (long long)f.badPackets);
            return r.worst == Severity::Flag ? 4 : 0;
        }
        if (a[0] == "production" && a.size() >= 2 && a[1] == "list") {
            for (auto& p : lib->store->productions()) std::printf("%s\t%s\t%s\t%s\n", p.id.c_str(), p.name.c_str(), p.validationProfile.c_str(), p.engineId.c_str());
            return 0;
        }
        if (a[0] == "production" && a.size() == 3 && a[1] == "status") {
            auto p = lib->store->progress(a[2]);
            std::printf("total %d  recorded %d  approved %d  flagged %d  missing %d\n", p.total, p.recorded, p.approved, p.flagged, p.missing);
            return 0;
        }
    } catch (const std::exception& e) { std::fprintf(stderr, "error: %s\n", e.what()); return 1; }
    return usage();
}
