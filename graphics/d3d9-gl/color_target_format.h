#pragma once

#include <cstdint>

namespace d3d9_gl {

constexpr uint32_t null_render_target_format = 0x4c4c554eu; // FOURCC NULL

struct ColorTargetFormat {
    uint32_t internal = 0, external = 0, type = 0, bytes = 0;
    bool alpha = false;

    constexpr explicit operator bool() const {
        return internal != 0;
    }
};

// D3D9 float formats store R, G, B, A in increasing memory order.
constexpr ColorTargetFormat float_color_format(uint32_t format) {
    switch (format) {
    case 111: // R16F
        return {0x822d, 0x1903, 0x140b, 2, false};
    case 112: // G16R16F
        return {0x822f, 0x8227, 0x140b, 4, false};
    case 113: // A16B16G16R16F
        return {0x881a, 0x1908, 0x140b, 8, true};
    case 114: // R32F
        return {0x822e, 0x1903, 0x1406, 4, false};
    case 115: // G32R32F
        return {0x8230, 0x8227, 0x1406, 8, false};
    case 116: // A32B32G32R32F
        return {0x8814, 0x1908, 0x1406, 16, true};
    default:
        return {};
    }
}

constexpr ColorTargetFormat color_target_format(uint32_t format) {
    switch (format) {
    case 21: // A8R8G8B8
        return {0x8058, 0x1908, 0x1401, 4, true};
    case 22: // X8R8G8B8
        return {0x8051, 0x1908, 0x1401, 4, false};
    case 23: // R5G6B5
        return {0x8d62, 0x1907, 0x8363, 2, false};
    default:
        return float_color_format(format);
    }
}

struct TextureSwizzle {
    int32_t green = 0x1904, blue = 0x1905, alpha = 0x1906;
};

// D3D9 texld fills missing float components with one, unlike GL's zero G/B.
// https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/texld---ps-2-0
constexpr TextureSwizzle texture_sampling_swizzle(uint32_t format) {
    switch (format) {
    case 111:
    case 114:
        return {1, 1, 1};
    case 112:
    case 115:
        return {0x1904, 1, 1};
    case 22:
    case 23:
    case 33:
        return {0x1904, 0x1905, 1};
    case 50: // L8
        return {0x1903, 0x1903, 1};
    case 51: // A8L8
        return {0x1903, 0x1903, 0x1904};
    case 60: // V8U8
        return {0x1904, 1, 1};
    default:
        return {};
    }
}

} // namespace d3d9_gl
