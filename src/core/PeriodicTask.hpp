#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace gmsl {

/// Runs `task` on its own thread every `interval` until stop(). The first run is
/// one interval after start(), then on a fixed grid: how long a run takes does
/// not shift the next one. A run longer than the interval skips the ticks it
/// overran. An exception from the task is logged and the schedule goes on: a
/// failing side job must not stop.
class PeriodicTask {
public:
    PeriodicTask(std::string name, std::chrono::milliseconds interval, std::function<void()> task);
    ~PeriodicTask();
    PeriodicTask(const PeriodicTask&) = delete;
    PeriodicTask& operator=(const PeriodicTask&) = delete;

    void start();
    /// Wakes the thread and joins; a run in progress finishes first.
    void stop();

private:
    void run();

    const std::string name_;
    const std::chrono::milliseconds interval_;
    const std::function<void()> task_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool running_{false};
    std::thread thread_;
};

}  // namespace gmsl
