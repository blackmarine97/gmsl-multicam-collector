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

/// What is in `directory`, as far as it can be read. The range-for over a
/// directory_iterator throws when moving on fails, even with an error_code.
std::vector<std::filesystem::path> entriesOf(const std::filesystem::path& directory) {
    std::vector<std::filesystem::path> found;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec))
        found.push_back(it->path());
    return found;
}

/// The run directory may not exist yet: its parent is on the same file system.
std::uint64_t freeSpace(const std::filesystem::path& root) {
    return static_cast<std::uint64_t>(
        std::filesystem::space(std::filesystem::exists(root) ? root : root.parent_path()).available);
}

/// <x>.mp4 -> <x>.frames.csv and <x>.mp4.part -> <x>.frames.csv.part
std::filesystem::path framesCsvOf(std::filesystem::path media) {
    if (media.extension() != ".part") return media.replace_extension(".frames.csv");
    return media.replace_extension().replace_extension(".frames.csv").string() + ".part";
}

/// Unfinished media files (not their .frames.csv.part) of the run in `runRoot`: only
/// <runRoot>/ch<N>/ch<N>_seg*. Anything else is not ours. Never throws: a folder that
/// cannot be read has nothing to offer.
std::vector<std::filesystem::path> unfinishedMedia(const std::filesystem::path& runRoot) {
    std::vector<std::filesystem::path> found;
    for (const auto& channel : entriesOf(runRoot)) {
        const std::string dir = channel.filename().string();
        if (dir.size() < 3 || dir.compare(0, 2, "ch") != 0 || dir.find_first_not_of("0123456789", 2) != std::string::npos)
            continue;
        for (const auto& file : entriesOf(channel)) {
            const std::string name = file.filename().string();
            if (name.rfind(dir + "_seg", 0) == 0 && endsWith(name, ".part") && !endsWith(name, ".frames.csv.part"))
                found.push_back(file);
        }
    }
    return found;
}
}  // namespace

SegmentRetention::SegmentRetention(std::filesystem::path root, RetentionPolicy policy, FreeSpaceProbe probe)
    : root_(std::move(root)), policy_(policy), probe_(probe ? std::move(probe) : FreeSpaceProbe(freeSpace)) {}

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
    enforceLocked();
}

void SegmentRetention::enforce() {
    std::lock_guard lock(mutex_);
    enforceLocked();
}

void SegmentRetention::enforceLocked() {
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

    // Files first, log second: on a full disk there is no room for the log before.
    std::string rows;
    for (const auto& entry : oldest->second) {
        const std::filesystem::path media = root / entry.file;
        std::error_code ec;
        std::filesystem::remove(media, ec);
        if (ec) LOG_WARN("retention", "cannot delete " << media.string() << ": " << ec.message());
        std::filesystem::remove(framesCsvOf(media), ec);
        rows += entry.file + ',' + std::to_string(entry.index) + ',' + std::to_string(entry.bytes) + '\n';
        stats_.retainedBytes -= entry.bytes;
        stats_.bytesDeleted += entry.bytes;
        if (!isPrevious && onDeleted_) onDeleted_(entry);
    }
    std::error_code logEc;
    const auto logPath = root / "deleted_segments.csv";
    const bool isNew = !std::filesystem::exists(logPath, logEc) || std::filesystem::file_size(logPath, logEc) == 0;
    std::ofstream deletedLog(logPath, std::ios::app);
    deletedLog << (isNew ? "file,index,bytes\n" : "") << rows;
    deletedLog.close();
    if (!deletedLog) LOG_WARN("retention", "cannot write " << logPath.string());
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
    for (const auto& path : entriesOf(directory)) {
        // <id>_seg<digits>.csv; anything else is left alone.
        const std::string name = path.filename().string();
        const auto seg = name.rfind("_seg");
        if (seg == std::string::npos || path.extension() != ".csv") continue;
        const std::string digits = name.substr(seg + 4, name.size() - seg - 4 - 4);
        if (digits.empty() || digits.size() > 18 || digits.find_first_not_of("0123456789") != std::string::npos) continue;
        if (std::stoull(digits) > index) continue;
        std::error_code removeEc;
        if (std::filesystem::remove(path, removeEc)) ++removed;
    }
    return removed;
}

RetentionStats SegmentRetention::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

std::size_t SegmentRetention::removeEmptyParts(const std::filesystem::path& runRoot) {
    std::size_t removed = 0;
    for (const auto& media : unfinishedMedia(runRoot)) {
        std::error_code ec;
        if (std::filesystem::file_size(media, ec) >= kSmallestUsefulPart || ec) continue;
        if (std::filesystem::remove(media, ec)) ++removed;
        std::filesystem::remove(framesCsvOf(media), ec);
    }
    return removed;
}

}  // namespace gmsl
