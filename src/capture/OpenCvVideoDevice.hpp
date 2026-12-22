#pragma once

#include <memory>
#include <string>

#include "capture/IVideoDevice.hpp"

namespace gmsl {

struct OpenCvDeviceConfig {
    std::string path;  // /dev/videoN, or a file OpenCV can read
    int width{1920};
    int height{1080};
    int fps{30};
    std::string fourcc;  // pixel format asked of the camera, e.g. "MJPG"; empty = its default
};

/// A webcam through cv::VideoCapture. Frames come out as I420, scaled to width x height.
///
/// Cameras (/dev/...) use OpenCV's V4L2 backend and carry the driver's capture time.
/// Its read() blocks for up to 10 s when a camera stalls, so next() waits with
/// VideoCapture::waitAny() instead, which keeps stop() and reconnect() prompt.
/// Anything else is read with read() and stamped on arrival.
class OpenCvVideoDevice final : public IVideoDevice {
public:
    explicit OpenCvVideoDevice(OpenCvDeviceConfig config);
    ~OpenCvVideoDevice() override;

    void open() override;
    WaitResult next(DeviceBuffer& out, int timeoutMs) override;
    void release(int) override {}
    void close() override;
    bool isOpen() const override;

private:
    struct Impl;  // keeps OpenCV's headers out of the rest of the code
    std::unique_ptr<Impl> impl_;
};

}  // namespace gmsl
