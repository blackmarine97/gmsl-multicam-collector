#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "capture/IVideoSource.hpp"
#include "core/Clock.hpp"

namespace gmsl {

enum class ChannelState {
    Starting,  // no frame seen yet
    Healthy,   // frames are arriving
    Down,      // no frame for stallTimeout; reconnecting with backoff
    Finished,  // the input ended on purpose (a file played once); never reconnected
};

const char* toString(ChannelState state);

struct ChannelHealth {
    int channel{0};
    ChannelState state{ChannelState::Starting};
    std::uint64_t stallEvents{0};        // Healthy/Starting -> Down transitions
    std::uint64_t reconnectAttempts{0};  // calls to IVideoSource::reconnect()
    std::uint64_t recoveries{0};         // Down -> Healthy transitions
    TimestampNs totalDowntimeNs{0};      // closed outages only
};

struct SupervisorConfig {
    TimestampNs stallTimeoutNs{500 * kNsPerMs};
    TimestampNs reconnectMinNs{200 * kNsPerMs};
    TimestampNs reconnectMaxNs{1 * kNsPerSec};
    TimestampNs pollIntervalNs{50 * kNsPerMs};
};

/// Detects channels that stopped delivering frames and reconnects them.
///
///   Starting --first frame--> Healthy --no frame for stallTimeout--> Down
///                                ^                                    |
///                                +----------- frames resume ----------+
///
/// While Down it calls reconnect() with exponential backoff. A channel only
/// counts as recovered once frames actually arrive again, not when reconnect()
/// returns true. The other channels keep recording throughout: the synchronizer
/// emits partial sets for the missing channel.
///
/// A source that reports finished() (a file played once) moves to Finished and
/// is left alone.
///
/// tick() holds the whole state machine and takes time from IClock, so tests can
/// drive it step by step without threads. reconnect() runs outside the lock, so
/// snapshot() never waits for a slow reconnect.
class ChannelSupervisor {
public:
    using EventHandler = std::function<void(const ChannelHealth& health, const std::string& detail)>;

    ChannelSupervisor(std::vector<IVideoSource*> cameras, const IClock& clock, SupervisorConfig config);
    ~ChannelSupervisor();
    ChannelSupervisor(const ChannelSupervisor&) = delete;
    ChannelSupervisor& operator=(const ChannelSupervisor&) = delete;

    /// Called on every state change, from the supervisor thread. Set before start().
    void onEvent(EventHandler handler) { handler_ = std::move(handler); }

    void start();
    void stop();
    void tick();
    std::vector<ChannelHealth> snapshot() const;

private:
    struct Channel {
        IVideoSource* camera{nullptr};
        ChannelHealth health;
        TimestampNs lastFrameAt{0};    // last delivery, or the supervision start before the first frame
        TimestampNs nextAttemptAt{0};
        TimestampNs backoffNs{0};
    };

    void run();
    void enterDown(Channel& ch, TimestampNs now);
    static bool attemptReconnect(IVideoSource& camera, int channel);
    void scheduleNextAttempt(Channel& ch, TimestampNs now, bool ok);

    const IClock& clock_;
    const SupervisorConfig config_;
    EventHandler handler_;

    mutable std::mutex mutex_;  // guards channels_
    std::vector<Channel> channels_;
    bool initialized_{false};

    std::mutex lifecycleMutex_;
    std::condition_variable cv_;
    bool running_{false};
    std::thread thread_;
};

}  // namespace gmsl
