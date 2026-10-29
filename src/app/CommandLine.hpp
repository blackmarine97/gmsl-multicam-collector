#pragma once

#include <optional>
#include <string>
#include <vector>

#include "app/AppConfig.hpp"

namespace gmsl {

struct CommandLineResult {
    std::optional<AppConfig> config;  // empty -> exit with exitCode
    int exitCode{0};
    std::string message;              // usage or error text
    bool printConfig{false};
};

/// --config file is applied first, then individual flags override it.
CommandLineResult parseCommandLine(const std::vector<std::string>& args);

std::string usage();

}  // namespace gmsl
