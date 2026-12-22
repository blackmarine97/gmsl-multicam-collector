#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "storage/AsyncSegmentWriter.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

namespace {
/// Logs every call with the thread it ran on; can be made slow or failing.
class RecordingWriter final : public ISegmentWriter {
public:
    struct Shared {
        std::mutex m;
        std::vector<std::string> ops;
        std::vector<std::thread::id> threads;
        std::atomic<int> failOnWrite{-1};  // 0-based write index (over the writer's lifetime) that throws
        std::atomic<bool> failOnOpen{false};
        std::chrono::milliseconds writeDelay{0};
        int writes{0};
        bool closed{false};

        std::vector<std::string> log() {
            std::lock_guard lock(m);
            return ops;
        }
    };
    explicit RecordingWriter(std::shared_ptr<Shared> s) : s_(std::move(s)) {}

    void open(const SegmentInfo& info) override {
        note("open" + std::to_string(info.index));
        if (s_->failOnOpen) throw std::runtime_error("disk full");
        open_ = true;
    }
    void write(const EncodedPacket& packet, const FrameRecord& record) override {
        std::this_thread::sleep_for(s_->writeDelay);
        int index = 0;
        {
            std::lock_guard lock(s_->m);
            index = s_->writes++;
        }
        note("w" + std::to_string(record.setId));
        if (index == s_->failOnWrite) throw std::runtime_error("write failed");
        bytes_ += packet.data.size();
    }
    void close() override {
        note("close");
        std::lock_guard lock(s_->m);
        s_->closed = true;
        open_ = false;
    }
    bool isOpen() const override { return open_; }
    std::uint64_t bytesWritten() const override { return bytes_; }

private:
    void note(const std::string& op) {
        std::lock_guard lock(s_->m);
        s_->ops.push_back(op);
        s_->threads.push_back(std::this_thread::get_id());
    }
    std::shared_ptr<Shared> s_;
    bool open_{false};
    std::uint64_t bytes_{0};
};

EncodedPacket packet(std::size_t bytes) {
    EncodedPacket p;
    p.data.assign(bytes, 0xAB);
    return p;
}
FrameRecord record(std::uint64_t setId) { return FrameRecord{setId, setId, 0}; }

struct Fixture {
    std::shared_ptr<RecordingWriter::Shared> inner = std::make_shared<RecordingWriter::Shared>();
    std::unique_ptr<AsyncSegmentWriter> writer =
        std::make_unique<AsyncSegmentWriter>(std::make_unique<RecordingWriter>(inner), 4);
};
}  // namespace

TEST(AsyncSegmentWriter, WritesOnItsOwnThreadInOrder) {
    Fixture f;
    f.writer->open(SegmentInfo{0, 7});
    for (std::uint64_t k = 0; k < 10; ++k) f.writer->write(packet(100), record(k));
    f.writer->close();

    const auto ops = f.inner->log();
    std::vector<std::string> expected{"open7"};
    for (int k = 0; k < 10; ++k) expected.push_back("w" + std::to_string(k));
    expected.push_back("close");
    EXPECT_EQ(ops, expected);
    std::lock_guard lock(f.inner->m);
    for (const auto& id : f.inner->threads) EXPECT_NE(id, std::this_thread::get_id()) << "disk I/O off the encoder thread";
    EXPECT_EQ(f.writer->bytesWritten(), 1000u);
    EXPECT_FALSE(f.writer->isOpen());
}

TEST(AsyncSegmentWriter, CloseReturnsOnlyWhenTheSegmentIsOnDisk) {
    Fixture f;
    f.inner->writeDelay = 5ms;
    f.writer->open(SegmentInfo{0, 0});
    for (std::uint64_t k = 0; k < 6; ++k) f.writer->write(packet(10), record(k));
    f.writer->close();
    // No sleep: close() waited on the storage thread's promise.
    std::lock_guard lock(f.inner->m);
    EXPECT_TRUE(f.inner->closed);
    EXPECT_EQ(f.inner->writes, 6);
}

TEST(AsyncSegmentWriter, StorageErrorIsRaisedOnTheCallerAndTheSegmentStillCloses) {
    Fixture f;
    f.inner->failOnWrite = 1;
    f.writer->open(SegmentInfo{0, 0});
    int raised = 0;
    for (std::uint64_t k = 0; k < 4; ++k) {
        try {
            f.writer->write(packet(10), record(k));
        } catch (const std::runtime_error&) {
            ++raised;
        }
    }
    try {
        f.writer->close();
    } catch (const std::runtime_error&) {
        ++raised;
    }
    EXPECT_EQ(raised, 1) << "reported once, on the next write() or on close()";
    // Writes after the failure never reach the broken file (whether they were
    // refused on the caller or skipped on the storage thread), but the segment is
    // still closed so what was written before the error is kept.
    EXPECT_EQ(f.inner->log(), (std::vector<std::string>{"open0", "w0", "w1", "close"}));

    // The next segment works normally.
    f.writer->open(SegmentInfo{0, 1});
    f.writer->write(packet(10), record(9));
    EXPECT_NO_THROW(f.writer->close());
    EXPECT_EQ(f.inner->log().back(), "close");
}

TEST(AsyncSegmentWriter, OpenErrorIsRaisedOnTheNextCall) {
    Fixture f;
    f.inner->failOnOpen = true;
    f.writer->open(SegmentInfo{0, 0});  // queued: the error comes later
    EXPECT_THROW(
        {
            f.writer->write(packet(10), record(0));
            f.writer->close();
        },
        std::runtime_error);
}

TEST(AsyncSegmentWriter, OpeningANewSegmentClosesThePreviousOne) {
    Fixture f;
    f.writer->open(SegmentInfo{0, 0});
    f.writer->write(packet(10), record(0));
    f.writer->open(SegmentInfo{0, 1});
    f.writer->close();
    EXPECT_EQ(f.inner->log(), (std::vector<std::string>{"open0", "w0", "close", "open1", "close"}));
}

TEST(AsyncSegmentWriter, DestructorClosesAnOpenSegment) {
    Fixture f;
    f.writer->open(SegmentInfo{0, 0});
    f.writer->write(packet(10), record(0));
    f.writer.reset();
    EXPECT_EQ(f.inner->log(), (std::vector<std::string>{"open0", "w0", "close"}));
}

TEST(AsyncSegmentWriter, WriteWithoutOpenIsAProgrammingError) {
    Fixture f;
    EXPECT_THROW(f.writer->write(packet(1), record(0)), std::logic_error);
    EXPECT_THROW(AsyncSegmentWriter(nullptr), std::invalid_argument);
}

TEST(AsyncSegmentWriter, CloseThrowsTheErrorOfTheWritesItWaitedFor) {
    Fixture f;
    f.inner->failOnWrite = 0;
    f.inner->writeDelay = 20ms;  // still writing when close() is called
    f.writer->open(SegmentInfo{0, 0});
    f.writer->write(packet(10), record(0));
    EXPECT_THROW(f.writer->close(), std::runtime_error);
    f.writer->open(SegmentInfo{0, 1});
    EXPECT_NO_THROW(f.writer->close()) << "reported once";
}
