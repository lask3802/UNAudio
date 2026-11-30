// Linux platform device selector and disconnect recovery manager:
//   - Prefers native PipeWire (loaded dynamically via dlopen so the plugin runs
//     on systems without libpipewire) and falls back to ALSA when PipeWire is
//     unavailable. UNAUDIO_LINUX_BACKEND=pipewire|alsa forces a specific backend.
//   - On an unexpected PipeWire disconnect (client destroyed, PipeWire/WirePlumber
//     restart), notifies Engine via OnDeviceLost(), tears down the dead stream,
//     retries PipeWire, and falls back to ALSA if PipeWire remains unavailable,
//     announcing the recovered backend via OnDeviceChanged() before resuming.

#if defined(__linux__) && !defined(__ANDROID__)

#include "LinuxDevice.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace una {

namespace {

class LinuxDevice final : public AudioDevice {
public:
    ~LinuxDevice() override { Close(); }

    bool Open(const DeviceConfig& cfg, DeviceCallback* cb) override {
        std::lock_guard<std::mutex> api(apiMutex_);
        CloseLocked();
        if (!cb) return false;

        cfg_ = cfg;
        cb_ = cb;
        const char* forced = std::getenv("UNAUDIO_LINUX_BACKEND");
        wantPipeWire_ = !forced || std::strcmp(forced, "alsa") != 0;
        wantAlsa_ = !forced || std::strcmp(forced, "pipewire") != 0;

        auto dev = OpenBackend(wantPipeWire_, wantAlsa_);
        if (!dev) return false;

        priorXruns_.store(0, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(implMutex_);
            lastInfo_ = dev->Info();
            impl_ = std::move(dev);
        }
        opened_ = true;
        return true;
    }

    bool Start() override {
        std::lock_guard<std::mutex> api(apiMutex_);
        if (!opened_) return false;
        if (started_) return true;

        std::unique_ptr<AudioDevice> existing;
        {
            std::lock_guard<std::mutex> lock(implMutex_);
            existing.swap(impl_);
        }
        bool reopened = false;
        if (!existing) {
            // A prior Stop() may have interrupted disconnect recovery.
            existing = OpenBackend(wantPipeWire_, wantAlsa_);
            if (!existing) return false;
            reopened = true;
        }

        const DeviceInfo info = existing->Info();
        if (reopened) cb_->OnDeviceChanged(info);

        {
            std::lock_guard<std::mutex> lock(recoveryMutex_);
            stopRecovery_ = false;
            lostPending_ = false;
        }

        const bool ok = existing->Start();
        {
            std::lock_guard<std::mutex> lock(implMutex_);
            lastInfo_ = info;
            impl_ = std::move(existing);
        }
        if (!ok) return false;

        started_ = true;
        recoveryThread_ = std::thread([this] { RecoveryLoop(); });
        return true;
    }

    void Stop() override {
        std::lock_guard<std::mutex> api(apiMutex_);
        StopLocked();
    }

    void Close() override {
        std::lock_guard<std::mutex> api(apiMutex_);
        CloseLocked();
    }

    DeviceInfo Info() const override {
        std::lock_guard<std::mutex> lock(implMutex_);
        return impl_ ? impl_->Info() : lastInfo_;
    }

    uint64_t XRunCount() const override {
        std::lock_guard<std::mutex> lock(implMutex_);
        return priorXruns_.load(std::memory_order_relaxed) + (impl_ ? impl_->XRunCount() : 0);
    }

private:
    std::unique_ptr<AudioDevice> OpenBackend(bool tryPipeWire, bool tryAlsa) {
#if defined(UNA_HAVE_PIPEWIRE)
        if (tryPipeWire) {
            auto pw = CreatePipeWireDevice([this] { SignalLost(); });
            if (pw && pw->Open(cfg_, cb_)) return pw;
        }
#else
        (void)tryPipeWire;
#endif
        if (tryAlsa) {
            auto alsa = CreateAlsaDevice();
            if (alsa && alsa->Open(cfg_, cb_)) return alsa;
        }
        return nullptr;
    }

    // Invoked from PipeWire's thread loop on unexpected stream/core error.
    // Takes only the leaf recoveryMutex_ so it can never deadlock with Stop/Close.
    void SignalLost() {
        {
            std::lock_guard<std::mutex> lock(recoveryMutex_);
            if (stopRecovery_) return;
            lostPending_ = true;
        }
        recoveryCv_.notify_one();
    }

    bool InterruptibleWaitMs(int ms) {
        std::unique_lock<std::mutex> lock(recoveryMutex_);
        return !recoveryCv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return stopRecovery_; });
    }

    void RecoveryLoop() {
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(recoveryMutex_);
                recoveryCv_.wait(lock, [this] { return stopRecovery_ || lostPending_; });
                if (stopRecovery_) return;
                lostPending_ = false;
            }

            // Tear down the disconnected backend before announcing loss / reconnecting.
            std::unique_ptr<AudioDevice> dead;
            {
                std::lock_guard<std::mutex> lock(implMutex_);
                if (impl_) {
                    lastInfo_ = impl_->Info();
                    priorXruns_.fetch_add(impl_->XRunCount(), std::memory_order_relaxed);
                    dead = std::move(impl_);
                }
            }
            if (dead) {
                dead->Stop();
                dead->Close();
                dead.reset();
            }

            cb_->OnDeviceLost();

            // Retry PipeWire quickly first (handles client kick or quick daemon restart);
            // after 3 failed PipeWire attempts, allow automatic fallback to ALSA.
            int pwAttempts = 0;
            while (true) {
                {
                    std::lock_guard<std::mutex> lock(recoveryMutex_);
                    if (stopRecovery_) return;
                }

                const bool allowAlsaNow = wantAlsa_ && (!wantPipeWire_ || pwAttempts >= 3);
                auto fresh = OpenBackend(wantPipeWire_, allowAlsaNow);
                ++pwAttempts;

                if (fresh) {
                    {
                        std::lock_guard<std::mutex> lock(recoveryMutex_);
                        if (stopRecovery_) {
                            fresh->Close();
                            return;
                        }
                        lostPending_ = false;
                    }
                    const DeviceInfo info = fresh->Info();
                    {
                        std::lock_guard<std::mutex> lock(implMutex_);
                        lastInfo_ = info;
                    }
                    cb_->OnDeviceChanged(info);
                    if (fresh->Start()) {
                        std::lock_guard<std::mutex> lock(implMutex_);
                        lastInfo_ = fresh->Info();
                        impl_ = std::move(fresh);
                        break;
                    }
                    fresh->Close();
                }

                const int delayMs = pwAttempts <= 3 ? 200 : 500;
                if (!InterruptibleWaitMs(delayMs)) return;
            }
        }
    }

    void StopRecoveryThread() {
        {
            std::lock_guard<std::mutex> lock(recoveryMutex_);
            stopRecovery_ = true;
        }
        recoveryCv_.notify_all();
        if (recoveryThread_.joinable()) recoveryThread_.join();
    }

    void StopLocked() {
        if (!started_) return;
        started_ = false;
        StopRecoveryThread();
        std::unique_ptr<AudioDevice> dev;
        {
            std::lock_guard<std::mutex> lock(implMutex_);
            dev.swap(impl_);
        }
        if (dev) {
            dev->Stop();
            std::lock_guard<std::mutex> lock(implMutex_);
            lastInfo_ = dev->Info();
            impl_ = std::move(dev);
        }
    }

    void CloseLocked() {
        StopLocked();
        opened_ = false;
        std::unique_ptr<AudioDevice> dev;
        {
            std::lock_guard<std::mutex> lock(implMutex_);
            if (impl_) {
                priorXruns_.fetch_add(impl_->XRunCount(), std::memory_order_relaxed);
                dev = std::move(impl_);
            }
            lastInfo_ = DeviceInfo{};
        }
        if (dev) dev->Close();
    }

    std::mutex apiMutex_;
    DeviceConfig cfg_{};
    DeviceCallback* cb_ = nullptr;
    bool opened_ = false;
    bool started_ = false;
    bool wantPipeWire_ = true;
    bool wantAlsa_ = true;

    mutable std::mutex implMutex_;
    std::unique_ptr<AudioDevice> impl_;
    DeviceInfo lastInfo_{};
    std::atomic<uint64_t> priorXruns_{0};

    std::mutex recoveryMutex_;
    std::condition_variable recoveryCv_;
    bool stopRecovery_ = false;
    bool lostPending_ = false;
    std::thread recoveryThread_;
};

} // namespace

std::unique_ptr<AudioDevice> CreatePlatformDevice() { return std::make_unique<LinuxDevice>(); }

} // namespace una

#endif // defined(__linux__) && !defined(__ANDROID__)
