#pragma once

#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

#include "core/Clock.hpp"
#include "core/MediaTypes.hpp"

namespace gmsl {

struct SyncConfig {
    int channelCount{4};
    /// Frames whose capture timestamps fall within this window of the earliest
    /// pending frame are grouped into one set. Must be < half a frame period so
    /// two frames of the same channel can never land in one window.
    TimestampNs matchWindowNs{10 * kNsPerMs};
    /// Quality gate: a complete set is "in spec" when max-min capture ts <= this.
    TimestampNs maxSkewNs{2 * kNsPerMs};
    /// How long to wait for a missing channel before emitting a partial set.
    /// Must exceed the worst-case transport latency.
    TimestampNs maxWaitNs{100 * kNsPerMs};

    /// Throws std::invalid_argument when the configuration cannot work at `maxFps`.
    void validate(double maxFps) const;
};

/// Frames from all channels that belong to the same capture instant.
struct SyncedFrameSet {
    std::uint64_t setId{0};
    TimestampNs referenceTsNs{0};  // earliest capture ts in the set
    TimestampNs skewNs{0};         // latest - earliest capture ts among present frames
    bool complete{false};          // every channel present
    bool withinSpec{false};        // complete && skew <= maxSkew
    std::vector<std::optional<VideoFrame>> frames;  // indexed by channel

    int presentCount() const;
};

/// Pure, single-threaded matching algorithm (no threads, no clock): the
/// SyncStage owns threading, this class owns correctness. That split is what
/// makes the algorithm exhaustively unit-testable.
///
/// Algorithm (per poll):
///   1. e = earliest head capture ts across channels.
///   2. Cluster = heads with ts <= e + matchWindow.
///   3. A channel outside the cluster whose queue is non-empty definitely has
///      no frame for this instant (its next frame is later) -> no need to wait.
///      A channel whose queue is empty might still deliver -> wait until
///      now - e >= maxWait, then give up on it.
///   4. Emit the cluster, pop it, repeat.
class FrameSynchronizer {
public:
    enum class PushOutcome { Accepted, RejectedLate, RejectedOutOfOrder, RejectedBadChannel };

    explicit FrameSynchronizer(SyncConfig config);

    PushOutcome push(VideoFrame frame);
    /// Emits every set that can be decided at time `now` (same clock as capture ts).
    std::vector<SyncedFrameSet> poll(TimestampNs now);
    /// Emits everything still pending (shutdown).
    std::vector<SyncedFrameSet> flush();

    std::size_t pendingFrames() const;
    const SyncConfig& config() const { return config_; }

private:
    std::vector<SyncedFrameSet> drain(TimestampNs now, bool force);
    SyncedFrameSet emitCluster(TimestampNs clusterLimit);

    SyncConfig config_;
    std::vector<std::deque<VideoFrame>> pending_;
    std::optional<TimestampNs> watermark_;  // upper edge of the last emitted cluster
    std::uint64_t nextSetId_{0};
};

}  // namespace gmsl
