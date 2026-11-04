#include "storage/SegmentRetention.hpp"

#include <system_error>

#include "core/Logger.hpp"

namespace gmsl {

SegmentRetention::SegmentRetention(std::filesystem::path root, RetentionPolicy policy, FreeSpaceProbe probe)
    : root_(std::move(root)), policy_(policy), probe_(probe ? std::move(probe) : [](const std::filesystem::path& p) {
          return static_cast<std::uint64_t>(std::filesystem::space(p).available);
      }) {}

void SegmentRetention::onSegmentClosed(const SegmentEntry& entry) {
    std::lock_guard lock(mutex_);
    byIndex_[entry.index].push_back(entry);
    stats_.retainedBytes += entry.bytes;
    while (byIndex_.size() > 1 && overLimit()) deleteOldest();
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
    const auto oldest = byIndex_.begin();
    if (!deletedLog_.is_open()) {
        const auto logPath = root_ / "deleted_segments.csv";
        const bool isNew = !std::filesystem::exists(logPath);
        deletedLog_.open(logPath, std::ios::app);
        if (isNew) deletedLog_ << "file,index,bytes\n";
    }
    for (const auto& entry : oldest->second) {
        std::filesystem::path media = root_ / entry.file;
        std::error_code ec;
        std::filesystem::remove(media, ec);
        if (ec) LOG_WARN("retention", "cannot delete " << media.string() << ": " << ec.message());
        std::filesystem::remove(media.replace_extension(".frames.csv"), ec);
        deletedLog_ << entry.file << ',' << entry.index << ',' << entry.bytes << '\n';
        stats_.retainedBytes -= entry.bytes;
        stats_.bytesDeleted += entry.bytes;
    }
    deletedLog_.flush();
    ++stats_.segmentsDeleted;
    LOG_INFO("retention", "deleted segment " << oldest->first << " on " << oldest->second.size() << " channel(s)");
    byIndex_.erase(oldest);

    // Sensor files older than the oldest remaining video no longer belong to anything.
    if (byIndex_.empty() || byIndex_.begin()->second.empty()) return;
    std::error_code ec;
    const auto cutoff = std::filesystem::last_write_time(root_ / byIndex_.begin()->second.front().file, ec);
    if (ec) return;
    for (const auto& item : std::filesystem::directory_iterator(root_ / "sensors", ec)) {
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
