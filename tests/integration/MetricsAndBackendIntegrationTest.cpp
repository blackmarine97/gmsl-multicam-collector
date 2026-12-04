#include <gtest/gtest.h>

#include <filesystem>
#include <mutex>
#include <thread>

#include <httplib.h>

#include "app/Application.hpp"
#include "net/CurlHttpClient.hpp"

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
    c.status.enabled = false;
    c.mqtt.enabled = false;
    return c;
}
}  // namespace

TEST(Metrics, EndpointServesLiveValues) {
    AppConfig cfg = config("gmsl_metrics_it");
    cfg.metrics.enabled = true;
    cfg.metrics.port = 0;
    Application app(cfg);
    ASSERT_NE(app.metrics(), nullptr);
    app.start();
    std::this_thread::sleep_for(800ms);

    httplib::Client client("127.0.0.1", app.metrics()->port());
    const auto res = client.Get("/metrics");
    ASSERT_TRUE(res);
    EXPECT_EQ(res->status, 200);
    EXPECT_NE(res->get_header_value("Content-Type").find("text/plain"), std::string::npos);
    EXPECT_NE(res->body.find("gmsl_up{device=\"gmsl-sim-01\"} 1"), std::string::npos);
    EXPECT_NE(res->body.find("gmsl_frames_delivered_total{device=\"gmsl-sim-01\",channel=\"3\"}"), std::string::npos);
    EXPECT_NE(res->body.find("gmsl_channel_up{device=\"gmsl-sim-01\",channel=\"0\"} 1"), std::string::npos);
    EXPECT_NE(res->body.find("gmsl_sync_skew_us_bucket"), std::string::npos);
    EXPECT_NE(res->body.find("gmsl_sensor_value"), std::string::npos);

    const auto health = client.Get("/healthz");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
    app.stop();
}

TEST(Metrics, PortConflictFailsAtStartup) {
    httplib::Server blocker;
    const int port = blocker.bind_to_any_port("127.0.0.1");
    AppConfig cfg = config("gmsl_metrics_conflict_it");
    cfg.metrics.enabled = true;
    cfg.metrics.port = port;
    EXPECT_THROW(Application app(cfg), std::runtime_error);
}

TEST(StatusAuth, BearerTokenIsSentOnReports) {
    httplib::Server server;
    std::mutex m;
    std::string header;
    server.Post(R"(/api/v1/devices/([^/]+)/status)", [&](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard lock(m);
        header = req.get_header_value("Authorization");
        res.status = 201;
    });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread thread([&] { server.listen_after_bind(); });
    server.wait_until_ready();

    AppConfig cfg = config("gmsl_token_it");
    cfg.status.enabled = true;
    cfg.status.baseUrl = "http://127.0.0.1:" + std::to_string(port);
    cfg.status.authToken = "s3cret";
    cfg.status.intervalSec = 0.2;
    cfg.status.allowShortInterval = true;
    {
        Application app(cfg);
        app.start();
        std::this_thread::sleep_for(500ms);
        app.stop();
    }
    server.stop();
    thread.join();
    EXPECT_EQ(header, "Bearer s3cret");
    EXPECT_EQ(cfg.toJson()["status"]["authToken"], "***") << "secrets never reach config_used.json";
}

/// With no capture device present the collector keeps running, reports the channels
/// as down and keeps trying. No hardware is involved: /dev/gmsl-missing does not exist.
TEST(V4l2Backend, MissingDevicesAreReportedAndRetriedWithoutCrashing) {
    AppConfig cfg = config("gmsl_v4l2_missing_it");
    cfg.video.backend = "v4l2";
    cfg.video.channels = 2;
    cfg.video.v4l2Devices = {"/dev/gmsl-missing0", "/dev/gmsl-missing1"};
    cfg.health.stallTimeoutMs = 200;
    cfg.health.reconnectMinMs = 50;
    cfg.sensors.enabled = false;
    Application app(cfg);
    EXPECT_EQ(app.faults(), nullptr) << "fault injection exists on simulated hardware only";
    app.start();
    std::this_thread::sleep_for(800ms);
    const auto health = app.supervisor()->snapshot();
    ASSERT_EQ(health.size(), 2u);
    for (const auto& h : health) {
        EXPECT_EQ(h.state, ChannelState::Down);
        EXPECT_GE(h.reconnectAttempts, 2u);
    }
    app.stop();
    EXPECT_EQ(app.syncReport().sets, 0u);
}

TEST(V4l2Backend, ConfigurationIsValidated) {
    AppConfig cfg = config("gmsl_v4l2_config_it");
    cfg.video.backend = "v4l2";
    EXPECT_THROW(cfg.validate(), std::invalid_argument) << "needs one device per channel";
    cfg.video.v4l2Devices = {"/dev/video0", "/dev/video1", "/dev/video2", "/dev/video3"};
    EXPECT_NO_THROW(cfg.validate());
    cfg.video.v4l2PixelFormat = "rgb";
    EXPECT_THROW(cfg.validate(), std::invalid_argument);
    cfg.video.backend = "gopro";
    EXPECT_THROW(cfg.validate(), std::invalid_argument);
}

TEST(TlsConfig, RejectedWhenTheBuildHasNoTls) {
#ifndef GMSL_HAS_TLS
    AppConfig cfg = config("gmsl_tls_config_it");
    cfg.mqtt.tls.enabled = true;
    EXPECT_THROW(cfg.validate(), std::invalid_argument);
    cfg.mqtt.tls.enabled = false;
    cfg.status.enabled = true;
    cfg.status.baseUrl = "https://example.invalid";
    if (CurlHttpClient::available())
        EXPECT_NO_THROW(cfg.validate()) << "libcurl brings its own TLS for status reports";
    else
        EXPECT_THROW(cfg.validate(), std::invalid_argument);
#else
    GTEST_SKIP() << "this build has TLS; scripts/test_real_broker.sh covers it";
#endif
}
