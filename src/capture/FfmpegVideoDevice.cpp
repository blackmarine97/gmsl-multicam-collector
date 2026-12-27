#include "capture/FfmpegVideoDevice.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>

#include "core/Clock.hpp"
#include "core/Logger.hpp"
#include "core/UrlRedaction.hpp"

extern char** environ;

namespace gmsl {

FfmpegVideoDevice::FfmpegVideoDevice(FfmpegDeviceConfig config)
    : config_(std::move(config)), frameBytes_(requiredBytes(PixelFormat::Nv12, config_.height, config_.width)) {
    if (config_.width <= 0 || config_.height <= 0 || config_.width % 2 || config_.height % 2)
        throw std::invalid_argument("ffmpeg input needs positive, even dimensions");
    if (config_.inputArgs.empty()) throw std::invalid_argument("ffmpeg input arguments are empty");
    frame_.resize(frameBytes_);
}

FfmpegVideoDevice::~FfmpegVideoDevice() { close(); }

std::vector<std::string> FfmpegVideoDevice::commandLine() const {
    std::vector<std::string> args{config_.ffmpegPath, "-hide_banner", "-loglevel", "error", "-nostdin"};
    args.insert(args.end(), config_.inputArgs.begin(), config_.inputArgs.end());
    const std::string size = std::to_string(config_.width) + ":" + std::to_string(config_.height);
    for (const char* a : {"-an", "-sn", "-vf"}) args.emplace_back(a);
    args.push_back("scale=" + size + ",format=nv12");
    for (const char* a : {"-pix_fmt", "nv12", "-f", "rawvideo", "pipe:1"}) args.emplace_back(a);
    return args;
}

void FfmpegVideoDevice::open() {
    close();
    int pipeFds[2];
    if (::pipe2(pipeFds, O_CLOEXEC) != 0) throw std::runtime_error(std::string("pipe: ") + std::strerror(errno));
    // ffmpeg names its input in its messages, password included, so they go through logErrors().
    int errorFds[2];
    if (::pipe2(errorFds, O_CLOEXEC) != 0) {
        const int error = errno;
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        throw std::runtime_error(std::string("pipe: ") + std::strerror(error));
    }
    ::fcntl(errorFds[0], F_SETFL, O_NONBLOCK);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, errorFds[1], STDERR_FILENO);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    // Everything else stays with the collector. Segment files are std::ofstreams,
    // which cannot be opened O_CLOEXEC: inherited, a deleted segment would keep its
    // disk space for as long as this ffmpeg runs, defeating the storage limits.
    posix_spawn_file_actions_addclosefrom_np(&actions, STDERR_FILENO + 1);
#endif

    // Own process group: Ctrl+C in the terminal goes to the collector only, which
    // then stops ffmpeg itself after the last frames are recorded.
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);

    const auto args = commandLine();
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid = -1;
    const int rc = ::posix_spawnp(&pid, argv[0], &actions, &attr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    ::close(pipeFds[1]);
    ::close(errorFds[1]);
    if (rc != 0) {
        ::close(pipeFds[0]);
        ::close(errorFds[0]);
        throw std::runtime_error("cannot start " + config_.ffmpegPath + ": " + std::strerror(rc));
    }
    pid_ = pid;
    fd_ = pipeFds[0];
    errorFd_ = errorFds[0];
    filled_ = 0;
}

IVideoDevice::WaitResult FfmpegVideoDevice::next(DeviceBuffer& out, int timeoutMs) {
    if (fd_ < 0) return WaitResult::Error;
    SteadyClock clock;
    const TimestampNs deadline = clock.now() + msToNs(timeoutMs);
    while (filled_ < frameBytes_) {
        const TimestampNs left = deadline - clock.now();
        if (left <= 0) return WaitResult::Timeout;
        pollfd p[2] = {{fd_, POLLIN, 0}, {errorFd_, POLLIN, 0}};  // a closed one is -1: ignored
        const int ready = ::poll(p, 2, static_cast<int>((left + kNsPerMs - 1) / kNsPerMs));
        if (ready < 0) {
            if (errno == EINTR) continue;
            return WaitResult::Error;
        }
        if (ready == 0) return WaitResult::Timeout;
        if (p[1].revents) logErrors();
        if (!p[0].revents) continue;
        const ssize_t n = ::read(fd_, frame_.data() + filled_, frameBytes_ - filled_);
        if (n < 0) {
            if (errno == EINTR) continue;
            return WaitResult::Error;
        }
        if (n == 0) {  // ffmpeg ended; it said why
            logErrors();
            return WaitResult::Error;
        }
        filled_ += static_cast<std::size_t>(n);
    }
    filled_ = 0;
    out.data = frame_.data();
    out.bytes = frameBytes_;
    out.stride = static_cast<std::size_t>(config_.width);
    out.timestampNs = clock.now();
    out.sequence = ++sequence_;
    out.index = 0;
    return WaitResult::Frame;
}

void FfmpegVideoDevice::logErrors() {
    char buffer[4096];
    for (int i = 0; i < 16 && errorFd_ >= 0; ++i) {  // no more than a pipe holds, then back to the frames
        const ssize_t n = ::read(errorFd_, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return;
        if (n <= 0) {
            logErrorLine();
            ::close(errorFd_);
            errorFd_ = -1;
            return;
        }
        for (ssize_t k = 0; k < n; ++k) {
            if (buffer[k] == '\n') logErrorLine();
            else if (errorLine_.size() < 4096) errorLine_ += buffer[k];
        }
    }
}

void FfmpegVideoDevice::logErrorLine() {
    if (!errorLine_.empty()) LOG_WARN("ffmpeg", redactUrls(errorLine_));
    errorLine_.clear();
}

void FfmpegVideoDevice::close() {
    if (errorFd_ >= 0) {
        logErrors();
        logErrorLine();
    }
    if (errorFd_ >= 0) {
        ::close(errorFd_);
        errorFd_ = -1;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    if (pid_ > 0) {
        ::kill(pid_, SIGKILL);  // nothing to save: it only decodes
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
        pid_ = -1;
    }
    filled_ = 0;
}

}  // namespace gmsl
