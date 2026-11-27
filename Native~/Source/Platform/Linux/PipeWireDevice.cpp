// Native PipeWire output backend for Linux (loaded dynamically via dlopen so
// libUNAudio.so has no link-time dependency on libpipewire-0.3 and cleanly
// falls back to ALSA on systems without PipeWire).
//
// Threads & locking:
//   - A process-wide PwRuntime owns one pw_thread_loop + pw_context (avoids
//     per-Open context allocations and libpipewire context teardown leaks).
//   - PipeWire's realtime data thread invokes OnProcess (PW_STREAM_FLAG_RT_PROCESS):
//     strictly lock-free, allocation-free, reads pw_stream_get_time_n() for
//     presentation timestamps and pw_time.ticks for xrun detection.
//   - PipeWire's thread loop runs state_changed / param_changed / core error.
//   - Caller threads invoke Open / Start / Stop / Close under controlMutex_,
//     acquiring thread_loop_lock inside controlMutex_ (never the reverse).
//   - Info() takes only a leaf infoMutex_ (never touched on the RT thread).

#if defined(__linux__) && !defined(__ANDROID__) && defined(UNA_HAVE_PIPEWIRE)

#include "LinuxDevice.h"

#include "../../Core/Platform.h"
#include "unaudio.h"

#include <dlfcn.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace una {

namespace {

constexpr int kDefaultPeriodFrames = 256;    // 5.33 ms at 48 kHz (matches common PipeWire quantum)
constexpr int kLowLatencyPeriodFrames = 128; // 2.67 ms at 48 kHz (requested when exclusive=true)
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

    struct pw_context* (*context_new)(struct pw_loop* main_loop, struct pw_properties* props,
                                      size_t user_data_size) = nullptr;
    void (*context_destroy)(struct pw_context* context) = nullptr;
    struct pw_core* (*context_connect)(struct pw_context* context, struct pw_properties* properties,
                                       size_t user_data_size) = nullptr;
    int (*core_disconnect)(struct pw_core* core) = nullptr;

    struct pw_stream* (*stream_new)(struct pw_core* core, const char* name, struct pw_properties* props) = nullptr;
    void (*stream_add_listener)(struct pw_stream* stream, struct spa_hook* listener,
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
        ok &= sym(a.context_new, "pw_context_new");
        ok &= sym(a.context_destroy, "pw_context_destroy");
        ok &= sym(a.context_connect, "pw_context_connect");
        ok &= sym(a.core_disconnect, "pw_core_disconnect");
        ok &= sym(a.stream_new, "pw_stream_new");
        ok &= sym(a.stream_add_listener, "pw_stream_add_listener");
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

// Process-wide shared PipeWire thread loop + context so repeated Open/Close cycles
// do not recreate pw_context (avoids ~11 ms startup cost and libpipewire's per-context
// internal allocations). Intentionally leaked at process exit like GlobalEngine().
struct PwRuntime {
    const PwApi* api = nullptr;
    struct pw_thread_loop* loop = nullptr;
    struct pw_context* context = nullptr;
    bool ready = false;
};

PwRuntime* SharedPwRuntime() {
    static PwRuntime* rt = [] {
        auto* r = new PwRuntime();
        const PwApi& api = LoadPwApi();
        if (!api.loaded) return r;
        r->api = &api;
        r->loop = api.thread_loop_new("UNAudio PW", nullptr);
        if (!r->loop) return r;
        r->context = api.context_new(api.thread_loop_get_loop(r->loop), nullptr, 0);
        if (!r->context) {
            api.thread_loop_destroy(r->loop);
            r->loop = nullptr;
            return r;
        }
        if (api.thread_loop_start(r->loop) < 0) {
            api.context_destroy(r->context);
            api.thread_loop_destroy(r->loop);
            r->context = nullptr;
            r->loop = nullptr;
            return r;
        }
        r->ready = true;
        return r;
    }();
    return rt;
}

class PipeWireDevice final : public AudioDevice {
public:
    explicit PipeWireDevice(std::function<void()> onLost) : onLost_(std::move(onLost)) {}
    ~PipeWireDevice() override { Close(); }

    bool Open(const DeviceConfig& cfg, DeviceCallback* cb) override {
        Close();
        if (!cb) return false;
        PwRuntime* rt = SharedPwRuntime();
        if (!rt || !rt->ready) return false;

        std::lock_guard<std::mutex> lock(controlMutex_);
        rt_ = rt;
        api_ = rt->api;
        cfg_ = cfg;
        cb_ = cb;

        if (ConnectStream_l()) return true;
        TeardownStream_l();
        return false;
    }

    bool Start() override {
        std::lock_guard<std::mutex> lock(controlMutex_);
        if (!opened_ || !stream_ || !rt_) return false;
        if (started_) return true;

        // Hold the PipeWire thread-loop lock across announce check, OnDeviceChanged,
        // renderEnabled_, and stream_set_active so HandleParamChanged cannot slip in
        // between clearing announcePending_ and enabling render. The stream is inactive
        // here, so no OnRender callback is in flight while OnDeviceChanged runs.
        api_->thread_loop_lock(rt_->loop);
        if (lost_.load(std::memory_order_acquire)) {
            api_->thread_loop_unlock(rt_->loop);
            return false;
        }
        if (announcePending_) {
            announcePending_ = false;
            cb_->OnDeviceChanged(CurrentInfo());
        }
        prevTicksValid_.store(false, std::memory_order_relaxed);
        renderEnabled_.store(true, std::memory_order_seq_cst);
        const int r = api_->stream_set_active(stream_, true);
        api_->thread_loop_unlock(rt_->loop);
        if (r < 0) {
            GateRender();
            return false;
        }
        started_ = true;
        return true;
    }

    void Stop() override {
        std::lock_guard<std::mutex> lock(controlMutex_);
        if (!started_ || !stream_ || !rt_) return;
        started_ = false;
        renderEnabled_.store(false, std::memory_order_seq_cst);
        api_->thread_loop_lock(rt_->loop);
        api_->stream_set_active(stream_, false);
        api_->stream_flush(stream_, false);
        api_->thread_loop_unlock(rt_->loop);
        GateRender();
    }

    void Close() override {
        std::lock_guard<std::mutex> lock(controlMutex_);
        started_ = false;
        renderEnabled_.store(false, std::memory_order_seq_cst);
        if (rt_ && rt_->loop) {
            api_->thread_loop_lock(rt_->loop);
            opened_ = false;
            announcePending_ = false;
            api_->thread_loop_unlock(rt_->loop);
        } else {
            opened_ = false;
            announcePending_ = false;
        }
        TeardownStream_l();
    }

    DeviceInfo Info() const override { return CurrentInfo(); }

    uint64_t XRunCount() const override { return xruns_.load(std::memory_order_relaxed); }

private:
    static void OnCoreError(void* userdata, uint32_t id, int /*seq*/, int res, const char* /*message*/) {
        static_cast<PipeWireDevice*>(userdata)->HandleCoreError(id, res);
    }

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

    bool ConnectStream_l() {
        const int reqChannels = cfg_.channels > 0 ? cfg_.channels : kDefaultChannels;
        const int reqRate = cfg_.sampleRate > 0 ? cfg_.sampleRate : 0;
        // PipeWire controls latency via node.latency (shared graph quantum), not
        // PW_STREAM_FLAG_EXCLUSIVE (which locks other desktop apps out of the sink).
        // Map exclusive=true to a 128-frame low-latency quantum request while staying shared.
        const int reqPeriod =
            cfg_.bufferFrames > 0 ? cfg_.bufferFrames : (cfg_.exclusive ? kLowLatencyPeriodFrames : kDefaultPeriodFrames);
        const int latencyRate = reqRate > 0 ? reqRate : kDefaultSampleRate;

        char latencyProp[64];
        std::snprintf(latencyProp, sizeof(latencyProp), "%d/%d", reqPeriod, latencyRate);

        coreEvents_ = {};
        coreEvents_.version = PW_VERSION_CORE_EVENTS;
        coreEvents_.error = &PipeWireDevice::OnCoreError;

        streamEvents_ = {};
        streamEvents_.version = PW_VERSION_STREAM_EVENTS;
        streamEvents_.state_changed = &PipeWireDevice::OnStateChanged;
        streamEvents_.param_changed = &PipeWireDevice::OnParamChanged;
        streamEvents_.process = &PipeWireDevice::OnProcess;

        state_ = PW_STREAM_STATE_UNCONNECTED;
        coreErrored_ = false;
        negotiatedRate_ = 0;
        negotiatedChannels_ = 0;
        lost_.store(false, std::memory_order_relaxed);
        xruns_.store(0, std::memory_order_relaxed);
        prevTicksValid_.store(false, std::memory_order_relaxed);
        rtRate_.store(latencyRate, std::memory_order_relaxed);
        rtChannels_.store(reqChannels, std::memory_order_relaxed);
        rtPeriod_.store(reqPeriod, std::memory_order_relaxed);
        lastLeadNs_.store(FramesToNs(reqPeriod * 2, latencyRate), std::memory_order_relaxed);
        measuredLatencyFrames_.store(reqPeriod * 2, std::memory_order_relaxed);
        latencyMeasured_.store(false, std::memory_order_relaxed);
        measuredPeriodFrames_.store(reqPeriod, std::memory_order_relaxed);
        threadNamed_.store(false, std::memory_order_relaxed);

        api_->thread_loop_lock(rt_->loop);
        core_ = api_->context_connect(rt_->context, nullptr, 0);
        if (!core_) {
            api_->thread_loop_unlock(rt_->loop);
            return false;
        }
        std::memset(&coreListener_, 0, sizeof(coreListener_));
        pw_core_add_listener(core_, &coreListener_, &coreEvents_, this);
        coreListenerAdded_ = true;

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
        if (!props) {
            api_->thread_loop_unlock(rt_->loop);
            return false;
        }

        stream_ = api_->stream_new(core_, "UNAudio", props);
        if (!stream_) {
            api_->thread_loop_unlock(rt_->loop);
            return false;
        }
        std::memset(&streamListener_, 0, sizeof(streamListener_));
        api_->stream_add_listener(stream_, &streamListener_, &streamEvents_, this);
        streamListenerAdded_ = true;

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
        const uint32_t flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
        if (api_->stream_connect(stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY, static_cast<enum pw_stream_flags>(flags),
                                 params, 1) < 0) {
            api_->thread_loop_unlock(rt_->loop);
            return false;
        }

        struct timespec abstime{};
        api_->thread_loop_get_time(rt_->loop, &abstime, kOpenTimeoutNs);
        while (!coreErrored_ && state_ != PW_STREAM_STATE_ERROR &&
               !((state_ == PW_STREAM_STATE_PAUSED || state_ == PW_STREAM_STATE_STREAMING) && negotiatedRate_ > 0)) {
            if (api_->thread_loop_timed_wait_full(rt_->loop, &abstime) != 0) break;
        }

        const bool ok = !coreErrored_ &&
                        (state_ == PW_STREAM_STATE_PAUSED || state_ == PW_STREAM_STATE_STREAMING) &&
                        negotiatedRate_ > 0 && negotiatedChannels_ > 0;
        if (ok) {
            api_->stream_set_active(stream_, false);
            api_->stream_flush(stream_, false);
            rtRate_.store(negotiatedRate_, std::memory_order_release);
            rtChannels_.store(negotiatedChannels_, std::memory_order_release);
            rtPeriod_.store(reqPeriod, std::memory_order_release);
            lastLeadNs_.store(FramesToNs(reqPeriod * 2, negotiatedRate_), std::memory_order_relaxed);
            measuredLatencyFrames_.store(reqPeriod * 2, std::memory_order_relaxed);
            latencyMeasured_.store(false, std::memory_order_relaxed);
            measuredPeriodFrames_.store(reqPeriod, std::memory_order_relaxed);
            PublishInfo(negotiatedRate_, negotiatedChannels_, reqPeriod, reqPeriod * 2);
            opened_ = true;
        }
        api_->thread_loop_unlock(rt_->loop);
        if (ok) GateRender();
        return ok;
    }

    void TeardownStream_l() {
        GateRender();
        if (rt_ && rt_->loop) {
            api_->thread_loop_lock(rt_->loop);
            if (streamListenerAdded_) {
                spa_hook_remove(&streamListener_);
                streamListenerAdded_ = false;
            }
            if (stream_) {
                api_->stream_disconnect(stream_);
                api_->stream_destroy(stream_);
                stream_ = nullptr;
            }
            if (coreListenerAdded_) {
                spa_hook_remove(&coreListener_);
                coreListenerAdded_ = false;
            }
            if (core_) {
                api_->core_disconnect(core_);
                core_ = nullptr;
            }
            api_->thread_loop_unlock(rt_->loop);
        }
    }

    // Dekker-style gate using seq_cst so neither side can observe stale values.
    void GateRender() {
        renderEnabled_.store(false, std::memory_order_seq_cst);
        while (inCallback_.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();
    }

    void NotifyLost_l() {
        if (!opened_) return;
        renderEnabled_.store(false, std::memory_order_seq_cst);
        if (!lost_.exchange(true, std::memory_order_acq_rel)) {
            if (onLost_) onLost_();
        }
    }

    // Runs on PipeWire's thread loop (with loop lock held).
    void HandleCoreError(uint32_t id, int res) {
        if (id == PW_ID_CORE || res == -EPIPE || res == -ECONNRESET || res == -ESHUTDOWN) {
            coreErrored_ = true;
            if (rt_ && rt_->loop) api_->thread_loop_signal(rt_->loop, false);
            NotifyLost_l();
        }
    }

    // Runs on PipeWire's thread loop (with loop lock held).
    void HandleStateChanged(enum pw_stream_state state) {
        state_ = state;
        if (rt_ && rt_->loop) api_->thread_loop_signal(rt_->loop, false);
        if (opened_ && (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)) {
            NotifyLost_l();
        }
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
            if (rt_ && rt_->loop) api_->thread_loop_signal(rt_->loop, false);
            return;
        }

        if (newRate != rtRate_.load(std::memory_order_relaxed) ||
            newChannels != rtChannels_.load(std::memory_order_relaxed)) {
            const bool wasEnabled = renderEnabled_.exchange(false, std::memory_order_seq_cst);
            while (inCallback_.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();

            rtRate_.store(newRate, std::memory_order_release);
            rtChannels_.store(newChannels, std::memory_order_release);
            prevTicksValid_.store(false, std::memory_order_relaxed);
            const int period = measuredPeriodFrames_.load(std::memory_order_relaxed);
            const int latency = latencyMeasured_.load(std::memory_order_relaxed)
                                    ? measuredLatencyFrames_.load(std::memory_order_relaxed)
                                    : period * 2;
            PublishInfo(newRate, newChannels, period, latency);

            if (wasEnabled) {
                cb_->OnDeviceChanged(CurrentInfo());
                renderEnabled_.store(true, std::memory_order_seq_cst);
            } else {
                announcePending_ = true;
            }
        }
    }

    // Runs on PipeWire's realtime data thread (PW_STREAM_FLAG_RT_PROCESS).
    // Strictly lock-free and allocation-free.
    void HandleProcess() {
        inCallback_.fetch_add(1, std::memory_order_seq_cst);
        struct pw_buffer* b = api_->stream_dequeue_buffer(stream_);
        if (!b) {
            inCallback_.fetch_sub(1, std::memory_order_seq_cst);
            return;
        }

        struct spa_buffer* buf = b->buffer;
        float* dst = buf && buf->n_datas > 0 ? static_cast<float*>(buf->datas[0].data) : nullptr;
        struct spa_chunk* chunk = buf && buf->n_datas > 0 ? buf->datas[0].chunk : nullptr;
        if (!dst || !chunk) {
            api_->stream_queue_buffer(stream_, b);
            inCallback_.fetch_sub(1, std::memory_order_seq_cst);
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

        if (!renderEnabled_.load(std::memory_order_seq_cst) || nFrames == 0) {
            std::memset(dst, 0, static_cast<size_t>(nFrames) * stride);
            chunk->offset = 0;
            chunk->stride = static_cast<int32_t>(stride);
            chunk->size = nFrames * stride;
            b->size = nFrames;
            api_->stream_queue_buffer(stream_, b);
            inCallback_.fetch_sub(1, std::memory_order_seq_cst);
            return;
        }

        if (!threadNamed_.exchange(true, std::memory_order_relaxed)) {
            // Only name the thread; let PipeWire / module-rt manage RT scheduling priority.
            SetCurrentThreadName("UNAudio PW");
        }

        const int64_t nowNs = HostTimeNs();
        int64_t presentNs = 0;
        struct pw_time t{};
        if (api_->stream_get_time_n(stream_, &t, sizeof(t)) == 0 && t.now > 0 && t.rate.denom > 0 && t.rate.num > 0) {
            // Detect missed graph quanta (xruns) via discontinuities in pw_time.ticks.
            if (prevTicksValid_.load(std::memory_order_relaxed) && t.ticks > prevTicks_ && prevNFrames_ > 0 &&
                rate > 0) {
                const uint64_t deltaTicks = t.ticks - prevTicks_;
                const uint64_t expectedTicks =
                    (static_cast<uint64_t>(prevNFrames_) * static_cast<uint64_t>(t.rate.denom)) /
                    (static_cast<uint64_t>(rate) * static_cast<uint64_t>(t.rate.num));
                if (expectedTicks > 0 && deltaTicks > expectedTicks + std::max<uint64_t>(expectedTicks / 2, 1)) {
                    xruns_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            prevTicks_ = t.ticks;
            prevNFrames_ = nFrames;
            prevTicksValid_.store(true, std::memory_order_relaxed);

            const int64_t pwNow = api_->stream_get_nsec ? static_cast<int64_t>(api_->stream_get_nsec(stream_)) : nowNs;
            const int64_t graphDelay = t.delay > 0 ? t.delay : 0;
            const int64_t graphDelayNs = static_cast<int64_t>((static_cast<__int128>(graphDelay) * t.rate.num * 1000000000LL) /
                                                              t.rate.denom);
            const int64_t remainingGraphNs = std::max<int64_t>(0, graphDelayNs - (pwNow - t.now));
            const int64_t streamDelayNs = FramesToNs(static_cast<int64_t>(t.buffered + t.queued), rate);
            const int64_t totalDelayNs = remainingGraphNs + streamDelayNs;
            const int64_t candidate = nowNs + totalDelayNs;
            if (candidate >= nowNs && candidate <= nowNs + kMaxPlausibleLatencyNs) {
                presentNs = candidate;
                lastLeadNs_.store(totalDelayNs, std::memory_order_relaxed);
                const int measuredFrames = static_cast<int>(totalDelayNs * rate / 1000000000LL);
                if (measuredFrames >= 0 && measuredFrames < rate) {
                    measuredLatencyFrames_.store(measuredFrames, std::memory_order_relaxed);
                    latencyMeasured_.store(true, std::memory_order_release);
                }
            }
        }
        if (presentNs == 0) presentNs = nowNs + lastLeadNs_.load(std::memory_order_relaxed);
        measuredPeriodFrames_.store(static_cast<int>(nFrames), std::memory_order_relaxed);

        cb_->OnRender(dst, static_cast<int>(nFrames), channels, presentNs);

        // Count a callback overrun if rendering exceeded the period budget.
        const int64_t elapsedNs = HostTimeNs() - nowNs;
        const int64_t budgetNs = FramesToNs(static_cast<int64_t>(nFrames), rate);
        if (budgetNs > 0 && elapsedNs > budgetNs) {
            xruns_.fetch_add(1, std::memory_order_relaxed);
        }

        chunk->offset = 0;
        chunk->stride = static_cast<int32_t>(stride);
        chunk->size = nFrames * stride;
        b->size = nFrames;
        api_->stream_queue_buffer(stream_, b);
        inCallback_.fetch_sub(1, std::memory_order_seq_cst);
    }

    void PublishInfo(int rate, int channels, int period, int latency) {
        std::lock_guard<std::mutex> lock(infoMutex_);
        info_.sampleRate = rate;
        info_.channels = channels;
        info_.bufferFrames = period;
        info_.latencyFrames = latency;
        info_.exclusive = false;
        info_.backend = UNA_BACKEND_PIPEWIRE;
    }

    DeviceInfo CurrentInfo() const {
        DeviceInfo info;
        {
            std::lock_guard<std::mutex> lock(infoMutex_);
            info = info_;
        }
        const int livePeriod = measuredPeriodFrames_.load(std::memory_order_relaxed);
        if (livePeriod > 0) info.bufferFrames = livePeriod;
        if (latencyMeasured_.load(std::memory_order_acquire)) {
            info.latencyFrames = measuredLatencyFrames_.load(std::memory_order_relaxed);
        }
        return info;
    }

    std::function<void()> onLost_;
    PwRuntime* rt_ = nullptr;
    const PwApi* api_ = nullptr;
    std::mutex controlMutex_;
    DeviceConfig cfg_{};
    DeviceCallback* cb_ = nullptr;

    struct pw_core* core_ = nullptr;
    struct spa_hook coreListener_{};
    bool coreListenerAdded_ = false;
    struct pw_core_events coreEvents_{};

    struct pw_stream* stream_ = nullptr;
    struct spa_hook streamListener_{};
    bool streamListenerAdded_ = false;
    struct pw_stream_events streamEvents_{};

    enum pw_stream_state state_ = PW_STREAM_STATE_UNCONNECTED;
    bool coreErrored_ = false;
    int negotiatedRate_ = 0;
    int negotiatedChannels_ = 0;
    bool opened_ = false;
    bool started_ = false;
    bool announcePending_ = false;

    std::atomic<bool> lost_{false};
    std::atomic<uint64_t> xruns_{0};
    std::atomic<bool> prevTicksValid_{false};
    uint64_t prevTicks_ = 0;
    uint32_t prevNFrames_ = 0;

    std::atomic<int> rtRate_{kDefaultSampleRate};
    std::atomic<int> rtChannels_{kDefaultChannels};
    std::atomic<int> rtPeriod_{kDefaultPeriodFrames};

    std::atomic<bool> renderEnabled_{false};
    std::atomic<int> inCallback_{0};
    std::atomic<bool> threadNamed_{false};
    std::atomic<int64_t> lastLeadNs_{0};
    std::atomic<int> measuredLatencyFrames_{0};
    std::atomic<bool> latencyMeasured_{false};
    std::atomic<int> measuredPeriodFrames_{0};

    mutable std::mutex infoMutex_;
    DeviceInfo info_{};
};

} // namespace

std::unique_ptr<AudioDevice> CreatePipeWireDevice(std::function<void()> onLost) {
    return std::make_unique<PipeWireDevice>(std::move(onLost));
}

} // namespace una

#endif // defined(__linux__) && !defined(__ANDROID__) && defined(UNA_HAVE_PIPEWIRE)
