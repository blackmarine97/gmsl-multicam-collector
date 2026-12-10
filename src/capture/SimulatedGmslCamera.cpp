#include "capture/SimulatedGmslCamera.hpp"

#include <algorithm>
#include <stdexcept>

#include "capture/CaptureErrors.hpp"
#include "capture/TestPattern.hpp"
#include "core/Logger.hpp"

namespace gmsl {

SimulatedGmslCamera::SimulatedGmslCamera(CameraSimConfig config, const IClock& clock, ITriggerSource* trigger,
                                         std::shared_ptr<FrameBufferPool> pool)
    : config_(config), clock_(clock), trigger_(trigger), pool_(std::move(pool)), rng_(config.seed), fps_(config.fps) {
    if (config_.mode == SyncMode::Fsync && trigger_ == nullptr)
        throw std::invalid_argument("Fsync mode requires a trigger source");
    if (config_.width <= 0 || config_.height <= 0 || config_.width % 2 || config_.height % 2)
        throw std::invalid_argument("I420 frames need positive, even dimensions");
    if (!pool_ || pool_->bufferSize() < VideoFrame::i420Size(config_.width, config_.height))
        throw std::invalid_argument("frame pool buffers too small for configured resolution");
    if (config_.latencyMaxNs < config_.latencyMinNs) throw std::invalid_argument("latencyMax < latencyMin");
}

SimulatedGmslCamera::~SimulatedGmslCamera() { stop(); }

void SimulatedGmslCamera::start(IFrameSink& sink) {
    if (running_.exchange(true)) return;
    sink_ = &sink;
    thread_ = std::thread(&SimulatedGmslCamera::run, this);
}

void SimulatedGmslCamera::stop() {
    running_.store(false);
    // In Fsync mode the thread is unblocked by the trigger source being stopped first.
    if (thread_.joinable()) thread_.join();
}

void SimulatedGmslCamera::setFrameRate(double fps) {
    if (fps <= 0.0) throw std::invalid_argument("fps must be positive");
    fps_.store(fps);
}

CameraStats SimulatedGmslCamera::stats() const {
    return {delivered_.load(), lost_.load(), missed_.load(), lastDelivery_.load()};
}

void SimulatedGmslCamera::injectLinkFailure(TimestampNs duration) {
    linkRestorableAt_.store(clock_.now() + duration);
    linkDown_.store(true);
    LOG_WARN("camera", "ch" << config_.channel << " link failure injected for " << nsToMs(duration) << " ms");
}

bool SimulatedGmslCamera::reconnect() {
    if (!linkDown_.load()) return true;
    if (clock_.now() < linkRestorableAt_.load()) return false;
    linkDown_.store(false);
    return true;
}

TimestampNs SimulatedGmslCamera::sampleJitter() {
    if (config_.jitterStdNs <= 0) return 0;
    std::normal_distribution<double> dist(0.0, static_cast<double>(config_.jitterStdNs));
    // Truncate at 4 sigma: a sensor's exposure start cannot drift arbitrarily from FSYNC.
    const double limit = 4.0 * static_cast<double>(config_.jitterStdNs);
    return static_cast<TimestampNs>(std::clamp(dist(rng_), -limit, limit));
}

std::optional<TimestampNs> SimulatedGmslCamera::nextExposureTime(std::uint64_t& lastTriggerIndex,
                                                                 TimestampNs& freeRunNext) {
    if (config_.mode == SyncMode::Fsync) {
        auto event = trigger_->waitNext(lastTriggerIndex);
        if (!event) return std::nullopt;
        if (lastTriggerIndex != 0 && event->index > lastTriggerIndex + 1)
            missed_.fetch_add(event->index - lastTriggerIndex - 1);
        lastTriggerIndex = event->index;
        return event->timestampNs;
    }

    // Free-run: own oscillator, slightly off nominal.
    const double period = static_cast<double>(kNsPerSec) / fps_.load() * (1.0 + config_.freeRunPpm * 1e-6);
    clock_.sleepUntil(freeRunNext);
    if (!running_.load()) return std::nullopt;
    const TimestampNs exposure = freeRunNext;
    freeRunNext += static_cast<TimestampNs>(period);
    return exposure;
}

void SimulatedGmslCamera::run() {
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::uniform_int_distribution<TimestampNs> latency(config_.latencyMinNs, config_.latencyMaxNs);
    std::uniform_int_distribution<TimestampNs> phase(0, static_cast<TimestampNs>(kNsPerSec / config_.fps));

    std::uint64_t lastTrigger = 0;
    std::uint64_t sequence = 0;
    TimestampNs freeRunNext = clock_.now() + phase(rng_);  // free-running sensors power up at random phase

    LOG_DEBUG("camera", "ch" << config_.channel << " started ("
                             << (config_.mode == SyncMode::Fsync ? "fsync" : "free-run") << ")");

    while (running_.load()) {
        const auto exposure = nextExposureTime(lastTrigger, freeRunNext);
        if (!exposure) break;

        const TimestampNs captureTs = *exposure + config_.sensorOffsetNs + sampleJitter();
        const std::uint64_t seq = sequence++;

        if (linkDown_.load() || (config_.dropProbability > 0.0 && unit(rng_) < config_.dropProbability)) {
            lost_.fetch_add(1);
            continue;
        }

        try {
            VideoFrame frame;
            frame.channel = config_.channel;
            frame.sequence = seq;
            frame.captureTsNs = captureTs;
            frame.width = config_.width;
            frame.height = config_.height;
            frame.buffer = pool_->acquire();
            renderTestPattern(frame.buffer->data(), frame.width, frame.height, frame.channel, seq);

            // Transport latency differs per frame and per link, so frames reach the
            // host out of capture order across channels -> asynchronous arrival.
            clock_.sleepUntil(captureTs + latency(rng_));
            if (!running_.load()) break;
            frame.arrivalTsNs = clock_.now();

            lastDelivery_.store(frame.arrivalTsNs);
            sink_->onFrame(std::move(frame));
            delivered_.fetch_add(1);
        } catch (const std::exception& e) {
            lost_.fetch_add(1);
            reportCaptureError(config_.channel, e, captureErrors_);
        }
    }
    LOG_DEBUG("camera", "ch" << config_.channel << " stopped");
}

}  // namespace gmsl
