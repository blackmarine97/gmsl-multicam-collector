#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "sensor/ISensorSource.hpp"

namespace gmsl {

/// Replays recorded sensor data from a CSV file.
///
///   time_s,value            temperature / humidity
///   12.000,24.31
///   time_s,x,y,z            acceleration
///   12.000,0.02,-0.01,9.81
///
/// time_s is seconds on the recording's own clock; only differences matter. The
/// first read() is aligned with the first row, and every later read() returns the
/// last row whose time has been reached, so the file plays back at its recorded
/// speed whatever rate it is polled at. With `loop`, playback starts again after
/// the last row (one median row interval later); otherwise the last row repeats.
///
/// The whole file is read and checked in the constructor: a bad file fails at
/// startup with its line number, not in the middle of a recording.
class CsvSensorSource final : public ISensorSource {
public:
    CsvSensorSource(std::string id, SensorKind kind, const std::filesystem::path& file, double rateHz, bool loop = true);

    std::shared_ptr<const SensorDescriptor> descriptor() const override { return descriptor_; }
    SensorSample read(TimestampNs now) override;

    std::size_t rows() const { return times_.size(); }

private:
    std::shared_ptr<const SensorDescriptor> descriptor_;
    const bool loop_;
    std::vector<TimestampNs> times_;  // relative to the first row
    std::vector<std::vector<double>> values_;
    TimestampNs period_{0};           // one loop, including the step back to the first row
    TimestampNs startNs_{-1};
};

}  // namespace gmsl
