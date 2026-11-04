#pragma once

#include "storage/SegmentFileWriter.hpp"

namespace gmsl {

/// Raw Annex-B elementary stream (.h264). Simple and streamable: a file cut short
/// by a crash is still decodable up to the cut, but it carries no timing, so the
/// frames.csv next to it is the only record of capture timestamps.
class H264SegmentFileWriter final : public SegmentFileWriter {
public:
    H264SegmentFileWriter(std::filesystem::path root, std::shared_ptr<SegmentManifest> manifest)
        : SegmentFileWriter(std::move(root), std::move(manifest), ".h264") {}
    ~H264SegmentFileWriter() override { closeQuietly(); }

protected:
    void beginMedia(std::ostream&, const SegmentInfo&) override {}
    void writeMedia(std::ostream& out, const EncodedPacket& packet) override {
        out.write(reinterpret_cast<const char*>(packet.data.data()), static_cast<std::streamsize>(packet.data.size()));
    }
    void finishMedia(std::ostream&) override {}
};

}  // namespace gmsl
