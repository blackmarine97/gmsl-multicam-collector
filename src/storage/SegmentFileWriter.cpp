#include "storage/SegmentFileWriter.hpp"

#include <cstdio>
#include <stdexcept>

#include "core/Logger.hpp"

namespace gmsl {
namespace {
std::string segmentStem(int channel, std::uint64_t index) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "ch%d_seg%06llu", channel, static_cast<unsigned long long>(index));
    return buf;
}
std::filesystem::path partPath(const std::filesystem::path& p) { return p.string() + ".part"; }
}  // namespace

SegmentFileWriter::SegmentFileWriter(std::filesystem::path root, std::shared_ptr<SegmentManifest> manifest,
                                     std::string extension)
    : root_(std::move(root)), manifest_(std::move(manifest)), extension_(std::move(extension)) {}

void SegmentFileWriter::closeQuietly() noexcept {
    try {
        close();
    } catch (const std::exception& e) {
        LOG_ERROR("storage", "closing segment failed: " << e.what());
    }
}

void SegmentFileWriter::open(const SegmentInfo& info) {
    close();
    const std::string chDir = "ch" + std::to_string(info.channel);
    std::filesystem::create_directories(root_ / chDir);
    // Re-opening the same index (recovery after a write/encode error) must not
    // overwrite what the failed attempt already saved.
    attempt_ = lastIndex_ == info.index ? attempt_ + 1 : 0;
    lastIndex_ = info.index;
    std::string stem = segmentStem(info.channel, info.index);
    if (attempt_ > 0) stem += "_r" + std::to_string(attempt_);
    mediaPath_ = root_ / chDir / (stem + extension_);
    framesPath_ = root_ / chDir / (stem + ".frames.csv");

    media_.open(partPath(mediaPath_), std::ios::binary | std::ios::trunc);
    frames_.open(partPath(framesPath_), std::ios::trunc);
    if (!media_ || !frames_) throw std::runtime_error("cannot create segment " + mediaPath_.string());
    frames_ << "frame_index,set_id,sequence,capture_ts_ns,pts_us,keyframe,bytes\n";

    current_ = SegmentEntry{};
    current_.channel = info.channel;
    current_.index = info.index;
    current_.file = (std::filesystem::path(chDir) / (stem + extension_)).generic_string();
    beginMedia(media_, info);
}

void SegmentFileWriter::write(const EncodedPacket& packet, const FrameRecord& record) {
    if (!media_.is_open()) throw std::logic_error("segment write without open");
    writeMedia(media_, packet);
    if (!media_) throw std::runtime_error("write failed: " + mediaPath_.string() + " (disk full?)");

    if (current_.frames == 0) {
        current_.startsWithKeyframe = packet.keyframe;
        current_.firstCaptureTsNs = record.captureTsNs;
        current_.firstSetId = record.setId;
    }
    frames_ << current_.frames << ',' << record.setId << ',' << record.sequence << ',' << record.captureTsNs << ','
            << packet.pts << ',' << (packet.keyframe ? 1 : 0) << ',' << packet.data.size() << '\n';

    ++current_.frames;
    current_.bytes += packet.data.size();
    current_.lastCaptureTsNs = record.captureTsNs;
    current_.lastSetId = record.setId;
    totalBytes_ += packet.data.size();
}

void SegmentFileWriter::close() {
    if (!media_.is_open()) return;
    try {
        finishMedia(media_);
    } catch (const std::exception& e) {
        LOG_ERROR("storage", "finishing " << current_.file << ": " << e.what());
    }
    media_.close();
    frames_.close();
    std::filesystem::rename(partPath(mediaPath_), mediaPath_);
    std::filesystem::rename(partPath(framesPath_), framesPath_);
    if (manifest_) manifest_->append(current_);
    LOG_DEBUG("storage", "closed " << current_.file << " frames=" << current_.frames << " bytes=" << current_.bytes);
}

}  // namespace gmsl
