// Linux platform device selector: prefers native PipeWire (loaded dynamically
// via dlopen so the plugin runs on systems without libpipewire) and falls back
// to ALSA when PipeWire is unavailable. UNAUDIO_LINUX_BACKEND=pipewire|alsa
// forces a specific backend for testing.

#if defined(__linux__) && !defined(__ANDROID__)

#include "LinuxDevice.h"

#include <cstdlib>
#include <cstring>
#include <mutex>

namespace una {

namespace {

class LinuxDevice final : public AudioDevice {
public:
    ~LinuxDevice() override { Close(); }

    bool Open(const DeviceConfig& cfg, DeviceCallback* cb) override {
        Close();
        if (!cb) return false;

        const char* forced = std::getenv("UNAUDIO_LINUX_BACKEND");
        const bool wantPipeWire = !forced || std::strcmp(forced, "alsa") != 0;
        const bool wantAlsa = !forced || std::strcmp(forced, "pipewire") != 0;

        std::unique_ptr<AudioDevice> dev;
#if defined(UNA_HAVE_PIPEWIRE)
        if (wantPipeWire) {
            auto pw = CreatePipeWireDevice();
            if (pw && pw->Open(cfg, cb)) dev = std::move(pw);
        }
#else
        (void)wantPipeWire;
#endif
        if (!dev && wantAlsa) {
            auto alsa = CreateAlsaDevice();
            if (alsa && alsa->Open(cfg, cb)) dev = std::move(alsa);
        }
        if (!dev) return false;

        std::lock_guard<std::mutex> lock(mutex_);
        impl_ = std::move(dev);
        return true;
    }

    bool Start() override {
        AudioDevice* dev = Impl();
        return dev ? dev->Start() : false;
    }

    void Stop() override {
        if (AudioDevice* dev = Impl()) dev->Stop();
    }

    void Close() override {
        std::unique_ptr<AudioDevice> dev;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            dev = std::move(impl_);
        }
        if (dev) dev->Close();
    }

    DeviceInfo Info() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return impl_ ? impl_->Info() : DeviceInfo{};
    }

private:
    AudioDevice* Impl() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return impl_.get();
    }

    mutable std::mutex mutex_;
    std::unique_ptr<AudioDevice> impl_;
};

} // namespace

std::unique_ptr<AudioDevice> CreatePlatformDevice() { return std::make_unique<LinuxDevice>(); }

} // namespace una

#endif // defined(__linux__) && !defined(__ANDROID__)
