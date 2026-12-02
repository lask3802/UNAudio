#pragma once

// Native tools run from adb shell (UNAudioTests, una_bundle_probe) have no binder thread
// pool, which every app process has. Without one, MediaCodec (Codec2) never delivers its
// callbacks: the platform decoder gets no output, and stopping the codec waits forever
// (the PlatformDecoder tests hung on a Pixel 7a). libbinder_ndk exists from API 29 and is
// looked up at run time, so the tools still build for API 23; below 29 nothing is started.

#if defined(__ANDROID__)
#include <dlfcn.h>

#include <cstdint>
#include <cstdio>

namespace test {

inline void StartBinderThreadPool() {
    void* binder = dlopen("libbinder_ndk.so", RTLD_NOW);
    auto setMax = binder ? reinterpret_cast<bool (*)(uint32_t)>(dlsym(binder, "ABinderProcess_setThreadPoolMaxThreadCount")) : nullptr;
    auto start = binder ? reinterpret_cast<void (*)()>(dlsym(binder, "ABinderProcess_startThreadPool")) : nullptr;
    if (!start) {
        std::fprintf(stderr, "no binder thread pool (libbinder_ndk needs API 29): the platform decoder may hang here\n");
        return;
    }
    if (setMax) setMax(4);
    start();
}

} // namespace test
#else
namespace test {
inline void StartBinderThreadPool() {}
} // namespace test
#endif
