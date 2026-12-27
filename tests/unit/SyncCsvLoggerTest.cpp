#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>

#include "support/SyncLog.hpp"
#include "support/TestFrames.hpp"
#include "sync/SyncCsvLogger.hpp"

using namespace gmsl;
namespace fs = std::filesystem;

namespace {
struct Fixture {
    fs::path root = fs::temp_directory_path() / ("gmsl_sync_log_" + std::to_string(getpid()));
    std::optional<std::uint64_t> segment;
    std::unique_ptr<SyncCsvLogger> logger;

    Fixture() {
        fs::remove_all(root);
        logger = std::make_unique<SyncCsvLogger>(root, 2, [this] { return segment; });
    }
    ~Fixture() { fs::remove_all(root); }

    void set(std::uint64_t id, std::optional<std::uint64_t> in) {
        segment = in;
        SyncedFrameSet s;
        s.setId = id;
        s.referenceTsNs = 1000;
        s.frames = {test::makeStamp(0, 1000), std::nullopt};
        logger->onSyncedSet(s);
    }
    std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const auto& f : test::syncLogFiles(root)) out.push_back(f.filename().string());
        return out;
    }
};
}  // namespace

TEST(SyncCsvLogger, StartsANewFileWithAHeaderAtEverySegment) {
    Fixture f;
    f.set(0, 0);
    f.set(1, 0);
    f.set(2, 1);
    f.logger.reset();
    EXPECT_EQ(f.names(), (std::vector<std::string>{"sync_log_seg000000.csv", "sync_log_seg000001.csv"}));
    EXPECT_EQ(test::syncLogLines(f.root),
              (std::vector<std::string>{"0,1000,0,0,0,1000,", "1,1000,0,0,0,1000,", "2,1000,0,0,0,1000,"}));
    for (const auto& file : test::syncLogFiles(f.root)) {
        std::ifstream in(file);
        std::string header;
        std::getline(in, header);
        EXPECT_EQ(header, "set_id,reference_ts_ns,complete,skew_us,within_spec,ch0_ts_ns,ch1_ts_ns");
    }
}

TEST(SyncCsvLogger, WritesNothingWhileNotRecording) {
    Fixture f;
    f.set(0, std::nullopt);
    f.set(1, 3);
    f.set(2, std::nullopt);
    f.set(3, 4);
    f.logger.reset();
    EXPECT_EQ(f.names(), (std::vector<std::string>{"sync_log_seg000003.csv", "sync_log_seg000004.csv"}));
    EXPECT_EQ(test::syncLogLines(f.root).size(), 2u);
}

TEST(SyncCsvLogger, AFileThatCannotBeOpenedDoesNotStopTheNextOne) {
    Fixture f;
    fs::create_directories(f.root / "sync/sync_log_seg000000.csv");  // a directory in the way
    EXPECT_NO_THROW(f.set(0, 0));
    f.set(1, 1);
    EXPECT_EQ(f.logger->writeErrors(), 1u);
    f.logger.reset();
    EXPECT_TRUE(fs::is_regular_file(f.root / "sync/sync_log_seg000001.csv"));
    EXPECT_GT(fs::file_size(f.root / "sync/sync_log_seg000001.csv"), 60u);
}

/// Regression: rows stayed in a buffer, and a killed process lost them.
TEST(SyncCsvLogger, RowsAreOnDiskWhileRecordingGoesOn) {
    Fixture f;
    f.set(0, 0);
    f.set(1, 0);
    EXPECT_EQ(test::syncLogLines(f.root).size(), 2u);
}
