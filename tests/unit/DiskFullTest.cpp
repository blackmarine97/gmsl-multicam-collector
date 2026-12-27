// Write failures on a real file system. RLIMIT_FSIZE makes every write past a
// file offset fail (EFBIG), like a full disk, and can be lifted again, so the
// tests also see what happens once space is back.
#include <gtest/gtest.h>

#include <signal.h>
#include <sys/resource.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/CsvFile.hpp"
#include "storage/H264SegmentFileWriter.hpp"
#include "storage/SegmentManifest.hpp"

using namespace gmsl;
namespace fs = std::filesystem;

namespace {
/// While alive, no file can grow past `bytes`. SIGXFSZ is ignored so the write
/// fails with EFBIG instead of killing the test.
class FileSizeLimit {
public:
    explicit FileSizeLimit(rlim_t bytes) {
        getrlimit(RLIMIT_FSIZE, &saved_);
        previous_ = signal(SIGXFSZ, SIG_IGN);
        rlimit limit = saved_;
        limit.rlim_cur = bytes;
        setrlimit(RLIMIT_FSIZE, &limit);
    }
    ~FileSizeLimit() {
        setrlimit(RLIMIT_FSIZE, &saved_);
        signal(SIGXFSZ, previous_);
    }

private:
    rlimit saved_{};
    void (*previous_)(int){nullptr};
};

class DiskFullTest : public ::testing::Test {
protected:
    fs::path dir = fs::temp_directory_path() /
                   ("gmsl_diskfull_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    void SetUp() override {
        fs::remove_all(dir);
        fs::create_directories(dir);
    }
    void TearDown() override { fs::remove_all(dir); }

    static SegmentEntry entry(std::uint64_t index) {
        SegmentEntry e;
        e.index = index;
        e.file = "ch0/ch0_seg" + std::to_string(index) + ".h264";
        e.frames = 30;
        e.bytes = 123456;
        return e;
    }
    static EncodedPacket packet(std::size_t bytes) { return EncodedPacket{std::vector<std::uint8_t>(bytes, 0x65), 0, true}; }
    static int lines(const fs::path& p) {
        std::ifstream in(p);
        int n = 0;
        for (std::string line; std::getline(in, line);) ++n;
        return n;
    }
};
}  // namespace

/// Regression: one failed flush left the stream in a failed state, and every later
/// row was silently dropped for the rest of the run.
TEST_F(DiskFullTest, ManifestRowsWrittenWhileFullAppearOnceSpaceIsBack) {
    SegmentManifest manifest(dir / "segments.csv");
    int handled = 0;
    manifest.onAppend([&](const SegmentEntry&) { ++handled; });
    const auto header = fs::file_size(dir / "segments.csv");
    {
        FileSizeLimit full(header + 5);  // room for a few bytes of the row, not all of it
        EXPECT_NO_THROW(manifest.append(entry(0)));
    }
    EXPECT_EQ(handled, 1) << "retention still learns about the segment";
    manifest.append(entry(1));
    manifest.append(entry(2));

    const auto rows = SegmentManifest::load(dir / "segments.csv");
    ASSERT_EQ(rows.size(), 3u) << "the row from the full disk is written late, the fragment skipped";
    EXPECT_EQ(rows[0].index, 0u);
    EXPECT_EQ(rows[1].index, 1u);
    EXPECT_EQ(rows[2].index, 2u);
}

TEST_F(DiskFullTest, ManifestHandlerExceptionDoesNotStopLaterHandlers) {
    SegmentManifest manifest(dir / "segments.csv");
    int later = 0;
    manifest.onAppend([](const SegmentEntry&) { throw std::runtime_error("retention: cannot list directory"); });
    manifest.onAppend([&](const SegmentEntry&) { ++later; });
    EXPECT_NO_THROW(manifest.append(entry(0)));
    EXPECT_EQ(later, 1);
}

/// Regression: a segment whose write failed was renamed to its final name and
/// listed in segments.csv as complete.
TEST_F(DiskFullTest, SegmentWithAFailedWriteIsNeitherRenamedNorListed) {
    auto manifest = std::make_shared<SegmentManifest>(dir / "segments.csv");
    std::vector<SegmentEntry> incomplete;
    manifest->onIncomplete([&](const SegmentEntry& e) { incomplete.push_back(e); });
    H264SegmentFileWriter writer(dir, manifest);
    writer.open(SegmentInfo{0, 0, 0, 64, 64});
    writer.write(packet(1000), FrameRecord{0, 0, 0});
    writer.write(packet(1000), FrameRecord{1, 1, 1});
    {
        FileSizeLimit full(32 * 1024);
        EXPECT_THROW(writer.write(packet(64 * 1024), FrameRecord{2, 2, 2}), std::runtime_error);
        EXPECT_NO_THROW(writer.close()) << "the failure was already reported by write()";
    }
    EXPECT_FALSE(fs::exists(dir / "ch0/ch0_seg000000.h264"));
    EXPECT_TRUE(fs::exists(dir / "ch0/ch0_seg000000.h264.part")) << "frames before the failure kept for recovery";
    ASSERT_EQ(incomplete.size(), 1u) << "retention has to know about the space it takes";
    EXPECT_EQ(incomplete[0].file, "ch0/ch0_seg000000.h264.part");
    EXPECT_EQ(incomplete[0].bytes, fs::file_size(dir / incomplete[0].file));
    EXPECT_EQ(lines(dir / "segments.csv"), 1) << "header only";

    // Space is back: the next segment is complete and listed.
    writer.open(SegmentInfo{0, 1, 0, 64, 64});
    writer.write(packet(1000), FrameRecord{3, 3, 3});
    writer.close();
    EXPECT_TRUE(fs::exists(dir / "ch0/ch0_seg000001.h264"));
    const auto rows = SegmentManifest::load(dir / "segments.csv");
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].index, 1u);
}

TEST_F(DiskFullTest, SegmentWithoutAnyFrameLeavesNoFiles) {
    auto manifest = std::make_shared<SegmentManifest>(dir / "segments.csv");
    H264SegmentFileWriter writer(dir, manifest);
    {
        FileSizeLimit full(16 * 1024);
        writer.open(SegmentInfo{0, 0, 0, 64, 64});
        EXPECT_THROW(writer.write(packet(64 * 1024), FrameRecord{0, 0, 0}), std::runtime_error);
        writer.close();
    }
    EXPECT_TRUE(fs::is_empty(dir / "ch0")) << "no stub per attempt while the disk is full";
    EXPECT_EQ(lines(dir / "segments.csv"), 1);
}

TEST_F(DiskFullTest, CsvRowThatDoesNotFitIsTakenBackAndTheNextOneIsWhole) {
    const auto text = [&] {
        std::ifstream in(dir / "a.csv");
        return std::string((std::istreambuf_iterator<char>(in)), {});
    };
    CsvFile csv;
    EXPECT_FALSE(csv.append("1,2\n")) << "not open";
    csv.open(dir / "a.csv", "x,y\n");
    {
        FileSizeLimit full(6);  // the header and half a row
        EXPECT_FALSE(csv.append("1,2\n"));
        EXPECT_EQ(text(), "");
    }
    EXPECT_TRUE(csv.append("3,4\n"));
    EXPECT_EQ(text(), "x,y\n3,4\n") << "on disk without close()";
    {
        FileSizeLimit full(10);
        EXPECT_FALSE(csv.append("5,6\n"));
        EXPECT_FALSE(csv.append("7,8\n"));
    }
    EXPECT_TRUE(csv.append("9,0\n"));
    csv.close();
    csv.open(dir / "a.csv", "x,y\n");  // again: continues, no second header
    EXPECT_TRUE(csv.append("1,1\n"));
    EXPECT_EQ(text(), "x,y\n3,4\n9,0\n1,1\n");
}
