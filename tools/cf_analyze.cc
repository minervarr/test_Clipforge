// cf_analyze <file.flac> : prints the analysis as JSON (used by the ffmpeg cross-check).
#include <cstdio>
#include <nlohmann/json.hpp>
#include "analysis.hh"
int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: cf_analyze file.flac\n"); return 2; }
    cf::Pcm p = cf::readFlac(argv[1]);
    if (!p.ok()) { std::fprintf(stderr, "%s\n", p.error.c_str()); return 1; }
    cf::Analysis a = cf::analyze(p);
    nlohmann::json j = {{"rate", p.rate}, {"channels", p.channels}, {"bits", p.bits},
        {"duration_ms", a.durationMs}, {"peak_dbfs", a.peakDbfs}, {"true_peak_dbfs", a.truePeakDbfs},
        {"lufs_i", a.lufsI}, {"noise_floor_dbfs", a.noiseFloorDbfs},
        {"lead_silence_ms", a.leadSilenceMs}, {"trail_silence_ms", a.trailSilenceMs},
        {"clipped", a.clippedSamples}, {"dc", a.dcOffset}, {"pcm_sha256", cf::pcmSha256(p)}};
    std::printf("%s\n", j.dump(2).c_str());
}
