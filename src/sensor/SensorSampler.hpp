#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/Clock.hpp"
#include "sensor/ISensorSource.hpp"

namespace gmsl {

/// Producer for all sensors: one scheduler thread polls each sensor at its own
/// rate (earliest-deadline-first) and fans samples out to sinks. One thread for
/// N slow sensors is cheaper than N threads and keeps timestamps on one clock.
class SensorSampler {
public:
    explicit SensorSampler(const IClock& clock);
    ~SensorSampler();

    void addSensor(std::unique_ptr<ISensorSource> sensor);  // before start()
    void addSink(ISensorSampleSink& sink);             // before start()
    void start();
    void stop();

    std::uint64_t samplesTaken() const { return samples_.load(); }
    std::vector<std::shared_ptr<const SensorDescriptor>> descriptors() const;

private:
    void run();

    const IClock& clock_;
    std::vector<std::unique_ptr<ISensorSource>> sensors_;
    std::vector<ISensorSampleSink*> sinks_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool running_{false};
    std::thread thread_;
    std::atomic<std::uint64_t> samples_{0};
};

}  // namespace gmsl
