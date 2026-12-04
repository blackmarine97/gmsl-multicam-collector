#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

#include "core/Histogram.hpp"
#include "sync/SyncStage.hpp"

namespace gmsl {

struct SyncReport {
    std::uint64_t sets{0};
    std::uint64_t completeSets{0};
    std::uint64_t partialSets{0};
    std::uint64_t outOfSpecSets{0};  // complete sets with skew > threshold
    double meanSkewUs{0};
    std::int64_t p50SkewUs{0};
    std::int64_t p99SkewUs{0};
    std::int64_t maxSkewUs{0};
    std::int64_t thresholdUs{0};
    std::vector<std::uint64_t> missingPerChannel;
    std::vector<std::pair<std::int64_t, std::uint64_t>> skewBucketsUs;  // {upper bound, cumulative count}

    // The current state, over the last `windowSets` sets (complete or partial).
    // The figures above are cumulative, so one bad set would stay in them forever.
    std::uint64_t windowSets{0};
    std::uint64_t windowCompleteSets{0};
    std::int64_t windowMaxSkewUs{0};  // complete sets only
    /// Most recent sets are complete and every complete one is within the threshold.
    bool locked{false};
};

/// Collects skew statistics over complete sets (thread-safe snapshot()).
class SyncMonitor final : public ISyncedSetListener {
public:
    /// 300 sets = the last 10 s at 30 fps.
    static constexpr std::size_t kDefaultWindowSets = 300;

    SyncMonitor(int channelCount, TimestampNs maxSkewNs, std::size_t windowSets = kDefaultWindowSets);

    void onSyncedSet(const SyncedFrameSet& set) override;
    SyncReport snapshot() const;

private:
    struct RecentSet {
        bool complete;
        TimestampNs skewNs;
    };

    const TimestampNs maxSkewNs_;
    const std::size_t windowSets_;
    mutable std::mutex mutex_;
    Histogram skewUs_;
    SyncReport counters_;
    std::deque<RecentSet> recent_;
};

}  // namespace gmsl
