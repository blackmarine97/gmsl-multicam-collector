#include "sensor/CsvSensorSource.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace gmsl {
namespace {
std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> cells;
    std::stringstream ss(line);
    std::string cell;
    while (std::getline(ss, cell, ',')) {
        cell.erase(0, cell.find_first_not_of(" \t\r"));
        cell.erase(cell.find_last_not_of(" \t\r") + 1);
        cells.push_back(cell);
    }
    return cells;
}

std::vector<std::string> expectedFields(SensorKind kind) {
    return kind == SensorKind::Acceleration ? std::vector<std::string>{"x", "y", "z"} : std::vector<std::string>{"value"};
}

const char* unitOf(SensorKind kind) {
    switch (kind) {
        case SensorKind::Temperature: return "degC";
        case SensorKind::Humidity: return "%RH";
        case SensorKind::Acceleration: return "m/s^2";
    }
    return "";
}

double parseNumber(const std::string& text, const std::string& where) {
    std::size_t used = 0;
    double value = 0;
    try {
        value = std::stod(text, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    if (used == 0 || used != text.size() || !std::isfinite(value))
        throw std::invalid_argument(where + ": '" + text + "' is not a number");
    return value;
}
}  // namespace

CsvSensorSource::CsvSensorSource(std::string id, SensorKind kind, const std::filesystem::path& file, double rateHz,
                                 bool loop)
    : loop_(loop) {
    if (rateHz <= 0) throw std::invalid_argument("sensor rate must be positive: " + id);
    const auto fields = expectedFields(kind);
    std::ifstream in(file);
    if (!in) throw std::invalid_argument("cannot open sensor file " + file.string());

    std::string line;
    std::vector<std::string> header;
    int lineNo = 0;
    while (header.empty() && std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line[0] != '#') header = split(line);
    }
    std::vector<std::string> wanted{"time_s"};
    wanted.insert(wanted.end(), fields.begin(), fields.end());
    if (header != wanted) {
        std::string expected;
        for (const auto& w : wanted) expected += (expected.empty() ? "" : ",") + w;
        throw std::invalid_argument(file.string() + ": header must be '" + expected + "' for " + toString(kind));
    }

    double firstTime = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (line.find_first_not_of(" \t\r") == std::string::npos || line[0] == '#') continue;
        const std::string where = file.string() + ":" + std::to_string(lineNo);
        const auto cells = split(line);
        if (cells.size() != wanted.size())
            throw std::invalid_argument(where + ": expected " + std::to_string(wanted.size()) + " columns");
        const double t = parseNumber(cells[0], where);
        if (times_.empty()) firstTime = t;
        const auto rel = static_cast<TimestampNs>(std::llround((t - firstTime) * static_cast<double>(kNsPerSec)));
        if (!times_.empty() && rel <= times_.back()) throw std::invalid_argument(where + ": time_s must increase");
        std::vector<double> row;
        for (std::size_t k = 1; k < cells.size(); ++k) row.push_back(parseNumber(cells[k], where));
        times_.push_back(rel);
        values_.push_back(std::move(row));
    }
    if (times_.empty()) throw std::invalid_argument(file.string() + ": no data rows");

    TimestampNs step = kNsPerSec;
    if (times_.size() > 1) {
        std::vector<TimestampNs> gaps;
        for (std::size_t k = 1; k < times_.size(); ++k) gaps.push_back(times_[k] - times_[k - 1]);
        std::nth_element(gaps.begin(), gaps.begin() + static_cast<std::ptrdiff_t>(gaps.size() / 2), gaps.end());
        step = gaps[gaps.size() / 2];
    }
    period_ = times_.back() + step;
    descriptor_ = std::make_shared<const SensorDescriptor>(
        SensorDescriptor{std::move(id), kind, unitOf(kind), fields, rateHz});
}

SensorSample CsvSensorSource::read(TimestampNs now) {
    if (startNs_ < 0) startNs_ = now;
    TimestampNs elapsed = now - startNs_;
    if (loop_) elapsed %= period_;
    // Last row at or before `elapsed` (the first row when elapsed < 0 cannot happen).
    const auto it = std::upper_bound(times_.begin(), times_.end(), elapsed);
    const auto row = static_cast<std::size_t>(std::max<std::ptrdiff_t>(0, (it - times_.begin()) - 1));
    return {descriptor_, now, values_[row]};
}

}  // namespace gmsl
