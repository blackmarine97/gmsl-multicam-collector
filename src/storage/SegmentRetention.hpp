#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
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
/// Deleted files are listed in deleted_segments.csv, which is how
/// scripts/verify_sync.py tells them apart from files that went missing.
class SegmentRetention {
public:
    using FreeSpaceProbe = std::function<std::uint64_t(const std::filesystem::path&)>;

    /// `probe` defaults to the real filesystem; tests inject a fake.
    SegmentRetention(std::filesystem::path root, RetentionPolicy policy, FreeSpaceProbe probe = {});

    /// Thread-safe; called by channel recorder threads as segments close.
    void onSegmentClosed(const SegmentEntry& entry);
    RetentionStats stats() const;

    /// Removes *.part files left behind by a crashed run. Returns how many.
    static std::size_t removeStaleParts(const std::filesystem::path& root);

private:
    bool overLimit() const;
    void deleteOldest();

    const std::filesystem::path root_;
    const RetentionPolicy policy_;
    const FreeSpaceProbe probe_;
    mutable std::mutex mutex_;
    std::map<std::uint64_t, std::vector<SegmentEntry>> byIndex_;
    std::ofstream deletedLog_;
    RetentionStats stats_;
};

}  // namespace gmsl
