#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>

#include "sync/SyncStage.hpp"

namespace gmsl {

/// Writes one CSV row per recorded set to <root>/sync/sync_log_seg<index>.csv, split
/// like every other file at the video's segment boundaries. These files are the
/// evidence used by scripts/verify_sync.py: it recomputes skew from the raw
/// per-channel timestamps rather than trusting the in-process statistics.
///
/// Columns: set_id,reference_ts_ns,complete,skew_us,within_spec,ch0_ts_ns,...
class SyncCsvLogger final : public ISyncedSetListener {
public:
    /// The segment of the set being handled, or empty while nothing is recorded.
    using SegmentOf = std::function<std::optional<std::uint64_t>()>;

    /// `segmentOf` is asked on the sync thread, so whatever decides the segment must be
    /// registered with the sync stage before this logger.
    SyncCsvLogger(std::filesystem::path root, int channelCount, SegmentOf segmentOf);
    ~SyncCsvLogger() override;

    void onSyncedSet(const SyncedFrameSet& set) override;
    void flush();

private:
    void openSegment(std::uint64_t index);

    const std::filesystem::path directory_;
    const int channelCount_;
    const SegmentOf segmentOf_;
    std::mutex mutex_;
    std::ofstream out_;
    std::optional<std::uint64_t> segment_;
};

}  // namespace gmsl
