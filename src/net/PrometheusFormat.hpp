#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace gmsl {

/// Converts a DeviceStatus document into the Prometheus text exposition format.
/// Pure function: the status document stays the single source of truth, so HTTP
/// reports and metrics cannot disagree.
std::string renderPrometheus(const nlohmann::json& status);

}  // namespace gmsl
