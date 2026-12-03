#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace gmsl {

/// Every start of the collector records into its own new directory
/// (<base>/run_<UTC time>), so a restart can never overwrite an earlier recording.
///
/// While the object lives it holds a lock on the base directory. A second collector
/// on the same base fails at startup: otherwise each one's cleanup (stale .part files,
/// storage limits) could delete files the other is still writing.
class RunDirectory {
public:
    /// Throws std::runtime_error if the base is in use or cannot be written.
    /// `timestamp` is the name suffix; tests pass a fixed value.
    explicit RunDirectory(std::filesystem::path base, std::string timestamp = {});
    ~RunDirectory();
    RunDirectory(const RunDirectory&) = delete;
    RunDirectory& operator=(const RunDirectory&) = delete;

    /// Creates the directory for this run. Throws if it cannot.
    void create();

    const std::filesystem::path& path() const { return path_; }
    /// Runs that already existed in the base directory, oldest first.
    const std::vector<std::filesystem::path>& previous() const { return previous_; }

private:
    const std::filesystem::path base_;
    const std::string timestamp_;
    std::filesystem::path path_;
    std::vector<std::filesystem::path> previous_;
    int lockFd_{-1};
};

}  // namespace gmsl
