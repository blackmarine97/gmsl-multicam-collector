#include "app/RecordingController.hpp"

#include <cmath>
#include <sstream>
#include <string>

#include "app/RecordingLimits.hpp"
#include "core/Logger.hpp"

namespace gmsl {

RecordingController::RecordingController(Targets targets, double initialFps, double minFps, double maxFps)
    : targets_(std::move(targets)), minFps_(minFps), maxFps_(maxFps), fps_(initialFps) {}

void RecordingController::startRecording() {
    targets_.dispatcher->setRecording(true);
    if (targets_.sensorRecorder) targets_.sensorRecorder->setRecording(true);
}

void RecordingController::stopRecording() {
    targets_.dispatcher->setRecording(false);
    if (targets_.sensorRecorder) targets_.sensorRecorder->setRecording(false);
}

bool RecordingController::isRecording() const { return targets_.dispatcher->isRecording(); }

std::string RecordingController::setFrameRate(double fps) {
    if (!std::isfinite(fps) || fps < minFps_ || fps > maxFps_) {
        std::ostringstream os;
        os << "fps must be within [" << minFps_ << ", " << maxFps_ << "]";
        return os.str();
    }
    if (targets_.trigger) {
        targets_.trigger->setFrameRate(fps);  // all sensors follow the shared pulse
    } else {
        for (auto* cam : targets_.cameras) cam->setFrameRate(fps);
    }
    for (auto* r : targets_.recorders) r->setFrameRate(fps);
    fps_.store(fps);
    LOG_INFO("control", "frame rate set to " << fps);
    return {};
}

std::string RecordingController::setSegmentDuration(double seconds) {
    if (!std::isfinite(seconds) || seconds < limits::kMinSegmentSec || seconds > limits::kMaxSegmentSec) {
        std::ostringstream os;
        os << "seconds must be within [" << limits::kMinSegmentSec << ", " << limits::kMaxSegmentSec << "]";
        return os.str();
    }
    const TimestampNs ns = static_cast<TimestampNs>(seconds * static_cast<double>(kNsPerSec));
    targets_.scheduler->setDuration(ns);  // sensor files follow the video segments
    LOG_INFO("control", "segment duration set to " << seconds << " s");
    return {};
}

std::string RecordingController::setBitrate(int kbps) {
    if (kbps < limits::kMinBitrateKbps || kbps > limits::kMaxBitrateKbps)
        return "kbps must be within [" + std::to_string(limits::kMinBitrateKbps) + ", " +
               std::to_string(limits::kMaxBitrateKbps) + "]";
    for (auto* r : targets_.recorders) r->setBitrateKbps(kbps);
    bitrate_.store(kbps);
    LOG_INFO("control", "bitrate set to " << kbps << " kbps (from next segment)");
    return {};
}

void RecordingController::requestKeyframe() { targets_.dispatcher->requestKeyframe(); }

void RecordingController::requestStatusReport() {
    if (targets_.statusReportRequest) targets_.statusReportRequest();
}

}  // namespace gmsl
