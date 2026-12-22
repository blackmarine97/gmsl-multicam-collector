#pragma once

#include <random>

#include "sensor/ISensorSource.hpp"

namespace gmsl {

/// Sensor whose values come from a std::mt19937 seeded by the caller, so a run can be repeated.
/// Holds what every simulated sensor needs; a subclass only says what it measures.
class SimulatedSensorSource : public ISensorSource {
public:
    std::shared_ptr<const SensorDescriptor> descriptor() const final { return descriptor_; }
    SensorSample read(TimestampNs now) final { return {descriptor_, now, measure(now)}; }

protected:
    /// Throws std::invalid_argument when the rate is not positive.
    SimulatedSensorSource(SensorDescriptor descriptor, std::uint64_t seed);

    /// One value per descriptor field.
    virtual std::vector<double> measure(TimestampNs now) = 0;
    /// Normally distributed noise around 0.
    double noise(double stddev);

private:
    std::shared_ptr<const SensorDescriptor> descriptor_;
    std::mt19937 rng_;
};

/// Temperature in degC: slow bounded random walk + measurement noise.
class SimulatedTemperatureSensor final : public SimulatedSensorSource {
public:
    SimulatedTemperatureSensor(std::string id, double rateHz, std::uint64_t seed, double baseC = 25.0);

private:
    std::vector<double> measure(TimestampNs now) override;
    double baseC_;
    double drift_{0.0};
};

/// Relative humidity in %RH, clamped to [0, 100].
class SimulatedHumiditySensor final : public SimulatedSensorSource {
public:
    SimulatedHumiditySensor(std::string id, double rateHz, std::uint64_t seed, double basePct = 45.0);

private:
    std::vector<double> measure(TimestampNs now) override;
    double basePct_;
    double drift_{0.0};
};

/// 3-axis acceleration in m/s^2: gravity on z + engine-like vibration + noise.
class SimulatedAccelerometer final : public SimulatedSensorSource {
public:
    SimulatedAccelerometer(std::string id, double rateHz, std::uint64_t seed);
    static constexpr double kGravity = 9.80665;

private:
    std::vector<double> measure(TimestampNs now) override;
};

}  // namespace gmsl
