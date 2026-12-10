#pragma once

#include <cstddef>
#include <cstdint>

#include "capture/PixelFormat.hpp"
#include "core/Clock.hpp"

namespace gmsl {

/// One driver buffer, valid until release().
struct DeviceBuffer {
    const std::uint8_t* data{nullptr};
    std::size_t bytes{0};
    std::size_t stride{0};
    TimestampNs timestampNs{0};  // driver timestamp, normally on CLOCK_MONOTONIC
    bool monotonicClock{true};   // false: the driver says timestampNs uses another clock
    std::uint32_t sequence{0};   // driver frame counter; a gap means frames were lost
    int index{0};
};

/// The operating-system side of a capture device (V4L2 on Linux). Keeping it behind
/// this interface lets DeviceCamera's threading and recovery logic be tested with
/// a fake, without any camera attached.
class IVideoDevice {
public:
    enum class WaitResult { Frame, Timeout, Error };

    virtual ~IVideoDevice() = default;
    /// Opens, configures and starts streaming. Throws std::runtime_error on failure.
    virtual void open() = 0;
    /// Waits for a filled buffer. On Frame, `out` stays valid until release(out.index).
    virtual WaitResult next(DeviceBuffer& out, int timeoutMs) = 0;
    virtual void release(int index) = 0;
    /// Stops streaming and closes. Safe to call when not open.
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
};

}  // namespace gmsl
