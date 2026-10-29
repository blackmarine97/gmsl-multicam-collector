#include <gtest/gtest.h>

#include "core/Histogram.hpp"

using namespace gmsl;

TEST(Histogram, BasicStatistics) {
    Histogram h(10, 100);
    for (int v = 1; v <= 100; ++v) h.record(v * 10);  // 10..1000
    EXPECT_EQ(h.count(), 100u);
    EXPECT_EQ(h.min(), 10);
    EXPECT_EQ(h.max(), 1000);
    EXPECT_DOUBLE_EQ(h.mean(), 505.0);
    EXPECT_NEAR(static_cast<double>(h.percentile(50)), 510.0, 10.0);
    EXPECT_NEAR(static_cast<double>(h.percentile(99)), 1000.0, 10.0);
}

TEST(Histogram, OverflowBucketStillReportsTrueMax) {
    Histogram h(10, 5);  // covers 0..50
    h.record(5);
    h.record(10'000);
    EXPECT_EQ(h.max(), 10'000);
    EXPECT_EQ(h.percentile(100), 10'000);
}

TEST(Histogram, EmptyIsZero) {
    Histogram h(10, 5);
    EXPECT_EQ(h.percentile(99), 0);
    EXPECT_EQ(h.mean(), 0.0);
}
