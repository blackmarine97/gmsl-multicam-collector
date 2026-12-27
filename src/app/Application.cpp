#include "app/Application.hpp"

#include <chrono>
#include <cmath>
#include <fstream>
#include <random>
#include <thread>

#include "app/SimulatedFaultControl.hpp"
#include "capture/DeviceCamera.hpp"
#include "capture/FileVideoSource.hpp"
#include "capture/LiveVideoSources.hpp"
#include "capture/SimulatedGmslCamera.hpp"
#include "capture/V4l2Device.hpp"
#include "codec/X264Encoder.hpp"
#include "control/RecordingCommands.hpp"
#include "core/Logger.hpp"
#include "core/TimeFormat.hpp"
#include "net/CurlHttpClient.hpp"
#include "sensor/CsvSensorSource.hpp"
#include "sensor/SimulatedSensors.hpp"
#include "storage/AsyncSegmentWriter.hpp"
#include "storage/H264SegmentFileWriter.hpp"
#include "storage/Mp4SegmentFileWriter.hpp"

namespace gmsl {

Application::Application(AppConfig config) : config_(std::move(config)) {
    config_.validate();
    build();
}

Application::~Application() {
    try {
        stop();
    } catch (const std::exception& e) {
        LOG_ERROR("app", "shutdown error: " << e.what());
    }
}

void Application::build() {
    const auto& v = config_.video;
    const auto& sim = config_.simulation;
    EncoderSettings enc;
    enc.width = v.width;
    enc.height = v.height;
    enc.fps = v.fps;
    enc.bitrateKbps = v.bitrateKbps;
    enc.keyintFrames = std::max(1, static_cast<int>(std::lround(v.keyintSeconds * v.fps)));
    enc.preset = v.preset;
    enc.tune = v.tune;
    enc.profile = v.profile;
    enc.threads = v.encoderThreads;
    X264EncoderFactory encoderFactory;
    {
        // Fail at startup: otherwise a bad preset/tune/profile only shows up as an
        // encode error on every frame and the run "succeeds" with no video.
        // Done before the run directory exists, so a bad setting leaves no empty run behind.
        auto probe = encoderFactory.create();
        probe->open(enc);
        probe->flush();
    }
    runDir_ = std::make_unique<RunDirectory>(config_.outputDir);
    std::size_t empty = 0;
    for (const auto& run : runDir_->previous()) empty += SegmentRetention::removeEmptyParts(run);
    if (empty > 0) LOG_WARN("app", "removed " << empty << " empty segment file(s) of a previous run");
    constexpr std::uint64_t kMB = 1024 * 1024;
    const RetentionPolicy limits{config_.storage.maxTotalMB * kMB, config_.storage.minFreeMB * kMB};
    const bool limited = limits.maxTotalBytes > 0 || limits.minFreeBytes > 0;
    if (limited) {
        // Before the first file of this run: a full disk would not take it.
        SegmentRetention startup(config_.outputDir, limits);
        for (const auto& run : runDir_->previous()) startup.addPreviousRun(run);
        startup.enforce();
    }
    runDir_->create();
    const std::filesystem::path out = runDir_->path();
    const auto channels = static_cast<std::size_t>(v.channels);

    // --- capture -----------------------------------------------------------
    const std::size_t frameBytes = VideoFrame::i420Size(v.width, v.height);
    pool_ = FrameBufferPool::create(frameBytes, channels * 4, channels * (v.encoderQueue + 8) + v.captureQueue);
    if (v.backend == "v4l2") {
        // FSYNC comes from the deserializer here; there is nothing to trigger in software.
        const PixelFormat format = parsePixelFormat(v.v4l2PixelFormat);
        for (int ch = 0; ch < v.channels; ++ch) {
            V4l2DeviceConfig device;
            device.path = v.v4l2Devices[static_cast<std::size_t>(ch)];
            device.width = v.width;
            device.height = v.height;
            device.fps = v.fps;
            device.format = format;
            cameras_.push_back(std::make_unique<DeviceCamera>(DeviceCameraConfig{ch, v.width, v.height, format},
                                                              std::make_unique<V4l2Device>(device), clock_, pool_));
        }
    } else if (v.backend == "file") {
        // Files are paced by the same FSYNC trigger as the simulated cameras, so
        // all channels take a frame on the same pulse.
        if (v.syncMode == SyncMode::Fsync) trigger_ = std::make_unique<FsyncTriggerGenerator>(clock_, v.fps);
        for (int ch = 0; ch < v.channels; ++ch) {
            FileVideoSourceConfig c;
            c.channel = ch;
            c.path = v.inputs[static_cast<std::size_t>(ch)];
            c.width = v.width;
            c.height = v.height;
            c.fps = v.fps;
            c.loop = v.loop;
            c.ffmpegPath = v.ffmpegPath;
            cameras_.push_back(std::make_unique<FileVideoSource>(c, clock_, trigger_.get(), pool_));
        }
    } else if (v.backend == "webcam" || v.backend == "network") {
        for (int ch = 0; ch < v.channels; ++ch) {
            const LiveSourceConfig c{ch,           v.inputs[static_cast<std::size_t>(ch)],
                                     v.width,      v.height,
                                     v.ffmpegPath, static_cast<int>(std::lround(v.fps)),
                                     v.webcamFormat};
            if (v.backend == "webcam")
                cameras_.push_back(std::make_unique<WebcamVideoSource>(c, clock_, pool_));
            else
                cameras_.push_back(std::make_unique<NetworkStreamVideoSource>(c, clock_, pool_));
        }
    } else {
        if (v.syncMode == SyncMode::Fsync) trigger_ = std::make_unique<FsyncTriggerGenerator>(clock_, v.fps);
        std::mt19937_64 rng(sim.seed);
        std::uniform_real_distribution<double> offsetUs(0.0, sim.maxSensorOffsetUs);
        std::uniform_real_distribution<double> ppm(-sim.freeRunPpm, sim.freeRunPpm);
        std::vector<ILinkFaultInjector*> faultInjectors;
        for (int ch = 0; ch < v.channels; ++ch) {
            CameraSimConfig c;
            c.channel = ch;
            c.width = v.width;
            c.height = v.height;
            c.fps = v.fps;
            c.mode = v.syncMode;
            c.sensorOffsetNs = usToNs(offsetUs(rng));
            c.jitterStdNs = usToNs(sim.jitterStdUs);
            c.latencyMinNs = msToNs(sim.latencyMinMs);
            c.latencyMaxNs = msToNs(sim.latencyMaxMs);
            c.dropProbability = sim.dropProbability;
            c.freeRunPpm = ppm(rng);
            c.seed = sim.seed * 1000 + static_cast<std::uint64_t>(ch);
            auto camera = std::make_unique<SimulatedGmslCamera>(c, clock_, trigger_.get(), pool_);
            faultInjectors.push_back(camera.get());
            cameras_.push_back(std::move(camera));
        }
        faults_ = std::make_unique<SimulatedFaultControl>(faultInjectors);
    }

    // --- encode + storage ----------------------------------------------------
    scheduler_ = std::make_unique<SegmentScheduler>(static_cast<TimestampNs>(v.segmentSeconds * 1e9));
    timeline_ = std::make_unique<SegmentTimeline>();
    manifest_ = std::make_shared<SegmentManifest>(out / "segments.csv");
    // Enough for the last few segments of every channel; segments.csv has them all.
    recentSegments_ = std::make_unique<RecentSegments>(channels * 8);
    manifest_->onAppend([this](const SegmentEntry& e) { recentSegments_->add(e); });
    if (limited) {
        retention_ = std::make_unique<SegmentRetention>(out, limits);
        // Earlier runs count towards the limits too, and are the first to go.
        retention_->onDeleted([this](const SegmentEntry& e) { recentSegments_->remove(e.file); });
        for (const auto& run : runDir_->previous()) retention_->addPreviousRun(run);
        manifest_->onAppend([this](const SegmentEntry& e) { retention_->onSegmentClosed(e); });
        manifest_->onIncomplete([this](const SegmentEntry& e) { retention_->onSegmentClosed(e); });
        // Also in between: on a full disk no segment closes, and nothing would make room.
        retentionTask_ = std::make_unique<PeriodicTask>("retention", std::chrono::seconds(1),
                                                        [this] { retention_->enforce(); });
    }
    std::vector<ChannelRecorder*> recorderPtrs;
    auto makeWriter = [&]() -> std::unique_ptr<ISegmentWriter> {
        // File I/O runs on a storage thread per channel, apart from encoding.
        if (v.container == "mp4")
            return std::make_unique<AsyncSegmentWriter>(std::make_unique<Mp4SegmentFileWriter>(out, manifest_));
        return std::make_unique<AsyncSegmentWriter>(std::make_unique<H264SegmentFileWriter>(out, manifest_));
    };
    for (int ch = 0; ch < v.channels; ++ch) {
        recorders_.push_back(
            std::make_unique<ChannelRecorder>(ch, encoderFactory.create(), enc, makeWriter(), v.encoderQueue));
        recorderPtrs.push_back(recorders_.back().get());
    }
    dispatcher_ = std::make_unique<RecordingDispatcher>(recorderPtrs, *scheduler_, timeline_.get());
    if (config_.sync.dropOutOfSpec) dispatcher_->dropSetsAbove(msToNs(config_.sync.maxSkewMs));

    // --- sync ----------------------------------------------------------------
    syncStage_ = std::make_unique<SyncStage>(config_.syncConfig(), clock_, v.captureQueue);
    syncMonitor_ = std::make_unique<SyncMonitor>(v.channels, msToNs(config_.sync.maxSkewMs));
    syncLogger_ = std::make_unique<SyncCsvLogger>(out, v.channels, [this] { return dispatcher_->segment(); });
    syncStage_->addListener(*syncMonitor_);
    syncStage_->addListener(*dispatcher_);
    syncStage_->addListener(*syncLogger_);  // after the dispatcher, which decides the segment

    // --- sensors -------------------------------------------------------------
    sensorCache_ = std::make_unique<SensorSnapshotCache>();
    if (config_.sensors.enabled) {
        sensorSampler_ = std::make_unique<SensorSampler>(clock_);
        const auto& sc = config_.sensors;
        if (sc.source == "csv") {
            // Recorded data; a type without a file is left out.
            if (!sc.temperatureCsv.empty())
                sensorSampler_->addSensor(std::make_unique<CsvSensorSource>("temp0", SensorKind::Temperature,
                                                                            sc.temperatureCsv, sc.temperatureHz, sc.loop));
            if (!sc.humidityCsv.empty())
                sensorSampler_->addSensor(std::make_unique<CsvSensorSource>("humidity0", SensorKind::Humidity,
                                                                            sc.humidityCsv, sc.humidityHz, sc.loop));
            if (!sc.accelerationCsv.empty())
                sensorSampler_->addSensor(std::make_unique<CsvSensorSource>(
                    "imu0", SensorKind::Acceleration, sc.accelerationCsv, sc.accelerometerHz, sc.loop));
        } else {
            sensorSampler_->addSensor(
                std::make_unique<SimulatedTemperatureSensor>("temp0", sc.temperatureHz, sim.seed + 101));
            sensorSampler_->addSensor(std::make_unique<SimulatedHumiditySensor>("humidity0", sc.humidityHz, sim.seed + 102));
            sensorSampler_->addSensor(
                std::make_unique<SimulatedAccelerometer>("imu0", sc.accelerometerHz, sim.seed + 103));
        }
        sensorRecorder_ = std::make_unique<SensorRecorder>(out, *timeline_, 4096);
        sensorSampler_->addSink(*sensorRecorder_);
        sensorSampler_->addSink(*sensorCache_);
    }

    // --- control -------------------------------------------------------------
    std::vector<IVideoSource*> cameraPtrs;
    for (auto& c : cameras_) cameraPtrs.push_back(c.get());
    RecordingController::Targets targets;
    targets.trigger = trigger_.get();
    targets.cameras = cameraPtrs;
    targets.recorders = recorderPtrs;
    targets.dispatcher = dispatcher_.get();
    targets.scheduler = scheduler_.get();
    targets.sensorRecorder = sensorRecorder_.get();
    controller_ = std::make_unique<RecordingController>(targets, v.fps, v.minFps, v.maxFps);
    commands_ = std::make_unique<CommandDispatcher>();
    registerRecordingCommands(*commands_, *controller_);
    if (faults_) registerFaultCommands(*commands_, *faults_);

    if (config_.mqtt.enabled) {
        mqtt::ClientConfig mc;
        mc.host = config_.mqtt.host;
        mc.port = static_cast<std::uint16_t>(config_.mqtt.port);
        mc.connect.clientId = config_.deviceId;
        mc.connect.keepAliveSec = static_cast<std::uint16_t>(config_.mqtt.keepAliveSec);
        mc.connect.will = mqtt::Will{MqttControlChannel::onlineTopic(config_.deviceId), "false", 0, true};
        if (!config_.mqtt.username.empty()) mc.connect.username = config_.mqtt.username;
        if (!config_.mqtt.password.empty()) mc.connect.password = config_.mqtt.password;
        if (config_.mqtt.tls.enabled) {
            const auto& t = config_.mqtt.tls;
            mc.tls = net::TlsOptions{t.caFile, t.certFile, t.keyFile, t.verifyPeer};
        }
        mqttClient_ = std::make_unique<mqtt::Client>(mc);
        controlChannel_ = std::make_unique<MqttControlChannel>(
            *mqttClient_, *commands_, config_.deviceId, SharedTopics{config_.mqtt.controlTopic, config_.mqtt.statusTopic});
        controlChannel_->attach();
    }

    // --- channel supervision ---------------------------------------------------
    if (config_.health.enabled) {
        SupervisorConfig sc;
        sc.stallTimeoutNs = msToNs(config_.health.stallTimeoutMs);
        sc.reconnectMinNs = msToNs(config_.health.reconnectMinMs);
        sc.reconnectMaxNs = msToNs(config_.health.reconnectMaxMs);
        supervisor_ = std::make_unique<ChannelSupervisor>(cameraPtrs, clock_, sc);
        if (controlChannel_) {
            supervisor_->onEvent([this](const ChannelHealth& h, const std::string& detail) {
                controlChannel_->publishEvent({{"type", "channel_state"},
                                               {"channel", h.channel},
                                               {"state", toString(h.state)},
                                               {"detail", detail},
                                               {"timestamp", utcIso8601Now()}});
            });
        }
    }

    // --- status --------------------------------------------------------------
    StatusAggregator::Sources src;
    src.deviceId = config_.deviceId;
    src.clock = &clock_;
    src.syncMode = toString(v.syncMode);
    src.resolution = std::to_string(v.width) + "x" + std::to_string(v.height);
    src.cameras = cameraPtrs;
    src.recorders = recorderPtrs;
    src.syncStage = syncStage_.get();
    src.syncMonitor = syncMonitor_.get();
    src.scheduler = scheduler_.get();
    src.dispatcher = dispatcher_.get();
    src.controller = controller_.get();
    src.sensors = sensorCache_.get();
    src.mqttClient = mqttClient_.get();
    src.controlChannel = controlChannel_.get();
    src.supervisor = supervisor_.get();
    src.retention = retention_.get();
    src.segments = recentSegments_.get();
    src.runDirectory = runDir_->path().filename().string();
    aggregator_ = std::make_unique<StatusAggregator>(src);

    if (config_.status.enabled) {
        const std::chrono::milliseconds timeout(config_.status.timeoutMs);
        const HttpClientOptions options{config_.status.authToken, config_.status.caFile};
        // libcurl when the build has it; cpp-httplib otherwise.
        if (CurlHttpClient::available())
            httpClient_ = std::make_unique<CurlHttpClient>(config_.status.baseUrl, timeout, options);
        else
            httpClient_ = std::make_unique<HttpLibClient>(config_.status.baseUrl, timeout, options);
        reporter_ = std::make_unique<StatusReporter>(
            *aggregator_, *httpClient_, "/status",
            std::chrono::milliseconds(static_cast<long long>(config_.status.intervalSec * 1000)),
            // Backing off after failures still retries within the 30 s the assignment allows.
            std::chrono::milliseconds(static_cast<long long>(StatusConfig::kMaxIntervalSec * 1000)));
        controller_->setStatusReportRequest([this] { reporter_->requestImmediateReport(); });
    }
    if (controlChannel_ && !config_.mqtt.statusTopic.empty()) {
        mqttStatus_ = std::make_unique<PeriodicTask>(
            "mqtt-status", std::chrono::milliseconds(static_cast<long long>(config_.mqtt.statusIntervalSec * 1000)),
            [this] { controlChannel_->publishStatus(aggregator_->collectStatus()); });
    }
    if (config_.metrics.enabled)
        metrics_ = std::make_unique<MetricsServer>(*aggregator_, config_.metrics.bindAddress, config_.metrics.port);
}

void Application::start() {
    if (started_) return;
    started_ = true;
    {
        std::ofstream cfg(runDir_->path() / "config_used.json");
        cfg << config_.toJson().dump(2) << '\n';
    }
    LOG_INFO("app", "starting " << config_.video.channels << "ch " << config_.video.width << 'x' << config_.video.height
                                << " @" << config_.video.fps << "fps, sync=" << toString(config_.video.syncMode)
                                << ", output=" << runDir_->path().string());

    if (retentionTask_) retentionTask_->start();
    // Consumers first so no frame is produced into a stopped stage.
    for (auto& r : recorders_) r->start();
    syncStage_->start();
    for (auto& c : cameras_) c->start(*syncStage_);
    if (trigger_) trigger_->start();
    if (supervisor_) supervisor_->start();

    if (sensorRecorder_) sensorRecorder_->start();
    if (sensorSampler_) sensorSampler_->start();
    if (reporter_) reporter_->start();
    if (mqttClient_) mqttClient_->start();
    if (mqttStatus_) mqttStatus_->start();
    if (metrics_) metrics_->start();
}

void Application::stop() {
    if (!started_ || stopped_) return;
    stopped_ = true;
    LOG_INFO("app", "stopping");

    if (metrics_) metrics_->stop();
    if (supervisor_) supervisor_->stop();  // before the cameras, or stopping reads as a stall
    if (mqttStatus_) mqttStatus_->stop();
    if (controlChannel_) controlChannel_->refuseCommands();  // none may start a recording again
    // Producers first, then drain downstream in order -> no frame is lost in a queue.
    if (trigger_) trigger_->stop();
    for (auto& c : cameras_) c->stop();
    syncStage_->stop();
    timeline_->close();  // no more video: queued sensor samples need not wait for it
    for (auto& r : recorders_) r->stop();
    if (retentionTask_) retentionTask_->stop();
    if (sensorSampler_) sensorSampler_->stop();
    if (sensorRecorder_) sensorRecorder_->stop();
    controller_->stopRecording();  // final status shows "idle"
    if (mqttClient_) {
        // The broker keeps the last status for new subscribers: it must not say "recording" for ever.
        if (mqttStatus_) controlChannel_->publishStatus(aggregator_->collectStatus());
        controlChannel_->announceOffline();
        mqttClient_->stop();
    }
    if (reporter_) reporter_->stop();
    writeRunSummary();
}

void Application::writeRunSummary() {
    nlohmann::json summary = aggregator_->collectStatus();
    summary["runDirectory"] = runDir_->path().filename().string();
    summary["config"] = config_.toJson();
    if (reporter_) {
        const auto r = reporter_->stats();
        summary["statusReporting"] = {{"sent", r.sent}, {"failed", r.failed}, {"lastError", r.lastError}};
    }
    std::ofstream out(runDir_->path() / "run_summary.json");
    out << summary.dump(2) << '\n';

    const SyncReport s = syncMonitor_->snapshot();
    LOG_INFO("app", "sync summary: sets=" << s.sets << " complete=" << s.completeSets << " partial=" << s.partialSets
                                          << " outOfSpec=" << s.outOfSpecSets << " skew(us) mean=" << s.meanSkewUs
                                          << " p99=" << s.p99SkewUs << " max=" << s.maxSkewUs
                                          << " threshold=" << s.thresholdUs);
}

std::optional<std::string> Application::pipelineError() const {
    const auto errorOf = [](const std::shared_future<void>& stage) -> std::optional<std::string> {
        if (stage.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
        try {
            stage.get();
            return std::nullopt;
        } catch (const std::exception& e) {
            return e.what();
        } catch (...) {
            return "unknown exception";
        }
    };
    if (auto e = errorOf(syncStage_->finished())) return "sync stage: " + *e;
    for (const auto& r : recorders_)
        if (auto e = errorOf(r->finished())) return "recorder ch" + std::to_string(r->channel()) + ": " + *e;
    return std::nullopt;
}

int Application::run(const std::atomic<bool>& stopRequested) {
    using namespace std::chrono;
    start();
    const auto begin = steady_clock::now();
    auto lastLog = begin;
    while (!stopRequested.load()) {
        std::this_thread::sleep_for(100ms);
        if (const auto error = pipelineError()) {
            LOG_ERROR("app", "stopping early: " << *error);
            break;
        }
        const auto now = steady_clock::now();
        if (config_.durationSec > 0 && now - begin >= duration<double>(config_.durationSec)) break;
        if (now - lastLog >= 5s) {
            lastLog = now;
            const SyncReport s = syncMonitor_->snapshot();
            const auto st = syncStage_->stats();
            LOG_INFO("app", "sets=" << s.sets << " partial=" << s.partialSets << " outOfSpec=" << s.outOfSpecSets
                                    << " maxSkew=" << s.maxSkewUs << "us p99=" << s.p99SkewUs
                                    << "us inputDropped=" << st.inputDropped << " segment=" << scheduler_->currentIndex()
                                    << " recording=" << (controller_->isRecording() ? "yes" : "no"));
        }
    }
    stop();

    if (const auto error = pipelineError()) {  // may also have failed while draining
        LOG_ERROR("app", "pipeline failed, the recording is incomplete: " << *error);
        return kExitPipelineFailed;
    }
    std::uint64_t errors = 0;
    for (const auto& r : recorders_) errors += r->stats().errors;
    if (errors > 0) {
        LOG_ERROR("app", errors << " encode/write error(s) during the run; some video is missing");
        return kExitRecordingErrors;
    }
    const std::uint64_t rows = syncLogger_->writeErrors() + (sensorRecorder_ ? sensorRecorder_->writeErrors() : 0);
    if (rows > 0) {
        LOG_ERROR("app", rows << " sensor or sync log row(s) could not be written");
        return kExitRecordingErrors;
    }
    return 0;
}

}  // namespace gmsl
