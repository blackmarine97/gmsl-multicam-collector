#include "sync/SyncCsvLogger.hpp"

#include <cstdio>
#include <utility>

#include "core/Logger.hpp"

namespace gmsl {

SyncCsvLogger::SyncCsvLogger(std::filesystem::path root, int channelCount, SegmentOf segmentOf)
    : directory_(std::move(root) / "sync"), channelCount_(channelCount), segmentOf_(std::move(segmentOf)) {
    std::filesystem::create_directories(directory_);
}

SyncCsvLogger::~SyncCsvLogger() { flush(); }

void SyncCsvLogger::openSegment(std::uint64_t index) {
    segment_ = index;
    out_.close();
    out_.clear();  // a write that failed (full disk) must not silence the next file
    char name[64];
    std::snprintf(name, sizeof(name), "sync_log_seg%06llu.csv", static_cast<unsigned long long>(index));
    out_.open(directory_ / name, std::ios::out | std::ios::trunc);
    if (!out_) {
        // Not an exception: that would end the sync thread, and the recording with it.
        LOG_ERROR("sync", "cannot open " << (directory_ / name).string());
        return;
    }
    out_ << "set_id,reference_ts_ns,complete,skew_us,within_spec";
    for (int ch = 0; ch < channelCount_; ++ch) out_ << ",ch" << ch << "_ts_ns";
    out_ << '\n';
}

void SyncCsvLogger::onSyncedSet(const SyncedFrameSet& set) {
    const auto segment = segmentOf_();
    std::lock_guard lock(mutex_);
    if (!segment) {
        if (out_.is_open()) out_.close();  // recording stopped: its last file is complete
        return;
    }
    if (segment != segment_) openSegment(*segment);
    out_ << set.setId << ',' << set.referenceTsNs << ',' << (set.complete ? 1 : 0) << ','
         << static_cast<double>(set.skewNs) / 1000.0 << ',' << (set.withinSpec ? 1 : 0);
    for (int ch = 0; ch < channelCount_; ++ch) {
        out_ << ',';
        const auto idx = static_cast<std::size_t>(ch);
        if (idx < set.frames.size() && set.frames[idx]) out_ << set.frames[idx]->captureTsNs;
    }
    out_ << '\n';
}

void SyncCsvLogger::flush() {
    std::lock_guard lock(mutex_);
    if (out_.is_open()) out_.flush();
}

}  // namespace gmsl
