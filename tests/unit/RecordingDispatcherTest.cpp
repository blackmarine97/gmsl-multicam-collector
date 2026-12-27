#include <gtest/gtest.h>

#include <mutex>
#include <vector>

#include "storage/RecordingDispatcher.hpp"
#include "support/TestFrames.hpp"

using namespace gmsl;
using gmsl::test::makeFrame;

namespace {
constexpr TimestampNs kPeriod = 33'333'333;
constexpr TimestampNs kLimit = 2 * kNsPerMs;

struct Written {
    std::vector<std::uint64_t> sets;
    std::vector<std::uint64_t> segments;
};

class StubEncoder final : public IVideoEncoder {
public:
    void open(const EncoderSettings&) override { open_ = true; }
    std::vector<EncodedPacket> encode(const VideoFrame& f, bool) override {
        return {EncodedPacket{{0, 0, 0, 1, 0x65}, f.captureTsNs / kNsPerUs, true}};
    }
    std::vector<EncodedPacket> flush() override {
        open_ = false;
        return {};
    }
    bool isOpen() const override { return open_; }

private:
    bool open_{false};
};

class StubWriter final : public ISegmentWriter {
public:
    explicit StubWriter(Written& w) : w_(w) {}
    void open(const SegmentInfo& i) override {
        w_.segments.push_back(i.index);
        open_ = true;
    }
    void write(const EncodedPacket&, const FrameRecord& r) override { w_.sets.push_back(r.setId); }
    void close() override { open_ = false; }
    bool isOpen() const override { return open_; }
    std::uint64_t bytesWritten() const override { return 0; }

private:
    Written& w_;
    bool open_{false};
};

SyncedFrameSet makeSet(std::uint64_t id, TimestampNs ts, TimestampNs skew) {
    SyncedFrameSet s;
    s.setId = id;
    s.frames = {makeFrame(0, ts), makeFrame(1, ts + skew)};
    s.referenceTsNs = ts;
    s.skewNs = skew;
    s.complete = true;
    s.withinSpec = skew <= kLimit;
    return s;
}

/// Two channels; sets 0..5, one period apart, of which 0 and 3 are 5 ms apart.
Written recordSets(bool dropOutOfSpec, std::uint64_t& skipped) {
    Written ch0, ch1;
    ChannelRecorder r0(0, std::make_unique<StubEncoder>(), EncoderSettings{}, std::make_unique<StubWriter>(ch0), 8);
    ChannelRecorder r1(1, std::make_unique<StubEncoder>(), EncoderSettings{}, std::make_unique<StubWriter>(ch1), 8);
    SegmentScheduler scheduler(3 * kPeriod);
    RecordingDispatcher dispatcher({&r0, &r1}, scheduler);
    if (dropOutOfSpec) dispatcher.dropSetsAbove(kLimit);
    r0.start();
    r1.start();
    EXPECT_FALSE(dispatcher.segment());
    for (std::uint64_t k = 0; k < 6; ++k) {
        dispatcher.onSyncedSet(makeSet(k, static_cast<TimestampNs>(k + 1) * kPeriod, k % 3 == 0 ? 5 * kNsPerMs : 0));
        EXPECT_EQ(dispatcher.segment(), k / 3);
    }
    dispatcher.setRecording(false);
    dispatcher.onSyncedSet(makeSet(6, 7 * kPeriod, 0));
    EXPECT_FALSE(dispatcher.segment()) << "nothing is recorded any more";
    r0.stop();
    r1.stop();
    skipped = dispatcher.skippedSets();
    EXPECT_EQ(ch0.sets, ch1.sets) << "a set is recorded on every channel or on none";
    EXPECT_EQ(ch0.segments, ch1.segments);
    return ch0;
}
}  // namespace

TEST(RecordingDispatcher, OutOfSpecSetsAreRecordedByDefault) {
    std::uint64_t skipped = 99;
    EXPECT_EQ(recordSets(false, skipped).sets, (std::vector<std::uint64_t>{0, 1, 2, 3, 4, 5}));
    EXPECT_EQ(skipped, 0u);
}

TEST(RecordingDispatcher, DropsOutOfSpecSetsOnEveryChannelWhenAsked) {
    std::uint64_t skipped = 0;
    const Written w = recordSets(true, skipped);
    EXPECT_EQ(w.sets, (std::vector<std::uint64_t>{1, 2, 4, 5}));
    EXPECT_EQ(skipped, 2u);
    EXPECT_EQ(w.segments, (std::vector<std::uint64_t>{0, 1})) << "split on time, also at a skipped set";
}

/// Regression: a stop and a start between two sets were both acknowledged, but the video went
/// on in the same segment while the sensors moved to the next one.
TEST(RecordingDispatcher, StopAndStartBetweenTwoSetsSplitTheRecording) {
    Written ch0;
    ChannelRecorder r0(0, std::make_unique<StubEncoder>(), EncoderSettings{}, std::make_unique<StubWriter>(ch0), 8);
    SegmentScheduler scheduler(100 * kPeriod);
    SegmentTimeline timeline;
    RecordingDispatcher dispatcher({&r0}, scheduler, &timeline);
    r0.start();
    dispatcher.setRecording(true);  // already on: nothing to end
    dispatcher.onSyncedSet(makeSet(0, kPeriod, 0));
    dispatcher.setRecording(false);
    const auto next = timeline.nextIndex();  // where the sensors go on
    dispatcher.setRecording(true);
    dispatcher.onSyncedSet(makeSet(1, 2 * kPeriod, 0));
    EXPECT_EQ(dispatcher.segment(), next);
    dispatcher.onSyncedSet(makeSet(2, 3 * kPeriod, 0));
    r0.stop();
    EXPECT_EQ(ch0.segments, (std::vector<std::uint64_t>{0, 1}));
    EXPECT_EQ(ch0.sets, (std::vector<std::uint64_t>{0, 1, 2}));
}
