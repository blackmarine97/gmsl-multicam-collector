#include <gtest/gtest.h>

#include <climits>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <thread>

#include "app/Application.hpp"
#include "support/H264Inspector.hpp"
#include "support/SyncLog.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

namespace {
std::vector<std::vector<std::string>> readCsv(const std::filesystem::path& path) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        std::vector<std::string> cells;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, ',')) cells.push_back(cell);
        if (!line.empty() && line.back() == ',') cells.emplace_back();
        rows.push_back(std::move(cells));
    }
    return rows;
}

std::vector<std::vector<std::string>> readSyncLog(const std::filesystem::path& run) {
    std::vector<std::vector<std::string>> rows;
    for (const auto& file : gmsl::test::syncLogFiles(run))
        for (auto& row : readCsv(file)) rows.push_back(std::move(row));
    return rows;
}

AppConfig smallConfig(const std::string& name) {
    AppConfig c;
    c.outputDir = (std::filesystem::temp_directory_path() / name).string();
    c.video.channels = 4;
    c.video.width = 640;
    c.video.height = 360;
    c.video.fps = 30;
    c.video.segmentSeconds = 1.0;
    c.video.bitrateKbps = 800;
    c.video.encoderThreads = 1;
    c.simulation.dropProbability = 0.0;
    c.status.enabled = false;
    c.mqtt.enabled = false;
    std::filesystem::remove_all(c.outputDir);
    return c;
}
}  // namespace

/// End-to-end: simulated cameras -> sync -> x264 -> segmented files, real threads
/// and real clock. Verifies the three headline requirements from the output files.
TEST(PipelineIntegration, FourChannelsSynchronizedEncodedAndSegmented) {
    const AppConfig cfg = smallConfig("gmsl_pipeline_it");
    std::filesystem::path out;
    {
        Application app(cfg);
        out = app.runDirectory();
        app.start();
        std::this_thread::sleep_for(3500ms);
        app.stop();

        const SyncReport sync = app.syncReport();
        EXPECT_GE(sync.sets, 90u);
        EXPECT_EQ(sync.outOfSpecSets, 0u);
        EXPECT_LE(sync.maxSkewUs, 2000);
        EXPECT_GE(static_cast<double>(sync.completeSets) / static_cast<double>(sync.sets), 0.98);
    }

    // (1) Sync evidence: recompute skew from raw per-channel timestamps.
    const auto syncRows = readSyncLog(out);
    ASSERT_FALSE(syncRows.empty());
    for (const auto& row : syncRows) {
        if (row[2] != "1") continue;  // only complete sets carry the 2 ms guarantee
        long long lo = LLONG_MAX, hi = LLONG_MIN;
        for (int ch = 0; ch < 4; ++ch) {
            const long long ts = std::stoll(row[5 + static_cast<std::size_t>(ch)]);
            lo = std::min(lo, ts);
            hi = std::max(hi, ts);
        }
        EXPECT_LE(hi - lo, 2'000'000) << "set " << row[0];
    }

    // (2) Segmentation: >= 3 segments per channel, aligned on the same set ids.
    std::map<std::uint64_t, std::set<std::string>> firstSetBySegment;
    const auto segments = readCsv(out / "segments.csv");
    std::map<std::string, int> perChannel;
    for (const auto& row : segments) {
        ++perChannel[row[0]];
        firstSetBySegment[std::stoull(row[1])].insert(row[7]);
        EXPECT_EQ(row[9], "1") << row[2] << " must start with a keyframe";

        // (3) Encoding: every file is a valid Annex-B stream starting SPS, PPS.
        const auto nals = gmsl::test::nalTypes(gmsl::test::readFile(out / row[2]));
        ASSERT_GE(nals.size(), 3u) << row[2];
        EXPECT_EQ(nals[0], 7);
        EXPECT_EQ(nals[1], 8);
    }
    // The sync log splits with the video: file N lists exactly the sets of segment N.
    EXPECT_EQ(gmsl::test::syncLogFiles(out).size(), firstSetBySegment.size());
    for (const auto& [segment, firstSets] : firstSetBySegment) {
        char name[64];
        std::snprintf(name, sizeof(name), "sync/sync_log_seg%06llu.csv", static_cast<unsigned long long>(segment));
        const auto rows = readCsv(out / name);
        ASSERT_FALSE(rows.empty()) << name;
        EXPECT_EQ(rows.front()[0], *firstSets.begin()) << name;
    }
    EXPECT_EQ(perChannel.size(), 4u);
    for (const auto& [ch, count] : perChannel) EXPECT_GE(count, 3) << "channel " << ch;
    for (const auto& [segment, firstSets] : firstSetBySegment)
        EXPECT_EQ(firstSets.size(), 1u) << "segment " << segment << " starts at different sets across channels";

    // Sensors recorded alongside video.
    EXPECT_TRUE(std::filesystem::exists(out / "sensors/imu0_seg000000.csv"));
    EXPECT_TRUE(std::filesystem::exists(out / "sensors/temp0_seg000000.csv"));
    EXPECT_TRUE(std::filesystem::exists(out / "run_summary.json"));
}

TEST(PipelineIntegration, StopRecordingClosesSegmentsWhileCaptureContinues) {
    AppConfig cfg = smallConfig("gmsl_pipeline_toggle_it");
    cfg.video.segmentSeconds = 30;
    Application app(cfg);
    app.start();
    std::this_thread::sleep_for(600ms);
    app.control().stopRecording();
    std::this_thread::sleep_for(600ms);
    const auto idle = app.status();
    EXPECT_EQ(idle["state"], "idle");
    app.control().startRecording();
    std::this_thread::sleep_for(600ms);
    app.stop();

    // Two recording periods -> segment 0 and segment 1 for every channel.
    const auto rows = readCsv(app.runDirectory() / "segments.csv");
    EXPECT_EQ(rows.size(), 8u);
    EXPECT_GT(app.syncReport().sets, 45u) << "capture keeps running while not recording";
    EXPECT_EQ(gmsl::test::syncLogFiles(app.runDirectory()).size(), 2u);
    EXPECT_LT(gmsl::test::syncLogLines(app.runDirectory()).size(), app.syncReport().sets) << "only recorded sets";
}

/// Regression: a restart used to number segments from 0 again in the same directory
/// and truncate the logs, destroying the previous recording.
TEST(PipelineIntegration, RestartKeepsThePreviousRecording) {
    AppConfig cfg = smallConfig("gmsl_restart_it");
    const auto record = [&] {
        Application app(cfg);
        app.start();
        std::this_thread::sleep_for(800ms);
        app.stop();
        return app.runDirectory();
    };
    const auto content = [](const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto first = record();
    const std::string video = content(first / "ch0/ch0_seg000000.h264");
    const std::string log = content(first / "sync/sync_log_seg000000.csv");
    ASSERT_FALSE(video.empty());
    ASSERT_FALSE(log.empty());

    const auto second = record();
    EXPECT_NE(first, second);
    EXPECT_EQ(content(first / "ch0/ch0_seg000000.h264"), video);
    EXPECT_EQ(content(first / "sync/sync_log_seg000000.csv"), log);
    EXPECT_TRUE(std::filesystem::exists(second / "ch0/ch0_seg000000.h264"));
}

/// sync.dropOutOfSpec: what is encoded was checked against the limit first. The limit is
/// set inside the simulated skew range, so that both kinds of set occur.
TEST(PipelineIntegration, DropOutOfSpecEncodesOnlySetsWithinTheLimit) {
    AppConfig cfg = smallConfig("gmsl_drop_out_of_spec_it");
    cfg.sync.maxSkewMs = 0.3;
    cfg.sync.dropOutOfSpec = true;
    std::filesystem::path out;
    std::uint64_t outOfSpec = 0;
    {
        Application app(cfg);
        out = app.runDirectory();
        app.start();
        std::this_thread::sleep_for(2500ms);
        app.stop();
        outOfSpec = app.syncReport().outOfSpecSets;
    }
    std::map<std::string, bool> withinLimit;  // set id -> verdict of the raw timestamps
    for (const auto& row : readSyncLog(out)) {
        long long lo = LLONG_MAX, hi = LLONG_MIN;
        for (std::size_t ch = 0; ch < 4; ++ch) {
            if (row[5 + ch].empty()) continue;
            lo = std::min(lo, std::stoll(row[5 + ch]));
            hi = std::max(hi, std::stoll(row[5 + ch]));
        }
        withinLimit[row[0]] = hi - lo <= 300'000;
    }
    std::size_t frames = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(out)) {
        const std::string name = entry.path().filename().string();
        if (name.size() < 11 || name.substr(name.size() - 11) != ".frames.csv") continue;
        for (const auto& row : readCsv(entry.path())) {
            ++frames;
            EXPECT_TRUE(withinLimit.at(row[1])) << name << " set " << row[1];
        }
    }
    EXPECT_GT(frames, 0u);
    EXPECT_GT(outOfSpec, 0u) << "sets over the limit are still counted";
    std::ifstream summary(out / "run_summary.json");
    EXPECT_GE(nlohmann::json::parse(summary)["sync"]["skippedSets"].get<std::uint64_t>(), outOfSpec);
}
