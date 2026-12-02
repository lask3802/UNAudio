#include <gtest/gtest.h>

#include "BinderPool.h"
#include "unaudio.h"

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
    test::StartBinderThreadPool();  // see BinderPool.h
    ::testing::InitGoogleTest(&argc, argv);
    ::testing::UnitTest::GetInstance()->listeners().Append(new ShutDownLeftoverEngine);
    return RUN_ALL_TESTS();
}
