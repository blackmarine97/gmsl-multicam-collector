#include "storage/SegmentManifest.hpp"

#include <stdexcept>

namespace gmsl {

SegmentManifest::SegmentManifest(const std::filesystem::path& file) {
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
    out_.open(file, std::ios::out | std::ios::trunc);
    if (!out_) throw std::runtime_error("cannot open manifest " + file.string());
    out_ << "channel,index,file,frames,bytes,first_capture_ts_ns,last_capture_ts_ns,first_set_id,last_set_id,"
            "starts_with_keyframe\n";
    out_.flush();
}

void SegmentManifest::append(const SegmentEntry& e) {
    {
        std::lock_guard lock(mutex_);
        out_ << e.channel << ',' << e.index << ',' << e.file << ',' << e.frames << ',' << e.bytes << ','
             << e.firstCaptureTsNs << ',' << e.lastCaptureTsNs << ',' << e.firstSetId << ',' << e.lastSetId << ','
             << (e.startsWithKeyframe ? 1 : 0) << '\n';
        out_.flush();  // a crash must not lose the index of already-closed files
    }
    if (onAppend_) onAppend_(e);
}

}  // namespace gmsl
