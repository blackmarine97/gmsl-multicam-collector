// Real ffmpeg: decoding a file, replaying files through the whole pipeline, and
// receiving a live network stream. Skipped when ffmpeg is not installed
// (GMSL_FFMPEG names another binary).
#include <gtest/gtest.h>

#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#include <httplib.h>

#include "app/Application.hpp"
#include "capture/FfmpegVideoDevice.hpp"
#include "capture/LiveVideoSources.hpp"
#include "support/FakeRtspServer.hpp"
#include "support/FakeVideoDevice.hpp"

extern char** environ;

using namespace gmsl;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
std::string ffmpeg() {
    const char* env = std::getenv("GMSL_FFMPEG");
    return env && *env ? env : "ffmpeg";
}

bool ffmpegAvailable() {
    static const bool available = std::system((ffmpeg() + " -version > /dev/null 2>&1").c_str()) == 0;
    return available;
}

#define REQUIRE_FFMPEG() \
    if (!ffmpegAvailable()) GTEST_SKIP() << "ffmpeg not found (set GMSL_FFMPEG)"

/// Runs ffmpeg with `args`, in the background or to completion.
class FfmpegProcess {
public:
    explicit FfmpegProcess(std::vector<std::string> args) {
        args.insert(args.begin(), {ffmpeg(), "-hide_banner", "-loglevel", "error", "-nostdin"});
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        if (posix_spawnp(&pid_, argv[0], nullptr, nullptr, argv.data(), environ) != 0) pid_ = -1;
    }
    ~FfmpegProcess() {
        if (pid_ > 0) {
            kill(pid_, SIGKILL);
            waitpid(pid_, nullptr, 0);
        }
    }
    /// Exit status, waiting for the end.
    int wait() {
        int status = -1;
        if (pid_ > 0 && waitpid(pid_, &status, 0) == pid_) pid_ = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

private:
    pid_t pid_{-1};
};

/// A short test clip, encoded with a codec every ffmpeg build has.
fs::path makeClip(const fs::path& dir, const std::string& name, const char* pattern, double seconds) {
    fs::create_directories(dir);
    const auto file = dir / name;
    FfmpegProcess p({"-y", "-f", "lavfi", "-i", std::string(pattern) + "=size=160x90:rate=30", "-t",
                     std::to_string(seconds), "-c:v", "mpeg2video", "-q:v", "5", file.string()});
    if (p.wait() != 0) throw std::runtime_error("cannot make test clip " + file.string());
    return file;
}
}  // namespace

TEST(FfmpegSources, DeviceDecodesScaledNv12FramesUntilTheInputEnds) {
    REQUIRE_FFMPEG();
    // 0.2 s at 30 fps = 6 frames, scaled from 64x36 to 32x18.
    FfmpegVideoDevice device({ffmpeg(), {"-f", "lavfi", "-t", "0.2", "-i", "testsrc=size=64x36:rate=30"}, 32, 18});
    device.open();
    int frames = 0;
    std::uint32_t lastSequence = 0;
    for (int i = 0; i < 100; ++i) {
        DeviceBuffer b;
        const auto r = device.next(b, 200);
        if (r == IVideoDevice::WaitResult::Error) break;
        if (r != IVideoDevice::WaitResult::Frame) continue;
        EXPECT_EQ(b.bytes, 32u * 18u * 3u / 2u);
        EXPECT_EQ(b.stride, 32u);
        if (frames > 0) EXPECT_EQ(b.sequence, lastSequence + 1);
        lastSequence = b.sequence;
        device.release(b.index);
        ++frames;
    }
    EXPECT_EQ(frames, 6);
    device.close();
    EXPECT_FALSE(device.isOpen());
}

TEST(FfmpegSources, MissingFileEndsInAnErrorNotAHang) {
    REQUIRE_FFMPEG();
    FfmpegVideoDevice device({ffmpeg(), {"-i", "/nonexistent/clip.mp4"}, 32, 18});
    device.open();  // the process starts; ffmpeg then exits
    IVideoDevice::WaitResult r = IVideoDevice::WaitResult::Timeout;
    for (int i = 0; i < 50 && r == IVideoDevice::WaitResult::Timeout; ++i) {
        DeviceBuffer b;
        r = device.next(b, 100);
    }
    EXPECT_EQ(r, IVideoDevice::WaitResult::Error);
}

/// Regression: ffmpeg wrote the camera's address to the log with the password in it. A
/// stand-in script also writes far more than a pipe holds, which must not stall the frames.
TEST(FfmpegSources, ErrorMessagesAreLoggedWithoutPasswords) {
    const auto script = std::filesystem::temp_directory_path() / "gmsl_chatty_ffmpeg.sh";
    std::ofstream(script) << "#!/bin/sh\necho \"rtsp://admin:S3cret@cam/1: refused\" >&2\n"
                             "head -c 300000 /dev/zero | tr '\\0' 'x' | fold -w 100 >&2\nhead -c 864 /dev/zero\n"
                             "printf 'last words' >&2\n";
    std::filesystem::permissions(script, std::filesystem::perms::owner_all);
    FfmpegVideoDevice device({script.string(), {"-i", "rtsp://admin:S3cret@cam/1"}, 32, 18});
    testing::internal::CaptureStderr();
    device.open();
    DeviceBuffer b;
    const auto first = device.next(b, 5000);
    const auto second = device.next(b, 5000);
    device.close();
    const std::string log = testing::internal::GetCapturedStderr();
    EXPECT_EQ(first, IVideoDevice::WaitResult::Frame);
    EXPECT_EQ(second, IVideoDevice::WaitResult::Error);
    EXPECT_EQ(log.find("S3cret"), std::string::npos);
    EXPECT_NE(log.find("rtsp://***@cam/1: refused"), std::string::npos) << log.substr(0, 300);
    EXPECT_NE(log.find("last words"), std::string::npos);
    std::filesystem::remove(script);
}

TEST(FfmpegSources, MissingBinaryFailsToOpen) {
    FfmpegVideoDevice device({"/nonexistent/ffmpeg", {"-i", "x"}, 32, 18});
    EXPECT_THROW(device.open(), std::runtime_error);
}

/// Regression: ffmpeg inherited every segment file open at spawn time (ofstreams
/// are not close-on-exec), so deleted segments kept their disk space. A stand-in
/// script lists the descriptors it was started with.
TEST(FfmpegSources, ChildDoesNotInheritOpenFiles) {
    const fs::path dir = fs::temp_directory_path() / "gmsl_fd_inherit_it";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto script = dir / "fake_ffmpeg";
    const auto listing = dir / "fds.txt";
    std::ofstream(script) << "#!/bin/sh\nls -l /proc/$$/fd > '" << listing.string() << "'\n";
    fs::permissions(script, fs::perms::owner_all);
    std::ofstream segment(dir / "open_segment.h264.part");  // open while the child starts
    ASSERT_TRUE(segment);

    FfmpegVideoDevice device({script.string(), {"-i", "x"}, 32, 18});
    device.open();
    for (int i = 0; i < 50; ++i) {  // the script exits: Error
        DeviceBuffer b;
        if (device.next(b, 100) == IVideoDevice::WaitResult::Error) break;
    }
    device.close();
    std::ifstream in(listing);
    const std::string fds((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ASSERT_FALSE(fds.empty());
    EXPECT_EQ(fds.find("open_segment"), std::string::npos) << fds;
    fs::remove_all(dir);
}

TEST(FfmpegSources, RecordedFilesReplayInSyncThroughThePipeline) {
    REQUIRE_FFMPEG();
    const fs::path dir = fs::temp_directory_path() / "gmsl_file_backend_it";
    fs::remove_all(dir);
    // Different lengths: 0.5 s clips loop several times during the run.
    const auto a = makeClip(dir / "in", "a.mpg", "testsrc", 0.5);
    const auto b = makeClip(dir / "in", "b.mpg", "smptebars", 0.7);
    std::ofstream(dir / "in" / "temp.csv") << "time_s,value\n0,20\n0.5,21\n1,22\n";

    AppConfig c;
    c.deviceId = "it-file";
    c.outputDir = (dir / "out").string();
    c.video.backend = "file";
    c.video.channels = 2;
    c.video.width = 160;
    c.video.height = 90;
    c.video.encoderThreads = 1;
    c.video.inputs = {a.string(), b.string()};
    c.video.ffmpegPath = ffmpeg();
    c.sensors.source = "csv";
    c.sensors.temperatureCsv = (dir / "in" / "temp.csv").string();
    c.status.enabled = false;
    c.mqtt.enabled = false;
    c.validate();

    fs::path run;
    {
        Application app(c);
        run = app.runDirectory();
        app.start();
        std::this_thread::sleep_for(1500ms);
        app.stop();
        const auto r = app.syncReport();
        EXPECT_GE(r.completeSets, 35u) << "30 fps from files, through the loop points";
        EXPECT_EQ(r.partialSets, 0u) << "every channel is ready before the first FSYNC pulse";
        EXPECT_EQ(r.outOfSpecSets, 0u);
    }
    EXPECT_GT(fs::file_size(run / "ch0" / "ch0_seg000000.h264"), 0u);
    EXPECT_GT(fs::file_size(run / "ch1" / "ch1_seg000000.h264"), 0u);
    std::ifstream temp(run / "sensors" / "temp0_seg000000.csv");
    std::string header, first;
    std::getline(temp, header);
    std::getline(temp, first);
    EXPECT_NE(first.find(",20"), std::string::npos) << "replayed from the CSV: " << first;
    fs::remove_all(dir);
}

TEST(FfmpegSources, NetworkStreamIsReceivedFromALocalSender) {
    REQUIRE_FFMPEG();
    // UDP needs no listener on either side to start first: the receiver joins mid-stream.
    const int port = 20000 + static_cast<int>(getpid() % 20000);
    const std::string url = "udp://127.0.0.1:" + std::to_string(port);
    FfmpegProcess sender({"-re", "-f", "lavfi", "-i", "testsrc=size=160x90:rate=30", "-t", "20", "-c:v", "mpeg2video",
                          "-g", "10", "-f", "mpegts", url + "?pkt_size=1316"});

    SteadyClock clock;
    LiveSourceConfig lc;
    lc.channel = 0;
    lc.input = url;
    lc.width = 160;
    lc.height = 90;
    lc.ffmpegPath = ffmpeg();
    NetworkStreamVideoSource source(lc, clock, FrameBufferPool::create(VideoFrame::i420Size(160, 90), 4, 16));
    test::FrameCollector sink;
    source.start(sink);
    const bool received = sink.waitFor(10, 10s);
    source.stop();
    ASSERT_TRUE(received) << "frames from " << url;
    std::lock_guard lock(sink.m);
    for (std::size_t k = 1; k < sink.frames.size(); ++k)
        EXPECT_GT(sink.frames[k].captureTsNs, sink.frames[k - 1].captureTsNs) << "stamped on arrival";
}

/// Regression: an HLS segment arrives all at once, so its frames were stamped about
/// 1 ms apart and sync kept only one per match window (3 of 30 were recorded).
TEST(FfmpegSources, HlsFramesArriveAtTheVideoRateNotInBursts) {
    REQUIRE_FFMPEG();
    const fs::path dir = fs::temp_directory_path() / ("gmsl_hls_it_" + std::to_string(getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    FfmpegProcess segmenter({"-y", "-f", "lavfi", "-i", "testsrc=size=160x90:rate=30", "-t", "4", "-c:v", "mpeg2video",
                             "-g", "30", "-f", "hls", "-hls_time", "1", "-hls_list_size", "0",
                             (dir / "live.m3u8").string()});
    ASSERT_EQ(segmenter.wait(), 0);
    httplib::Server server;
    ASSERT_TRUE(server.set_mount_point("/", dir.string()));
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread serving([&] { server.listen_after_bind(); });
    server.wait_until_ready();

    SteadyClock clock;
    LiveSourceConfig lc;
    lc.input = "http://127.0.0.1:" + std::to_string(port) + "/live.m3u8";
    lc.width = 160;
    lc.height = 90;
    lc.ffmpegPath = ffmpeg();
    NetworkStreamVideoSource source(lc, clock, FrameBufferPool::create(VideoFrame::i420Size(160, 90), 4, 16));
    test::FrameCollector sink;
    source.start(sink);
    const bool received = sink.waitFor(60, 15s);
    source.stop();
    server.stop();
    serving.join();
    fs::remove_all(dir);
    ASSERT_TRUE(received);

    std::lock_guard lock(sink.m);
    std::vector<TimestampNs> gaps;
    for (std::size_t k = 1; k < sink.frames.size(); ++k)
        gaps.push_back(sink.frames[k].captureTsNs - sink.frames[k - 1].captureTsNs);
    std::nth_element(gaps.begin(), gaps.begin() + static_cast<std::ptrdiff_t>(gaps.size() / 2), gaps.end());
    EXPECT_GT(gaps[gaps.size() / 2], msToNs(15)) << "about 33 ms at 30 fps";
}

/// A camera's RTSP session end to end: real ffmpeg on both ends, H.264 over RTP
/// interleaved on TCP, recorded by the whole pipeline; then the camera "reboots".
TEST(FfmpegSources, RtspCameraIsRecordedAndReconnectedAfterItDrops) {
    REQUIRE_FFMPEG();
    static const bool hasX264 =
        std::system((ffmpeg() + " -hide_banner -encoders 2>/dev/null | grep -q ' libx264 '").c_str()) == 0;
    if (!hasX264) GTEST_SKIP() << "this ffmpeg cannot encode H.264";
    test::FakeRtspServer camera("H264/90000", "packetization-mode=1");
    FfmpegProcess encoder({"-re", "-f", "lavfi", "-i", "testsrc=size=160x90:rate=30", "-t", "60", "-c:v", "libx264",
                           "-preset", "ultrafast", "-tune", "zerolatency", "-g", "15", "-pix_fmt", "yuv420p",
                           "-payload_type", "96", "-f", "rtp",
                           "rtp://127.0.0.1:" + std::to_string(camera.rtpPort()) + "?pkt_size=1200"});

    // From JSON: the health settings a user gets without choosing any.
    AppConfig c = AppConfig::fromJson({{"video", {{"backend", "network"}}}});
    c.deviceId = "it-rtsp";
    c.outputDir = (fs::temp_directory_path() / ("gmsl_rtsp_it_" + std::to_string(getpid()))).string();
    fs::remove_all(c.outputDir);
    c.video.channels = 1;
    c.video.width = 160;
    c.video.height = 90;
    c.video.encoderThreads = 1;
    c.video.inputs = {camera.url()};
    c.video.ffmpegPath = ffmpeg();
    c.sensors.enabled = false;
    c.status.enabled = false;
    c.mqtt.enabled = false;
    c.validate();
    {
        Application app(c);
        app.start();
        const auto setsReach = [&](std::uint64_t n) {
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (app.syncReport().sets < n && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(20ms);
            return app.syncReport().sets >= n;
        };
        ASSERT_TRUE(setsReach(45)) << "frames from " << camera.url();
        EXPECT_EQ(camera.playCount(), 1) << "connected at the first attempt";

        camera.dropClient();
        std::this_thread::sleep_for(500ms);  // the frames already in flight
        const auto before = app.syncReport().sets;
        EXPECT_TRUE(setsReach(before + 45)) << "recording resumes";
        EXPECT_GE(camera.playCount(), 2);
        app.stop();
        EXPECT_EQ(app.supervisor()->snapshot().at(0).recoveries, 1u);
    }
    EXPECT_EQ(camera.refusedTransports(), 0) << "asks for TCP at once";
    fs::remove_all(c.outputDir);
}
