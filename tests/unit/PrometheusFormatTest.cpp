#include <gtest/gtest.h>

#include <map>
#include <sstream>
#include <string>

#include "core/Histogram.hpp"
#include "net/PrometheusFormat.hpp"

using namespace gmsl;

namespace {
nlohmann::json sampleStatus() {
    return nlohmann::json::parse(R"({
      "deviceId": "rig\"1", "uptimeSec": 12.5, "state": "recording",
      "video": {"targetFps": 30, "currentSegmentIndex": 3, "channels": [
        {"channel": 0, "fps": 29.9, "framesDelivered": 300, "framesLost": 1, "framesEncoded": 299, "bytesWritten": 5000,
         "bitrateKbps": 480, "avgEncodeMs": 4.5, "encoderQueueDepth": 0, "errors": 0,
         "health": {"state": "healthy", "stallEvents": 2, "reconnectAttempts": 5, "recoveries": 2, "totalDowntimeMs": 1500}},
        {"channel": 1, "fps": 0, "framesDelivered": 10, "health": {"state": "down"}}]},
      "sync": {"thresholdUs": 2000, "completeSets": 100, "partialSets": 5, "outOfSpecSets": 0, "meanSkewUs": 300,
               "maxSkewUs": 780, "lateFrames": 0, "inputDropped": 7,
               "skewHistogramUs": [{"le": 500, "count": 80}, {"le": 1000, "count": 100}]},
      "sensors": [{"id": "imu0", "type": "acceleration", "unit": "m/s^2", "values": {"x": 0.5, "z": 9.81}}],
      "control": {"mqttConnected": true, "commandsReceived": 4, "commandsRejected": 1},
      "storage": {"retentionEnabled": true, "retainedBytes": 900, "segmentsDeleted": 2}
    })");
}

bool has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }
}  // namespace

TEST(PrometheusFormat, RendersChannelCountersAndHealth) {
    const auto text = renderPrometheus(sampleStatus());
    EXPECT_TRUE(has(text, R"(gmsl_frames_delivered_total{device="rig\"1",channel="0"} 300)")) << text;
    EXPECT_TRUE(has(text, R"(gmsl_channel_up{device="rig\"1",channel="0"} 1)"));
    EXPECT_TRUE(has(text, R"(gmsl_channel_up{device="rig\"1",channel="1"} 0)"));
    EXPECT_TRUE(has(text, R"(gmsl_channel_recoveries_total{device="rig\"1",channel="0"} 2)"));
    EXPECT_TRUE(has(text, "# TYPE gmsl_frames_delivered_total counter"));
    EXPECT_TRUE(has(text, "# TYPE gmsl_channel_fps gauge"));
}

TEST(PrometheusFormat, HistogramIsCumulativeWithInfBucket) {
    const auto text = renderPrometheus(sampleStatus());
    EXPECT_TRUE(has(text, "# TYPE gmsl_sync_skew_us histogram"));
    EXPECT_TRUE(has(text, R"(gmsl_sync_skew_us_bucket{device="rig\"1",le="500"} 80)"));
    EXPECT_TRUE(has(text, R"(gmsl_sync_skew_us_bucket{device="rig\"1",le="+Inf"} 100)"));
    EXPECT_TRUE(has(text, R"(gmsl_sync_skew_us_count{device="rig\"1"} 100)"));
    EXPECT_TRUE(has(text, R"(gmsl_sync_skew_us_sum{device="rig\"1"} 30000)"));
}

TEST(PrometheusFormat, SensorsAndControlAreIncluded) {
    const auto text = renderPrometheus(sampleStatus());
    EXPECT_TRUE(has(text, R"(gmsl_sensor_value{device="rig\"1",sensor="imu0",type="acceleration",field="z",unit="m/s^2"} 9.81)"));
    EXPECT_TRUE(has(text, R"(gmsl_mqtt_connected{device="rig\"1"} 1)"));
    EXPECT_TRUE(has(text, R"(gmsl_storage_deleted_segments_total{device="rig\"1"} 2)"));
}

/// The text format requires every sample of a family to directly follow its header.
TEST(PrometheusFormat, EachFamilyIsDeclaredOnceAndContiguous) {
    std::istringstream in(renderPrometheus(sampleStatus()));
    std::map<std::string, int> declarations;
    std::string family;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("# TYPE ", 0) == 0) {
            family = line.substr(7, line.find(' ', 7) - 7);
            ++declarations[family];
        } else if (line.rfind("#", 0) != 0) {
            EXPECT_EQ(line.rfind(family, 0), 0u) << "sample outside its family: " << line;
        }
    }
    for (const auto& [name, count] : declarations) EXPECT_EQ(count, 1) << name;
}

TEST(Histogram, CountAtOrBelowUsesBucketEdges) {
    Histogram h(10, 100);
    for (int v : {5, 15, 25, 500, 2000}) h.record(v);
    EXPECT_EQ(h.countAtOrBelow(10), 1u);
    EXPECT_EQ(h.countAtOrBelow(20), 2u);
    EXPECT_EQ(h.countAtOrBelow(1000), 4u);
    EXPECT_EQ(h.countAtOrBelow(1000000), 4u) << "the overflow bucket has no finite upper edge";
}
