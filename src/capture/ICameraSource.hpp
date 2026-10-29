#pragma once

#include <cstdint>

#include "core/MediaTypes.hpp"

namespace gmsl {

struct CameraStats {
    std::uint64_t framesDelivered{0};
    std::uint64_t framesLost{0};      // link/CRC errors: frame never reached the host
    std::uint64_t triggersMissed{0};  // camera was still busy when the next pulse came
};

/// One video channel. A real implementation would wrap a V4L2 device node
/// (/dev/videoN behind the GMSL deserializer); the pipeline only sees this interface.
class ICameraSource {
public:
    virtual ~ICameraSource() = default;
    virtual int channel() const = 0;
    /// Starts asynchronous capture; frames are pushed into `sink` from the camera's own thread.
    virtual void start(IFrameSink& sink) = 0;
    virtual void stop() = 0;
    /// Only used when the camera is free-running (no external trigger).
    virtual void setFrameRate(double fps) = 0;
    virtual CameraStats stats() const = 0;
};

}  // namespace gmsl
