#include "core/Histogram.hpp"

#include <algorithm>
#include <cmath>

namespace gmsl {

Histogram::Histogram(std::int64_t bucketWidth, std::size_t bucketCount)
    : bucketWidth_(std::max<std::int64_t>(bucketWidth, 1)), buckets_(std::max<std::size_t>(bucketCount, 1) + 1, 0) {}

void Histogram::record(std::int64_t value) {
    const std::int64_t clamped = std::max<std::int64_t>(value, 0);
    const auto idx = std::min<std::size_t>(static_cast<std::size_t>(clamped / bucketWidth_), buckets_.size() - 1);
    ++buckets_[idx];
    if (count_ == 0) {
        min_ = max_ = value;
    } else {
        min_ = std::min(min_, value);
        max_ = std::max(max_, value);
    }
    ++count_;
    sum_ += value;
}

void Histogram::reset() {
    std::fill(buckets_.begin(), buckets_.end(), 0);
    count_ = 0;
    sum_ = min_ = max_ = 0;
}

std::int64_t Histogram::percentile(double p) const {
    if (count_ == 0) return 0;
    const double clampedP = std::clamp(p, 0.0, 100.0);
    const auto target = static_cast<std::uint64_t>(std::ceil(clampedP / 100.0 * static_cast<double>(count_)));
    std::uint64_t seen = 0;
    for (std::size_t i = 0; i < buckets_.size(); ++i) {
        seen += buckets_[i];
        if (seen >= std::max<std::uint64_t>(target, 1)) {
            if (i == buckets_.size() - 1) return max_;  // overflow bucket has no upper edge
            const std::int64_t upper = static_cast<std::int64_t>(i + 1) * bucketWidth_;
            return std::min(upper, max_);
        }
    }
    return max_;
}

std::uint64_t Histogram::countAtOrBelow(std::int64_t value) const {
    std::uint64_t total = 0;
    for (std::size_t i = 0; i + 1 < buckets_.size(); ++i) {
        if (static_cast<std::int64_t>(i + 1) * bucketWidth_ > value) break;
        total += buckets_[i];
    }
    return total;
}

}  // namespace gmsl
