#pragma once

#include <cstdint>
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
};

/// Collects skew statistics over complete sets (thread-safe snapshot()).
class SyncMonitor final : public ISyncedSetListener {
public:
    SyncMonitor(int channelCount, TimestampNs maxSkewNs);

    void onSyncedSet(const SyncedFrameSet& set) override;
    SyncReport snapshot() const;

private:
    const TimestampNs maxSkewNs_;
    mutable std::mutex mutex_;
    Histogram skewUs_;
    SyncReport counters_;
};

}  // namespace gmsl
