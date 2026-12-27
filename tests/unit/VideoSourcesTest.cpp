#include <gtest/gtest.h>

#include <algorithm>
#include <future>
#include <thread>

#include "capture/FfmpegVideoDevice.hpp"
#include "capture/FileVideoSource.hpp"
#include "capture/LiveVideoSources.hpp"
#include "support/FakeVideoDevice.hpp"

using namespace gmsl;
using namespace std::chrono_literals;
using test::FakeVideoDevice;
using test::FrameCollector;
using test::ManualTrigger;

namespace {
// 4x2 NV12: 8 bytes of luma + 4 of interleaved chroma, stride 4.
constexpr std::size_t kNv12Bytes = 12;

struct FileFixture {
    std::shared_ptr<FakeVideoDevice::Shared> device = std::make_shared<FakeVideoDevice::Shared>();
    SteadyClock clock;
    ManualTrigger trigger;
    FrameCollector sink;
    std::unique_ptr<FileVideoSource> source;

    explicit FileFixture(bool withTrigger = true, double fps = 30, bool loop = true) {
        FileVideoSourceConfig c;
        c.channel = 2;
        c.path = "clip.mp4";
        c.width = 4;
        c.height = 2;
        c.fps = fps;
        c.loop = loop;
        source = std::make_unique<FileVideoSource>(c, clock, withTrigger ? &trigger : nullptr,
                                                   FrameBufferPool::create(VideoFrame::i420Size(4, 2), 2, 8),
                                                   std::make_unique<FakeVideoDevice>(device));
    }
    ~FileFixture() {
        trigger.stop();
        source->stop();
    }
    void queue(int n) {
        for (int i = 0; i < n; ++i) device->queue(static_cast<std::uint32_t>(i), 0, kNv12Bytes, 4);
    }
    /// reconnect() is answered by the capture thread between pulses, so keep the
    /// trigger running while waiting, as the real FSYNC does.
    bool reconnect() {
        auto answer = std::async(std::launch::async, [&] { return source->reconnect(); });
        while (answer.wait_for(2ms) != std::future_status::ready) trigger.fire(nextPulse += 1'000'000);
        return answer.get();
    }
    TimestampNs nextPulse{100'000'000};

    template <typename Pred>
    static bool waitUntil(Pred pred) {
        for (int i = 0; i < 500 && !pred(); ++i) std::this_thread::sleep_for(2ms);
        return pred();
    }
};
}  // namespace

TEST(FileVideoSource, StartDecodesTheFirstFrameBeforeAnyPulse) {
    FileFixture f;
    f.queue(3);
    f.source->start(f.sink);
    // start() returns with ffmpeg running and one frame decoded, so a channel is
    // ready for the very first FSYNC pulse (which Application sends only after
    // every camera has started).
    EXPECT_EQ(f.device->opens.load(), 1);
    EXPECT_EQ(f.device->queued(), 2u);
    EXPECT_EQ(f.sink.count(), 0u) << "nothing is delivered without a pulse";
}

TEST(FileVideoSource, EachPulseTakesOneFrameStampedWithThePulseTime) {
    FileFixture f;
    f.queue(3);
    f.source->start(f.sink);
    for (int k = 1; k <= 3; ++k) {
        f.trigger.fire(k * 1'000'000);
        ASSERT_TRUE(f.sink.waitFor(static_cast<std::size_t>(k)));
    }
    std::lock_guard lock(f.sink.m);
    for (int k = 0; k < 3; ++k) {
        EXPECT_EQ(f.sink.frames[k].channel, 2);
        // The pulse time, not when ffmpeg handed the frame over: channels fed by the
        // same trigger get the same timestamp, as cameras sharing FSYNC would.
        EXPECT_EQ(f.sink.frames[k].captureTsNs, (k + 1) * 1'000'000);
        EXPECT_EQ(f.sink.frames[k].buffer->size(), VideoFrame::i420Size(4, 2));
    }
    EXPECT_EQ(f.device->released.load(), 3);
    EXPECT_EQ(f.source->stats().framesDelivered, 3u);
}

TEST(FileVideoSource, PulseWithoutADecodedFrameCountsAsLost) {
    FileFixture f;
    f.queue(1);
    f.source->start(f.sink);
    f.trigger.fire(1'000'000);
    ASSERT_TRUE(f.sink.waitFor(1));
    f.trigger.fire(2'000'000);  // the decoder has nothing: the read times out
    EXPECT_TRUE(FileFixture::waitUntil([&] { return f.source->stats().framesLost == 1; }));
    EXPECT_EQ(f.sink.count(), 1u);
}

/// Regression: an exception while handling a frame escaped the capture thread
/// (std::terminate ends the whole recording).
TEST(FileVideoSource, AFrameThatThrowsIsDroppedAndCaptureGoesOn) {
    FileFixture f;
    f.queue(2);
    f.sink.throwNext = 1;
    f.source->start(f.sink);
    f.trigger.fire(1'000'000);
    EXPECT_TRUE(FileFixture::waitUntil([&] { return f.source->stats().framesLost == 1; }));
    f.trigger.fire(2'000'000);
    ASSERT_TRUE(f.sink.waitFor(1));
    EXPECT_EQ(f.source->stats().framesDelivered, 1u);
    EXPECT_TRUE(FileFixture::waitUntil([&] { return f.device->released.load() == 2; }));
}

TEST(FileVideoSource, PulsesSkippedWhileBusyCountAsMissed) {
    FileFixture f;
    f.queue(2);
    f.source->start(f.sink);
    f.trigger.fire(1'000'000);
    ASSERT_TRUE(f.sink.waitFor(1));
    f.trigger.fire(4'000'000, /*skip*/ 2);
    ASSERT_TRUE(f.sink.waitFor(2));
    EXPECT_EQ(f.source->stats().triggersMissed, 2u);
}

TEST(FileVideoSource, UndecodableFileFailsAtStartAndReconnectRetries) {
    FileFixture f;
    f.device->openFails = true;
    f.source->start(f.sink);  // logs a warning, does not throw
    EXPECT_FALSE(f.reconnect()) << "still failing";
    f.device->openFails = false;
    EXPECT_FALSE(f.reconnect()) << "ffmpeg starts but decodes nothing";
    EXPECT_EQ(f.device->closes.load(), 1) << "and is stopped again";
    f.queue(2);
    EXPECT_TRUE(f.reconnect());
    f.trigger.fire(f.nextPulse += 1'000'000);
    EXPECT_TRUE(f.sink.waitFor(1));
}

TEST(FileVideoSource, DecoderFailureWhileLoopingClosesUntilReconnect) {
    FileFixture f;
    f.queue(1);
    f.source->start(f.sink);
    f.trigger.fire(1'000'000);
    ASSERT_TRUE(f.sink.waitFor(1));
    f.device->nextFails = true;  // ffmpeg died although it was told to loop
    f.trigger.fire(2'000'000);
    ASSERT_TRUE(FileFixture::waitUntil([&] { return f.device->closes.load() == 1; }));
    EXPECT_FALSE(f.source->finished()) << "a failure, not the end";
    f.queue(2);
    EXPECT_TRUE(f.reconnect()) << "decoding starts again";
    f.trigger.fire(f.nextPulse += 1'000'000);
    EXPECT_TRUE(f.sink.waitFor(2));
}

/// Regression: the supervisor saw the silence after the last frame as an outage,
/// reconnected, and the file played again from the start, forever.
TEST(FileVideoSource, WithoutLoopTheEndOfTheFileEndsTheChannel) {
    FileFixture f(true, 30, /*loop*/ false);
    f.queue(1);
    f.source->start(f.sink);
    f.trigger.fire(1'000'000);
    ASSERT_TRUE(f.sink.waitFor(1));
    EXPECT_FALSE(f.source->finished());
    f.device->nextFails = true;  // ffmpeg exited at the end of the file
    f.trigger.fire(2'000'000);
    ASSERT_TRUE(FileFixture::waitUntil([&] { return f.source->finished(); }));
    f.queue(2);
    EXPECT_FALSE(f.source->reconnect()) << "the file is not played again";
    EXPECT_EQ(f.device->opens.load(), 1);
}

TEST(FileVideoSource, WithoutTriggerPacesItselfAtTheConfiguredRate) {
    FileFixture f(/*withTrigger*/ false, /*fps*/ 100);
    f.queue(6);
    f.source->start(f.sink);
    ASSERT_TRUE(f.sink.waitFor(5));
    f.source->stop();
    std::lock_guard lock(f.sink.m);
    for (std::size_t k = 1; k < 5; ++k)
        EXPECT_EQ(f.sink.frames[k].captureTsNs - f.sink.frames[k - 1].captureTsNs, 10'000'000) << k;
}

TEST(FileVideoSource, StopAnswersAConcurrentReconnect) {
    FileFixture f;
    f.queue(1);
    f.source->start(f.sink);
    std::thread t([&] {
        for (int i = 0; i < 20; ++i) f.source->reconnect();
    });
    std::this_thread::sleep_for(5ms);
    f.trigger.stop();
    f.source->stop();
    t.join();
    EXPECT_FALSE(f.source->reconnect()) << "a stopped source cannot reconnect";
}

TEST(FileVideoSource, CancelEndsTheWaitForAStalledDecoder) {
    FileFixture f;
    f.device->waitsFully = true;  // no frame ever: opening waits 5 s
    const auto started = std::chrono::steady_clock::now();
    auto opening = std::async(std::launch::async, [&] { f.source->start(f.sink); });
    while (f.device->opens == 0) std::this_thread::sleep_for(1ms);
    f.source->cancelReconnect();
    opening.get();
    EXPECT_LT(std::chrono::steady_clock::now() - started, 2s);
    EXPECT_FALSE(f.source->reconnect()) << "no new attempt while stopping";
}

TEST(FileVideoSource, FfmpegArgumentsLoopOnlyWhenAsked) {
    FileVideoSourceConfig c;
    c.path = "a.mp4";
    EXPECT_EQ(FileVideoSource::inputArgs(c), (std::vector<std::string>{"-stream_loop", "-1", "-i", "a.mp4"}));
    c.loop = false;
    EXPECT_EQ(FileVideoSource::inputArgs(c), (std::vector<std::string>{"-i", "a.mp4"}));
}

TEST(FileVideoSource, RejectsMissingPathAndTooSmallBuffers) {
    SteadyClock clock;
    FileVideoSourceConfig c;
    c.width = 4;
    c.height = 2;
    EXPECT_THROW(FileVideoSource(c, clock, nullptr, FrameBufferPool::create(VideoFrame::i420Size(4, 2), 1, 1)),
                 std::invalid_argument);
    c.path = "a.mp4";
    EXPECT_THROW(FileVideoSource(c, clock, nullptr, FrameBufferPool::create(4, 1, 1)), std::invalid_argument);
}

TEST(LiveVideoSources, FfmpegArgumentsPerInputKind) {
    LiveSourceConfig c;
    c.input = "/dev/video0";
    c.width = 1280;
    c.height = 720;
    c.fps = 25;
    EXPECT_EQ(WebcamVideoSource::inputArgs(c),
              (std::vector<std::string>{"-f", "v4l2", "-video_size", "1280x720", "-framerate", "25", "-i", "/dev/video0"}))
        << "no format: the camera's default";
    c.inputFormat = "mjpeg";
    EXPECT_EQ(WebcamVideoSource::inputArgs(c),
              (std::vector<std::string>{"-f", "v4l2", "-input_format", "mjpeg", "-video_size", "1280x720", "-framerate",
                                        "25", "-i", "/dev/video0"}));

    c.input = "rtsp://cam/stream";
    const auto rtsp = NetworkStreamVideoSource::inputArgs(c);
    EXPECT_NE(std::find(rtsp.begin(), rtsp.end(), "-rtsp_transport"), rtsp.end()) << "TCP: no lost UDP packets";
    EXPECT_EQ(rtsp.back(), "rtsp://cam/stream");

    c.input = "udp://127.0.0.1:5000";
    const auto udp = NetworkStreamVideoSource::inputArgs(c);
    EXPECT_EQ(std::find(udp.begin(), udp.end(), "-rtsp_transport"), udp.end());
    EXPECT_EQ(udp.back(), "udp://127.0.0.1:5000");
    EXPECT_EQ(std::find(udp.begin(), udp.end(), "-re"), udp.end()) << "already arrives in real time";

    for (const char* hls : {"http://host/live.m3u8", "https://host/LIVE.M3U8?token=a.b"}) {
        c.input = hls;
        EXPECT_EQ(NetworkStreamVideoSource::inputArgs(c), (std::vector<std::string>{"-re", "-i", hls}));
    }
    c.input = "http://host/video.ts?next=live.m3u8";
    const auto http = NetworkStreamVideoSource::inputArgs(c);
    EXPECT_EQ(std::find(http.begin(), http.end(), "-re"), http.end()) << "only the path counts";
}

TEST(LiveVideoSources, DeliverFramesStampedOnArrival) {
    auto device = std::make_shared<FakeVideoDevice::Shared>();
    device->queue(1, 7'000'000, kNv12Bytes, 4);
    SteadyClock clock;
    LiveSourceConfig c;
    c.channel = 1;
    c.input = "udp://127.0.0.1:5000";
    c.width = 4;
    c.height = 2;
    NetworkStreamVideoSource source(c, clock, FrameBufferPool::create(VideoFrame::i420Size(4, 2), 2, 4),
                                    std::make_unique<FakeVideoDevice>(device));
    FrameCollector sink;
    source.start(sink);
    ASSERT_TRUE(sink.waitFor(1));
    source.stop();
    std::lock_guard lock(sink.m);
    EXPECT_EQ(sink.frames[0].channel, 1);
    EXPECT_EQ(sink.frames[0].captureTsNs, 7'000'000) << "the device's (arrival) timestamp";
}

TEST(LiveVideoSources, WebcamFormatNamesBecomeV4l2Fourccs) {
    EXPECT_EQ(WebcamVideoSource::fourcc("mjpeg"), "MJPG");
    EXPECT_EQ(WebcamVideoSource::fourcc("yuyv422"), "YUYV");
    EXPECT_EQ(WebcamVideoSource::fourcc("nv12"), "NV12");
    EXPECT_EQ(WebcamVideoSource::fourcc(""), "") << "the camera's default";
    EXPECT_THROW(WebcamVideoSource::fourcc("motionjpeg"), std::invalid_argument);
}

TEST(LiveVideoSources, RejectEmptyInput) {
    SteadyClock clock;
    LiveSourceConfig c;
    auto pool = FrameBufferPool::create(VideoFrame::i420Size(1920, 1080), 1, 1);
    EXPECT_THROW(WebcamVideoSource(c, clock, pool), std::invalid_argument);
    EXPECT_THROW(NetworkStreamVideoSource(c, clock, pool), std::invalid_argument);
}

TEST(FfmpegVideoDevice, CommandLineScalesToNv12OnStdout) {
    FfmpegVideoDevice device({"/opt/ffmpeg", {"-i", "in.mp4"}, 640, 360});
    const auto cmd = device.commandLine();
    ASSERT_FALSE(cmd.empty());
    EXPECT_EQ(cmd.front(), "/opt/ffmpeg");
    EXPECT_NE(std::find(cmd.begin(), cmd.end(), "in.mp4"), cmd.end());
    EXPECT_NE(std::find(cmd.begin(), cmd.end(), "scale=640:360,format=nv12"), cmd.end());
    EXPECT_NE(std::find(cmd.begin(), cmd.end(), "-nostdin"), cmd.end()) << "must not eat the collector's stdin";
    EXPECT_EQ(cmd.back(), "pipe:1");
    EXPECT_FALSE(device.isOpen());
}
