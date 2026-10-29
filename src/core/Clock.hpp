#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace gmsl {

/// Monotonic nanoseconds. Capture, sync and sensor timestamps all share this
/// time base, so video frames and sensor samples can be correlated directly.
using TimestampNs = std::int64_t;

constexpr TimestampNs kNsPerUs = 1'000;
constexpr TimestampNs kNsPerMs = 1'000'000;
constexpr TimestampNs kNsPerSec = 1'000'000'000;

constexpr TimestampNs msToNs(double ms) { return static_cast<TimestampNs>(ms * static_cast<double>(kNsPerMs)); }
constexpr TimestampNs usToNs(double us) { return static_cast<TimestampNs>(us * static_cast<double>(kNsPerUs)); }
constexpr double nsToMs(TimestampNs ns) { return static_cast<double>(ns) / static_cast<double>(kNsPerMs); }
constexpr double nsToUs(TimestampNs ns) { return static_cast<double>(ns) / static_cast<double>(kNsPerUs); }

/// Abstract monotonic time source (Dependency Inversion: components never call
/// std::chrono directly, so tests can drive time deterministically).
class IClock {
public:
    virtual ~IClock() = default;
    virtual TimestampNs now() const = 0;
    virtual void sleepUntil(TimestampNs deadline) const = 0;
};

/// CLOCK_MONOTONIC-backed clock (what V4L2 uses for buffer timestamps on Linux).
class SteadyClock final : public IClock {
public:
    TimestampNs now() const override;
    void sleepUntil(TimestampNs deadline) const override;
};

/// Test clock whose time only moves when told to.
class ManualClock final : public IClock {
public:
    explicit ManualClock(TimestampNs start = 0) : now_(start) {}

    TimestampNs now() const override;
    void sleepUntil(TimestampNs deadline) const override;

    void set(TimestampNs t);
    void advance(TimestampNs delta);

private:
    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    TimestampNs now_;
};

}  // namespace gmsl
