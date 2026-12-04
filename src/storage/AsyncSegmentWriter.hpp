#pragma once

#include <atomic>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <variant>

#include "core/BoundedQueue.hpp"
#include "storage/ISegmentWriter.hpp"

namespace gmsl {

/// Decorator that moves file I/O to its own storage thread, so a slow disk
/// (fsync, a full write cache, network storage) does not stall the encoder.
///
///   ChannelRecorder thread: encode -> write() returns once the packet is queued
///   storage thread:         inner writer -> disk
///
/// The queue blocks when full: a disk that stays slower than the encoder slows
/// the channel down instead of using unbounded memory.
///
/// Errors: the storage thread keeps the first error of a segment and skips that
/// segment's remaining writes. The next write() or close() rethrows it on the
/// encoder thread, where ChannelRecorder's normal error handling closes the
/// segment and starts a new file. close() waits (std::promise / std::future)
/// until the segment is on disk, so a closed segment is complete and listed in
/// segments.csv when close() returns.
class AsyncSegmentWriter final : public ISegmentWriter {
public:
    AsyncSegmentWriter(std::unique_ptr<ISegmentWriter> inner, std::size_t queueCapacity = 64);
    ~AsyncSegmentWriter() override;
    AsyncSegmentWriter(const AsyncSegmentWriter&) = delete;
    AsyncSegmentWriter& operator=(const AsyncSegmentWriter&) = delete;

    void open(const SegmentInfo& info) override;
    void write(const EncodedPacket& packet, const FrameRecord& record) override;
    void close() override;
    bool isOpen() const override { return open_; }
    /// Bytes the storage thread has written.
    std::uint64_t bytesWritten() const override { return bytesWritten_.load(); }

private:
    struct Open {
        SegmentInfo info;
    };
    struct Write {
        EncodedPacket packet;
        FrameRecord record;
    };
    struct Close {
        std::shared_ptr<std::promise<void>> done;
    };
    using Op = std::variant<Open, Write, Close>;

    void run();
    void throwPendingError();

    const std::unique_ptr<ISegmentWriter> inner_;  // storage thread only
    BoundedQueue<Op> queue_;
    std::thread thread_;
    bool open_{false};  // encoder thread's view

    std::mutex errorMutex_;
    std::exception_ptr error_;  // first error of the current segment, not yet reported
    std::atomic<std::uint64_t> bytesWritten_{0};
};

}  // namespace gmsl
