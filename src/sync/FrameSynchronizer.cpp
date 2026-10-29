#include "sync/FrameSynchronizer.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>

namespace gmsl {

void SyncConfig::validate(double maxFps) const {
    if (channelCount < 1) throw std::invalid_argument("sync: channelCount must be >= 1");
    if (matchWindowNs <= 0 || maxSkewNs <= 0 || maxWaitNs <= 0)
        throw std::invalid_argument("sync: windows must be positive");
    const auto halfPeriod = static_cast<TimestampNs>(static_cast<double>(kNsPerSec) / maxFps / 2.0);
    if (matchWindowNs >= halfPeriod)
        throw std::invalid_argument("sync: matchWindow (" + std::to_string(nsToMs(matchWindowNs)) +
                                    " ms) must be < half the frame period (" + std::to_string(nsToMs(halfPeriod)) +
                                    " ms)");
    if (maxSkewNs > matchWindowNs) throw std::invalid_argument("sync: maxSkew must be <= matchWindow");
}

int SyncedFrameSet::presentCount() const {
    return static_cast<int>(std::count_if(frames.begin(), frames.end(), [](const auto& f) { return f.has_value(); }));
}

FrameSynchronizer::FrameSynchronizer(SyncConfig config)
    : config_(config), pending_(static_cast<std::size_t>(std::max(config.channelCount, 1))) {}

FrameSynchronizer::PushOutcome FrameSynchronizer::push(VideoFrame frame) {
    if (frame.channel < 0 || frame.channel >= config_.channelCount) return PushOutcome::RejectedBadChannel;

    // Its set was already emitted without it (timed out) -> too late to join.
    if (watermark_ && frame.captureTsNs <= *watermark_) return PushOutcome::RejectedLate;

    auto& queue = pending_[static_cast<std::size_t>(frame.channel)];
    if (!queue.empty() && frame.captureTsNs <= queue.back().captureTsNs) return PushOutcome::RejectedOutOfOrder;

    queue.push_back(std::move(frame));
    return PushOutcome::Accepted;
}

std::vector<SyncedFrameSet> FrameSynchronizer::poll(TimestampNs now) { return drain(now, false); }

std::vector<SyncedFrameSet> FrameSynchronizer::flush() { return drain(std::numeric_limits<TimestampNs>::max(), true); }

std::size_t FrameSynchronizer::pendingFrames() const {
    std::size_t total = 0;
    for (const auto& q : pending_) total += q.size();
    return total;
}

std::vector<SyncedFrameSet> FrameSynchronizer::drain(TimestampNs now, bool force) {
    std::vector<SyncedFrameSet> out;
    for (;;) {
        std::optional<TimestampNs> earliest;
        for (const auto& q : pending_)
            if (!q.empty()) earliest = std::min(earliest.value_or(q.front().captureTsNs), q.front().captureTsNs);
        if (!earliest) break;

        const TimestampNs limit = *earliest + config_.matchWindowNs;
        bool mayStillArrive = false;
        for (const auto& q : pending_) {
            const bool inCluster = !q.empty() && q.front().captureTsNs <= limit;
            if (!inCluster && q.empty()) mayStillArrive = true;
        }

        if (mayStillArrive && !force && now - *earliest < config_.maxWaitNs) break;
        out.push_back(emitCluster(limit));
    }
    return out;
}

SyncedFrameSet FrameSynchronizer::emitCluster(TimestampNs clusterLimit) {
    SyncedFrameSet set;
    set.setId = nextSetId_++;
    set.frames.resize(pending_.size());

    TimestampNs lo = std::numeric_limits<TimestampNs>::max();
    TimestampNs hi = std::numeric_limits<TimestampNs>::min();
    for (std::size_t ch = 0; ch < pending_.size(); ++ch) {
        auto& q = pending_[ch];
        if (q.empty() || q.front().captureTsNs > clusterLimit) continue;
        lo = std::min(lo, q.front().captureTsNs);
        hi = std::max(hi, q.front().captureTsNs);
        set.frames[ch] = std::move(q.front());
        q.pop_front();
    }

    set.referenceTsNs = lo;
    set.skewNs = hi - lo;
    set.complete = set.presentCount() == config_.channelCount;
    set.withinSpec = set.complete && set.skewNs <= config_.maxSkewNs;
    watermark_ = clusterLimit;
    return set;
}

}  // namespace gmsl
