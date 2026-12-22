#include "capture/LiveVideoSources.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

#ifdef GMSL_HAS_OPENCV
#include "capture/OpenCvVideoDevice.hpp"
#endif

namespace gmsl {
namespace {
std::unique_ptr<IVideoDevice> ffmpegDevice(const LiveSourceConfig& config, std::vector<std::string> inputArgs) {
    return std::make_unique<FfmpegVideoDevice>(
        FfmpegDeviceConfig{config.ffmpegPath, std::move(inputArgs), config.width, config.height});
}

#ifdef GMSL_HAS_OPENCV
constexpr PixelFormat kWebcamFormat = PixelFormat::I420;
std::unique_ptr<IVideoDevice> webcamDevice(const LiveSourceConfig& c) {
    return std::make_unique<OpenCvVideoDevice>(
        OpenCvDeviceConfig{c.input, c.width, c.height, c.fps, WebcamVideoSource::fourcc(c.inputFormat)});
}
#else
constexpr PixelFormat kWebcamFormat = PixelFormat::Nv12;
std::unique_ptr<IVideoDevice> webcamDevice(const LiveSourceConfig& c) {
    return ffmpegDevice(c, WebcamVideoSource::inputArgs(c));
}
#endif

const LiveSourceConfig& checked(const LiveSourceConfig& config, const char* kind) {
    if (config.input.empty())
        throw std::invalid_argument(std::string(kind) + " ch" + std::to_string(config.channel) + ": no input");
    return config;
}

/// An HLS playlist, by its name: http://host/live.m3u8?token=...
bool isHls(const std::string& url) {
    std::string path = url.substr(0, url.find_first_of("?#"));
    std::transform(path.begin(), path.end(), path.begin(), [](unsigned char ch) { return std::tolower(ch); });
    const std::string suffix = ".m3u8";
    return path.size() >= suffix.size() && path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0;
}
}  // namespace

LiveVideoSource::LiveVideoSource(const LiveSourceConfig& config, PixelFormat format,
                                 std::unique_ptr<IVideoDevice> device, const IClock& clock,
                                 std::shared_ptr<FrameBufferPool> pool)
    : camera_(DeviceCameraConfig{config.channel, config.width, config.height, format}, std::move(device), clock,
              std::move(pool)) {}

std::string WebcamVideoSource::fourcc(const std::string& format) {
    if (format.empty()) return {};
    if (format == "mjpeg") return "MJPG";
    if (format == "yuyv422") return "YUYV";
    if (format.size() != 4) throw std::invalid_argument("unknown webcam format '" + format + "'");
    std::string code = format;
    std::transform(code.begin(), code.end(), code.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
    return code;
}

std::vector<std::string> WebcamVideoSource::inputArgs(const LiveSourceConfig& config) {
    // Size and rate are requests: V4L2 adjusts them to the nearest mode the camera has,
    // and ffmpeg scales to width x height anyway. Without them a UVC camera opens in its
    // default mode, often raw YUYV at full size, which USB 2 carries at only a few fps.
    // The format is not adjusted: a camera without it fails to open, so it can be left
    // empty for the camera's default.
    std::vector<std::string> args{"-f", "v4l2"};
    if (!config.inputFormat.empty()) args.insert(args.end(), {"-input_format", config.inputFormat});
    args.insert(args.end(), {"-video_size", std::to_string(config.width) + "x" + std::to_string(config.height),
                             "-framerate", std::to_string(config.fps), "-i", config.input});
    return args;
}

WebcamVideoSource::WebcamVideoSource(const LiveSourceConfig& config, const IClock& clock,
                                     std::shared_ptr<FrameBufferPool> pool, std::unique_ptr<IVideoDevice> device)
    : LiveVideoSource(checked(config, "webcam"), device ? PixelFormat::Nv12 : kWebcamFormat,
                      device ? std::move(device) : webcamDevice(config), clock, std::move(pool)) {}

std::vector<std::string> NetworkStreamVideoSource::inputArgs(const LiveSourceConfig& config) {
    // HLS arrives as whole segments, i.e. seconds of video at once. Stamped on arrival,
    // those frames would be about 1 ms apart and sync would keep one per match window.
    // -re reads at the video's own rate instead; ffmpeg starts a few segments behind the
    // live edge, which is the buffer that hides the wait for the next segment.
    if (isHls(config.input)) return {"-re", "-i", config.input};
    std::vector<std::string> args{"-fflags", "nobuffer"};  // live: no read-ahead buffering
    // RTSP over UDP loses packets on busy networks; TCP is what cameras support best.
    if (config.input.rfind("rtsp://", 0) == 0) args.insert(args.end(), {"-rtsp_transport", "tcp"});
    args.insert(args.end(), {"-i", config.input});
    return args;
}

NetworkStreamVideoSource::NetworkStreamVideoSource(const LiveSourceConfig& config, const IClock& clock,
                                                   std::shared_ptr<FrameBufferPool> pool,
                                                   std::unique_ptr<IVideoDevice> device)
    : LiveVideoSource(checked(config, "network stream"), PixelFormat::Nv12,
                      device ? std::move(device) : ffmpegDevice(config, inputArgs(config)), clock, std::move(pool)) {}

}  // namespace gmsl
