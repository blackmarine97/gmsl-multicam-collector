#include "capture/LiveVideoSources.hpp"

#include <stdexcept>

namespace gmsl {
namespace {
std::unique_ptr<IVideoDevice> ffmpegUnlessGiven(std::unique_ptr<IVideoDevice> device, const LiveSourceConfig& config,
                                                std::vector<std::string> inputArgs) {
    if (device) return device;
    return std::make_unique<FfmpegVideoDevice>(
        FfmpegDeviceConfig{config.ffmpegPath, std::move(inputArgs), config.width, config.height});
}

const LiveSourceConfig& checked(const LiveSourceConfig& config, const char* kind) {
    if (config.input.empty())
        throw std::invalid_argument(std::string(kind) + " ch" + std::to_string(config.channel) + ": no input");
    return config;
}
}  // namespace

LiveVideoSource::LiveVideoSource(const LiveSourceConfig& config, std::vector<std::string> inputArgs,
                                 const IClock& clock, std::shared_ptr<FrameBufferPool> pool,
                                 std::unique_ptr<IVideoDevice> device)
    : camera_(DeviceCameraConfig{config.channel, config.width, config.height, PixelFormat::Nv12},
              ffmpegUnlessGiven(std::move(device), config, std::move(inputArgs)), clock, std::move(pool)) {}

std::vector<std::string> WebcamVideoSource::inputArgs(const LiveSourceConfig& config) {
    // Size and rate are left to the camera: asking for a mode it lacks fails to open.
    return {"-f", "v4l2", "-i", config.input};
}

WebcamVideoSource::WebcamVideoSource(const LiveSourceConfig& config, const IClock& clock,
                                     std::shared_ptr<FrameBufferPool> pool, std::unique_ptr<IVideoDevice> device)
    : LiveVideoSource(checked(config, "webcam"), inputArgs(config), clock, std::move(pool), std::move(device)) {}

std::vector<std::string> NetworkStreamVideoSource::inputArgs(const LiveSourceConfig& config) {
    std::vector<std::string> args{"-fflags", "nobuffer"};  // live: no read-ahead buffering
    // RTSP over UDP loses packets on busy networks; TCP is what cameras support best.
    if (config.input.rfind("rtsp://", 0) == 0) args.insert(args.end(), {"-rtsp_transport", "tcp"});
    args.insert(args.end(), {"-i", config.input});
    return args;
}

NetworkStreamVideoSource::NetworkStreamVideoSource(const LiveSourceConfig& config, const IClock& clock,
                                                   std::shared_ptr<FrameBufferPool> pool,
                                                   std::unique_ptr<IVideoDevice> device)
    : LiveVideoSource(checked(config, "network stream"), inputArgs(config), clock, std::move(pool),
                      std::move(device)) {}

}  // namespace gmsl
