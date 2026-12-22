#include "net/StatusReporter.hpp"

#include <algorithm>

#include "core/Logger.hpp"

namespace gmsl {

StatusReporter::StatusReporter(IStatusProvider& provider, IHttpClient& http, std::string path,
                               std::chrono::milliseconds interval, std::chrono::milliseconds maxBackoff)
    : provider_(provider), http_(http), path_(std::move(path)), interval_(interval), maxBackoff_(maxBackoff) {}

StatusReporter::~StatusReporter() { stop(); }

void StatusReporter::start() {
    std::lock_guard lock(mutex_);
    if (running_) return;
    running_ = true;
    thread_ = std::thread(&StatusReporter::run, this);
}

void StatusReporter::stop() {
    {
        std::lock_guard lock(mutex_);
        if (!running_) return;
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    reportOnce();  // final state (recording stopped, totals) for the server
}

void StatusReporter::requestImmediateReport() {
    {
        std::lock_guard lock(mutex_);
        immediate_ = true;
    }
    cv_.notify_all();
}

ReporterStats StatusReporter::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

std::chrono::milliseconds StatusReporter::currentDelay() const {
    std::lock_guard lock(mutex_);
    return delayLocked();
}

std::chrono::milliseconds StatusReporter::delayLocked() const {
    const auto shift = std::min<std::uint64_t>(stats_.consecutiveFailures, 10);
    const std::chrono::milliseconds backedOff = interval_ * (std::int64_t{1} << shift);
    return std::min(backedOff, std::max(maxBackoff_, interval_));
}

bool StatusReporter::reportOnce() {
    std::string body;
    try {
        body = provider_.collectStatus().dump();
    } catch (const std::exception& e) {
        LOG_ERROR("status", "collecting status failed: " << e.what());
        return false;
    }
    const HttpResponse response = http_.postJson(path_, body);

    std::lock_guard lock(mutex_);
    stats_.lastHttpStatus = response.status;
    if (response.ok()) {
        if (stats_.consecutiveFailures > 0) LOG_INFO("status", "server reachable again");
        ++stats_.sent;
        stats_.consecutiveFailures = 0;
        stats_.lastError.clear();
        return true;
    }
    ++stats_.failed;
    stats_.lastError = response.status ? "HTTP " + std::to_string(response.status) : response.error;
    if (stats_.consecutiveFailures++ == 0) LOG_WARN("status", "report failed: " << stats_.lastError);
    return false;
}

void StatusReporter::run() {
    for (bool first = true;; first = false) {
        {
            std::unique_lock lock(mutex_);
            const auto delay = first ? std::min(kFirstReportDelay, interval_) : delayLocked();
            cv_.wait_for(lock, delay, [&] { return !running_ || immediate_; });
            if (!running_) return;
            immediate_ = false;
        }
        reportOnce();
    }
}

}  // namespace gmsl
