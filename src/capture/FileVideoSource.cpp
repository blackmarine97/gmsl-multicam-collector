#include "capture/FileVideoSource.hpp"

#include <stdexcept>

#include "capture/CaptureErrors.hpp"
#include "capture/PixelFormat.hpp"
#include "core/Logger.hpp"

namespace gmsl {
namespace {
constexpr int kReadTimeoutMs = 200;         // a decoder slower than this misses pulses
constexpr int kFirstFrameTimeoutMs = 5000;  // ffmpeg start-up: probing the file, opening the decoder
}  // namespace

std::vector<std::string> FileVideoSource::inputArgs(const FileVideoSourceConfig& config) {
    std::vector<std::string> args;
    if (config.loop) args.insert(args.end(), {"-stream_loop", "-1"});
    args.insert(args.end(), {"-i", config.path});
    return args;
}

FileVideoSource::FileVideoSource(FileVideoSourceConfig config, const IClock& clock, ITriggerSource* trigger,
                                 std::shared_ptr<FrameBufferPool> pool, std::unique_ptr<IVideoDevice> device)
    : config_(std::move(config)),
      clock_(clock),
      trigger_(trigger),
      pool_(std::move(pool)),
      device_(device ? std::move(device)
                     : std::make_unique<FfmpegVideoDevice>(
                           FfmpegDeviceConfig{config_.ffmpegPath, inputArgs(config_), config_.width, config_.height})),
      fps_(config_.fps) {
    if (config_.path.empty()) throw std::invalid_argument("file source ch" + std::to_string(config_.channel) + ": no file");
    if (!pool_ || pool_->bufferSize() < VideoFrame::i420Size(config_.width, config_.height))
        throw std::invalid_argument("frame pool buffers too small for configured resolution");
    if (config_.fps <= 0) throw std::invalid_argument("file source needs a positive frame rate");
}

FileVideoSource::~FileVideoSource() { stop(); }

void FileVideoSource::start(IFrameSink& sink) {
    if (running_.exchange(true)) return;
    exited_ = false;
    ended_.store(false);
    cancelled_.store(false);
    sink_ = &sink;
    // Open here, not on the capture thread: start() returns with the first frame
    // decoded, so every channel is ready before the trigger sends its first pulse.
    try {
        openDevice();
    } catch (const std::exception& e) {
        LOG_WARN("camera", "ch" << config_.channel << ": " << e.what());
    }
    thread_ = std::thread(&FileVideoSource::run, this);
}

void FileVideoSource::stop() {
    running_.store(false);
    if (thread_.joinable()) thread_.join();
}

CameraStats FileVideoSource::stats() const {
    return {delivered_.load(), lost_.load(), missed_.load(), lastDelivery_.load()};
}

bool FileVideoSource::reconnect() {
    std::shared_future<bool> answer;
    {
        std::lock_guard lock(reconnectMutex_);
        if (!running_.load() || cancelled_.load() || exited_ || ended_.load()) return false;
        if (!reconnectRequest_) {
            reconnectRequest_.emplace();
            reconnectAnswer_ = reconnectRequest_->get_future().share();
        }
        answer = reconnectAnswer_;
    }
    return answer.get();
}

void FileVideoSource::releasePrimed() {
    if (primed_) device_->release(primed_->index);
    primed_.reset();
}

void FileVideoSource::openDevice() {
    releasePrimed();
    device_->close();
    device_->open();
    // Wait for the first frame so a file that cannot be decoded fails here
    // (and reconnect() answers false) instead of timing out on every pulse.
    DeviceBuffer first;
    auto result = IVideoDevice::WaitResult::Timeout;
    // In short waits, so that stopping does not take the whole time per channel.
    for (int waited = 0; waited < kFirstFrameTimeoutMs && result == IVideoDevice::WaitResult::Timeout;
         waited += kReadTimeoutMs) {
        if (cancelled_.load() || !running_.load()) break;
        result = device_->next(first, kReadTimeoutMs);
    }
    switch (result) {
        case IVideoDevice::WaitResult::Frame:
            primed_ = first;
            return;
        case IVideoDevice::WaitResult::Timeout:
            device_->close();
            throw std::runtime_error("no frame decoded from " + config_.path + " within " +
                                     std::to_string(kFirstFrameTimeoutMs) + " ms");
        case IVideoDevice::WaitResult::Error:
            device_->close();
            throw std::runtime_error("cannot decode " + config_.path);
    }
}

void FileVideoSource::serveReconnect() {
    std::optional<std::promise<bool>> request;
    {
        std::lock_guard lock(reconnectMutex_);
        request.swap(reconnectRequest_);
    }
    if (!request) return;
    bool ok = false;
    try {
        openDevice();
        ok = true;
    } catch (const std::exception& e) {
        LOG_DEBUG("camera", "ch" << config_.channel << " reopen failed: " << e.what());
    }
    request->set_value(ok);
}

std::optional<TimestampNs> FileVideoSource::nextCaptureTime(std::uint64_t& lastTrigger, TimestampNs& freeRunNext) {
    if (trigger_) {
        auto event = trigger_->waitNext(lastTrigger);
        if (!event) return std::nullopt;
        if (lastTrigger != 0 && event->index > lastTrigger + 1) missed_.fetch_add(event->index - lastTrigger - 1);
        lastTrigger = event->index;
        return event->timestampNs;
    }
    const TimestampNs now = clock_.now();
    if (freeRunNext == 0 || freeRunNext < now - kNsPerSec) freeRunNext = now;  // first frame, or far behind
    clock_.sleepUntil(freeRunNext);
    const TimestampNs at = freeRunNext;
    freeRunNext += static_cast<TimestampNs>(static_cast<double>(kNsPerSec) / fps_.load());
    return at;
}

void FileVideoSource::run() {
    std::uint64_t lastTrigger = 0;
    TimestampNs freeRunNext = 0;
    while (running_.load()) {
        serveReconnect();
        const auto captureTs = nextCaptureTime(lastTrigger, freeRunNext);
        if (!captureTs) break;  // trigger stopped
        if (!device_->isOpen()) continue;  // waiting for ChannelSupervisor to reconnect

        DeviceBuffer buffer;
        IVideoDevice::WaitResult result = IVideoDevice::WaitResult::Frame;
        if (primed_) {
            buffer = *primed_;  // the frame decoded while opening
            primed_.reset();
        } else {
            result = device_->next(buffer, kReadTimeoutMs);
        }
        switch (result) {
            case IVideoDevice::WaitResult::Timeout:
                lost_.fetch_add(1);
                break;
            case IVideoDevice::WaitResult::Error:
                device_->close();
                if (!config_.loop) {
                    // Played once, as configured. Reopening would replay the file from
                    // the start, so the channel ends here instead of being reconnected.
                    LOG_INFO("camera", "ch" << config_.channel << ": end of " << config_.path);
                    ended_.store(true);
                } else {
                    LOG_WARN("camera", "ch" << config_.channel << ": decoding " << config_.path << " failed");
                }
                break;
            case IVideoDevice::WaitResult::Frame: {
                bool released = false;
                try {
                    VideoFrame frame;
                    frame.channel = config_.channel;
                    frame.sequence = buffer.sequence;
                    frame.captureTsNs = *captureTs;
                    frame.width = config_.width;
                    frame.height = config_.height;
                    frame.buffer = pool_->acquire();
                    convertToI420(PixelFormat::Nv12, buffer.data, buffer.stride, config_.width, config_.height,
                                  frame.buffer->data());
                    device_->release(buffer.index);
                    released = true;
                    frame.arrivalTsNs = clock_.now();
                    lastDelivery_.store(frame.arrivalTsNs);
                    sink_->onFrame(std::move(frame));
                    delivered_.fetch_add(1);
                } catch (const std::exception& e) {
                    if (!released) device_->release(buffer.index);
                    lost_.fetch_add(1);
                    reportCaptureError(config_.channel, e, captureErrors_);
                }
                break;
            }
        }
    }
    releasePrimed();
    device_->close();
    // Answer a reconnect() that raced with stop().
    std::lock_guard lock(reconnectMutex_);
    exited_ = true;
    if (reconnectRequest_) {
        reconnectRequest_->set_value(false);
        reconnectRequest_.reset();
    }
}

}  // namespace gmsl
