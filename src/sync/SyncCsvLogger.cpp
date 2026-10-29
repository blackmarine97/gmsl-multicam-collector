#include "sync/SyncCsvLogger.hpp"

#include <stdexcept>

namespace gmsl {

SyncCsvLogger::SyncCsvLogger(const std::filesystem::path& file, int channelCount) : channelCount_(channelCount) {
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path());
    out_.open(file, std::ios::out | std::ios::trunc);
    if (!out_) throw std::runtime_error("cannot open sync log " + file.string());
    out_ << "set_id,reference_ts_ns,complete,skew_us,within_spec";
    for (int ch = 0; ch < channelCount_; ++ch) out_ << ",ch" << ch << "_ts_ns";
    out_ << '\n';
}

SyncCsvLogger::~SyncCsvLogger() { flush(); }

void SyncCsvLogger::onSyncedSet(const SyncedFrameSet& set) {
    std::lock_guard lock(mutex_);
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
    out_.flush();
}

}  // namespace gmsl
