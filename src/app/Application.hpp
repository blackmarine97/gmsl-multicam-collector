#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/AppConfig.hpp"
#include "app/RecordingController.hpp"
#include "app/StatusAggregator.hpp"
#include "capture/ChannelSupervisor.hpp"
#include "capture/FsyncTriggerGenerator.hpp"
#include "capture/IVideoSource.hpp"
#include "control/ControlCommand.hpp"
#include "core/PeriodicTask.hpp"
#include "control/FaultCommands.hpp"
#include "net/HttpClient.hpp"
#include "net/MetricsServer.hpp"
#include "net/MqttClient.hpp"
#include "net/MqttControlChannel.hpp"
#include "net/StatusReporter.hpp"
#include "sensor/SensorRecorder.hpp"
#include "sensor/SensorSampler.hpp"
#include "storage/ChannelRecorder.hpp"
#include "storage/RecentSegments.hpp"
#include "storage/RecordingDispatcher.hpp"
#include "storage/RunDirectory.hpp"
#include "storage/SegmentManifest.hpp"
#include "storage/SegmentRetention.hpp"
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
///   ChannelSupervisor -> Camera[0..N).reconnect() when a channel stops delivering
class Application {
public:
    explicit Application(AppConfig config);
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    void start();
    void stop();

    static constexpr int kExitRecordingErrors = 3;
    static constexpr int kExitPipelineFailed = 4;

    /// start(), wait for durationSec or `stopRequested`, stop().
    /// Returns 0, kExitRecordingErrors if any video could not be encoded or saved, or
    /// kExitPipelineFailed if a stage thread ended with an exception: the run then stops
    /// at once, in the normal order, so what was recorded before it is saved.
    int run(const std::atomic<bool>& stopRequested);

    const AppConfig& config() const { return config_; }
    /// Where this run records: a new directory inside config().outputDir.
    const std::filesystem::path& runDirectory() const { return runDir_->path(); }
    IRecordingControl& control() { return *controller_; }
    SyncReport syncReport() const { return syncMonitor_->snapshot(); }
    nlohmann::json status() { return aggregator_->collectStatus(); }
    /// Null when health supervision is disabled.
    ChannelSupervisor* supervisor() { return supervisor_.get(); }
    /// Null on real hardware (backend v4l2).
    IFaultControl* faults() { return faults_.get(); }
    /// Null when metrics are disabled.
    MetricsServer* metrics() { return metrics_.get(); }

private:
    void build();
    void writeRunSummary();
    /// What ended a pipeline stage early, if anything did.
    std::optional<std::string> pipelineError() const;

    AppConfig config_;
    SteadyClock clock_;
    bool started_{false};
    bool stopped_{false};

    std::unique_ptr<RunDirectory> runDir_;  // first member: its lock outlives everything that writes
    std::shared_ptr<FrameBufferPool> pool_;
    std::unique_ptr<FsyncTriggerGenerator> trigger_;
    std::vector<std::unique_ptr<IVideoSource>> cameras_;
    std::unique_ptr<ChannelSupervisor> supervisor_;
    std::unique_ptr<IFaultControl> faults_;

    std::unique_ptr<SegmentScheduler> scheduler_;
    std::unique_ptr<SegmentTimeline> timeline_;  // outlives the dispatcher and the sensor recorder
    std::unique_ptr<SegmentRetention> retention_;      // declared before the manifest that calls it
    std::unique_ptr<RecentSegments> recentSegments_;  // likewise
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
    std::unique_ptr<PeriodicTask> retentionTask_;
    std::unique_ptr<PeriodicTask> mqttStatus_;  // status on the shared MQTT status topic
    std::unique_ptr<MetricsServer> metrics_;
};

}  // namespace gmsl
