#include <gtest/gtest.h>

#include <filesystem>
#include <thread>

#include "storage/RecentSegments.hpp"

using namespace gmsl;

namespace {
SegmentEntry segment(int channel, std::uint64_t index, std::uint64_t bytes) {
    SegmentEntry e;
    e.channel = channel;
    e.index = index;
    e.file = "ch" + std::to_string(channel) + "/seg" + std::to_string(index) + ".h264";
    e.bytes = bytes;
    return e;
}
}  // namespace

TEST(RecentSegments, KeepsNewestEntriesButCountsAll) {
    RecentSegments recent(3);
    for (std::uint64_t i = 0; i < 5; ++i) recent.add(segment(0, i, 100));
    const auto s = recent.snapshot();
    EXPECT_EQ(s.filesClosed, 5u);
    EXPECT_EQ(s.bytesClosed, 500u);
    ASSERT_EQ(s.recent.size(), 3u);
    EXPECT_EQ(s.recent.front().index, 2u) << "oldest kept first";
    EXPECT_EQ(s.recent.back().index, 4u);
}

TEST(RecentSegments, RejectsZeroCapacity) { EXPECT_THROW(RecentSegments(0), std::invalid_argument); }

TEST(RecentSegments, ConcurrentWritersLoseNothing) {
    RecentSegments recent(8);
    std::vector<std::thread> writers;
    for (int ch = 0; ch < 4; ++ch)
        writers.emplace_back([&, ch] {
            for (std::uint64_t i = 0; i < 1000; ++i) recent.add(segment(ch, i, 1));
        });
    for (auto& t : writers) t.join();
    const auto s = recent.snapshot();
    EXPECT_EQ(s.filesClosed, 4000u);
    EXPECT_EQ(s.recent.size(), 8u);
}

TEST(RecentSegments, ManifestFeedsEveryListener) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_recent_segments_test";
    std::filesystem::remove_all(dir);
    SegmentManifest manifest(dir / "segments.csv");
    RecentSegments recent(4);
    int other = 0;
    manifest.onAppend([&](const SegmentEntry& e) { recent.add(e); });
    manifest.onAppend([&](const SegmentEntry&) { ++other; });
    manifest.append(segment(1, 7, 42));
    EXPECT_EQ(other, 1) << "a second listener must not replace the first";
    ASSERT_EQ(recent.snapshot().recent.size(), 1u);
    EXPECT_EQ(recent.snapshot().recent[0].file, "ch1/seg7.h264");
    std::filesystem::remove_all(dir);
}
