#pragma once

#include <atomic>
#include <functional>
#include <vector>

#include "capture/FsyncTriggerGenerator.hpp"
#include "capture/ICameraSource.hpp"
#include "control/IRecordingControl.hpp"
#include "sensor/SensorRecorder.hpp"
#include "storage/ChannelRecorder.hpp"
#include "storage/RecordingDispatcher.hpp"
#include "storage/SegmentScheduler.hpp"

namespace gmsl {

/// Implements remote-control operations on top of the pipeline components.
/// All validation of remote input happens here, at the trust boundary.
class RecordingController final : public IRecordingControl {
public:
    struct Targets {
        FsyncTriggerGenerator* trigger{nullptr};  // null in free-run mode
        std::vector<ICameraSource*> cameras;
        std::vector<ChannelRecorder*> recorders;
        RecordingDispatcher* dispatcher{nullptr};
        SegmentScheduler* scheduler{nullptr};
        SensorRecorder* sensorRecorder{nullptr};  // optional
        std::function<void()> statusReportRequest;  // optional
    };

    RecordingController(Targets targets, double initialFps, double minFps, double maxFps);

    void startRecording() override;
    void stopRecording() override;
    bool isRecording() const override;
    std::string setFrameRate(double fps) override;
    std::string setSegmentDuration(double seconds) override;
    std::string setBitrate(int kbps) override;
    void requestKeyframe() override;
    void requestStatusReport() override;

    double frameRate() const { return fps_.load(); }
    int bitrateKbps() const { return bitrate_.load(); }
    void setStatusReportRequest(std::function<void()> fn) { targets_.statusReportRequest = std::move(fn); }

private:
    Targets targets_;
    const double minFps_;
    const double maxFps_;
    std::atomic<double> fps_;
    std::atomic<int> bitrate_{0};
};

}  // namespace gmsl
