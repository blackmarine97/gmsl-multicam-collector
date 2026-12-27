#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "storage/SegmentRetention.hpp"

using namespace gmsl;
namespace fs = std::filesystem;

namespace {
struct Fixture {
    fs::path root;
    explicit Fixture(const std::string& name) : root(fs::temp_directory_path() / name) {
        fs::remove_all(root);
        fs::create_directories(root);
    }
    ~Fixture() { fs::remove_all(root); }

    SegmentEntry segment(int channel, std::uint64_t index, std::uint64_t bytes) {
        const std::string dir = "ch" + std::to_string(channel);
        fs::create_directories(root / dir);
        const std::string stem = dir + "_seg" + std::to_string(index);
        std::ofstream(root / dir / (stem + ".h264")) << "x";
        std::ofstream(root / dir / (stem + ".frames.csv")) << "x";
        SegmentEntry e;
        e.channel = channel;
        e.index = index;
        e.bytes = bytes;
        e.file = dir + "/" + stem + ".h264";
        return e;
    }
    bool exists(const std::string& relative) const { return fs::exists(root / relative); }
};
}  // namespace

TEST(SegmentRetention, UnderTheLimitNothingIsDeleted) {
    Fixture f("gmsl_retention_under");
    SegmentRetention r(f.root, {1000, 0});
    r.onSegmentClosed(f.segment(0, 0, 400));
    r.onSegmentClosed(f.segment(0, 1, 400));
    EXPECT_TRUE(f.exists("ch0/ch0_seg0.h264"));
    EXPECT_EQ(r.stats().segmentsDeleted, 0u);
    EXPECT_EQ(r.stats().retainedBytes, 800u);
}

TEST(SegmentRetention, DeletesOldestIndexOnAllChannelsTogether) {
    Fixture f("gmsl_retention_all");
    SegmentRetention r(f.root, {1000, 0});
    for (int ch = 0; ch < 2; ++ch) r.onSegmentClosed(f.segment(ch, 0, 400));
    for (int ch = 0; ch < 2; ++ch) r.onSegmentClosed(f.segment(ch, 1, 400));

    EXPECT_FALSE(f.exists("ch0/ch0_seg0.h264"));
    EXPECT_FALSE(f.exists("ch1/ch1_seg0.h264")) << "never leave one channel without its partner";
    EXPECT_FALSE(f.exists("ch0/ch0_seg0.frames.csv"));
    EXPECT_TRUE(f.exists("ch0/ch0_seg1.h264"));
    EXPECT_TRUE(f.exists("ch1/ch1_seg1.h264"));

    const auto s = r.stats();
    EXPECT_EQ(s.segmentsDeleted, 1u);
    EXPECT_EQ(s.bytesDeleted, 800u);
    EXPECT_EQ(s.retainedBytes, 800u);

    std::ifstream log(f.root / "deleted_segments.csv");
    std::string header, row;
    std::getline(log, header);
    std::getline(log, row);
    EXPECT_EQ(header, "file,index,bytes");
    EXPECT_EQ(row, "ch0/ch0_seg0.h264,0,400");
}

TEST(SegmentRetention, NeverDeletesTheNewestIndex) {
    Fixture f("gmsl_retention_newest");
    SegmentRetention r(f.root, {100, 0});
    r.onSegmentClosed(f.segment(0, 0, 5000));
    EXPECT_TRUE(f.exists("ch0/ch0_seg0.h264")) << "a single oversized segment stays";
    r.onSegmentClosed(f.segment(0, 1, 5000));
    EXPECT_FALSE(f.exists("ch0/ch0_seg0.h264"));
    EXPECT_TRUE(f.exists("ch0/ch0_seg1.h264"));
}

TEST(SegmentRetention, FreeSpaceLimitTriggersDeletion) {
    Fixture f("gmsl_retention_free");
    std::atomic<std::uint64_t> free{1'000'000};
    SegmentRetention r(f.root, {0, 500'000}, [&](const fs::path&) { return free.load(); });
    r.onSegmentClosed(f.segment(0, 0, 100));
    r.onSegmentClosed(f.segment(0, 1, 100));
    EXPECT_TRUE(f.exists("ch0/ch0_seg0.h264"));
    free = 100;
    r.onSegmentClosed(f.segment(0, 2, 100));
    EXPECT_FALSE(f.exists("ch0/ch0_seg0.h264"));
    EXPECT_FALSE(f.exists("ch0/ch0_seg1.h264"));
    EXPECT_TRUE(f.exists("ch0/ch0_seg2.h264")) << "keeps deleting until only the newest remains";
}

TEST(SegmentRetention, ConcurrentClosesAreSafe) {
    Fixture f("gmsl_retention_threads");
    SegmentRetention r(f.root, {1000, 0});
    std::vector<SegmentEntry> entries[4];
    for (int ch = 0; ch < 4; ++ch)
        for (std::uint64_t i = 0; i < 50; ++i) entries[ch].push_back(f.segment(ch, i, 100));
    std::vector<std::thread> threads;
    for (int ch = 0; ch < 4; ++ch)
        threads.emplace_back([&, ch] {
            for (const auto& e : entries[ch]) r.onSegmentClosed(e);
        });
    for (auto& t : threads) t.join();
    const auto s = r.stats();
    EXPECT_EQ(s.retainedBytes + s.bytesDeleted, 20'000u);
    EXPECT_LE(s.retainedBytes, 1400u);
}

/// Regression: every .part file was deleted at startup, so restarting after a crash
/// threw away the video that had survived it.
TEST(SegmentRetention, OnlyPartFilesWithoutAPictureAreRemoved) {
    Fixture f("gmsl_retention_parts");
    fs::create_directories(f.root / "ch0");
    const auto put = [&](const char* name, std::size_t bytes) { std::ofstream(f.root / "ch0" / name) << std::string(bytes, 'x'); };
    put("ch0_seg000000.mp4", 10);
    put("ch0_seg000001.mp4.part", 5000);
    put("ch0_seg000001.frames.csv.part", 10);
    put("ch0_seg000002.mp4.part", 44);
    put("ch0_seg000002.frames.csv.part", 10);
    EXPECT_EQ(SegmentRetention::removeEmptyParts(f.root), 1u);
    EXPECT_TRUE(f.exists("ch0/ch0_seg000000.mp4"));
    EXPECT_TRUE(f.exists("ch0/ch0_seg000001.mp4.part"));
    EXPECT_TRUE(f.exists("ch0/ch0_seg000001.frames.csv.part"));
    EXPECT_FALSE(f.exists("ch0/ch0_seg000002.mp4.part"));
    EXPECT_FALSE(f.exists("ch0/ch0_seg000002.frames.csv.part"));
    EXPECT_EQ(SegmentRetention::removeEmptyParts(f.root / "missing"), 0u);
}

TEST(SegmentRetention, UnfinishedSegmentsOfAPreviousRunCountAndAreDeletedInTurn) {
    Fixture f("gmsl_retention_unfinished");
    Fixture old("gmsl_retention_unfinished_old");
    fs::create_directories(old.root / "ch0");
    std::ofstream(old.root / "ch0/ch0_seg000003.h264.part") << std::string(700, 'x');
    std::ofstream(old.root / "ch0/ch0_seg000003.frames.csv.part") << "x";
    SegmentRetention r(f.root, {1000, 0});
    r.addPreviousRun(old.root);
    EXPECT_EQ(r.stats().retainedBytes, 700u);
    r.onSegmentClosed(f.segment(0, 0, 400));
    EXPECT_FALSE(old.exists("ch0/ch0_seg000003.h264.part"));
    EXPECT_FALSE(old.exists("ch0/ch0_seg000003.frames.csv.part"));
    EXPECT_EQ(r.stats().retainedBytes, 400u);
}

TEST(SegmentRetention, PreviousRunsAreDeletedFirstAndCountTowardsTheLimit) {
    Fixture f("gmsl_retention_runs");
    Fixture old("gmsl_retention_runs_old");
    {
        SegmentManifest m(old.root / "segments.csv");
        for (std::uint64_t i = 0; i < 2; ++i)
            for (int ch = 0; ch < 2; ++ch) m.append(old.segment(ch, i, 200));
    }
    SegmentRetention r(f.root, {1000, 0});
    r.addPreviousRun(old.root);
    EXPECT_EQ(r.stats().retainedBytes, 800u);

    r.onSegmentClosed(f.segment(0, 0, 400));  // 1200 > 1000: the oldest old segment goes
    EXPECT_FALSE(old.exists("ch0/ch0_seg0.h264"));
    EXPECT_FALSE(old.exists("ch1/ch1_seg0.h264"));
    EXPECT_TRUE(old.exists("ch0/ch0_seg1.h264"));
    EXPECT_TRUE(old.exists("deleted_segments.csv"));
    EXPECT_FALSE(f.exists("deleted_segments.csv"));

    r.onSegmentClosed(f.segment(0, 1, 400));  // 1200 again: the old run is now empty
    EXPECT_FALSE(fs::exists(old.root)) << "a run without video is removed completely";
    EXPECT_TRUE(f.exists("ch0/ch0_seg0.h264"));
    EXPECT_EQ(r.stats().retainedBytes, 800u);
}

/// Regression: sensor files were chosen by modification time ("older than the oldest
/// remaining video"). A sensor file is last written just before its video segment
/// closes, so the sensor data of the oldest REMAINING segment was deleted too.
TEST(SegmentRetention, SensorFilesGoWithTheirSegmentNumber) {
    Fixture f("gmsl_retention_sensors");
    fs::create_directories(f.root / "sensors");
    fs::create_directories(f.root / "sync");
    for (const char* name : {"sync_log_seg000000.csv", "sync_log_seg000001.csv"}) std::ofstream(f.root / "sync" / name) << "x";
    for (const char* name : {"temp0_seg000000.csv", "imu0_seg000000.csv", "temp0_seg000001.csv",
                             "imu0_seg000001.csv", "temp0_seg000002.csv", "notes.txt", "temp0_segX.csv"})
        std::ofstream(f.root / "sensors" / name) << "x";

    SegmentRetention r(f.root, {1000, 0});
    r.onSegmentClosed(f.segment(0, 0, 400));
    r.onSegmentClosed(f.segment(0, 1, 400));
    // Sensor file 1 was last written a moment before video segment 1 closed.
    const auto videoClosed = fs::last_write_time(f.root / "ch0/ch0_seg1.h264");
    fs::last_write_time(f.root / "sensors/temp0_seg000001.csv", videoClosed - std::chrono::milliseconds(20));
    r.onSegmentClosed(f.segment(0, 2, 400));  // 1200 > 1000: segment 0 goes

    EXPECT_FALSE(f.exists("sensors/temp0_seg000000.csv"));
    EXPECT_FALSE(f.exists("sensors/imu0_seg000000.csv"));
    EXPECT_FALSE(f.exists("sync/sync_log_seg000000.csv"));
    EXPECT_TRUE(f.exists("sync/sync_log_seg000001.csv"));
    EXPECT_TRUE(f.exists("sensors/temp0_seg000001.csv")) << "belongs to a segment that is kept";
    EXPECT_TRUE(f.exists("sensors/imu0_seg000001.csv"));
    EXPECT_TRUE(f.exists("sensors/temp0_seg000002.csv"));
    EXPECT_TRUE(f.exists("sensors/notes.txt")) << "only <id>_seg<N>.csv files are touched";
    EXPECT_TRUE(f.exists("sensors/temp0_segX.csv"));
    EXPECT_EQ(SegmentRetention::removeSegmentCsvUpTo(f.root / "sensors", 1), 2u);
}

TEST(SegmentRetention, PreviousRunManifestCannotPointOutsideItsRun) {
    Fixture f("gmsl_retention_escape");
    fs::create_directories(f.root / "run");
    std::ofstream(f.root / "victim.h264") << "x";
    std::ofstream(f.root / "run/segments.csv") << "header\n0,0,../victim.h264,1,100,0,0,0,0,1\n";
    SegmentRetention r(f.root / "now", {1, 0});
    r.addPreviousRun(f.root / "run");
    EXPECT_EQ(r.stats().retainedBytes, 0u);
}

/// Regression: limits were checked only when a segment closed. On a full disk every segment
/// fails and none closes, so nothing was deleted and recording never came back.
TEST(SegmentRetention, EnforceMakesRoomWithoutASegmentClosing) {
    Fixture f("gmsl_retention_enforce");
    std::uint64_t freeBytes = 1000;
    SegmentRetention r(f.root, {0, 500}, [&](const fs::path&) { return freeBytes; });
    for (std::uint64_t i = 0; i < 3; ++i) r.onSegmentClosed(f.segment(0, i, 400));
    r.enforce();
    EXPECT_EQ(r.stats().segmentsDeleted, 0u);
    freeBytes = 0;  // another program filled the disk
    r.enforce();
    EXPECT_FALSE(f.exists("ch0/ch0_seg0.h264"));
    EXPECT_FALSE(f.exists("ch0/ch0_seg1.h264"));
    EXPECT_TRUE(f.exists("ch0/ch0_seg2.h264")) << "the newest stays";
    std::ifstream log(f.root / "deleted_segments.csv");
    const std::string text((std::istreambuf_iterator<char>(log)), {});
    EXPECT_EQ(text, "file,index,bytes\nch0/ch0_seg0.h264,0,400\nch0/ch0_seg1.h264,1,400\n");
}

/// Regression: startup deleted every small .part file at any depth of the output
/// directory, e.g. another program's download.
TEST(SegmentRetention, OtherProgramsPartFilesStay) {
    Fixture f("gmsl_retention_foreign");
    const std::vector<std::string> foreign{"downloads/movie.mkv.part", "ch0/notes.part", "channel/ch0_seg1.h264.part",
                                           "ch0/deeper/ch0_seg1.h264.part"};
    for (const auto& name : foreign) {
        fs::create_directories((f.root / name).parent_path());
        std::ofstream(f.root / name) << "x";
    }
    EXPECT_EQ(SegmentRetention::removeEmptyParts(f.root), 0u);
    SegmentRetention r(f.root / "new", {1, 0});
    r.addPreviousRun(f.root);
    EXPECT_EQ(r.stats().retainedBytes, 0u);
    for (const auto& name : foreign) EXPECT_TRUE(f.exists(name)) << name;
}

/// Regression: a folder without read permission (lost+found on a disk of its own) ended
/// the program at startup.
TEST(SegmentRetention, AnUnreadableFolderIsSkipped) {
    Fixture f("gmsl_retention_unreadable");
    fs::create_directories(f.root / "ch0");
    fs::create_directories(f.root / "ch1");
    std::ofstream(f.root / "ch1/ch1_seg000000.h264.part") << "x";
    fs::permissions(f.root / "ch0", fs::perms::none);
    EXPECT_NO_THROW(EXPECT_EQ(SegmentRetention::removeEmptyParts(f.root), 1u));
    fs::permissions(f.root / "ch0", fs::perms::owner_all);
}
