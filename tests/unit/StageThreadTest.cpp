#include <gtest/gtest.h>

#include <chrono>
#include <stdexcept>

#include "core/StageThread.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

TEST(StageThread, FinishedIsReadyOnlyWhenTheStageEnds) {
    std::promise<void> release;
    StageThread t;
    t.start([gate = release.get_future().share()] { gate.wait(); });
    EXPECT_EQ(t.finished().wait_for(20ms), std::future_status::timeout);
    release.set_value();
    EXPECT_EQ(t.finished().wait_for(5s), std::future_status::ready);
    EXPECT_NO_THROW(t.finished().get());
}

TEST(StageThread, ExceptionReachesTheOwnerInsteadOfTerminating) {
    StageThread t;
    t.start([] { throw std::runtime_error("disk gone"); });
    EXPECT_NO_THROW(t.join());
    for (int reader = 0; reader < 2; ++reader) {  // shared: every reader gets it
        try {
            t.finished().get();
            FAIL() << "expected the stage's exception";
        } catch (const std::runtime_error& e) {
            EXPECT_STREQ(e.what(), "disk gone");
        }
    }
}
