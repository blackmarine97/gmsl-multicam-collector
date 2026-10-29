#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/Clock.hpp"
#include "core/FrameBufferPool.hpp"

namespace gmsl {

/// One raw I420 frame from one GMSL channel.
///
/// Two timestamps are kept on purpose:
///  - captureTsNs: when the sensor exposed the frame (start of frame at the
///    serializer). This is what synchronization is judged on.
///  - arrivalTsNs: when the host received it (after deserializer + CSI + ISP).
///    Arrival order across channels is NOT capture order.
/// Copying a VideoFrame is cheap: the pixel buffer is shared, not copied.
struct VideoFrame {
    int channel{-1};
    std::uint64_t sequence{0};
    TimestampNs captureTsNs{0};
    TimestampNs arrivalTsNs{0};
    int width{0};
    int height{0};
    std::shared_ptr<FrameBufferPool::Buffer> buffer;

    static constexpr std::size_t i420Size(int w, int h) {
        return static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3 / 2;
    }
    const std::uint8_t* planeY() const { return buffer->data(); }
    const std::uint8_t* planeU() const { return planeY() + lumaSize(); }
    const std::uint8_t* planeV() const { return planeU() + lumaSize() / 4; }
    std::size_t lumaSize() const { return static_cast<std::size_t>(width) * static_cast<std::size_t>(height); }
};

/// One encoded access unit (Annex-B byte stream).
struct EncodedPacket {
    std::vector<std::uint8_t> data;
    std::int64_t pts{0};  // microseconds, from captureTsNs
    bool keyframe{false};
};

/// Anything that accepts frames from a camera (the consumer side of capture).
class IFrameSink {
public:
    virtual ~IFrameSink() = default;
    virtual void onFrame(VideoFrame frame) = 0;
};

}  // namespace gmsl
