#include "codec/X264Encoder.hpp"

#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

extern "C" {
#include <x264.h>
}

namespace gmsl {

struct X264Encoder::Impl {
    x264_t* encoder{nullptr};
    x264_picture_t picture{};
    EncoderSettings settings;

    void close() {
        if (encoder) x264_encoder_close(encoder);
        encoder = nullptr;
    }

    std::vector<EncodedPacket> collect(int frameSize, x264_nal_t* nals, const x264_picture_t& out) const {
        std::vector<EncodedPacket> packets;
        if (frameSize <= 0) return packets;
        // x264 guarantees the NAL payloads of one frame are contiguous.
        EncodedPacket pkt;
        pkt.data.assign(nals[0].p_payload, nals[0].p_payload + frameSize);
        pkt.pts = out.i_pts;
        pkt.keyframe = out.b_keyframe != 0;
        packets.push_back(std::move(pkt));
        return packets;
    }
};

X264Encoder::X264Encoder() : impl_(std::make_unique<Impl>()) {}

X264Encoder::~X264Encoder() { impl_->close(); }

bool X264Encoder::isOpen() const { return impl_->encoder != nullptr; }

void X264Encoder::open(const EncoderSettings& s) {
    impl_->close();
    impl_->settings = s;

    x264_param_t param;
    if (x264_param_default_preset(&param, s.preset.c_str(), s.tune.empty() ? nullptr : s.tune.c_str()) < 0)
        throw std::invalid_argument("x264: unknown preset/tune " + s.preset + "/" + s.tune);

    param.i_csp = X264_CSP_I420;
    param.i_width = s.width;
    param.i_height = s.height;
    param.i_threads = s.threads > 0 ? s.threads : X264_THREADS_AUTO;
    param.b_annexb = 1;
    param.b_repeat_headers = 1;  // SPS/PPS before every IDR -> any IDR is a valid entry point

    // Capture timestamps drive pts (microseconds) so the stream keeps real timing.
    // b_vfr_input stays 0: in VFR mode x264 holds every frame until the next
    // one arrives (to derive its duration), adding a full frame of latency even
    // with tune=zerolatency. Rate control uses i_fps instead (FSYNC is CFR anyway).
    param.b_vfr_input = 0;
    param.i_timebase_num = 1;
    param.i_timebase_den = 1'000'000;
    param.i_fps_num = static_cast<std::uint32_t>(std::lround(s.fps * 1000.0));
    param.i_fps_den = 1000;

    param.rc.i_rc_method = X264_RC_ABR;
    param.rc.i_bitrate = s.bitrateKbps;
    param.rc.i_vbv_max_bitrate = s.bitrateKbps;
    param.rc.i_vbv_buffer_size = s.bitrateKbps;  // ~1 s buffer
    param.i_keyint_max = s.keyintFrames;
    param.i_keyint_min = 1;
    param.i_log_level = X264_LOG_WARNING;

    if (!s.profile.empty() && x264_param_apply_profile(&param, s.profile.c_str()) < 0)
        throw std::invalid_argument("x264: unknown profile " + s.profile);

    impl_->encoder = x264_encoder_open(&param);
    if (!impl_->encoder) throw std::runtime_error("x264_encoder_open failed");

    x264_picture_init(&impl_->picture);
    impl_->picture.img.i_csp = X264_CSP_I420;
    impl_->picture.img.i_plane = 3;
    impl_->picture.img.i_stride[0] = s.width;
    impl_->picture.img.i_stride[1] = s.width / 2;
    impl_->picture.img.i_stride[2] = s.width / 2;
}

std::vector<EncodedPacket> X264Encoder::encode(const VideoFrame& frame, bool forceKeyframe) {
    if (!impl_->encoder) throw std::logic_error("x264: encode() before open()");
    if (frame.width != impl_->settings.width || frame.height != impl_->settings.height)
        throw std::invalid_argument("x264: frame size does not match encoder settings");

    x264_picture_t& pic = impl_->picture;
    // x264 only reads the input planes; the const_cast avoids a 3 MB copy per frame.
    pic.img.plane[0] = const_cast<std::uint8_t*>(frame.planeY());
    pic.img.plane[1] = const_cast<std::uint8_t*>(frame.planeU());
    pic.img.plane[2] = const_cast<std::uint8_t*>(frame.planeV());
    pic.i_pts = frame.captureTsNs / kNsPerUs;
    pic.i_type = forceKeyframe ? X264_TYPE_IDR : X264_TYPE_AUTO;

    x264_nal_t* nals = nullptr;
    int nalCount = 0;
    x264_picture_t out;
    const int size = x264_encoder_encode(impl_->encoder, &nals, &nalCount, &pic, &out);
    if (size < 0) throw std::runtime_error("x264_encoder_encode failed");
    return impl_->collect(size, nals, out);
}

std::vector<EncodedPacket> X264Encoder::flush() {
    std::vector<EncodedPacket> packets;
    if (!impl_->encoder) return packets;
    while (x264_encoder_delayed_frames(impl_->encoder) > 0) {
        x264_nal_t* nals = nullptr;
        int nalCount = 0;
        x264_picture_t out;
        const int size = x264_encoder_encode(impl_->encoder, &nals, &nalCount, nullptr, &out);
        if (size < 0) break;
        auto more = impl_->collect(size, nals, out);
        packets.insert(packets.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    }
    impl_->close();
    return packets;
}

}  // namespace gmsl
