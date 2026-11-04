#include "sync/SyncMonitor.hpp"

namespace gmsl {

SyncMonitor::SyncMonitor(int channelCount, TimestampNs maxSkewNs)
    : maxSkewNs_(maxSkewNs), skewUs_(/*bucket*/ 10, /*buckets -> 50 ms*/ 5000) {
    counters_.missingPerChannel.assign(static_cast<std::size_t>(channelCount), 0);
    counters_.thresholdUs = static_cast<std::int64_t>(nsToUs(maxSkewNs));
}

void SyncMonitor::onSyncedSet(const SyncedFrameSet& set) {
    std::lock_guard lock(mutex_);
    ++counters_.sets;
    for (std::size_t ch = 0; ch < set.frames.size() && ch < counters_.missingPerChannel.size(); ++ch)
        if (!set.frames[ch]) ++counters_.missingPerChannel[ch];

    if (!set.complete) {
        ++counters_.partialSets;
        return;
    }
    ++counters_.completeSets;
    if (set.skewNs > maxSkewNs_) ++counters_.outOfSpecSets;
    skewUs_.record(set.skewNs / kNsPerUs);
}

SyncReport SyncMonitor::snapshot() const {
    std::lock_guard lock(mutex_);
    SyncReport r = counters_;
    r.meanSkewUs = skewUs_.mean();
    r.p50SkewUs = skewUs_.percentile(50);
    r.p99SkewUs = skewUs_.percentile(99);
    r.maxSkewUs = skewUs_.max();
    for (std::int64_t edge : {250, 500, 750, 1000, 1500, 2000, 5000, 10000})
        r.skewBucketsUs.emplace_back(edge, skewUs_.countAtOrBelow(edge));
    return r;
}

}  // namespace gmsl
