#include <gtest/gtest.h>

#include <algorithm>
#include <random>

#include "support/TestFrames.hpp"
#include "sync/FrameSynchronizer.hpp"

using namespace gmsl;
using gmsl::test::makeStamp;

namespace {
constexpr TimestampNs kPeriod = 33'333'333;  // 30 fps
constexpr TimestampNs us(long long v) { return v * kNsPerUs; }
constexpr TimestampNs ms(long long v) { return v * kNsPerMs; }

SyncConfig config4() {
    SyncConfig c;
    c.channelCount = 4;
    c.matchWindowNs = ms(10);
    c.maxSkewNs = ms(2);
    c.maxWaitNs = ms(100);
    return c;
}
}  // namespace

TEST(SyncConfig, RejectsWindowWiderThanHalfPeriod) {
    SyncConfig c = config4();
    c.matchWindowNs = ms(20);
    EXPECT_THROW(c.validate(30.0), std::invalid_argument);
    c.matchWindowNs = ms(10);
    EXPECT_NO_THROW(c.validate(30.0));
}

TEST(FrameSynchronizer, GroupsAlignedFramesIntoCompleteSet) {
    FrameSynchronizer sync(config4());
    const TimestampNs t = ms(1000);
    sync.push(makeStamp(0, t + us(100)));
    sync.push(makeStamp(1, t + us(400)));
    sync.push(makeStamp(2, t));
    sync.push(makeStamp(3, t + us(250)));

    auto sets = sync.poll(t);
    ASSERT_EQ(sets.size(), 1u);
    EXPECT_TRUE(sets[0].complete);
    EXPECT_TRUE(sets[0].withinSpec);
    EXPECT_EQ(sets[0].referenceTsNs, t);
    EXPECT_EQ(sets[0].skewNs, us(400));
    for (int ch = 0; ch < 4; ++ch) EXPECT_EQ(sets[0].frames[static_cast<std::size_t>(ch)]->channel, ch);
    EXPECT_EQ(sync.pendingFrames(), 0u);
}

TEST(FrameSynchronizer, FlagsSkewAboveThresholdAsOutOfSpec) {
    FrameSynchronizer sync(config4());
    const TimestampNs t = ms(1000);
    for (int ch = 0; ch < 3; ++ch) sync.push(makeStamp(ch, t));
    sync.push(makeStamp(3, t + us(2500)));  // inside match window, outside 2 ms spec
    auto sets = sync.poll(t);
    ASSERT_EQ(sets.size(), 1u);
    EXPECT_TRUE(sets[0].complete);
    EXPECT_FALSE(sets[0].withinSpec);
    EXPECT_EQ(sets[0].skewNs, us(2500));
}

TEST(FrameSynchronizer, WaitsForMissingChannelUntilTimeout) {
    FrameSynchronizer sync(config4());
    const TimestampNs t = ms(1000);
    for (int ch = 0; ch < 3; ++ch) sync.push(makeStamp(ch, t));

    EXPECT_TRUE(sync.poll(t + ms(50)).empty()) << "channel 3 may still arrive";
    auto sets = sync.poll(t + ms(100));
    ASSERT_EQ(sets.size(), 1u);
    EXPECT_FALSE(sets[0].complete);
    EXPECT_EQ(sets[0].presentCount(), 3);
    EXPECT_FALSE(sets[0].frames[3].has_value());
}

TEST(FrameSynchronizer, EmitsPartialImmediatelyWhenMissingChannelHasLaterFrame) {
    FrameSynchronizer sync(config4());
    const TimestampNs t = ms(1000);
    for (int ch = 0; ch < 3; ++ch) sync.push(makeStamp(ch, t));
    sync.push(makeStamp(3, t + kPeriod));  // ch3 lost frame k, already delivered k+1

    auto sets = sync.poll(t);  // no waiting needed: ch3 provably has nothing for t
    ASSERT_EQ(sets.size(), 1u);
    EXPECT_FALSE(sets[0].complete);
    EXPECT_FALSE(sets[0].frames[3].has_value());
    EXPECT_EQ(sync.pendingFrames(), 1u);
}

TEST(FrameSynchronizer, RejectsFrameArrivingAfterItsSetWasEmitted) {
    FrameSynchronizer sync(config4());
    const TimestampNs t = ms(1000);
    for (int ch = 0; ch < 3; ++ch) sync.push(makeStamp(ch, t));
    ASSERT_EQ(sync.poll(t + ms(150)).size(), 1u);
    EXPECT_EQ(sync.push(makeStamp(3, t + us(300))), FrameSynchronizer::PushOutcome::RejectedLate);
}

TEST(FrameSynchronizer, RejectsOutOfOrderAndBadChannel) {
    FrameSynchronizer sync(config4());
    EXPECT_EQ(sync.push(makeStamp(0, ms(100))), FrameSynchronizer::PushOutcome::Accepted);
    EXPECT_EQ(sync.push(makeStamp(0, ms(99))), FrameSynchronizer::PushOutcome::RejectedOutOfOrder);
    EXPECT_EQ(sync.push(makeStamp(7, ms(100))), FrameSynchronizer::PushOutcome::RejectedBadChannel);
    EXPECT_EQ(sync.push(makeStamp(-1, ms(100))), FrameSynchronizer::PushOutcome::RejectedBadChannel);
}

TEST(FrameSynchronizer, FlushEmitsEverythingPending) {
    FrameSynchronizer sync(config4());
    sync.push(makeStamp(0, ms(100)));
    sync.push(makeStamp(0, ms(100) + kPeriod));
    sync.push(makeStamp(1, ms(100)));
    auto sets = sync.flush();
    ASSERT_EQ(sets.size(), 2u);
    EXPECT_EQ(sets[0].presentCount(), 2);
    EXPECT_EQ(sets[1].presentCount(), 1);
    EXPECT_EQ(sync.pendingFrames(), 0u);
}

TEST(FrameSynchronizer, SetIdsAndReferenceTimesAreMonotonic) {
    FrameSynchronizer sync(config4());
    for (int k = 0; k < 10; ++k)
        for (int ch = 0; ch < 4; ++ch) sync.push(makeStamp(ch, ms(1000) + k * kPeriod + us(50 * ch)));
    auto sets = sync.flush();
    ASSERT_EQ(sets.size(), 10u);
    for (std::size_t i = 1; i < sets.size(); ++i) {
        EXPECT_EQ(sets[i].setId, sets[i - 1].setId + 1);
        EXPECT_GT(sets[i].referenceTsNs, sets[i - 1].referenceTsNs);
    }
}

/// Property test: with per-frame transport latency randomized (3..15 ms, so
/// channels arrive interleaved differently every run) and poll() driven by the
/// arrival clock exactly like SyncStage, the resulting sets are identical.
/// Arrival order must not affect grouping as long as latency < maxWait.
TEST(FrameSynchronizer, ResultIndependentOfArrivalInterleaving) {
    constexpr int kFrames = 200;
    std::mt19937 rng(1234);
    std::normal_distribution<double> jitter(0.0, 150.0);

    std::vector<std::vector<VideoFrame>> perChannel(4);
    for (int k = 0; k < kFrames; ++k)
        for (int ch = 0; ch < 4; ++ch) {
            if (ch == 2 && k % 37 == 5) continue;  // occasional link loss
            const TimestampNs ts = ms(1000) + k * kPeriod + us(ch * 80) + static_cast<TimestampNs>(jitter(rng) * 1000);
            perChannel[static_cast<std::size_t>(ch)].push_back(makeStamp(ch, ts, static_cast<std::uint64_t>(k)));
        }

    auto runWithShuffle = [&](unsigned seed) {
        std::mt19937 latencyRng(seed);
        std::uniform_int_distribution<TimestampNs> latency(ms(3), ms(15));
        std::vector<VideoFrame> arrivals;
        for (const auto& frames : perChannel)
            for (auto f : frames) {
                f.arrivalTsNs = f.captureTsNs + latency(latencyRng);
                arrivals.push_back(f);
            }
        std::sort(arrivals.begin(), arrivals.end(),
                  [](const VideoFrame& a, const VideoFrame& b) { return a.arrivalTsNs < b.arrivalTsNs; });

        FrameSynchronizer sync(config4());
        std::vector<std::pair<std::uint64_t, int>> signature;  // (first sequence, present mask)
        auto record = [&](const std::vector<SyncedFrameSet>& sets) {
            for (const auto& s : sets) {
                int mask = 0;
                std::uint64_t seq = 0;
                for (std::size_t ch = 0; ch < 4; ++ch)
                    if (s.frames[ch]) {
                        mask |= 1 << ch;
                        seq = s.frames[ch]->sequence;
                    }
                signature.emplace_back(seq, mask);
            }
        };
        for (const auto& f : arrivals) {
            EXPECT_EQ(sync.push(f), FrameSynchronizer::PushOutcome::Accepted);
            record(sync.poll(f.arrivalTsNs));
        }
        record(sync.flush());
        return signature;
    };

    const auto reference = runWithShuffle(1);
    ASSERT_EQ(reference.size(), static_cast<std::size_t>(kFrames));
    for (unsigned seed = 2; seed < 12; ++seed) EXPECT_EQ(runWithShuffle(seed), reference) << "seed " << seed;
}
