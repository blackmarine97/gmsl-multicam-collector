#pragma once

#include <sys/types.h>

#include <cstdint>
#include <string>
#include <vector>

#include "capture/IVideoDevice.hpp"

namespace gmsl {

struct FfmpegDeviceConfig {
    std::string ffmpegPath{"ffmpeg"};
    /// Everything before the output options, e.g. {"-i", "rtsp://cam/stream"}.
    std::vector<std::string> inputArgs;
    int width{1920};
    int height{1080};
};

/// Decodes any input ffmpeg understands (video file, webcam, RTSP/HTTP/UDP stream)
/// in a child process and reads raw NV12 frames, scaled to width x height, from
/// its stdout. Running ffmpeg as a process instead of linking libav* keeps the
/// collector free of a large build dependency, and a crashing decoder cannot take
/// the collector down: DeviceCamera just sees an error and reconnects.
///
/// The pipe gives backpressure: ffmpeg decodes only as fast as frames are read.
/// Timestamps are taken when a frame has been read completely (host arrival time).
class FfmpegVideoDevice final : public IVideoDevice {
public:
    explicit FfmpegVideoDevice(FfmpegDeviceConfig config);
    ~FfmpegVideoDevice() override;
    FfmpegVideoDevice(const FfmpegVideoDevice&) = delete;
    FfmpegVideoDevice& operator=(const FfmpegVideoDevice&) = delete;

    /// Starts ffmpeg. Throws std::runtime_error if it cannot be started.
    void open() override;
    /// Frame, Timeout (a partial frame is kept for the next call), or Error when
    /// ffmpeg ended: end of a non-looping file, stream lost, bad input.
    WaitResult next(DeviceBuffer& out, int timeoutMs) override;
    void release(int) override {}
    void close() override;
    bool isOpen() const override { return pid_ > 0; }

    /// The full ffmpeg command line, for logs and tests.
    std::vector<std::string> commandLine() const;

private:
    /// Logs what ffmpeg has written to stderr so far, without the passwords in its URLs.
    void logErrors();
    void logErrorLine();

    const FfmpegDeviceConfig config_;
    const std::size_t frameBytes_;
    std::vector<std::uint8_t> frame_;
    std::size_t filled_{0};
    std::uint32_t sequence_{0};
    pid_t pid_{-1};
    int fd_{-1};
    int errorFd_{-1};
    std::string errorLine_;
};

}  // namespace gmsl
