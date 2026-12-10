#pragma once

#include <atomic>
#include <condition_variable>
#include <future>
#include <optional>
#include <memory>
#include <mutex>
#include <thread>

#include "capture/IVideoSource.hpp"
#include "capture/IVideoDevice.hpp"
#include "core/Clock.hpp"
#include "core/FrameBufferPool.hpp"

namespace gmsl {

struct DeviceCameraConfig {
    int channel{0};
    int width{1920};
    int height{1080};
    PixelFormat format{PixelFormat::Uyvy};
};

/// A channel backed by a real capture device. One thread owns the device: it waits
/// for buffers, converts them to I420 and pushes frames. reconnect() only asks that
/// thread to reopen the device (std::promise / std::future), so a device is never
/// closed underneath a wait.
///
/// A failing device is simply closed; ChannelSupervisor notices the missing frames
/// and calls reconnect() with backoff. A device that is absent at startup goes the
/// same way, so the collector can start before a camera is plugged in.
class DeviceCamera final : public IVideoSource {
public:
    DeviceCamera(DeviceCameraConfig config, std::unique_ptr<IVideoDevice> device, const IClock& clock,
                 std::shared_ptr<FrameBufferPool> pool);
    ~DeviceCamera() override;

    int channel() const override { return config_.channel; }
    void start(IFrameSink& sink) override;
    void stop() override;
    /// With hardware FSYNC the frame rate is set by the trigger, not by the camera.
    void setFrameRate(double) override {}
    bool reconnect() override;
    CameraStats stats() const override;
    /// True while frames carry their arrival time because the driver's timestamps
    /// are on another clock. Reset when the device is reopened.
    bool usesArrivalTimestamps() const { return arrivalTimestamps_.load(); }

    /// A driver timestamp further ahead of this host's clock than this is on another clock.
    static constexpr TimestampNs kFutureTolerance = 10 * kNsPerMs;

private:
    void run();
    void openDevice();
    void deliver(const DeviceBuffer& buffer);

    const DeviceCameraConfig config_;
    const std::unique_ptr<IVideoDevice> device_;  // used by the capture thread only
    const IClock& clock_;
    const std::shared_ptr<FrameBufferPool> pool_;
    IFrameSink* sink_{nullptr};

    std::atomic<bool> running_{false};
    std::thread thread_;

    // reconnect() leaves a promise here; the capture thread reopens the device and
    // fulfils it. A condition variable only wakes the thread while it idles.
    std::mutex reconnectMutex_;
    std::condition_variable reconnectCv_;
    std::optional<std::promise<bool>> reconnectRequest_;
    std::shared_future<bool> reconnectAnswer_;  // shared: concurrent callers wait for one attempt
    bool exited_{false};

    std::atomic<std::uint64_t> delivered_{0};
    std::atomic<std::uint64_t> lost_{0};
    std::atomic<TimestampNs> lastDelivery_{0};
    std::uint32_t lastSequence_{0};
    bool hasSequence_{false};
    std::atomic<bool> arrivalTimestamps_{false};  // written by the capture thread only
    std::uint64_t captureErrors_{0};              // capture thread only
};

}  // namespace gmsl
