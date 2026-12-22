#pragma once

#include <mutex>
#include <string>
#include <vector>

#include "app/RecordingController.hpp"
#include "capture/ChannelSupervisor.hpp"
#include "capture/IVideoSource.hpp"
#include "net/MqttClient.hpp"
#include "net/MqttControlChannel.hpp"
#include "net/StatusReporter.hpp"
#include "sensor/SensorRecorder.hpp"
#include "storage/ChannelRecorder.hpp"
#include "storage/RecentSegments.hpp"
#include "storage/RecordingDispatcher.hpp"
#include "storage/SegmentRetention.hpp"
#include "sync/SyncMonitor.hpp"
#include "sync/SyncStage.hpp"

namespace gmsl {

/// Read-only view over all components that turns their counters into the
/// DeviceStatus JSON document. Rates (fps, kbps) are derived from the delta
/// between two consecutive snapshots.
class StatusAggregator final : public IStatusProvider {
public:
    struct Sources {
        std::string deviceId;
        const IClock* clock{nullptr};
        std::string syncMode;
        std::string resolution;
        std::vector<IVideoSource*> cameras;
        std::vector<ChannelRecorder*> recorders;
        SyncStage* syncStage{nullptr};
        SyncMonitor* syncMonitor{nullptr};
        SegmentScheduler* scheduler{nullptr};
        const RecordingDispatcher* dispatcher{nullptr};  // optional: skipped sets
        RecordingController* controller{nullptr};
        SensorSnapshotCache* sensors{nullptr};       // optional
        mqtt::Client* mqttClient{nullptr};            // optional
        MqttControlChannel* controlChannel{nullptr};  // optional
        ChannelSupervisor* supervisor{nullptr};       // optional
        SegmentRetention* retention{nullptr};         // optional
        const RecentSegments* segments{nullptr};      // optional: saved file list
        std::string runDirectory;                     // optional: run_<UTC> the files are in
    };

    explicit StatusAggregator(Sources sources);
    nlohmann::json collectStatus() override;

private:
    static constexpr double kMinRateWindowSec = 0.5;

    Sources s_;
    const TimestampNs startedAt_;
    std::mutex mutex_;
    TimestampNs lastAt_;
    bool ratesValid_{false};
    std::vector<std::uint64_t> lastFrames_;
    std::vector<std::uint64_t> lastBytes_;
    std::vector<double> lastFps_;
    std::vector<double> lastKbps_;
};

nlohmann::json toJson(const SyncReport& report);

}  // namespace gmsl
