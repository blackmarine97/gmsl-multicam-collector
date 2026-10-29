#include "core/Logger.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>

#include "core/TimeFormat.hpp"

namespace gmsl {
namespace {
std::atomic<LogLevel> g_level{LogLevel::Info};
std::mutex g_writeMutex;

const char* levelName(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO ";
        case LogLevel::Warn: return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "?????";
}
}  // namespace

void Logger::setLevel(LogLevel level) { g_level.store(level); }
LogLevel Logger::level() { return g_level.load(); }

void Logger::write(LogLevel level, std::string_view tag, const std::string& message) {
    const std::string ts = utcIso8601Now();
    std::lock_guard lock(g_writeMutex);
    std::fprintf(stderr, "%s [%s] [%.*s] %s\n", ts.c_str(), levelName(level), static_cast<int>(tag.size()),
                 tag.data(), message.c_str());
}

std::optional<LogLevel> Logger::parseLevel(std::string_view text) {
    if (text == "debug") return LogLevel::Debug;
    if (text == "info") return LogLevel::Info;
    if (text == "warn") return LogLevel::Warn;
    if (text == "error") return LogLevel::Error;
    return std::nullopt;
}

}  // namespace gmsl
