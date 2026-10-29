#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>

namespace gmsl {

/// What a full queue does with a new item.
///  - Block:      producer waits (lossless back-pressure).
///  - DropOldest: evict the oldest item (real-time sources: freshest data wins).
///  - DropNewest: reject the new item.
enum class OverflowPolicy { Block, DropOldest, DropNewest };

enum class PushResult { Ok, DroppedOldest, Rejected, Closed };

/// Thread-safe bounded FIFO used between every Producer/Consumer pair in the
/// pipeline. close() wakes everybody; consumers keep draining remaining items
/// and then receive std::nullopt, so shutdown never loses queued work.
template <typename T>
class BoundedQueue {
public:
    explicit BoundedQueue(std::size_t capacity, OverflowPolicy policy = OverflowPolicy::Block)
        : capacity_(std::max<std::size_t>(capacity, 1)), policy_(policy) {}

    BoundedQueue(const BoundedQueue&) = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;

    PushResult push(T item) {
        std::unique_lock lock(mutex_);
        if (closed_) return PushResult::Closed;

        PushResult result = PushResult::Ok;
        if (items_.size() >= capacity_) {
            switch (policy_) {
                case OverflowPolicy::Block:
                    notFull_.wait(lock, [&] { return closed_ || items_.size() < capacity_; });
                    if (closed_) return PushResult::Closed;
                    break;
                case OverflowPolicy::DropOldest:
                    items_.pop_front();
                    ++dropped_;
                    result = PushResult::DroppedOldest;
                    break;
                case OverflowPolicy::DropNewest:
                    ++dropped_;
                    return PushResult::Rejected;
            }
        }
        items_.push_back(std::move(item));
        highWatermark_ = std::max(highWatermark_, items_.size());
        lock.unlock();
        notEmpty_.notify_one();
        return result;
    }

    /// Blocks until an item is available. nullopt only after close() and drain.
    std::optional<T> pop() {
        std::unique_lock lock(mutex_);
        notEmpty_.wait(lock, [&] { return closed_ || !items_.empty(); });
        return takeFrontLocked(lock);
    }

    /// Like pop() but gives up after `timeout` (returns nullopt).
    template <typename Rep, typename Period>
    std::optional<T> popFor(std::chrono::duration<Rep, Period> timeout) {
        std::unique_lock lock(mutex_);
        notEmpty_.wait_for(lock, timeout, [&] { return closed_ || !items_.empty(); });
        return takeFrontLocked(lock);
    }

    std::optional<T> tryPop() {
        std::unique_lock lock(mutex_);
        return takeFrontLocked(lock);
    }

    void close() {
        {
            std::lock_guard lock(mutex_);
            closed_ = true;
        }
        notEmpty_.notify_all();
        notFull_.notify_all();
    }

    bool isClosed() const {
        std::lock_guard lock(mutex_);
        return closed_;
    }
    /// True once closed and fully drained: the consumer can exit.
    bool isFinished() const {
        std::lock_guard lock(mutex_);
        return closed_ && items_.empty();
    }
    std::size_t size() const {
        std::lock_guard lock(mutex_);
        return items_.size();
    }
    std::size_t capacity() const { return capacity_; }
    std::uint64_t droppedCount() const {
        std::lock_guard lock(mutex_);
        return dropped_;
    }
    std::size_t highWatermark() const {
        std::lock_guard lock(mutex_);
        return highWatermark_;
    }

private:
    std::optional<T> takeFrontLocked(std::unique_lock<std::mutex>& lock) {
        if (items_.empty()) return std::nullopt;
        T item = std::move(items_.front());
        items_.pop_front();
        lock.unlock();
        notFull_.notify_one();
        return item;
    }

    mutable std::mutex mutex_;
    std::condition_variable notEmpty_;
    std::condition_variable notFull_;
    std::deque<T> items_;
    const std::size_t capacity_;
    const OverflowPolicy policy_;
    bool closed_{false};
    std::uint64_t dropped_{0};
    std::size_t highWatermark_{0};
};

}  // namespace gmsl
