#pragma once

#include <atomic>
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

    void setRecording(bool enabled) { recordingRequested_.store(enabled); }
    bool isRecording() const { return recordingRequested_.load(); }
    /// All channels emit an IDR on the same set.
    void requestKeyframe() { keyframeRequested_.store(true); }

private:
    std::vector<ChannelRecorder*> recorders_;
    SegmentScheduler& scheduler_;
    SegmentTimeline* timeline_;
    std::atomic<bool> recordingRequested_{true};
    std::atomic<bool> keyframeRequested_{false};
    bool recordingActive_{false};  // sync-thread only
};

}  // namespace gmsl
