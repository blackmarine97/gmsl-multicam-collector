#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

#include "core/Clock.hpp"

namespace gmsl {

struct TriggerEvent {
    std::uint64_t index{0};
    TimestampNs timestampNs{0};
};

/// Source of frame-sync pulses shared by all cameras on one deserializer.
class ITriggerSource {
public:
    virtual ~ITriggerSource() = default;
    /// Blocks until a pulse newer than `lastSeenIndex` exists; nullopt once stopped.
    virtual std::optional<TriggerEvent> waitNext(std::uint64_t lastSeenIndex) = 0;
};

/// Simulates the deserializer's FSYNC output (e.g. MAX96712 GPIO -> all serializers).
/// In hardware this pulse makes every image sensor start exposure at the same
/// instant; that, not software, is what makes <2 ms inter-channel skew possible.
/// The emitted timestamp is the ideal pulse time: OS scheduling jitter of this
/// thread does not affect when the (simulated) sensors expose.
class FsyncTriggerGenerator final : public ITriggerSource {
public:
    FsyncTriggerGenerator(const IClock& clock, double fps);
    ~FsyncTriggerGenerator() override;

    FsyncTriggerGenerator(const FsyncTriggerGenerator&) = delete;
    FsyncTriggerGenerator& operator=(const FsyncTriggerGenerator&) = delete;

    void start();
    void stop();

    /// Takes effect from the next pulse.
    void setFrameRate(double fps);
    double frameRate() const { return fps_.load(); }
    std::uint64_t pulseCount() const;

    std::optional<TriggerEvent> waitNext(std::uint64_t lastSeenIndex) override;

private:
    void run();

    const IClock& clock_;
    std::atomic<double> fps_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    /// Pulses a late camera may still catch up on. Mirrors the V4L2 buffer
    /// queue depth of a typical GMSL capture driver (4-8 buffers).
    static constexpr std::size_t kHistoryDepth = 8;

    TriggerEvent latest_{};
    std::deque<TriggerEvent> history_;
    bool running_{false};
    bool stopped_{false};
    std::thread thread_;
};

}  // namespace gmsl
