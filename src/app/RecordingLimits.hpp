#pragma once

namespace gmsl::limits {

// One place for ranges that both the startup configuration (AppConfig::validate)
// and remote commands (RecordingController) accept, so a value that works at
// startup is never refused as a command, and the other way round.

constexpr double kMinSegmentSec = 0.5;
constexpr double kMaxSegmentSec = 3600.0;

constexpr int kMinBitrateKbps = 100;
constexpr int kMaxBitrateKbps = 50'000;  // 50 Mbit/s: far above what a 2 MP channel needs

}  // namespace gmsl::limits
