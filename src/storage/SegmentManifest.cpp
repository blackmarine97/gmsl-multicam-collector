#include "storage/SegmentManifest.hpp"

#include <sstream>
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
    for (const auto& handler : onAppend_) handler(e);
}

std::vector<SegmentEntry> SegmentManifest::load(const std::filesystem::path& file) {
    std::vector<SegmentEntry> entries;
    std::ifstream in(file);
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        std::istringstream row(line);
        SegmentEntry e;
        char c1 = 0, c2 = 0, c3 = 0;
        row >> e.channel >> c1 >> e.index >> c2;
        std::getline(row, e.file, ',');
        row >> e.frames >> c3 >> e.bytes;
        if (row && c1 == ',' && c2 == ',' && c3 == ',' && !e.file.empty()) entries.push_back(std::move(e));
    }
    return entries;
}

}  // namespace gmsl
