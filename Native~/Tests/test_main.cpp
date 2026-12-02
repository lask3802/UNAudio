#include <gtest/gtest.h>

#include "unaudio.h"

#include <cstdio>

namespace {

// A test that calls una_init itself and stops at a failed ASSERT returns before its
// una_shutdown. Left running, that engine makes every later test that starts its own fail
// too, which buries the one real failure under a cascade. Shut it down between tests.
class ShutDownLeftoverEngine : public ::testing::EmptyTestEventListener {
    void OnTestEnd(const ::testing::TestInfo& info) override {
        if (!una_is_initialized()) return;
        if (info.result() && info.result()->Passed())
            std::fprintf(stderr, "[ WARNING  ] %s.%s left the engine running\n", info.test_suite_name(), info.name());
        una_shutdown();
    }
};

} // namespace

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::UnitTest::GetInstance()->listeners().Append(new ShutDownLeftoverEngine);
    return RUN_ALL_TESTS();
}
