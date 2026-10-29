#pragma once

#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace gmsl {

enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3 };

/// Minimal thread-safe logger writing to stderr. Kept deliberately small: the
/// pipeline must not depend on a logging framework to be testable.
class Logger {
public:
    static void setLevel(LogLevel level);
    static LogLevel level();
    static bool enabled(LogLevel level) { return static_cast<int>(level) >= static_cast<int>(Logger::level()); }
    static void write(LogLevel level, std::string_view tag, const std::string& message);
    static std::optional<LogLevel> parseLevel(std::string_view text);
};

}  // namespace gmsl

#define GMSL_LOG(lvl, tag, expr)                                    \
    do {                                                            \
        if (::gmsl::Logger::enabled(lvl)) {                         \
            std::ostringstream gmsl_log_os_;                        \
            gmsl_log_os_ << expr;                                   \
            ::gmsl::Logger::write(lvl, tag, gmsl_log_os_.str());    \
        }                                                           \
    } while (false)

#define LOG_DEBUG(tag, expr) GMSL_LOG(::gmsl::LogLevel::Debug, tag, expr)
#define LOG_INFO(tag, expr) GMSL_LOG(::gmsl::LogLevel::Info, tag, expr)
#define LOG_WARN(tag, expr) GMSL_LOG(::gmsl::LogLevel::Warn, tag, expr)
#define LOG_ERROR(tag, expr) GMSL_LOG(::gmsl::LogLevel::Error, tag, expr)
