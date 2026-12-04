#include <gtest/gtest.h>

#include <filesystem>
#include <thread>

#include <fstream>

#include "storage/RecentSegments.hpp"
#include "storage/SegmentRetention.hpp"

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

/// Regression: the status report listed files the storage limit had already deleted.
TEST(RecentSegments, FilesDeletedByTheStorageLimitLeaveTheList) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "gmsl_recent_retention_test";
    const auto old = fs::temp_directory_path() / "gmsl_recent_retention_old";
    fs::remove_all(root);
    fs::remove_all(old);
    const auto make = [](const fs::path& base, std::uint64_t index) {
        SegmentEntry e = segment(0, index, 400);
        fs::create_directories(base / "ch0");
        std::ofstream(base / e.file) << "x";
        return e;
    };
    {
        SegmentManifest m(old / "segments.csv");
        m.append(make(old, 0));  // same file name as segment 0 of the current run
    }
    RecentSegments recent(8);
    SegmentRetention retention(root, {1000, 0});
    retention.onDeleted([&](const SegmentEntry& e) { recent.remove(e.file); });
    retention.addPreviousRun(old);
    for (std::uint64_t i = 0; i < 3; ++i) {
        const SegmentEntry e = make(root, i);
        recent.add(e);
        retention.onSegmentClosed(e);
        if (i == 1) {
            // 1200 bytes: the old run's segment 0 goes. It has the same name as the
            // current run's segment 0, which must stay on the list.
            EXPECT_FALSE(fs::exists(old));
            EXPECT_EQ(recent.snapshot().recent.size(), 2u);
        }
    }
    // 1200 bytes again: now the current run's segment 0 goes.
    const auto s = recent.snapshot();
    ASSERT_EQ(s.recent.size(), 2u);
    EXPECT_EQ(s.recent[0].index, 1u);
    EXPECT_EQ(s.recent[1].index, 2u);
    EXPECT_FALSE(fs::exists(root / "ch0/seg0.h264"));
    EXPECT_EQ(s.filesClosed, 3u) << "totals count what was saved";
    fs::remove_all(root);
    fs::remove_all(old);
}
