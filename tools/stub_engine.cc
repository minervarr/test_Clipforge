// clipforge-stub-engine: a complete, synthetic external engine. It shows the JSON-lines contract
// (docs/audio-engine.tex) and lets the whole recording flow run without hardware. It records nothing real:
// stop() writes noise as long as the take lasted. Its metadata says "synthetic": true.
//   STUB_DEVICES=2        number of devices (default 1)
//   STUB_OFFSET=<frames>  device N starts N*offset frames later than device 0; all hear the same noise (alignment tests)
//   STUB_LOSS=<bytes>     reports that many lost bytes on every device
//   STUB_SCHEMA=<n>       reports another schema_version (to test refusal)
//   STUB_UNHEALTHY=1      health() says unavailable
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include "engine.hh"
#include "pcm.hh"

using nlohmann::json;
using Clock = std::chrono::steady_clock;

struct Take { std::string dir, clip, perf; cf::Settings s; Clock::time_point t0; };

static int envInt(const char* k, int d) { const char* v = std::getenv(k); return v ? std::atoi(v) : d; }

int main() {
    std::map<int64_t, Take> takes; int64_t nextHandle = 1;
    const int ndev = envInt("STUB_DEVICES", 1);
    std::string line;
    auto reply = [](json r, const json& req) { r["v"] = 1; r["id"] = req.value("id", 0); r["ok"] = true; std::cout << r.dump() << "\n" << std::flush; };
    auto fail = [](const char* code, const std::string& msg, const json& req) {
        std::cout << json{{"v", 1}, {"id", req.value("id", 0)}, {"ok", false}, {"error", {{"code", code}, {"message", msg}}}}.dump() << "\n" << std::flush; };
    while (std::getline(std::cin, line)) {
        json req = json::parse(line, nullptr, false);
        if (!req.is_object()) continue;
        std::string op = req.value("op", "");
        if (op == "hello") reply({{"schema_version", envInt("STUB_SCHEMA", 1)}, {"name", "stub"}, {"engine_version", "0.1"}}, req);
        else if (op == "capabilities") {
            cf::Capabilities c; c.sampleRates = {48000, 96000}; c.bitDepths = {24}; c.channelsMin = 1; c.channelsMax = 2;
            c.formats = {"flac"}; c.multiDevice = ndev > 1; c.lossReporting = true; c.latencyClass = "normal"; c.hardwareHint = "none: synthetic";
            reply({{"capabilities", c.toJson()}}, req);
        } else if (op == "probe") {
            json devs = json::array();
            for (int i = 0; i < ndev; ++i) devs.push_back({{"id", "stub" + std::to_string(i)}, {"label", "Stub device " + std::to_string(i)}, {"channels", 2}, {"clock_id", "stub-clock-" + std::to_string(i)}});
            reply({{"available", true}, {"devices", devs}, {"settings", {{"sample_rate", 48000}, {"bit_depth", 24}, {"channels", 1}}}}, req);
        } else if (op == "health") {
            if (envInt("STUB_UNHEALTHY", 0)) reply({{"state", "unavailable"}, {"reason", "stub engine forced unavailable"}}, req);
            else reply({{"state", "ok"}}, req);
        } else if (op == "start") {
            cf::Settings s = cf::Settings::fromJson(req.value("settings", json::object()));
            if (s.sampleRate && s.sampleRate != 48000 && s.sampleRate != 96000) { fail("unsupported_settings", "stub offers 48000 and 96000 Hz", req); continue; }
            takes[nextHandle] = {req.value("out_dir", "."), req.value("clip_id", "clip"), req.value("performer_id", "p"), s, Clock::now()};
            reply({{"handle", nextHandle++}}, req);
        } else if (op == "stop") {
            auto it = takes.find(req.value("handle", (int64_t)0));
            if (it == takes.end()) { fail("io_error", "unknown handle", req); continue; }
            Take t = it->second; takes.erase(it);
            double sec = std::chrono::duration<double>(Clock::now() - t.t0).count();
            if (const char* d = std::getenv("STUB_DURATION")) sec = std::atof(d);
            if (sec < 0.1) sec = 0.1;
            int rate = t.s.sampleRate ? t.s.sampleRate : 48000, ch = t.s.channels ? t.s.channels : 1;
            std::vector<std::string> ids = t.s.devices;
            if (ids.empty()) for (int i = 0; i < ndev; ++i) ids.push_back("stub" + std::to_string(i));
            const int64_t off = envInt("STUB_OFFSET", 0);
            auto noise = [](int64_t n, uint64_t seed) {   // deterministic white noise in -1..1, any index
                uint64_t x = (uint64_t)n * 0x9E3779B97F4A7C15ull + seed; x ^= x >> 30; x *= 0xBF58476D1CE4E5B9ull; x ^= x >> 27; x *= 0x94D049BB133111EBull; x ^= x >> 31;
                return (double)(x >> 11) / 4503599627370496.0 - 1.0; };
            json files = json::array();
            for (size_t d = 0; d < ids.size(); ++d) {
                // All devices hear the same "room" (seed 1); device d began recording d*offset frames later,
                // so its file starts that far into the shared signal. Each has a little noise of its own.
                cf::Pcm p; p.rate = rate; p.channels = ch; p.bits = 24; p.frames = (int64_t)(sec * rate);
                const int64_t startFrame = (int64_t)d * off;
                for (int64_t i = 0; i < p.frames; ++i)
                    for (int k = 0; k < ch; ++k) {
                        double v = 0.25 * noise(i + startFrame, 1) + 0.002 * noise(i * 7 + k, 100 + d);
                        p.samples.push_back((int32_t)std::lrint(v * 8388607.0));
                    }
                std::string path = t.dir + "/" + t.clip + "__" + ids[d] + ".flac";
                std::string err;
                if (!cf::writeFlac(path, p, &err)) { fail("io_error", err, req); goto next; }
                files.push_back({{"device_id", ids[d]}, {"path", path}, {"sample_rate", rate}, {"bit_depth", 24}, {"channels", ch},
                                 {"channel_labels", ch == 1 ? json::array({"Mono"}) : json::array({"Left", "Right"})},
                                 {"start_ns", (int64_t)(1000000000LL + (long long)d * off * 1000000000LL / rate)}, {"end_ns", (int64_t)(1e9 + sec * 1e9)}, {"drift_ppm", 0.0},
                                 {"lost_bytes", envInt("STUB_LOSS", 0)}, {"bad_packets", 0}});
            }
            reply({{"files", files}, {"engine_version", "0.1"}, {"metadata", {{"synthetic", true}}}}, req);
        next:;
        } else if (op == "cancel") { takes.erase(req.value("handle", (int64_t)0)); reply({}, req); }
        else fail("io_error", "unknown op " + op, req);
    }
}
