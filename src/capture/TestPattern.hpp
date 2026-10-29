#pragma once

#include <cstdint>

namespace gmsl {

/// Fills an I420 buffer with a cheap, channel-distinct moving pattern
/// (row gradient + moving box + per-channel tint). Cheap on purpose: per-row
/// memset keeps 2MP x 4ch x 30fps generation well under one core.
void renderTestPattern(std::uint8_t* i420, int width, int height, int channel, std::uint64_t sequence);

}  // namespace gmsl
