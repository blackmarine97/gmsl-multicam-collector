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
    EXPECT_GE(c.status.intervalSec, 20.0);
    EXPECT_LE(c.status.intervalSec, 30.0);
}

TEST(AppConfig, StatusIntervalStaysWithinTwentyToThirtySeconds) {
    auto valid = [](double interval, bool allowShort) {
        AppConfig c;
        c.status.intervalSec = interval;
        c.status.allowShortInterval = allowShort;
        try {
            c.validate();
            return true;
        } catch (const std::invalid_argument&) {
            return false;
        }
    };
    EXPECT_TRUE(valid(20, false));
    EXPECT_TRUE(valid(30, false));
    EXPECT_FALSE(valid(5, false)) << "the assignment asks for at least 20 s";
    EXPECT_FALSE(valid(31, false)) << "and at most 30 s";
    EXPECT_TRUE(valid(0.3, true)) << "tests may report faster when they say so";
    EXPECT_FALSE(valid(31, true)) << "the upper bound holds even then";

    const auto fromFile = AppConfig::fromJson(nlohmann::json::parse(R"({"status":{"intervalSec":1,"allowShortInterval":true}})"));
    EXPECT_TRUE(fromFile.status.allowShortInterval);
    EXPECT_NO_THROW(fromFile.validate());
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

/// Regression: config_used.json and run_summary.json held the camera's password.
TEST(AppConfig, JsonHidesPasswordsInCameraAddresses) {
    AppConfig c;
    c.video.inputs = {"rtsp://admin:S3cret@10.0.0.2/s1", "samples/ch1.mp4"};
    c.status.baseUrl = "http://user:S3cret@host:8080";
    const auto j = c.toJson();
    EXPECT_EQ(j.dump().find("S3cret"), std::string::npos);
    EXPECT_EQ(j["video"]["inputs"][0], "rtsp://***@10.0.0.2/s1");
    EXPECT_EQ(j["video"]["inputs"][1], "samples/ch1.mp4");
    EXPECT_EQ(c.video.inputs[0], "rtsp://admin:S3cret@10.0.0.2/s1") << "the camera still gets the real one";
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

TEST(CommandLine, RejectsNumbersWithTrailingGarbageAndNonFiniteValues) {
    for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
             {"--fps", "25abc"},
             {"--channels", "4x"},
             {"--resolution", "1920x"},
             {"--segment", "inf"},
             {"--segment", "1e30"},
             {"--duration", "inf"},
             {"--device-id", "my dev"},
             {"--log-level", "bogus"},
         }) {
        const auto r = parseCommandLine(args);
        EXPECT_FALSE(r.config) << args[0] << ' ' << args[1];
        EXPECT_EQ(r.exitCode, 2);
    }
}

TEST(AppConfig, RejectsBadValuesFromConfigFiles) {
    auto rejected = [](const char* text) {
        try {
            AppConfig::fromJson(nlohmann::json::parse(text)).validate();
            return false;
        } catch (const std::exception&) {
            return true;
        }
    };
    EXPECT_TRUE(rejected(R"({"vidoe":{"fps":20}})")) << "misspelled section";
    EXPECT_TRUE(rejected(R"({"video":{"fsp":20}})")) << "misspelled key";
    EXPECT_TRUE(rejected(R"({"video":{"channels":3.9}})")) << "fractional integer";
    EXPECT_TRUE(rejected(R"({"video":{"captureQueue":-1}})")) << "would wrap to a huge size_t";
    EXPECT_TRUE(rejected(R"({"video":{"captureQueue":100000}})"));
    // Regression: too big for an int, wrapped into a valid value (4294967396 -> 100).
    EXPECT_TRUE(rejected(R"({"video":{"bitrateKbps":4294967396}})")) << "would wrap to 100";
    EXPECT_TRUE(rejected(R"({"status":{"timeoutMs":4294967297}})")) << "would wrap to 1";
    EXPECT_TRUE(rejected(R"({"video":{"channels":-4294967292}})")) << "would wrap to 4";
    EXPECT_FALSE(rejected(R"({"simulation":{"seed":18446744073709551615}})")) << "fits a uint64";
    EXPECT_TRUE(rejected(R"({"video":"fast"})")) << "section of the wrong type";
    EXPECT_TRUE(rejected(R"({"mqtt":{"keepAliveSec":-5}})"));
    EXPECT_TRUE(rejected(R"({"mqtt":{"keepAliveSec":70000}})"));
    EXPECT_TRUE(rejected(R"({"status":{"timeoutMs":-1}})"));
    EXPECT_TRUE(rejected(R"({"mqtt":{"controlTopic":"video/#"}})")) << "wildcards are for subscribers";
    EXPECT_TRUE(rejected(R"({"mqtt":{"controlTopic":"x","statusTopic":"x"}})"));
    EXPECT_TRUE(rejected(R"({"mqtt":{"statusIntervalSec":0}})"));
    EXPECT_FALSE(rejected(R"({"mqtt":{"controlTopic":"","statusTopic":"rig1/video/status"}})")) << "empty disables";
    EXPECT_TRUE(rejected(R"({"simulation":{"jitterStdUs":-5}})"));
    EXPECT_TRUE(rejected(R"({"sensors":{"accelerometerHz":100000}})"));
    EXPECT_FALSE(rejected(R"({"video":{"channels":3},"mqtt":{"keepAliveSec":0}})"));
}

TEST(AppConfig, FfmpegInputsAndCsvSensorsAreChecked) {
    const auto parse = [](const char* text) { return AppConfig::fromJson(nlohmann::json::parse(text)); };
    auto c = parse(R"({"video":{"backend":"file","channels":2,"inputs":["a.mp4","b.mp4"],"loop":false},
                       "sensors":{"source":"csv","accelerationCsv":"imu.csv"}})");
    EXPECT_NO_THROW(c.validate());
    EXPECT_FALSE(c.video.loop);
    EXPECT_EQ(c.sensors.accelerationCsv, "imu.csv");
    // Round trip keeps the new keys.
    EXPECT_EQ(AppConfig::fromJson(c.toJson()).video.inputs, c.video.inputs);

    auto expectInvalid = [](auto mutate, const char* why) {
        AppConfig c;
        c.video.backend = "network";
        c.video.inputs = {"udp://a:1", "udp://a:2", "udp://a:3", "udp://a:4"};
        mutate(c);
        EXPECT_THROW(c.validate(), std::invalid_argument) << why;
    };
    expectInvalid([](AppConfig& c) { c.video.inputs.pop_back(); }, "one input per channel");
    expectInvalid([](AppConfig& c) { c.video.inputs[1].clear(); }, "no empty input");
    expectInvalid([](AppConfig& c) { c.video.ffmpegPath.clear(); }, "ffmpeg path");
    expectInvalid([](AppConfig& c) { c.video.webcamFormat = "-vf"; }, "format that reads as an option");
    expectInvalid([](AppConfig& c) { c.video.backend = "gstreamer"; }, "unknown backend");
    expectInvalid([](AppConfig& c) { c.sensors.source = "csv"; }, "csv without any file");
    expectInvalid([](AppConfig& c) { c.sensors.source = "i2c"; }, "unknown sensor source");
    EXPECT_THROW(parse(R"({"video":{"input":["a"]}})"), std::invalid_argument) << "misspelled key";
}

/// Regression: with the simulation's stall timeout an RTSP input and a real V4L2 camera were
/// reopened before their first frame, for ever, so the default configuration recorded nothing.
TEST(AppConfig, LiveInputsGetLongerHealthDefaults) {
    for (const char* backend : {"v4l2", "webcam", "network"}) {
        const auto c = AppConfig::fromJson({{"video", {{"backend", backend}}}});
        EXPECT_EQ(c.health.stallTimeoutMs, 3000.0) << backend;
        EXPECT_EQ(c.health.reconnectMaxMs, 10000.0) << backend;
    }
    const auto chosen = AppConfig::fromJson({{"video", {{"backend", "network"}}}, {"health", {{"stallTimeoutMs", 800}}}});
    EXPECT_EQ(chosen.health.stallTimeoutMs, 800.0) << "an explicit value wins";
    EXPECT_EQ(AppConfig::fromJson({{"video", {{"backend", "file"}}}}).health.stallTimeoutMs, 500.0);
}

TEST(AppConfig, DropOutOfSpecIsOffByDefaultAndReadFromTheFile) {
    EXPECT_FALSE(AppConfig::fromJson(nlohmann::json::object()).sync.dropOutOfSpec);
    const auto c = AppConfig::fromJson({{"sync", {{"dropOutOfSpec", true}}}});
    EXPECT_TRUE(c.sync.dropOutOfSpec);
    EXPECT_TRUE(AppConfig::fromJson(c.toJson()).sync.dropOutOfSpec) << "kept in config_used.json";
}
