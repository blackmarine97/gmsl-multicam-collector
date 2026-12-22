#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <numeric>

#include "capture/LiveVideoSources.hpp"
#ifdef GMSL_HAS_OPENCV
#include "capture/OpenCvVideoDevice.hpp"

using namespace gmsl;
namespace fs = std::filesystem;

namespace {
/// A short all-red MJPEG clip, the format a webcam delivers. Empty if ffmpeg cannot make it.
fs::path redClip() {
    const char* env = std::getenv("GMSL_TEST_FFMPEG");
    const fs::path file = fs::temp_directory_path() / ("gmsl_red_" + std::to_string(getpid()) + ".avi");
    const std::string cmd = std::string(env ? env : "ffmpeg") +
                            " -v error -y -f lavfi -i color=red:size=320x240:rate=30:duration=0.5 -c:v mjpeg "
                            "-pix_fmt yuvj420p " + file.string() + " 2>/dev/null";
    return std::system(cmd.c_str()) == 0 ? file : fs::path{};
}

double mean(const std::uint8_t* begin, std::size_t n) { return std::accumulate(begin, begin + n, 0.0) / static_cast<double>(n); }
}  // namespace

TEST(OpenCvVideoDevice, DeliversScaledI420WithTheRightColours) {
    const fs::path clip = redClip();
    if (clip.empty()) GTEST_SKIP() << "ffmpeg not available";
    OpenCvVideoDevice device({clip.string(), 64, 48, 30, ""});
    device.open();
    ASSERT_TRUE(device.isOpen());

    SteadyClock clock;
    DeviceBuffer b;
    int frames = 0;
    IVideoDevice::WaitResult result;
    while ((result = device.next(b, 100)) == IVideoDevice::WaitResult::Frame) {
        ASSERT_EQ(b.bytes, 64u * 48u * 3u / 2u);
        EXPECT_EQ(b.stride, 64u);
        EXPECT_EQ(b.sequence, static_cast<std::uint32_t>(frames));
        EXPECT_NEAR(static_cast<double>(b.timestampNs), static_cast<double>(clock.now()), 1e9);
        // BT.601 limited-range red: Y 81, U 90, V 240.
        EXPECT_NEAR(mean(b.data, 64 * 48), 81, 6);
        EXPECT_NEAR(mean(b.data + 64 * 48, 32 * 24), 90, 6);
        EXPECT_NEAR(mean(b.data + 64 * 48 * 5 / 4, 32 * 24), 240, 6);
        ++frames;
    }
    EXPECT_EQ(result, IVideoDevice::WaitResult::Error) << "the input ended";
    EXPECT_EQ(frames, 15);
    device.close();
    EXPECT_FALSE(device.isOpen());
    fs::remove(clip);
}

TEST(OpenCvVideoDevice, AMissingCameraFailsToOpenAndCanBeRetried) {
    OpenCvVideoDevice device({"/dev/video-none", 64, 48, 30, "MJPG"});
    EXPECT_THROW(device.open(), std::runtime_error);
    EXPECT_FALSE(device.isOpen());
    EXPECT_THROW(device.open(), std::runtime_error);
    EXPECT_NO_THROW(device.close());
}

TEST(OpenCvVideoDevice, RejectsAFormatThatIsNoFourcc) {
    EXPECT_THROW(OpenCvVideoDevice({"/dev/video0", 64, 48, 30, "MJPEG"}), std::invalid_argument);
}
#endif
