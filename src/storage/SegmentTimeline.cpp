#include "storage/SegmentTimeline.hpp"

#include <algorithm>
#include <stdexcept>

namespace gmsl {

SegmentTimeline::SegmentTimeline(std::size_t keep) : keep_(keep) {
    if (keep == 0) throw std::invalid_argument("SegmentTimeline must keep at least one segment");
}

void SegmentTimeline::segmentStarted(std::uint64_t index, TimestampNs startNs) {
    {
        std::lock_guard lock(mutex_);
        starts_.push_back({index, startNs});
        while (starts_.size() > keep_) starts_.pop_front();
        nextIndex_ = std::max(nextIndex_, index + 1);
    }
    cv_.notify_all();
}

void SegmentTimeline::advance(TimestampNs videoTs) {
    {
        std::lock_guard lock(mutex_);
        if (hasLatest_ && videoTs <= latest_) return;
        latest_ = videoTs;
        hasLatest_ = true;
    }
    cv_.notify_all();
}

void SegmentTimeline::close() {
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
    }
    cv_.notify_all();
}

std::uint64_t SegmentTimeline::nextIndex() const {
    std::lock_guard lock(mutex_);
    return nextIndex_;
}

TimestampNs SegmentTimeline::latest() const {
    std::lock_guard lock(mutex_);
    return latest_;
}

bool SegmentTimeline::coveredLocked(TimestampNs ts, std::uint64_t minIndex) const {
    return closed_ || (hasLatest_ && latest_ >= ts && !starts_.empty() && starts_.back().index >= minIndex);
}

bool SegmentTimeline::waitCovered(TimestampNs ts, std::uint64_t minIndex, std::chrono::milliseconds timeout) const {
    std::unique_lock lock(mutex_);
    return cv_.wait_for(lock, timeout, [&] { return coveredLocked(ts, minIndex); });
}

std::optional<std::uint64_t> SegmentTimeline::indexAt(TimestampNs ts, std::uint64_t minIndex) const {
    std::lock_guard lock(mutex_);
    std::optional<std::uint64_t> first;
    for (auto it = starts_.rbegin(); it != starts_.rend() && it->index >= minIndex; ++it) {
        if (it->startNs <= ts) return it->index;
        first = it->index;
    }
    return first;
}

}  // namespace gmsl
