#include <gtest/gtest.h>

#include <chrono>
#include <mutex>
#include <thread>

#include "support/TestFrames.hpp"
#include "sync/SyncStage.hpp"

using namespace gmsl;
using gmsl::test::makeStamp;
using namespace std::chrono_literals;

namespace {
constexpr TimestampNs kPeriod = 33'333'333;

struct Collector final : ISyncedSetListener {
    std::mutex m;
    std::size_t complete{0};
    std::size_t partial{0};
    void onSyncedSet(const SyncedFrameSet& set) override {
        std::lock_guard lock(m);
        (set.complete ? complete : partial)++;
    }
};

SyncConfig config() {
    SyncConfig c;
    c.channelCount = 4;
    return c;
}
}  // namespace

/// Regression: after a stall every queued frame is already older than maxWait.
/// Timeouts used to be judged after each single pop, so channel 0 was declared
/// alone, its partners were rejected as late, and complete sets collapsed.
TEST(SyncStage, BacklogOlderThanMaxWaitStillFormsCompleteSets) {
    ManualClock clock(10 * kNsPerSec);  // far later than every capture timestamp below
    SyncStage stage(config(), clock, 256);
    Collector collector;
    stage.addListener(collector);

    constexpr int kSets = 20;
    for (int k = 0; k < kSets; ++k)
        for (int ch = 0; ch < 4; ++ch) stage.onFrame(makeStamp(ch, kNsPerSec + k * kPeriod + ch * 50 * kNsPerUs));

    stage.start();
    std::this_thread::sleep_for(50ms);
    stage.stop();

    EXPECT_EQ(collector.complete, static_cast<std::size_t>(kSets));
    EXPECT_EQ(collector.partial, 0u);
    EXPECT_EQ(stage.stats().lateFrames, 0u);
}

TEST(SyncStage, StopFlushesPartialSets) {
    SteadyClock clock;
    SyncStage stage(config(), clock, 16);
    Collector collector;
    stage.addListener(collector);
    stage.start();
    stage.onFrame(makeStamp(0, clock.now()));
    stage.stop();
    EXPECT_EQ(collector.partial, 1u);
    EXPECT_EQ(collector.complete, 0u);
}

TEST(SyncStage, QueueOverflowDropsOldestAndCounts) {
    SteadyClock clock;
    SyncStage stage(config(), clock, 4);
    for (int i = 0; i < 10; ++i) stage.onFrame(makeStamp(0, i * kPeriod));
    EXPECT_EQ(stage.stats().inputDropped, 6u);
    EXPECT_EQ(stage.stats().framesIn, 10u);
}

/// Regression: an exception on the sync thread called std::terminate, which killed
/// the collector together with every segment being written.
TEST(SyncStage, ExceptionInAListenerReachesTheOwnerThroughTheFuture) {
    struct Throws final : ISyncedSetListener {
        void onSyncedSet(const SyncedFrameSet&) override { throw std::runtime_error("listener failed"); }
    } listener;
    SteadyClock clock;
    SyncStage stage(config(), clock, 16);
    stage.addListener(listener);
    stage.start();
    const auto finished = stage.finished();
    const TimestampNs t = clock.now();
    for (int ch = 0; ch < 4; ++ch) stage.onFrame(makeStamp(ch, t));
    ASSERT_EQ(finished.wait_for(5s), std::future_status::ready);
    stage.onFrame(makeStamp(0, t + kPeriod));  // cameras keep going for a moment: harmless
    EXPECT_NO_THROW(stage.stop());
    EXPECT_THROW(finished.get(), std::runtime_error);
}
