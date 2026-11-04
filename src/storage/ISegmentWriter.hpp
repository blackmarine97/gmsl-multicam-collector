#pragma once

#include <cstdint>
#include <string>

#include "core/MediaTypes.hpp"

namespace gmsl {

struct SegmentInfo {
    int channel{0};
    std::uint64_t index{0};
    TimestampNs startTsNs{0};
    int width{0};
    int height{0};
};

/// Per-frame metadata written next to the bitstream (frame-accurate timestamps
/// survive even though a raw .h264 stream carries no container timing).
struct FrameRecord {
    std::uint64_t setId{0};
    std::uint64_t sequence{0};
    TimestampNs captureTsNs{0};
};

/// Persists one channel's encoded stream as a sequence of segments.
class ISegmentWriter {
public:
    virtual ~ISegmentWriter() = default;
    virtual void open(const SegmentInfo& info) = 0;
    virtual void write(const EncodedPacket& packet, const FrameRecord& record) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual std::uint64_t bytesWritten() const = 0;
};

}  // namespace gmsl
