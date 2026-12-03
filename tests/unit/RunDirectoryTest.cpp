#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "storage/RunDirectory.hpp"
#include "storage/SegmentManifest.hpp"

using namespace gmsl;
namespace fs = std::filesystem;

namespace {
struct TempBase {
    fs::path path;
    explicit TempBase(const std::string& name) : path(fs::temp_directory_path() / name) { fs::remove_all(path); }
    ~TempBase() { fs::remove_all(path); }
};
}  // namespace

TEST(RunDirectory, EachStartGetsItsOwnDirectory) {
    TempBase base("gmsl_rundir_each");
    fs::path first;
    {
        RunDirectory run(base.path, "20260101T000000");
        run.create();
        first = run.path();
        EXPECT_TRUE(run.previous().empty());
        std::ofstream(first / "sync_log.csv") << "keep me";
    }
    RunDirectory second(base.path, "20260102T000000");
    second.create();
    EXPECT_NE(second.path(), first);
    EXPECT_TRUE(fs::is_empty(second.path()));
    EXPECT_EQ(fs::file_size(first / "sync_log.csv"), 7u);
    ASSERT_EQ(second.previous().size(), 1u);
    EXPECT_EQ(second.previous()[0], first);
}

TEST(RunDirectory, SameSecondStartsDoNotCollideAndSortInOrder) {
    TempBase base("gmsl_rundir_same");
    for (int i = 0; i < 12; ++i) {
        RunDirectory run(base.path, "20260101T000000");
        run.create();
    }
    RunDirectory last(base.path, "20260101T000000");
    last.create();
    EXPECT_EQ(last.previous().size(), 12u);
    EXPECT_GT(last.path(), last.previous().back());
}

TEST(RunDirectory, SecondCollectorOnTheSameBaseIsRefused) {
    TempBase base("gmsl_rundir_lock");
    {
        RunDirectory running(base.path);
        EXPECT_THROW(RunDirectory{base.path}, std::runtime_error);
    }
    EXPECT_NO_THROW(RunDirectory{base.path}) << "free again after the first one ends";
}

TEST(RunDirectory, UnrelatedFilesAreNotRuns) {
    TempBase base("gmsl_rundir_other");
    fs::create_directories(base.path / "ch0");
    std::ofstream(base.path / "run_notes.txt") << "x";
    RunDirectory run(base.path);
    run.create();
    EXPECT_TRUE(run.previous().empty());
}

TEST(SegmentManifest, LoadReadsBackWhatWasWritten) {
    TempBase base("gmsl_manifest_load");
    const auto file = base.path / "segments.csv";
    {
        SegmentManifest m(file);
        SegmentEntry e;
        e.channel = 2;
        e.index = 7;
        e.file = "ch2/ch2_seg000007.h264";
        e.frames = 300;
        e.bytes = 12345;
        m.append(e);
    }
    std::ofstream(file, std::ios::app) << "1,8,ch1/torn";  // cut off by a crash
    const auto entries = SegmentManifest::load(file);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].channel, 2);
    EXPECT_EQ(entries[0].index, 7u);
    EXPECT_EQ(entries[0].file, "ch2/ch2_seg000007.h264");
    EXPECT_EQ(entries[0].bytes, 12345u);
    EXPECT_TRUE(SegmentManifest::load(base.path / "missing.csv").empty());
}
