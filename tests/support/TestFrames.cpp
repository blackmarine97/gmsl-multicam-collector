#include "support/TestFrames.hpp"

#include "capture/TestPattern.hpp"

namespace gmsl::test {

VideoFrame makeFrame(int channel, TimestampNs captureTs, int width, int height, std::uint64_t seq) {
    VideoFrame f = makeStamp(channel, captureTs, seq);
    f.width = width;
    f.height = height;
    f.buffer = std::make_shared<FrameBufferPool::Buffer>(VideoFrame::i420Size(width, height));
    renderTestPattern(f.buffer->data(), width, height, channel, seq);
    return f;
}

VideoFrame makeStamp(int channel, TimestampNs captureTs, std::uint64_t seq) {
    VideoFrame f;
    f.channel = channel;
    f.sequence = seq;
    f.captureTsNs = captureTs;
    f.arrivalTsNs = captureTs;
    return f;
}

}  // namespace gmsl::test
