#include <gtest/gtest.h>

#include <chrono>
#include <thread>

#include "storage/RecordingDispatcher.hpp"
#include "storage/SegmentTimeline.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

TEST(SegmentTimeline, DispatcherPublishesSegmentStartsAndProgress) {
    SegmentScheduler scheduler(kNsPerSec);
    SegmentTimeline timeline;
    RecordingDispatcher dispatcher({}, scheduler, &timeline);
    auto set = [&](std::uint64_t id, TimestampNs ts) {
        SyncedFrameSet s;
        s.setId = id;
        s.referenceTsNs = ts;
        dispatcher.onSyncedSet(s);
    };
    set(0, 0);
    set(1, 500 * kNsPerMs);
    set(2, 1033 * kNsPerMs);  // first set at or past 1 s: segment 1 starts here, not at 1.000
    EXPECT_EQ(timeline.indexAt(1020 * kNsPerMs, 0), 0u);
    EXPECT_EQ(timeline.indexAt(1033 * kNsPerMs, 0), 1u);
    EXPECT_EQ(timeline.latest(), 1033 * kNsPerMs);

    dispatcher.setRecording(false);
    set(3, 1066 * kNsPerMs);
    EXPECT_EQ(timeline.latest(), 1066 * kNsPerMs) << "progress continues while not recording";
    EXPECT_EQ(timeline.nextIndex(), 2u);
}

TEST(SegmentTimeline, IndexAtFollowsTheVideoStarts) {
    SegmentTimeline t;
    EXPECT_FALSE(t.indexAt(0, 0)) << "no video yet";
    t.segmentStarted(0, 1000);
    t.segmentStarted(1, 2050);  // starts drift: a set late each time
    t.segmentStarted(2, 3100);
    EXPECT_EQ(t.indexAt(500, 0), 0u) << "before the first start: the first segment";
    EXPECT_EQ(t.indexAt(2049, 0), 0u);
    EXPECT_EQ(t.indexAt(2050, 0), 1u);
    EXPECT_EQ(t.indexAt(9999, 0), 2u);
    EXPECT_EQ(t.nextIndex(), 3u);
}

TEST(SegmentTimeline, MinIndexSkipsAnEarlierRecording) {
    SegmentTimeline t;
    t.segmentStarted(0, 1000);
    t.segmentStarted(1, 2000);
    // Recording stopped at 2500 and restarts: nextIndex() was 2 when it stopped.
    EXPECT_FALSE(t.indexAt(3000, 2)) << "the new recording has no segment yet";
    t.segmentStarted(2, 3200);
    EXPECT_EQ(t.indexAt(3000, 2), 2u) << "a sample just before the restart's first set joins it";
    EXPECT_EQ(t.indexAt(1500, 2), 2u) << "never a segment of the earlier recording";
}

TEST(SegmentTimeline, WaitReturnsWhenTheVideoPassesTheSample) {
    SegmentTimeline t;
    t.segmentStarted(0, 0);
    t.advance(100);
    EXPECT_TRUE(t.waitCovered(100, 0, 0ms));
    EXPECT_FALSE(t.waitCovered(200, 0, 10ms)) << "video is behind";
    EXPECT_FALSE(t.waitCovered(50, 1, 10ms)) << "segment 1 has not started";

    std::thread video([&] {
        std::this_thread::sleep_for(20ms);
        t.advance(300);
    });
    EXPECT_TRUE(t.waitCovered(200, 0, 5s));
    video.join();

    t.close();
    EXPECT_TRUE(t.waitCovered(1'000'000, 7, 5s)) << "closed: nothing more to wait for";
}

TEST(SegmentTimeline, KeepsOnlyTheNewestStarts) {
    SegmentTimeline t(2);
    for (std::uint64_t i = 0; i < 5; ++i) t.segmentStarted(i, static_cast<TimestampNs>(i * 1000));
    EXPECT_EQ(t.indexAt(4500, 0), 4u);
    EXPECT_EQ(t.indexAt(100, 0), 3u) << "older starts are forgotten; the oldest kept is the answer";
    EXPECT_THROW(SegmentTimeline(0), std::invalid_argument);
}
