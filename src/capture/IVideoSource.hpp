#pragma once

#include <cstdint>

#include "core/MediaTypes.hpp"

namespace gmsl {

struct CameraStats {
    std::uint64_t framesDelivered{0};
    std::uint64_t framesLost{0};      // link/CRC errors, or an error while handling the frame on the host
    std::uint64_t triggersMissed{0};  // camera was still busy when the next pulse came
    TimestampNs lastDeliveryNs{0};    // when the last frame reached the host (0 = never)
};

/// One video channel. A real implementation would wrap a V4L2 device node
/// (/dev/videoN behind the GMSL deserializer); the pipeline only sees this interface.
class IVideoSource {
public:
    virtual ~IVideoSource() = default;
    virtual int channel() const = 0;
    /// Starts asynchronous capture; frames are pushed into `sink` from the camera's own thread.
    virtual void start(IFrameSink& sink) = 0;
    virtual void stop() = 0;
    /// Only used when the camera is free-running (no external trigger).
    virtual void setFrameRate(double fps) = 0;
    /// Tries to re-establish a lost link (re-init serializer, reopen the device...).
    /// True when the attempt succeeded and frames should resume; called repeatedly
    /// with backoff by ChannelSupervisor while the channel is down.
    virtual bool reconnect() = 0;
    /// Makes a reconnect() in progress, and later ones, answer false soon instead of waiting
    /// for the device: the program is stopping. Only for sources whose reconnect() can wait.
    virtual void cancelReconnect() {}
    virtual CameraStats stats() const = 0;
    /// True once the input has ended on purpose (a file played to its end without
    /// loop). The supervisor then stops treating the silence as an outage.
    virtual bool finished() const { return false; }
};

/// Implemented by simulated hardware only: lets tests and the
/// inject_link_failure command exercise the recovery path on demand.
class ILinkFaultInjector {
public:
    virtual ~ILinkFaultInjector() = default;
    /// The link drops now, cannot be restored for `duration`, and then stays down
    /// until reconnect() is called (a GMSL link that lost lock needs re-init).
    virtual void injectLinkFailure(TimestampNs duration) = 0;
};

}  // namespace gmsl
