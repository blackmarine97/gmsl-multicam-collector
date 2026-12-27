#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>

#include "codec/X264Encoder.hpp"
#include "storage/ChannelRecorder.hpp"
#include "storage/Mp4SegmentFileWriter.hpp"
#include "support/H264Inspector.hpp"
#include "support/TestFrames.hpp"

using namespace gmsl;
using gmsl::test::makeFrame;
using gmsl::test::readFile;

namespace {
constexpr TimestampNs kPeriod = 33'333'333;

std::uint32_t be32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return (std::uint32_t{b[at]} << 24) | (std::uint32_t{b[at + 1]} << 16) | (std::uint32_t{b[at + 2]} << 8) | b[at + 3];
}

/// Top-level box type -> offset of its header. A size that does not add up fails the test.
std::map<std::string, std::size_t> topLevelBoxes(const std::vector<std::uint8_t>& b) {
    std::map<std::string, std::size_t> boxes;
    std::size_t at = 0;
    while (at + 8 <= b.size()) {
        std::uint64_t size = be32(b, at);
        boxes[std::string(reinterpret_cast<const char*>(&b[at + 4]), 4)] = at;
        if (size == 1) size = (std::uint64_t{be32(b, at + 8)} << 32) | be32(b, at + 12);
        EXPECT_GE(size, 8u);
        if (size < 8) break;
        at += size;
    }
    EXPECT_EQ(at, b.size()) << "boxes must exactly cover the file";
    return boxes;
}

/// Offset of the first occurrence of a 4-character box type at or after `from`.
std::size_t findBox(const std::vector<std::uint8_t>& b, const char* type, std::size_t from = 0) {
    const auto it = std::search(b.begin() + static_cast<std::ptrdiff_t>(from), b.end(), type, type + 4);
    return it == b.end() ? std::string::npos : static_cast<std::size_t>(it - b.begin()) - 4;
}
}  // namespace

TEST(SplitAnnexB, HandlesThreeAndFourByteStartCodes) {
    const std::vector<std::uint8_t> d = {0, 0, 0, 1, 0x67, 0xAA, 0, 0, 1, 0x68, 0xBB, 0xCC, 0, 0, 0, 1, 0x65};
    const auto nals = splitAnnexB(d);
    ASSERT_EQ(nals.size(), 3u);
    EXPECT_EQ(d[nals[0].first], 0x67);
    EXPECT_EQ(nals[0].second, 2u);
    EXPECT_EQ(d[nals[1].first], 0x68);
    EXPECT_EQ(nals[1].second, 3u) << "zero_byte of the next start code is not payload";
    EXPECT_EQ(d[nals[2].first], 0x65);
    EXPECT_EQ(nals[2].second, 1u);
    EXPECT_TRUE(splitAnnexB({}).empty());
    EXPECT_TRUE(splitAnnexB({1, 2, 3, 4}).empty());
}

TEST(Mp4Writer, RealEncoderProducesAWellFormedFile) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_mp4_test";
    std::filesystem::remove_all(dir);
    auto manifest = std::make_shared<SegmentManifest>(dir / "segments.csv");
    EncoderSettings s;
    s.threads = 1;
    s.keyintFrames = 10;
    constexpr std::uint64_t kFrames = 25;
    {
        ChannelRecorder rec(1, std::make_unique<X264Encoder>(), s, std::make_unique<Mp4SegmentFileWriter>(dir, manifest), 8);
        rec.start();
        for (std::uint64_t i = 0; i < kFrames; ++i)
            rec.submit({EncodeJob::Kind::Frame, makeFrame(1, kNsPerSec + static_cast<TimestampNs>(i) * kPeriod, 160, 120, i), i, 0, false});
        rec.stop();
    }
    const auto file = readFile(dir / "ch1/ch1_seg000000.mp4");
    ASSERT_FALSE(file.empty());
    const auto boxes = topLevelBoxes(file);
    EXPECT_TRUE(boxes.count("ftyp"));
    EXPECT_TRUE(boxes.count("mdat"));
    EXPECT_TRUE(boxes.count("moov"));
    EXPECT_FALSE(boxes.count("moof")) << "a closed file is an ordinary MP4";

    const auto stsz = findBox(file, "stsz", boxes.at("moov"));
    ASSERT_NE(stsz, std::string::npos);
    EXPECT_EQ(be32(file, stsz + 16), kFrames) << "one sample per frame";

    const auto stss = findBox(file, "stss", boxes.at("moov"));
    ASSERT_NE(stss, std::string::npos);
    EXPECT_EQ(be32(file, stss + 12), 3u) << "keyframes at 1, 11, 21";
    EXPECT_EQ(be32(file, stss + 16), 1u) << "first sample is a keyframe";

    EXPECT_NE(findBox(file, "avcC", boxes.at("moov")), std::string::npos);
    EXPECT_EQ(findBox(file, "ctts", boxes.at("moov")), std::string::npos) << "no reordering with zerolatency";

    // 30 fps at a 90 kHz timescale: stts is one run of constant-ish durations.
    const auto stts = findBox(file, "stts", boxes.at("moov"));
    ASSERT_NE(stts, std::string::npos);
    std::uint64_t counted = 0;
    const std::uint32_t runs = be32(file, stts + 12);
    for (std::uint32_t r = 0; r < runs; ++r) {
        counted += be32(file, stts + 16 + r * 8);
        EXPECT_NEAR(be32(file, stts + 20 + r * 8), 3000u, 2u);
    }
    EXPECT_EQ(counted, kFrames);

    EXPECT_TRUE(std::filesystem::exists(dir / "ch1/ch1_seg000000.frames.csv"));
    EXPECT_FALSE(std::filesystem::exists(dir / "ch1/ch1_seg000000.mp4.part"));
    std::filesystem::remove_all(dir);
}

TEST(Mp4Writer, ReorderedPacketsGetCompositionOffsets) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_mp4_reorder_test";
    std::filesystem::remove_all(dir);
    {
        Mp4SegmentFileWriter w(dir, nullptr);
        w.open({0, 0, 0, 16, 16});
        const std::vector<std::uint8_t> idr = {0, 0, 0, 1, 0x67, 0x64, 0, 0x1F, 0, 0, 0, 1, 0x68, 0xEE, 0, 0, 0, 1, 0x65, 0x88};
        const std::vector<std::uint8_t> slice = {0, 0, 0, 1, 0x41, 0x9A};
        // Decode order I P B, as an encoder with B-frames emits them.
        w.write({idr, 1'000'000, true}, {});
        w.write({slice, 1'066'666, false}, {});
        w.write({slice, 1'033'333, false}, {});
        w.close();
    }
    const auto file = readFile(dir / "ch0/ch0_seg000000.mp4");
    const auto boxes = topLevelBoxes(file);
    EXPECT_NE(findBox(file, "ctts", boxes.at("moov")), std::string::npos);
    std::filesystem::remove_all(dir);
}

TEST(Mp4Writer, EmptySegmentStillClosesCleanly) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_mp4_empty_test";
    std::filesystem::remove_all(dir);
    {
        Mp4SegmentFileWriter w(dir, nullptr);
        w.open({0, 0, 0, 16, 16});
        EXPECT_NO_THROW(w.close());
    }
    EXPECT_TRUE(std::filesystem::exists(dir / "ch0/ch0_seg000000.mp4"));
    std::filesystem::remove_all(dir);
}

namespace {
const std::vector<std::uint8_t> kIdr = {0, 0, 0, 1, 0x67, 0x64, 0, 0x1F, 0, 0, 0, 1, 0x68, 0xEE, 0, 0, 0, 1, 0x65, 0x88};

/// The n-th packet of a 30 fps stream with a keyframe every second. The slice carries n.
EncodedPacket packetAt(int n) {
    const auto id = static_cast<std::uint8_t>(n + 1);
    std::vector<std::uint8_t> data = n % 30 == 0 ? kIdr : std::vector<std::uint8_t>{0, 0, 0, 1, 0x41, 0x9A};
    data.push_back(id);
    return {data, 1'000'000 + n * 1'000'000LL / 30, n % 30 == 0};
}

/// Samples per moof, and the decode time each one starts at.
std::vector<std::pair<std::uint32_t, std::uint64_t>> fragments(const std::vector<std::uint8_t>& b) {
    std::vector<std::pair<std::uint32_t, std::uint64_t>> found;
    for (std::size_t at = findBox(b, "moof"); at != std::string::npos; at = findBox(b, "moof", at + 8)) {
        const auto tfdt = findBox(b, "tfdt", at);
        found.emplace_back(be32(b, findBox(b, "trun", at) + 12),
                           (std::uint64_t{be32(b, tfdt + 12)} << 32) | be32(b, tfdt + 16));
    }
    return found;
}
}  // namespace

/// What a crash leaves behind is the .part file as it is on disk before close().
TEST(Mp4Writer, UnclosedFileIsPlayableUpToTheLastFragment) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_mp4_crash_test";
    std::filesystem::remove_all(dir);
    Mp4SegmentFileWriter w(dir, nullptr);
    w.open({0, 0, 0, 16, 16});
    for (int n = 0; n < 75; ++n) w.write(packetAt(n), {});

    const auto file = readFile(dir / "ch0/ch0_seg000000.mp4.part");
    const auto boxes = topLevelBoxes(file);
    ASSERT_TRUE(boxes.count("moov")) << "readable without close()";
    EXPECT_LT(boxes.at("moov"), boxes.at("moof"));
    EXPECT_NE(findBox(file, "mvex", boxes.at("moov")), std::string::npos);
    EXPECT_NE(findBox(file, "avcC", boxes.at("moov")), std::string::npos);
    const auto found = fragments(file);
    ASSERT_EQ(found.size(), 2u) << "one per second; the last half second is still in memory";
    EXPECT_EQ(found[0], (std::pair<std::uint32_t, std::uint64_t>{30, 0}));
    EXPECT_EQ(found[1], (std::pair<std::uint32_t, std::uint64_t>{30, 90'000}));

    const auto csv = readFile(dir / "ch0/ch0_seg000000.frames.csv.part");
    EXPECT_GE(std::count(csv.begin(), csv.end(), '\n'), 61) << "their capture times are on disk too";
    w.close();
    std::filesystem::remove_all(dir);
}

TEST(Mp4Writer, ClosedFileIndexesTheSamplesOfEveryFragment) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_mp4_index_test";
    std::filesystem::remove_all(dir);
    constexpr int kCount = 75;
    {
        Mp4SegmentFileWriter w(dir, nullptr);
        w.open({0, 0, 0, 16, 16});
        for (int n = 0; n < kCount; ++n) w.write(packetAt(n), {});
        w.close();
    }
    const auto file = readFile(dir / "ch0/ch0_seg000000.mp4");
    const auto boxes = topLevelBoxes(file);
    EXPECT_EQ(boxes.size(), 3u) << "ftyp, mdat, moov";
    const auto stsz = findBox(file, "stsz", boxes.at("moov"));
    const auto co64 = findBox(file, "co64", boxes.at("moov"));
    ASSERT_EQ(be32(file, co64 + 12), static_cast<std::uint32_t>(kCount));
    for (std::uint32_t n = 0; n < kCount; ++n) {
        const std::uint32_t size = be32(file, stsz + 20 + n * 4);
        const std::uint32_t offset = be32(file, co64 + 20 + n * 8);
        ASSERT_EQ(be32(file, offset), size - 4) << "sample " << n << " starts with its NAL length";
        EXPECT_EQ(file[offset + 4], n % 30 == 0 ? 0x65 : 0x41);
        EXPECT_EQ(file[offset + size - 1], n + 1) << "and is the packet written n-th";
    }
    std::filesystem::remove_all(dir);
}
