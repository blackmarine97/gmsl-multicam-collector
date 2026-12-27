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
/// While recording, the file is a fragmented MP4: a short moov, then about once a
/// second a moof (index of that second) and its mdat. After a crash the .part file
/// plays up to the last whole fragment. close() turns it into an ordinary MP4: it
/// appends one index of all samples and then overwrites the 16 bytes reserved after
/// ftyp with an mdat header that covers everything in between, so finished files
/// need no fragment support in the player:
///
///   recording  ftyp free moov moof mdat moof mdat ...
///   closed     ftyp mdat[ ........................ ] moov
class Mp4SegmentFileWriter final : public SegmentFileWriter {
public:
    Mp4SegmentFileWriter(std::filesystem::path root, std::shared_ptr<SegmentManifest> manifest)
        : SegmentFileWriter(std::move(root), std::move(manifest), ".mp4") {}
    ~Mp4SegmentFileWriter() override { closeQuietly(); }

protected:
    void beginMedia(std::ostream& out, const SegmentInfo& info) override;
    void writeMedia(std::ostream& out, const EncodedPacket& packet) override;
    void checkpointMedia(std::ostream& out) override { writeFragment(out); }
    void finishMedia(std::ostream& out) override;

private:
    struct Sample {
        std::uint64_t offset;  // in the file; in pending_ until its fragment is written
        std::uint32_t size;
        std::int64_t ptsUs;
        bool keyframe;
    };

    int width_{0};
    int height_{0};
    std::vector<std::uint8_t> sps_;
    std::vector<std::uint8_t> pps_;
    void writeFragment(std::ostream& out);
    void writeIndex(std::ostream& out);
    void put(std::ostream& out, const std::vector<std::uint8_t>& bytes);

    std::vector<Sample> samples_;
    std::vector<std::uint8_t> pending_;  // sample data of the next fragment
    std::size_t fragmentFirst_{0};       // index in samples_ of its first sample
    std::uint32_t fragmentCount_{0};
    std::int64_t baseTicks_{0};     // pts of the first sample shown
    std::int64_t nextDts_{0};       // earliest decode time the next fragment may use
    std::uint64_t mdatStart_{0};
    std::uint64_t position_{0};
};

}  // namespace gmsl
