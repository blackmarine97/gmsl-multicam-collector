#pragma once

#include <atomic>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "capture/FfmpegVideoDevice.hpp"
#include "capture/FsyncTriggerGenerator.hpp"
#include "capture/IVideoSource.hpp"
#include "core/Clock.hpp"
#include "core/FrameBufferPool.hpp"

namespace gmsl {

struct FileVideoSourceConfig {
    int channel{0};
    std::string path;  // any file ffmpeg can decode (mp4, mkv, h264, ...)
    int width{1920};
    int height{1080};
    double fps{30.0};  // pacing without a trigger
    bool loop{true};   // start again at the end instead of ending the channel
    std::string ffmpegPath{"ffmpeg"};
};

/// Plays a recorded video file as if it were a camera: one decoded frame per
/// trigger pulse. With the shared FSYNC trigger every channel takes its frame on
/// the same pulse, and the capture timestamp is the pulse time, so recordings
/// replayed from files keep the 2 ms sync guarantee. Without a trigger the source
/// paces itself at `fps`. The file's own frame rate does not matter.
///
/// The device interface is injected so tests can replace ffmpeg.
class FileVideoSource final : public IVideoSource {
public:
    /// `trigger` may be null (free-running).
    FileVideoSource(FileVideoSourceConfig config, const IClock& clock, ITriggerSource* trigger,
                    std::shared_ptr<FrameBufferPool> pool, std::unique_ptr<IVideoDevice> device = nullptr);
    ~FileVideoSource() override;

    int channel() const override { return config_.channel; }
    void start(IFrameSink& sink) override;
    void stop() override;
    void setFrameRate(double fps) override { fps_.store(fps); }
    /// Restarts decoding (from the beginning of the file). Answered by the
    /// capture thread through a promise, so the device is never reopened
    /// underneath a read.
    bool reconnect() override;
    void cancelReconnect() override { cancelled_.store(true); }
    CameraStats stats() const override;
    /// Without loop: true once the file has been played to its end.
    bool finished() const override { return ended_.load(); }

    /// The ffmpeg arguments that open `config.path`.
    static std::vector<std::string> inputArgs(const FileVideoSourceConfig& config);

private:
    void run();
    std::optional<TimestampNs> nextCaptureTime(std::uint64_t& lastTrigger, TimestampNs& freeRunNext);
    void serveReconnect();
    void openDevice();
    void releasePrimed();

    const FileVideoSourceConfig config_;
    const IClock& clock_;
    ITriggerSource* trigger_;
    const std::shared_ptr<FrameBufferPool> pool_;
    const std::unique_ptr<IVideoDevice> device_;  // capture thread only (and start() before it runs)
    std::optional<DeviceBuffer> primed_;          // first frame after opening, not yet delivered
    IFrameSink* sink_{nullptr};

    std::atomic<double> fps_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> ended_{false};  // loop off and the file has been played to its end
    std::thread thread_;

    std::mutex reconnectMutex_;
    std::optional<std::promise<bool>> reconnectRequest_;
    std::shared_future<bool> reconnectAnswer_;  // shared: concurrent callers wait for one attempt
    bool exited_{false};  // capture thread is gone: nobody would answer a request

    std::atomic<std::uint64_t> delivered_{0};
    std::atomic<std::uint64_t> lost_{0};
    std::atomic<std::uint64_t> missed_{0};
    std::uint64_t captureErrors_{0};  // capture thread only
    std::atomic<TimestampNs> lastDelivery_{0};
};

}  // namespace gmsl
