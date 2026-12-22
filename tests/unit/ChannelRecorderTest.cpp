#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <mutex>

#include "codec/X264Encoder.hpp"
#include "storage/ChannelRecorder.hpp"
#include "storage/H264SegmentFileWriter.hpp"
#include "support/H264Inspector.hpp"
#include "support/TestFrames.hpp"

using namespace gmsl;
using gmsl::test::makeFrame;

namespace {
constexpr TimestampNs kPeriod = 33'333'333;

/// Fake encoder: one packet per frame, keyframe on first frame after open() or when forced.
class FakeEncoder final : public IVideoEncoder {
public:
    explicit FakeEncoder(int& opens) : opens_(opens) {}
    void open(const EncoderSettings& s) override {
        ++opens_;
        lastSettings = s;
        open_ = true;
        first_ = true;
    }
    std::vector<EncodedPacket> encode(const VideoFrame& f, bool force) override {
        EncodedPacket p{{0, 0, 0, 1, 0x65}, f.captureTsNs / kNsPerUs, first_ || force};
        first_ = false;
        return {p};
    }
    std::vector<EncodedPacket> flush() override {
        open_ = false;
        return {};
    }
    bool isOpen() const override { return open_; }
    EncoderSettings lastSettings;

private:
    int& opens_;
    bool open_{false};
    bool first_{true};
};

struct WriterLog {
    std::mutex m;
    std::vector<std::string> events;
    std::vector<FrameRecord> records;
    void add(std::string e) {
        std::lock_guard lock(m);
        events.push_back(std::move(e));
    }
};

class FakeWriter final : public ISegmentWriter {
public:
    explicit FakeWriter(WriterLog& log) : log_(log) {}
    void open(const SegmentInfo& i) override {
        open_ = true;
        log_.add("open:" + std::to_string(i.index));
    }
    void write(const EncodedPacket& p, const FrameRecord& r) override {
        log_.add(p.keyframe ? "K" : "P");
        std::lock_guard lock(log_.m);
        log_.records.push_back(r);
    }
    void close() override {
        open_ = false;
        log_.add("close");
    }
    bool isOpen() const override { return open_; }
    std::uint64_t bytesWritten() const override { return 0; }

private:
    WriterLog& log_;
    bool open_{false};
};

EncodeJob frameJob(std::uint64_t setId, std::uint64_t segment, bool force = false) {
    return {EncodeJob::Kind::Frame, makeFrame(0, static_cast<TimestampNs>(setId) * kPeriod + kNsPerSec), setId, segment,
            force};
}
}  // namespace

TEST(ChannelRecorder, RotatesSegmentsAndReopensEncoder) {
    int opens = 0;
    WriterLog log;
    {
        ChannelRecorder rec(0, std::make_unique<FakeEncoder>(opens), EncoderSettings{}, std::make_unique<FakeWriter>(log), 8);
        rec.start();
        rec.submit(frameJob(0, 0));
        rec.submit(frameJob(1, 0));
        rec.submit(frameJob(2, 1));  // new segment index -> rotate
        rec.submit(frameJob(3, 1, /*force*/ true));
        rec.submit({EncodeJob::Kind::CloseSegment, {}, 0, 0, false});
        rec.submit(frameJob(4, 2));
        rec.stop();
        EXPECT_EQ(rec.stats().framesEncoded, 5u);
        EXPECT_EQ(rec.stats().segmentsClosed, 3u);
    }
    EXPECT_EQ(opens, 3) << "one encoder session per segment";
    const std::vector<std::string> expected = {"open:0", "K", "P", "close", "open:1", "K", "K",
                                               "close",  "open:2", "K", "close"};
    EXPECT_EQ(log.events, expected);
    ASSERT_EQ(log.records.size(), 5u);
    for (std::size_t i = 0; i < 5; ++i) EXPECT_EQ(log.records[i].setId, i) << "pts->record mapping";
}

TEST(ChannelRecorder, BitrateChangeAppliesAtNextSegment) {
    int opens = 0;
    WriterLog log;
    auto encoder = std::make_unique<FakeEncoder>(opens);
    FakeEncoder* raw = encoder.get();
    EncoderSettings s;
    s.bitrateKbps = 4000;
    ChannelRecorder rec(0, std::move(encoder), s, std::make_unique<FakeWriter>(log), 8);
    rec.start();
    rec.submit(frameJob(0, 0));
    rec.setBitrateKbps(1500);
    rec.submit(frameJob(1, 1));
    rec.stop();
    EXPECT_EQ(raw->lastSettings.bitrateKbps, 1500);
}

TEST(ChannelRecorder, RealEncoderSegmentsAreIndependentlyDecodable) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_recorder_test";
    std::filesystem::remove_all(dir);
    auto manifest = std::make_shared<SegmentManifest>(dir / "segments.csv");
    EncoderSettings s;
    s.threads = 1;
    s.keyintFrames = 1000;  // only segment starts should be IDR
    {
        ChannelRecorder rec(2, std::make_unique<X264Encoder>(), s, std::make_unique<H264SegmentFileWriter>(dir, manifest), 8);
        rec.start();
        for (std::uint64_t i = 0; i < 20; ++i)
            rec.submit({EncodeJob::Kind::Frame, makeFrame(2, static_cast<TimestampNs>(i) * kPeriod, 160, 120, i), i,
                        i / 10, false});
        rec.stop();
    }
    for (const char* name : {"ch2/ch2_seg000000.h264", "ch2/ch2_seg000001.h264"}) {
        const auto nals = gmsl::test::nalTypes(gmsl::test::readFile(dir / name));
        ASSERT_GE(nals.size(), 3u) << name;
        // Segment begins SPS, PPS (SEI allowed), then an IDR slice.
        EXPECT_EQ(nals[0], 7) << name;
        EXPECT_EQ(nals[1], 8) << name;
        const auto firstSlice = std::find_if(nals.begin(), nals.end(), [](int t) { return t == 1 || t == 5; });
        ASSERT_NE(firstSlice, nals.end());
        EXPECT_EQ(*firstSlice, 5) << name;
    }
    EXPECT_FALSE(std::filesystem::exists(dir / "ch2/ch2_seg000000.h264.part"));
    std::filesystem::remove_all(dir);
}

/// Regression: after an encode error the same segment index was re-opened and the
/// frames saved before the failure were overwritten.
TEST(ChannelRecorder, EncodeFailureKeepsFramesAlreadySaved) {
    struct FailsOnce final : IVideoEncoder {
        int count{0};
        bool isOpenFlag{false};
        void open(const EncoderSettings&) override { isOpenFlag = true; }
        std::vector<EncodedPacket> encode(const VideoFrame& f, bool) override {
            if (++count == 3) throw std::runtime_error("injected");
            return {EncodedPacket{{0, 0, 1, 0x65}, f.captureTsNs / kNsPerUs, true}};
        }
        std::vector<EncodedPacket> flush() override {
            isOpenFlag = false;
            return {};
        }
        bool isOpen() const override { return isOpenFlag; }
    };

    const auto dir = std::filesystem::temp_directory_path() / "gmsl_recorder_failure_test";
    std::filesystem::remove_all(dir);
    auto manifest = std::make_shared<SegmentManifest>(dir / "segments.csv");
    {
        ChannelRecorder rec(0, std::make_unique<FailsOnce>(), EncoderSettings{},
                            std::make_unique<H264SegmentFileWriter>(dir, manifest), 8);
        rec.start();
        for (std::uint64_t i = 0; i < 6; ++i) rec.submit(frameJob(i, 0));
        rec.stop();
        EXPECT_EQ(rec.stats().errors, 1u);
    }
    auto countFrames = [](const std::filesystem::path& p) {
        std::ifstream in(p);
        int lines = -1;  // header
        for (std::string line; std::getline(in, line);) ++lines;
        return lines;
    };
    EXPECT_EQ(countFrames(dir / "ch0/ch0_seg000000.frames.csv"), 2) << "frames before the failure survive";
    EXPECT_EQ(countFrames(dir / "ch0/ch0_seg000000_r1.frames.csv"), 3) << "recovery goes to a new file";
    std::filesystem::remove_all(dir);
}

/// Regression: a failure while closing the last segment was only logged, so the
/// collector exited with 0 although that segment was lost.
TEST(ChannelRecorder, FailureClosingTheLastSegmentIsCounted) {
    struct FailsToClose final : ISegmentWriter {
        void open(const SegmentInfo&) override {}
        void write(const EncodedPacket&, const FrameRecord&) override {}
        void close() override { throw std::runtime_error("disk full"); }
        bool isOpen() const override { return false; }
        std::uint64_t bytesWritten() const override { return 0; }
    };
    int opens = 0;
    ChannelRecorder rec(0, std::make_unique<FakeEncoder>(opens), EncoderSettings{}, std::make_unique<FailsToClose>(), 8);
    rec.start();
    rec.submit(frameJob(0, 0));
    rec.stop();
    EXPECT_EQ(rec.stats().errors, 1u);
    EXPECT_NO_THROW(rec.finished().get()) << "a write error is counted, not fatal to the thread";
}
