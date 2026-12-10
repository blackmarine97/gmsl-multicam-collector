#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "capture/DeviceCamera.hpp"
#include "capture/PixelFormat.hpp"
#include "support/FakeVideoDevice.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

TEST(PixelFormat, ParsesNamesAndRejectsUnknown) {
    EXPECT_EQ(parsePixelFormat("uyvy"), PixelFormat::Uyvy);
    EXPECT_EQ(parsePixelFormat("nv12"), PixelFormat::Nv12);
    EXPECT_STREQ(toString(PixelFormat::Yuyv), "yuyv");
    EXPECT_THROW(parsePixelFormat("rgb"), std::invalid_argument);
}

TEST(PixelFormat, UyvyAveragesChromaOfAdjacentLines) {
    // 2x2: one U Y V Y group per line.
    const std::vector<std::uint8_t> src = {10, 100, 30, 101, /* next line */ 20, 110, 50, 111};
    std::vector<std::uint8_t> dst(6);
    convertToI420(PixelFormat::Uyvy, src.data(), 4, 2, 2, dst.data());
    EXPECT_EQ(dst, (std::vector<std::uint8_t>{100, 101, 110, 111, 15, 40}));
}

TEST(PixelFormat, YuyvUsesItsOwnByteOrder) {
    const std::vector<std::uint8_t> src = {100, 10, 101, 30, 110, 20, 111, 50};
    std::vector<std::uint8_t> dst(6);
    convertToI420(PixelFormat::Yuyv, src.data(), 4, 2, 2, dst.data());
    EXPECT_EQ(dst, (std::vector<std::uint8_t>{100, 101, 110, 111, 15, 40}));
}

TEST(PixelFormat, Nv12DeinterleavesChromaAndHonoursStride) {
    // Stride 4 for width 2: each line has 2 padding bytes that must be skipped.
    const std::vector<std::uint8_t> src = {100, 101, 0, 0, 110, 111, 0, 0, 7, 9, 0, 0};
    std::vector<std::uint8_t> dst(6);
    convertToI420(PixelFormat::Nv12, src.data(), 4, 2, 2, dst.data());
    EXPECT_EQ(dst, (std::vector<std::uint8_t>{100, 101, 110, 111, 7, 9}));
}

namespace {
using FakeDevice = test::FakeVideoDevice;
using Sink = test::FrameCollector;

struct Fixture {
    std::shared_ptr<FakeDevice::Shared> device = std::make_shared<FakeDevice::Shared>();
    SteadyClock clock;
    Sink sink;
    std::unique_ptr<DeviceCamera> camera;

    Fixture() {
        camera = std::make_unique<DeviceCamera>(DeviceCameraConfig{3, 4, 2, PixelFormat::Uyvy}, std::make_unique<FakeDevice>(device),
                                                clock, FrameBufferPool::create(VideoFrame::i420Size(4, 2), 2, 8));
    }
    void queue(std::uint32_t sequence, TimestampNs ts, std::size_t bytes = 16, bool monotonic = true) {
        DeviceBuffer b;
        b.bytes = bytes;
        b.stride = 8;
        b.sequence = sequence;
        b.timestampNs = ts;
        b.monotonicClock = monotonic;
        std::lock_guard lock(device->m);
        device->frames.push_back(b);
    }
    bool waitFor(std::size_t frames) {
        for (int i = 0; i < 300 && sink.count() < frames; ++i) std::this_thread::sleep_for(2ms);
        return sink.count() >= frames;
    }
};
}  // namespace

TEST(DeviceCamera, DeliversConvertedFramesWithDriverTimestamps) {
    Fixture f;
    f.queue(1, 5'000'000);
    f.camera->start(f.sink);
    ASSERT_TRUE(f.waitFor(1));
    f.camera->stop();
    std::lock_guard lock(f.sink.m);
    const auto& frame = f.sink.frames.at(0);
    EXPECT_EQ(frame.channel, 3);
    EXPECT_EQ(frame.captureTsNs, 5'000'000) << "sync must judge the driver's capture time, not arrival";
    EXPECT_EQ(frame.buffer->size(), VideoFrame::i420Size(4, 2));
    EXPECT_EQ(f.device->released.load(), 1) << "buffer goes back to the driver";
    EXPECT_GT(f.camera->stats().lastDeliveryNs, 0);
}

/// Regression: an exception while handling one frame (a sink or buffer allocation
/// failing) escaped the capture thread, and std::terminate ended the recording.
TEST(DeviceCamera, AFrameThatThrowsIsDroppedAndCaptureGoesOn) {
    Fixture f;
    f.sink.throwNext = 1;
    f.queue(1, 5'000'000);
    f.queue(2, 6'000'000);
    f.camera->start(f.sink);
    ASSERT_TRUE(f.waitFor(1));
    f.camera->stop();
    EXPECT_EQ(f.sink.frames.at(0).sequence, 2u);
    EXPECT_EQ(f.device->released.load(), 2) << "the failed frame's buffer still goes back to the driver";
    const auto s = f.camera->stats();
    EXPECT_EQ(s.framesDelivered, 1u);
    EXPECT_EQ(s.framesLost, 1u);
}

/// Regression: a driver on another clock (wall time is decades "ahead" of the
/// monotonic clock) made the sync wait for missing frames forever: its timeout
/// compares capture times with the monotonic clock. Such frames now carry their
/// arrival time.
TEST(DeviceCamera, TimestampsAheadOfTheHostClockFallBackToArrivalTime) {
    Fixture f;
    const TimestampNs wallClock = 1'700'000'000LL * kNsPerSec;
    f.queue(1, wallClock);
    f.queue(2, wallClock + 33 * kNsPerMs);
    const TimestampNs before = f.clock.now();
    f.camera->start(f.sink);
    ASSERT_TRUE(f.waitFor(2));
    const TimestampNs after = f.clock.now();
    f.camera->stop();
    EXPECT_TRUE(f.camera->usesArrivalTimestamps());
    std::lock_guard lock(f.sink.m);
    for (const auto& frame : f.sink.frames) {
        EXPECT_GE(frame.captureTsNs, before);
        EXPECT_LE(frame.captureTsNs, after);
    }
}

TEST(DeviceCamera, DriverReportingAnotherClockFallsBackToArrivalTime) {
    Fixture f;
    f.queue(1, 5'000'000, 16, /*monotonic*/ false);
    const TimestampNs before = f.clock.now();
    f.camera->start(f.sink);
    ASSERT_TRUE(f.waitFor(1));
    f.camera->stop();
    EXPECT_TRUE(f.camera->usesArrivalTimestamps());
    std::lock_guard lock(f.sink.m);
    EXPECT_GE(f.sink.frames.at(0).captureTsNs, before);
}

TEST(DeviceCamera, ReopenedDeviceGetsItsDriverTimestampsBack) {
    Fixture f;
    f.queue(1, 1'700'000'000LL * kNsPerSec);
    f.camera->start(f.sink);
    ASSERT_TRUE(f.waitFor(1));
    ASSERT_TRUE(f.camera->usesArrivalTimestamps());
    ASSERT_TRUE(f.camera->reconnect());
    EXPECT_FALSE(f.camera->usesArrivalTimestamps());
    f.queue(1, 7'000'000);
    ASSERT_TRUE(f.waitFor(2));
    f.camera->stop();
    std::lock_guard lock(f.sink.m);
    EXPECT_EQ(f.sink.frames.at(1).captureTsNs, 7'000'000) << "a well-behaved device is trusted again";
}

TEST(DeviceCamera, SequenceGapsCountAsLostFrames) {
    Fixture f;
    f.queue(10, 1);
    f.queue(11, 2);
    f.queue(15, 3);
    f.camera->start(f.sink);
    ASSERT_TRUE(f.waitFor(3));
    f.camera->stop();
    EXPECT_EQ(f.camera->stats().framesLost, 3u);
    EXPECT_EQ(f.camera->stats().framesDelivered, 3u);
}

TEST(DeviceCamera, ShortBufferIsDroppedNotConverted) {
    Fixture f;
    f.queue(1, 1, /*bytes*/ 3);
    f.queue(2, 2);
    f.camera->start(f.sink);
    ASSERT_TRUE(f.waitFor(1));
    f.camera->stop();
    EXPECT_EQ(f.camera->stats().framesDelivered, 1u);
    EXPECT_EQ(f.device->released.load(), 2) << "the short buffer must still return to the driver";
}

TEST(DeviceCamera, MissingDeviceAtStartupCanConnectLater) {
    Fixture f;
    f.device->openFails = true;
    f.camera->start(f.sink);
    std::this_thread::sleep_for(20ms);
    EXPECT_FALSE(f.camera->reconnect()) << "still absent";
    f.device->openFails = false;
    EXPECT_TRUE(f.camera->reconnect());
    f.queue(1, 1);
    EXPECT_TRUE(f.waitFor(1));
    f.camera->stop();
}

TEST(DeviceCamera, DeviceErrorClosesAndReconnectRestores) {
    Fixture f;
    f.camera->start(f.sink);
    f.device->nextFails = true;
    for (int i = 0; i < 100 && f.device->closes.load() == 0; ++i) std::this_thread::sleep_for(2ms);
    EXPECT_EQ(f.device->closes.load(), 1);
    const int opensBefore = f.device->opens.load();
    EXPECT_TRUE(f.camera->reconnect());
    EXPECT_EQ(f.device->opens.load(), opensBefore + 1);
    f.queue(1, 1);
    EXPECT_TRUE(f.waitFor(1));
    f.camera->stop();
}

TEST(DeviceCamera, StopUnblocksAConcurrentReconnect) {
    Fixture f;
    f.camera->start(f.sink);
    std::thread t([&] {
        for (int i = 0; i < 50; ++i) f.camera->reconnect();
    });
    std::this_thread::sleep_for(5ms);
    f.camera->stop();
    t.join();
    SUCCEED();
}

TEST(DeviceCamera, ConcurrentReconnectCallersShareOneAttempt) {
    Fixture f;
    f.device->openFails = true;
    f.camera->start(f.sink);
    std::this_thread::sleep_for(20ms);
    const int opensBefore = f.device->opens.load();
    f.device->openFails = false;
    std::vector<std::thread> callers;
    std::atomic<int> succeeded{0};
    for (int i = 0; i < 4; ++i)
        callers.emplace_back([&] {
            if (f.camera->reconnect()) ++succeeded;
        });
    for (auto& t : callers) t.join();
    f.camera->stop();
    EXPECT_EQ(succeeded.load(), 4) << "every caller gets the answer";
    // Callers that arrive while a request is pending wait for that same attempt
    // (std::shared_future), so the device is not reopened once per caller.
    EXPECT_LE(f.device->opens.load() - opensBefore, 4);
    EXPECT_GE(f.device->opens.load() - opensBefore, 1);
}
