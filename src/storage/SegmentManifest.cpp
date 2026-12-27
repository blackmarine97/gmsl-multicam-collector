#include "storage/SegmentManifest.hpp"

#include <algorithm>
#include <sstream>
#include <stdexcept>

#include "core/Logger.hpp"

namespace gmsl {

SegmentManifest::SegmentManifest(const std::filesystem::path& file) {
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
    // Unbuffered: each row goes to the file in one write. After a failed write no
    // bytes stay behind in a buffer to be sent again (twice) by a later flush.
    out_.rdbuf()->pubsetbuf(nullptr, 0);
    out_.open(file, std::ios::out | std::ios::trunc);
    if (!out_) throw std::runtime_error("cannot open manifest " + file.string());
    out_ << "channel,index,file,frames,bytes,first_capture_ts_ns,last_capture_ts_ns,first_set_id,last_set_id,"
            "starts_with_keyframe\n";
    out_.flush();
    if (!out_) throw std::runtime_error("cannot write manifest " + file.string());
}

void SegmentManifest::append(const SegmentEntry& e) {
    std::ostringstream row;
    row << e.channel << ',' << e.index << ',' << e.file << ',' << e.frames << ',' << e.bytes << ','
        << e.firstCaptureTsNs << ',' << e.lastCaptureTsNs << ',' << e.firstSetId << ',' << e.lastSetId << ','
        << (e.startsWithKeyframe ? 1 : 0) << '\n';
    {
        std::lock_guard lock(mutex_);
        pending_ += row.str();
        writePending();
    }
    run(onAppend_, e);
}

void SegmentManifest::run(const Handlers& handlers, const SegmentEntry& e) {
    // Each handler on its own: retention failing must not keep later handlers from
    // seeing the segment, nor turn a segment that was saved into a write error.
    for (const auto& handler : handlers) {
        try {
            handler(e);
        } catch (const std::exception& ex) {
            LOG_ERROR("storage", "segment handler failed for " << e.file << ": " << ex.what());
        }
    }
}

void SegmentManifest::writePending() {
    if (afterFailure_) {
        // The failed write may have left half a row: end it, so the next row starts
        // on a line of its own. Readers skip the malformed fragment.
        pending_.insert(0, "\n");
    }
    out_.clear();  // a failed flush sets badbit, and every later write would be ignored
    out_ << pending_;
    out_.flush();  // a crash must not lose the index of already-closed files
    if (out_) {
        pending_.clear();
        afterFailure_ = false;
        return;
    }
    // Disk full or a write error: keep the rows and try again with the next segment.
    if (afterFailure_) pending_.erase(0, 1);
    afterFailure_ = true;
    LOG_ERROR("storage", "segments.csv write failed; " << std::count(pending_.begin(), pending_.end(), '\n')
                                                        << " row(s) kept for retry");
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
