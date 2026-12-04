#include "sensor/SensorSampler.hpp"

#include <algorithm>
#include <chrono>

namespace gmsl {

SensorSampler::SensorSampler(const IClock& clock) : clock_(clock) {}

SensorSampler::~SensorSampler() { stop(); }

void SensorSampler::addSensor(std::unique_ptr<ISensorSource> sensor) { sensors_.push_back(std::move(sensor)); }

void SensorSampler::addSink(ISensorSampleSink& sink) { sinks_.push_back(&sink); }

std::vector<std::shared_ptr<const SensorDescriptor>> SensorSampler::descriptors() const {
    std::vector<std::shared_ptr<const SensorDescriptor>> out;
    for (const auto& s : sensors_) out.push_back(s->descriptor());
    return out;
}

void SensorSampler::start() {
    std::lock_guard lock(mutex_);
    if (running_ || sensors_.empty()) return;
    running_ = true;
    thread_ = std::thread(&SensorSampler::run, this);
}

void SensorSampler::stop() {
    {
        std::lock_guard lock(mutex_);
        running_ = false;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SensorSampler::run() {
    std::vector<TimestampNs> period(sensors_.size());
    std::vector<TimestampNs> due(sensors_.size(), clock_.now());
    for (std::size_t i = 0; i < sensors_.size(); ++i)
        period[i] = static_cast<TimestampNs>(static_cast<double>(kNsPerSec) / sensors_[i]->descriptor()->rateHz);

    std::unique_lock lock(mutex_);
    while (running_) {
        const auto next = static_cast<std::size_t>(std::min_element(due.begin(), due.end()) - due.begin());
        const TimestampNs wait = due[next] - clock_.now();
        if (wait > 0) {
            // Interruptible wait: stop() must not be delayed by a 1 Hz sensor.
            cv_.wait_for(lock, std::chrono::nanoseconds(wait), [&] { return !running_; });
            if (!running_) break;
            if (due[next] > clock_.now()) continue;
        }
        lock.unlock();
        const SensorSample sample = sensors_[next]->read(clock_.now());
        samples_.fetch_add(1);
        for (auto* sink : sinks_) sink->onSample(sample);
        due[next] += period[next];
        lock.lock();
    }
}

}  // namespace gmsl
