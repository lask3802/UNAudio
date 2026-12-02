// Comprehensive iOS API v3 field verification harness (native UIKit app):
//   Phase 1: Untouched default AVAudioSession check (128f & 64f, zero setCategory/setMode calls).
//   Phase 2: Physical acoustic loopback under AVAudioSessionModeDefault (NO ModeMeasurement):
//            10-trial silent-arm null control + 20 trials @ 128f + 20 trials @ 64f, logging per-trial raw ms.
//   Phase 3: 10-minute (600 s) silent API v3 device_xruns soak under AVAudioSessionCategoryPlayback + ModeDefault
//            (1 streaming BGM + 16 looping voices + periodic SFX every 250 ms + mach_task_basic_info RSS).
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#import <mach/mach.h>

#include "Core/Platform.h"
#include "unaudio.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

extern "C" {
int ac_start_with_mode(int useMeasurement, int* outRate, int* outBurst);
void ac_arm(int64_t tCallNs);
void ac_disarm();
void ac_reset_floor();
double ac_get_max_seen_2k();
int ac_poll(int64_t* outRawNs, int64_t* outHwTsNs, double* outSubMs, double* outPeak, double* outNoise);
double ac_get_ios_input_latency_ms();
double ac_get_ios_io_buf_ms();
void ac_stop();
}

namespace {

FILE* gLogFile = nullptr;

void OpenLogFile() {
    NSArray<NSString*>* dirs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
    NSString* path = [dirs.firstObject stringByAppendingPathComponent:@"una_ios_field_v3.log"];
    gLogFile = std::fopen(path.UTF8String, "w");
}

void LogLine(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::fputs(buf, stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
    if (gLogFile) {
        std::fputs(buf, gLogFile);
        std::fputc('\n', gLogFile);
        std::fflush(gLogFile);
    }
}

int64_t ReadResidentRssKb() {
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
        return static_cast<int64_t>(info.resident_size / 1024);
    }
    return -1;
}

double Pct(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(p * (v.size() - 1))];
}

std::vector<uint8_t> MakeBurst2kWav(int rate) {
    const int n = rate / 100; // 10 ms
    const int rise = std::max(1, rate / 2000); // 0.5 ms
    const int fall = std::max(1, rate / 500);  // 2.0 ms
    std::vector<uint8_t> wav(44 + n * 4);
    auto u32 = [&](size_t o, uint32_t v) { std::memcpy(wav.data() + o, &v, 4); };
    auto u16 = [&](size_t o, uint16_t v) { std::memcpy(wav.data() + o, &v, 2); };
    std::memcpy(wav.data(), "RIFF", 4); u32(4, 36 + n * 4);
    std::memcpy(wav.data() + 8, "WAVEfmt ", 8); u32(16, 16); u16(20, 1); u16(22, 2);
    u32(24, rate); u32(28, rate * 4); u16(32, 4); u16(34, 16);
    std::memcpy(wav.data() + 36, "data", 4); u32(40, n * 4);
    auto* pcm = reinterpret_cast<int16_t*>(wav.data() + 44);
    for (int i = 0; i < n; ++i) {
        double env = 1.0;
        if (i < rise) env = 0.5 - 0.5 * std::cos(3.14159265358979 * i / rise);
        else if (i > n - fall) env = 0.5 - 0.5 * std::cos(3.14159265358979 * (n - i) / fall);
        const int16_t s = static_cast<int16_t>(29500.0 * env * std::sin(2.0 * 3.14159265358979 * 2000.0 * i / rate));
        pcm[2 * i] = s;
        pcm[2 * i + 1] = s;
    }
    return wav;
}

bool LoadBundledFile(const char* name, std::vector<uint8_t>& out) {
    NSString* full = [[NSBundle mainBundle] pathForResource:[NSString stringWithUTF8String:name] ofType:nil];
    if (!full) return false;
    FILE* f = std::fopen(full.UTF8String, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 0) { std::fclose(f); return false; }
    out.resize(static_cast<size_t>(sz));
    size_t n = std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    return n == out.size();
}

void ProbeUntouchedDefault(const char* label, int reqBuf) {
    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    cfg.buffer_frames = reqBuf;
    if (una_init(&cfg) != UNA_OK) {
        LogLine("UNTOUCHED_ERROR mode=%s una_init failed", label);
        return;
    }
    una_set_master_volume(0.0f, 0.0f);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    una_update();
    una_device_info di{};
    una_get_device_info(&di);
    auto wav = MakeBurst2kWav(di.sample_rate > 0 ? di.sample_rate : 48000);
    una_clip_params cp{};
    cp.struct_size = sizeof(cp);
    cp.mode = UNA_LOAD_DECODE;
    una_clip clip = 0;
    una_clip_load_memory(wav.data(), static_cast<int64_t>(wav.size()), &cp, &clip);
    una_clip_info ci{};
    for (int i = 0; i < 1000; ++i) {
        una_clip_get_info(clip, &ci);
        if (ci.state == UNA_CLIP_LOADED) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::vector<double> repMs;
    for (int t = 0; t < 10; ++t) {
        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}
        const int64_t tCall = una_host_time_ns();
        una_play_params pp{};
        pp.struct_size = sizeof(pp);
        pp.volume = 0.5f;
        pp.pitch = 1.0f;
        una_voice v = 0;
        una_voice_play(clip, &pp, &v);
        int64_t startedDsp = -1;
        const int64_t dl = tCall + 150000000LL;
        while (una_host_time_ns() < dl && startedDsp < 0) {
            int n = una_poll_events(evBuf, 64);
            for (int k = 0; k < n; ++k) {
                if (evBuf[k].type == UNA_EVENT_VOICE_STARTED && evBuf[k].handle == v) startedDsp = evBuf[k].dsp_frame;
            }
            if (startedDsp < 0) std::this_thread::sleep_for(std::chrono::microseconds(400));
        }
        if (startedDsp >= 0) {
            una_clock ck{};
            una_get_clock(&ck);
            const double nsPerFrame = ck.frames_per_second > 0.0 ? 1e9 / ck.frames_per_second : (1e9 / di.sample_rate);
            const double presentNs = ck.anchor_host_ns + (startedDsp - ck.anchor_frame) * nsPerFrame;
            repMs.push_back((presentNs - tCall) * 1e-6);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    AVAudioSession* sess = [AVAudioSession sharedInstance];
    const double iosOutLatMs = sess.outputLatency * 1000.0;
    const double iosIoBufMs = sess.IOBufferDuration * 1000.0;
    const char* catStr = sess.category ? sess.category.UTF8String : "unknown";
    const char* modeStr = sess.mode ? sess.mode.UTF8String : "unknown";
    una_get_device_info(&di);
    una_clip_release(clip);
    una_shutdown();
    LogLine("UNTOUCHED_DEFAULT_JSON {\"mode\":\"%s\",\"category\":\"%s\",\"session_mode\":\"%s\","
            "\"rate\":%d,\"period\":%d,\"live_lat_ms\":%.2f,\"ios_out_lat_ms\":%.2f,"
            "\"ios_io_buf_ms\":%.2f,\"reported_p50_ms\":%.2f,\"api_version\":%d}",
            label, catStr, modeStr, di.sample_rate, di.buffer_frames,
            di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0,
            iosOutLatMs, iosIoBufMs, Pct(repMs, 0.5), una_get_api_version());
}

void RunAcousticMode(const char* label, int useMeasurement, int reqBuf, int trials, bool runNullControl) {
    AVAudioSession* sess = [AVAudioSession sharedInstance];
    NSError* err = nil;
    [sess setPreferredIOBufferDuration:(static_cast<double>(reqBuf) / 48000.0) error:&err];
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    int capRate = 48000, capBurst = 0;
    const int rc = ac_start_with_mode(useMeasurement, &capRate, &capBurst);
    if (rc != 0) {
        LogLine("IOS_LOOPBACK_ERROR mode=%s ac_start=%d", label, rc);
        return;
    }
    [sess setPreferredIOBufferDuration:(static_cast<double>(reqBuf) / 48000.0) error:&err];
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    cfg.buffer_frames = reqBuf;
    if (una_init(&cfg) != UNA_OK) {
        ac_stop();
        LogLine("IOS_LOOPBACK_ERROR mode=%s una_init failed", label);
        return;
    }
    una_set_master_volume(1.0f, 0.0f); // restore after Phase 1 silent probe (masterVolume persists across restarts)
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    una_update();
    una_device_info di{};
    una_get_device_info(&di);

    auto wav = MakeBurst2kWav(capRate);
    una_clip_params cp{};
    cp.struct_size = sizeof(cp);
    cp.mode = UNA_LOAD_DECODE;
    una_clip clip = 0;
    una_clip_load_memory(wav.data(), static_cast<int64_t>(wav.size()), &cp, &clip);
    una_clip_info ci{};
    for (int i = 0; i < 1000; ++i) {
        una_clip_get_info(clip, &ci);
        if (ci.state == UNA_CLIP_LOADED) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Re-calibrate settled noise floor AFTER both RemoteIO input and UNAudio output are steady.
    ac_reset_floor();
    std::this_thread::sleep_for(std::chrono::milliseconds(800));

    const char* outPort = sess.currentRoute.outputs.firstObject.portType
                              ? sess.currentRoute.outputs.firstObject.portType.UTF8String
                              : "unknown";
    const char* inPort = sess.currentRoute.inputs.firstObject.portType
                             ? sess.currentRoute.inputs.firstObject.portType.UTF8String
                             : "unknown";
    LogLine("ACOUSTIC_ROUTE mode=%s output_port=%s input_port=%s output_volume=%.2f",
            label, outPort, inPort, sess.outputVolume);

    if (runNullControl) {
        int fp = 0;
        double ncNoise = 0.0;
        double ncMaxSeen = 0.0;
        for (int t = 0; t < 10; ++t) {
            const int64_t tArm = una_host_time_ns();
            ac_arm(tArm);
            const int64_t dl = tArm + 350000000LL;
            bool hit = false;
            int64_t rNs = 0, hNs = 0;
            double sMs = 0.0, pk = 0.0;
            while (una_host_time_ns() < dl) {
                if (ac_poll(&rNs, &hNs, &sMs, &pk, &ncNoise) == 1) { hit = true; break; }
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
            ac_disarm();
            double seen = ac_get_max_seen_2k();
            if (seen > ncMaxSeen) ncMaxSeen = seen;
            if (hit) ++fp;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        LogLine("NULL_CONTROL_JSON {\"mode\":\"%s\",\"session_mode\":\"%s\",\"trials\":10,\"false_positives\":%d,\"noise_2k\":%.4f,\"max_seen_2k\":%.4f}",
                label, useMeasurement ? "AVAudioSessionModeMeasurement" : "AVAudioSessionModeDefault",
                fp, ncNoise, ncMaxSeen);
    }

    std::vector<double> rawMs, hwMs, subMs, repMs, peaks;
    double lastNoise = 0.0;
    for (int t = 0; t < trials; ++t) {
        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}

        const int64_t tCall = una_host_time_ns();
        ac_arm(tCall);

        una_play_params pp{};
        pp.struct_size = sizeof(pp);
        pp.volume = 1.0f;
        pp.pitch = 1.0f;
        una_voice v = 0;
        una_voice_play(clip, &pp, &v);

        int64_t startedDsp = -1;
        int64_t rawNs = 0, hwNs = 0;
        double capSub = 0.0, peak = 0.0;
        bool got = false;
        const int64_t deadline = tCall + 350000000LL;
        while (una_host_time_ns() < deadline) {
            if (startedDsp < 0) {
                const int n = una_poll_events(evBuf, 64);
                for (int k = 0; k < n; ++k) {
                    if (evBuf[k].type == UNA_EVENT_VOICE_STARTED && evBuf[k].handle == v) startedDsp = evBuf[k].dsp_frame;
                }
            }
            if (!got && ac_poll(&rawNs, &hwNs, &capSub, &peak, &lastNoise) == 1) got = true;
            if (got && startedDsp >= 0) break;
            std::this_thread::sleep_for(std::chrono::microseconds(400));
        }
        ac_disarm();
        const double maxSeen = ac_get_max_seen_2k();

        double rMs = -1.0, hMs = -1.0, rep = -1.0;
        if (got) {
            rMs = (rawNs - tCall) * 1e-6;
            hMs = (hwNs - tCall) * 1e-6;
            rawMs.push_back(rMs);
            hwMs.push_back(hMs);
            subMs.push_back(capSub);
            peaks.push_back(peak);
        }
        if (startedDsp >= 0) {
            una_clock ck{};
            una_get_clock(&ck);
            const double nsPerFrame = ck.frames_per_second > 0.0 ? 1e9 / ck.frames_per_second : (1e9 / di.sample_rate);
            const double presentNs = ck.anchor_host_ns + (startedDsp - ck.anchor_frame) * nsPerFrame;
            rep = (presentNs - tCall) * 1e-6;
            repMs.push_back(rep);
        }
        LogLine("TRIAL_JSON {\"mode\":\"%s\",\"trial\":%d,\"got\":%s,\"raw_ms\":%.2f,\"hw_ms\":%.2f,\"sub_ms\":%.2f,\"rep_ms\":%.2f,\"peak_2k\":%.4f,\"max_seen_2k\":%.4f}",
                label, t, got ? "true" : "false", rMs, hMs, capSub, rep, peak, maxSeen);
        una_update();
        std::this_thread::sleep_for(std::chrono::milliseconds(285 + ((t * 17 + 7) % 31)));
    }

    const double iosInputLatMs = ac_get_ios_input_latency_ms();
    const double iosIoBufMs = sess.IOBufferDuration * 1000.0;
    const double iosOutLatMs = sess.outputLatency * 1000.0;
    const char* catStr = sess.category ? sess.category.UTF8String : "unknown";
    const char* modeStr = sess.mode ? sess.mode.UTF8String : "unknown";
    ac_stop();
    una_get_device_info(&di);
    una_clip_release(clip);
    una_shutdown();

    LogLine("LOOPBACK_JSON {\"mode\":\"%s\",\"category\":\"%s\",\"session_mode\":\"%s\","
            "\"backend\":\"CoreAudio\",\"play_rate\":%d,\"play_period\":%d,"
            "\"play_live_lat_ms\":%.2f,\"ios_out_lat_ms\":%.2f,\"ios_in_lat_ms\":%.2f,\"ios_io_buf_ms\":%.2f,"
            "\"cap_rate\":%d,\"cap_burst\":%d,\"trials\":%d,\"detected\":%zu,"
            "\"noise_2k\":%.4f,\"peak_2k_p50\":%.4f,"
            "\"raw_rt_min_ms\":%.2f,\"raw_rt_p50_ms\":%.2f,\"raw_rt_max_ms\":%.2f,"
            "\"input_sub_p50_ms\":%.2f,"
            "\"hw_ts_min_ms\":%.2f,\"hw_ts_p50_ms\":%.2f,\"hw_ts_p95_ms\":%.2f,\"hw_ts_max_ms\":%.2f,"
            "\"reported_p50_ms\":%.2f}",
            label, catStr, modeStr, di.sample_rate, di.buffer_frames,
            di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0,
            iosOutLatMs, iosInputLatMs, iosIoBufMs,
            capRate, capBurst, trials, hwMs.size(),
            lastNoise, Pct(peaks, 0.5),
            Pct(rawMs, 0.0), Pct(rawMs, 0.5), Pct(rawMs, 1.0),
            Pct(subMs, 0.5),
            Pct(hwMs, 0.0), Pct(hwMs, 0.5), Pct(hwMs, 0.95), Pct(hwMs, 1.0),
            Pct(repMs, 0.5));
}

void RunIosV3Soak(double seconds) {
    AVAudioSession* sess = [AVAudioSession sharedInstance];
    NSError* err = nil;
    [sess setCategory:AVAudioSessionCategoryPlayback error:&err];
    [sess setMode:AVAudioSessionModeDefault error:&err];
    [sess setPreferredSampleRate:48000.0 error:&err];
    [sess setPreferredIOBufferDuration:(128.0 / 48000.0) error:&err];
    [sess setActive:YES error:&err];
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    LogLine("IOS_SOAK_START duration_s=%.0f rss_start_kb=%lld category=%s mode=%s",
            seconds, (long long)ReadResidentRssKb(),
            sess.category ? sess.category.UTF8String : "unknown",
            sess.mode ? sess.mode.UTF8String : "unknown");

    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    cfg.buffer_frames = 128;
    if (una_init(&cfg) != UNA_OK) {
        LogLine("IOS_SOAK_ERROR una_init failed");
        return;
    }
    una_set_master_volume(0.0f, 0.0f); // silent soak
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    una_update();
    una_device_info di{};
    una_get_device_info(&di);
    LogLine("IOS_SOAK_DEVICE {\"backend\":\"CoreAudio\",\"rate\":%d,\"period\":%d,\"live_lat_ms\":%.2f,\"ios_out_lat_ms\":%.2f,\"api_version\":%d}",
            di.sample_rate, di.buffer_frames,
            di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0,
            sess.outputLatency * 1000.0, una_get_api_version());

    std::vector<uint8_t> bgmBytes, sfxBytes;
    if (!LoadBundledFile("bgm_48k_120s.ogg", bgmBytes)) bgmBytes = MakeBurst2kWav(48000);
    if (!LoadBundledFile("hit_48k.ogg", sfxBytes)) sfxBytes = MakeBurst2kWav(48000);

    una_clip_params bgmP{};
    bgmP.struct_size = sizeof(bgmP);
    bgmP.mode = UNA_LOAD_STREAM;
    una_clip bgmClip = 0;
    una_clip_load_memory(bgmBytes.data(), static_cast<int64_t>(bgmBytes.size()), &bgmP, &bgmClip);

    una_clip_params sfxP{};
    sfxP.struct_size = sizeof(sfxP);
    sfxP.mode = UNA_LOAD_DECODE;
    una_clip sfxClip = 0;
    una_clip_load_memory(sfxBytes.data(), static_cast<int64_t>(sfxBytes.size()), &sfxP, &sfxClip);

    una_clip_info ci{};
    for (int i = 0; i < 3000; ++i) {
        una_clip_get_info(bgmClip, &ci);
        una_clip_info sci{};
        una_clip_get_info(sfxClip, &sci);
        if (ci.state >= UNA_CLIP_READY && sci.state == UNA_CLIP_LOADED) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    una_play_params bp{};
    bp.struct_size = sizeof(bp);
    bp.volume = 0.25f;
    bp.pitch = 1.0f;
    bp.loop = 1;
    una_voice bgmVoice = 0;
    una_voice_play(bgmClip, &bp, &bgmVoice);

    std::vector<una_voice> bgVoices;
    for (int i = 0; i < 16; ++i) {
        una_play_params ep{};
        ep.struct_size = sizeof(ep);
        ep.volume = 0.01f;
        ep.pitch = (i % 4 == 0) ? 1.0f : (0.95f + 0.02f * (i % 5));
        ep.loop = 1;
        una_voice v = 0;
        if (una_voice_play(sfxClip, &ep, &v) == UNA_OK) bgVoices.push_back(v);
    }

    struct Sample { int64_t hostNs; double audFrame; int64_t disc; };
    std::vector<Sample> samples;
    samples.reserve(static_cast<size_t>(seconds * 22.0) + 128);

    const int64_t tStart = una_host_time_ns();
    const int64_t tEnd = tStart + static_cast<int64_t>(seconds * 1e9);
    int64_t nextHit = tStart + 250000000LL;
    int64_t nextProgress = tStart + 60000000000LL;
    int sfxFired = 0;
    double cpuSum = 0.0, cpuPeak = 0.0;
    int cpuN = 0;

    LogLine("IOS_SOAK_PROGRESS elapsed_s=0 callbacks=0 device_xruns=0 starved=0 disc=0 voices=%zu cpu_peak=0.00%% rss_kb=%lld",
            bgVoices.size() + 1, (long long)ReadResidentRssKb());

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
        una_clock ck{};
        una_get_clock(&ck);
        samples.push_back({ck.host_ns, ck.audible_frame, ck.discontinuities});
        una_stats st{};
        una_get_stats(&st);
        cpuSum += st.cpu_load;
        if (st.cpu_load_peak > cpuPeak) cpuPeak = st.cpu_load_peak;
        ++cpuN;
        if (now >= nextProgress) {
            LogLine("IOS_SOAK_PROGRESS elapsed_s=%.0f callbacks=%lld device_xruns=%lld starved=%lld disc=%lld voices=%d cpu_peak=%.2f%% rss_kb=%lld samples=%zu",
                    (now - tStart) * 1e-9, (long long)st.callbacks, (long long)st.device_xruns,
                    (long long)st.starved_frames, (long long)ck.discontinuities, st.active_voices,
                    cpuPeak * 100.0, (long long)ReadResidentRssKb(), samples.size());
            nextProgress += 60000000000LL;
        }
        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}
        una_update();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    una_stats finalSt{};
    una_get_stats(&finalSt);
    una_get_device_info(&di);

    // Steady-state analysis after first 2 seconds
    size_t s0 = 0;
    while (s0 < samples.size() && (samples[s0].hostNs - samples.front().hostNs) < 2000000000LL) ++s0;
    int backwards = 0;
    int64_t steadyDisc = 0;
    double ppm = 0.0;
    std::vector<double> stepErrs;
    if (s0 + 2 < samples.size()) {
        steadyDisc = samples.back().disc - samples[s0].disc;
        const double dtS = (samples.back().hostNs - samples[s0].hostNs) * 1e-9;
        const double df = samples.back().audFrame - samples[s0].audFrame;
        if (dtS > 0.0 && di.sample_rate > 0) {
            ppm = ((df / dtS) - di.sample_rate) / di.sample_rate * 1e6;
        }
        for (size_t i = s0 + 1; i < samples.size(); ++i) {
            if (samples[i].audFrame < samples[i - 1].audFrame) ++backwards;
            const double dRealMs = (samples[i].hostNs - samples[i - 1].hostNs) * 1e-6;
            const double dAudMs = (samples[i].audFrame - samples[i - 1].audFrame) * 1000.0 / di.sample_rate;
            stepErrs.push_back(std::fabs(dAudMs - dRealMs));
        }
    }
    const int64_t finalRssKb = ReadResidentRssKb();
    const bool ok = (backwards == 0 && steadyDisc == 0 && finalSt.device_xruns == 0 &&
                     finalSt.starved_frames == 0 && finalSt.dropped_commands == 0 && std::fabs(ppm) < 2000.0);

    LogLine("IOS_SOAK_JSON {\"duration_s\":%.1f,\"extra_voices\":16,\"sfx_fired\":%d,\"backend\":\"CoreAudio\","
            "\"rate\":%d,\"period\":%d,\"live_lat_ms\":%.2f,\"callbacks\":%lld,\"device_xruns\":%lld,"
            "\"starved\":%lld,\"dropped\":%lld,\"late\":%lld,\"discontinuities\":%lld,\"backwards\":%d,"
            "\"ppm\":%.1f,\"dll_step_p99_ms\":%.4f,\"cpu_avg_pct\":%.3f,\"cpu_peak_pct\":%.3f,\"rss_end_kb\":%lld,\"ok\":%s}",
            seconds, sfxFired, di.sample_rate, di.buffer_frames,
            di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0,
            (long long)finalSt.callbacks, (long long)finalSt.device_xruns,
            (long long)finalSt.starved_frames, (long long)finalSt.dropped_commands, (long long)finalSt.late_commands,
            (long long)steadyDisc, backwards, ppm, Pct(stepErrs, 0.99),
            cpuN ? (cpuSum / cpuN) * 100.0 : 0.0, cpuPeak * 100.0, (long long)finalRssKb,
            ok ? "true" : "false");
    LogLine("%s", ok ? "IOS_SOAK_OK (0 failed)" : "IOS_SOAK_FAILED");

    una_voice_stop(bgmVoice, 0, 0.0f);
    for (auto v : bgVoices) una_voice_stop(v, 0, 0.0f);
    una_clip_release(bgmClip);
    una_clip_release(sfxClip);
    una_shutdown();
}

} // namespace

@interface FieldV3Delegate : UIResponder <UIApplicationDelegate>
@property (strong, nonatomic) UIWindow* window;
@property (strong, nonatomic) UILabel* label;
@end

@implementation FieldV3Delegate
- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)launchOptions {
    [UIApplication sharedApplication].idleTimerDisabled = YES;
    OpenLogFile();
    self.window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    UIViewController* vc = [[UIViewController alloc] init];
    vc.view.backgroundColor = [UIColor blackColor];
    self.label = [[UILabel alloc] initWithFrame:CGRectInset(vc.view.bounds, 20, 60)];
    self.label.textColor = [UIColor greenColor];
    self.label.numberOfLines = 0;
    self.label.text = @"UNAudio iOS Field v3\nPhase 1: Untouched default session...";
    [vc.view addSubview:self.label];
    self.window.rootViewController = vc;
    [self.window makeKeyAndVisible];

    auto setText = ^(NSString* msg) {
        dispatch_async(dispatch_get_main_queue(), ^{ self.label.text = msg; });
    };

    std::thread([setText] {
        // Phase 1: Untouched default AVAudioSession (before any setCategory/setMode!)
        ProbeUntouchedDefault("untouched_default_128f", 128);
        ProbeUntouchedDefault("untouched_default_64f", 64);

        // Request mic permission for Phase 2 (AVAudioSessionModeDefault acoustic loopback)
        setText(@"Phase 2: Requesting microphone permission...");
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block BOOL granted = NO;
        [[AVAudioSession sharedInstance] requestRecordPermission:^(BOOL ok) {
            granted = ok;
            dispatch_semaphore_signal(sem);
        }];
        dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);

        if (granted) {
            setText(@"Phase 2: ModeDefault (128f/64f) + ModeMeasurement (128f) Loopback...");
            RunAcousticMode("ModeDefault_128f", 0, 128, 20, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            RunAcousticMode("ModeDefault_64f", 0, 64, 20, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            RunAcousticMode("ModeMeasurement_128f", 1, 128, 20, true);
        } else {
            LogLine("IOS_LOOPBACK_ERROR mic_permission_denied");
        }

        // Phase 3: silent API v3 device_xruns soak on CategoryPlayback + ModeDefault (configurable via UNA_SOAK_SECONDS)
        double soakSec = 600.0;
        if (const char* envS = std::getenv("UNA_SOAK_SECONDS")) {
            soakSec = std::atof(envS);
        }
        if (soakSec > 0.0) {
            setText(@"Phase 3: Silent API v3 device_xruns soak...");
            RunIosV3Soak(soakSec);
        } else {
            LogLine("IOS_SOAK_SKIPPED UNA_SOAK_SECONDS=0");
        }

        LogLine("IOS_FIELD_V3_ALL_DONE");
        if (gLogFile) { std::fclose(gLogFile); gLogFile = nullptr; }
        dispatch_async(dispatch_get_main_queue(), ^{ exit(0); });
    }).detach();
    return YES;
}
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([FieldV3Delegate class]));
    }
}
