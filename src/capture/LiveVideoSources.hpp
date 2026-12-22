#pragma once

#include <memory>
#include <string>
#include <vector>

#include "capture/DeviceCamera.hpp"
#include "capture/FfmpegVideoDevice.hpp"

namespace gmsl {

struct LiveSourceConfig {
    int channel{0};
    std::string input;  // device path (webcam) or URL (network stream)
    int width{1920};
    int height{1080};
    std::string ffmpegPath{"ffmpeg"};
    int fps{30};              // webcam: rate asked of the camera
    std::string inputFormat;  // webcam: -input_format (e.g. mjpeg); empty = the camera's default
};

/// A live input decoded by ffmpeg: a capture thread, I420 conversion, and
/// reconnect on failure, all from DeviceCamera. Subclasses only say how ffmpeg
/// opens their kind of input.
///
/// Live inputs run on their own clocks: nothing triggers them together, and the
/// capture timestamp is when a frame arrived. Several live channels are therefore
/// matched in software only and do not meet the 2 ms sync of a shared FSYNC.
class LiveVideoSource : public IVideoSource {
public:
    int channel() const override { return camera_.channel(); }
    void start(IFrameSink& sink) override { camera_.start(sink); }
    void stop() override { camera_.stop(); }
    /// The source sets its own rate.
    void setFrameRate(double) override {}
    bool reconnect() override { return camera_.reconnect(); }
    CameraStats stats() const override { return camera_.stats(); }

protected:
    LiveVideoSource(const LiveSourceConfig& config, std::vector<std::string> inputArgs, const IClock& clock,
                    std::shared_ptr<FrameBufferPool> pool, std::unique_ptr<IVideoDevice> device);

private:
    DeviceCamera camera_;
};

/// A USB/UVC webcam through V4L2 (/dev/videoN).
class WebcamVideoSource final : public LiveVideoSource {
public:
    /// `device` replaces ffmpeg in tests.
    WebcamVideoSource(const LiveSourceConfig& config, const IClock& clock, std::shared_ptr<FrameBufferPool> pool,
                      std::unique_ptr<IVideoDevice> device = nullptr);
    static std::vector<std::string> inputArgs(const LiveSourceConfig& config);
};

/// A network stream: rtsp://, rtmp://, http(s)://, udp://, srt:// ... (whatever ffmpeg reads).
/// HLS playlists (.m3u8) are read at the video's own rate, as their segments arrive in bursts.
class NetworkStreamVideoSource final : public LiveVideoSource {
public:
    NetworkStreamVideoSource(const LiveSourceConfig& config, const IClock& clock, std::shared_ptr<FrameBufferPool> pool,
                             std::unique_ptr<IVideoDevice> device = nullptr);
    static std::vector<std::string> inputArgs(const LiveSourceConfig& config);
};

}  // namespace gmsl
