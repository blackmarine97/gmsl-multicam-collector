#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>

#include "codec/IVideoEncoder.hpp"
#include "core/BoundedQueue.hpp"
#include "core/StageThread.hpp"
#include "storage/ISegmentWriter.hpp"

namespace gmsl {

struct EncodeJob {
    enum class Kind { Frame, CloseSegment };
    Kind kind{Kind::Frame};
    VideoFrame frame;
    std::uint64_t setId{0};
    std::uint64_t segmentIndex{0};
    bool forceKeyframe{false};
};

struct RecorderStats {
    std::uint64_t framesEncoded{0};
    std::uint64_t bytesWritten{0};
    std::uint64_t segmentsClosed{0};
    std::uint64_t errors{0};
    double avgEncodeMs{0};
    std::size_t queueDepth{0};
    std::size_t queueHighWatermark{0};
};

/// Consumer for one channel: encode + write. One thread per channel because an
/// H.264 stream is inherently sequential and channels are independent.
///
/// The input queue BLOCKS when full, so nothing is lost after the sync stage and
/// segments of all channels stay frame-aligned. Overload therefore surfaces
/// upstream as capture-queue drops (see SyncStageStats::inputDropped).
class ChannelRecorder {
public:
    ChannelRecorder(int channel, std::unique_ptr<IVideoEncoder> encoder, EncoderSettings settings,
                    std::unique_ptr<ISegmentWriter> writer, std::size_t queueCapacity);
    ~ChannelRecorder();

    void start();
    /// Drains queued jobs, closes the open segment and joins.
    void stop();
    /// Ready when the thread has ended; get() rethrows what ended it early. Encode and
    /// write errors do not: they are counted (stats().errors) and recording goes on.
    std::shared_future<void> finished() const { return thread_.finished(); }

    void submit(EncodeJob job);
    /// Applied when the next segment opens (encoder is re-opened per segment).
    void setBitrateKbps(int kbps);
    /// Rate-control frame rate; applied when the next segment opens.
    void setFrameRate(double fps);
    int channel() const { return channel_; }
    RecorderStats stats() const;

private:
    void run();
    void handleFrame(const EncodeJob& job);
    void finishSegment();
    void abandonSegment();
    void writePackets(const std::vector<EncodedPacket>& packets);

    const int channel_;
    std::unique_ptr<IVideoEncoder> encoder_;
    EncoderSettings settings_;
    std::unique_ptr<ISegmentWriter> writer_;
    BoundedQueue<EncodeJob> queue_;
    StageThread thread_;
    std::atomic<bool> started_{false};
    std::atomic<int> bitrateKbps_;
    std::atomic<double> fps_;

    // Worker-thread state.
    std::optional<std::uint64_t> currentSegment_;
    std::map<std::int64_t, FrameRecord> inFlight_;  // pts -> record (handles encoder delay)

    std::atomic<std::uint64_t> framesEncoded_{0};
    std::atomic<std::uint64_t> segmentsClosed_{0};
    std::atomic<std::uint64_t> errors_{0};
    std::atomic<std::uint64_t> encodeNsTotal_{0};
    std::atomic<std::uint64_t> bytesWritten_{0};
};

}  // namespace gmsl
