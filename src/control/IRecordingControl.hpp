#pragma once

#include <string>

namespace gmsl {

/// What remote control is allowed to do to the device. Command handlers depend
/// on this narrow interface (Interface Segregation), not on the Application.
class IRecordingControl {
public:
    virtual ~IRecordingControl() = default;

    virtual void startRecording() = 0;
    virtual void stopRecording() = 0;
    virtual bool isRecording() const = 0;

    /// Return an empty string on success, else the reason for rejection.
    virtual std::string setFrameRate(double fps) = 0;
    virtual std::string setSegmentDuration(double seconds) = 0;
    virtual std::string setBitrate(int kbps) = 0;

    virtual void requestKeyframe() = 0;
    virtual void requestStatusReport() = 0;
};

}  // namespace gmsl
