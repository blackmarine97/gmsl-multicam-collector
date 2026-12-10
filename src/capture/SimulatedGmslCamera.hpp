#pragma once

#include <atomic>
#include <memory>
#include <random>
#include <thread>

#include "capture/FsyncTriggerGenerator.hpp"
#include "capture/IVideoSource.hpp"
#include "core/Clock.hpp"
#include "core/FrameBufferPool.hpp"

namespace gmsl {

enum class SyncMode {
    Fsync,    // all sensors exposed by a shared trigger (production mode)
    FreeRun,  // each sensor runs on its own oscillator (shown for comparison)
};

/// Physical-ish model of one GMSL camera link. Defaults are in the range seen on
/// real 2MP automotive modules (e.g. AR0233/IMX390 + MAX9295 -> MAX96712).
struct CameraSimConfig {
    int channel{0};
    int width{1920};
    int height{1080};
    double fps{30.0};
    SyncMode mode{SyncMode::Fsync};

    TimestampNs sensorOffsetNs{0};              // fixed per-sensor trigger-to-exposure delay
    TimestampNs jitterStdNs{150 * kNsPerUs};    // random per-frame exposure start jitter
    TimestampNs latencyMinNs{3 * kNsPerMs};     // serializer->deserializer->CSI->host
    TimestampNs latencyMaxNs{15 * kNsPerMs};
    double dropProbability{0.0};                // frame lost on the link
    double freeRunPpm{0.0};                     // oscillator error in FreeRun mode
    std::uint64_t seed{1};
};

class SimulatedGmslCamera final : public IVideoSource, public ILinkFaultInjector {
public:
    /// `trigger` is required in Fsync mode and ignored in FreeRun mode.
    SimulatedGmslCamera(CameraSimConfig config, const IClock& clock, ITriggerSource* trigger,
                        std::shared_ptr<FrameBufferPool> pool);
    ~SimulatedGmslCamera() override;

    int channel() const override { return config_.channel; }
    void start(IFrameSink& sink) override;
    void stop() override;
    void setFrameRate(double fps) override;
    bool reconnect() override;
    CameraStats stats() const override;
    void injectLinkFailure(TimestampNs duration) override;

private:
    void run();
    std::optional<TimestampNs> nextExposureTime(std::uint64_t& lastTriggerIndex, TimestampNs& freeRunNext);
    TimestampNs sampleJitter();

    const CameraSimConfig config_;
    const IClock& clock_;
    ITriggerSource* trigger_;
    std::shared_ptr<FrameBufferPool> pool_;
    IFrameSink* sink_{nullptr};

    std::mt19937_64 rng_;
    std::atomic<double> fps_;
    std::atomic<bool> running_{false};
    std::thread thread_;

    std::atomic<std::uint64_t> delivered_{0};
    std::atomic<std::uint64_t> lost_{0};
    std::atomic<std::uint64_t> missed_{0};
    std::uint64_t captureErrors_{0};  // capture thread only
    std::atomic<TimestampNs> lastDelivery_{0};
    std::atomic<bool> linkDown_{false};
    std::atomic<TimestampNs> linkRestorableAt_{0};
};

}  // namespace gmsl
