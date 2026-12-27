#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

#include "storage/ChannelRecorder.hpp"
#include "storage/SegmentScheduler.hpp"
#include "storage/SegmentTimeline.hpp"
#include "sync/SyncStage.hpp"

namespace gmsl {

/// Bridges the sync stage to the per-channel recorders: decides recording
/// on/off, segment index and forced keyframes once per set, then fans the
/// set's frames out to each channel's queue. Segment starts also go to the
/// optional timeline, which sensor recording follows.
class RecordingDispatcher final : public ISyncedSetListener {
public:
    RecordingDispatcher(std::vector<ChannelRecorder*> recorders, SegmentScheduler& scheduler,
                        SegmentTimeline* timeline = nullptr);

    void onSyncedSet(const SyncedFrameSet& set) override;

    /// Turning recording off always ends the current segment, even when it is on again
    /// before the next set arrives.
    void setRecording(bool enabled) {
        // In this order: the sync thread reads closeRequested_ first.
        if (recordingRequested_.exchange(enabled) && !enabled) closeRequested_.store(true);
    }
    bool isRecording() const { return recordingRequested_.load(); }
    /// All channels emit an IDR on the same set.
    void requestKeyframe() { keyframeRequested_.store(true); }

    /// Leaves sets with a larger skew out of the recording, on every channel. Off by
    /// default: such sets are recorded and reported. Call before the first set.
    void dropSetsAbove(TimestampNs maxSkewNs) { maxSkewNs_ = maxSkewNs; }
    std::uint64_t skippedSets() const { return skippedSets_.load(); }

    /// Segment of the last set handled, skipped or not; empty while not recording.
    /// Sync thread only: for listeners registered after this one.
    std::optional<std::uint64_t> segment() const { return segment_; }

private:
    void closeSegment(std::uint64_t setId);

    std::vector<ChannelRecorder*> recorders_;
    SegmentScheduler& scheduler_;
    SegmentTimeline* timeline_;
    std::atomic<bool> recordingRequested_{true};
    std::atomic<bool> closeRequested_{false};
    std::atomic<bool> keyframeRequested_{false};
    std::optional<TimestampNs> maxSkewNs_;
    std::optional<std::uint64_t> segment_;  // sync-thread only
    std::atomic<std::uint64_t> skippedSets_{0};
    bool recordingActive_{false};  // sync-thread only
};

}  // namespace gmsl
