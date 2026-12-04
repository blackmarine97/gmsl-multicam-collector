#include "core/PeriodicTask.hpp"

#include <stdexcept>

#include "core/Logger.hpp"

namespace gmsl {

PeriodicTask::PeriodicTask(std::string name, std::chrono::milliseconds interval, std::function<void()> task)
    : name_(std::move(name)), interval_(interval), task_(std::move(task)) {
    if (interval <= std::chrono::milliseconds::zero()) throw std::invalid_argument(name_ + ": interval must be > 0");
    if (!task_) throw std::invalid_argument(name_ + ": no task");
}

PeriodicTask::~PeriodicTask() { stop(); }

void PeriodicTask::start() {
    std::lock_guard lock(mutex_);
    if (running_) return;
    running_ = true;
    thread_ = std::thread(&PeriodicTask::run, this);
}

void PeriodicTask::stop() {
    {
        std::lock_guard lock(mutex_);
        if (!running_) return;
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void PeriodicTask::run() {
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            if (cv_.wait_for(lock, interval_, [&] { return !running_; })) return;
        }
        try {
            task_();
        } catch (const std::exception& e) {
            LOG_ERROR(name_.c_str(), "periodic task failed: " << e.what());
        }
    }
}

}  // namespace gmsl
