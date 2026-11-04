#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gmsl {

/// Fixed-width bucket histogram for latency/skew distributions (O(1) record,
/// bounded memory, percentiles without storing samples). Not thread-safe.
class Histogram {
public:
    Histogram(std::int64_t bucketWidth, std::size_t bucketCount);

    void record(std::int64_t value);
    void reset();

    std::uint64_t count() const { return count_; }
    std::int64_t min() const { return count_ ? min_ : 0; }
    std::int64_t max() const { return count_ ? max_ : 0; }
    double mean() const { return count_ ? static_cast<double>(sum_) / static_cast<double>(count_) : 0.0; }

    /// Upper edge of the bucket containing the p-th percentile, clamped to max().
    /// p in [0, 100].
    std::int64_t percentile(double p) const;
    /// Samples in buckets whose upper edge is <= value (exact when value is a multiple
    /// of the bucket width). For exporting cumulative histograms.
    std::uint64_t countAtOrBelow(std::int64_t value) const;

private:
    const std::int64_t bucketWidth_;
    std::vector<std::uint64_t> buckets_;  // last bucket = overflow
    std::uint64_t count_{0};
    std::int64_t sum_{0};
    std::int64_t min_{0};
    std::int64_t max_{0};
};

}  // namespace gmsl
