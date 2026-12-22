#include "storage/RecordingDispatcher.hpp"

#include "core/Logger.hpp"

namespace gmsl {

RecordingDispatcher::RecordingDispatcher(std::vector<ChannelRecorder*> recorders, SegmentScheduler& scheduler,
                                         SegmentTimeline* timeline)
    : recorders_(std::move(recorders)), scheduler_(scheduler), timeline_(timeline) {}

void RecordingDispatcher::onSyncedSet(const SyncedFrameSet& set) {
    if (!recordingRequested_.load()) {
        if (recordingActive_) {
            for (auto* r : recorders_) r->submit(EncodeJob{EncodeJob::Kind::CloseSegment, {}, 0, 0, false});
            scheduler_.reset();
            recordingActive_ = false;
            LOG_INFO("recording", "stopped at set " << set.setId);
        }
        if (timeline_) timeline_->advance(set.referenceTsNs);
        return;
    }
    if (maxSkewNs_ && set.skewNs > *maxSkewNs_) {
        // Before the scheduler sees it, so a segment never starts with a set that has no frames.
        skippedSets_.fetch_add(1);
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

    const bool forceKey = keyframeRequested_.exchange(false);
    for (std::size_t ch = 0; ch < set.frames.size() && ch < recorders_.size(); ++ch) {
        if (!set.frames[ch]) continue;
        recorders_[ch]->submit(EncodeJob{EncodeJob::Kind::Frame, *set.frames[ch], set.setId, assignment.index, forceKey});
    }
}

}  // namespace gmsl
