#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "app/Application.hpp"
#include "support/FakeMqttBroker.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

namespace {
AppConfig config(const std::string& name) {
    AppConfig c;
    c.outputDir = (std::filesystem::temp_directory_path() / name).string();
    std::filesystem::remove_all(c.outputDir);
    c.video.width = 320;
    c.video.height = 240;
    c.video.encoderThreads = 1;
    c.video.segmentSeconds = 1.0;
    c.simulation.dropProbability = 0.0;
    c.status.enabled = false;
    c.mqtt.enabled = false;
    c.health.stallTimeoutMs = 300;
    c.health.reconnectMinMs = 100;
    c.health.reconnectMaxMs = 400;
    return c;
}

/// Complete/partial state of the last `count` sets in sync_log.csv.
std::vector<bool> lastSetsComplete(const std::filesystem::path& out, std::size_t count) {
    std::ifstream in(out / "sync_log.csv");
    std::vector<bool> complete;
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) {
        std::stringstream ss(line);
        std::string id, ts, flag;
        std::getline(ss, id, ',');
        std::getline(ss, ts, ',');
        std::getline(ss, flag, ',');
        complete.push_back(flag == "1");
    }
    if (complete.size() > count) complete.erase(complete.begin(), complete.end() - static_cast<std::ptrdiff_t>(count));
    return complete;
}
}  // namespace

/// One link drops mid-run. The other channels must keep recording, the channel
/// must come back by itself, and sets must return to complete and in spec.
TEST(ChannelRecovery, LinkFailureIsDetectedAndReconnected) {
    const AppConfig cfg = config("gmsl_recovery_it");
    Application app(cfg);
    app.start();
    std::this_thread::sleep_for(700ms);
    ASSERT_EQ(app.supervisor()->snapshot().at(1).state, ChannelState::Healthy);

    ASSERT_EQ(app.faults()->injectLinkFailure(1, 1.0), "");
    std::this_thread::sleep_for(600ms);
    EXPECT_EQ(app.supervisor()->snapshot().at(1).state, ChannelState::Down);
    EXPECT_EQ(app.supervisor()->snapshot().at(0).state, ChannelState::Healthy) << "only the failed channel";

    std::this_thread::sleep_for(1900ms);
    const auto health = app.supervisor()->snapshot().at(1);
    EXPECT_EQ(health.state, ChannelState::Healthy);
    EXPECT_EQ(health.stallEvents, 1u);
    EXPECT_EQ(health.recoveries, 1u);
    EXPECT_GE(health.reconnectAttempts, 2u) << "attempts during the outage fail, then one succeeds";
    EXPECT_GE(nsToMs(health.totalDowntimeNs), 1000.0);
    EXPECT_LE(nsToMs(health.totalDowntimeNs), 2000.0);

    const auto status = app.status();
    EXPECT_EQ(status["video"]["channels"][1]["health"]["state"], "healthy");
    EXPECT_EQ(status["video"]["channels"][1]["health"]["recoveries"], 1);
    app.stop();

    const SyncReport sync = app.syncReport();
    EXPECT_GT(sync.partialSets, 20u) << "ch1 was missing during the outage";
    EXPECT_GT(sync.missingPerChannel.at(1), 20u);
    EXPECT_EQ(sync.missingPerChannel.at(0), 0u) << "other channels lost nothing";
    EXPECT_EQ(sync.outOfSpecSets, 0u);
    EXPECT_LE(sync.maxSkewUs, 2000);

    const auto tail = lastSetsComplete(app.runDirectory(), 15);
    ASSERT_EQ(tail.size(), 15u);
    // The very last sets may be cut short by shutdown; before that all must be complete.
    for (std::size_t i = 0; i + 3 < tail.size(); ++i) EXPECT_TRUE(tail[i]) << "set -" << (tail.size() - i);
}

TEST(ChannelRecovery, FaultRequestsAreValidated) {
    AppConfig cfg = config("gmsl_recovery_validate_it");
    cfg.sensors.enabled = false;
    Application app(cfg);
    EXPECT_NE(app.faults()->injectLinkFailure(99, 1.0), "");
    EXPECT_NE(app.faults()->injectLinkFailure(-1, 1.0), "");
    EXPECT_NE(app.faults()->injectLinkFailure(0, 0.0), "");
    EXPECT_NE(app.faults()->injectLinkFailure(0, 1e9), "");
}

TEST(ChannelRecovery, RemoteCommandTriggersFailureAndEventsArePublished) {
    test::FakeMqttBroker broker;
    AppConfig cfg = config("gmsl_recovery_mqtt_it");
    cfg.deviceId = "rig3";
    cfg.mqtt.enabled = true;
    cfg.mqtt.host = "127.0.0.1";
    cfg.mqtt.port = broker.port();
    Application app(cfg);
    app.start();
    ASSERT_TRUE(broker.waitForSubscription("gmsl/rig3/cmd", 3s));
    std::this_thread::sleep_for(500ms);

    ASSERT_TRUE(broker.publishToClient("gmsl/rig3/cmd", R"({"id":"f1","command":"inject_link_failure","params":{"channel":2,"seconds":0.3}})"));
    const auto ack = broker.waitForPublish("gmsl/rig3/cmd/ack", 2s);
    ASSERT_TRUE(ack);
    EXPECT_EQ(nlohmann::json::parse(ack->payload)["ok"], true);

    // The event stream starts with "first frame" per channel; look for ch2 going down and back.
    bool sawDown = false, sawHealthyAfterDown = false;
    for (int i = 0; i < 20 && !sawHealthyAfterDown; ++i) {
        const auto msg = broker.waitForPublish("gmsl/rig3/event", 500ms);
        if (!msg) continue;
        const auto event = nlohmann::json::parse(msg->payload);
        EXPECT_EQ(event["type"], "channel_state");
        if (event["channel"] != 2) continue;
        if (event["state"] == "down") sawDown = true;
        if (sawDown && event["state"] == "healthy") sawHealthyAfterDown = true;
    }
    EXPECT_TRUE(sawDown);
    EXPECT_TRUE(sawHealthyAfterDown);
    app.stop();
}
