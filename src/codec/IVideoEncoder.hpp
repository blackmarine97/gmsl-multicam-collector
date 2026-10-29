#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/MediaTypes.hpp"

namespace gmsl {

struct EncoderSettings {
    int width{1920};
    int height{1080};
    double fps{30.0};
    int bitrateKbps{4000};
    int keyintFrames{30};
    std::string preset{"ultrafast"};
    std::string tune{"zerolatency"};
    std::string profile{"high"};
    int threads{0};  // 0 = encoder decides
};

/// Encodes raw frames into an Annex-B elementary stream.
/// Lifetime: open() -> encode()* -> flush(). The recorder opens one encoder per
/// file segment so every segment starts with SPS/PPS + IDR and is decodable alone.
class IVideoEncoder {
public:
    virtual ~IVideoEncoder() = default;
    virtual void open(const EncoderSettings& settings) = 0;
    virtual std::vector<EncodedPacket> encode(const VideoFrame& frame, bool forceKeyframe) = 0;
    /// Returns delayed packets and closes the encoder.
    virtual std::vector<EncodedPacket> flush() = 0;
    virtual bool isOpen() const = 0;
};

class IVideoEncoderFactory {
public:
    virtual ~IVideoEncoderFactory() = default;
    virtual std::unique_ptr<IVideoEncoder> create() const = 0;
};

}  // namespace gmsl
