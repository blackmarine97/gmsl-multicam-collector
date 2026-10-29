#pragma once

#include <filesystem>
#include <fstream>
#include <mutex>

#include "sync/SyncStage.hpp"

namespace gmsl {

/// Writes one CSV row per synchronized set (sync_log.csv). This file is the
/// evidence used by scripts/verify_sync.py: it recomputes skew from the raw
/// per-channel timestamps rather than trusting the in-process statistics.
///
/// Columns: set_id,reference_ts_ns,complete,skew_us,within_spec,ch0_ts_ns,...
class SyncCsvLogger final : public ISyncedSetListener {
public:
    SyncCsvLogger(const std::filesystem::path& file, int channelCount);
    ~SyncCsvLogger() override;

    void onSyncedSet(const SyncedFrameSet& set) override;
    void flush();

private:
    std::mutex mutex_;
    std::ofstream out_;
    int channelCount_;
};

}  // namespace gmsl
