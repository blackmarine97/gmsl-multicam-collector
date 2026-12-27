#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "core/Clock.hpp"

namespace gmsl {

struct SegmentEntry {
    int channel{0};
    std::uint64_t index{0};
    std::string file;  // relative to output root
    std::uint64_t frames{0};
    std::uint64_t bytes{0};
    TimestampNs firstCaptureTsNs{0};
    TimestampNs lastCaptureTsNs{0};
    std::uint64_t firstSetId{0};
    std::uint64_t lastSetId{0};
    bool startsWithKeyframe{false};
};

/// segments.csv: one row per closed segment, shared by all channel writers.
class SegmentManifest {
public:
    explicit SegmentManifest(const std::filesystem::path& file);
    /// Reads a manifest written by an earlier run; malformed rows are skipped.
    static std::vector<SegmentEntry> load(const std::filesystem::path& file);
    /// Never throws for a write failure (disk full): the row is kept and written
    /// with the next one. Handlers run either way; an exception from one is logged.
    void append(const SegmentEntry& entry);
    /// Adds a handler called after each append, outside the lock, in the order added.
    /// Register every handler before recording starts.
    void onAppend(std::function<void(const SegmentEntry&)> handler) { onAppend_.push_back(std::move(handler)); }

    /// A segment that failed and stays as `entry.file` (.part). It gets no row; the
    /// handlers only learn that it takes space.
    void reportIncomplete(const SegmentEntry& entry) { run(onIncomplete_, entry); }
    void onIncomplete(std::function<void(const SegmentEntry&)> handler) { onIncomplete_.push_back(std::move(handler)); }

private:
    using Handlers = std::vector<std::function<void(const SegmentEntry&)>>;
    static void run(const Handlers& handlers, const SegmentEntry& entry);
    void writePending();  // under mutex_

    std::mutex mutex_;
    std::ofstream out_;
    std::string pending_;        // rows not yet on disk
    bool afterFailure_{false};   // the last write failed and may have left half a row
    Handlers onAppend_;
    Handlers onIncomplete_;
};

}  // namespace gmsl
