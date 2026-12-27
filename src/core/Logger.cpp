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

constexpr std::size_t kMaxMessageBytes = 4096;

/// One message is one line. Some quote what a client sent, and a line break in there would
/// let it write lines that look like ours; an escape sequence could change the terminal.
std::string oneLine(std::string_view message) {
    std::string line;
    line.reserve(message.size());
    for (const char c : message.substr(0, kMaxMessageBytes)) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '\n') {
            line += "\\n";
        } else if ((byte < 0x20 && c != '\t') || byte == 0x7F) {
            char hex[5];
            std::snprintf(hex, sizeof(hex), "\\x%02X", static_cast<unsigned>(byte));
            line += hex;
        } else {
            line += c;
        }
    }
    if (message.size() > kMaxMessageBytes) line += "...";
    return line;
}
}  // namespace

void Logger::setLevel(LogLevel level) { g_level.store(level); }
LogLevel Logger::level() { return g_level.load(); }

void Logger::write(LogLevel level, std::string_view tag, const std::string& message) {
    const std::string ts = utcIso8601Now();
    const std::string line = oneLine(message);
    std::lock_guard lock(g_writeMutex);
    std::fprintf(stderr, "%s [%s] [%.*s] %s\n", ts.c_str(), levelName(level), static_cast<int>(tag.size()),
                 tag.data(), line.c_str());
}

std::optional<LogLevel> Logger::parseLevel(std::string_view text) {
    if (text == "debug") return LogLevel::Debug;
    if (text == "info") return LogLevel::Info;
    if (text == "warn") return LogLevel::Warn;
    if (text == "error") return LogLevel::Error;
    return std::nullopt;
}

}  // namespace gmsl
