#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace gmsl::test {

/// Minimal Annex-B parser: lists NAL unit types (7=SPS, 8=PPS, 5=IDR slice,
/// 1=non-IDR slice, 6=SEI, 9=AUD). Enough to assert structural properties of
/// encoder output without needing a decoder.
std::vector<int> nalTypes(const std::vector<std::uint8_t>& annexB);
std::vector<std::uint8_t> readFile(const std::filesystem::path& path);

}  // namespace gmsl::test
