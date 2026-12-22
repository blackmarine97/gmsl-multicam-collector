#include "app/StatusAggregator.hpp"

#include <cmath>

#include "core/TimeFormat.hpp"

namespace gmsl {

nlohmann::json toJson(const SyncReport& r) {
    const double inSpecRatio =
        r.completeSets ? static_cast<double>(r.completeSets - r.outOfSpecSets) / static_cast<double>(r.completeSets)
                       : 0.0;
    nlohmann::json buckets = nlohmann::json::array();
    for (const auto& [le, count] : r.skewBucketsUs) buckets.push_back({{"le", le}, {"count", count}});
    return {{"skewHistogramUs", buckets},
            {"thresholdUs", r.thresholdUs},     {"sets", r.sets},
            {"completeSets", r.completeSets},   {"partialSets", r.partialSets},
            {"outOfSpecSets", r.outOfSpecSets}, {"inSpecRatio", inSpecRatio},
            {"meanSkewUs", std::round(r.meanSkewUs * 10.0) / 10.0},
            {"p50SkewUs", r.p50SkewUs},         {"p99SkewUs", r.p99SkewUs},
            {"maxSkewUs", r.maxSkewUs},         {"missingFramesPerChannel", r.missingPerChannel},
            {"windowSets", r.windowSets},       {"windowCompleteSets", r.windowCompleteSets},
            {"windowMaxSkewUs", r.windowMaxSkewUs}, {"locked", r.locked}};
}

namespace {
constexpr double kStandardGravity = 9.80665;

double round3(double v) { return std::round(v * 1000.0) / 1000.0; }

/// sensor_status of the assignment: one number per sensor type, null until a sample exists.
/// Acceleration is the magnitude with gravity removed, so a device at rest reads ~0.
nlohmann::json sensorSummary(const std::vector<SensorSample>& samples) {
    nlohmann::json summary = {{"temperature", nullptr}, {"humidity", nullptr}, {"acceleration", nullptr}};
    for (const auto& sample : samples) {
        if (sample.values.empty()) continue;
        switch (sample.descriptor->kind) {
            case SensorKind::Temperature: summary["temperature"] = round3(sample.values[0]); break;
            case SensorKind::Humidity: summary["humidity"] = round3(sample.values[0]); break;
            case SensorKind::Acceleration: {
                double sq = 0;
                for (double v : sample.values) sq += v * v;
                summary["acceleration"] = round3(std::fabs(std::sqrt(sq) - kStandardGravity));
                break;
            }
        }
    }
    return summary;
}
}  // namespace

StatusAggregator::StatusAggregator(Sources sources)
    : s_(std::move(sources)),
      startedAt_(s_.clock->now()),
      lastAt_(startedAt_),
      lastFrames_(s_.cameras.size(), 0),
      lastBytes_(s_.recorders.size(), 0),
      lastFps_(s_.cameras.size(), 0.0),
      lastKbps_(s_.recorders.size(), 0.0) {}

nlohmann::json StatusAggregator::collectStatus() {
    std::lock_guard lock(mutex_);
    const TimestampNs now = s_.clock->now();
    const double dt = std::max(1e-3, static_cast<double>(now - lastAt_) / static_cast<double>(kNsPerSec));
    // Snapshots taken right after one another (final report + run summary) keep
    // the previous rates: a delta over a few ms would just read as 0.
    const bool refreshRates = !ratesValid_ || dt >= kMinRateWindowSec;

    const std::vector<ChannelHealth> health = s_.supervisor ? s_.supervisor->snapshot() : std::vector<ChannelHealth>{};

    nlohmann::json channels = nlohmann::json::array();
    nlohmann::json channelStatus = nlohmann::json::array();
    for (std::size_t i = 0; i < s_.cameras.size(); ++i) {
        const CameraStats cam = s_.cameras[i]->stats();
        if (refreshRates) {
            lastFps_[i] = std::round(static_cast<double>(cam.framesDelivered - lastFrames_[i]) / dt * 100.0) / 100.0;
            lastFrames_[i] = cam.framesDelivered;
        }
        nlohmann::json ch = {{"channel", s_.cameras[i]->channel()},
                             {"fps", lastFps_[i]},
                             {"framesDelivered", cam.framesDelivered},
                             {"framesLost", cam.framesLost},
                             {"triggersMissed", cam.triggersMissed}};
        if (i < s_.recorders.size()) {
            const RecorderStats rec = s_.recorders[i]->stats();
            if (refreshRates) {
                lastKbps_[i] = std::round(static_cast<double>(rec.bytesWritten - lastBytes_[i]) * 8.0 / 1000.0 / dt);
                lastBytes_[i] = rec.bytesWritten;
            }
            ch["framesEncoded"] = rec.framesEncoded;
            ch["bytesWritten"] = rec.bytesWritten;
            ch["bitrateKbps"] = lastKbps_[i];
            ch["avgEncodeMs"] = std::round(rec.avgEncodeMs * 100.0) / 100.0;
            ch["encoderQueueDepth"] = rec.queueDepth;
            ch["segmentsClosed"] = rec.segmentsClosed;
            ch["errors"] = rec.errors;
        }
        if (i < health.size()) {
            ch["health"] = {{"state", toString(health[i].state)},
                            {"stallEvents", health[i].stallEvents},
                            {"reconnectAttempts", health[i].reconnectAttempts},
                            {"recoveries", health[i].recoveries},
                            {"totalDowntimeMs", std::round(nsToMs(health[i].totalDowntimeNs))}};
        }
        // queue_length: frames waiting for this channel's encoder.
        channelStatus.push_back({{"id", ch["channel"]},
                                 {"fps", ch["fps"]},
                                 {"queue_length", ch.value("encoderQueueDepth", std::uint64_t{0})}});
        channels.push_back(std::move(ch));
    }
    if (refreshRates) {
        lastAt_ = now;
        ratesValid_ = true;
    }

    const SyncStageStats stage = s_.syncStage->stats();
    const SyncReport syncReport = s_.syncMonitor->snapshot();
    nlohmann::json sync = toJson(syncReport);
    sync["lateFrames"] = stage.lateFrames;
    sync["inputDropped"] = stage.inputDropped;
    sync["queueDepth"] = stage.queueDepth;
    if (s_.dispatcher) sync["skippedSets"] = s_.dispatcher->skippedSets();

    nlohmann::json sensors = nlohmann::json::array();
    const std::vector<SensorSample> latestSamples = s_.sensors ? s_.sensors->latest() : std::vector<SensorSample>{};
    for (const auto& sample : latestSamples) {
        nlohmann::json values = nlohmann::json::object();
        const auto& fields = sample.descriptor->fields;
        for (std::size_t k = 0; k < sample.values.size() && k < fields.size(); ++k)
            values[fields[k]] = std::round(sample.values[k] * 1e4) / 1e4;
        sensors.push_back({{"id", sample.descriptor->id},
                           {"type", toString(sample.descriptor->kind)},
                           {"unit", sample.descriptor->unit},
                           {"timestampNs", sample.timestampNs},
                           {"values", values}});
    }

    nlohmann::json control = {{"mqttEnabled", s_.mqttClient != nullptr}, {"mqttConnected", false}};
    if (s_.mqttClient) control["mqttConnected"] = s_.mqttClient->isConnected();
    if (s_.controlChannel) {
        control["commandsReceived"] = s_.controlChannel->commandsReceived();
        control["commandsRejected"] = s_.controlChannel->commandsRejected();
        control["statusPublished"] = s_.controlChannel->statusPublished();
    }

    nlohmann::json storage = {{"retentionEnabled", s_.retention != nullptr}};
    if (s_.retention) {
        const RetentionStats r = s_.retention->stats();
        storage["retainedBytes"] = r.retainedBytes;
        storage["segmentsDeleted"] = r.segmentsDeleted;
        storage["bytesDeleted"] = r.bytesDeleted;
    }
    if (!s_.runDirectory.empty()) storage["runDirectory"] = s_.runDirectory;
    if (s_.segments) {
        const RecentSegments::Snapshot saved = s_.segments->snapshot();
        nlohmann::json files = nlohmann::json::array();
        for (const SegmentEntry& e : saved.recent)
            files.push_back({{"channel", e.channel},
                             {"index", e.index},
                             {"file", e.file},
                             {"frames", e.frames},
                             {"bytes", e.bytes}});
        storage["filesClosed"] = saved.filesClosed;
        storage["bytesClosed"] = saved.bytesClosed;
        storage["files"] = std::move(files);
    }

    const bool recording = s_.controller->isRecording();
    return {// The three sections named in the assignment's status example; the rest is detail.
            {"channel_status", channelStatus},
            {"sync_status",
             {{"max_offset_ms", round3(static_cast<double>(syncReport.windowMaxSkewUs) / 1000.0)},
              {"locked", syncReport.locked}}},
            {"sensor_status", sensorSummary(latestSamples)},
            {"deviceId", s_.deviceId},
            {"timestamp", utcIso8601Now()},
            {"uptimeSec", std::round(static_cast<double>(now - startedAt_) / 1e7) / 100.0},
            {"state", recording ? "recording" : "idle"},
            {"video",
             {{"targetFps", s_.controller->frameRate()},
              {"syncMode", s_.syncMode},
              {"resolution", s_.resolution},
              {"segmentDurationSec", static_cast<double>(s_.scheduler->duration()) / static_cast<double>(kNsPerSec)},
              {"currentSegmentIndex", s_.scheduler->currentIndex()},
              {"channels", channels}}},
            {"sync", sync},
            {"sensors", sensors},
            {"control", control},
            {"storage", storage}};
}

}  // namespace gmsl
