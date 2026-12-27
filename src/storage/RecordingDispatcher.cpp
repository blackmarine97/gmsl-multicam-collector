#include "storage/RecordingDispatcher.hpp"

#include "core/Logger.hpp"

namespace gmsl {

RecordingDispatcher::RecordingDispatcher(std::vector<ChannelRecorder*> recorders, SegmentScheduler& scheduler,
                                         SegmentTimeline* timeline)
    : recorders_(std::move(recorders)), scheduler_(scheduler), timeline_(timeline) {}

void RecordingDispatcher::closeSegment(std::uint64_t setId) {
    if (!recordingActive_) return;
    for (auto* r : recorders_) r->submit(EncodeJob{EncodeJob::Kind::CloseSegment, {}, 0, 0, false});
    scheduler_.reset();
    recordingActive_ = false;
    LOG_INFO("recording", "stopped at set " << setId);
}

void RecordingDispatcher::onSyncedSet(const SyncedFrameSet& set) {
    if (closeRequested_.exchange(false)) closeSegment(set.setId);  // may be on again already
    if (!recordingRequested_.load()) {
        closeSegment(set.setId);
        segment_.reset();
        if (timeline_) timeline_->advance(set.referenceTsNs);
        return;
    }
    if (!recordingActive_) {
        recordingActive_ = true;
        LOG_INFO("recording", "started at set " << set.setId);
    }

    const auto assignment = scheduler_.assign(set.referenceTsNs);
    if (assignment.startsNewSegment) {
        LOG_INFO("recording", "segment " << assignment.index << " starts at set " << set.setId);
        if (timeline_) timeline_->segmentStarted(assignment.index, assignment.segmentStartNs);
    }
    if (timeline_) timeline_->advance(set.referenceTsNs);
    segment_ = assignment.index;

    // Only the frames are left out: files still split on time if every set is skipped.
    if (maxSkewNs_ && set.skewNs > *maxSkewNs_) {
        skippedSets_.fetch_add(1);
        return;
    }

    const bool forceKey = keyframeRequested_.exchange(false);
    for (std::size_t ch = 0; ch < set.frames.size() && ch < recorders_.size(); ++ch) {
        if (!set.frames[ch]) continue;
        recorders_[ch]->submit(EncodeJob{EncodeJob::Kind::Frame, *set.frames[ch], set.setId, assignment.index, forceKey});
    }
}

}  // namespace gmsl
