#pragma once

#include <string>

namespace gmsl {

/// "2026-10-16T09:15:02.123Z" (wall clock, for logs and status reports).
std::string utcIso8601Now();

/// "20261016T091502" (wall clock, safe for file names).
std::string compactUtcTimestamp();

}  // namespace gmsl
