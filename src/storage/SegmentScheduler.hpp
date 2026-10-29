#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

#include "core/Clock.hpp"

namespace gmsl {

/// Decides which file segment a capture timestamp belongs to.
///
/// The decision is taken ONCE per synchronized set (on the sync thread) and
/// stamped onto every channel's job, so all channels rotate at the same set:
/// segment N of ch0 covers exactly the same instants as segment N of ch3.
/// Not thread-safe except setDuration()/currentIndex().
class SegmentScheduler {
public:
    explicit SegmentScheduler(TimestampNs duration);

    struct Assignment {
        std::uint64_t index;
        TimestampNs segmentStartNs;
        bool startsNewSegment;
    };
    Assignment assign(TimestampNs ts);

    /// Next assign() starts a new segment (recording restarted).
    void reset();
    /// Applies from the next rotation decision.
    void setDuration(TimestampNs duration);
    TimestampNs duration() const { return duration_.load(); }
    std::uint64_t currentIndex() const { return currentIndex_.load(); }

private:
    std::atomic<TimestampNs> duration_;
    std::optional<TimestampNs> segmentStart_;
    std::uint64_t nextIndex_{0};
    std::atomic<std::uint64_t> currentIndex_{0};
};

}  // namespace gmsl
