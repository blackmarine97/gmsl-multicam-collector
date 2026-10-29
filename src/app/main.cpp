#include <atomic>
#include <csignal>
#include <iostream>

#include "app/Application.hpp"
#include "app/CommandLine.hpp"
#include "core/Logger.hpp"

namespace {
std::atomic<bool> g_stop{false};
extern "C" void onSignal(int) { g_stop.store(true); }  // only async-signal-safe work here
}  // namespace

int main(int argc, char** argv) {
    const auto parsed = gmsl::parseCommandLine(std::vector<std::string>(argv + 1, argv + argc));
    if (!parsed.config) {
        (parsed.exitCode ? std::cerr : std::cout) << parsed.message;
        return parsed.exitCode;
    }
    const gmsl::AppConfig& config = *parsed.config;
    if (parsed.printConfig) {
        std::cout << config.toJson().dump(2) << '\n';
        return 0;
    }
    if (auto level = gmsl::Logger::parseLevel(config.logLevel)) gmsl::Logger::setLevel(*level);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    try {
        gmsl::Application app(config);
        return app.run(g_stop);
    } catch (const std::exception& e) {
        LOG_ERROR("main", "fatal: " << e.what());
        return 1;
    }
}
