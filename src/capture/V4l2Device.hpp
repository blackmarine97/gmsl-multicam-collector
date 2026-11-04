#pragma once

#include <string>
#include <vector>

#include "capture/IVideoDevice.hpp"

namespace gmsl {

struct V4l2DeviceConfig {
    std::string path;  // e.g. /dev/video0
    int width{1920};
    int height{1080};
    double fps{30.0};
    PixelFormat format{PixelFormat::Uyvy};
    unsigned bufferCount{4};
};

/// V4L2 streaming capture with driver-allocated (mmap) buffers.
///
/// NOT verified against real hardware: no camera was available during development.
/// Failure paths (missing device) and everything above this class are tested, and
/// the ioctl sequence follows the kernel documentation, but expect driver-specific
/// adjustments on real GMSL hardware. Frame sync (FSYNC) is configured by the
/// deserializer driver, outside this class.
class V4l2Device final : public IVideoDevice {
public:
    explicit V4l2Device(V4l2DeviceConfig config);
    ~V4l2Device() override;
    V4l2Device(const V4l2Device&) = delete;
    V4l2Device& operator=(const V4l2Device&) = delete;

    void open() override;
    WaitResult next(DeviceBuffer& out, int timeoutMs) override;
    void release(int index) override;
    void close() override;
    bool isOpen() const override { return fd_ >= 0; }

private:
    struct Mapping {
        void* start;
        std::size_t length;
    };

    const V4l2DeviceConfig config_;
    int fd_{-1};
    std::size_t stride_{0};
    std::vector<Mapping> buffers_;
    bool warnedClock_{false};
};

}  // namespace gmsl
