#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "storage/SegmentFileWriter.hpp"

namespace gmsl {

/// Splits an Annex-B stream into NAL units (start codes and the trailing zero of
/// a 4-byte start code removed). Returns {offset, size} pairs into `data`.
std::vector<std::pair<std::size_t, std::size_t>> splitAnnexB(const std::vector<std::uint8_t>& data);

/// Standard MP4 (ISO BMFF) with one H.264 track, playable in any common player,
/// with a dependency-free muxer. Capture timestamps become the track timing, so
/// the file itself keeps real frame times (unlike raw .h264).
///
/// Samples are appended to mdat as they arrive; the index (moov) goes at the end,
/// which means a crash leaves an unplayable .part file. Trade-off against raw
/// .h264, which survives truncation: choose with video.container.
class Mp4SegmentFileWriter final : public SegmentFileWriter {
public:
    Mp4SegmentFileWriter(std::filesystem::path root, std::shared_ptr<SegmentManifest> manifest)
        : SegmentFileWriter(std::move(root), std::move(manifest), ".mp4") {}
    ~Mp4SegmentFileWriter() override { closeQuietly(); }

protected:
    void beginMedia(std::ostream& out, const SegmentInfo& info) override;
    void writeMedia(std::ostream& out, const EncodedPacket& packet) override;
    void finishMedia(std::ostream& out) override;

private:
    struct Sample {
        std::uint64_t offset;
        std::uint32_t size;
        std::int64_t ptsUs;
        bool keyframe;
    };

    int width_{0};
    int height_{0};
    std::vector<std::uint8_t> sps_;
    std::vector<std::uint8_t> pps_;
    std::vector<Sample> samples_;
    std::uint64_t mdatStart_{0};
    std::uint64_t position_{0};
};

}  // namespace gmsl
