#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include "net/StatusReporter.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

namespace {
struct CountingProvider final : IStatusProvider {
    std::atomic<int> calls{0};
    nlohmann::json collectStatus() override { return {{"n", ++calls}}; }
};

struct FakeHttp final : IHttpClient {
    std::mutex m;
    std::vector<std::pair<std::string, std::string>> posts;
    std::atomic<int> status{201};
    HttpResponse postJson(const std::string& path, const std::string& body) override {
        std::lock_guard lock(m);
        posts.emplace_back(path, body);
        const int s = status.load();
        return s ? HttpResponse{s, "{}", {}} : HttpResponse{0, {}, "Connection refused"};
    }
    std::size_t count() {
        std::lock_guard lock(m);
        return posts.size();
    }
};
}  // namespace

TEST(StatusReporter, PostsJsonToConfiguredPath) {
    CountingProvider provider;
    FakeHttp http;
    StatusReporter r(provider, http, "/status", 1h);
    EXPECT_TRUE(r.reportOnce());
    ASSERT_EQ(http.count(), 1u);
    EXPECT_EQ(http.posts[0].first, "/status");
    EXPECT_EQ(nlohmann::json::parse(http.posts[0].second).at("n"), 1);
    EXPECT_EQ(r.stats().sent, 1u);
}

TEST(StatusReporter, BacksOffExponentiallyAndRecovers) {
    CountingProvider provider;
    FakeHttp http;
    http.status = 0;  // server down
    StatusReporter r(provider, http, "/s", 1000ms, 8000ms);
    EXPECT_EQ(r.currentDelay(), 1000ms);
    r.reportOnce();
    EXPECT_EQ(r.currentDelay(), 2000ms);
    r.reportOnce();
    r.reportOnce();
    EXPECT_EQ(r.currentDelay(), 8000ms);
    r.reportOnce();
    EXPECT_EQ(r.currentDelay(), 8000ms) << "capped";
    EXPECT_EQ(r.stats().failed, 4u);
    EXPECT_EQ(r.stats().lastError, "Connection refused");

    http.status = 500;
    r.reportOnce();
    EXPECT_EQ(r.stats().lastError, "HTTP 500");

    http.status = 201;
    EXPECT_TRUE(r.reportOnce());
    EXPECT_EQ(r.currentDelay(), 1000ms);
    EXPECT_EQ(r.stats().consecutiveFailures, 0u);
}

/// The server can answer GET /status and route POST /control only for a device it has heard from.
TEST(StatusReporter, FirstReportDoesNotWaitForAWholeInterval) {
    CountingProvider provider;
    FakeHttp http;
    StatusReporter r(provider, http, "/s", 20s);
    r.start();
    // Waits for it instead of looking once: a paused machine can wake both threads at the same time.
    for (int i = 0; i < 500 && http.count() == 0; ++i) std::this_thread::sleep_for(10ms);
    std::this_thread::sleep_for(300ms);
    EXPECT_EQ(http.count(), 1u) << "one early report, then the normal interval";
    r.stop();
}

TEST(StatusReporter, PeriodicImmediateAndFinalReports) {
    CountingProvider provider;
    FakeHttp http;
    StatusReporter r(provider, http, "/s", 50ms);
    r.start();
    std::this_thread::sleep_for(180ms);
    const auto periodic = http.count();
    EXPECT_GE(periodic, 2u);
    EXPECT_LE(periodic, 5u);
    r.requestImmediateReport();
    std::this_thread::sleep_for(20ms);
    EXPECT_GT(http.count(), periodic);
    const auto beforeStop = http.count();
    r.stop();
    EXPECT_EQ(http.count(), beforeStop + 1) << "final report on stop";
}
