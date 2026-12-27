#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <vector>

#include "capture/FsyncTriggerGenerator.hpp"
#include "capture/IVideoDevice.hpp"
#include "capture/IVideoSource.hpp"

namespace gmsl::test {

/// Scripted capture device. Thread-safe state, like a driver seen from two threads.
class FakeVideoDevice final : public IVideoDevice {
public:
    struct Shared {
        std::mutex m;
        std::atomic<int> opens{0};
        std::atomic<int> closes{0};
        std::atomic<int> released{0};
        std::atomic<bool> openFails{false};
        std::atomic<bool> nextFails{false};
        std::atomic<bool> waitsFully{false};  // next() without a frame takes the whole timeout
        std::deque<DeviceBuffer> frames;
        std::vector<std::uint8_t> pixels = std::vector<std::uint8_t>(4 * 2 * 2, 128);

        void queue(std::uint32_t sequence, TimestampNs ts, std::size_t bytes = 16, std::size_t stride = 8) {
            DeviceBuffer b;
            b.bytes = bytes;
            b.stride = stride;
            b.sequence = sequence;
            b.timestampNs = ts;
            std::lock_guard lock(m);
            frames.push_back(b);
        }
        std::size_t queued() {
            std::lock_guard lock(m);
            return frames.size();
        }
    };
    explicit FakeVideoDevice(std::shared_ptr<Shared> s) : s_(std::move(s)) {}

    void open() override {
        ++s_->opens;
        if (s_->openFails) throw std::runtime_error("no such device");
        open_ = true;
    }
    WaitResult next(DeviceBuffer& out, int timeoutMs) override {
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
        std::this_thread::sleep_for(std::chrono::milliseconds(s_->waitsFully ? timeoutMs : 2));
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

/// Trigger fired by the test, one pulse at a time.
class ManualTrigger final : public ITriggerSource {
public:
    /// `skip` pulses are lost before this one (the camera did not see them).
    void fire(TimestampNs ts, std::uint64_t skip = 0) {
        std::lock_guard lock(m_);
        index_ += 1 + skip;
        ts_ = ts;
        cv_.notify_all();
    }
    void stop() {
        std::lock_guard lock(m_);
        stopped_ = true;
        cv_.notify_all();
    }
    /// Like the real trigger, blocks until a newer pulse or stop().
    std::optional<TriggerEvent> waitNext(std::uint64_t lastSeen) override {
        std::unique_lock lock(m_);
        cv_.wait(lock, [&] { return stopped_ || index_ > lastSeen; });
        if (stopped_) return std::nullopt;
        return TriggerEvent{index_, ts_};
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::uint64_t index_{0};
    TimestampNs ts_{0};
    bool stopped_{false};
};

/// Collects frames from a source.
struct FrameCollector final : IFrameSink {
    std::mutex m;
    std::vector<VideoFrame> frames;
    std::atomic<int> throwNext{0};  // the next N frames throw instead of being kept
    void onFrame(VideoFrame f) override {
        if (throwNext.load() > 0) {
            throwNext.fetch_sub(1);
            throw std::runtime_error("sink failed");
        }
        std::lock_guard lock(m);
        frames.push_back(std::move(f));
    }
    std::size_t count() {
        std::lock_guard lock(m);
        return frames.size();
    }
    bool waitFor(std::size_t n, std::chrono::milliseconds timeout = std::chrono::milliseconds(1000)) {
        const auto until = std::chrono::steady_clock::now() + timeout;
        while (count() < n && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return count() >= n;
    }
};

}  // namespace gmsl::test
