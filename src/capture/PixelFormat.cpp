#include "capture/PixelFormat.hpp"

#include <cstring>
#include <stdexcept>

namespace gmsl {
namespace {

/// Packed 4:2:2. yOffset/uOffset/vOffset are positions inside each 4-byte group.
void packed422ToI420(const std::uint8_t* src, std::size_t stride, std::size_t w, std::size_t h, std::size_t yOffset,
                     std::size_t uOffset, std::size_t vOffset, std::uint8_t* dst) {
    std::uint8_t* y = dst;
    std::uint8_t* u = y + w * h;
    std::uint8_t* v = u + w * h / 4;
    for (std::size_t row = 0; row < h; ++row) {
        const std::uint8_t* line = src + row * stride;
        for (std::size_t col = 0; col < w; ++col) y[row * w + col] = line[col * 2 + yOffset];
    }
    for (std::size_t row = 0; row + 1 < h; row += 2) {
        const std::uint8_t* a = src + row * stride;
        const std::uint8_t* b = a + stride;
        for (std::size_t col = 0; col < w / 2; ++col) {
            *u++ = static_cast<std::uint8_t>((a[col * 4 + uOffset] + b[col * 4 + uOffset] + 1) / 2);
            *v++ = static_cast<std::uint8_t>((a[col * 4 + vOffset] + b[col * 4 + vOffset] + 1) / 2);
        }
    }
}

void nv12ToI420(const std::uint8_t* src, std::size_t stride, std::size_t w, std::size_t h, std::uint8_t* dst) {
    std::uint8_t* y = dst;
    std::uint8_t* u = y + w * h;
    std::uint8_t* v = u + w * h / 4;
    for (std::size_t row = 0; row < h; ++row) std::memcpy(y + row * w, src + row * stride, w);
    const std::uint8_t* uv = src + h * stride;
    for (std::size_t row = 0; row < h / 2; ++row) {
        const std::uint8_t* line = uv + row * stride;
        for (std::size_t col = 0; col < w / 2; ++col) {
            *u++ = line[col * 2];
            *v++ = line[col * 2 + 1];
        }
    }
}

}  // namespace

const char* toString(PixelFormat format) {
    switch (format) {
        case PixelFormat::Uyvy: return "uyvy";
        case PixelFormat::Yuyv: return "yuyv";
        case PixelFormat::Nv12: return "nv12";
        case PixelFormat::I420: return "i420";
    }
    return "unknown";
}

PixelFormat parsePixelFormat(const std::string& text) {
    if (text == "uyvy") return PixelFormat::Uyvy;
    if (text == "yuyv") return PixelFormat::Yuyv;
    if (text == "nv12") return PixelFormat::Nv12;
    throw std::invalid_argument("pixel format must be uyvy, yuyv or nv12, got '" + text + "'");
}

std::size_t requiredBytes(PixelFormat format, int height, std::size_t stride) {
    const auto h = static_cast<std::size_t>(height);
    return format == PixelFormat::Nv12 || format == PixelFormat::I420 ? stride * h + stride * h / 2 : stride * h;
}

void convertToI420(PixelFormat format, const std::uint8_t* src, std::size_t stride, int width, int height, std::uint8_t* dst) {
    const auto w = static_cast<std::size_t>(width);
    const auto h = static_cast<std::size_t>(height);
    switch (format) {
        case PixelFormat::Uyvy: packed422ToI420(src, stride, w, h, 1, 0, 2, dst); break;
        case PixelFormat::Yuyv: packed422ToI420(src, stride, w, h, 0, 1, 3, dst); break;
        case PixelFormat::Nv12: nv12ToI420(src, stride, w, h, dst); break;
        case PixelFormat::I420: std::memcpy(dst, src, w * h * 3 / 2); break;
    }
}

}  // namespace gmsl
