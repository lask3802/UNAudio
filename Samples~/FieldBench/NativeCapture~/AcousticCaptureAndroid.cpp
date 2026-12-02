// Test-only Android AAudio LowLatency Input capture plugin for Unity acoustic loopback comparison.
// Lives ONLY in unity-bench-proj (NOT part of UNAudio engine). Uses AAudioStream_getTimestamp(CLOCK_MONOTONIC)
// so both UNAudio and Unity AudioSource are measured on the exact same mic + hardware timestamp clock.
#include <aaudio/AAudio.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <dlfcn.h>

namespace {

int64_t MonoNowNs() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

struct Det2k {
    static constexpr int kWin = 24;
    double cosTab[kWin]{};
    double sinTab[kWin]{};
    double ring[kWin]{};
    int pos = 0;
    int filled = 0;

    void Init(int rate) {
        pos = 0; filled = 0;
        for (int k = 0; k < kWin; ++k) {
            double ph = 2.0 * 3.14159265358979 * 2000.0 * k / static_cast<double>(rate);
            cosTab[k] = std::cos(ph);
            sinTab[k] = std::sin(ph);
            ring[k] = 0.0;
        }
    }

    double Push(double x) {
        ring[pos] = x;
        pos = (pos + 1) % kWin;
        if (filled < kWin) { ++filled; return 0.0; }
        double c = 0.0, s = 0.0;
        for (int k = 0; k < kWin; ++k) {
            double v = ring[(pos + k) % kWin];
            c += v * cosTab[k];
            s += v * sinTab[k];
        }
        return std::sqrt(c * c + s * s) * (2.0 / kWin);
    }
};

struct State {
    void* lib = nullptr;
    AAudioStream* stream = nullptr;
    aaudio_result_t (*fnStop)(AAudioStream*) = nullptr;
    aaudio_result_t (*fnClose)(AAudioStream*) = nullptr;
    aaudio_result_t (*fnGetTs)(AAudioStream*, clockid_t, int64_t*, int64_t*) = nullptr;
    int64_t (*fnGetFramesRead)(AAudioStream*) = nullptr;
    Det2k det;
    int rate = 48000;
    int burst = 0;
    int64_t framesRead = 0;
    double floorSum = 0.0;
    int floorCount = 0;
    std::atomic<double> noiseFloor{0.002};
    std::atomic<int64_t> armNs{0};
    std::atomic<int> ready{0};
    std::atomic<int64_t> rawNs{0};
    std::atomic<int64_t> hwTsNs{0};
    std::atomic<double> subMs{0.0};
    std::atomic<double> peak2k{0.0};
} g;

aaudio_data_callback_result_t OnAudio(AAudioStream* s, void*, void* data, int32_t n) {
    const int64_t nowNs = MonoNowNs();
    const auto* pcm = static_cast<const float*>(data);
    const int64_t blockStart = g.fnGetFramesRead ? g.fnGetFramesRead(s) - n : g.framesRead;
    g.framesRead += n;

    const int64_t armed = g.armNs.load(std::memory_order_acquire);
    if (armed == 0) {
        double pk = 0.0;
        for (int32_t i = 0; i < n; ++i) {
            double m = g.det.Push(pcm[i]);
            if (m > pk) pk = m;
        }
        if (g.floorCount < 200) {
            g.floorSum += pk;
            ++g.floorCount;
            g.noiseFloor.store(g.floorSum / g.floorCount, std::memory_order_relaxed);
        }
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    if (g.ready.load(std::memory_order_relaxed) != 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;

    const double thresh = std::max(0.010, g.noiseFloor.load(std::memory_order_relaxed) * 6.0);
    for (int32_t i = 0; i < n; ++i) {
        double m = g.det.Push(pcm[i]);
        if (m >= thresh) {
            const int64_t framesAgo = (n - 1 - i) + (Det2k::kWin / 2);
            const int64_t cbSubNs = nowNs - framesAgo * 1000000000LL / g.rate;
            if (cbSubNs >= armed) {
                int64_t hwNs = cbSubNs;
                double halSub = framesAgo * 1000.0 / g.rate;
                int64_t tsPos = 0, tsNs = 0;
                if (g.fnGetTs && g.fnGetTs(s, CLOCK_MONOTONIC, &tsPos, &tsNs) == AAUDIO_OK && tsNs > 0) {
                    const int64_t onsetFrame = blockStart + i - (Det2k::kWin / 2);
                    const int64_t est = tsNs + (onsetFrame - tsPos) * 1000000000LL / g.rate;
                    if (est >= armed && est <= nowNs) {
                        hwNs = est;
                        halSub = (nowNs - hwNs) * 1e-6;
                    }
                }
                g.rawNs.store(nowNs, std::memory_order_relaxed);
                g.hwTsNs.store(hwNs, std::memory_order_relaxed);
                g.subMs.store(halSub, std::memory_order_relaxed);
                g.peak2k.store(m, std::memory_order_relaxed);
                g.ready.store(1, std::memory_order_release);
                break;
            }
        }
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

} // namespace

extern "C" {

int ac_start(int* outRate, int* outBurst) {
    if (g.stream) return 0;
    g.lib = dlopen("libaaudio.so", RTLD_NOW);
    if (!g.lib) return -1;
    auto fnCreate = reinterpret_cast<aaudio_result_t (*)(AAudioStreamBuilder**)>(dlsym(g.lib, "AAudio_createStreamBuilder"));
    auto fnDel = reinterpret_cast<aaudio_result_t (*)(AAudioStreamBuilder*)>(dlsym(g.lib, "AAudioStreamBuilder_delete"));
    auto fnDir = reinterpret_cast<void (*)(AAudioStreamBuilder*, aaudio_direction_t)>(dlsym(g.lib, "AAudioStreamBuilder_setDirection"));
    auto fnPerf = reinterpret_cast<void (*)(AAudioStreamBuilder*, aaudio_performance_mode_t)>(dlsym(g.lib, "AAudioStreamBuilder_setPerformanceMode"));
    auto fnRate = reinterpret_cast<void (*)(AAudioStreamBuilder*, int32_t)>(dlsym(g.lib, "AAudioStreamBuilder_setSampleRate"));
    auto fnCh = reinterpret_cast<void (*)(AAudioStreamBuilder*, int32_t)>(dlsym(g.lib, "AAudioStreamBuilder_setChannelCount"));
    auto fnFmt = reinterpret_cast<void (*)(AAudioStreamBuilder*, aaudio_format_t)>(dlsym(g.lib, "AAudioStreamBuilder_setFormat"));
    auto fnPreset = reinterpret_cast<void (*)(AAudioStreamBuilder*, aaudio_input_preset_t)>(dlsym(g.lib, "AAudioStreamBuilder_setInputPreset"));
    auto fnCb = reinterpret_cast<void (*)(AAudioStreamBuilder*, AAudioStream_dataCallback, void*)>(dlsym(g.lib, "AAudioStreamBuilder_setDataCallback"));
    auto fnOpen = reinterpret_cast<aaudio_result_t (*)(AAudioStreamBuilder*, AAudioStream**)>(dlsym(g.lib, "AAudioStreamBuilder_openStream"));
    auto fnStart = reinterpret_cast<aaudio_result_t (*)(AAudioStream*)>(dlsym(g.lib, "AAudioStream_requestStart"));
    auto fnGetRate = reinterpret_cast<int32_t (*)(AAudioStream*)>(dlsym(g.lib, "AAudioStream_getSampleRate"));
    auto fnGetBurst = reinterpret_cast<int32_t (*)(AAudioStream*)>(dlsym(g.lib, "AAudioStream_getFramesPerBurst"));
    g.fnStop = reinterpret_cast<aaudio_result_t (*)(AAudioStream*)>(dlsym(g.lib, "AAudioStream_requestStop"));
    g.fnClose = reinterpret_cast<aaudio_result_t (*)(AAudioStream*)>(dlsym(g.lib, "AAudioStream_close"));
    g.fnGetTs = reinterpret_cast<aaudio_result_t (*)(AAudioStream*, clockid_t, int64_t*, int64_t*)>(dlsym(g.lib, "AAudioStream_getTimestamp"));
    g.fnGetFramesRead = reinterpret_cast<int64_t (*)(AAudioStream*)>(dlsym(g.lib, "AAudioStream_getFramesRead"));
    if (!fnCreate || !fnOpen || !fnStart) return -2;

    AAudioStreamBuilder* b = nullptr;
    fnCreate(&b);
    fnDir(b, AAUDIO_DIRECTION_INPUT);
    fnPerf(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    fnRate(b, 48000);
    fnCh(b, 1);
    fnFmt(b, AAUDIO_FORMAT_PCM_FLOAT);
    if (fnPreset) fnPreset(b, AAUDIO_INPUT_PRESET_UNPROCESSED);
    fnCb(b, &OnAudio, nullptr);
    aaudio_result_t r = fnOpen(b, &g.stream);
    fnDel(b);
    if (r != AAUDIO_OK || !g.stream) return r < 0 ? r : -3;

    g.rate = fnGetRate(g.stream);
    g.burst = fnGetBurst ? fnGetBurst(g.stream) : 0;
    g.framesRead = 0;
    g.floorSum = 0.0;
    g.floorCount = 0;
    g.noiseFloor.store(0.002);
    g.armNs.store(0);
    g.ready.store(0);
    g.det.Init(g.rate);
    if (fnStart(g.stream) != AAUDIO_OK) {
        g.fnClose(g.stream);
        g.stream = nullptr;
        return -4;
    }
    if (outRate) *outRate = g.rate;
    if (outBurst) *outBurst = g.burst;
    return 0;
}

void ac_arm(int64_t tCallNs) {
    g.ready.store(0, std::memory_order_relaxed);
    g.armNs.store(tCallNs, std::memory_order_release);
}

void ac_disarm() { g.armNs.store(0, std::memory_order_release); }

int ac_poll(int64_t* outRawNs, int64_t* outHwTsNs, double* outSubMs, double* outPeak, double* outNoise) {
    if (outNoise) *outNoise = g.noiseFloor.load(std::memory_order_relaxed);
    if (g.ready.load(std::memory_order_acquire) == 0) return 0;
    if (outRawNs) *outRawNs = g.rawNs.load(std::memory_order_relaxed);
    if (outHwTsNs) *outHwTsNs = g.hwTsNs.load(std::memory_order_relaxed);
    if (outSubMs) *outSubMs = g.subMs.load(std::memory_order_relaxed);
    if (outPeak) *outPeak = g.peak2k.load(std::memory_order_relaxed);
    return 1;
}

void ac_stop() {
    if (!g.stream) return;
    g.armNs.store(0, std::memory_order_release);
    if (g.fnStop) g.fnStop(g.stream);
    if (g.fnClose) g.fnClose(g.stream);
    g.stream = nullptr;
}

} // extern "C"
