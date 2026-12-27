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
        case ChannelState::Finished: return "finished";
    }
    return "unknown";
}

ChannelSupervisor::ChannelSupervisor(std::vector<IVideoSource*> cameras, const IClock& clock, SupervisorConfig config)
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
    // The thread may be inside a reconnect(), one channel after the other.
    for (const auto& ch : channels_) ch.camera->cancelReconnect();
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
    std::vector<std::size_t> toReconnect;
    TimestampNs now = 0;
    {
        std::lock_guard lock(mutex_);
        now = clock_.now();
        if (!initialized_) {
            for (auto& ch : channels_) ch.lastFrameAt = now;
            initialized_ = true;
        }
        for (std::size_t i = 0; i < channels_.size(); ++i) {
            auto& ch = channels_[i];
            if (ch.health.state == ChannelState::Finished) continue;
            const TimestampNs delivered = ch.camera->stats().lastDeliveryNs;
            const bool newFrame = delivered > ch.lastFrameAt;
            const TimestampNs previousFrameAt = ch.lastFrameAt;
            if (newFrame) ch.lastFrameAt = delivered;

            if (ch.camera->finished()) {
                // The input ended on purpose (a file without loop): not an outage.
                ch.health.state = ChannelState::Finished;
                events.emplace_back(ch.health, "input ended");
                continue;
            }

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
                        toReconnect.push_back(i);
                    }
                    break;
                case ChannelState::Down:
                    if (newFrame) {
                        const TimestampNs outage = delivered - previousFrameAt;
                        ch.health.state = ChannelState::Healthy;
                        ch.backoffNs = config_.reconnectMinNs;
                        ++ch.health.recoveries;
                        ch.health.totalDowntimeNs += outage;
                        events.emplace_back(ch.health, "recovered after " + std::to_string(nsToMs(outage)) + " ms");
                    } else if (now >= ch.nextAttemptAt) {
                        toReconnect.push_back(i);
                    }
                    break;
                case ChannelState::Finished: break;
            }
            if (!toReconnect.empty() && toReconnect.back() == i) ++ch.health.reconnectAttempts;
        }
    }

    // reconnect() can block for seconds (a file source decodes its first frame), so it
    // runs without the lock: snapshot() callers (status, metrics, MQTT) never wait on it.
    // Only this thread changes channels_, so the indices stay valid.
    std::vector<std::pair<std::size_t, bool>> results;
    for (const std::size_t i : toReconnect) results.emplace_back(i, attemptReconnect(*channels_[i].camera, channels_[i].health.channel));
    if (!results.empty()) {
        std::lock_guard lock(mutex_);
        for (const auto& [i, ok] : results) scheduleNextAttempt(channels_[i], now, ok);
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

bool ChannelSupervisor::attemptReconnect(IVideoSource& camera, int channel) {
    try {
        return camera.reconnect();
    } catch (const std::exception& e) {
        LOG_WARN("supervisor", "ch" << channel << " reconnect threw: " << e.what());
        return false;
    }
}

void ChannelSupervisor::scheduleNextAttempt(Channel& ch, TimestampNs now, bool ok) {
    // A reopen that succeeds is not yet a recovery: some inputs (a USB webcam, an RTSP
    // stream waiting for a keyframe) take longer than stallTimeout to deliver their first
    // frame. Waiting a fixed stallTimeout after each reopen would restart such an input
    // forever, so the wait grows with the backoff until a frame arrives (which resets it).
    ch.nextAttemptAt = now + (ok ? std::max(config_.stallTimeoutNs, ch.backoffNs) : ch.backoffNs);
    ch.backoffNs = std::min(ch.backoffNs * 2, config_.reconnectMaxNs);
}

}  // namespace gmsl
