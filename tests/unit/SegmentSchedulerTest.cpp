#include <gtest/gtest.h>

#include "storage/SegmentScheduler.hpp"

using namespace gmsl;

TEST(SegmentScheduler, RotatesAfterDuration) {
    SegmentScheduler s(10 * kNsPerSec);
    auto a = s.assign(100 * kNsPerSec);
    EXPECT_EQ(a.index, 0u);
    EXPECT_TRUE(a.startsNewSegment);
    EXPECT_FALSE(s.assign(105 * kNsPerSec).startsNewSegment);
    EXPECT_EQ(s.assign(109 * kNsPerSec + 999).index, 0u);
    auto b = s.assign(110 * kNsPerSec);
    EXPECT_EQ(b.index, 1u);
    EXPECT_TRUE(b.startsNewSegment);
    EXPECT_EQ(b.segmentStartNs, 110 * kNsPerSec);
    EXPECT_EQ(s.currentIndex(), 1u);
}

TEST(SegmentScheduler, ResetStartsNewSegmentWithNextIndex) {
    SegmentScheduler s(10 * kNsPerSec);
    s.assign(0);
    s.reset();
    auto a = s.assign(kNsPerSec);  // recording restarted 1 s later
    EXPECT_TRUE(a.startsNewSegment);
    EXPECT_EQ(a.index, 1u) << "indices never repeat, so files are never overwritten";
}

TEST(SegmentScheduler, DurationChangeAppliesToCurrentDecision) {
    SegmentScheduler s(10 * kNsPerSec);
    s.assign(0);
    s.setDuration(2 * kNsPerSec);
    EXPECT_TRUE(s.assign(2 * kNsPerSec).startsNewSegment);
    EXPECT_THROW(s.setDuration(0), std::invalid_argument);
}
