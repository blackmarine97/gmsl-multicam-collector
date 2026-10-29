#include <gtest/gtest.h>

#include "app/AppConfig.hpp"
#include "app/CommandLine.hpp"

using namespace gmsl;

TEST(AppConfig, DefaultsAreValidAndMeetAssignmentSpec) {
    AppConfig c;
    EXPECT_NO_THROW(c.validate());
    EXPECT_EQ(c.video.channels, 4);
    EXPECT_EQ(c.video.width * c.video.height, 1920 * 1080);  // 2 MP
    EXPECT_GE(c.video.fps, 20.0);
    EXPECT_LE(c.video.fps, 30.0);
    EXPECT_DOUBLE_EQ(c.sync.maxSkewMs, 2.0);
}

TEST(AppConfig, PartialJsonOverridesOnlyGivenFields) {
    const auto c = AppConfig::fromJson(nlohmann::json::parse(R"({
        "deviceId": "cam-rig-7",
        "video": {"channels": 3, "fps": 20, "syncMode": "freerun"},
        "mqtt": {"enabled": false}
    })"));
    EXPECT_EQ(c.deviceId, "cam-rig-7");
    EXPECT_EQ(c.video.channels, 3);
    EXPECT_DOUBLE_EQ(c.video.fps, 20.0);
    EXPECT_EQ(c.video.syncMode, SyncMode::FreeRun);
    EXPECT_FALSE(c.mqtt.enabled);
    EXPECT_EQ(c.video.width, 1920) << "untouched default";
    EXPECT_NO_THROW(c.validate());
}

TEST(AppConfig, ValidationCatchesInconsistentSettings) {
    auto expectInvalid = [](auto mutate) {
        AppConfig c;
        mutate(c);
        EXPECT_THROW(c.validate(), std::invalid_argument);
    };
    expectInvalid([](AppConfig& c) { c.video.fps = 60; });
    expectInvalid([](AppConfig& c) { c.video.width = 1921; });
    expectInvalid([](AppConfig& c) { c.video.channels = 0; });
    expectInvalid([](AppConfig& c) { c.deviceId = "a/b"; });
    expectInvalid([](AppConfig& c) { c.simulation.latencyMaxMs = 40; });
    expectInvalid([](AppConfig& c) { c.sync.matchWindowMs = 20; });
    expectInvalid([](AppConfig& c) { c.sync.maxWaitMs = 10; });
    EXPECT_THROW(parseSyncMode("genlock"), std::invalid_argument);
}

TEST(AppConfig, JsonRoundTripPreservesValuesButMasksPassword) {
    AppConfig c;
    c.video.segmentSeconds = 7;
    c.mqtt.password = "hunter2";
    const auto j = c.toJson();
    EXPECT_EQ(j["mqtt"]["password"], "***");
    EXPECT_DOUBLE_EQ(AppConfig::fromJson(j).video.segmentSeconds, 7.0);
}

TEST(CommandLine, FlagsOverrideAndErrorsAreReported) {
    auto r = parseCommandLine({"--channels", "3", "--resolution", "1280x720", "--fps", "25", "--no-mqtt", "--duration", "5"});
    ASSERT_TRUE(r.config);
    EXPECT_EQ(r.config->video.channels, 3);
    EXPECT_EQ(r.config->video.width, 1280);
    EXPECT_EQ(r.config->video.height, 720);
    EXPECT_FALSE(r.config->mqtt.enabled);
    EXPECT_DOUBLE_EQ(r.config->durationSec, 5.0);

    auto bad = parseCommandLine({"--fps", "90"});
    EXPECT_FALSE(bad.config);
    EXPECT_EQ(bad.exitCode, 2);
    EXPECT_FALSE(parseCommandLine({"--bogus"}).config);
    EXPECT_FALSE(parseCommandLine({"--fps"}).config);
    EXPECT_EQ(parseCommandLine({"--help"}).exitCode, 0);
}
