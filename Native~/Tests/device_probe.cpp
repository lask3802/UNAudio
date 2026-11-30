// Exercises the platform output device and reports what it negotiated.
//
//   una_device_probe [seconds] [buffer_frames] [exclusive] [null] [restart_ms]
//       Plays a 440 Hz tone through the raw backend and prints per-callback
//       timing: callback sizes and gaps, presentNs - now, and how often the
//       backend's presentation anchor (presentNs - frame / rate) moved. With
//       restart_ms > 0 the device is stopped for that long and played for
//       another 2 s.
//
//   una_device_probe engine [seconds] [clip_path|-] [suspend_ms] [sample_rate]
//       Runs the whole engine on the default device (at sample_rate if given):
//       loads clip_path (or a generated tone), loops it, samples una_get_clock and the voice timing
//       every 5 ms, then suspends and resumes the output. Prints the audible
//       clock's rate and jitter, latency, discontinuities and engine stats, and
//       PASS/FAIL lines; exits non-zero if a check fails.

#include "Core/Platform.h"
#include "Platform/AudioDevice.h"
#include "unaudio.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__) && !defined(__ANDROID__)
#include <alsa/asoundlib.h>
#endif

using namespace una;

namespace {

const char* BackendName(int b) {
    switch (b) {
    case UNA_BACKEND_MANUAL: return "manual";
    case UNA_BACKEND_NULL: return "null";
    case UNA_BACKEND_WASAPI: return "WASAPI";
    case UNA_BACKEND_COREAUDIO: return "CoreAudio";
    case UNA_BACKEND_AAUDIO: return "AAudio";
    case UNA_BACKEND_OPENSLES: return "OpenSL ES";
    case UNA_BACKEND_ALSA: return "ALSA";
    case UNA_BACKEND_PIPEWIRE: return "PipeWire";
    default: return "none";
    }
}

void SleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

double Percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(p * (v.size() - 1))];
}

// ── Raw device mode ────────────────────────────────────────────────

struct CallbackRec {
    int64_t nowNs;
    int64_t presentNs;
    int64_t frame; // frames rendered before this callback
    int frames;
};

class Tone final : public DeviceCallback {
public:
    explicit Tone(size_t capacity) { recs.resize(capacity); }

    void OnRender(float* out, int frames, int channels, int64_t presentNs) override {
        const int64_t now = HostTimeNs();
        if (rate_ <= 0) rate_ = 48000;
        const float amp = silent_ ? 0.0f : 0.15f;
        const double inc = 2.0 * 3.14159265358979 * 440.0 / rate_;
        for (int i = 0; i < frames; ++i) {
            const float s = amp * static_cast<float>(std::sin(phase_));
            phase_ += inc;
            if (phase_ > 6.283185307179586) phase_ -= 6.283185307179586;
            for (int c = 0; c < channels; ++c) out[i * channels + c] = s;
        }
        const int64_t n = callbacks.load(std::memory_order_relaxed);
        if (n < static_cast<int64_t>(recs.size())) recs[static_cast<size_t>(n)] = {now, presentNs, frame_, frames};
        frame_ += frames;
        callbacks.store(n + 1, std::memory_order_release);
    }
    void OnDeviceChanged(const DeviceInfo& info) override {
        rate_ = info.sampleRate;
        changes.fetch_add(1);
        std::printf("device changed: %d Hz, %d ch, %d frames\n", info.sampleRate, info.channels, info.bufferFrames);
    }

    int rate_ = 0;
    bool silent_ = (std::getenv("UNAUDIO_PROBE_SILENT") && std::strcmp(std::getenv("UNAUDIO_PROBE_SILENT"), "1") == 0);
    double phase_ = 0.0;
    int64_t frame_ = 0;
    std::atomic<int64_t> callbacks{0};
    std::atomic<int> changes{0};
    std::vector<CallbackRec> recs;
};

int RunDevice(int argc, char** argv) {
    const double seconds = argc > 1 ? std::atof(argv[1]) : 2.0;
    DeviceConfig cfg;
    cfg.bufferFrames = argc > 2 ? std::atoi(argv[2]) : 0;
    cfg.exclusive = argc > 3 && std::atoi(argv[3]) != 0;
    const bool useNull = argc > 4 && std::strcmp(argv[4], "null") == 0;
    const int restartMs = argc > 5 ? std::atoi(argv[5]) : 0;
    int64_t restartAt = -1;

    auto dev = useNull ? CreateNullDevice() : CreatePlatformDevice();
    if (!dev) { std::printf("no device backend\n"); return 2; }
    Tone tone(static_cast<size_t>(seconds * 4000) + 1024); // up to 4 kHz callbacks
    if (!dev->Open(cfg, &tone)) { std::printf("Open failed\n"); return 3; }
    const DeviceInfo info = dev->Info();
    tone.rate_ = info.sampleRate;
    std::printf("backend=%d (%s) rate=%d ch=%d period=%d latency=%d frames (%.2f ms) exclusive=%d\n", info.backend,
                BackendName(info.backend), info.sampleRate, info.channels, info.bufferFrames, info.latencyFrames,
                info.sampleRate ? info.latencyFrames * 1000.0 / info.sampleRate : 0.0, info.exclusive ? 1 : 0);
    if (!dev->Start()) { std::printf("Start failed\n"); return 4; }
    SleepMs(static_cast<int>(seconds * 1000));
    dev->Stop();
    if (restartMs > 0) {
        // Like una_set_suspended: the frame count continues, presentation does not.
        restartAt = tone.callbacks.load(std::memory_order_acquire);
        SleepMs(restartMs);
        if (!dev->Start()) { std::printf("restart failed\n"); return 4; }
        SleepMs(2000);
        dev->Stop();
    }
    const DeviceInfo after = dev->Info(); // AAudio refines the latency from its timestamps
    dev->Close();

    const int64_t count = std::min<int64_t>(tone.callbacks.load(std::memory_order_acquire),
                                            static_cast<int64_t>(tone.recs.size()));
    const int rate = after.sampleRate > 0 ? after.sampleRate : 48000;
    int minFrames = 0, maxFrames = 0, unknown = 0, anchorMoves = 0;
    double maxMoveMs = 0.0;
    int64_t lastMoveIndex = -1, lastMoveBeforeRestart = -1;
    std::vector<double> gaps;
    for (int64_t i = 0; i < count; ++i) {
        const CallbackRec& r = tone.recs[static_cast<size_t>(i)];
        if (minFrames == 0 || r.frames < minFrames) minFrames = r.frames;
        if (r.frames > maxFrames) maxFrames = r.frames;
        if (i > 0) gaps.push_back((r.nowNs - tone.recs[static_cast<size_t>(i - 1)].nowNs) * 1e-6);
        if (r.presentNs <= 0) { ++unknown; continue; }
        if (i == 0 || tone.recs[static_cast<size_t>(i - 1)].presentNs <= 0) continue;
        // Host time of frame 0 implied by this callback vs the previous one.
        const CallbackRec& p = tone.recs[static_cast<size_t>(i - 1)];
        const double anchor = r.presentNs - r.frame * 1e9 / rate;
        const double prevAnchor = p.presentNs - p.frame * 1e9 / rate;
        const double moveMs = std::fabs(anchor - prevAnchor) * 1e-6;
        if (i == restartAt) {
            std::printf("  restart: anchor moved %+.2f ms at callback %lld (t=%.3f s)\n", (anchor - prevAnchor) * 1e-6,
                        (long long)i, (r.nowNs - tone.recs[0].nowNs) * 1e-9);
            lastMoveIndex = i;
            continue;
        }
        if (moveMs > 0.5) {
            ++anchorMoves;
            lastMoveIndex = i;
            if (restartAt < 0 || i < restartAt) lastMoveBeforeRestart = i;
            if (anchorMoves <= 8)
                std::printf("  anchor moved %+.2f ms at callback %lld (t=%.3f s)\n", (anchor - prevAnchor) * 1e-6,
                            (long long)i, (r.nowNs - tone.recs[0].nowNs) * 1e-9);
        }
        if (moveMs > maxMoveMs) maxMoveMs = moveMs;
    }
    // presentNs - now once the anchor stopped moving.
    std::vector<double> lat;
    for (int64_t i = lastMoveIndex < 0 ? 0 : lastMoveIndex; i < count; ++i) {
        const CallbackRec& r = tone.recs[static_cast<size_t>(i)];
        if (r.presentNs > 0) lat.push_back((r.presentNs - r.nowNs) * 1e-6);
    }

    const int64_t frames = tone.frame_;
    std::printf("callbacks=%lld frames=%lld (expected ~%.0f) per-callback=[%d..%d] gap ms p50=%.2f p99=%.2f max=%.2f\n",
                (long long)tone.callbacks.load(), (long long)frames,
                (seconds + (restartMs > 0 ? 2.0 : 0.0)) * info.sampleRate, minFrames, maxFrames,
                Percentile(gaps, 0.5), Percentile(gaps, 0.99), Percentile(gaps, 1.0));
    std::printf("latency from timestamps: %d frames (%.2f ms)\n", after.latencyFrames,
                after.latencyFrames * 1000.0 / rate);
    std::printf("presentNs unknown in %d callbacks; anchor moved %d times (max %.2f ms)\n", unknown, anchorMoves,
                maxMoveMs);
    // Until the first confirmed timestamp every callback is now + lead, so the
    // anchor jitters with callback timing; the last move marks the switch.
    auto secondsBetween = [&](int64_t from, int64_t to) {
        if (from < 0 || to < from || to >= count) return 0.0;
        return (tone.recs[static_cast<size_t>(to)].nowNs - tone.recs[static_cast<size_t>(from)].nowNs) * 1e-9;
    };
    if (lastMoveBeforeRestart < 0)
        std::printf("anchor settled at the first callback");
    else
        std::printf("anchor settled %.3f s after start", secondsBetween(0, lastMoveBeforeRestart));
    if (restartAt >= 0 && lastMoveIndex >= restartAt)
        std::printf(", %.3f s after restart", secondsBetween(restartAt, lastMoveIndex));
    std::printf("\n");
    if (!lat.empty())
        std::printf("present-now latency ms (steady): min=%.2f p50=%.2f max=%.2f over %zu callbacks\n",
                    Percentile(lat, 0.0), Percentile(lat, 0.5), Percentile(lat, 1.0), lat.size());
    else
        std::printf("present-now latency: not reported\n");
    return tone.callbacks.load() > 0 ? 0 : 5;
}

// ── Engine mode ────────────────────────────────────────────────────

std::vector<uint8_t> MakeToneWav(int rate, int seconds) {
    const int frames = rate * seconds;
    std::vector<uint8_t> w(44 + static_cast<size_t>(frames) * 4);
    auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&w[o], &v, 4); };
    auto put16 = [&](size_t o, uint16_t v) { std::memcpy(&w[o], &v, 2); };
    std::memcpy(&w[0], "RIFF", 4);
    put32(4, static_cast<uint32_t>(w.size() - 8));
    std::memcpy(&w[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);
    put16(22, 2);
    put32(24, static_cast<uint32_t>(rate));
    put32(28, static_cast<uint32_t>(rate * 4));
    put16(32, 4);
    put16(34, 16);
    std::memcpy(&w[36], "data", 4);
    put32(40, static_cast<uint32_t>(frames * 4));
    for (int i = 0; i < frames; ++i) {
        const int16_t s = static_cast<int16_t>(5000.0 * std::sin(2.0 * 3.14159265358979 * 440.0 * i / rate));
        std::memcpy(&w[44 + static_cast<size_t>(i) * 4], &s, 2);
        std::memcpy(&w[46 + static_cast<size_t>(i) * 4], &s, 2);
    }
    return w;
}

struct ClockSample {
    una_clock clock;
    double voiceAudible; // source frame
    int voiceState;
};

int failures = 0;
void Check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

// Samples the clock every 5 ms and reports how evenly the audible frame advances.
std::vector<ClockSample> SampleClock(una_voice voice, double seconds) {
    std::vector<ClockSample> out;
    out.reserve(static_cast<size_t>(seconds * 200) + 16);
    const int64_t until = una_host_time_ns() + static_cast<int64_t>(seconds * 1e9);
    while (una_host_time_ns() < until) {
        ClockSample s{};
        una_get_clock(&s.clock);
        una_voice_timing t{};
        una_voice_get_timing(voice, s.clock.host_ns, &t);
        s.voiceAudible = t.audible_frame;
        s.voiceState = t.state;
        out.push_back(s);
        una_update();
        SleepMs(5);
    }
    return out;
}

struct ClockReport {
    double ppm = 0, jitterMaxMs = 0, jitterP99Ms = 0, lagMinMs = 0, lagMaxMs = 0, lagP50Ms = 0;
    int backwards = 0;
    int64_t discontinuities = 0;
    bool valid = false; // enough samples to judge
};

// Steady state = samples from the last one taken before `skipSeconds` onwards.
ClockReport Analyze(const std::vector<ClockSample>& v, double skipSeconds) {
    ClockReport r;
    if (v.empty()) return r;
    const int rate = v.front().clock.sample_rate;
    const int64_t t0 = v.front().clock.host_ns;
    std::vector<double> jitter, lag;
    size_t first = 0;
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].clock.host_ns - t0 < static_cast<int64_t>(skipSeconds * 1e9)) first = i;
    if (v.size() - first < 3) return r;
    r.valid = true;
    r.discontinuities = v.back().clock.discontinuities - v[first].clock.discontinuities;
    for (size_t i = first + 1; i < v.size(); ++i) {
        const una_clock& a = v[i - 1].clock;
        const una_clock& b = v[i].clock;
        if (b.discontinuities != a.discontinuities) continue;
        const double expected = (b.host_ns - a.host_ns) * 1e-9 * rate;
        const double got = b.audible_frame - a.audible_frame;
        if (got < 0) ++r.backwards;
        jitter.push_back(std::fabs(got - expected) * 1000.0 / rate);
        lag.push_back((b.mix_frame - b.audible_frame) * 1000.0 / rate);
    }
    const una_clock& a = v[first].clock;
    const una_clock& b = v.back().clock;
    const double expected = (b.host_ns - a.host_ns) * 1e-9 * rate;
    if (expected > 0) r.ppm = ((b.audible_frame - a.audible_frame) / expected - 1.0) * 1e6;
    r.jitterMaxMs = Percentile(jitter, 1.0);
    r.jitterP99Ms = Percentile(jitter, 0.99);
    r.lagMinMs = Percentile(lag, 0.0);
    r.lagP50Ms = Percentile(lag, 0.5);
    r.lagMaxMs = Percentile(lag, 1.0);
    return r;
}

void PrintReport(const char* label, const ClockReport& r) {
    std::printf("%s: audible rate %+.0f ppm vs nominal, step error max=%.3f ms p99=%.3f ms, backwards=%d, "
                "mix-audible lag ms min=%.2f p50=%.2f max=%.2f, discontinuities=%lld\n",
                label, r.ppm, r.jitterMaxMs, r.jitterP99Ms, r.backwards, r.lagMinMs, r.lagP50Ms, r.lagMaxMs,
                (long long)r.discontinuities);
}

int RunEngine(int argc, char** argv) {
    const double seconds = argc > 2 ? std::atof(argv[2]) : 5.0;
    const char* path = argc > 3 && std::strcmp(argv[3], "-") != 0 ? argv[3] : nullptr;
    const int suspendMs = argc > 4 ? std::atoi(argv[4]) : 1000;

    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    cfg.sample_rate = argc > 5 ? std::atoi(argv[5]) : 0; // non-native: the backend resamples
    const int64_t initStart = una_host_time_ns();
    const int rc = una_init(&cfg);
    if (rc != UNA_OK) { std::printf("una_init failed: %d\n", rc); return 3; }
    if (const char* sil = std::getenv("UNAUDIO_PROBE_SILENT"); sil && std::strcmp(sil, "1") == 0) {
        una_set_master_volume(0.0f, 0.0f);
    }
    una_device_info di{};
    una_get_device_info(&di);
    std::printf("engine: backend=%d (%s) rate=%d ch=%d period=%d latency=%d frames (%.2f ms) exclusive=%d "
                "init=%.1f ms\n",
                di.backend, BackendName(di.backend), di.sample_rate, di.channels, di.buffer_frames, di.latency_frames,
                di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0, di.exclusive,
                (una_host_time_ns() - initStart) * 1e-6);

    una_clip_params cp{};
    cp.struct_size = sizeof(cp);
    cp.mode = UNA_LOAD_DECODE;
    una_clip clip = 0;
    std::vector<uint8_t> wav;
    if (path) {
        if (una_clip_load_file(path, &cp, &clip) != UNA_OK) { std::printf("load %s failed\n", path); return 6; }
    } else {
        wav = MakeToneWav(48000, 2);
        una_clip_load_memory(wav.data(), static_cast<int64_t>(wav.size()), &cp, &clip);
    }
    una_clip_info ci{};
    const int64_t loadStart = una_host_time_ns();
    while (una_clip_get_info(clip, &ci), ci.state != UNA_CLIP_LOADED && ci.state != UNA_CLIP_FAILED &&
                                             una_host_time_ns() - loadStart < 5000000000LL)
        SleepMs(1);
    std::printf("clip %s: state=%d source=%d Hz %d ch, stored=%d Hz %d ch, %lld frames (%.2f s), load %.1f ms\n",
                path ? path : "<generated 48 kHz tone>", ci.state, ci.source_rate, ci.source_channels,
                ci.stored_rate, ci.channels, (long long)ci.total_frames, ci.length_seconds,
                (una_host_time_ns() - loadStart) * 1e-6);
    Check(ci.state == UNA_CLIP_LOADED, "clip decoded");
    Check(ci.stored_rate == di.sample_rate, "clip resampled to the device rate");

    una_play_params pp{};
    pp.struct_size = sizeof(pp);
    pp.volume = 0.5f;
    pp.pitch = 1.0f;
    pp.loop = 1;
    una_voice voice = 0;
    Check(una_voice_play(clip, &pp, &voice) == UNA_OK, "voice_play");

    const std::vector<ClockSample> run = SampleClock(voice, seconds);
    const ClockReport rep = Analyze(run, 1.0);
    if (!rep.valid) {
        Check(false, "clock sampled during the run");
        std::printf("ENGINE PROBE FAILED\n");
        una_shutdown();
        return 7;
    }
    PrintReport("clock (after 1 s)", rep);
    std::printf("clock: first anchor discontinuities=%lld callbacks=%lld fps=%.2f\n",
                (long long)run.front().clock.discontinuities, (long long)run.back().clock.callbacks,
                run.back().clock.frames_per_second);
    Check(run.back().voiceState == UNA_VOICE_PLAYING, "voice playing");
    Check(rep.backwards == 0, "audible frame never moves backwards");
    Check(std::fabs(rep.ppm) < 2000.0, "audible clock rate within 0.2% of nominal");
    Check(rep.discontinuities == 0, "no clock discontinuity in steady state");
    Check(rep.lagMinMs >= 0.0 && rep.lagP50Ms > 0.0, "audible frame stays behind the mix head");

    // Suspend: the timeline freezes; resume: it moves again after one re-anchor.
    una_clock before{}, frozenA{}, frozenB{}, resumed{};
    una_get_clock(&before);
    Check(una_set_suspended(1) == UNA_OK && una_is_suspended() == 1, "suspend");
    SleepMs(100);
    una_get_clock(&frozenA);
    una_voice_timing vtA{}, vtB{};
    una_voice_get_timing(voice, 0, &vtA);
    SleepMs(suspendMs);
    una_get_clock(&frozenB);
    una_voice_get_timing(voice, 0, &vtB);
    std::printf("suspended: mix_frame %lld -> %lld, audible %.1f -> %.1f, voice %.1f -> %.1f\n",
                (long long)frozenA.mix_frame, (long long)frozenB.mix_frame, frozenA.audible_frame,
                frozenB.audible_frame, vtA.audible_frame, vtB.audible_frame);
    Check(frozenA.mix_frame == frozenB.mix_frame, "mix head frozen while suspended");
    const int64_t resumeAt = una_host_time_ns();
    Check(una_set_suspended(0) == UNA_OK && una_is_suspended() == 0, "resume");
    std::printf("resume took %.1f ms\n", (una_host_time_ns() - resumeAt) * 1e-6);
    const std::vector<ClockSample> after = SampleClock(voice, 2.0);
    una_get_clock(&resumed);
    const ClockReport rep2 = Analyze(after, 0.5);
    PrintReport("clock after resume (after 0.5 s)", rep2);
    std::printf("resume: mix_frame advanced %lld frames in %.2f s, discontinuities %lld -> %lld\n",
                (long long)(resumed.mix_frame - frozenB.mix_frame), (resumed.host_ns - resumeAt) * 1e-9,
                (long long)before.discontinuities, (long long)resumed.discontinuities);
    Check(resumed.mix_frame > frozenB.mix_frame + di.sample_rate, "mix head advances after resume");
    Check(after.back().voiceState == UNA_VOICE_PLAYING, "voice still playing after resume");
    Check(rep2.valid && rep2.backwards == 0 && rep2.discontinuities == 0, "clock steady after resume");

    una_stats st{};
    una_get_stats(&st);
    std::printf("stats: callbacks=%lld frames=%lld starved=%lld xruns=%lld dropped=%lld late=%lld voices=%d cpu=%.3f "
                "peak=%.3f out-peak L=%.3f R=%.3f\n",
                (long long)st.callbacks, (long long)st.frames_rendered, (long long)st.starved_frames,
                (long long)st.device_xruns, (long long)st.dropped_commands, (long long)st.late_commands,
                st.active_voices, st.cpu_load, st.cpu_load_peak, st.peak_left, st.peak_right);
    Check(st.starved_frames == 0, "no starved frames");

    una_voice_stop(voice, 0, 0.0f);
    una_clip_release(clip);
    una_shutdown();
    std::printf("%s (%d failed)\n", failures ? "ENGINE PROBE FAILED" : "ENGINE PROBE OK", failures);
    return failures ? 1 : 0;
}

// ── Field benchmark mode ───────────────────────────────────────────
// Usage: una_device_probe field [seconds=30] [fixture_dir|-] [buffer_frames=0] [exclusive=0]
// Measures:
//   1. Decode throughput (time-to-Ready, full decode ms & real-time multiplier)
//      and stream open + refill throughput across OGG/MP3/FLAC/WAV fixtures.
//   2. First-sound latency: Play() call -> callback mix & speaker presentation
//      over 20 trials, plus PlayScheduled() sample accuracy.
//   3. Sustained playback drift, step jitter, output latency, CPU load and
//      starved/underrun frames while streaming BGM + periodic hit SFX bursts.

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 0) { std::fclose(f); return false; }
    out.resize(static_cast<size_t>(sz));
    const size_t n = std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    return n == out.size();
}

int RunField(int argc, char** argv) {
    const double seconds = argc > 2 ? std::atof(argv[2]) : 30.0;
    const char* fixDir = (argc > 3 && std::strcmp(argv[3], "-") != 0) ? argv[3] : nullptr;
    const int reqBuf = argc > 4 ? std::atoi(argv[4]) : 0;
    const int reqExcl = argc > 5 ? std::atoi(argv[5]) : 0;

    // 1. Decode & Stream throughput on Manual device (hardware-independent).
    struct FixItem { const char* name; const char* file; bool isBgm; };
    const FixItem items[] = {
        {"ogg_48k_120s", "bgm_48k_120s.ogg", true},
        {"ogg_44k_120s", "bgm_44k_120s.ogg", true},
        {"mp3_44k_120s", "bgm_44k_120s.mp3", true},
        {"flac_48k_120s", "bgm_48k_120s.flac", true},
        {"wav_48k_120s", "bgm_48k_120s.wav", true},
        {"sfx_ogg_0.5s", "hit_48k.ogg", false},
        {"sfx_mp3_0.5s", "hit_48k.mp3", false},
        {"sfx_flac_0.5s", "hit_48k.flac", false},
        {"sfx_wav_0.5s", "hit_48k.wav", false},
    };

    std::vector<uint8_t> bgmBytes;
    std::vector<uint8_t> sfxBytes;
    if (fixDir) {
        una_config mcfg{};
        mcfg.struct_size = sizeof(mcfg);
        mcfg.device_type = UNA_DEVICE_MANUAL;
        mcfg.sample_rate = 48000;
        mcfg.buffer_frames = 256;
        if (una_init(&mcfg) != UNA_OK) { std::printf("manual init failed\n"); return 3; }
        std::printf("=== DECODE BENCH (target=48000 Hz, Int16) ===\n");
        for (const auto& it : items) {
            std::vector<uint8_t> bytes;
            const std::string full = std::string(fixDir) + "/" + it.file;
            if (!ReadWholeFile(full, bytes)) continue;
            if (std::strcmp(it.name, "ogg_48k_120s") == 0) bgmBytes = bytes;
            if (std::strcmp(it.name, "sfx_ogg_0.5s") == 0) sfxBytes = bytes;

            una_clip_params cp{};
            cp.struct_size = sizeof(cp);
            cp.mode = UNA_LOAD_DECODE;
            cp.sample_format = UNA_SAMPLE_INT16;
            cp.flags = UNA_CLIP_FLAG_BORROW;
            una_clip c = 0;
            const int64_t t0 = HostTimeNs();
            if (una_clip_load_memory(bytes.data(), static_cast<int64_t>(bytes.size()), &cp, &c) != UNA_OK) continue;
            int64_t tReady = 0, tLoaded = 0;
            una_clip_info ci{};
            while (HostTimeNs() - t0 < 30000000000LL) {
                una_clip_get_info(c, &ci);
                const int64_t now = HostTimeNs();
                if (tReady == 0 && (ci.state == UNA_CLIP_READY || ci.state == UNA_CLIP_LOADED)) tReady = now;
                if (ci.state == UNA_CLIP_LOADED || ci.state == UNA_CLIP_FAILED) { tLoaded = now; break; }
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            const double readyMs = tReady > 0 ? (tReady - t0) * 1e-6 : -1.0;
            const double loadMs = tLoaded > 0 ? (tLoaded - t0) * 1e-6 : -1.0;
            const double rtf = (loadMs > 0.0 && ci.length_seconds > 0.0) ? (ci.length_seconds / (loadMs * 1e-3)) : 0.0;
            // Also measure stream open time for BGM tracks.
            double streamOpenMs = -1.0;
            int64_t streamMem = 0;
            if (it.isBgm) {
                una_clip_params sp{};
                sp.struct_size = sizeof(sp);
                sp.mode = UNA_LOAD_STREAM;
                sp.flags = UNA_CLIP_FLAG_BORROW;
                una_clip sc = 0;
                const int64_t st0 = HostTimeNs();
                if (una_clip_load_memory(bytes.data(), static_cast<int64_t>(bytes.size()), &sp, &sc) == UNA_OK) {
                    una_clip_info sci{};
                    while (HostTimeNs() - st0 < 5000000000LL) {
                        una_clip_get_info(sc, &sci);
                        if (sci.state == UNA_CLIP_LOADED || sci.state == UNA_CLIP_FAILED) break;
                        std::this_thread::sleep_for(std::chrono::microseconds(100));
                    }
                    streamOpenMs = (HostTimeNs() - st0) * 1e-6;
                    streamMem = sci.memory_bytes;
                    una_clip_release(sc);
                    una_update();
                }
            }
            std::printf("DECODE_JSON {\"name\":\"%s\",\"bytes\":%zu,\"src_rate\":%d,\"stored_rate\":%d,\"ch\":%d,"
                        "\"dur_s\":%.3f,\"ready_ms\":%.3f,\"decode_ms\":%.3f,\"rtf\":%.1f,"
                        "\"pcm_bytes\":%lld,\"stream_open_ms\":%.3f,\"stream_mem\":%lld,\"ok\":%s}\n",
                        it.name, bytes.size(), ci.source_rate, ci.stored_rate, ci.channels, ci.length_seconds,
                        readyMs, loadMs, rtf, (long long)ci.memory_bytes, streamOpenMs, (long long)streamMem,
                        ci.state == UNA_CLIP_LOADED ? "true" : "false");
            una_clip_release(c);
            una_update();
        }
        una_shutdown();
    }
    if (bgmBytes.empty()) bgmBytes = MakeToneWav(48000, 4);
    if (sfxBytes.empty()) sfxBytes = MakeToneWav(48000, 1);

    // 2. Live platform device: first-sound latency + scheduled precision + long-run drift/underrun.
    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    cfg.buffer_frames = reqBuf;
    cfg.exclusive = reqExcl;
    const int64_t initStart = HostTimeNs();
    const int rc = una_init(&cfg);
    if (rc != UNA_OK) { std::printf("una_init failed: %d\n", rc); return 3; }
    if (const char* sil = std::getenv("UNAUDIO_PROBE_SILENT"); sil && std::strcmp(sil, "1") == 0) {
        una_set_master_volume(0.0f, 0.0f);
    }
    const double initMs = (HostTimeNs() - initStart) * 1e-6;

    // Wait briefly so AAudio / PipeWire / ALSA settle first real timestamp & latency.
    SleepMs(400);
    una_update();
    una_device_info di{};
    una_get_device_info(&di);
    std::printf("=== LIVE DEVICE ===\n");
    std::printf("DEVICE_JSON {\"backend\":\"%s\",\"backend_id\":%d,\"rate\":%d,\"ch\":%d,\"period\":%d,"
                "\"period_ms\":%.3f,\"latency_frames\":%d,\"latency_ms\":%.3f,\"exclusive\":%d,\"init_ms\":%.2f}\n",
                BackendName(di.backend), di.backend, di.sample_rate, di.channels, di.buffer_frames,
                di.sample_rate ? di.buffer_frames * 1000.0 / di.sample_rate : 0.0, di.latency_frames,
                di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0, di.exclusive, initMs);

    una_clip_params bgmP{};
    bgmP.struct_size = sizeof(bgmP);
    bgmP.mode = UNA_LOAD_STREAM;
    una_clip bgmClip = 0;
    una_clip_load_memory(bgmBytes.data(), static_cast<int64_t>(bgmBytes.size()), &bgmP, &bgmClip);

    una_clip_params sfxP{};
    sfxP.struct_size = sizeof(sfxP);
    sfxP.mode = UNA_LOAD_DECODE;
    sfxP.sample_format = UNA_SAMPLE_INT16;
    una_clip sfxClip = 0;
    una_clip_load_memory(sfxBytes.data(), static_cast<int64_t>(sfxBytes.size()), &sfxP, &sfxClip);

    una_clip_info bi{}, si{};
    for (int i = 0; i < 5000; ++i) {
        una_clip_get_info(bgmClip, &bi);
        una_clip_get_info(sfxClip, &si);
        if (bi.state == UNA_CLIP_LOADED && si.state == UNA_CLIP_LOADED) break;
        SleepMs(1);
    }
    Check(bi.state == UNA_CLIP_LOADED, "bgm stream loaded");
    Check(si.state == UNA_CLIP_LOADED, "sfx decode loaded");

    // 2a. First-sound latency over 20 immediate Play() trials.
    std::vector<double> callToSpeakerMs, callToMixMs;
    int schedExactCount = 0;
    const int kTrials = 20;
    for (int trial = 0; trial < kTrials; ++trial) {
        // Drain pending events first.
        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}

        una_clock cBefore{};
        una_get_clock(&cBefore);
        const int64_t tCall = una_host_time_ns();
        una_play_params pp{};
        pp.struct_size = sizeof(pp);
        pp.volume = 0.05f;
        pp.pitch = 1.0f;
        una_voice v = 0;
        if (una_voice_play(sfxClip, &pp, &v) != UNA_OK) continue;

        int64_t startedDsp = -1;
        const int64_t deadline = tCall + 1000000000LL;
        while (una_host_time_ns() < deadline && startedDsp < 0) {
            const int n = una_poll_events(evBuf, 64);
            for (int k = 0; k < n; ++k) {
                if (evBuf[k].type == UNA_EVENT_VOICE_STARTED && evBuf[k].handle == v) {
                    startedDsp = evBuf[k].dsp_frame;
                    break;
                }
            }
            if (startedDsp < 0) std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
        if (startedDsp >= 0) {
            una_clock cAfter{};
            una_get_clock(&cAfter);
            const double nsPerFrame = cAfter.frames_per_second > 0.0 ? 1e9 / cAfter.frames_per_second
                                                                      : (1e9 / di.sample_rate);
            const double startHostNs = cAfter.anchor_host_ns + (startedDsp - cAfter.anchor_frame) * nsPerFrame;
            callToSpeakerMs.push_back((startHostNs - tCall) * 1e-6);
            callToMixMs.push_back((startedDsp - cBefore.mix_frame) * 1000.0 / di.sample_rate);
        }
        una_voice_stop(v, 0, 0.0f);
        una_update();
        SleepMs(35);
    }

    // 2b. Sample-exact scheduled accuracy over 10 trials.
    for (int trial = 0; trial < 10; ++trial) {
        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}
        una_clock ck{};
        una_get_clock(&ck);
        const int64_t targetDsp = ck.mix_frame + static_cast<int64_t>(di.sample_rate * 0.04) + (trial * 13);
        una_play_params pp{};
        pp.struct_size = sizeof(pp);
        pp.volume = 0.05f;
        pp.pitch = 1.0f;
        pp.start_dsp_frame = targetDsp;
        una_voice v = 0;
        if (una_voice_play(sfxClip, &pp, &v) != UNA_OK) continue;
        int64_t startedDsp = -1;
        const int64_t deadline = una_host_time_ns() + 1000000000LL;
        while (una_host_time_ns() < deadline && startedDsp < 0) {
            const int n = una_poll_events(evBuf, 64);
            for (int k = 0; k < n; ++k) {
                if (evBuf[k].type == UNA_EVENT_VOICE_STARTED && evBuf[k].handle == v) {
                    startedDsp = evBuf[k].dsp_frame;
                    break;
                }
            }
            if (startedDsp < 0) std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        if (startedDsp == targetDsp) ++schedExactCount;
        una_voice_stop(v, 0, 0.0f);
        una_update();
        SleepMs(15);
    }

    // Note: call_to_reported_present_* is derived from backend presentation timestamps + scheduling
    // delay (NOT acoustic loopback). See `una_device_probe loopback` for end-to-end loopback tests.
    std::printf("FIRST_SOUND_JSON {\"trials\":%zu,\"reported_present_min_ms\":%.2f,\"reported_present_p50_ms\":%.2f,"
                "\"reported_present_p99_ms\":%.2f,\"reported_present_max_ms\":%.2f,"
                "\"call_to_mix_p50_ms\":%.2f,\"call_to_mix_max_ms\":%.2f,\"sched_exact\":%d,\"sched_total\":10}\n",
                callToSpeakerMs.size(), Percentile(callToSpeakerMs, 0.0), Percentile(callToSpeakerMs, 0.5),
                Percentile(callToSpeakerMs, 0.99), Percentile(callToSpeakerMs, 1.0),
                Percentile(callToMixMs, 0.5), Percentile(callToMixMs, 1.0), schedExactCount);
    Check(schedExactCount == 10, "scheduled playback 10/10 sample-exact");

    // 3. Long-run streaming BGM + optional extra looping voices + periodic hit SFX bursts (4/sec).
    una_play_params bgmPlay{};
    bgmPlay.struct_size = sizeof(bgmPlay);
    bgmPlay.volume = 0.25f;
    bgmPlay.pitch = 1.0f;
    bgmPlay.loop = 1;
    una_voice bgmVoice = 0;
    Check(una_voice_play(bgmClip, &bgmPlay, &bgmVoice) == UNA_OK, "bgm stream play");

    const int extraVoices = std::getenv("UNAUDIO_PROBE_VOICES") ? std::atoi(std::getenv("UNAUDIO_PROBE_VOICES")) : 0;
    std::vector<una_voice> bgVoices;
    for (int ev = 0; ev < extraVoices; ++ev) {
        una_play_params ep{};
        ep.struct_size = sizeof(ep);
        ep.volume = 0.01f;
        ep.pitch = (ev % 4 == 0) ? 1.0f : (0.95f + 0.02f * (ev % 5));
        ep.loop = 1;
        una_voice v = 0;
        if (una_voice_play(sfxClip, &ep, &v) == UNA_OK) bgVoices.push_back(v);
    }

    std::vector<ClockSample> samples;
    samples.reserve(static_cast<size_t>(std::min<double>(seconds * 100.0, 200000.0)) + 64);
    double cpuSum = 0.0, cpuPeak = 0.0;
    int cpuSamples = 0, sfxFired = 0;
    const int sampleIntervalMs = seconds > 180.0 ? 50 : 10;
    const int64_t tStart = una_host_time_ns();
    const int64_t tEnd = tStart + static_cast<int64_t>(seconds * 1e9);
    int64_t nextHit = tStart + 250000000LL;
    int64_t nextProgress = tStart + 60000000000LL;
    while (una_host_time_ns() < tEnd) {
        const int64_t now = una_host_time_ns();
        if (now >= nextHit) {
            una_play_params hp{};
            hp.struct_size = sizeof(hp);
            hp.volume = 0.08f;
            hp.pitch = 1.0f;
            una_voice hv = 0;
            if (una_voice_play(sfxClip, &hp, &hv) == UNA_OK) ++sfxFired;
            nextHit += 250000000LL;
        }
        ClockSample s{};
        una_get_clock(&s.clock);
        una_voice_timing vt{};
        una_voice_get_timing(bgmVoice, s.clock.host_ns, &vt);
        s.voiceAudible = vt.audible_frame;
        s.voiceState = vt.state;
        samples.push_back(s);

        una_stats st{};
        una_get_stats(&st);
        cpuSum += st.cpu_load;
        if (st.cpu_load_peak > cpuPeak) cpuPeak = st.cpu_load_peak;
        ++cpuSamples;

        if (seconds >= 120.0 && now >= nextProgress) {
            std::printf("SOAK_PROGRESS elapsed_s=%.0f callbacks=%lld xruns=%lld starved=%lld disc=%lld voices=%d cpu_peak=%.2f%%\n",
                        (now - tStart) * 1e-9, (long long)st.callbacks, (long long)st.device_xruns,
                        (long long)st.starved_frames, (long long)s.clock.discontinuities, st.active_voices,
                        cpuPeak * 100.0);
            std::fflush(stdout);
            nextProgress += 60000000000LL;
        }

        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}
        una_update();
        SleepMs(sampleIntervalMs);
    }

    const ClockReport rep = Analyze(samples, std::min(2.0, seconds * 0.2));
    una_stats finalSt{};
    una_get_stats(&finalSt);
    una_get_device_info(&di);
    std::printf("LONGRUN_JSON {\"duration_s\":%.1f,\"extra_voices\":%d,\"sfx_fired\":%d,\"backend\":\"%s\",\"rate\":%d,\"period\":%d,"
                "\"live_latency_frames\":%d,\"live_latency_ms\":%.2f,\"ppm\":%.1f,"
                "\"dll_step_p99_ms\":%.4f,\"dll_step_max_ms\":%.4f,\"backwards\":%d,"
                "\"lag_min_ms\":%.2f,\"lag_p50_ms\":%.2f,\"lag_max_ms\":%.2f,"
                "\"discontinuities\":%lld,\"callbacks\":%lld,\"device_xruns\":%lld,\"starved\":%lld,\"dropped\":%lld,\"late\":%lld,"
                "\"cpu_avg_pct\":%.3f,\"cpu_peak_pct\":%.3f}\n",
                seconds, static_cast<int>(bgVoices.size()), sfxFired, BackendName(di.backend), di.sample_rate, di.buffer_frames,
                di.latency_frames, di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0,
                rep.ppm, rep.jitterP99Ms, rep.jitterMaxMs, rep.backwards,
                rep.lagMinMs, rep.lagP50Ms, rep.lagMaxMs, (long long)rep.discontinuities,
                (long long)finalSt.callbacks, (long long)finalSt.device_xruns, (long long)finalSt.starved_frames,
                (long long)finalSt.dropped_commands, (long long)finalSt.late_commands,
                cpuSamples > 0 ? (cpuSum / cpuSamples) * 100.0 : 0.0, cpuPeak * 100.0);

    Check(rep.valid, "long-run valid samples");
    Check(rep.backwards == 0, "long-run audible clock monotonic");
    Check(rep.discontinuities == 0, "long-run zero steady discontinuities");
    Check(finalSt.device_xruns == 0, "long-run zero device xruns");
    Check(finalSt.starved_frames == 0, "long-run zero starved frames");
    Check(finalSt.dropped_commands == 0, "long-run zero dropped commands");

    una_stop_all(0.0f);
    una_clip_release(bgmClip);
    una_clip_release(sfxClip);
    una_shutdown();
    std::printf("%s (%d failed)\n", failures ? "FIELD BENCH FAILED" : "FIELD BENCH OK", failures);
    return failures ? 1 : 0;
}

// Exercises F2 disconnect recovery: plays continuously, logs DEVICE_LOST & DEVICE_CHANGED
// events, and verifies callbacks resume after an external client disconnect (e.g. pw-cli destroy).
int RunDisconnect(int argc, char** argv) {
    const double seconds = argc > 2 ? std::atof(argv[2]) : 6.0;
    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    if (una_init(&cfg) != UNA_OK) { std::printf("una_init failed\n"); return 3; }
    if (const char* sil = std::getenv("UNAUDIO_PROBE_SILENT"); sil && std::strcmp(sil, "1") == 0) {
        una_set_master_volume(0.0f, 0.0f);
    }
    una_device_info di{};
    una_get_device_info(&di);
    std::printf("disconnect-probe: initial backend=%d (%s) rate=%d period=%d\n",
                di.backend, BackendName(di.backend), di.sample_rate, di.buffer_frames);
    std::fflush(stdout);

    auto wav = MakeToneWav(48000, 2);
    una_clip_params cp{};
    cp.struct_size = sizeof(cp);
    cp.mode = UNA_LOAD_DECODE;
    una_clip clip = 0;
    una_clip_load_memory(wav.data(), static_cast<int64_t>(wav.size()), &cp, &clip);
    una_clip_info ci{};
    for (int i = 0; i < 1000; ++i) {
        una_clip_get_info(clip, &ci);
        if (ci.state == UNA_CLIP_LOADED) break;
        SleepMs(1);
    }
    una_play_params pp{};
    pp.struct_size = sizeof(pp);
    pp.volume = 0.2f;
    pp.pitch = 1.0f;
    pp.loop = 1;
    una_voice v = 0;
    una_voice_play(clip, &pp, &v);

    int lostEvents = 0;
    int changedEvents = 0;
    int64_t cbAtLost = -1;
    const int64_t tEnd = HostTimeNs() + static_cast<int64_t>(seconds * 1e9);
    while (HostTimeNs() < tEnd) {
        una_event ev[64];
        int n = 0;
        while ((n = una_poll_events(ev, 64)) > 0) {
            for (int i = 0; i < n; ++i) {
                if (ev[i].type == UNA_EVENT_DEVICE_LOST) {
                    ++lostEvents;
                    una_stats st{};
                    una_get_stats(&st);
                    cbAtLost = st.callbacks;
                    std::printf("EVENT UNA_EVENT_DEVICE_LOST at callbacks=%lld\n", (long long)cbAtLost);
                    std::fflush(stdout);
                } else if (ev[i].type == UNA_EVENT_DEVICE_CHANGED) {
                    ++changedEvents;
                    una_device_info ndi{};
                    una_get_device_info(&ndi);
                    std::printf("EVENT UNA_EVENT_DEVICE_CHANGED rate=%lld backend=%d (%s)\n",
                                (long long)ev[i].value, ndi.backend, BackendName(ndi.backend));
                    std::fflush(stdout);
                }
            }
        }
        una_update();
        SleepMs(10);
    }

    una_stats finalSt{};
    una_get_stats(&finalSt);
    una_get_device_info(&di);
    std::printf("DISCONNECT_SUMMARY lost=%d changed=%d cb_at_lost=%lld cb_final=%lld backend=%d (%s)\n",
                lostEvents, changedEvents, (long long)cbAtLost, (long long)finalSt.callbacks,
                di.backend, BackendName(di.backend));

    Check(lostEvents >= 1, "received UNA_EVENT_DEVICE_LOST");
    Check(changedEvents >= 1, "received UNA_EVENT_DEVICE_CHANGED after recovery");
    Check(cbAtLost >= 0 && finalSt.callbacks > cbAtLost + 20, "callbacks resumed after disconnect");

    una_voice_stop(v, 0, 0.0f);
    una_clip_release(clip);
    una_shutdown();
    std::printf("%s (%d failed)\n", failures ? "DISCONNECT PROBE FAILED" : "DISCONNECT PROBE OK", failures);
    return failures ? 1 : 0;
}

#if defined(__linux__) && !defined(__ANDROID__)
// Measures true end-to-end loopback latency (Play() -> UNAudio -> DAC/monitor -> ALSA capture)
// using a short sharp 2 kHz Hann-windowed burst and onset detection.
int RunLoopback(int argc, char** argv) {
    const int trials = argc > 2 ? std::atoi(argv[2]) : 10;
    const char* capDev = argc > 3 ? argv[3] : "default";
    const int reqBuf = argc > 4 ? std::atoi(argv[4]) : 0;

    // Open ALSA capture stream at 48 kHz mono S16 with minimal period (128 frames = 2.67 ms).
    snd_pcm_t* cap = nullptr;
    if (snd_pcm_open(&cap, capDev, SND_PCM_STREAM_CAPTURE, 0) < 0) {
        std::printf("loopback: failed to open ALSA capture device '%s'\n", capDev);
        return 2;
    }
    const unsigned capRate = 48000;
    snd_pcm_hw_params_t* hw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(cap, hw);
    snd_pcm_hw_params_set_access(cap, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(cap, hw, SND_PCM_FORMAT_S16_LE);
    unsigned ch = 1;
    snd_pcm_hw_params_set_channels_near(cap, hw, &ch);
    unsigned rate = capRate;
    int dir = 0;
    snd_pcm_hw_params_set_rate_near(cap, hw, &rate, &dir);
    snd_pcm_uframes_t period = 128;
    snd_pcm_hw_params_set_period_size_near(cap, hw, &period, &dir);
    snd_pcm_uframes_t bufSize = period * 3;
    snd_pcm_hw_params_set_buffer_size_near(cap, hw, &bufSize);
    if (snd_pcm_hw_params(cap, hw) < 0 || snd_pcm_prepare(cap) < 0) {
        snd_pcm_close(cap);
        std::printf("loopback: failed to configure ALSA capture\n");
        return 2;
    }
    snd_pcm_get_params(cap, &bufSize, &period);

    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    cfg.buffer_frames = reqBuf;
    if (una_init(&cfg) != UNA_OK) {
        snd_pcm_close(cap);
        std::printf("loopback: una_init failed\n");
        return 3;
    }
    SleepMs(300);
    una_device_info di{};
    una_get_device_info(&di);

    // Build a 10 ms sharp 2 kHz Hann-windowed burst WAV (high crest factor for crisp onset).
    const int burstFrames = static_cast<int>(rate) / 100; // 10 ms
    std::vector<uint8_t> burstWav(44 + burstFrames * 4);
    auto u32 = [&](size_t o, uint32_t v) { std::memcpy(burstWav.data() + o, &v, 4); };
    auto u16 = [&](size_t o, uint16_t v) { std::memcpy(burstWav.data() + o, &v, 2); };
    std::memcpy(burstWav.data(), "RIFF", 4); u32(4, 36 + burstFrames * 4);
    std::memcpy(burstWav.data() + 8, "WAVEfmt ", 8); u32(16, 16); u16(20, 1); u16(22, 2);
    u32(24, rate); u32(28, rate * 4); u16(32, 4); u16(34, 16);
    std::memcpy(burstWav.data() + 36, "data", 4); u32(40, burstFrames * 4);
    auto* pcm = reinterpret_cast<int16_t*>(burstWav.data() + 44);
    for (int i = 0; i < burstFrames; ++i) {
        const double env = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * i / burstFrames);
        const int16_t s = static_cast<int16_t>(28000.0 * env * std::sin(2.0 * 3.14159265358979 * 2000.0 * i / rate));
        pcm[2 * i] = s;
        pcm[2 * i + 1] = s;
    }

    una_clip_params cp{};
    cp.struct_size = sizeof(cp);
    cp.mode = UNA_LOAD_DECODE;
    una_clip clip = 0;
    una_clip_load_memory(burstWav.data(), static_cast<int64_t>(burstWav.size()), &cp, &clip);
    una_clip_info ci{};
    for (int i = 0; i < 1000; ++i) {
        una_clip_get_info(clip, &ci);
        if (ci.state == UNA_CLIP_LOADED) break;
        SleepMs(1);
    }

    // Background capture thread writes ring of (timestamp_ns_of_first_sample, peak_frame_time_ns).
    std::atomic<bool> capRun{true};
    std::atomic<int64_t> armTimeNs{0};
    std::atomic<int64_t> detectedNs{0};
    std::atomic<double> detectedPeak{0.0};
    std::atomic<double> noiseFloor{0.0};

    std::thread capThread([&] {
        std::vector<int16_t> buf(period * ch);
        double floorSum = 0.0;
        int floorCount = 0;
        while (capRun.load(std::memory_order_acquire)) {
            snd_pcm_sframes_t n = snd_pcm_readi(cap, buf.data(), period);
            if (n < 0) {
                snd_pcm_recover(cap, static_cast<int>(n), 1);
                continue;
            }
            const int64_t readDoneNs = HostTimeNs();
            snd_pcm_sframes_t capDelay = 0;
            if (snd_pcm_delay(cap, &capDelay) < 0 || capDelay < 0) capDelay = static_cast<snd_pcm_sframes_t>(n);
            // Approximate capture host time of buf[0]: readDoneNs minus (n + capDelay) frames.
            const int64_t blockStartNs = readDoneNs - static_cast<int64_t>(n) * 1000000000LL / static_cast<int64_t>(rate);
            const int64_t armed = armTimeNs.load(std::memory_order_acquire);
            if (armed == 0) {
                double pk = 0.0;
                for (snd_pcm_sframes_t i = 0; i < n; ++i) {
                    const double v = std::fabs(buf[static_cast<size_t>(i) * ch]) / 32768.0;
                    if (v > pk) pk = v;
                }
                if (floorCount < 30) {
                    floorSum += pk;
                    ++floorCount;
                    noiseFloor.store(floorSum / floorCount, std::memory_order_relaxed);
                }
            } else if (detectedNs.load(std::memory_order_relaxed) == 0) {
                const double thresh = std::max(0.03, noiseFloor.load(std::memory_order_relaxed) * 6.0);
                for (snd_pcm_sframes_t i = 0; i < n; ++i) {
                    const double v = std::fabs(buf[static_cast<size_t>(i) * ch]) / 32768.0;
                    if (v >= thresh) {
                        const int64_t sampleNs =
                            blockStartNs + static_cast<int64_t>(i) * 1000000000LL / static_cast<int64_t>(rate);
                        if (sampleNs >= armed) {
                            detectedPeak.store(v, std::memory_order_relaxed);
                            detectedNs.store(sampleNs, std::memory_order_release);
                            break;
                        }
                    }
                }
            }
        }
    });

    SleepMs(250); // calibrate noise floor
    std::vector<double> loopbackMs, reportedMs;
    for (int t = 0; t < trials; ++t) {
        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}
        detectedNs.store(0, std::memory_order_relaxed);
        detectedPeak.store(0.0, std::memory_order_relaxed);

        const int64_t tCall = una_host_time_ns();
        armTimeNs.store(tCall, std::memory_order_release);

        una_play_params pp{};
        pp.struct_size = sizeof(pp);
        pp.volume = 0.8f;
        pp.pitch = 1.0f;
        una_voice v = 0;
        una_voice_play(clip, &pp, &v);

        int64_t startedDsp = -1;
        const int64_t deadline = tCall + 350000000LL;
        while (HostTimeNs() < deadline) {
            if (startedDsp < 0) {
                const int n = una_poll_events(evBuf, 64);
                for (int k = 0; k < n; ++k) {
                    if (evBuf[k].type == UNA_EVENT_VOICE_STARTED && evBuf[k].handle == v) startedDsp = evBuf[k].dsp_frame;
                }
            }
            if (detectedNs.load(std::memory_order_acquire) > 0 && startedDsp >= 0) break;
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        armTimeNs.store(0, std::memory_order_release);

        const int64_t hitNs = detectedNs.load(std::memory_order_acquire);
        if (hitNs > 0) {
            loopbackMs.push_back((hitNs - tCall) * 1e-6);
        }
        if (startedDsp >= 0) {
            una_clock ck{};
            una_get_clock(&ck);
            const double nsPerFrame = ck.frames_per_second > 0.0 ? 1e9 / ck.frames_per_second : (1e9 / di.sample_rate);
            const double presentNs = ck.anchor_host_ns + (startedDsp - ck.anchor_frame) * nsPerFrame;
            reportedMs.push_back((presentNs - tCall) * 1e-6);
        }
        una_update();
        SleepMs(250);
    }

    capRun.store(false, std::memory_order_release);
    capThread.join();
    snd_pcm_close(cap);
    una_clip_release(clip);
    una_shutdown();

    std::printf("LOOPBACK_JSON {\"backend\":\"%s\",\"capture_dev\":\"%s\",\"rate\":%u,\"cap_period\":%lu,"
                "\"trials\":%d,\"detected\":%zu,\"noise_floor\":%.4f,"
                "\"loopback_min_ms\":%.2f,\"loopback_p50_ms\":%.2f,\"loopback_max_ms\":%.2f,"
                "\"reported_p50_ms\":%.2f}\n",
                BackendName(di.backend), capDev, rate, static_cast<unsigned long>(period),
                trials, loopbackMs.size(), noiseFloor.load(std::memory_order_relaxed),
                Percentile(loopbackMs, 0.0), Percentile(loopbackMs, 0.5), Percentile(loopbackMs, 1.0),
                Percentile(reportedMs, 0.5));
    return loopbackMs.empty() ? 4 : 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "engine") == 0) return RunEngine(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "field") == 0) return RunField(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "disconnect") == 0) return RunDisconnect(argc, argv);
#if defined(__linux__) && !defined(__ANDROID__)
    if (argc > 1 && std::strcmp(argv[1], "loopback") == 0) return RunLoopback(argc, argv);
#endif
    return RunDevice(argc, argv);
}
