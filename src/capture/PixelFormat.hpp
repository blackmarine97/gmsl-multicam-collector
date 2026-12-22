#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace gmsl {

/// Formats GMSL capture drivers commonly deliver. Everything is converted to the
/// pipeline's I420. UYVY is the usual output of a GMSL sensor with an on-board ISP.
/// I420 (no padding between lines) comes from OpenCV, which converts by itself.
enum class PixelFormat { Uyvy, Yuyv, Nv12, I420 };

const char* toString(PixelFormat format);
/// Throws std::invalid_argument for an unknown name.
PixelFormat parsePixelFormat(const std::string& text);

/// Bytes the driver must deliver for one frame at the given line stride.
std::size_t requiredBytes(PixelFormat format, int height, std::size_t stride);

/// Converts one frame to I420 (width*height*3/2 bytes in `dst`). 4:2:2 chroma is
/// reduced to 4:2:0 by averaging vertically adjacent lines.
void convertToI420(PixelFormat format, const std::uint8_t* src, std::size_t stride, int width, int height, std::uint8_t* dst);

}  // namespace gmsl
