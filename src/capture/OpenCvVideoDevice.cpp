#include "capture/OpenCvVideoDevice.hpp"

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>
#include <stdexcept>
#include <vector>

#include "core/Logger.hpp"

namespace gmsl {
namespace {
/// A driver timestamp older than this is not a capture time on this host's clock.
constexpr TimestampNs kMaxAgeNs = kNsPerSec;
}  // namespace

struct OpenCvVideoDevice::Impl {
    OpenCvDeviceConfig config;
    bool camera{false};
    std::vector<cv::VideoCapture> capture{1};  // a vector, as waitAny() takes one
    cv::Mat bgr;
    cv::Mat scaled;
    cv::Mat i420;
    std::uint32_t sequence{0};
    SteadyClock clock;

    void request(int property, double value, const char* name) {
        if (!capture[0].set(property, value))
            LOG_WARN("camera", config.path << ": camera refused " << name << "; keeping its own setting");
    }
};

OpenCvVideoDevice::OpenCvVideoDevice(OpenCvDeviceConfig config) : impl_(std::make_unique<Impl>()) {
    if (!config.fourcc.empty() && config.fourcc.size() != 4)
        throw std::invalid_argument("a FOURCC has four characters, got '" + config.fourcc + "'");
    impl_->camera = config.path.rfind("/dev/", 0) == 0;
    impl_->config = std::move(config);
}

OpenCvVideoDevice::~OpenCvVideoDevice() { close(); }

void OpenCvVideoDevice::open() {
    close();
    Impl& d = *impl_;
    // 0: no thread pool. Each channel already has its own thread; OpenCV would add one per core.
    cv::setNumThreads(0);
    bool opened = false;
    try {
        opened = d.capture[0].open(d.config.path, d.camera ? cv::CAP_V4L2 : cv::CAP_ANY);
        if (opened && d.camera) {
            // Requests: the driver picks the nearest mode it has. The format comes first,
            // as the sizes and rates on offer depend on it.
            const std::string& f = d.config.fourcc;
            if (!f.empty()) d.request(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc(f[0], f[1], f[2], f[3]), f.c_str());
            d.request(cv::CAP_PROP_FRAME_WIDTH, d.config.width, "the width");
            d.request(cv::CAP_PROP_FRAME_HEIGHT, d.config.height, "the height");
            d.request(cv::CAP_PROP_FPS, d.config.fps, "the frame rate");
            opened = d.capture[0].isOpened();
        }
    } catch (const cv::Exception& e) {
        close();
        throw std::runtime_error("OpenCV cannot open " + d.config.path + ": " + e.what());
    }
    if (!opened) {
        close();
        throw std::runtime_error("OpenCV cannot open " + d.config.path);
    }
    if (d.camera)
        LOG_INFO("camera", d.config.path << ": " << d.capture[0].get(cv::CAP_PROP_FRAME_WIDTH) << 'x'
                                         << d.capture[0].get(cv::CAP_PROP_FRAME_HEIGHT) << " at "
                                         << d.capture[0].get(cv::CAP_PROP_FPS) << " fps");
}

IVideoDevice::WaitResult OpenCvVideoDevice::next(DeviceBuffer& out, int timeoutMs) {
    Impl& d = *impl_;
    try {
        if (d.camera) {
            std::vector<int> ready;
            if (!cv::VideoCapture::waitAny(d.capture, ready, timeoutMs * kNsPerMs)) return WaitResult::Timeout;
            if (!d.capture[0].retrieve(d.bgr)) return WaitResult::Error;
        } else if (!d.capture[0].read(d.bgr)) {
            return WaitResult::Error;
        }
        if (d.bgr.empty()) return WaitResult::Error;

        const TimestampNs now = d.clock.now();
        TimestampNs captured = now;
        if (d.camera) {
            const auto driver = static_cast<TimestampNs>(d.capture[0].get(cv::CAP_PROP_POS_MSEC) * 1e6);
            if (driver > now - kMaxAgeNs && driver <= now) captured = driver;
        }

        const cv::Size size(d.config.width, d.config.height);
        const bool fits = d.bgr.size() == size;
        if (!fits) cv::resize(d.bgr, d.scaled, size, 0, 0, cv::INTER_AREA);
        cv::cvtColor(fits ? d.bgr : d.scaled, d.i420, cv::COLOR_BGR2YUV_I420);

        out = DeviceBuffer{};
        out.data = d.i420.data;
        out.bytes = d.i420.total();
        out.stride = static_cast<std::size_t>(d.config.width);
        out.timestampNs = captured;
        out.sequence = d.sequence++;
        return WaitResult::Frame;
    } catch (const cv::Exception& e) {
        LOG_WARN("camera", d.config.path << ": " << e.what());
        return WaitResult::Error;
    }
}

void OpenCvVideoDevice::close() { impl_->capture[0].release(); }

bool OpenCvVideoDevice::isOpen() const { return impl_->capture[0].isOpened(); }

}  // namespace gmsl
