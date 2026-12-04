#include <gtest/gtest.h>

#include "sync/SyncMonitor.hpp"

using namespace gmsl;

namespace {
SyncedFrameSet set(bool complete, TimestampNs skewUs) {
    SyncedFrameSet s;
    s.complete = complete;
    s.skewNs = skewUs * kNsPerUs;
    s.frames.resize(2);
    return s;
}
}  // namespace

TEST(SyncMonitor, NothingYetIsNotLocked) {
    SyncMonitor m(2, msToNs(2.0), 10);
    EXPECT_FALSE(m.snapshot().locked);
}

TEST(SyncMonitor, LockFollowsTheRecentWindowNotTheWholeRun) {
    SyncMonitor m(2, msToNs(2.0), 10);
    m.onSyncedSet(set(true, 2500));  // one bad set
    EXPECT_FALSE(m.snapshot().locked);
    EXPECT_EQ(m.snapshot().windowMaxSkewUs, 2500);

    for (int i = 0; i < 10; ++i) m.onSyncedSet(set(true, 300));
    const auto r = m.snapshot();
    EXPECT_TRUE(r.locked) << "the bad set has left the window";
    EXPECT_EQ(r.windowMaxSkewUs, 300);
    EXPECT_EQ(r.windowSets, 10u);
    EXPECT_EQ(r.maxSkewUs, 2500) << "the cumulative maximum keeps it";
    EXPECT_EQ(r.outOfSpecSets, 1u);
}

TEST(SyncMonitor, OccasionalLossKeepsTheLockButADeadChannelBreaksIt) {
    SyncMonitor m(2, msToNs(2.0), 10);
    for (int i = 0; i < 9; ++i) m.onSyncedSet(set(true, 300));
    m.onSyncedSet(set(false, 0));
    EXPECT_TRUE(m.snapshot().locked) << "one lost frame";

    for (int i = 0; i < 6; ++i) m.onSyncedSet(set(false, 0));
    EXPECT_FALSE(m.snapshot().locked) << "most recent sets are partial";
}

TEST(SyncMonitor, RejectsAnEmptyWindow) { EXPECT_THROW(SyncMonitor(2, msToNs(2.0), 0), std::invalid_argument); }
