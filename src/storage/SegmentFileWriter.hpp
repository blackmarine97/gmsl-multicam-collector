#pragma once

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

#include "storage/ISegmentWriter.hpp"
#include "storage/SegmentManifest.hpp"

namespace gmsl {

/// File handling shared by all container formats (Template Method):
///
///   <root>/ch<N>/ch<N>_seg<index>.<ext>        media, format decided by the subclass
///   <root>/ch<N>/ch<N>_seg<index>.frames.csv   per-frame timestamps
///
/// Files are written as *.part and renamed on close, so a reader never sees a
/// half-written segment as complete. A segment with a failed write (or whose
/// closing flush failed) is never renamed or added to segments.csv: an empty one
/// is deleted, one with frames stays as *.part. Subclasses only turn packets into bytes.
class SegmentFileWriter : public ISegmentWriter {
public:
    void open(const SegmentInfo& info) final;
    void write(const EncodedPacket& packet, const FrameRecord& record) final;
    void close() final;
    bool isOpen() const final { return media_.is_open(); }
    std::uint64_t bytesWritten() const final { return totalBytes_; }

protected:
    SegmentFileWriter(std::filesystem::path root, std::shared_ptr<SegmentManifest> manifest, std::string extension);

    /// Most derived destructors call this: close() cannot run from the base
    /// destructor, because the subclass finishMedia() is already gone by then.
    void closeQuietly() noexcept;

    virtual void beginMedia(std::ostream& out, const SegmentInfo& info) = 0;
    virtual void writeMedia(std::ostream& out, const EncodedPacket& packet) = 0;
    /// Called about once a second, before the next packet: write out what is still held
    /// back, so that a crash loses no more than this. The files are flushed afterwards.
    virtual void checkpointMedia(std::ostream&) {}
    virtual void finishMedia(std::ostream& out) = 0;

private:
    void discard() noexcept;
    void checkpointIfDue(const EncodedPacket& packet);

    const std::filesystem::path root_;
    const std::shared_ptr<SegmentManifest> manifest_;
    const std::string extension_;
    std::ofstream media_;
    std::ofstream frames_;
    std::filesystem::path mediaPath_;
    std::filesystem::path framesPath_;
    SegmentEntry current_;
    std::uint64_t totalBytes_{0};
    std::int64_t checkpointPts_{0};
    std::optional<std::uint64_t> lastIndex_;
    unsigned attempt_{0};
    bool failed_{false};  // a write of the open segment failed
};

}  // namespace gmsl
