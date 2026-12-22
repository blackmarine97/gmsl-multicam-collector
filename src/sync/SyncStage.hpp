#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "core/BoundedQueue.hpp"
#include "core/Clock.hpp"
#include "core/MediaTypes.hpp"
#include "core/StageThread.hpp"
#include "sync/FrameSynchronizer.hpp"

namespace gmsl {

/// Observer of synchronized sets (Observer pattern: recorder, monitor and CSV
/// logger subscribe without the stage knowing about any of them).
class ISyncedSetListener {
public:
    virtual ~ISyncedSetListener() = default;
    virtual void onSyncedSet(const SyncedFrameSet& set) = 0;
};

struct SyncStageStats {
    std::uint64_t framesIn{0};
    std::uint64_t inputDropped{0};  // input queue overflow (consumer too slow)
    std::uint64_t lateFrames{0};
    std::uint64_t outOfOrderFrames{0};
    std::uint64_t setsEmitted{0};
    std::size_t queueDepth{0};
};

/// Consumer of all camera threads (MPSC) and producer of SyncedFrameSets.
///
///   camera0 ┐
///   camera1 ┼─> [BoundedQueue, DropOldest] ─> sync thread ─> listeners
///   camera2 ┘
///
/// Cameras never block: a sensor cannot be paused, so if this stage falls
/// behind the oldest frame is dropped and counted.
class SyncStage final : public IFrameSink {
public:
    SyncStage(SyncConfig config, const IClock& clock, std::size_t queueCapacity);
    ~SyncStage() override;

    /// Must be called before start(); listeners are invoked on the sync thread.
    void addListener(ISyncedSetListener& listener);

    void start();
    /// Drains the queue, flushes pending partial sets and joins.
    void stop();
    /// Ready when the sync thread has ended; get() rethrows what ended it early
    /// (e.g. a listener that threw). Frames are refused from then on.
    std::shared_future<void> finished() const { return thread_.finished(); }

    void onFrame(VideoFrame frame) override;
    SyncStageStats stats() const;

private:
    void run();
    void accept(VideoFrame frame);
    void dispatch(const std::vector<SyncedFrameSet>& sets);

    const IClock& clock_;
    FrameSynchronizer synchronizer_;  // touched only by the sync thread
    BoundedQueue<VideoFrame> input_;
    std::vector<ISyncedSetListener*> listeners_;
    StageThread thread_;
    std::atomic<bool> started_{false};

    std::atomic<std::uint64_t> framesIn_{0};
    std::atomic<std::uint64_t> late_{0};
    std::atomic<std::uint64_t> outOfOrder_{0};
    std::atomic<std::uint64_t> sets_{0};
};

}  // namespace gmsl
