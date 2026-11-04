#include "capture/ChannelSupervisor.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

#include "core/Logger.hpp"

namespace gmsl {

const char* toString(ChannelState state) {
    switch (state) {
        case ChannelState::Starting: return "starting";
        case ChannelState::Healthy: return "healthy";
        case ChannelState::Down: return "down";
    }
    return "unknown";
}

ChannelSupervisor::ChannelSupervisor(std::vector<ICameraSource*> cameras, const IClock& clock, SupervisorConfig config)
    : clock_(clock), config_(config) {
    channels_.reserve(cameras.size());
    for (auto* camera : cameras) {
        Channel ch;
        ch.camera = camera;
        ch.health.channel = camera->channel();
        channels_.push_back(ch);
    }
}

ChannelSupervisor::~ChannelSupervisor() { stop(); }

void ChannelSupervisor::start() {
    std::lock_guard lock(lifecycleMutex_);
    if (running_) return;
    running_ = true;
    thread_ = std::thread(&ChannelSupervisor::run, this);
}

void ChannelSupervisor::stop() {
    {
        std::lock_guard lock(lifecycleMutex_);
        if (!running_) return;
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ChannelSupervisor::run() {
    std::unique_lock lock(lifecycleMutex_);
    while (running_) {
        lock.unlock();
        tick();
        lock.lock();
        cv_.wait_for(lock, std::chrono::nanoseconds(config_.pollIntervalNs), [&] { return !running_; });
    }
}

std::vector<ChannelHealth> ChannelSupervisor::snapshot() const {
    std::lock_guard lock(mutex_);
    std::vector<ChannelHealth> out;
    out.reserve(channels_.size());
    for (const auto& ch : channels_) out.push_back(ch.health);
    return out;
}

void ChannelSupervisor::tick() {
    std::vector<std::pair<ChannelHealth, std::string>> events;
    {
        std::lock_guard lock(mutex_);
        const TimestampNs now = clock_.now();
        if (!initialized_) {
            for (auto& ch : channels_) ch.lastFrameAt = now;
            initialized_ = true;
        }
        for (auto& ch : channels_) {
            const TimestampNs delivered = ch.camera->stats().lastDeliveryNs;
            const bool newFrame = delivered > ch.lastFrameAt;
            const TimestampNs previousFrameAt = ch.lastFrameAt;
            if (newFrame) ch.lastFrameAt = delivered;

            switch (ch.health.state) {
                case ChannelState::Starting:
                case ChannelState::Healthy:
                    if (newFrame) {
                        if (ch.health.state == ChannelState::Starting) {
                            ch.health.state = ChannelState::Healthy;
                            events.emplace_back(ch.health, "first frame received");
                        }
                    } else if (now - ch.lastFrameAt >= config_.stallTimeoutNs) {
                        enterDown(ch, now);
                        events.emplace_back(ch.health, "no frame for " + std::to_string(nsToMs(now - ch.lastFrameAt)) + " ms");
                        attemptReconnect(ch, now);
                    }
                    break;
                case ChannelState::Down:
                    if (newFrame) {
                        const TimestampNs outage = delivered - previousFrameAt;
                        ch.health.state = ChannelState::Healthy;
                        ++ch.health.recoveries;
                        ch.health.totalDowntimeNs += outage;
                        events.emplace_back(ch.health, "recovered after " + std::to_string(nsToMs(outage)) + " ms");
                    } else if (now >= ch.nextAttemptAt) {
                        attemptReconnect(ch, now);
                    }
                    break;
            }
        }
    }
    // Outside the lock: a handler may publish over the network or call snapshot().
    for (const auto& [health, detail] : events) {
        if (health.state == ChannelState::Down) {
            LOG_WARN("supervisor", "ch" << health.channel << " down: " << detail);
        } else {
            LOG_INFO("supervisor", "ch" << health.channel << ' ' << toString(health.state) << ": " << detail);
        }
        if (handler_) handler_(health, detail);
    }
}

void ChannelSupervisor::enterDown(Channel& ch, TimestampNs now) {
    ch.health.state = ChannelState::Down;
    ++ch.health.stallEvents;
    ch.backoffNs = config_.reconnectMinNs;
    ch.nextAttemptAt = now;
}

void ChannelSupervisor::attemptReconnect(Channel& ch, TimestampNs now) {
    ++ch.health.reconnectAttempts;
    bool ok = false;
    try {
        ok = ch.camera->reconnect();
    } catch (const std::exception& e) {
        LOG_WARN("supervisor", "ch" << ch.health.channel << " reconnect threw: " << e.what());
    }
    if (ok) {
        // Give frames time to arrive before trying again.
        ch.nextAttemptAt = now + config_.stallTimeoutNs;
        ch.backoffNs = config_.reconnectMinNs;
    } else {
        ch.nextAttemptAt = now + ch.backoffNs;
        ch.backoffNs = std::min(ch.backoffNs * 2, config_.reconnectMaxNs);
    }
}

}  // namespace gmsl
