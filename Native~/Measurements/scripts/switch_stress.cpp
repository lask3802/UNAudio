// What happens when the clip being played is changed quickly, and when a voice seeks into a
// part of a clip that is not decoded yet. Uses the public C API only (nothing newer than API
// version 4 as it was when the tool was first written, so that it also builds against the
// library from before a change it is meant to measure), on the Null device (a
// real-time paced output thread whose output is discarded), with the engine's default number
// of decode threads.
//   switch_stress <a.ogg> <b.ogg> [more]      (long Ogg Vorbis files; 120 s ones were used)
// Each "switch" makes another file the target: load it, wait until it is READY, play it, wait
// for VOICE_STARTED. What is done with the target before it, and how soon the next switch
// comes, is the scenario:
//   release  the old voice is stopped at once and the old clip released, then the new one loads
//   fade     the old voice is stopped with a 0.25 s fade and its clip released at once (the
//            voice keeps the clip alive, and its decode running, until the fade has ended)
//   keep     the old voice is stopped, the old clip is NOT released (all are released at the end)
//   abandon  a new clip is loaded every <interval> without waiting for the one before, which
//            is released unplayed; only the last one is played
// One line per scenario. Times are from the call that loads a clip, in ms, read by polling
// every 0.2 ms; "first_mix" is when VOICE_STARTED was seen, so it is quantized by the device
// period. cpu_ms is the CPU time of the whole process over the scenario, from its first call
// until the engine is back to nothing: the decode workers, and also the device thread and
// this tool's own polling, so compare it between runs of the same scenario only. Times are
// reported, not judged. A scenario FAILS (and the exit status is 1) when a
// call or a clip or a voice reports an error, a wait exceeds its limit, a command was dropped,
// or the engine is not back to nothing 15 s after everything was stopped and released: no
// live clip, no clip memory, no decode job, no stream, no voice.
#include "unaudio.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
double NowMs() { return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count(); }
void Nap(int micros) { std::this_thread::sleep_for(std::chrono::microseconds(micros)); }
double CpuMs() {
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

std::vector<std::vector<uint8_t>> g_files;
int g_errors = 0;            // of the scenario that is running
int64_t g_starvedEvents = 0;
int64_t g_peakClipBytes = 0;
int g_peakClips = 0, g_peakJobs = 0;
std::unordered_map<una_voice, double> g_started, g_ended;
const double kWaitLimitMs = 30000.0;

void Fail(const char* what, long long value = 0) {
    ++g_errors;
    std::printf("  error: %s (%lld)\n", what, value);
}

void Pump() {
    una_update();
    una_event ev[64];
    for (;;) {
        const int n = una_poll_events(ev, 64);
        if (n <= 0) break;
        const double t = NowMs();
        for (int i = 0; i < n; ++i) {
            switch (ev[i].type) {
                case UNA_EVENT_VOICE_STARTED: g_started[ev[i].handle] = t; break;
                case UNA_EVENT_VOICE_ENDED: g_ended[ev[i].handle] = t; break;
                case UNA_EVENT_VOICE_STARVED: ++g_starvedEvents; break;
                case UNA_EVENT_CLIP_FAILED: Fail("CLIP_FAILED", ev[i].value); break;
                case UNA_EVENT_VOICE_ERROR: Fail("VOICE_ERROR", ev[i].value); break;
                default: break;
            }
        }
    }
    una_stats s{};
    una_get_stats(&s);
    g_peakClipBytes = std::max(g_peakClipBytes, s.clip_memory_bytes);
    g_peakClips = std::max(g_peakClips, s.live_clips);
    g_peakJobs = std::max(g_peakJobs, s.decode_jobs);
}

void PumpFor(double ms) {
    const double until = NowMs() + ms;
    do { Pump(); Nap(200); } while (NowMs() < until);
}

una_clip Load(int file, int mode) {
    una_clip_params p{};
    p.struct_size = sizeof(p);
    p.mode = mode;
    una_clip clip = 0;
    const auto& d = g_files[static_cast<size_t>(file) % g_files.size()];
    const int rc = una_clip_load_memory(d.data(), static_cast<int64_t>(d.size()), &p, &clip);
    if (rc != UNA_OK) { Fail("una_clip_load_memory", rc); return 0; }
    return clip;
}

// Waits for a clip state; returns the time it was seen, or -1.
double WaitState(una_clip clip, int state) {
    const double limit = NowMs() + kWaitLimitMs;
    una_clip_info info{};
    for (;;) {
        Pump();
        if (una_clip_get_info(clip, &info) != UNA_OK) { Fail("una_clip_get_info"); return -1; }
        if (info.state == UNA_CLIP_FAILED) { Fail("clip state FAILED", info.error); return -1; }
        if (info.state >= state) return NowMs();
        if (NowMs() > limit) { Fail("clip did not reach the state in 30 s", state); return -1; }
        Nap(200);
    }
}

una_voice Play(una_clip clip) {
    una_play_params p{};
    p.struct_size = sizeof(p);
    p.volume = 1.0f;
    p.pitch = 1.0f;
    una_voice v = 0;
    const int rc = una_voice_play(clip, &p, &v);
    if (rc != UNA_OK) { Fail("una_voice_play", rc); return 0; }
    return v;
}

double WaitEvent(std::unordered_map<una_voice, double>& map, una_voice v, double limitMs, const char* what) {
    const double limit = NowMs() + limitMs;
    for (;;) {
        Pump();
        auto it = map.find(v);
        if (it != map.end()) return it->second;
        if (NowMs() > limit) { Fail(what); return -1; }
        Nap(200);
    }
}

// Everything stopped and released: the engine has to come back to nothing.
double Quiesce() {
    const double t0 = NowMs();
    for (;;) {
        Pump();
        una_stats s{};
        una_get_stats(&s);
        if (s.live_clips == 0 && s.clip_memory_bytes == 0 && s.decode_jobs == 0 && s.streams == 0 && s.active_voices == 0)
            return NowMs() - t0;
        if (NowMs() - t0 > 15000.0) {
            std::printf("  error: not back to nothing after 15 s: live_clips=%d clip_memory_bytes=%lld decode_jobs=%d streams=%d active_voices=%d\n",
                        s.live_clips, static_cast<long long>(s.clip_memory_bytes), s.decode_jobs, s.streams, s.active_voices);
            ++g_errors;
            return -1;
        }
        Nap(1000);
    }
}

double Median(std::vector<double> v) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return v.size() % 2 ? v[v.size() / 2] : (v[v.size() / 2 - 1] + v[v.size() / 2]) / 2;
}
double Max(const std::vector<double>& v) { return v.empty() ? -1 : *std::max_element(v.begin(), v.end()); }

struct Before {
    una_stats s{};
    double cpu = 0;
    Before() {
        Pump();
        una_get_stats(&s);
        cpu = CpuMs();
        g_errors = 0; g_starvedEvents = 0; g_peakClipBytes = 0; g_peakClips = 0; g_peakJobs = 0;
        g_started.clear(); g_ended.clear();
    }
};

int g_failed = 0;

void Report(const char* scenario, const char* mode, int intervalMs, int switches, const std::vector<double>& ready,
            const std::vector<double>& first, const Before& b, const char* extra) {
    una_stats before = b.s;
    una_stop_all(0.0f);
    const double quiesce = Quiesce();
    const double cpu = CpuMs() - b.cpu;
    una_stats s{};
    una_get_stats(&s);
    const long long dropped = static_cast<long long>(s.dropped_commands - before.dropped_commands);
    if (dropped != 0) Fail("commands dropped", dropped);
    const bool pass = g_errors == 0;
    if (!pass) ++g_failed;
    std::printf("scenario=%s mode=%s interval_ms=%d switches=%d ready_ms_median=%.2f ready_ms_max=%.2f first_mix_ms_median=%.2f first_mix_ms_max=%.2f "
                "starved_frames=%lld starved_events=%lld late_commands=%lld device_xruns=%lld peak_live_clips=%d peak_decode_jobs=%d peak_clip_mb=%.1f "
                "back_to_nothing_ms=%.1f cpu_ms=%.1f%s errors=%d verdict=%s\n",
                scenario, mode, intervalMs, switches, Median(ready), Max(ready), Median(first), Max(first),
                static_cast<long long>(s.starved_frames - before.starved_frames), static_cast<long long>(g_starvedEvents),
                static_cast<long long>(s.late_commands - before.late_commands), static_cast<long long>(s.device_xruns - before.device_xruns),
                g_peakClips, g_peakJobs, g_peakClipBytes / 1e6, quiesce, cpu, extra, g_errors, pass ? "pass" : "FAIL");
    std::fflush(stdout);
}

enum Pattern { kRelease, kFade, kKeep };

void Switching(Pattern pattern, int mode, int intervalMs, int switches) {
    Before b;
    std::vector<double> ready, first;
    std::vector<una_clip> kept;
    una_clip clip = 0;
    una_voice voice = 0;
    for (int k = 0; k < switches; ++k) {
        if (voice) una_voice_stop(voice, 0, pattern == kFade ? 0.25f : 0.0f);
        if (clip) {
            if (pattern == kKeep) kept.push_back(clip);
            else if (una_clip_release(clip) != UNA_OK) Fail("una_clip_release");
        }
        const double t0 = NowMs();
        clip = Load(k, mode);
        if (!clip) break;
        const double tr = WaitState(clip, UNA_CLIP_READY);
        if (tr < 0) break;
        voice = Play(clip);
        if (!voice) break;
        const double ts = WaitEvent(g_started, voice, kWaitLimitMs, "no VOICE_STARTED in 30 s");
        if (ts < 0) break;
        ready.push_back(tr - t0);
        first.push_back(ts - t0);
        PumpFor(intervalMs);
    }
    if (clip) una_clip_release(clip);
    for (una_clip c : kept) una_clip_release(c);
    Report(pattern == kRelease ? "release" : pattern == kFade ? "fade" : "keep", mode == UNA_LOAD_STREAM ? "Stream" : "Decode",
           intervalMs, static_cast<int>(ready.size()), ready, first, b, "");
}

void Abandon(int mode, int intervalMs, int loads) {
    Before b;
    std::vector<double> ready, first;
    una_clip clip = 0;
    int unreadyWhenAbandoned = 0;
    double t0 = 0;
    for (int k = 0; k < loads; ++k) {
        if (clip) {
            una_clip_info info{};
            una_clip_get_info(clip, &info);
            if (info.state < UNA_CLIP_READY) ++unreadyWhenAbandoned;
            if (una_clip_release(clip) != UNA_OK) Fail("una_clip_release");
        }
        t0 = NowMs();
        clip = Load(k, mode);
        if (!clip) break;
        if (k + 1 < loads) PumpFor(intervalMs);
    }
    if (clip) {
        const double tr = WaitState(clip, UNA_CLIP_READY);
        const una_voice voice = tr >= 0 ? Play(clip) : 0;
        const double ts = voice ? WaitEvent(g_started, voice, kWaitLimitMs, "no VOICE_STARTED in 30 s") : -1;
        if (ts >= 0) { ready.push_back(tr - t0); first.push_back(ts - t0); }
        PumpFor(50);
        una_clip_release(clip);
    }
    char extra[96];
    std::snprintf(extra, sizeof(extra), " loads=%d abandoned_before_ready=%d", loads, unreadyWhenAbandoned);
    Report("abandon", mode == UNA_LOAD_STREAM ? "Stream" : "Decode", intervalMs, static_cast<int>(ready.size()), ready, first, b, extra);
}

// A voice sent to a part of the clip that is not decoded yet, as soon as the clip is READY:
//   end      play from the start, then seek to 2 s before the end
//   middle   play from the start, then seek to the middle
//   start    play from the middle (start_frame), no seek
//   scrub    play from the start, then six seeks 25 ms apart, to 50, 20, 80, 35, 65 and 90 %
// Reported, from the first of those calls: how much silence the voices were given for frames
// that were not there (silence_ms, from the engine's count of starved frames, at the device
// rate), when that count last rose (starving_until_ms, 0: it never did), when the frames
// decoded from the start of the clip without a gap got to the target (in_order_to_target_ms;
// for scrub: to the last target) and to the end (clip_fully_decoded_ms), and when the voice
// ended (-1: it had not when the run stopped, a second after the decode in order got to the
// target). A voice's position goes on through silence, so after a seek to 2 s before the end
// it ends 2 s later whatever was heard of it.
enum SeekKind { kSeekEnd, kSeekMiddle, kStartMiddle, kScrub };

void SeekAhead(int mode, SeekKind kind) {
    Before b;
    std::vector<double> ready, first;
    char extra[400] = "";
    const double t0 = NowMs();
    const una_clip clip = Load(0, mode);
    const double tr = clip ? WaitState(clip, UNA_CLIP_READY) : -1;
    una_clip_info info{};
    if (tr >= 0) una_clip_get_info(clip, &info);
    const int64_t middle = info.total_frames / 2;
    una_stats s0{};
    una_get_stats(&s0);
    const double decodedAtCall = info.stored_rate > 0 ? static_cast<double>(info.decoded_frames) / info.stored_rate : 0.0;
    const double tcall = NowMs();
    una_voice voice = 0;
    if (tr >= 0) {
        una_play_params p{};
        p.struct_size = sizeof(p);
        p.volume = 1.0f;
        p.pitch = 1.0f;
        if (kind == kStartMiddle) p.start_frame = middle;
        const int rc = una_voice_play(clip, &p, &voice);
        if (rc != UNA_OK) { Fail("una_voice_play", rc); voice = 0; }
    }
    const double ts = voice ? WaitEvent(g_started, voice, kWaitLimitMs, "no VOICE_STARTED in 30 s") : -1;
    if (ts >= 0) {
        ready.push_back(tr - t0);
        first.push_back(ts - t0);
        una_device_info dev{};
        una_get_device_info(&dev);
        int64_t target = middle;
        double tfirst = tcall;   // the call that sent a voice ahead
        if (kind != kStartMiddle) {
            una_get_stats(&s0);
            una_clip_get_info(clip, &info);
            tfirst = NowMs();
        }
        const double decodedThen = kind == kStartMiddle ? decodedAtCall
                                                        : (info.stored_rate > 0 ? static_cast<double>(info.decoded_frames) / info.stored_rate : 0.0);
        if (kind == kSeekEnd) target = info.total_frames - static_cast<int64_t>(2.0 * info.stored_rate);
        const double scrub[6] = {0.5, 0.2, 0.8, 0.35, 0.65, 0.9};
        int seeks = kind == kScrub ? 6 : (kind == kStartMiddle ? 0 : 1);
        int sent = 0;
        double decodedAll = -1, ended = -1, reached = -1, starvingUntil = 0;
        int64_t starvedSeen = s0.starved_frames;
        const double limit = tfirst + kWaitLimitMs;
        while (NowMs() < limit) {
            if (sent < seeks && NowMs() >= tfirst + sent * 25.0) {
                if (kind == kScrub) target = static_cast<int64_t>(info.total_frames * scrub[sent]);
                if (una_voice_seek(voice, target, 0) != UNA_OK) Fail("una_voice_seek");
                ++sent;
            }
            Pump();
            una_clip_get_info(clip, &info);
            una_stats s{};
            una_get_stats(&s);
            if (s.starved_frames != starvedSeen) { starvedSeen = s.starved_frames; starvingUntil = NowMs() - tfirst; }
            if (decodedAll < 0 && info.state == UNA_CLIP_LOADED) decodedAll = NowMs() - tfirst;
            if (sent == seeks && reached < 0 && (mode == UNA_LOAD_STREAM || info.decoded_frames > target)) reached = NowMs() - tfirst;
            auto it = g_ended.find(voice);
            if (it != g_ended.end()) { ended = it->second - tfirst; break; }
            if (kind != kSeekEnd && reached >= 0 && NowMs() - tfirst > reached + 1000.0) break;
            Nap(200);
        }
        if (kind == kSeekEnd && ended < 0) Fail("the voice did not end after a seek to near the end");
        const double silence = (starvedSeen - s0.starved_frames) * 1000.0 / (dev.sample_rate > 0 ? dev.sample_rate : 48000);
        const char* to = kind == kSeekEnd ? "2s_before_end" : kind == kSeekMiddle ? "middle" : kind == kStartMiddle ? "start_in_middle" : "scrub_6_places";
        if (mode == UNA_LOAD_STREAM)   // nothing is decoded ahead: the stream thread seeks and refills the voice's ring
            std::snprintf(extra, sizeof(extra), " seek_to=%s of_s=%.2f silence_ms=%.1f starving_until_ms=%.1f voice_ended_ms=%.1f", to, info.length_seconds,
                          silence, starvingUntil, ended);
        else
            std::snprintf(extra, sizeof(extra),
                          " seek_to=%s decoded_s_at_call=%.2f of_s=%.2f silence_ms=%.1f starving_until_ms=%.1f in_order_to_target_ms=%.1f clip_fully_decoded_ms=%.1f voice_ended_ms=%.1f",
                          to, decodedThen, info.length_seconds, silence, starvingUntil, reached, decodedAll, ended);
    }
    if (clip) una_clip_release(clip);
    Report("seek", mode == UNA_LOAD_STREAM ? "Stream" : "Decode", 0, static_cast<int>(ready.size()), ready, first, b, extra);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: switch_stress <a.ogg> <b.ogg> [more]\n");
        return 2;
    }
    for (int i = 1; i < argc; ++i) {
        FILE* f = std::fopen(argv[i], "rb");
        if (!f) { std::fprintf(stderr, "cannot read %s\n", argv[i]); return 2; }
        std::vector<uint8_t> d;
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) d.insert(d.end(), buf, buf + n);
        std::fclose(f);
        una_clip_info info{};
        if (una_probe(d.data(), static_cast<int64_t>(d.size()), &info) != UNA_OK) { std::fprintf(stderr, "not a clip: %s\n", argv[i]); return 2; }
        std::printf("input=%d bytes=%zu seconds=%.2f rate=%d channels=%d\n", i, d.size(), info.length_seconds, info.source_rate, info.source_channels);
        g_files.push_back(std::move(d));
    }
    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_NULL;
    cfg.sample_rate = 48000;
    cfg.buffer_frames = 256;
    cfg.channels = 2;
    const int rc = una_init(&cfg);
    if (rc != UNA_OK) { std::fprintf(stderr, "una_init: %d\n", rc); return 2; }
    una_device_info dev{};
    una_get_device_info(&dev);
    std::printf("engine device=Null rate=%d buffer_frames=%d decode_threads=default hardware_threads=%u\n", dev.sample_rate, dev.buffer_frames,
                std::thread::hardware_concurrency());
    PumpFor(100);

    const int modes[2] = {UNA_LOAD_DECODE, UNA_LOAD_STREAM};
    const int intervals[4] = {0, 5, 30, 100};
    for (int mode : modes) {
        for (int interval : intervals) Switching(kRelease, mode, interval, 24);
        for (int interval : intervals) Switching(kFade, mode, interval, 16);
        for (int interval : intervals) Switching(kKeep, mode, interval, 8);
        for (int interval : intervals) Abandon(mode, interval, 24);
        for (SeekKind kind : {kSeekEnd, kSeekMiddle, kStartMiddle, kScrub}) SeekAhead(mode, kind);
    }
    una_shutdown();
    std::printf("switch_stress=%s failed_scenarios=%d\n", g_failed == 0 ? "pass" : "FAIL", g_failed);
    return g_failed == 0 ? 0 : 1;
}
