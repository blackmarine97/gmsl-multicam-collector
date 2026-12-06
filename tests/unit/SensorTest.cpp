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

TEST(SensorRecorder, WritesCsvWithHeaderAndRotates) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_recorder_test";
    std::filesystem::remove_all(dir);
    {
        SensorRecorder rec(dir, kNsPerSec, 512);  // fits the burst: no DropOldest
        rec.start();
        SimulatedAccelerometer imu("imu0", 100.0, 1);
        for (int i = 0; i < 250; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));  // 2.5 s of data
        rec.stop();
        EXPECT_EQ(rec.samplesWritten(), 250u);
    }
    EXPECT_TRUE(std::filesystem::exists(dir / "sensors/imu0_seg000000.csv"));
    EXPECT_TRUE(std::filesystem::exists(dir / "sensors/imu0_seg000002.csv"));
    std::ifstream in(dir / "sensors/imu0_seg000000.csv");
    std::string header;
    std::getline(in, header);
    EXPECT_EQ(header, "timestamp_ns,x_m/s^2,y_m/s^2,z_m/s^2");
    int rows = 0;
    for (std::string line; std::getline(in, line);) ++rows;
    EXPECT_EQ(rows, 100);
    std::filesystem::remove_all(dir);
}

/// Regression: stop_recording used to stop the video only; sensor files kept growing.
TEST(SensorRecorder, FollowsRecordingStateAndNeverReusesAnIndex) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_toggle_test";
    std::filesystem::remove_all(dir);
    SensorRecorder rec(dir, 3600 * kNsPerSec, 512);
    rec.start();
    SimulatedAccelerometer imu("imu0", 100.0, 1);
    for (int i = 0; i < 10; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));
    rec.setRecording(false);
    for (int i = 10; i < 20; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));  // discarded
    rec.setRecording(true);
    for (int i = 20; i < 25; ++i) rec.onSample(imu.read(i * 10 * kNsPerMs));
    rec.stop();
    EXPECT_EQ(rec.samplesWritten(), 15u);
    EXPECT_TRUE(std::filesystem::exists(dir / "sensors/imu0_seg000000.csv"));
    EXPECT_TRUE(std::filesystem::exists(dir / "sensors/imu0_seg000001.csv"));
    std::filesystem::remove_all(dir);
}

/// Regression: a sample that passed the recording check just before stop pushed its
/// close marker was queued behind the marker, reopened a file, and from then on the
/// sensor's segment index ran one ahead of the video's.
TEST(SensorRecorder, NoSampleLandsAfterRecordingStops) {
    const auto dir = std::filesystem::temp_directory_path() / "gmsl_sensor_stop_race_test";
    for (int trial = 0; trial < 50; ++trial) {
        std::filesystem::remove_all(dir);
        SensorRecorder rec(dir, 3600 * kNsPerSec, 100000);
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
