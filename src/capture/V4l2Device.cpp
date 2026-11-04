#include "capture/V4l2Device.hpp"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "core/Logger.hpp"

namespace gmsl {
namespace {

int xioctl(int fd, unsigned long request, void* arg) {
    int rc = 0;
    do {
        rc = ::ioctl(fd, request, arg);
    } while (rc == -1 && errno == EINTR);
    return rc;
}

std::uint32_t fourcc(PixelFormat format) {
    switch (format) {
        case PixelFormat::Uyvy: return V4L2_PIX_FMT_UYVY;
        case PixelFormat::Yuyv: return V4L2_PIX_FMT_YUYV;
        case PixelFormat::Nv12: return V4L2_PIX_FMT_NV12;
    }
    return 0;
}

}  // namespace

V4l2Device::V4l2Device(V4l2DeviceConfig config) : config_(std::move(config)) {}

V4l2Device::~V4l2Device() { close(); }

void V4l2Device::open() {
    close();
    auto fail = [this](const std::string& what) {
        const std::string message = config_.path + ": " + what + ": " + std::strerror(errno);
        close();
        throw std::runtime_error(message);
    };

    fd_ = ::open(config_.path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) fail("open");

    v4l2_capability cap{};
    if (xioctl(fd_, VIDIOC_QUERYCAP, &cap) != 0) fail("VIDIOC_QUERYCAP");
    const auto caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
    if (!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_STREAMING)) {
        errno = ENOTSUP;
        fail("not a streaming capture device");
    }

    v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = static_cast<std::uint32_t>(config_.width);
    fmt.fmt.pix.height = static_cast<std::uint32_t>(config_.height);
    fmt.fmt.pix.pixelformat = fourcc(config_.format);
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd_, VIDIOC_S_FMT, &fmt) != 0) fail("VIDIOC_S_FMT");
    // Drivers silently adjust what they cannot do; recording something else would be worse than failing.
    if (fmt.fmt.pix.width != static_cast<std::uint32_t>(config_.width) ||
        fmt.fmt.pix.height != static_cast<std::uint32_t>(config_.height) || fmt.fmt.pix.pixelformat != fourcc(config_.format)) {
        errno = EINVAL;
        fail("driver does not support the requested format");
    }
    stride_ = fmt.fmt.pix.bytesperline;

    v4l2_streamparm parm{};
    parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    parm.parm.capture.timeperframe.numerator = 1000;
    parm.parm.capture.timeperframe.denominator = static_cast<std::uint32_t>(std::lround(config_.fps * 1000.0));
    if (xioctl(fd_, VIDIOC_S_PARM, &parm) != 0)  // optional: many FSYNC-driven sensors have no such control
        LOG_DEBUG("v4l2", config_.path << ": frame rate not settable: " << std::strerror(errno));

    v4l2_requestbuffers req{};
    req.count = config_.bufferCount;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd_, VIDIOC_REQBUFS, &req) != 0) fail("VIDIOC_REQBUFS");
    if (req.count < 2) {
        errno = ENOMEM;
        fail("driver granted too few buffers");
    }

    for (std::uint32_t i = 0; i < req.count; ++i) {
        v4l2_buffer buf{};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(fd_, VIDIOC_QUERYBUF, &buf) != 0) fail("VIDIOC_QUERYBUF");
        void* start = ::mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, buf.m.offset);
        if (start == MAP_FAILED) fail("mmap");
        buffers_.push_back({start, buf.length});
        if (xioctl(fd_, VIDIOC_QBUF, &buf) != 0) fail("VIDIOC_QBUF");
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd_, VIDIOC_STREAMON, &type) != 0) fail("VIDIOC_STREAMON");
    LOG_INFO("v4l2", config_.path << " streaming " << config_.width << 'x' << config_.height << ' ' << toString(config_.format));
}

IVideoDevice::WaitResult V4l2Device::next(DeviceBuffer& out, int timeoutMs) {
    if (fd_ < 0) return WaitResult::Error;
    pollfd pfd{fd_, POLLIN, 0};
    const int rc = ::poll(&pfd, 1, timeoutMs);
    if (rc == 0 || (rc < 0 && errno == EINTR)) return WaitResult::Timeout;
    if (rc < 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) return WaitResult::Error;

    v4l2_buffer buf{};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd_, VIDIOC_DQBUF, &buf) != 0) return errno == EAGAIN ? WaitResult::Timeout : WaitResult::Error;
    if (buf.index >= buffers_.size()) return WaitResult::Error;

    if ((buf.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) != V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC && !warnedClock_) {
        warnedClock_ = true;
        LOG_WARN("v4l2", config_.path << ": driver timestamps are not CLOCK_MONOTONIC; channel sync cannot be trusted");
    }
    if (buf.flags & V4L2_BUF_FLAG_ERROR) LOG_DEBUG("v4l2", config_.path << ": buffer flagged with a transfer error");

    out.data = static_cast<const std::uint8_t*>(buffers_[buf.index].start);
    out.bytes = buf.bytesused;
    out.stride = stride_;
    out.timestampNs = static_cast<TimestampNs>(buf.timestamp.tv_sec) * kNsPerSec + static_cast<TimestampNs>(buf.timestamp.tv_usec) * kNsPerUs;
    out.sequence = buf.sequence;
    out.index = static_cast<int>(buf.index);
    return WaitResult::Frame;
}

void V4l2Device::release(int index) {
    if (fd_ < 0) return;
    v4l2_buffer buf{};
    buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = static_cast<std::uint32_t>(index);
    if (xioctl(fd_, VIDIOC_QBUF, &buf) != 0) LOG_WARN("v4l2", config_.path << ": VIDIOC_QBUF: " << std::strerror(errno));
}

void V4l2Device::close() {
    if (fd_ < 0) return;
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    xioctl(fd_, VIDIOC_STREAMOFF, &type);
    for (const auto& b : buffers_) ::munmap(b.start, b.length);
    buffers_.clear();
    ::close(fd_);
    fd_ = -1;
}

}  // namespace gmsl
