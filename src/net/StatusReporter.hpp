#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "net/HttpClient.hpp"

namespace gmsl {

/// Builds the status document (schema: server/openapi.yaml#/components/schemas/DeviceStatus).
class IStatusProvider {
public:
    virtual ~IStatusProvider() = default;
    virtual nlohmann::json collectStatus() = 0;
};

struct ReporterStats {
    std::uint64_t sent{0};
    std::uint64_t failed{0};
    std::uint64_t consecutiveFailures{0};
    int lastHttpStatus{0};
    std::string lastError;
};

/// Periodically POSTs the device status, the first time soon after start so the server
/// knows the device before a whole interval has passed. Network problems never propagate into
/// the capture pipeline: failures are counted, logged once per streak, and the
/// interval backs off exponentially (x2 per failure, capped) until the server
/// is back.
class StatusReporter {
public:
    StatusReporter(IStatusProvider& provider, IHttpClient& http, std::string path, std::chrono::milliseconds interval,
                   std::chrono::milliseconds maxBackoff = std::chrono::seconds(60));
    ~StatusReporter();

    /// Wait before the first report: long enough for fps and sync figures to mean something.
    static constexpr std::chrono::milliseconds kFirstReportDelay{1000};

    void start();
    /// Sends one last report (best effort) and joins.
    void stop();
    /// Wakes the reporter to send immediately (e.g. MQTT "report_status").
    void requestImmediateReport();

    /// One synchronous report; returns true on HTTP 2xx. Used by the thread and by tests.
    bool reportOnce();
    ReporterStats stats() const;
    std::chrono::milliseconds currentDelay() const;

private:
    void run();
    std::chrono::milliseconds delayLocked() const;

    IStatusProvider& provider_;
    IHttpClient& http_;
    const std::string path_;
    const std::chrono::milliseconds interval_;
    const std::chrono::milliseconds maxBackoff_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool running_{false};
    bool immediate_{false};
    std::thread thread_;
    ReporterStats stats_;
};

}  // namespace gmsl
