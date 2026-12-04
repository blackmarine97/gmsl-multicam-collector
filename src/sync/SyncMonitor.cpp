#include "sync/SyncMonitor.hpp"

#include <algorithm>
#include <stdexcept>

namespace gmsl {

SyncMonitor::SyncMonitor(int channelCount, TimestampNs maxSkewNs, std::size_t windowSets)
    : maxSkewNs_(maxSkewNs), windowSets_(windowSets), skewUs_(/*bucket*/ 10, /*buckets -> 50 ms*/ 5000) {
    if (windowSets == 0) throw std::invalid_argument("SyncMonitor window must hold at least one set");
    counters_.missingPerChannel.assign(static_cast<std::size_t>(channelCount), 0);
    counters_.thresholdUs = static_cast<std::int64_t>(nsToUs(maxSkewNs));
}

void SyncMonitor::onSyncedSet(const SyncedFrameSet& set) {
    std::lock_guard lock(mutex_);
    ++counters_.sets;
    for (std::size_t ch = 0; ch < set.frames.size() && ch < counters_.missingPerChannel.size(); ++ch)
        if (!set.frames[ch]) ++counters_.missingPerChannel[ch];

    recent_.push_back({set.complete, set.skewNs});
    if (recent_.size() > windowSets_) recent_.pop_front();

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

    TimestampNs windowMaxNs = 0;
    for (const RecentSet& s : recent_) {
        if (!s.complete) continue;
        ++r.windowCompleteSets;
        windowMaxNs = std::max(windowMaxNs, s.skewNs);
    }
    r.windowSets = recent_.size();
    r.windowMaxSkewUs = windowMaxNs / kNsPerUs;
    // An occasional lost frame (partial set) does not break the lock; a channel that
    // stays down does, once its partial sets are half the window.
    r.locked = r.windowCompleteSets > 0 && 2 * r.windowCompleteSets >= r.windowSets && windowMaxNs <= maxSkewNs_;
    return r;
}

}  // namespace gmsl
