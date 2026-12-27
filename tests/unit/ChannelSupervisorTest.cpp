#include <gtest/gtest.h>

#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

#include "capture/ChannelSupervisor.hpp"

using namespace gmsl;

namespace {
constexpr TimestampNs ms(long long v) { return v * kNsPerMs; }

struct FakeCamera final : IVideoSource {
    explicit FakeCamera(int ch) : ch_(ch) {}
    int channel() const override { return ch_; }
    void start(IFrameSink&) override {}
    void stop() override {}
    void setFrameRate(double) override {}
    bool reconnect() override {
        attemptTimes.push_back(clock->now());
        if (gate.valid()) {
            inReconnect.set_value();
            gate.wait();
        }
        if (throwOnReconnect) throw std::runtime_error("device gone");
        return reconnectResult;
    }
    void cancelReconnect() override { cancelled.set_value(); }
    bool finished() const override { return isFinished; }
    CameraStats stats() const override {
        CameraStats s;
        s.lastDeliveryNs = lastDelivery;
        return s;
    }
    void deliver() { lastDelivery = clock->now(); }

    int ch_;
    const IClock* clock{nullptr};
    TimestampNs lastDelivery{0};
    bool reconnectResult{false};
    bool throwOnReconnect{false};
    bool isFinished{false};
    std::vector<TimestampNs> attemptTimes;
    std::shared_future<void> gate;  // when set, reconnect() blocks until it is ready
    std::promise<void> inReconnect;
    std::promise<void> cancelled;
};

struct Fixture {
    ManualClock clock{ms(1000)};
    FakeCamera camera{0};
    std::vector<std::pair<ChannelState, std::string>> events;
    SupervisorConfig config;
    std::unique_ptr<ChannelSupervisor> supervisor;

    Fixture() {
        camera.clock = &clock;
        config.stallTimeoutNs = ms(500);
        config.reconnectMinNs = ms(200);
        config.reconnectMaxNs = ms(800);
        supervisor = std::make_unique<ChannelSupervisor>(std::vector<IVideoSource*>{&camera}, clock, config);
        supervisor->onEvent([this](const ChannelHealth& h, const std::string& d) { events.emplace_back(h.state, d); });
    }
    ChannelHealth health() const { return supervisor->snapshot().at(0); }

    /// Advances to Healthy with a frame at the current time.
    void becomeHealthy() {
        supervisor->tick();
        clock.advance(ms(33));
        camera.deliver();
        supervisor->tick();
    }
    /// Moves time forward in small steps, like the real polling thread.
    void run(TimestampNs duration) {
        for (TimestampNs t = 0; t < duration; t += ms(50)) {
            clock.advance(ms(50));
            supervisor->tick();
        }
    }
};
}  // namespace

TEST(ChannelSupervisor, BecomesHealthyOnFirstFrame) {
    Fixture f;
    f.supervisor->tick();
    EXPECT_EQ(f.health().state, ChannelState::Starting);
    f.clock.advance(ms(33));
    f.camera.deliver();
    f.supervisor->tick();
    EXPECT_EQ(f.health().state, ChannelState::Healthy);
    ASSERT_EQ(f.events.size(), 1u);
    EXPECT_EQ(f.events[0].first, ChannelState::Healthy);
}

TEST(ChannelSupervisor, CameraThatNeverDeliversIsReportedDown) {
    Fixture f;
    f.supervisor->tick();
    f.run(ms(600));
    EXPECT_EQ(f.health().state, ChannelState::Down);
    EXPECT_EQ(f.health().stallEvents, 1u);
    EXPECT_GE(f.camera.attemptTimes.size(), 1u);
}

TEST(ChannelSupervisor, StaysHealthyWhileFramesArrive) {
    Fixture f;
    f.becomeHealthy();
    for (int i = 0; i < 100; ++i) {
        f.clock.advance(ms(33));
        f.camera.deliver();
        f.supervisor->tick();
    }
    EXPECT_EQ(f.health().state, ChannelState::Healthy);
    EXPECT_EQ(f.health().stallEvents, 0u);
    EXPECT_TRUE(f.camera.attemptTimes.empty());
}

TEST(ChannelSupervisor, DetectsStallOnlyAfterTimeout) {
    Fixture f;
    f.becomeHealthy();
    f.run(ms(450));
    EXPECT_EQ(f.health().state, ChannelState::Healthy);
    f.run(ms(100));
    EXPECT_EQ(f.health().state, ChannelState::Down);
    EXPECT_EQ(f.health().stallEvents, 1u);
}

TEST(ChannelSupervisor, RetriesWithExponentialBackoffUpToTheCap) {
    Fixture f;
    f.becomeHealthy();
    f.run(ms(500 + 200 + 400 + 800 + 800 + 100));
    const auto& t = f.camera.attemptTimes;
    ASSERT_GE(t.size(), 5u);
    EXPECT_EQ(t[1] - t[0], ms(200));
    EXPECT_EQ(t[2] - t[1], ms(400));
    EXPECT_EQ(t[3] - t[2], ms(800));
    EXPECT_EQ(t[4] - t[3], ms(800)) << "capped at reconnectMax";
}

TEST(ChannelSupervisor, RecoversOnlyWhenFramesActuallyResume) {
    Fixture f;
    f.becomeHealthy();
    f.camera.reconnectResult = true;
    f.run(ms(600));
    EXPECT_EQ(f.health().state, ChannelState::Down) << "reconnect() returning true is not recovery yet";
    EXPECT_EQ(f.health().recoveries, 0u);

    f.camera.deliver();
    f.supervisor->tick();
    EXPECT_EQ(f.health().state, ChannelState::Healthy);
    EXPECT_EQ(f.health().recoveries, 1u);
    EXPECT_GE(f.health().totalDowntimeNs, ms(500));
    ASSERT_GE(f.events.size(), 2u);
    EXPECT_EQ(f.events.back().first, ChannelState::Healthy);
}

TEST(ChannelSupervisor, SuccessfulReconnectWithoutFramesIsRetried) {
    Fixture f;
    f.becomeHealthy();
    f.camera.reconnectResult = true;
    f.run(ms(500 + 500 + 100));
    EXPECT_EQ(f.camera.attemptTimes.size(), 2u) << "retry once the grace period for frames has passed";
}

/// An input that opens fine but takes longer than stallTimeout to deliver (a USB
/// webcam over a slow link, an RTSP stream waiting for a keyframe) must get more
/// time after each reopen; a fixed wait would restart it forever.
TEST(ChannelSupervisor, WaitAfterASuccessfulReopenGrowsUntilFramesArrive) {
    Fixture f;
    f.becomeHealthy();
    f.camera.reconnectResult = true;
    f.run(ms(500 + 500 + 500 + 800 + 800 + 100));
    const auto& t = f.camera.attemptTimes;
    ASSERT_GE(t.size(), 4u);
    EXPECT_EQ(t[1] - t[0], ms(500)) << "at least stallTimeout";
    EXPECT_EQ(t[2] - t[1], ms(500));
    EXPECT_EQ(t[3] - t[2], ms(800)) << "then the backoff, capped at reconnectMax";

    // The first frame resets the wait for the next outage.
    f.camera.deliver();
    f.supervisor->tick();
    ASSERT_EQ(f.health().state, ChannelState::Healthy);
    f.camera.attemptTimes.clear();
    f.run(ms(500 + 500 + 100));
    ASSERT_GE(f.camera.attemptTimes.size(), 2u);
    EXPECT_EQ(f.camera.attemptTimes[1] - f.camera.attemptTimes[0], ms(500));
}

TEST(ChannelSupervisor, ThrowingReconnectCountsAsFailedAttempt) {
    Fixture f;
    f.becomeHealthy();
    f.camera.throwOnReconnect = true;
    EXPECT_NO_THROW(f.run(ms(1000)));
    EXPECT_EQ(f.health().state, ChannelState::Down);
    EXPECT_GE(f.health().reconnectAttempts, 2u);
}

TEST(ChannelSupervisor, SecondOutageResetsBackoff) {
    Fixture f;
    f.becomeHealthy();
    f.run(ms(2000));
    f.camera.deliver();
    f.supervisor->tick();
    ASSERT_EQ(f.health().state, ChannelState::Healthy);
    f.camera.attemptTimes.clear();
    f.run(ms(500 + 250));
    ASSERT_GE(f.camera.attemptTimes.size(), 2u);
    EXPECT_EQ(f.camera.attemptTimes[1] - f.camera.attemptTimes[0], ms(200));
    EXPECT_EQ(f.health().stallEvents, 2u);
}

/// A file that was played to its end (no loop) is finished, not down: the
/// supervisor must not reconnect it, which would replay the file from the start.
TEST(ChannelSupervisor, FinishedInputIsNeverReconnected) {
    Fixture f;
    f.becomeHealthy();
    f.camera.isFinished = true;
    f.run(ms(3000));
    EXPECT_EQ(f.health().state, ChannelState::Finished);
    EXPECT_TRUE(f.camera.attemptTimes.empty());
    EXPECT_EQ(f.health().stallEvents, 0u);
    ASSERT_FALSE(f.events.empty());
    EXPECT_EQ(f.events.back(), (std::pair<ChannelState, std::string>{ChannelState::Finished, "input ended"}));
    EXPECT_STREQ(toString(ChannelState::Finished), "finished");
}

/// Regression: reconnect() ran under the supervisor's lock, so status, metrics and
/// MQTT reports (all calling snapshot()) waited for a slow reconnect, up to seconds
/// per channel for a file source.
TEST(ChannelSupervisor, SnapshotDoesNotWaitForASlowReconnect) {
    Fixture f;
    f.becomeHealthy();
    std::promise<void> release;
    f.camera.gate = release.get_future().share();
    auto inReconnect = f.camera.inReconnect.get_future();
    f.clock.advance(ms(600));  // past the stall timeout
    std::thread ticker([&] { f.supervisor->tick(); });
    ASSERT_EQ(inReconnect.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    auto snap = std::async(std::launch::async, [&] { return f.supervisor->snapshot(); });
    const bool answered = snap.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    release.set_value();
    ticker.join();
    ASSERT_TRUE(answered) << "snapshot() blocked behind reconnect()";
    EXPECT_EQ(snap.get().at(0).state, ChannelState::Down);
    EXPECT_EQ(f.health().reconnectAttempts, 1u);
}

/// Regression: stopping waited for a reconnect() in progress, up to 5 s per channel.
TEST(ChannelSupervisor, StopCancelsAReconnectInProgress) {
    Fixture f;
    f.camera.gate = f.camera.cancelled.get_future().share();
    auto inReconnect = f.camera.inReconnect.get_future();
    f.becomeHealthy();
    f.clock.advance(ms(600));
    f.supervisor->start();
    ASSERT_EQ(inReconnect.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    f.supervisor->stop();  // would hang without the cancel
    EXPECT_EQ(f.health().reconnectAttempts, 1u);
}
