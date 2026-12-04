#pragma once

#include <random>

#include "sensor/ISensorSource.hpp"

namespace gmsl {

/// Temperature in degC: slow bounded random walk + measurement noise.
class SimulatedTemperatureSensor final : public ISensorSource {
public:
    SimulatedTemperatureSensor(std::string id, double rateHz, std::uint64_t seed, double baseC = 25.0);
    std::shared_ptr<const SensorDescriptor> descriptor() const override { return descriptor_; }
    SensorSample read(TimestampNs now) override;

private:
    std::shared_ptr<const SensorDescriptor> descriptor_;
    std::mt19937_64 rng_;
    double baseC_;
    double drift_{0.0};
};

/// Relative humidity in %RH, clamped to [0, 100].
class SimulatedHumiditySensor final : public ISensorSource {
public:
    SimulatedHumiditySensor(std::string id, double rateHz, std::uint64_t seed, double basePct = 45.0);
    std::shared_ptr<const SensorDescriptor> descriptor() const override { return descriptor_; }
    SensorSample read(TimestampNs now) override;

private:
    std::shared_ptr<const SensorDescriptor> descriptor_;
    std::mt19937_64 rng_;
    double basePct_;
    double drift_{0.0};
};

/// 3-axis acceleration in m/s^2: gravity on z + engine-like vibration + noise.
class SimulatedAccelerometer final : public ISensorSource {
public:
    SimulatedAccelerometer(std::string id, double rateHz, std::uint64_t seed);
    std::shared_ptr<const SensorDescriptor> descriptor() const override { return descriptor_; }
    SensorSample read(TimestampNs now) override;

    static constexpr double kGravity = 9.80665;

private:
    std::shared_ptr<const SensorDescriptor> descriptor_;
    std::mt19937_64 rng_;
};

}  // namespace gmsl
