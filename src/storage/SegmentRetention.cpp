#include "storage/SegmentRetention.hpp"

#include <fstream>
#include <system_error>

#include "core/Logger.hpp"

namespace gmsl {

SegmentRetention::SegmentRetention(std::filesystem::path root, RetentionPolicy policy, FreeSpaceProbe probe)
    : root_(std::move(root)), policy_(policy), probe_(probe ? std::move(probe) : [](const std::filesystem::path& p) {
          return static_cast<std::uint64_t>(std::filesystem::space(p).available);
      }) {}

void SegmentRetention::addPreviousRun(const std::filesystem::path& runRoot) {
    std::lock_guard lock(mutex_);
    const std::size_t run = previousRuns_.size();
    previousRuns_.push_back(runRoot);
    for (auto& entry : SegmentManifest::load(runRoot / "segments.csv")) {
        const auto relative = std::filesystem::path(entry.file).lexically_normal();
        const bool escapes = relative.is_absolute() || *relative.begin() == "..";
        std::error_code ec;
        if (escapes || !std::filesystem::exists(runRoot / relative, ec)) continue;  // already deleted
        stats_.retainedBytes += entry.bytes;
        segments_[{run, entry.index}].push_back(std::move(entry));
    }
}

void SegmentRetention::onSegmentClosed(const SegmentEntry& entry) {
    std::lock_guard lock(mutex_);
    segments_[{previousRuns_.size(), entry.index}].push_back(entry);
    stats_.retainedBytes += entry.bytes;
    while (segments_.size() > 1 && overLimit()) deleteOldest();
}

bool SegmentRetention::overLimit() const {
    if (policy_.maxTotalBytes > 0 && stats_.retainedBytes > policy_.maxTotalBytes) return true;
    if (policy_.minFreeBytes > 0) {
        try {
            return probe_(root_) < policy_.minFreeBytes;
        } catch (const std::exception& e) {
            LOG_WARN("retention", "free space check failed: " << e.what());
        }
    }
    return false;
}

void SegmentRetention::deleteOldest() {
    const auto oldest = segments_.begin();
    const SegmentKey key = oldest->first;
    const bool isPrevious = key.run < previousRuns_.size();
    const std::filesystem::path root = isPrevious ? previousRuns_[key.run] : root_;

    const auto logPath = root / "deleted_segments.csv";
    const bool isNew = !std::filesystem::exists(logPath);
    std::ofstream deletedLog(logPath, std::ios::app);
    if (isNew) deletedLog << "file,index,bytes\n";
    for (const auto& entry : oldest->second) {
        std::filesystem::path media = root / entry.file;
        std::error_code ec;
        std::filesystem::remove(media, ec);
        if (ec) LOG_WARN("retention", "cannot delete " << media.string() << ": " << ec.message());
        std::filesystem::remove(media.replace_extension(".frames.csv"), ec);
        deletedLog << entry.file << ',' << entry.index << ',' << entry.bytes << '\n';
        stats_.retainedBytes -= entry.bytes;
        stats_.bytesDeleted += entry.bytes;
        if (!isPrevious && onDeleted_) onDeleted_(entry);
    }
    deletedLog.close();
    ++stats_.segmentsDeleted;
    LOG_INFO("retention", "deleted segment " << key.index << " on " << oldest->second.size() << " channel(s) in "
                                             << root.filename().string());
    segments_.erase(oldest);

    if (segments_.empty()) return;
    const auto& next = *segments_.begin();
    std::error_code ec;
    if (next.first.run != key.run) {
        // Logs and sensor data of a run without video would otherwise pile up without limit.
        if (isPrevious) std::filesystem::remove_all(root, ec);
        return;
    }
    // Sensor files older than the oldest remaining video no longer belong to anything.
    const auto cutoff = std::filesystem::last_write_time(root / next.second.front().file, ec);
    if (ec) return;
    for (const auto& item : std::filesystem::directory_iterator(root / "sensors", ec)) {
        std::error_code itemEc;
        if (item.last_write_time(itemEc) < cutoff && !itemEc) std::filesystem::remove(item.path(), itemEc);
    }
}

RetentionStats SegmentRetention::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

std::size_t SegmentRetention::removeStaleParts(const std::filesystem::path& root) {
    std::size_t removed = 0;
    std::error_code ec;
    for (const auto& item : std::filesystem::recursive_directory_iterator(root, ec)) {
        if (item.path().extension() != ".part") continue;
        std::error_code removeEc;
        if (std::filesystem::remove(item.path(), removeEc)) ++removed;
    }
    return removed;
}

}  // namespace gmsl
