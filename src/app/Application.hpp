#pragma once

#include <atomic>
#include <memory>
#include <vector>

#include "app/AppConfig.hpp"
#include "app/RecordingController.hpp"
#include "app/StatusAggregator.hpp"
#include "capture/FsyncTriggerGenerator.hpp"
#include "capture/SimulatedGmslCamera.hpp"
#include "control/ControlCommand.hpp"
#include "net/HttpClient.hpp"
#include "net/MqttClient.hpp"
#include "net/MqttControlChannel.hpp"
#include "net/StatusReporter.hpp"
#include "sensor/SensorRecorder.hpp"
#include "sensor/SensorSampler.hpp"
#include "storage/ChannelRecorder.hpp"
#include "storage/RecordingDispatcher.hpp"
#include "storage/SegmentManifest.hpp"
#include "storage/SegmentScheduler.hpp"
#include "sync/SyncCsvLogger.hpp"
#include "sync/SyncMonitor.hpp"
#include "sync/SyncStage.hpp"

namespace gmsl {

/// Composition root: the only place that knows concrete types. It builds the
/// object graph from AppConfig, starts it in dependency order (consumers
/// before producers) and stops it in reverse (producers first, then drain).
///
///   FsyncTrigger -> Camera[0..N) -> SyncStage -> {SyncMonitor, SyncCsvLogger,
///                                               RecordingDispatcher -> ChannelRecorder[0..N)}
///   SensorSampler -> {SensorRecorder, SensorSnapshotCache}
///   StatusReporter (HTTP)  <- StatusAggregator
///   MqttClient -> MqttControlChannel -> CommandDispatcher -> RecordingController
class Application {
public:
    explicit Application(AppConfig config);
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    void start();
    void stop();

    /// start(), wait for durationSec or `stopRequested`, stop(). Returns exit code.
    int run(const std::atomic<bool>& stopRequested);

    const AppConfig& config() const { return config_; }
    IRecordingControl& control() { return *controller_; }
    SyncReport syncReport() const { return syncMonitor_->snapshot(); }
    nlohmann::json status() { return aggregator_->collectStatus(); }

private:
    void build();
    void writeRunSummary();

    AppConfig config_;
    SteadyClock clock_;
    bool started_{false};
    bool stopped_{false};

    std::shared_ptr<FrameBufferPool> pool_;
    std::unique_ptr<FsyncTriggerGenerator> trigger_;
    std::vector<std::unique_ptr<SimulatedGmslCamera>> cameras_;

    std::unique_ptr<SegmentScheduler> scheduler_;
    std::shared_ptr<SegmentManifest> manifest_;
    std::vector<std::unique_ptr<ChannelRecorder>> recorders_;
    std::unique_ptr<RecordingDispatcher> dispatcher_;

    std::unique_ptr<SyncStage> syncStage_;
    std::unique_ptr<SyncMonitor> syncMonitor_;
    std::unique_ptr<SyncCsvLogger> syncLogger_;

    std::unique_ptr<SensorSampler> sensorSampler_;
    std::unique_ptr<SensorRecorder> sensorRecorder_;
    std::unique_ptr<SensorSnapshotCache> sensorCache_;

    std::unique_ptr<RecordingController> controller_;
    std::unique_ptr<CommandDispatcher> commands_;
    std::unique_ptr<mqtt::Client> mqttClient_;
    std::unique_ptr<MqttControlChannel> controlChannel_;

    std::unique_ptr<StatusAggregator> aggregator_;
    std::unique_ptr<IHttpClient> httpClient_;
    std::unique_ptr<StatusReporter> reporter_;
};

}  // namespace gmsl
