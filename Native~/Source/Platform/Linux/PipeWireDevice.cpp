// Native PipeWire output backend for Linux (loaded dynamically via dlopen so
// libUNAudio.so has no link-time dependency on libpipewire-0.3 and cleanly
// falls back to ALSA on systems without PipeWire).
//
// Threads:
//   - PipeWire's realtime data thread invokes OnProcess (PW_STREAM_FLAG_RT_PROCESS):
//     lock-free, no allocations, reads pw_stream_get_time_n() for presentation timing.
//   - PipeWire's thread loop runs state_changed / param_changed events.
//   - Caller threads invoke Open / Start / Stop / Close under controlMutex_.
// Info() takes only a leaf infoMutex_ (never touched on the RT thread).

#if defined(__linux__) && !defined(__ANDROID__) && defined(UNA_HAVE_PIPEWIRE)

#include "LinuxDevice.h"

#include "../../Core/Platform.h"
#include "unaudio.h"

#include <dlfcn.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace una {

namespace {

constexpr int kDefaultPeriodFrames = 256; // 5.33 ms at 48 kHz (matches default PipeWire quantum; 128 when exclusive)
constexpr int kLowLatencyPeriodFrames = 128; // 2.67 ms at 48 kHz
constexpr int kDefaultSampleRate = 48000;
constexpr int kDefaultChannels = 2;
constexpr int64_t kMaxPlausibleLatencyNs = 1000000000LL;
constexpr int64_t kOpenTimeoutNs = 500000000LL; // 500 ms

inline int64_t FramesToNs(int64_t frames, int rate) {
    if (rate <= 0) return 0;
    return (frames / rate) * 1000000000LL + (frames % rate) * 1000000000LL / rate;
}

struct PwApi {
    void* handle = nullptr;
    bool loaded = false;

    void (*init)(int* argc, char*** argv) = nullptr;
    struct pw_properties* (*properties_new)(const char* key, ...) = nullptr;
    struct pw_thread_loop* (*thread_loop_new)(const char* name, const struct spa_dict* props) = nullptr;
    void (*thread_loop_destroy)(struct pw_thread_loop* loop) = nullptr;
    struct pw_loop* (*thread_loop_get_loop)(struct pw_thread_loop* loop) = nullptr;
    int (*thread_loop_start)(struct pw_thread_loop* loop) = nullptr;
    void (*thread_loop_stop)(struct pw_thread_loop* loop) = nullptr;
    void (*thread_loop_lock)(struct pw_thread_loop* loop) = nullptr;
    void (*thread_loop_unlock)(struct pw_thread_loop* loop) = nullptr;
    int (*thread_loop_get_time)(struct pw_thread_loop* loop, struct timespec* abstime, int64_t timeout) = nullptr;
    int (*thread_loop_timed_wait_full)(struct pw_thread_loop* loop, const struct timespec* abstime) = nullptr;
    void (*thread_loop_signal)(struct pw_thread_loop* loop, bool wait_for_accept) = nullptr;

    struct pw_stream* (*stream_new_simple)(struct pw_loop* loop, const char* name, struct pw_properties* props,
                                           const struct pw_stream_events* events, void* data) = nullptr;
    void (*stream_destroy)(struct pw_stream* stream) = nullptr;
    int (*stream_connect)(struct pw_stream* stream, enum pw_direction direction, uint32_t target_id,
                          enum pw_stream_flags flags, const struct spa_pod** params, uint32_t n_params) = nullptr;
    int (*stream_disconnect)(struct pw_stream* stream) = nullptr;
    int (*stream_set_active)(struct pw_stream* stream, bool active) = nullptr;
    int (*stream_flush)(struct pw_stream* stream, bool drain) = nullptr;
    struct pw_buffer* (*stream_dequeue_buffer)(struct pw_stream* stream) = nullptr;
    int (*stream_queue_buffer)(struct pw_stream* stream, struct pw_buffer* buffer) = nullptr;
    int (*stream_get_time_n)(struct pw_stream* stream, struct pw_time* time, size_t size) = nullptr;
    uint64_t (*stream_get_nsec)(struct pw_stream* stream) = nullptr; // optional (PipeWire >= 1.1)
};

const PwApi& LoadPwApi() {
    static const PwApi api = [] {
        PwApi a;
        a.handle = dlopen("libpipewire-0.3.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!a.handle) return a;

        auto sym = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(a.handle, name));
            return fn != nullptr;
        };

        bool ok = true;
        ok &= sym(a.init, "pw_init");
        ok &= sym(a.properties_new, "pw_properties_new");
        ok &= sym(a.thread_loop_new, "pw_thread_loop_new");
        ok &= sym(a.thread_loop_destroy, "pw_thread_loop_destroy");
        ok &= sym(a.thread_loop_get_loop, "pw_thread_loop_get_loop");
        ok &= sym(a.thread_loop_start, "pw_thread_loop_start");
        ok &= sym(a.thread_loop_stop, "pw_thread_loop_stop");
        ok &= sym(a.thread_loop_lock, "pw_thread_loop_lock");
        ok &= sym(a.thread_loop_unlock, "pw_thread_loop_unlock");
        ok &= sym(a.thread_loop_get_time, "pw_thread_loop_get_time");
        ok &= sym(a.thread_loop_timed_wait_full, "pw_thread_loop_timed_wait_full");
        ok &= sym(a.thread_loop_signal, "pw_thread_loop_signal");
        ok &= sym(a.stream_new_simple, "pw_stream_new_simple");
        ok &= sym(a.stream_destroy, "pw_stream_destroy");
        ok &= sym(a.stream_connect, "pw_stream_connect");
        ok &= sym(a.stream_disconnect, "pw_stream_disconnect");
        ok &= sym(a.stream_set_active, "pw_stream_set_active");
        ok &= sym(a.stream_flush, "pw_stream_flush");
        ok &= sym(a.stream_dequeue_buffer, "pw_stream_dequeue_buffer");
        ok &= sym(a.stream_queue_buffer, "pw_stream_queue_buffer");
        ok &= sym(a.stream_get_time_n, "pw_stream_get_time_n");
        // Optional helper on PipeWire >= 1.1
        sym(a.stream_get_nsec, "pw_stream_get_nsec");

        if (!ok) {
            dlclose(a.handle);
            a.handle = nullptr;
            return a;
        }
        a.init(nullptr, nullptr);
        a.loaded = true;
        return a;
    }();
    return api;
}

class PipeWireDevice final : public AudioDevice {
public:
    ~PipeWireDevice() override { Close(); }

    bool Open(const DeviceConfig& cfg, DeviceCallback* cb) override {
        Close();
        if (!cb) return false;
        const PwApi& api = LoadPwApi();
        if (!api.loaded) return false;

        std::lock_guard<std::mutex> lock(controlMutex_);
        api_ = &api;
        cfg_ = cfg;
        cb_ = cb;

        // Try exclusive first only if requested; fall back to shared if the device is busy.
        if (cfg.exclusive) {
            if (ConnectStream_l(true)) return true;
            TeardownStream_l();
        }
        if (ConnectStream_l(false)) return true;
        TeardownStream_l();
        return false;
    }

    bool Start() override {
        std::lock_guard<std::mutex> lock(controlMutex_);
        if (!opened_ || !stream_ || !loop_) return false;
        if (started_) return true;

        bool needAnnounce = false;
        api_->thread_loop_lock(loop_);
        if (announcePending_) {
            announcePending_ = false;
            needAnnounce = true;
        }
        api_->thread_loop_unlock(loop_);
        if (needAnnounce) cb_->OnDeviceChanged(CurrentInfo());

        renderEnabled_.store(true, std::memory_order_release);
        api_->thread_loop_lock(loop_);
        const int r = api_->stream_set_active(stream_, true);
        api_->thread_loop_unlock(loop_);
        if (r < 0) {
            GateRender();
            return false;
        }
        started_ = true;
        return true;
    }

    void Stop() override {
        std::lock_guard<std::mutex> lock(controlMutex_);
        if (!started_ || !stream_ || !loop_) return;
        started_ = false;
        renderEnabled_.store(false, std::memory_order_release);
        api_->thread_loop_lock(loop_);
        api_->stream_set_active(stream_, false);
        api_->stream_flush(stream_, false);
        api_->thread_loop_unlock(loop_);
        GateRender();
    }

    void Close() override {
        std::lock_guard<std::mutex> lock(controlMutex_);
        started_ = false;
        renderEnabled_.store(false, std::memory_order_release);
        if (loop_) {
            api_->thread_loop_lock(loop_);
            opened_ = false;
            announcePending_ = false;
            api_->thread_loop_unlock(loop_);
        } else {
            opened_ = false;
            announcePending_ = false;
        }
        TeardownStream_l();
    }

    DeviceInfo Info() const override { return CurrentInfo(); }

private:
    static void OnStateChanged(void* userdata, enum pw_stream_state /*old*/, enum pw_stream_state state,
                               const char* /*error*/) {
        static_cast<PipeWireDevice*>(userdata)->HandleStateChanged(state);
    }

    static void OnParamChanged(void* userdata, uint32_t id, const struct spa_pod* param) {
        static_cast<PipeWireDevice*>(userdata)->HandleParamChanged(id, param);
    }

    static void OnProcess(void* userdata) {
        static_cast<PipeWireDevice*>(userdata)->HandleProcess();
    }

    bool ConnectStream_l(bool exclusive) {
        loop_ = api_->thread_loop_new("UNAudio PW", nullptr);
        if (!loop_) return false;

        const int reqChannels = cfg_.channels > 0 ? cfg_.channels : kDefaultChannels;
        const int reqRate = cfg_.sampleRate > 0 ? cfg_.sampleRate : 0;
        // Keep the 128-frame low-latency target even if exclusive mode falls back to shared.
        const int reqPeriod =
            cfg_.bufferFrames > 0 ? cfg_.bufferFrames : (cfg_.exclusive ? kLowLatencyPeriodFrames : kDefaultPeriodFrames);
        const int latencyRate = reqRate > 0 ? reqRate : kDefaultSampleRate;

        char latencyProp[64];
        std::snprintf(latencyProp, sizeof(latencyProp), "%d/%d", reqPeriod, latencyRate);

        struct pw_properties* props = nullptr;
        if (reqRate > 0) {
            char rateProp[64];
            std::snprintf(rateProp, sizeof(rateProp), "1/%d", reqRate);
            props = api_->properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
                                         PW_KEY_MEDIA_ROLE, "Game", PW_KEY_APP_NAME, "UNAudio", PW_KEY_NODE_NAME,
                                         "UNAudio", PW_KEY_NODE_LATENCY, latencyProp, PW_KEY_NODE_RATE, rateProp,
                                         nullptr);
        } else {
            props = api_->properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
                                         PW_KEY_MEDIA_ROLE, "Game", PW_KEY_APP_NAME, "UNAudio", PW_KEY_NODE_NAME,
                                         "UNAudio", PW_KEY_NODE_LATENCY, latencyProp, nullptr);
        }
        if (!props) return false;

        events_ = {};
        events_.version = PW_VERSION_STREAM_EVENTS;
        events_.state_changed = &PipeWireDevice::OnStateChanged;
        events_.param_changed = &PipeWireDevice::OnParamChanged;
        events_.process = &PipeWireDevice::OnProcess;

        state_ = PW_STREAM_STATE_UNCONNECTED;
        negotiatedRate_ = 0;
        negotiatedChannels_ = 0;
        exclusive_ = exclusive;
        rtRate_.store(latencyRate, std::memory_order_relaxed);
        rtChannels_.store(reqChannels, std::memory_order_relaxed);
        rtPeriod_.store(reqPeriod, std::memory_order_relaxed);
        lastLeadNs_.store(FramesToNs(reqPeriod * 2, latencyRate), std::memory_order_relaxed);
        measuredLatencyFrames_.store(reqPeriod * 2, std::memory_order_relaxed);
        measuredPeriodFrames_.store(reqPeriod, std::memory_order_relaxed);
        threadNamed_.store(false, std::memory_order_relaxed);

        api_->thread_loop_lock(loop_);
        stream_ = api_->stream_new_simple(api_->thread_loop_get_loop(loop_), "UNAudio", props, &events_, this);
        if (!stream_) {
            api_->thread_loop_unlock(loop_);
            return false;
        }

        uint8_t podBuf[1024];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
        struct spa_audio_info_raw raw{};
        raw.format = SPA_AUDIO_FORMAT_F32;
        raw.channels = static_cast<uint32_t>(reqChannels);
        raw.rate = static_cast<uint32_t>(reqRate);
        if (reqChannels == 1) {
            raw.position[0] = SPA_AUDIO_CHANNEL_MONO;
        } else if (reqChannels == 2) {
            raw.position[0] = SPA_AUDIO_CHANNEL_FL;
            raw.position[1] = SPA_AUDIO_CHANNEL_FR;
        } else {
            raw.flags = SPA_AUDIO_FLAG_UNPOSITIONED;
        }
        const struct spa_pod* params[1];
        params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &raw);

        // Connect active while renderEnabled_ is false so WirePlumber links the node
        // and delivers SPA_PARAM_Format immediately; pause right after negotiation.
        uint32_t flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
        if (exclusive) flags |= PW_STREAM_FLAG_EXCLUSIVE;

        if (api_->stream_connect(stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY, static_cast<enum pw_stream_flags>(flags),
                                 params, 1) < 0) {
            api_->thread_loop_unlock(loop_);
            return false;
        }

        if (api_->thread_loop_start(loop_) < 0) {
            api_->thread_loop_unlock(loop_);
            return false;
        }

        struct timespec abstime{};
        api_->thread_loop_get_time(loop_, &abstime, kOpenTimeoutNs);
        while (state_ != PW_STREAM_STATE_ERROR &&
               !((state_ == PW_STREAM_STATE_PAUSED || state_ == PW_STREAM_STATE_STREAMING) && negotiatedRate_ > 0)) {
            if (api_->thread_loop_timed_wait_full(loop_, &abstime) != 0) break;
        }

        const bool ok = (state_ == PW_STREAM_STATE_PAUSED || state_ == PW_STREAM_STATE_STREAMING) &&
                        negotiatedRate_ > 0 && negotiatedChannels_ > 0;
        if (ok) {
            api_->stream_set_active(stream_, false);
            api_->stream_flush(stream_, false);
            rtRate_.store(negotiatedRate_, std::memory_order_release);
            rtChannels_.store(negotiatedChannels_, std::memory_order_release);
            rtPeriod_.store(reqPeriod, std::memory_order_release);
            lastLeadNs_.store(FramesToNs(reqPeriod * 2, negotiatedRate_), std::memory_order_relaxed);
            measuredLatencyFrames_.store(reqPeriod * 2, std::memory_order_relaxed);
            measuredPeriodFrames_.store(reqPeriod, std::memory_order_relaxed);
            PublishInfo(negotiatedRate_, negotiatedChannels_, reqPeriod, reqPeriod * 2);
            opened_ = true;
        }
        api_->thread_loop_unlock(loop_);
        if (ok) GateRender();
        return ok;
    }

    void TeardownStream_l() {
        GateRender();
        if (loop_) {
            if (stream_) {
                api_->thread_loop_lock(loop_);
                api_->stream_disconnect(stream_);
                api_->stream_destroy(stream_);
                stream_ = nullptr;
                api_->thread_loop_unlock(loop_);
            }
            api_->thread_loop_stop(loop_);
            api_->thread_loop_destroy(loop_);
            loop_ = nullptr;
        }
    }

    void GateRender() {
        renderEnabled_.store(false, std::memory_order_release);
        while (inCallback_.load(std::memory_order_acquire) != 0) std::this_thread::yield();
    }

    // Runs on PipeWire's thread loop (with loop lock held).
    void HandleStateChanged(enum pw_stream_state state) {
        state_ = state;
        if (loop_) api_->thread_loop_signal(loop_, false);
    }

    // Runs on PipeWire's thread loop (with loop lock held).
    void HandleParamChanged(uint32_t id, const struct spa_pod* param) {
        if (!param || id != SPA_PARAM_Format) return;
        uint32_t mediaType = 0, mediaSubtype = 0;
        if (spa_format_parse(param, &mediaType, &mediaSubtype) < 0) return;
        if (mediaType != SPA_MEDIA_TYPE_audio || mediaSubtype != SPA_MEDIA_SUBTYPE_raw) return;

        struct spa_audio_info_raw raw{};
        if (spa_format_audio_raw_parse(param, &raw) < 0) return;
        if (raw.rate == 0 || raw.channels == 0) return;

        const int newRate = static_cast<int>(raw.rate);
        const int newChannels = static_cast<int>(raw.channels);
        negotiatedRate_ = newRate;
        negotiatedChannels_ = newChannels;

        if (!opened_) {
            if (loop_) api_->thread_loop_signal(loop_, false);
            return;
        }

        if (newRate != rtRate_.load(std::memory_order_relaxed) ||
            newChannels != rtChannels_.load(std::memory_order_relaxed)) {
            const bool wasEnabled = renderEnabled_.exchange(false, std::memory_order_acq_rel);
            while (inCallback_.load(std::memory_order_acquire) != 0) std::this_thread::yield();

            rtRate_.store(newRate, std::memory_order_release);
            rtChannels_.store(newChannels, std::memory_order_release);
            const int period = measuredPeriodFrames_.load(std::memory_order_relaxed);
            const int latency = std::max(period * 2, measuredLatencyFrames_.load(std::memory_order_relaxed));
            PublishInfo(newRate, newChannels, period, latency);

            if (wasEnabled) {
                cb_->OnDeviceChanged(CurrentInfo());
                renderEnabled_.store(true, std::memory_order_release);
            } else {
                announcePending_ = true;
            }
        }
    }

    // Runs on PipeWire's realtime data thread (PW_STREAM_FLAG_RT_PROCESS).
    // Strictly lock-free and allocation-free.
    void HandleProcess() {
        inCallback_.fetch_add(1, std::memory_order_acq_rel);
        struct pw_buffer* b = api_->stream_dequeue_buffer(stream_);
        if (!b) {
            inCallback_.fetch_sub(1, std::memory_order_acq_rel);
            return;
        }

        struct spa_buffer* buf = b->buffer;
        float* dst = buf && buf->n_datas > 0 ? static_cast<float*>(buf->datas[0].data) : nullptr;
        struct spa_chunk* chunk = buf && buf->n_datas > 0 ? buf->datas[0].chunk : nullptr;
        if (!dst || !chunk) {
            api_->stream_queue_buffer(stream_, b);
            inCallback_.fetch_sub(1, std::memory_order_acq_rel);
            return;
        }

        const int channels = rtChannels_.load(std::memory_order_acquire);
        const int rate = rtRate_.load(std::memory_order_acquire);
        const uint32_t stride = static_cast<uint32_t>(sizeof(float) * channels);
        const uint32_t maxFrames = stride > 0 ? buf->datas[0].maxsize / stride : 0;
        uint32_t nFrames = b->requested > 0 ? static_cast<uint32_t>(b->requested)
                                            : static_cast<uint32_t>(rtPeriod_.load(std::memory_order_relaxed));
        if (nFrames == 0) nFrames = static_cast<uint32_t>(kDefaultPeriodFrames);
        if (nFrames > maxFrames) nFrames = maxFrames;

        if (!renderEnabled_.load(std::memory_order_acquire) || nFrames == 0) {
            std::memset(dst, 0, static_cast<size_t>(nFrames) * stride);
            chunk->offset = 0;
            chunk->stride = static_cast<int32_t>(stride);
            chunk->size = nFrames * stride;
            b->size = nFrames;
            api_->stream_queue_buffer(stream_, b);
            inCallback_.fetch_sub(1, std::memory_order_acq_rel);
            return;
        }

        if (!threadNamed_.exchange(true, std::memory_order_relaxed)) {
            SetCurrentThreadName("UNAudio PW");
            SetCurrentThreadRole(ThreadRole::AudioRealtime);
        }

        const int64_t nowNs = HostTimeNs();
        int64_t presentNs = 0;
        struct pw_time t{};
        if (api_->stream_get_time_n(stream_, &t, sizeof(t)) == 0 && t.now > 0 && t.rate.denom > 0 && t.rate.num > 0) {
            const int64_t pwNow = api_->stream_get_nsec ? static_cast<int64_t>(api_->stream_get_nsec(stream_)) : nowNs;
            const int64_t graphDelay = t.delay > 0 ? t.delay : 0;
            const int64_t graphDelayNs = static_cast<int64_t>((static_cast<__int128>(graphDelay) * t.rate.num * 1000000000LL) /
                                                              t.rate.denom);
            // Total delay from pwNow to speaker: (graphDelayNs - (pwNow - t.now)) + stream(buffered + queued).
            const int64_t remainingGraphNs = std::max<int64_t>(0, graphDelayNs - (pwNow - t.now));
            const int64_t streamDelayNs = FramesToNs(static_cast<int64_t>(t.buffered + t.queued), rate);
            const int64_t totalDelayNs = remainingGraphNs + streamDelayNs;
            const int64_t candidate = nowNs + totalDelayNs;
            if (candidate >= nowNs && candidate <= nowNs + kMaxPlausibleLatencyNs) {
                presentNs = candidate;
                lastLeadNs_.store(totalDelayNs, std::memory_order_relaxed);
                const int measuredFrames = static_cast<int>(totalDelayNs * rate / 1000000000LL);
                if (measuredFrames > 0 && measuredFrames < rate)
                    measuredLatencyFrames_.store(measuredFrames, std::memory_order_relaxed);
            }
        }
        if (presentNs == 0) presentNs = nowNs + lastLeadNs_.load(std::memory_order_relaxed);
        measuredPeriodFrames_.store(static_cast<int>(nFrames), std::memory_order_relaxed);

        cb_->OnRender(dst, static_cast<int>(nFrames), channels, presentNs);

        chunk->offset = 0;
        chunk->stride = static_cast<int32_t>(stride);
        chunk->size = nFrames * stride;
        b->size = nFrames;
        api_->stream_queue_buffer(stream_, b);
        inCallback_.fetch_sub(1, std::memory_order_acq_rel);
    }

    void PublishInfo(int rate, int channels, int period, int latency) {
        std::lock_guard<std::mutex> lock(infoMutex_);
        info_.sampleRate = rate;
        info_.channels = channels;
        info_.bufferFrames = period;
        info_.latencyFrames = latency;
        info_.exclusive = exclusive_;
        info_.backend = UNA_BACKEND_PIPEWIRE;
    }

    DeviceInfo CurrentInfo() const {
        DeviceInfo info;
        {
            std::lock_guard<std::mutex> lock(infoMutex_);
            info = info_;
        }
        const int livePeriod = measuredPeriodFrames_.load(std::memory_order_relaxed);
        const int liveLatency = measuredLatencyFrames_.load(std::memory_order_relaxed);
        if (livePeriod > 0) info.bufferFrames = livePeriod;
        if (liveLatency > 0) info.latencyFrames = liveLatency;
        return info;
    }

    const PwApi* api_ = nullptr;
    std::mutex controlMutex_;
    DeviceConfig cfg_{};
    DeviceCallback* cb_ = nullptr;
    struct pw_thread_loop* loop_ = nullptr;
    struct pw_stream* stream_ = nullptr;
    struct pw_stream_events events_{};

    enum pw_stream_state state_ = PW_STREAM_STATE_UNCONNECTED;
    int negotiatedRate_ = 0;
    int negotiatedChannels_ = 0;
    bool opened_ = false;
    bool started_ = false;
    bool exclusive_ = false;
    bool announcePending_ = false;

    // Read by RT thread (atomics avoid races even when HandleProcess outputs silence).
    std::atomic<int> rtRate_{kDefaultSampleRate};
    std::atomic<int> rtChannels_{kDefaultChannels};
    std::atomic<int> rtPeriod_{kDefaultPeriodFrames};

    std::atomic<bool> renderEnabled_{false};
    std::atomic<int> inCallback_{0};
    std::atomic<bool> threadNamed_{false};
    std::atomic<int64_t> lastLeadNs_{0};
    std::atomic<int> measuredLatencyFrames_{0};
    std::atomic<int> measuredPeriodFrames_{0};

    mutable std::mutex infoMutex_;
    DeviceInfo info_{};
};

} // namespace

std::unique_ptr<AudioDevice> CreatePipeWireDevice() { return std::make_unique<PipeWireDevice>(); }

} // namespace una

#endif // defined(__linux__) && !defined(__ANDROID__) && defined(UNA_HAVE_PIPEWIRE)
