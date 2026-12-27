#include "storage/RunDirectory.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <stdexcept>
#include <utility>

#include "core/Logger.hpp"
#include "core/TimeFormat.hpp"

namespace gmsl {
namespace fs = std::filesystem;

RunDirectory::RunDirectory(fs::path base, std::string timestamp)
    : base_(std::move(base)), timestamp_(timestamp.empty() ? compactUtcTimestamp() : std::move(timestamp)) {
    fs::create_directories(base_);
    const auto lockFile = base_ / ".lock";
    lockFd_ = ::open(lockFile.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (lockFd_ < 0) throw std::runtime_error("cannot write to output directory " + base_.string());
    // The kernel drops the lock when the process dies, so a crash never blocks the next start.
    if (::flock(lockFd_, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK) {
            ::close(lockFd_);
            throw std::runtime_error("output directory " + base_.string() + " is in use by another collector");
        }
        LOG_WARN("storage", "file system does not support locking " << lockFile.string());
    }
    std::error_code ec;
    for (const auto& item : fs::directory_iterator(base_))
        if (item.is_directory(ec) && item.path().filename().string().rfind("run_", 0) == 0)
            previous_.push_back(item.path());
    std::sort(previous_.begin(), previous_.end());
}

RunDirectory::~RunDirectory() {
    if (lockFd_ >= 0) ::close(lockFd_);
}

void RunDirectory::create() {
    for (int n = 1; n < 100; ++n) {
        std::string name = "run_" + timestamp_;
        if (n > 1) {
            char suffix[16];
            std::snprintf(suffix, sizeof(suffix), "_%02d", n);  // padded, so names sort in start order
            name += suffix;
        }
        // create_directory() returns false if the name is taken: two starts in one second.
        if (fs::create_directory(base_ / name)) {
            path_ = base_ / name;
            return;
        }
    }
    throw std::runtime_error("cannot create a run directory in " + base_.string());
}

}  // namespace gmsl
