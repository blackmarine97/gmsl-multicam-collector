#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace gmsl {

/// Recycles fixed-size frame buffers. A 2MP I420 frame is ~3 MB; at 4ch x 30fps
/// allocating fresh buffers would mean ~370 MB/s of malloc/free and page faults.
///
/// acquire() returns a shared_ptr whose deleter hands the buffer back to the pool,
/// so ownership flows naturally camera -> sync -> encoder and the last user
/// releases it. Buffers outliving the pool are simply freed.
class FrameBufferPool : public std::enable_shared_from_this<FrameBufferPool> {
public:
    using Buffer = std::vector<std::uint8_t>;

    static std::shared_ptr<FrameBufferPool> create(std::size_t bufferSize, std::size_t preallocate,
                                                   std::size_t maxRetained);

    std::shared_ptr<Buffer> acquire();

    std::size_t bufferSize() const { return bufferSize_; }
    std::size_t available() const;
    std::uint64_t totalAllocations() const;

private:
    FrameBufferPool(std::size_t bufferSize, std::size_t preallocate, std::size_t maxRetained);
    void release(Buffer* buffer);

    const std::size_t bufferSize_;
    const std::size_t maxRetained_;
    mutable std::mutex mutex_;
    std::vector<std::unique_ptr<Buffer>> free_;
    std::uint64_t allocations_{0};
};

}  // namespace gmsl
