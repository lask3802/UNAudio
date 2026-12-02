#include <gtest/gtest.h>

#include "unaudio.h"

#if defined(__ANDROID__)
#include <dlfcn.h>

#include <cstdint>
#endif

namespace {

// A test that calls una_init itself and stops at a failed ASSERT returns before its
// una_shutdown. Left running, that engine makes every later test that starts its own fail
// too, which buries the one real failure under a cascade. Shut it down between tests.
class ShutDownLeftoverEngine : public ::testing::EmptyTestEventListener {
    void OnTestEnd(const ::testing::TestInfo& info) override {
        if (!una_is_initialized()) return;
        // Still the current test here (listeners appended last run first in OnTestEnd), so the
        // failure is the test's own. A failed test is already reported.
        if (info.result() && info.result()->Passed()) ADD_FAILURE() << "the test left the engine running";
        una_shutdown();
    }
};

} // namespace

int main(int argc, char** argv) {
#if defined(__ANDROID__)
    // An app process has a binder thread pool; a test binary run from adb shell does not, and
    // without one MediaCodec (Codec2) never delivers its callbacks, so the PlatformDecoder
    // tests hung on a Pixel 7a. libbinder_ndk is looked up at run time (API 29+).
    if (void* binder = dlopen("libbinder_ndk.so", RTLD_NOW)) {
        auto setMax = reinterpret_cast<bool (*)(uint32_t)>(dlsym(binder, "ABinderProcess_setThreadPoolMaxThreadCount"));
        auto start = reinterpret_cast<void (*)()>(dlsym(binder, "ABinderProcess_startThreadPool"));
        if (setMax) setMax(4);
        if (start) start();
    }
#endif
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::UnitTest::GetInstance()->listeners().Append(new ShutDownLeftoverEngine);
    return RUN_ALL_TESTS();
}
