#include <gtest/gtest.h>

#include "core/FrameBufferPool.hpp"

using namespace gmsl;

TEST(FrameBufferPool, ReusesReleasedBuffers) {
    auto pool = FrameBufferPool::create(1024, 2, 8);
    EXPECT_EQ(pool->available(), 2u);
    const void* firstAddress = nullptr;
    {
        auto a = pool->acquire();
        firstAddress = a->data();
        EXPECT_EQ(a->size(), 1024u);
        EXPECT_EQ(pool->available(), 1u);
    }
    EXPECT_EQ(pool->available(), 2u);
    auto again = pool->acquire();
    EXPECT_EQ(again->data(), firstAddress) << "LIFO reuse keeps buffers cache-warm";
    EXPECT_EQ(pool->totalAllocations(), 2u);
}

TEST(FrameBufferPool, GrowsWhenExhaustedAndCapsRetention) {
    auto pool = FrameBufferPool::create(16, 0, 1);
    {
        auto a = pool->acquire();
        auto b = pool->acquire();
        EXPECT_EQ(pool->totalAllocations(), 2u);
    }
    EXPECT_EQ(pool->available(), 1u) << "only maxRetained buffers are kept";
}

TEST(FrameBufferPool, BufferMayOutlivePool) {
    std::shared_ptr<FrameBufferPool::Buffer> survivor;
    {
        auto pool = FrameBufferPool::create(16, 1, 4);
        survivor = pool->acquire();
    }
    (*survivor)[0] = 42;  // must not crash; deleter frees instead of returning to dead pool
    survivor.reset();
    SUCCEED();
}
