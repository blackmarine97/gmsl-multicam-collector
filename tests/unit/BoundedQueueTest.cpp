#include <gtest/gtest.h>

#include <atomic>
#include <numeric>
#include <thread>
#include <vector>

#include "core/BoundedQueue.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

TEST(BoundedQueue, FifoOrder) {
    BoundedQueue<int> q(4);
    for (int i = 0; i < 4; ++i) EXPECT_EQ(q.push(i), PushResult::Ok);
    for (int i = 0; i < 4; ++i) EXPECT_EQ(q.pop().value(), i);
}

TEST(BoundedQueue, DropOldestKeepsNewestAndCounts) {
    BoundedQueue<int> q(3, OverflowPolicy::DropOldest);
    for (int i = 0; i < 5; ++i) q.push(i);
    EXPECT_EQ(q.droppedCount(), 2u);
    EXPECT_EQ(q.pop().value(), 2);
    EXPECT_EQ(q.pop().value(), 3);
    EXPECT_EQ(q.pop().value(), 4);
}

TEST(BoundedQueue, DropNewestRejects) {
    BoundedQueue<int> q(1, OverflowPolicy::DropNewest);
    EXPECT_EQ(q.push(1), PushResult::Ok);
    EXPECT_EQ(q.push(2), PushResult::Rejected);
    EXPECT_EQ(q.pop().value(), 1);
}

TEST(BoundedQueue, BlockPolicyWaitsForConsumer) {
    BoundedQueue<int> q(1, OverflowPolicy::Block);
    q.push(1);
    std::atomic<bool> pushed{false};
    std::thread producer([&] {
        q.push(2);
        pushed = true;
    });
    std::this_thread::sleep_for(50ms);
    EXPECT_FALSE(pushed.load()) << "producer must block while queue is full";
    EXPECT_EQ(q.pop().value(), 1);
    producer.join();
    EXPECT_TRUE(pushed.load());
    EXPECT_EQ(q.pop().value(), 2);
}

TEST(BoundedQueue, CloseDrainsRemainingThenReturnsNullopt) {
    BoundedQueue<int> q(4);
    q.push(7);
    q.close();
    EXPECT_EQ(q.push(8), PushResult::Closed);
    EXPECT_EQ(q.pop().value(), 7);
    EXPECT_FALSE(q.pop().has_value());
    EXPECT_TRUE(q.isFinished());
}

TEST(BoundedQueue, CloseUnblocksWaitingConsumer) {
    BoundedQueue<int> q(4);
    std::thread consumer([&] { EXPECT_FALSE(q.pop().has_value()); });
    std::this_thread::sleep_for(20ms);
    q.close();
    consumer.join();
}

TEST(BoundedQueue, PopForTimesOut) {
    BoundedQueue<int> q(4);
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_FALSE(q.popFor(30ms).has_value());
    EXPECT_GE(std::chrono::steady_clock::now() - t0, 25ms);
}

TEST(BoundedQueue, MultiProducerSingleConsumerLosesNothing) {
    constexpr int kProducers = 4;
    constexpr int kPerProducer = 10'000;
    BoundedQueue<int> q(16, OverflowPolicy::Block);
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p)
        producers.emplace_back([&, p] {
            for (int i = 0; i < kPerProducer; ++i) q.push(p * kPerProducer + i);
        });
    long long sum = 0;
    int count = 0;
    std::thread consumer([&] {
        while (auto v = q.pop()) {
            sum += *v;
            ++count;
        }
    });
    for (auto& t : producers) t.join();
    q.close();
    consumer.join();
    const long long n = kProducers * kPerProducer;
    EXPECT_EQ(count, n);
    EXPECT_EQ(sum, n * (n - 1) / 2);
    EXPECT_LE(q.highWatermark(), 16u);
}
