#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "storage/SegmentManifest.hpp"

namespace gmsl {

/// The most recently closed segment files, for status reports ("which files were saved").
/// Keeps only the newest `capacity` entries so a long run does not grow the report;
/// segments.csv remains the complete list.
class RecentSegments {
public:
    struct Snapshot {
        std::uint64_t filesClosed{0};
        std::uint64_t bytesClosed{0};
        std::vector<SegmentEntry> recent;  // oldest first
    };

    explicit RecentSegments(std::size_t capacity);

    /// Thread-safe: every channel recorder closes its own segments.
    void add(const SegmentEntry& entry);
    /// Drops a file that no longer exists (deleted by the storage limit). The totals stay:
    /// they count what was saved, not what is left.
    void remove(const std::string& file);
    Snapshot snapshot() const;

private:
    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::deque<SegmentEntry> recent_;
    std::uint64_t filesClosed_{0};
    std::uint64_t bytesClosed_{0};
};

}  // namespace gmsl
