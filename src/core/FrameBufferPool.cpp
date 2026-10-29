#include "core/FrameBufferPool.hpp"

namespace gmsl {

std::shared_ptr<FrameBufferPool> FrameBufferPool::create(std::size_t bufferSize, std::size_t preallocate,
                                                         std::size_t maxRetained) {
    // Private constructor -> cannot use make_shared.
    return std::shared_ptr<FrameBufferPool>(new FrameBufferPool(bufferSize, preallocate, maxRetained));
}

FrameBufferPool::FrameBufferPool(std::size_t bufferSize, std::size_t preallocate, std::size_t maxRetained)
    : bufferSize_(bufferSize), maxRetained_(maxRetained) {
    free_.reserve(preallocate);
    for (std::size_t i = 0; i < preallocate; ++i) {
        free_.push_back(std::make_unique<Buffer>(bufferSize_));
        ++allocations_;
    }
}

std::shared_ptr<FrameBufferPool::Buffer> FrameBufferPool::acquire() {
    std::unique_ptr<Buffer> buffer;
    {
        std::lock_guard lock(mutex_);
        if (!free_.empty()) {
            buffer = std::move(free_.back());
            free_.pop_back();
        } else {
            ++allocations_;
        }
    }
    if (!buffer) buffer = std::make_unique<Buffer>(bufferSize_);

    std::weak_ptr<FrameBufferPool> weakPool = weak_from_this();
    return std::shared_ptr<Buffer>(buffer.release(), [weakPool](Buffer* b) {
        if (auto pool = weakPool.lock()) {
            pool->release(b);
        } else {
            delete b;
        }
    });
}

void FrameBufferPool::release(Buffer* buffer) {
    std::unique_ptr<Buffer> owned(buffer);
    std::lock_guard lock(mutex_);
    if (free_.size() < maxRetained_) free_.push_back(std::move(owned));
}

std::size_t FrameBufferPool::available() const {
    std::lock_guard lock(mutex_);
    return free_.size();
}

std::uint64_t FrameBufferPool::totalAllocations() const {
    std::lock_guard lock(mutex_);
    return allocations_;
}

}  // namespace gmsl
