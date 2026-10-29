#pragma once

#include <memory>

#include "core/FrameBufferPool.hpp"
#include "core/MediaTypes.hpp"

namespace gmsl::test {

/// Frame with a real (pattern-filled) I420 buffer.
VideoFrame makeFrame(int channel, TimestampNs captureTs, int width = 64, int height = 48, std::uint64_t seq = 0);

/// Frame without pixels — enough for pure timestamp logic (synchronizer tests).
VideoFrame makeStamp(int channel, TimestampNs captureTs, std::uint64_t seq = 0);

}  // namespace gmsl::test
