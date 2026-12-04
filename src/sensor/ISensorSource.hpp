#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/Clock.hpp"

namespace gmsl {

enum class SensorKind { Temperature, Humidity, Acceleration };

const char* toString(SensorKind kind);

struct SensorDescriptor {
    std::string id;
    SensorKind kind;
    std::string unit;
    std::vector<std::string> fields;  // e.g. {"value"} or {"x","y","z"}
    double rateHz;
};

struct SensorSample {
    std::shared_ptr<const SensorDescriptor> descriptor;
    TimestampNs timestampNs{0};  // same monotonic clock as video capture timestamps
    std::vector<double> values;
};

/// A pollable sensor. A real implementation would read I2C/SPI (e.g. SHT3x,
/// BMI088) — typically through the camera module's MCU over the GMSL back channel.
class ISensorSource {
public:
    virtual ~ISensorSource() = default;
    virtual std::shared_ptr<const SensorDescriptor> descriptor() const = 0;
    virtual SensorSample read(TimestampNs now) = 0;
};

class ISensorSampleSink {
public:
    virtual ~ISensorSampleSink() = default;
    virtual void onSample(const SensorSample& sample) = 0;
};

}  // namespace gmsl
