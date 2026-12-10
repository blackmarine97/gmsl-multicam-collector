#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "core/PeriodicTask.hpp"

using namespace gmsl;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
struct Recorder {
    std::mutex m;
    std::vector<Clock::time_point> starts;
    void mark() {
        std::lock_guard lock(m);
        starts.push_back(Clock::now());
    }
    std::vector<Clock::time_point> get() {
        std::lock_guard lock(m);
        return starts;
    }
};
}  // namespace

/// Regression: the task waited a full interval AFTER each run, so the period was
/// interval + run time (100 ms + 70 ms here: the 5th run came 680 ms after the 1st).
TEST(PeriodicTask, RunTimeDoesNotShiftTheSchedule) {
    Recorder r;
    {
        PeriodicTask task("test", 100ms, [&] {
            r.mark();
            std::this_thread::sleep_for(70ms);
        });
        task.start();
        std::this_thread::sleep_for(560ms);
        task.stop();
    }
    const auto starts = r.get();
    ASSERT_GE(starts.size(), 5u);
    EXPECT_LT(starts[4] - starts[0], 560ms) << "on a 100 ms grid this is 400 ms";
}

TEST(PeriodicTask, ARunLongerThanTheIntervalSkipsTicksInsteadOfBursting) {
    Recorder r;
    {
        std::atomic<bool> first{true};
        PeriodicTask task("test", 100ms, [&] {
            r.mark();
            if (first.exchange(false)) std::this_thread::sleep_for(130ms);  // overruns the 200 ms tick
        });
        task.start();
        std::this_thread::sleep_for(450ms);
        task.stop();
    }
    const auto starts = r.get();
    ASSERT_GE(starts.size(), 2u);
    // First run at 100 ms ends at 230 ms; the next is the 300 ms tick, not 200 ms fired late.
    EXPECT_GE(starts[1] - starts[0], 180ms);
}

TEST(PeriodicTask, AThrowingTaskKeepsItsSchedule) {
    std::atomic<int> calls{0};
    {
        PeriodicTask task("test", 20ms, [&] {
            ++calls;
            throw std::runtime_error("boom");
        });
        task.start();
        std::this_thread::sleep_for(150ms);
        task.stop();
    }
    EXPECT_GE(calls.load(), 3);
    EXPECT_THROW(PeriodicTask("bad", 0ms, [] {}), std::invalid_argument);
}
