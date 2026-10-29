#include "storage/H264SegmentFileWriter.hpp"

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

H264SegmentFileWriter::H264SegmentFileWriter(std::filesystem::path root, std::shared_ptr<SegmentManifest> manifest)
    : root_(std::move(root)), manifest_(std::move(manifest)) {}

H264SegmentFileWriter::~H264SegmentFileWriter() {
    try {
        close();
    } catch (const std::exception& e) {
        LOG_ERROR("storage", "closing segment failed: " << e.what());
    }
}

void H264SegmentFileWriter::open(const SegmentInfo& info) {
    close();
    const std::string chDir = "ch" + std::to_string(info.channel);
    std::filesystem::create_directories(root_ / chDir);
    const std::string stem = segmentStem(info.channel, info.index);
    videoPath_ = root_ / chDir / (stem + ".h264");
    framesPath_ = root_ / chDir / (stem + ".frames.csv");

    video_.open(partPath(videoPath_), std::ios::binary | std::ios::trunc);
    frames_.open(partPath(framesPath_), std::ios::trunc);
    if (!video_ || !frames_) throw std::runtime_error("cannot create segment " + videoPath_.string());
    frames_ << "frame_index,set_id,sequence,capture_ts_ns,pts_us,keyframe,bytes\n";

    current_ = SegmentEntry{};
    current_.channel = info.channel;
    current_.index = info.index;
    current_.file = (std::filesystem::path(chDir) / (stem + ".h264")).generic_string();
}

void H264SegmentFileWriter::write(const EncodedPacket& packet, const FrameRecord& record) {
    if (!video_.is_open()) throw std::logic_error("segment write without open");
    video_.write(reinterpret_cast<const char*>(packet.data.data()), static_cast<std::streamsize>(packet.data.size()));
    if (!video_) throw std::runtime_error("write failed: " + videoPath_.string() + " (disk full?)");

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

void H264SegmentFileWriter::close() {
    if (!video_.is_open()) return;
    video_.close();
    frames_.close();
    std::filesystem::rename(partPath(videoPath_), videoPath_);
    std::filesystem::rename(partPath(framesPath_), framesPath_);
    if (manifest_) manifest_->append(current_);
    LOG_DEBUG("storage", "closed " << current_.file << " frames=" << current_.frames << " bytes=" << current_.bytes);
}

}  // namespace gmsl
