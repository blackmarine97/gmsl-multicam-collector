#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

#include "storage/SegmentManifest.hpp"

namespace gmsl {

struct RetentionPolicy {
    std::uint64_t maxTotalBytes{0};  // 0 = unlimited
    std::uint64_t minFreeBytes{0};   // 0 = do not check
};

struct RetentionStats {
    std::uint64_t retainedBytes{0};
    std::uint64_t segmentsDeleted{0};
    std::uint64_t bytesDeleted{0};
};

/// Keeps a long-running recorder from filling the disk: when a limit is exceeded
/// it deletes the oldest segment index on ALL channels at once, so what remains
/// is always a synchronized set of recordings. The newest index is never deleted.
/// The limits are checked when a segment closes and whenever enforce() is called. The
/// second is needed because on a full disk no segment closes any more.
/// Earlier runs can be added; they are deleted before anything of the current run,
/// and a run's directory goes once its last segment is gone.
/// Deleted files are listed in deleted_segments.csv, which is how
/// scripts/verify_sync.py tells them apart from files that went missing.
class SegmentRetention {
public:
    using FreeSpaceProbe = std::function<std::uint64_t(const std::filesystem::path&)>;

    /// `probe` defaults to the real filesystem; tests inject a fake.
    SegmentRetention(std::filesystem::path root, RetentionPolicy policy, FreeSpaceProbe probe = {});

    /// Adds the segments of an earlier run, including unfinished ones (*.part). Call oldest run first, before recording starts.
    void addPreviousRun(const std::filesystem::path& runRoot);

    /// Thread-safe; called by channel recorder threads as segments close, and for a segment
    /// that failed and left a .part file, which takes space too.
    void onSegmentClosed(const SegmentEntry& entry);
    /// Deletes the oldest segments until the limits hold. Thread-safe.
    void enforce();
    RetentionStats stats() const;
    /// Called for each file of the current run that is deleted, under the retention lock.
    /// Files of earlier runs are not reported: their names repeat in the current run.
    /// Set before recording starts.
    void onDeleted(std::function<void(const SegmentEntry&)> handler) { onDeleted_ = std::move(handler); }

    /// Removes the unfinished segments (*.part) of an earlier run that hold no picture,
    /// with their .frames.csv.part. The others are playable and stay. Returns how many.
    static std::size_t removeEmptyParts(const std::filesystem::path& runRoot);
    /// Removes <directory>/<name>_seg<N>.csv for every N <= `index`. Sensor and sync log
    /// files share the video's segment numbers, so these cover only deleted video time.
    /// Returns how many.
    static std::size_t removeSegmentCsvUpTo(const std::filesystem::path& directory, std::uint64_t index);

private:
    struct SegmentKey {
        std::size_t run{0};  // position in previousRuns_, so older runs sort first
        std::uint64_t index{0};
        bool operator<(const SegmentKey& o) const { return run != o.run ? run < o.run : index < o.index; }
    };

    bool overLimit() const;
    void enforceLocked();
    void deleteOldest();

    const std::filesystem::path root_;
    const RetentionPolicy policy_;
    const FreeSpaceProbe probe_;
    mutable std::mutex mutex_;
    std::vector<std::filesystem::path> previousRuns_;  // the current run sorts after all of these
    std::map<SegmentKey, std::vector<SegmentEntry>> segments_;
    RetentionStats stats_;
    std::function<void(const SegmentEntry&)> onDeleted_;
};

}  // namespace gmsl
