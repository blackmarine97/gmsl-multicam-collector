#include "storage/SegmentRetention.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <system_error>

#include "core/Logger.hpp"

namespace gmsl {
namespace {
constexpr std::uintmax_t kSmallestUsefulPart = 1024;  // less holds file headers but no picture

bool endsWith(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

/// <x>.mp4 -> <x>.frames.csv and <x>.mp4.part -> <x>.frames.csv.part
std::filesystem::path framesCsvOf(std::filesystem::path media) {
    if (media.extension() != ".part") return media.replace_extension(".frames.csv");
    return media.replace_extension().replace_extension(".frames.csv").string() + ".part";
}

/// Unfinished media files below `root` (not their .frames.csv.part).
std::vector<std::filesystem::path> unfinishedMedia(const std::filesystem::path& root) {
    std::vector<std::filesystem::path> found;
    std::error_code ec;
    for (const auto& item : std::filesystem::recursive_directory_iterator(root, ec)) {
        const std::string name = item.path().filename().string();
        if (endsWith(name, ".part") && !endsWith(name, ".frames.csv.part")) found.push_back(item.path());
    }
    return found;
}
}  // namespace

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
    // What a crash left unfinished is not in segments.csv, but it takes space as well.
    for (const auto& path : unfinishedMedia(runRoot)) {
        SegmentEntry entry;
        unsigned long long index = 0;
        if (std::sscanf(path.filename().string().c_str(), "ch%d_seg%llu", &entry.channel, &index) != 2) continue;
        std::error_code ec;
        const auto bytes = std::filesystem::file_size(path, ec);
        if (ec) continue;
        entry.index = index;
        entry.bytes = bytes;
        entry.file = path.lexically_relative(runRoot).generic_string();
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
        const std::filesystem::path media = root / entry.file;
        std::error_code ec;
        std::filesystem::remove(media, ec);
        if (ec) LOG_WARN("retention", "cannot delete " << media.string() << ": " << ec.message());
        std::filesystem::remove(framesCsvOf(media), ec);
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

    // Sensor and sync log files carry the video's segment numbers; those up to this index cover
    // only deleted video time. (Choosing by modification time removed files that
    // were still needed: a sensor file is last written before its video segment
    // closes.)
    removeSegmentCsvUpTo(root / "sensors", key.index);
    removeSegmentCsvUpTo(root / "sync", key.index);

    // Logs and sensor data of a run without video would otherwise pile up without limit.
    if (isPrevious && (segments_.empty() || segments_.begin()->first.run != key.run)) {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
}

std::size_t SegmentRetention::removeSegmentCsvUpTo(const std::filesystem::path& directory, std::uint64_t index) {
    std::size_t removed = 0;
    std::error_code ec;
    for (const auto& item : std::filesystem::directory_iterator(directory, ec)) {
        // <id>_seg<digits>.csv; anything else is left alone.
        const std::string name = item.path().filename().string();
        const auto seg = name.rfind("_seg");
        if (seg == std::string::npos || item.path().extension() != ".csv") continue;
        const std::string digits = name.substr(seg + 4, name.size() - seg - 4 - 4);
        if (digits.empty() || digits.size() > 18 || digits.find_first_not_of("0123456789") != std::string::npos) continue;
        if (std::stoull(digits) > index) continue;
        std::error_code removeEc;
        if (std::filesystem::remove(item.path(), removeEc)) ++removed;
    }
    return removed;
}

RetentionStats SegmentRetention::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

std::size_t SegmentRetention::removeEmptyParts(const std::filesystem::path& root) {
    std::size_t removed = 0;
    for (const auto& media : unfinishedMedia(root)) {
        std::error_code ec;
        if (std::filesystem::file_size(media, ec) >= kSmallestUsefulPart || ec) continue;
        if (std::filesystem::remove(media, ec)) ++removed;
        std::filesystem::remove(framesCsvOf(media), ec);
    }
    return removed;
}

}  // namespace gmsl
