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
std::shared_ptr<const SensorDescriptor> makeDescriptor(std::string id, SensorKind kind, std::string unit,
                                                       std::vector<std::string> fields, double rateHz) {
    if (rateHz <= 0.0) throw std::invalid_argument("sensor rate must be positive: " + id);
    return std::make_shared<const SensorDescriptor>(
        SensorDescriptor{std::move(id), kind, std::move(unit), std::move(fields), rateHz});
}
}  // namespace

SimulatedTemperatureSensor::SimulatedTemperatureSensor(std::string id, double rateHz, std::uint64_t seed, double baseC)
    : descriptor_(makeDescriptor(std::move(id), SensorKind::Temperature, "degC", {"value"}, rateHz)),
      rng_(seed),
      baseC_(baseC) {}

SensorSample SimulatedTemperatureSensor::read(TimestampNs now) {
    std::normal_distribution<double> step(0.0, 0.02);
    std::normal_distribution<double> noise(0.0, 0.05);
    drift_ = std::clamp(drift_ + step(rng_), -5.0, 5.0);
    return {descriptor_, now, {baseC_ + drift_ + noise(rng_)}};
}

SimulatedHumiditySensor::SimulatedHumiditySensor(std::string id, double rateHz, std::uint64_t seed, double basePct)
    : descriptor_(makeDescriptor(std::move(id), SensorKind::Humidity, "%RH", {"value"}, rateHz)),
      rng_(seed),
      basePct_(basePct) {}

SensorSample SimulatedHumiditySensor::read(TimestampNs now) {
    std::normal_distribution<double> step(0.0, 0.1);
    std::normal_distribution<double> noise(0.0, 0.3);
    drift_ = std::clamp(drift_ + step(rng_), -15.0, 15.0);
    return {descriptor_, now, {std::clamp(basePct_ + drift_ + noise(rng_), 0.0, 100.0)}};
}

SimulatedAccelerometer::SimulatedAccelerometer(std::string id, double rateHz, std::uint64_t seed)
    : descriptor_(makeDescriptor(std::move(id), SensorKind::Acceleration, "m/s^2", {"x", "y", "z"}, rateHz)),
      rng_(seed) {}

SensorSample SimulatedAccelerometer::read(TimestampNs now) {
    std::normal_distribution<double> noise(0.0, 0.02);
    const double t = static_cast<double>(now) / static_cast<double>(kNsPerSec);
    const double vibration = 0.15 * std::sin(2.0 * kPi * 30.0 * t);  // ~30 Hz engine vibration
    return {descriptor_,
            now,
            {0.05 * std::sin(2.0 * kPi * 0.2 * t) + noise(rng_), vibration * 0.5 + noise(rng_),
             kGravity + vibration + noise(rng_)}};
}

}  // namespace gmsl
