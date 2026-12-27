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
constexpr std::int64_t kCheckpointUs = 1'000'000;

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

    current_ = SegmentEntry{};
    current_.channel = info.channel;
    current_.index = info.index;
    current_.file = (std::filesystem::path(chDir) / (stem + extension_)).generic_string();
    failed_ = false;

    media_.open(partPath(mediaPath_), std::ios::binary | std::ios::trunc);
    frames_.open(partPath(framesPath_), std::ios::trunc);
    if (media_ && frames_) {
        frames_ << "frame_index,set_id,sequence,capture_ts_ns,pts_us,keyframe,bytes\n";
        beginMedia(media_, info);
    }
    if (!media_ || !frames_) {
        // Both or neither: one stream left open would make this writer look open
        // with the previous segment's state, or make the next open() fail.
        discard();
        throw std::runtime_error("cannot create segment " + mediaPath_.string());
    }
}

void SegmentFileWriter::write(const EncodedPacket& packet, const FrameRecord& record) {
    if (!media_.is_open()) throw std::logic_error("segment write without open");
    checkpointIfDue(packet);
    writeMedia(media_, packet);
    if (!media_) {
        failed_ = true;
        throw std::runtime_error("write failed: " + mediaPath_.string() + " (disk full?)");
    }

    if (current_.frames == 0) {
        current_.startsWithKeyframe = packet.keyframe;
        current_.firstCaptureTsNs = record.captureTsNs;
        current_.firstSetId = record.setId;
    }
    frames_ << current_.frames << ',' << record.setId << ',' << record.sequence << ',' << record.captureTsNs << ','
            << packet.pts << ',' << (packet.keyframe ? 1 : 0) << ',' << packet.data.size() << '\n';
    if (!frames_) {
        failed_ = true;
        throw std::runtime_error("write failed: " + framesPath_.string() + " (disk full?)");
    }

    ++current_.frames;
    current_.bytes += packet.data.size();
    current_.lastCaptureTsNs = record.captureTsNs;
    current_.lastSetId = record.setId;
    totalBytes_ += packet.data.size();
}

void SegmentFileWriter::checkpointIfDue(const EncodedPacket& packet) {
    if (current_.frames == 0) {
        checkpointPts_ = packet.pts;
        return;
    }
    // Preferably right before a keyframe, so that every part of the file starts with one.
    const std::int64_t elapsed = packet.pts - checkpointPts_;
    if (elapsed < (packet.keyframe ? kCheckpointUs / 2 : kCheckpointUs)) return;
    checkpointMedia(media_);
    media_.flush();
    frames_.flush();
    checkpointPts_ = packet.pts;
}

void SegmentFileWriter::close() {
    if (!media_.is_open()) return;
    const bool reported = failed_;  // write() already threw for this segment
    std::string error;
    if (!failed_) {
        try {
            finishMedia(media_);
        } catch (const std::exception& e) {
            error = e.what();
        }
    }
    media_.close();  // flushes: the MP4 index is written here, and can fail here
    frames_.close();
    if (error.empty() && (media_.fail() || frames_.fail())) error = "flush on close failed (disk full?)";
    if (failed_ || !error.empty()) {
        // Incomplete: never renamed, never listed. A reader that trusts segments.csv
        // and the final names must not get a file without its index or end.
        discard();
        if (!reported) throw std::runtime_error("closing " + current_.file + ": " + error);
        return;
    }
    std::filesystem::rename(partPath(mediaPath_), mediaPath_);
    std::filesystem::rename(partPath(framesPath_), framesPath_);
    if (manifest_) manifest_->append(current_);
    LOG_DEBUG("storage", "closed " << current_.file << " frames=" << current_.frames << " bytes=" << current_.bytes);
}

void SegmentFileWriter::discard() noexcept {
    media_.close();
    frames_.close();
    std::error_code ec;
    if (current_.frames == 0) {
        // Nothing usable (typical while the disk is full): do not leave a pile of stubs.
        std::filesystem::remove(partPath(mediaPath_), ec);
        std::filesystem::remove(partPath(framesPath_), ec);
        LOG_ERROR("storage", "discarded empty segment " << current_.file);
    } else {
        // Frames up to the failure may still be readable (raw H.264 is): keep them
        // as .part for manual recovery, outside the manifest but known to retention.
        LOG_ERROR("storage", "segment " << current_.file << " incomplete after " << current_.frames
                                        << " frames; left as " << partPath(mediaPath_).filename().string());
        if (!manifest_) return;
        SegmentEntry left = current_;
        left.file += ".part";
        if (const auto size = std::filesystem::file_size(partPath(mediaPath_), ec); !ec) left.bytes = size;
        manifest_->reportIncomplete(left);
    }
}

}  // namespace gmsl
