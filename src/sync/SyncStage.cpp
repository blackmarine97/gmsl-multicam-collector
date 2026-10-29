#include "sync/SyncStage.hpp"

#include <chrono>

#include "core/Logger.hpp"

namespace gmsl {

SyncStage::SyncStage(SyncConfig config, const IClock& clock, std::size_t queueCapacity)
    : clock_(clock), synchronizer_(config), input_(queueCapacity, OverflowPolicy::DropOldest) {}

SyncStage::~SyncStage() { stop(); }

void SyncStage::addListener(ISyncedSetListener& listener) { listeners_.push_back(&listener); }

void SyncStage::start() {
    if (started_.exchange(true)) return;
    thread_ = std::thread(&SyncStage::run, this);
}

void SyncStage::stop() {
    input_.close();
    if (thread_.joinable()) thread_.join();
}

void SyncStage::onFrame(VideoFrame frame) {
    framesIn_.fetch_add(1);
    input_.push(std::move(frame));
}

SyncStageStats SyncStage::stats() const {
    SyncStageStats s;
    s.framesIn = framesIn_.load();
    s.inputDropped = input_.droppedCount();
    s.lateFrames = late_.load();
    s.outOfOrderFrames = outOfOrder_.load();
    s.setsEmitted = sets_.load();
    s.queueDepth = input_.size();
    return s;
}

void SyncStage::run() {
    using namespace std::chrono_literals;
    while (!input_.isFinished()) {
        // Short timeout so partial sets are emitted on time even if no frame arrives.
        if (auto frame = input_.popFor(2ms)) {
            switch (synchronizer_.push(std::move(*frame))) {
                case FrameSynchronizer::PushOutcome::Accepted: break;
                case FrameSynchronizer::PushOutcome::RejectedLate: late_.fetch_add(1); break;
                case FrameSynchronizer::PushOutcome::RejectedOutOfOrder: outOfOrder_.fetch_add(1); break;
                case FrameSynchronizer::PushOutcome::RejectedBadChannel:
                    LOG_WARN("sync", "frame with invalid channel dropped");
                    break;
            }
        }
        dispatch(synchronizer_.poll(clock_.now()));
    }
    dispatch(synchronizer_.flush());
}

void SyncStage::dispatch(const std::vector<SyncedFrameSet>& sets) {
    for (const auto& set : sets) {
        sets_.fetch_add(1);
        for (auto* listener : listeners_) listener->onSyncedSet(set);
    }
}

}  // namespace gmsl
