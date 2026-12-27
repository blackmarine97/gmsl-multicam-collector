#include "sync/SyncCsvLogger.hpp"

#include <cstdio>
#include <sstream>
#include <string>
#include <utility>

#include "core/Logger.hpp"

namespace gmsl {

SyncCsvLogger::SyncCsvLogger(std::filesystem::path root, int channelCount, SegmentOf segmentOf)
    : directory_(std::move(root) / "sync"), channelCount_(channelCount), segmentOf_(std::move(segmentOf)) {
    std::filesystem::create_directories(directory_);
}

void SyncCsvLogger::openSegment(std::uint64_t index) {
    segment_ = index;
    char name[64];
    std::snprintf(name, sizeof(name), "sync_log_seg%06llu.csv", static_cast<unsigned long long>(index));
    std::string header = "set_id,reference_ts_ns,complete,skew_us,within_spec";
    for (int ch = 0; ch < channelCount_; ++ch) header += ",ch" + std::to_string(ch) + "_ts_ns";
    out_.open(directory_ / name, header + '\n');
}

void SyncCsvLogger::onSyncedSet(const SyncedFrameSet& set) {
    const auto segment = segmentOf_();
    std::lock_guard lock(mutex_);
    if (!segment) {
        out_.close();  // recording stopped: its last file is complete
        return;
    }
    if (segment != segment_) openSegment(*segment);
    std::ostringstream row;
    row << set.setId << ',' << set.referenceTsNs << ',' << (set.complete ? 1 : 0) << ','
        << static_cast<double>(set.skewNs) / 1000.0 << ',' << (set.withinSpec ? 1 : 0);
    for (int ch = 0; ch < channelCount_; ++ch) {
        row << ',';
        const auto idx = static_cast<std::size_t>(ch);
        if (idx < set.frames.size() && set.frames[idx]) row << set.frames[idx]->captureTsNs;
    }
    row << '\n';
    if (out_.append(row.str())) return;
    // Not an exception: that would end the sync thread, and the recording with it.
    const auto count = writeErrors_.fetch_add(1) + 1;
    if (count <= 3 || count % 1000 == 0)
        LOG_ERROR("sync", "cannot write the sync log of segment " << *segment << " (error #" << count << ", disk full?)");
}

}  // namespace gmsl
