#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>

#include "core/Clock.hpp"

namespace gmsl {

/// Where the video segments start, so data recorded beside the video (sensors)
/// splits at the same instants and carries the same segment numbers.
///
/// The video side (RecordingDispatcher, on the sync thread) publishes each new
/// segment and how far it has got; a sensor writer asks which segment a sample
/// belongs to. Video runs behind the sensors by the transfer latency and the sync
/// wait, so a writer first waits until the video has passed the sample's time.
class SegmentTimeline {
public:
    explicit SegmentTimeline(std::size_t keep = 64);

    // --- video side ---
    void segmentStarted(std::uint64_t index, TimestampNs startNs);
    /// Capture time of the latest set the video side has handled.
    void advance(TimestampNs videoTs);
    /// No more video: waiters return at once from now on.
    void close();

    // --- readers ---
    /// Index the next new segment will get. Read when recording stops: every
    /// segment of the next recording has at least this index.
    std::uint64_t nextIndex() const;
    TimestampNs latest() const;
    /// Waits until the video has passed `ts` within a segment numbered >= minIndex,
    /// the timeline is closed, or the timeout expires. True if not timed out.
    bool waitCovered(TimestampNs ts, std::uint64_t minIndex, std::chrono::milliseconds timeout) const;
    /// The segment (numbered >= minIndex) that contains `ts`. A time before the
    /// first such segment belongs to that first segment. Empty if none exists yet.
    std::optional<std::uint64_t> indexAt(TimestampNs ts, std::uint64_t minIndex) const;

private:
    struct Start {
        std::uint64_t index;
        TimestampNs startNs;
    };
    bool coveredLocked(TimestampNs ts, std::uint64_t minIndex) const;

    const std::size_t keep_;
    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    std::deque<Start> starts_;  // ascending index and time; the last `keep_` only
    TimestampNs latest_{0};
    bool hasLatest_{false};
    std::uint64_t nextIndex_{0};
    bool closed_{false};
};

}  // namespace gmsl
