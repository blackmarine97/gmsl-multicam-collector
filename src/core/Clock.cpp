#include "core/Clock.hpp"

#include <chrono>
#include <thread>

namespace gmsl {

TimestampNs SteadyClock::now() const {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void SteadyClock::sleepUntil(TimestampNs deadline) const {
    std::this_thread::sleep_until(
        std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadline)));
}

TimestampNs ManualClock::now() const {
    std::lock_guard lock(mutex_);
    return now_;
}

void ManualClock::sleepUntil(TimestampNs deadline) const {
    std::unique_lock lock(mutex_);
    cv_.wait(lock, [&] { return now_ >= deadline; });
}

void ManualClock::set(TimestampNs t) {
    {
        std::lock_guard lock(mutex_);
        now_ = t;
    }
    cv_.notify_all();
}

void ManualClock::advance(TimestampNs delta) {
    {
        std::lock_guard lock(mutex_);
        now_ += delta;
    }
    cv_.notify_all();
}

}  // namespace gmsl
