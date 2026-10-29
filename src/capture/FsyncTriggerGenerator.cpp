#include "capture/FsyncTriggerGenerator.hpp"

#include <stdexcept>

namespace gmsl {
namespace {
TimestampNs periodFor(double fps) { return static_cast<TimestampNs>(static_cast<double>(kNsPerSec) / fps); }
}  // namespace

FsyncTriggerGenerator::FsyncTriggerGenerator(const IClock& clock, double fps) : clock_(clock), fps_(fps) {
    if (fps <= 0.0) throw std::invalid_argument("FSYNC fps must be positive");
}

FsyncTriggerGenerator::~FsyncTriggerGenerator() { stop(); }

void FsyncTriggerGenerator::start() {
    std::lock_guard lock(mutex_);
    if (running_) return;
    running_ = true;
    thread_ = std::thread(&FsyncTriggerGenerator::run, this);
}

void FsyncTriggerGenerator::stop() {
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;  // also releases waiters if the trigger never started
        if (!running_) {
            cv_.notify_all();
            return;
        }
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void FsyncTriggerGenerator::setFrameRate(double fps) {
    if (fps <= 0.0) throw std::invalid_argument("FSYNC fps must be positive");
    fps_.store(fps);
}

std::uint64_t FsyncTriggerGenerator::pulseCount() const {
    std::lock_guard lock(mutex_);
    return latest_.index;
}

std::optional<TriggerEvent> FsyncTriggerGenerator::waitNext(std::uint64_t lastSeenIndex) {
    std::unique_lock lock(mutex_);
    // Waits on `stopped_`, not `!running_`: cameras are started before the
    // trigger and must block until the first pulse, not exit.
    cv_.wait(lock, [&] { return stopped_ || latest_.index > lastSeenIndex; });
    if (stopped_) return std::nullopt;
    // A camera thread that was descheduled catches up pulse by pulse (like
    // dequeuing filled V4L2 buffers) as long as the pulse is still in history.
    for (const auto& event : history_)
        if (event.index > lastSeenIndex) return event;
    return latest_;
}

void FsyncTriggerGenerator::run() {
    // First pulse a little in the future so all cameras are already waiting.
    TimestampNs next = clock_.now() + 5 * kNsPerMs;
    for (;;) {
        clock_.sleepUntil(next);
        {
            std::lock_guard lock(mutex_);
            if (!running_) return;
            latest_ = TriggerEvent{latest_.index + 1, next};
            history_.push_back(latest_);
            if (history_.size() > kHistoryDepth) history_.pop_front();
        }
        cv_.notify_all();
        next += periodFor(fps_.load());
    }
}

}  // namespace gmsl
