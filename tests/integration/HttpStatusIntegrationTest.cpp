#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <httplib.h>

#include "app/Application.hpp"
#include "net/CurlHttpClient.hpp"
#include "net/HttpClient.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

namespace {
/// In-process stand-in for server/status_server.py implementing the same route.
class StatusServer {
public:
    StatusServer() {
        server_.Post("/status", [this](const httplib::Request& req, httplib::Response& res) {
            std::lock_guard lock(mutex_);
            authorizations_.push_back(req.get_header_value("Authorization"));
            bodies_.push_back(nlohmann::json::parse(req.body));
            deviceIds_.push_back(bodies_.back().at("deviceId").get<std::string>());
            res.status = 201;
            res.set_content(R"({"accepted":true})", "application/json");
        });
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this] { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }
    ~StatusServer() {
        server_.stop();
        thread_.join();
    }
    int port() const { return port_; }
    std::vector<nlohmann::json> bodies() {
        std::lock_guard lock(mutex_);
        return bodies_;
    }
    std::vector<std::string> deviceIds() {
        std::lock_guard lock(mutex_);
        return deviceIds_;
    }
    std::vector<std::string> authorizations() {
        std::lock_guard lock(mutex_);
        return authorizations_;
    }

private:
    httplib::Server server_;
    int port_{0};
    std::thread thread_;
    std::mutex mutex_;
    std::vector<nlohmann::json> bodies_;
    std::vector<std::string> deviceIds_;
    std::vector<std::string> authorizations_;
};

AppConfig config(const std::string& name, const std::string& url) {
    AppConfig c;
    c.deviceId = "it-device";
    c.outputDir = (std::filesystem::temp_directory_path() / name).string();
    std::filesystem::remove_all(c.outputDir);
    c.video.width = 320;
    c.video.height = 240;
    c.video.encoderThreads = 1;
    c.mqtt.enabled = false;
    c.status.baseUrl = url;
    c.status.intervalSec = 0.3;
    c.status.allowShortInterval = true;
    c.status.timeoutMs = 300;
    return c;
}
}  // namespace

TEST(HttpStatusIntegration, HttpLibClientPostsJson) {
    StatusServer server;
    HttpLibClient client("http://127.0.0.1:" + std::to_string(server.port()), 1s);
    const auto r = client.postJson("/status", R"({"deviceId":"x"})");
    EXPECT_EQ(r.status, 201);
    ASSERT_EQ(server.bodies().size(), 1u);
    EXPECT_EQ(server.bodies()[0]["deviceId"], "x");
}

TEST(HttpStatusIntegration, CurlClientPostsJsonAndReusesItsConnection) {
    if (!CurlHttpClient::available()) GTEST_SKIP() << "built without libcurl";
    StatusServer server;
    CurlHttpClient client("http://127.0.0.1:" + std::to_string(server.port()) + "/", 1s, {"secret-token", ""});
    for (int i = 0; i < 3; ++i) {
        const auto r = client.postJson("/status", R"({"deviceId":"x","n":)" + std::to_string(i) + "}");
        EXPECT_EQ(r.status, 201);
        EXPECT_EQ(nlohmann::json::parse(r.body)["accepted"], true);
    }
    const auto bodies = server.bodies();
    ASSERT_EQ(bodies.size(), 3u);
    EXPECT_EQ(bodies[2]["n"], 2);
    EXPECT_EQ(server.authorizations()[0], "Bearer secret-token");
}

TEST(HttpStatusIntegration, CurlClientReportsTransportErrors) {
    if (!CurlHttpClient::available()) GTEST_SKIP() << "built without libcurl";
    CurlHttpClient refused("http://127.0.0.1:9", 500ms);
    const auto r = refused.postJson("/x", "{}");
    EXPECT_EQ(r.status, 0) << "no HTTP response at all";
    EXPECT_FALSE(r.error.empty());
    EXPECT_FALSE(r.ok());

    CurlHttpClient ftp("ftp://127.0.0.1:9", 500ms);
    EXPECT_EQ(ftp.postJson("/x", "{}").status, 0) << "only http and https are allowed";
}

TEST(HttpStatusIntegration, AnEndlessReplyIsNotKept) {
    httplib::Server server;
    std::atomic<std::size_t> size{0};
    server.Post("/status", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(std::string(size.load(), 'x'), "text/plain");
    });
    const int port = server.bind_to_any_port("127.0.0.1");
    std::thread thread([&] { server.listen_after_bind(); });
    server.wait_until_ready();
    const std::string url = "http://127.0.0.1:" + std::to_string(port);
    std::vector<std::unique_ptr<IHttpClient>> clients;
    clients.push_back(std::make_unique<HttpLibClient>(url, 2s));
    if (CurlHttpClient::available()) clients.push_back(std::make_unique<CurlHttpClient>(url, 2s));
    for (auto& client : clients) {
        size = kMaxHttpResponseBytes;
        EXPECT_EQ(client->postJson("/status", "{}").body.size(), kMaxHttpResponseBytes);
        size = 2 * kMaxHttpResponseBytes;
        const auto r = client->postJson("/status", "{}");
        EXPECT_FALSE(r.ok());
        EXPECT_FALSE(r.error.empty());
        size = 2;
        EXPECT_TRUE(client->postJson("/status", "{}").ok()) << "the next report gets through";
    }
    clients.clear();
    server.stop();
    thread.join();
}

TEST(HttpStatusIntegration, ApplicationReportsStatusMatchingSchema) {
    StatusServer server;
    {
        Application app(config("gmsl_http_it", "http://127.0.0.1:" + std::to_string(server.port())));
        app.start();
        std::this_thread::sleep_for(1300ms);
        app.stop();
    }
    const auto bodies = server.bodies();
    ASSERT_GE(bodies.size(), 3u) << "periodic reports + final report";
    for (const auto& id : server.deviceIds()) EXPECT_EQ(id, "it-device");

    // Required fields of DeviceStatus in server/openapi.yaml.
    const auto& s = bodies[bodies.size() - 2];  // last periodic (final one reports "idle")
    for (const char* key : {"deviceId", "timestamp", "uptimeSec", "state", "video", "sync", "sensors", "control"})
        EXPECT_TRUE(s.contains(key)) << key;
    EXPECT_EQ(s["state"], "recording");
    EXPECT_EQ(s["video"]["channels"].size(), 4u);
    EXPECT_GT(s["video"]["channels"][0]["fps"].get<double>(), 20.0);
    EXPECT_LE(s["sync"]["maxSkewUs"].get<int>(), 2000);
    EXPECT_EQ(s["sensors"].size(), 3u);
    EXPECT_EQ(bodies.back()["state"], "idle");

    // The assignment's own status example (§3.4), field for field.
    ASSERT_EQ(s["channel_status"].size(), 4u);
    for (const char* key : {"id", "fps", "queue_length"}) EXPECT_TRUE(s["channel_status"][0].contains(key)) << key;
    EXPECT_GT(s["channel_status"][0]["fps"].get<double>(), 20.0);
    EXPECT_EQ(s["sync_status"]["locked"], true);
    EXPECT_LE(s["sync_status"]["max_offset_ms"].get<double>(), 2.0);
    for (const char* key : {"temperature", "humidity", "acceleration"}) {
        ASSERT_TRUE(s["sensor_status"][key].is_number()) << key;
    }
    EXPECT_LT(s["sensor_status"]["acceleration"].get<double>(), 0.5) << "at rest, gravity removed";

    // The final report lists the saved files (all segments are closed by then).
    const auto& storage = bodies.back()["storage"];
    ASSERT_TRUE(storage.contains("files"));
    EXPECT_GE(storage["filesClosed"].get<int>(), 4) << "at least one segment per channel";
    EXPECT_FALSE(storage["files"].empty());
    EXPECT_TRUE(storage["files"][0]["file"].get<std::string>().rfind("ch", 0) == 0);
    EXPECT_GT(storage["files"][0]["bytes"].get<int>(), 0);
    EXPECT_EQ(storage["runDirectory"].get<std::string>().rfind("run_", 0), 0u);
}

/// Regression: the summary is written right after the final report, and a rate
/// computed over those few milliseconds always read as 0.
TEST(HttpStatusIntegration, RunSummaryKeepsMeasuredRates) {
    StatusServer server;
    AppConfig cfg = config("gmsl_http_summary_it", "http://127.0.0.1:" + std::to_string(server.port()));
    std::filesystem::path run;
    {
        Application app(cfg);
        run = app.runDirectory();
        app.start();
        std::this_thread::sleep_for(1300ms);
        app.stop();
    }
    std::ifstream in(run / "run_summary.json");
    const auto summary = nlohmann::json::parse(in);
    const auto& ch0 = summary["video"]["channels"][0];
    EXPECT_GT(ch0["fps"].get<double>(), 20.0);
    EXPECT_GT(ch0["bitrateKbps"].get<double>(), 0.0);
}

TEST(HttpStatusIntegration, UnreachableServerDoesNotDisturbCapture) {
    // Port 9 (discard) on loopback: nothing listens -> connection refused.
    Application app(config("gmsl_http_down_it", "http://127.0.0.1:9"));
    app.start();
    std::this_thread::sleep_for(1000ms);
    app.stop();
    const auto r = app.syncReport();
    EXPECT_GE(r.completeSets, 20u);
    EXPECT_EQ(r.outOfSpecSets, 0u);
}
