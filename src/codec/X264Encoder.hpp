#pragma once

#include "codec/IVideoEncoder.hpp"

namespace gmsl {

/// libx264 adapter. x264 types are kept out of this header (pimpl) so the rest
/// of the code base never includes x264.h.
class X264Encoder final : public IVideoEncoder {
public:
    X264Encoder();
    ~X264Encoder() override;

    X264Encoder(const X264Encoder&) = delete;
    X264Encoder& operator=(const X264Encoder&) = delete;

    void open(const EncoderSettings& settings) override;
    std::vector<EncodedPacket> encode(const VideoFrame& frame, bool forceKeyframe) override;
    std::vector<EncodedPacket> flush() override;
    bool isOpen() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class X264EncoderFactory final : public IVideoEncoderFactory {
public:
    std::unique_ptr<IVideoEncoder> create() const override { return std::make_unique<X264Encoder>(); }
};

}  // namespace gmsl
