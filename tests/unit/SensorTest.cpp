#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

#include "sensor/SensorRecorder.hpp"
#include "sensor/SensorSampler.hpp"
#include "sensor/SimulatedSensors.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

TEST(SimulatedSensors, ValuesStayPhysicallyPlausible) {
    SimulatedTemperatureSensor temp("t", 1.0, 1);
    SimulatedHumiditySensor hum("h", 1.0, 2);
    SimulatedAccelerometer imu("a", 100.0, 3);
    for (int i = 0; i < 10'000; ++i) {
        const TimestampNs t = i * 10 * kNsPerMs;
        const double c = temp.read(t).values.at(0);
        EXPECT_GT(c, 15.0);
        EXPECT_LT(c, 35.0);
        const double rh = hum.read(t).values.at(0);
        EXPECT_GE(rh, 0.0);
        EXPECT_LE(rh, 100.0);
        const auto a = imu.read(t).values;
        ASSERT_EQ(a.size(), 3u);
        const double magnitude = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        EXPECT_NEAR(magnitude, SimulatedAccelerometer::kGravity, 0.5);
    }
}

TEST(SimulatedSensors, DeterministicForSameSeed) {
    SimulatedTemperatureSensor a("t", 1.0, 99), b("t", 1.0, 99);
    for (int i = 0; i < 100; ++i) EXPECT_DOUBLE_EQ(a.read(i).values[0], b.read(i).values[0]);
}

TEST(SimulatedSensors, DescriptorsDescribeUnitsAndFields) {
    SimulatedAccelerometer imu("imu0", 100.0, 1);
    const auto d = imu.descriptor();
    EXPECT_EQ(d->id, "imu0");
    EXPECT_EQ(d->unit, "m/s^2");
    EXPECT_EQ(d->fields, (std::vector<std::string>{"x", "y", "z"}));
    EXPECT_THROW(SimulatedTemperatureSensor("bad", 0.0, 1), std::invalid_argument);
}

namespace {
struct CollectingSink final : ISensorSampleSink {
    std::mutex m;
    std::map<std::string, int> counts;
    void onSample(const SensorSample& s) override {
        std::lock_guard lock(m);
        ++counts[s.descriptor->id];
    }
};
}  // namespace

TEST(SensorSampler, PollsEachSensorAtItsOwnRate) {
    SteadyClock clock;
    SensorSampler sampler(clock);
    sampler.addSensor(std::make_unique<SimulatedAccelerometer>("fast", 200.0, 1));
    sampler.addSensor(std::make_unique<SimulatedTemperatureSensor>("slow", 10.0, 2));
    CollectingSink sink;
    sampler.addSink(sink);
    sampler.start();
    std::this_thread::sleep_for(500ms);
    sampler.stop();
    // ~100 and ~5 samples; generous bounds for loaded CI machines.
    EXPECT_GT(sink.counts["fast"], 60);
    EXPECT_LT(sink.counts["fast"], 130);
    EXPECT_GE(sink.counts["slow"], 3);
    EXPECT_LE(sink.counts["slow"], 7);
}

namespace {
int countRows(const std::filesystem::path& file) {
    std::ifstream in(file);
    int rows = -1;  // header
    for (std::string line; std::getline(in, line);) ++rows;
    return rows;
}

/// Video that has already recorded past everything the test samples.
struct VideoAhead {
    SegmentTimeline timeline;
    explicit VideoAhead(std::initializer_list<std::pair<std::uint64_t, TimestampNs>> starts) {
        for (const auto& [index, start] : starts) timeline.segmentStarted(index, start);
        timeline.advance(3600 * kNsPerSec);
    }
};
}  // namespace

TEST(SensorRecorder, WritesCsvWithHeaderAndFollowsVideoSegments) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_recorder_test";
    std::filesystem::remove_all(dir);
    VideoAhead video{{0, 0}, {1, kNsPerSec}, {2, 2 * kNsPerSec}};
    {
        SensorRecorder rec(dir, video.timeline, 512);  // fits the burst: no DropOldest
        rec.start();
        SimulatedAccelerometer imu("imu0", 100.0, 1);
        for (int i = 0; i < 250; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));  // 2.5 s of data
        rec.stop();
        EXPECT_EQ(rec.samplesWritten(), 250u);
    }
    std::ifstream in(dir / "sensors/imu0_seg000000.csv");
    std::string header;
    std::getline(in, header);
    EXPECT_EQ(header, "timestamp_ns,x_m/s^2,y_m/s^2,z_m/s^2");
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000000.csv"), 100);
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000002.csv"), 50);
    std::filesystem::remove_all(dir);
}

/// Regression: sensors split by their own clock, from their own first sample. Video
/// segments start at the first set at or past the boundary, a little later each
/// time, so over a long recording sensor file N drifted away from video segment N.
TEST(SensorRecorder, SplitsWhereTheVideoSplitsEvenWhenItDrifts) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_drift_test";
    std::filesystem::remove_all(dir);
    // 1 s segments that each start 50 ms late; the sensor starts 300 ms before the video.
    VideoAhead video{{0, 300 * kNsPerMs}, {1, 1350 * kNsPerMs}, {2, 2400 * kNsPerMs}, {3, 3450 * kNsPerMs}};
    {
        SensorRecorder rec(dir, video.timeline, 1024);
        rec.start();
        SimulatedAccelerometer imu("imu0", 100.0, 1);
        for (int i = 0; i < 400; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));  // 0 .. 3.99 s
        rec.stop();
    }
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000000.csv"), 135) << "0..1.34 s: before the video, then segment 0";
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000001.csv"), 105) << "1.35..2.39 s";
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000002.csv"), 105) << "2.40..3.44 s";
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000003.csv"), 55);
    std::filesystem::remove_all(dir);
}

TEST(SensorRecorder, WaitsForTheVideoToReachTheSample) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_wait_test";
    std::filesystem::remove_all(dir);
    SegmentTimeline timeline;
    timeline.segmentStarted(0, 0);
    timeline.advance(900 * kNsPerMs);
    {
        SensorRecorder rec(dir, timeline, 64);
        rec.start();
        SimulatedTemperatureSensor temp("temp0", 1.0, 1);
        rec.onSample(temp.read(1100 * kNsPerMs));  // the video has not decided yet where 1.1 s goes
        std::this_thread::sleep_for(50ms);
        timeline.segmentStarted(1, 1000 * kNsPerMs);  // a segment started at 1.0 s
        timeline.advance(1200 * kNsPerMs);
        rec.stop();
    }
    EXPECT_FALSE(std::filesystem::exists(dir / "sensors/temp0_seg000000.csv"));
    EXPECT_EQ(countRows(dir / "sensors/temp0_seg000001.csv"), 1);
    std::filesystem::remove_all(dir);
}

TEST(SensorRecorder, StalledVideoCostsOneWaitNotOnePerSample) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_stall_test";
    std::filesystem::remove_all(dir);
    SegmentTimeline timeline;  // no camera ever delivers
    const auto begin = std::chrono::steady_clock::now();
    {
        SensorRecorder rec(dir, timeline, 512);
        rec.start();
        SimulatedAccelerometer imu("imu0", 100.0, 1);
        for (int i = 0; i < 100; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));
        rec.stop();
        EXPECT_EQ(rec.samplesWritten(), 100u);
    }
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 5 * SensorRecorder::kVideoWait);
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000000.csv"), 100) << "the index the video will use first";
    std::filesystem::remove_all(dir);
}

/// Regression: stop_recording used to stop the video only; sensor files kept growing.
TEST(SensorRecorder, FollowsRecordingStateAndNeverReusesAnIndex) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_toggle_test";
    std::filesystem::remove_all(dir);
    SegmentTimeline timeline;
    timeline.segmentStarted(0, 0);
    timeline.advance(3600 * kNsPerSec);
    SensorRecorder rec(dir, timeline, 512);
    rec.start();
    SimulatedAccelerometer imu("imu0", 100.0, 1);
    for (int i = 0; i < 10; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));
    rec.setRecording(false);
    for (int i = 10; i < 20; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));  // discarded
    rec.setRecording(true);
    timeline.segmentStarted(1, 210 * kNsPerMs);  // the video's restart
    for (int i = 20; i < 25; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));
    rec.stop();
    EXPECT_EQ(rec.samplesWritten(), 15u);
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000000.csv"), 10);
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000001.csv"), 5) << "200 ms is before the restart's first set: joins it";
    std::filesystem::remove_all(dir);
}

/// Regression: the close marker was an ordinary queue item, so DropOldest could
/// evict it from a full queue. The next recording then wrote into the previous
/// recording's file (index 0 here) instead of a new one.
TEST(SensorRecorder, ADroppedCloseMarkerStillStartsANewFile) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_marker_drop_test";
    std::filesystem::remove_all(dir);
    SegmentTimeline timeline;
    timeline.segmentStarted(0, 0);
    timeline.advance(kNsPerMs);  // the video stays behind every sample: the first one waits
    SensorRecorder rec(dir, timeline, 2);
    rec.start();
    SimulatedAccelerometer imu("imu0", 100.0, 1);
    rec.onSample(imu.read(10 * kNsPerMs));                   // the worker takes it and waits 0.5 s
    std::this_thread::sleep_for(100ms);
    rec.setRecording(false);                                 // marker queued
    rec.setRecording(true);
    for (int i = 2; i < 5; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));  // a 2-deep queue drops the marker
    rec.stop();
    EXPECT_GE(rec.samplesDropped(), 1u);
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000000.csv"), 1) << "only the first recording's sample";
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000001.csv"), 2) << "the restart gets a new index";
    std::filesystem::remove_all(dir);
}

/// Regression: a sample that passed the recording check just before stop pushed its
/// close marker was queued behind the marker, reopened a file, and from then on the
/// sensor's segment index ran one ahead of the video's.
TEST(SensorRecorder, NoSampleLandsAfterRecordingStops) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_stop_race_test";
    for (int trial = 0; trial < 50; ++trial) {
        std::filesystem::remove_all(dir);
        VideoAhead video{{0, 0}};
        SensorRecorder rec(dir, video.timeline, 100000);
        rec.start();
        SimulatedAccelerometer imu("imu0", 100.0, 1);
        std::atomic<bool> go{true};
        std::thread sampler([&] {
            for (TimestampNs t = 0; go.load(); t += kNsPerMs) rec.onSample(imu.read(t));
        });
        std::this_thread::sleep_for(std::chrono::microseconds(200));
        rec.setRecording(false);
        go.store(false);
        sampler.join();
        rec.stop();
        ASSERT_FALSE(std::filesystem::exists(dir / "sensors/imu0_seg000001.csv")) << "trial " << trial;
    }
    std::filesystem::remove_all(dir);
}

/// Regression: rows stayed in a buffer until the file was closed, so a killed process
/// lost minutes of slow sensors, not the last second.
TEST(SensorRecorder, RowsAreOnDiskWhileRecordingGoesOn) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_flush_test";
    std::filesystem::remove_all(dir);
    VideoAhead video{{0, 0}};
    SensorRecorder rec(dir, video.timeline, 16);
    rec.start();
    SimulatedAccelerometer imu("imu0", 100.0, 1);
    for (int i = 0; i < 3; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));
    for (int i = 0; i < 500 && rec.samplesWritten() < 3; ++i) std::this_thread::sleep_for(2ms);
    EXPECT_EQ(countRows(dir / "sensors/imu0_seg000000.csv"), 3);
    rec.stop();
    std::filesystem::remove_all(dir);
}

TEST(SensorRecorder, RowsThatCannotBeWrittenAreCounted) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_error_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "sensors/imu0_seg000000.csv");  // a directory in the way
    VideoAhead video{{0, 0}};
    SensorRecorder rec(dir, video.timeline, 16);
    rec.start();
    SimulatedAccelerometer imu("imu0", 100.0, 1);
    for (int i = 0; i < 3; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));
    rec.stop();
    EXPECT_EQ(rec.samplesWritten(), 0u);
    EXPECT_EQ(rec.writeErrors(), 3u);
    std::filesystem::remove_all(dir);
}
