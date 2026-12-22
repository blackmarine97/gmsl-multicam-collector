#include "sensor/SimulatedSensors.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace gmsl {

const char* toString(SensorKind kind) {
    switch (kind) {
        case SensorKind::Temperature: return "temperature";
        case SensorKind::Humidity: return "humidity";
        case SensorKind::Acceleration: return "acceleration";
    }
    return "unknown";
}

namespace {
constexpr double kPi = 3.14159265358979323846;
}  // namespace

SimulatedSensorSource::SimulatedSensorSource(SensorDescriptor descriptor, std::uint64_t seed)
    : rng_(static_cast<std::mt19937::result_type>(seed)) {
    if (descriptor.rateHz <= 0.0) throw std::invalid_argument("sensor rate must be positive: " + descriptor.id);
    descriptor_ = std::make_shared<const SensorDescriptor>(std::move(descriptor));
}

double SimulatedSensorSource::noise(double stddev) { return std::normal_distribution<double>(0.0, stddev)(rng_); }

SimulatedTemperatureSensor::SimulatedTemperatureSensor(std::string id, double rateHz, std::uint64_t seed, double baseC)
    : SimulatedSensorSource({std::move(id), SensorKind::Temperature, "degC", {"value"}, rateHz}, seed), baseC_(baseC) {}

std::vector<double> SimulatedTemperatureSensor::measure(TimestampNs) {
    drift_ = std::clamp(drift_ + noise(0.02), -5.0, 5.0);
    return {baseC_ + drift_ + noise(0.05)};
}

SimulatedHumiditySensor::SimulatedHumiditySensor(std::string id, double rateHz, std::uint64_t seed, double basePct)
    : SimulatedSensorSource({std::move(id), SensorKind::Humidity, "%RH", {"value"}, rateHz}, seed), basePct_(basePct) {}

std::vector<double> SimulatedHumiditySensor::measure(TimestampNs) {
    drift_ = std::clamp(drift_ + noise(0.1), -15.0, 15.0);
    return {std::clamp(basePct_ + drift_ + noise(0.3), 0.0, 100.0)};
}

SimulatedAccelerometer::SimulatedAccelerometer(std::string id, double rateHz, std::uint64_t seed)
    : SimulatedSensorSource({std::move(id), SensorKind::Acceleration, "m/s^2", {"x", "y", "z"}, rateHz}, seed) {}

std::vector<double> SimulatedAccelerometer::measure(TimestampNs now) {
    const double t = static_cast<double>(now) / static_cast<double>(kNsPerSec);
    const double vibration = 0.15 * std::sin(2.0 * kPi * 30.0 * t);  // ~30 Hz engine vibration
    return {0.05 * std::sin(2.0 * kPi * 0.2 * t) + noise(0.02), vibration * 0.5 + noise(0.02),
            kGravity + vibration + noise(0.02)};
}

}  // namespace gmsl
