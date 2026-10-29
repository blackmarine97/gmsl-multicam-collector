#include "capture/TestPattern.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace gmsl {

void renderTestPattern(std::uint8_t* i420, int width, int height, int channel, std::uint64_t sequence) {
    const auto w = static_cast<std::size_t>(width);
    const auto h = static_cast<std::size_t>(height);
    std::uint8_t* y = i420;
    std::uint8_t* u = y + w * h;
    std::uint8_t* v = u + w * h / 4;

    // Luma: horizontal bands scrolling down, phase shifted per channel.
    for (std::size_t row = 0; row < h; ++row) {
        const auto value = static_cast<std::uint8_t>(16 + ((row / 8 + sequence * 2 + static_cast<std::size_t>(channel) * 32) % 200));
        std::memset(y + row * w, value, w);
    }

    // Bright box moving horizontally; vertical position identifies the channel.
    const std::size_t box = std::max<std::size_t>(16, h / 12);
    if (box < w && box * 4 < h) {
        const std::size_t x0 = (sequence * 8) % (w - box);
        const std::size_t y0 = (static_cast<std::size_t>(channel) % 4) * (h / 4) + (h / 4 - box) / 2;
        for (std::size_t row = y0; row < y0 + box; ++row) std::memset(y + row * w + x0, 235, box);
    }

    // Chroma: flat per-channel tint.
    std::memset(u, 128 + (channel % 4) * 20 - 30, w * h / 4);
    std::memset(v, 128 - (channel % 4) * 20 + 30, w * h / 4);
}

}  // namespace gmsl
