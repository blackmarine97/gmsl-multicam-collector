#pragma once

#include <exception>
#include <future>
#include <thread>
#include <utility>

namespace gmsl {

/// A pipeline stage's thread whose outcome is a future: the value when the stage
/// ran to its end, or the exception that ended it. An exception leaving a plain
/// std::thread calls std::terminate and would take the open recordings with it;
/// here the owner sees it, stops the other stages in order and reports it.
class StageThread {
public:
    StageThread() = default;
    ~StageThread() { join(); }
    StageThread(const StageThread&) = delete;
    StageThread& operator=(const StageThread&) = delete;

    /// Call once.
    template <typename Body>
    void start(Body body) {
        std::promise<void> outcome;
        finished_ = outcome.get_future().share();
        thread_ = std::thread([body = std::move(body), outcome = std::move(outcome)]() mutable {
            try {
                body();
                outcome.set_value();
            } catch (...) {
                outcome.set_exception(std::current_exception());
            }
        });
    }

    /// Waits for the end. Does not throw the stage's exception: see finished().
    void join() {
        if (thread_.joinable()) thread_.join();
    }

    /// Ready once the stage has ended; get() rethrows what ended it. Invalid before start().
    std::shared_future<void> finished() const { return finished_; }

private:
    std::shared_future<void> finished_;
    std::thread thread_;
};

}  // namespace gmsl
