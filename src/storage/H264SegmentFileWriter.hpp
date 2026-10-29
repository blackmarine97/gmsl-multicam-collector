#pragma once

#include <filesystem>
#include <fstream>
#include <memory>

#include "storage/ISegmentWriter.hpp"
#include "storage/SegmentManifest.hpp"

namespace gmsl {

/// Layout:  <root>/ch<N>/ch<N>_seg<index>.h264        (Annex-B elementary stream)
///          <root>/ch<N>/ch<N>_seg<index>.frames.csv  (per-frame timestamps)
/// Files are written as *.part and renamed on close, so a reader never sees a
/// half-written segment as complete.
class H264SegmentFileWriter final : public ISegmentWriter {
public:
    H264SegmentFileWriter(std::filesystem::path root, std::shared_ptr<SegmentManifest> manifest);
    ~H264SegmentFileWriter() override;

    void open(const SegmentInfo& info) override;
    void write(const EncodedPacket& packet, const FrameRecord& record) override;
    void close() override;
    bool isOpen() const override { return video_.is_open(); }
    std::uint64_t bytesWritten() const override { return totalBytes_; }

private:
    std::filesystem::path root_;
    std::shared_ptr<SegmentManifest> manifest_;
    std::ofstream video_;
    std::ofstream frames_;
    std::filesystem::path videoPath_;
    std::filesystem::path framesPath_;
    SegmentEntry current_;
    std::uint64_t totalBytes_{0};
};

}  // namespace gmsl
