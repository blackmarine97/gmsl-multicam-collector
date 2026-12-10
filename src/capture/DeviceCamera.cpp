#include "capture/DeviceCamera.hpp"

#include <chrono>
#include <stdexcept>

#include "capture/CaptureErrors.hpp"
#include "core/Logger.hpp"

namespace gmsl {
namespace {
constexpr int kWaitTimeoutMs = 100;  // also the upper bound on reacting to stop() or reconnect()
constexpr auto kIdleWhenClosed = std::chrono::milliseconds(20);
}  // namespace

DeviceCamera::DeviceCamera(DeviceCameraConfig config, std::unique_ptr<IVideoDevice> device, const IClock& clock,
                           std::shared_ptr<FrameBufferPool> pool)
    : config_(config), device_(std::move(device)), clock_(clock), pool_(std::move(pool)) {
    if (!device_) throw std::invalid_argument("DeviceCamera needs a device");
    if (!pool_ || pool_->bufferSize() < VideoFrame::i420Size(config_.width, config_.height))
        throw std::invalid_argument("frame pool buffers too small for configured resolution");
}

DeviceCamera::~DeviceCamera() { stop(); }

void DeviceCamera::start(IFrameSink& sink) {
    if (running_.exchange(true)) return;
    exited_ = false;
    sink_ = &sink;
    thread_ = std::thread(&DeviceCamera::run, this);
}

void DeviceCamera::stop() {
    running_.store(false);
    reconnectCv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

CameraStats DeviceCamera::stats() const { return {delivered_.load(), lost_.load(), 0, lastDelivery_.load()}; }

bool DeviceCamera::reconnect() {
    std::shared_future<bool> answer;
    {
        std::lock_guard lock(reconnectMutex_);
        if (!running_.load() || exited_) return false;
        if (!reconnectRequest_) {
            reconnectRequest_.emplace();
            reconnectAnswer_ = reconnectRequest_->get_future().share();
        }
        answer = reconnectAnswer_;
    }
    reconnectCv_.notify_all();
    return answer.get();
}

void DeviceCamera::openDevice() {
    device_->close();
    hasSequence_ = false;
    arrivalTimestamps_.store(false);  // a reopened (possibly different) device gets a fresh look
    device_->open();
}

void DeviceCamera::run() {
    try {
        openDevice();
    } catch (const std::exception& e) {
        LOG_WARN("camera", "ch" << config_.channel << ": " << e.what());
    }

    while (running_.load()) {
        std::optional<std::promise<bool>> request;
        {
            std::unique_lock lock(reconnectMutex_);
            if (!reconnectRequest_ && !device_->isOpen())
                reconnectCv_.wait_for(lock, kIdleWhenClosed, [&] { return reconnectRequest_ || !running_.load(); });
            request.swap(reconnectRequest_);
        }
        if (request) {
            bool ok = false;
            try {
                openDevice();
                ok = true;
            } catch (const std::exception& e) {
                LOG_DEBUG("camera", "ch" << config_.channel << " reconnect failed: " << e.what());
            }
            request->set_value(ok);
        }
        if (!device_->isOpen()) continue;

        DeviceBuffer buffer;
        switch (device_->next(buffer, kWaitTimeoutMs)) {
            case IVideoDevice::WaitResult::Timeout: break;
            case IVideoDevice::WaitResult::Error:
                LOG_WARN("camera", "ch" << config_.channel << ": device error, closing");
                device_->close();
                break;
            case IVideoDevice::WaitResult::Frame:
                try {
                    deliver(buffer);
                } catch (const std::exception& e) {
                    lost_.fetch_add(1);
                    reportCaptureError(config_.channel, e, captureErrors_);
                }
                device_->release(buffer.index);  // back to the driver either way
                break;
        }
    }
    device_->close();
    // Unblock a reconnect() that raced with stop().
    std::lock_guard lock(reconnectMutex_);
    exited_ = true;
    if (reconnectRequest_) {
        reconnectRequest_->set_value(false);
        reconnectRequest_.reset();
    }
}

void DeviceCamera::deliver(const DeviceBuffer& buffer) {
    if (hasSequence_ && buffer.sequence > lastSequence_ + 1) lost_.fetch_add(buffer.sequence - lastSequence_ - 1);
    lastSequence_ = buffer.sequence;
    hasSequence_ = true;

    if (buffer.bytes < requiredBytes(config_.format, config_.height, buffer.stride)) {
        lost_.fetch_add(1);
        return;
    }
    // Sync compares capture times with this host's monotonic clock to give up on
    // missing frames. A driver on another clock (e.g. wall time, far "in the future")
    // would make that wait endless and the sync queues grow, so such a device is
    // timed by arrival instead: approximate (transfer jitter), but it keeps running.
    const TimestampNs received = clock_.now();
    if (!arrivalTimestamps_.load() &&
        (!buffer.monotonicClock || buffer.timestampNs > received + kFutureTolerance)) {
        arrivalTimestamps_.store(true);
        LOG_WARN("camera", "ch" << config_.channel << ": driver timestamps are not on this host's monotonic clock ("
                                << (buffer.monotonicClock ? "ahead of it" : "driver reports another clock")
                                << "); using arrival time, so channel sync is only approximate");
    }

    VideoFrame frame;
    frame.channel = config_.channel;
    frame.sequence = buffer.sequence;
    frame.captureTsNs = arrivalTimestamps_.load() ? received : buffer.timestampNs;
    frame.width = config_.width;
    frame.height = config_.height;
    frame.buffer = pool_->acquire();
    convertToI420(config_.format, buffer.data, buffer.stride, config_.width, config_.height, frame.buffer->data());
    frame.arrivalTsNs = clock_.now();

    lastDelivery_.store(frame.arrivalTsNs);
    sink_->onFrame(std::move(frame));
    delivered_.fetch_add(1);  // after the hand-over: a frame the sink threw on counts as lost only
}

}  // namespace gmsl
