#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <unistd.h>
#include "analysis.hh"
#include "naming.hh"
#include "pcm.hh"
#include "sha256.hh"
#include "spec.hh"
#include "store.hh"
#include "validation.hh"

using nlohmann::json;
using namespace cf;

static Pcm sine(int rate, int ch, int bits, double sec, double amp, double f = 1000) {
    Pcm p; p.rate = rate; p.channels = ch; p.bits = bits; p.frames = (int64_t)(rate * sec);
    const double fs = (double)(1LL << (bits - 1)) - 1;
    for (int64_t i = 0; i < p.frames; ++i)
        for (int k = 0; k < ch; ++k) p.samples.push_back((int32_t)std::lrint(amp * fs * std::sin(2 * M_PI * f * (double)i / rate)));
    return p;
}

static void testSha() {
    assert(sha256Hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(sha256Hex("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    std::string big(1000, 'a');
    Sha256 s; s.update(big.data(), 300); s.update(big.data() + 300, 700);
    assert(s.hex() == sha256Hex(big.data(), big.size()));
}

static void testNaming() {
    std::string e;
    assert(validatePattern("{prod}_{performer}_{category}_{id}__take{take}", &e));
    assert(validatePattern("{id}_{take}", &e));
    assert(!validatePattern("{id}_{bogus}_{take}", &e));
    assert(!validatePattern("{prod}_{id}", &e));   // no {take}
    assert(!validatePattern("{id", &e));
    assert(formatName("{id}_{take}", {{"id", "h_05"}, {"take", "3"}}) == "h_05_03");
    assert(formatName("{id}_{take}", {{"id", "../x y"}, {"take", "12"}}) == ".._x_y_12");
    assert(sanitize("..") == "_" && sanitize("") == "_");
}

static const char* kVoice = R"({"schema_version":1,"id":"voice","format":{"bit_depth":[24],"channels":{"min":1,"max":1},
 "sample_rate":{"accept":[48000,96000],"prefer":48000}},"levels":{"true_peak_warn_db":-3,"true_peak_flag_db":-1,"too_quiet_peak_db":-20},
 "loudness":null,"noise":{"rule":"relative_to_production","margin_db":6},
 "silence":{"lead_warn_ms":400,"trail_warn_ms":600,"offer_trim":true},"duration":"from_clipdef","loss":{"max_lost_bytes":0,"max_bad_packets":0},"alignment":null})";

static bool has(const std::vector<Finding>& f, const char* rule, Severity s) {
    for (auto& x : f) if (x.rule == rule && x.severity == s) return true;
    return false;
}

static void testValidation() {
    Profile p = loadProfile(json::parse(kVoice));
    assert(p.id == "voice" && !p.hasLoudness && p.hasNoise && p.hasSilence);

    // unknown keys never load
    json bad = json::parse(kVoice); bad["levels"]["surprise"] = 1;
    try { loadProfile(bad); assert(false); } catch (const ProfileError&) {}
    bad = json::parse(kVoice); bad["colour"] = 1;
    try { loadProfile(bad); assert(false); } catch (const ProfileError&) {}
    bad = json::parse(kVoice); bad["schema_version"] = 2;
    try { loadProfile(bad); assert(false); } catch (const ProfileError&) {}

    Pcm good = sine(48000, 1, 24, 1.0, 0.5);   // -6 dBFS
    TakeFacts t; t.a = analyze(good); t.rate = 48000; t.channels = 1; t.bits = 24;
    assert(worst(evaluate(p, t)) == Severity::Ok);

    t.a = analyze(sine(48000, 1, 24, 1.0, 0.95));   // about -0.4 dBTP
    assert(has(evaluate(p, t), "levels.true_peak", Severity::Flag));
    t.a = analyze(sine(48000, 1, 24, 1.0, 0.8));    // -1.9 dBTP: warn
    assert(has(evaluate(p, t), "levels.true_peak", Severity::Warn));
    t.a = analyze(sine(48000, 1, 24, 1.0, 0.05));   // -26 dB: too quiet
    assert(has(evaluate(p, t), "levels.too_quiet", Severity::Warn));

    t.a = analyze(good); t.bits = 16;
    assert(has(evaluate(p, t), "format.bit_depth", Severity::Flag));
    t.bits = 24; t.channels = 2;
    assert(has(evaluate(p, t), "format.channels", Severity::Flag));
    t.channels = 1; t.rate = 44100;
    assert(has(evaluate(p, t), "format.sample_rate", Severity::Flag));
    t.rate = 96000;
    assert(has(evaluate(p, t), "format.sample_rate", Severity::Warn));
    t.rate = 48000;

    // never call a lossy capture fine
    t.lostBytes = 3;
    assert(has(evaluate(p, t), "loss", Severity::Flag));
    t.lostBytes = 0; t.badPackets = 1;
    assert(has(evaluate(p, t), "loss", Severity::Flag));
    t.badPackets = 0;

    // silence at the head, and duration from the clip
    Pcm lead = sine(48000, 1, 24, 1.0, 0.5);
    lead.samples.insert(lead.samples.begin(), 48000, 0); lead.frames += 48000;
    t.a = analyze(lead);
    assert(t.a.leadSilenceMs > 990 && t.a.leadSilenceMs < 1010);
    assert(has(evaluate(p, t), "silence.lead", Severity::Warn));
    t.maxDurMs = 1000;   // take is 2 s
    assert(has(evaluate(p, t), "duration", Severity::Warn));

    // relative noise: only a rule when the production has a reference
    t.a = analyze(good); t.maxDurMs = 0;
    t.productionNoiseFloorDbfs = -90;
    assert(has(evaluate(p, t), "noise", Severity::Warn));

    // silent take
    Pcm z; z.rate = 48000; z.channels = 1; z.bits = 24; z.frames = 48000; z.samples.assign(48000, 0);
    t.a = analyze(z);
    assert(t.a.silent && has(evaluate(p, t), "levels.silent", Severity::Flag));

    // capabilities are checked before recording
    EngineCaps c; c.rates = {44100}; c.bits = {16}; c.maxChannels = 2;
    assert(checkCapabilities(p, c).size() == 2);
    c.rates = {48000}; c.bits = {24};
    assert(checkCapabilities(p, c).empty());
    c.lossReporting = false;
    assert(checkCapabilities(p, c).size() == 1);

    // multimic: alignment is a rule only when the profile asks for it
    Profile mm = loadProfile(json::parse(R"({"schema_version":1,"id":"multimic","alignment":{"max_residual_samples":1,"max_drift_ppm_warn":50}})"));
    TakeFacts m; m.a = analyze(good); m.rate = 48000; m.channels = 1; m.bits = 24;
    assert(has(evaluate(mm, m), "alignment", Severity::Warn));
    m.alignResidualSamples = 3; m.alignDriftPpm = 80;
    auto f = evaluate(mm, m);
    assert(has(f, "alignment.residual", Severity::Flag) && has(f, "alignment.drift", Severity::Warn));
}

static void testAnalysis() {
    Pcm s = sine(48000, 2, 24, 2.0, 0.5);
    Analysis a = analyze(s);
    assert(std::fabs(a.peakDbfs - (-6.02)) < 0.01);
    assert(a.truePeakDbfs >= a.peakDbfs - 1e-9);
    assert(a.channelPeakDbfs.size() == 2 && a.clippedSamples == 0);
    assert(std::fabs(a.dcOffset) < 1e-4);
    // full-scale clipping is counted
    Pcm c = sine(48000, 1, 16, 0.5, 1.0); c.samples[100] = 32767;
    assert(analyze(c).clippedSamples > 0);
    // hash depends on audio only
    Pcm s2 = s; assert(pcmSha256(s) == pcmSha256(s2));
    s2.samples[5] += 1; assert(pcmSha256(s) != pcmSha256(s2));
}

static void testFlacRoundTrip() {
    Pcm s = sine(96000, 2, 24, 0.5, 0.7);
    // A per-process file in the system temp dir (the old path pointed into a scratch folder
    // that only existed on one machine, so the writer could never create the file there).
    std::string path = (std::filesystem::temp_directory_path() /
                        ("cf_core_test_rt_" + std::to_string((long)::getpid()) + ".flac")).string(), err;
    assert(writeFlac(path, s, &err));
    Pcm r = readFlac(path);
    assert(r.ok() && r.rate == 96000 && r.channels == 2 && r.bits == 24 && r.frames == s.frames);
    assert(r.samples == s.samples && pcmSha256(r) == pcmSha256(s));
    assert(!readFlac("/nonexistent.flac").ok());
    std::filesystem::remove(path);
}

static const char* kClock = R"({"schema_version":1,"kind":"template","required":["son_las","horas","y"],
 "templates":[{"id":"time","pattern":["son_las","{HORA}","horas","y","{MINUTOS}"],
   "slots":{"HORA":{"from":"hour_words"},"MINUTOS":{"from":"minute_phrase"}}}],
 "tables":{"hour_words":{"05":["h_05"],"06":["h_06"]},
   "minute_phrase":{"00":["cero","minutos"],"45":["cuarenta","y","cinco","minutos"]}},
 "alternates":{"minute_phrase.45":["cuarenta_y_cinco_minutos"]},"forbidden":["es_la"]})";

static void testSpec() {
    Spec s = loadSpec(json::parse(kClock));
    std::string err;
    auto split = resolve(s, "time", {{"HORA", "05"}, {"MINUTOS", "45"}}, false, &err);
    assert((split == std::vector<std::string>{"son_las", "h_05", "horas", "y", "cuarenta", "y", "cinco", "minutos"}));
    auto whole = resolve(s, "time", {{"HORA", "05"}, {"MINUTOS", "45"}}, true, &err);
    assert((whole == std::vector<std::string>{"son_las", "h_05", "horas", "y", "cuarenta_y_cinco_minutos"}));
    // alternates only apply where defined
    auto zero = resolve(s, "time", {{"HORA", "06"}, {"MINUTOS", "00"}}, true, &err);
    assert(zero.back() == "minutos" && zero.size() == 6);
    assert(resolve(s, "time", {{"HORA", "99"}, {"MINUTOS", "00"}}, false, &err).empty() && !err.empty());
    assert(enumerate(s, "time").size() == 4);
    std::set<std::string> defined = {"son_las","horas","y","h_05","h_06","cero","minutos","cuarenta","cinco"};
    auto und = undefinedClips(s, defined);
    assert(und.size() == 1 && und[0] == "cuarenta_y_cinco_minutos");
    assert(missingClips(s, defined, false).empty());
    assert(missingClips(s, defined, true).size() == 1);
    assert(forbiddenUsed(s).empty());
    // a slot naming a missing table is an error
    json bad = json::parse(kClock); bad["templates"][0]["slots"]["HORA"]["from"] = "nope";
    try { loadSpec(bad); assert(false); } catch (const SpecError&) {}
    bad = json::parse(kClock); bad["schema_version"] = 5;
    try { loadSpec(bad); assert(false); } catch (const SpecError&) {}
    bad = json::parse(kClock); bad["kind"] = "poem";
    try { loadSpec(bad); assert(false); } catch (const SpecError&) {}
    // a list spec (singer demo) uses the same loader: no template needed
    Spec l = loadSpec(json::parse(R"({"schema_version":1,"kind":"list","required":["verse1","chorus"]})"));
    assert(missingClips(l, {"verse1"}, false) == std::vector<std::string>{"chorus"});
}

static void testStore() {
    std::string err;
    auto st = Store::open(":memory:", &err);
    assert(st && st->schemaVersion() == 1);
    Production p; p.id = "clock"; p.name = "Clock";
    assert(st->putProduction(p));
    Performer pf; pf.id = "lead"; pf.productionId = "clock"; pf.displayName = "Lead";
    assert(st->putPerformer(pf));
    for (const char* id : {"a", "b", "c"}) { ClipDef c; c.id = id; c.productionId = "clock"; assert(st->putClipDef(c)); }
    ClipDef al; al.id = "alias"; al.productionId = "clock"; al.aliasOf = "a"; assert(st->putClipDef(al));
    auto defs = st->clipDefs("clock");
    assert(defs.size() == 4 && defs[0].id == "a" && defs[3].id == "alias");
    // re-putting a clipdef keeps its place
    ClipDef b2; b2.id = "b"; b2.productionId = "clock"; b2.prompt = "bee"; st->putClipDef(b2);
    assert(st->clipDefs("clock")[1].prompt == "bee");

    // updating a production must not cascade away its children
    p.name = "Clock v2"; assert(st->putProduction(p));
    assert(st->performers("clock").size() == 1 && st->clipDefs("clock").size() == 4 && st->production("clock")->name == "Clock v2");

    assert(st->progress("clock").total == 3);   // the alias needs no take of its own
    assert((st->unrecorded("clock", "lead") == std::vector<std::string>{"a", "b", "c"}));

    Take t1; t1.productionId = "clock"; t1.clipId = "a"; t1.performerId = "lead";
    int64_t id1 = st->addTake(t1);
    Take t2 = t1; t2.id = 0; int64_t id2 = st->addTake(t2);
    assert(id1 && id2 && t1.takeNo == 1 && t2.takeNo == 2);

    TakeFile f; f.takeId = id1; f.deviceId = "umc204"; f.path = "x.flac"; f.sampleRate = 48000; f.bitDepth = 24; f.channels = 1;
    assert(st->putTakeFile(f));
    f.deviceId = "umc404"; assert(st->putTakeFile(f));
    assert(st->takeFiles(id1).size() == 2);

    assert(st->chooseTake(id1));
    assert(st->take(id1)->chosen && !st->take(id2)->chosen);
    assert(st->chooseTake(id2));
    assert(!st->take(id1)->chosen && st->take(id2)->chosen);
    // rejecting a chosen take un-chooses it, and a rejected take cannot be chosen
    assert(st->setTakeStatus(id2, "rejected"));
    assert(!st->take(id2)->chosen && !st->chooseTake(id2));
    assert(!st->setTakeStatus(id2, "bogus"));

    st->setFindings(id1, {{"levels.true_peak", "flag", "hot"}});
    assert(st->findings(id1).size() == 1);
    st->setFindings(id1, {});
    assert(st->findings(id1).empty());

    st->setTakeStatus(id1, "approved");
    auto pr = st->progress("clock", "lead");
    assert(pr.total == 3 && pr.recorded == 1 && pr.approved == 1 && pr.missing == 2);
    assert((st->unrecorded("clock", "lead") == std::vector<std::string>{"b", "c"}));

    Operation op; op.takeId = id1; op.kind = "trim"; op.lossless = true; op.outputPath = "derived/a.trim.flac";
    assert(st->addOperation(op));
    Operation alt; alt.takeId = id1; alt.kind = "drift_correct"; alt.lossless = false; st->addOperation(alt);
    auto ops = st->operations(id1);
    assert(ops.size() == 2 && ops[0].lossless && !ops[1].lossless);
    Alignment a; a.takeId = id1; a.deviceId = "umc404"; a.referenceDevice = "umc204"; a.method = "xcorr"; a.offsetSamples = 12; a.driftPpm = 21.5;
    assert(st->putAlignment(a) && st->alignments(id1)[0].offsetSamples == 12);
    SessionRow s; s.productionId = "clock"; s.engineId = "builtin"; assert(st->addSession(s) && st->sessions("clock").size() == 1);
}

int main() {
    testSha(); testNaming(); testAnalysis(); testFlacRoundTrip(); testValidation(); testSpec(); testStore();
    std::puts("core_test: all passed");
}
