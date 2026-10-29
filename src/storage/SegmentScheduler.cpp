#include "storage/SegmentScheduler.hpp"

#include <stdexcept>

namespace gmsl {

SegmentScheduler::SegmentScheduler(TimestampNs duration) : duration_(duration) {
    if (duration <= 0) throw std::invalid_argument("segment duration must be positive");
}

SegmentScheduler::Assignment SegmentScheduler::assign(TimestampNs ts) {
    const bool rotate = !segmentStart_ || ts - *segmentStart_ >= duration_.load();
    if (rotate) {
        segmentStart_ = ts;
        currentIndex_.store(nextIndex_++);
    }
    return {currentIndex_.load(), *segmentStart_, rotate};
}

void SegmentScheduler::reset() { segmentStart_.reset(); }

void SegmentScheduler::setDuration(TimestampNs duration) {
    if (duration <= 0) throw std::invalid_argument("segment duration must be positive");
    duration_.store(duration);
}

}  // namespace gmsl
