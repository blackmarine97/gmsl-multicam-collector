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
            {"maxSkewUs", r.maxSkewUs},         {"missingFramesPerChannel", r.missingPerChannel}};
}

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
        channels.push_back(std::move(ch));
    }
    if (refreshRates) {
        lastAt_ = now;
        ratesValid_ = true;
    }

    const SyncStageStats stage = s_.syncStage->stats();
    nlohmann::json sync = toJson(s_.syncMonitor->snapshot());
    sync["lateFrames"] = stage.lateFrames;
    sync["inputDropped"] = stage.inputDropped;
    sync["queueDepth"] = stage.queueDepth;

    nlohmann::json sensors = nlohmann::json::array();
    if (s_.sensors) {
        for (const auto& sample : s_.sensors->latest()) {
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
    }

    nlohmann::json control = {{"mqttEnabled", s_.mqttClient != nullptr}, {"mqttConnected", false}};
    if (s_.mqttClient) control["mqttConnected"] = s_.mqttClient->isConnected();
    if (s_.controlChannel) {
        control["commandsReceived"] = s_.controlChannel->commandsReceived();
        control["commandsRejected"] = s_.controlChannel->commandsRejected();
    }

    nlohmann::json storage = {{"retentionEnabled", s_.retention != nullptr}};
    if (s_.retention) {
        const RetentionStats r = s_.retention->stats();
        storage["retainedBytes"] = r.retainedBytes;
        storage["segmentsDeleted"] = r.segmentsDeleted;
        storage["bytesDeleted"] = r.bytesDeleted;
    }

    const bool recording = s_.controller->isRecording();
    return {{"deviceId", s_.deviceId},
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
