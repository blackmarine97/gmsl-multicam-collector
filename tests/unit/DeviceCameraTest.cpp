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
/// Scripted capture device. Thread-safe state, like a driver seen from two threads.
class FakeDevice final : public IVideoDevice {
public:
    struct Shared {
        std::mutex m;
        std::atomic<int> opens{0};
        std::atomic<int> closes{0};
        std::atomic<int> released{0};
        std::atomic<bool> openFails{false};
        std::atomic<bool> nextFails{false};
        std::deque<DeviceBuffer> frames;
        std::vector<std::uint8_t> pixels = std::vector<std::uint8_t>(4 * 2 * 2, 128);
    };
    explicit FakeDevice(std::shared_ptr<Shared> s) : s_(std::move(s)) {}

    void open() override {
        ++s_->opens;
        if (s_->openFails) throw std::runtime_error("no such device");
        open_ = true;
    }
    WaitResult next(DeviceBuffer& out, int) override {
        if (s_->nextFails.exchange(false)) return WaitResult::Error;
        {
            std::lock_guard lock(s_->m);
            if (!s_->frames.empty()) {
                out = s_->frames.front();
                out.data = s_->pixels.data();
                s_->frames.pop_front();
                return WaitResult::Frame;
            }
        }
        std::this_thread::sleep_for(2ms);
        return WaitResult::Timeout;
    }
    void release(int) override { ++s_->released; }
    void close() override {
        if (open_) ++s_->closes;
        open_ = false;
    }
    bool isOpen() const override { return open_; }

private:
    std::shared_ptr<Shared> s_;
    bool open_{false};
};

struct Sink final : IFrameSink {
    std::mutex m;
    std::vector<VideoFrame> frames;
    void onFrame(VideoFrame f) override {
        std::lock_guard lock(m);
        frames.push_back(std::move(f));
    }
    std::size_t count() {
        std::lock_guard lock(m);
        return frames.size();
    }
};

struct Fixture {
    std::shared_ptr<FakeDevice::Shared> device = std::make_shared<FakeDevice::Shared>();
    SteadyClock clock;
    Sink sink;
    std::unique_ptr<DeviceCamera> camera;

    Fixture() {
        camera = std::make_unique<DeviceCamera>(DeviceCameraConfig{3, 4, 2, PixelFormat::Uyvy}, std::make_unique<FakeDevice>(device),
                                                clock, FrameBufferPool::create(VideoFrame::i420Size(4, 2), 2, 8));
    }
    void queue(std::uint32_t sequence, TimestampNs ts, std::size_t bytes = 16) {
        DeviceBuffer b;
        b.bytes = bytes;
        b.stride = 8;
        b.sequence = sequence;
        b.timestampNs = ts;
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
