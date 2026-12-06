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

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    // ffmpeg's own error messages go to the collector's stderr, next to its log.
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
    if (rc != 0) {
        ::close(pipeFds[0]);
        throw std::runtime_error("cannot start " + config_.ffmpegPath + ": " + std::strerror(rc));
    }
    pid_ = pid;
    fd_ = pipeFds[0];
    filled_ = 0;
}

IVideoDevice::WaitResult FfmpegVideoDevice::next(DeviceBuffer& out, int timeoutMs) {
    if (fd_ < 0) return WaitResult::Error;
    SteadyClock clock;
    const TimestampNs deadline = clock.now() + msToNs(timeoutMs);
    while (filled_ < frameBytes_) {
        const TimestampNs left = deadline - clock.now();
        if (left <= 0) return WaitResult::Timeout;
        pollfd p{fd_, POLLIN, 0};
        const int ready = ::poll(&p, 1, static_cast<int>((left + kNsPerMs - 1) / kNsPerMs));
        if (ready < 0) {
            if (errno == EINTR) continue;
            return WaitResult::Error;
        }
        if (ready == 0) return WaitResult::Timeout;
        const ssize_t n = ::read(fd_, frame_.data() + filled_, frameBytes_ - filled_);
        if (n < 0) {
            if (errno == EINTR) continue;
            return WaitResult::Error;
        }
        if (n == 0) return WaitResult::Error;  // ffmpeg ended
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

void FfmpegVideoDevice::close() {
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
