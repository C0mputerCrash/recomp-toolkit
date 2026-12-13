#pragma once

#include "texture_upload.h"
#include <array>

namespace d3d9_gl {

struct DxtDecode {
    size_t source_bytes = 0, rgba_bytes = 0;
};

inline bool describe_dxt_decode(uint32_t format, uint32_t width, uint32_t height,
                                size_t pitch, DxtDecode &out) {
    out = {};
    TextureUpload upload;
    if (!describe_texture(format, width, height, pitch, upload) || !upload.compressed ||
        width > std::numeric_limits<size_t>::max() / 4 ||
        height > std::numeric_limits<size_t>::max() / (size_t(width) * 4))
        return false;
    out = {upload.source_bytes, size_t(width) * height * 4};
    return true;
}

namespace detail {
using Rgba = std::array<uint8_t, 4>;

inline uint16_t le16(const uint8_t *p) {
    return uint16_t(p[0]) | uint16_t(p[1]) << 8;
}

inline Rgba rgb565(uint16_t v) {
    const unsigned r = v >> 11, g = (v >> 5) & 63, b = v & 31;
    return {uint8_t((r << 3) | (r >> 2)), uint8_t((g << 2) | (g >> 4)),
            uint8_t((b << 3) | (b >> 2)), 255};
}

inline void color_table(const uint8_t *block, bool bc1, Rgba (&colors)[4]) {
    const uint16_t c0 = le16(block), c1 = le16(block + 2);
    colors[0] = rgb565(c0);
    colors[1] = rgb565(c1);
    colors[2][3] = colors[3][3] = 255;
    if (!bc1 || c0 > c1) {
        for (unsigned c = 0; c < 3; ++c) {
            colors[2][c] = uint8_t((2 * colors[0][c] + colors[1][c]) / 3);
            colors[3][c] = uint8_t((colors[0][c] + 2 * colors[1][c]) / 3);
        }
    } else {
        for (unsigned c = 0; c < 3; ++c)
            colors[2][c] = uint8_t((colors[0][c] + colors[1][c]) / 2);
        colors[3] = {0, 0, 0, 0};
    }
}

inline void alpha_table(const uint8_t *block, uint8_t (&alpha)[8]) {
    alpha[0] = block[0];
    alpha[1] = block[1];
    if (alpha[0] > alpha[1]) {
        for (unsigned i = 1; i <= 6; ++i)
            alpha[i + 1] = uint8_t(((7 - i) * alpha[0] + i * alpha[1]) / 7);
    } else {
        for (unsigned i = 1; i <= 4; ++i)
            alpha[i + 1] = uint8_t(((5 - i) * alpha[0] + i * alpha[1]) / 5);
        alpha[6] = 0;
        alpha[7] = 255;
    }
}
} // namespace detail

// Decode one mip into tightly packed RGBA8, in source row order. Source and
// destination must not overlap. Caller owns the allocation/budget decision.
inline bool decode_dxt_rgba(uint32_t format, uint32_t width, uint32_t height,
                            size_t pitch, const void *source, size_t source_size,
                            void *rgba, size_t rgba_size) {
    DxtDecode plan;
    if (!describe_dxt_decode(format, width, height, pitch, plan) ||
        !source || !rgba || source_size < plan.source_bytes || rgba_size < plan.rgba_bytes)
        return false;
    const bool bc1 = format == 0x31545844, bc2 = format == 0x33545844;
    const size_t block_bytes = bc1 ? 8 : 16;
    const auto *src = static_cast<const uint8_t *>(source);
    auto *dst = static_cast<uint8_t *>(rgba);
    for (size_t by = 0; by < height; by += 4) {
        for (size_t bx = 0; bx < width; bx += 4) {
            const uint8_t *block = src + (by / 4) * pitch + (bx / 4) * block_bytes;
            const uint8_t *color = block + (bc1 ? 0 : 8);
            detail::Rgba colors[4]{};
            detail::color_table(color, bc1, colors);
            uint8_t alpha[8]{};
            uint64_t alpha_bits = 0;
            if (!bc1 && !bc2) {
                detail::alpha_table(block, alpha);
                for (unsigned i = 0; i < 6; ++i)
                    alpha_bits |= uint64_t(block[i + 2]) << (8 * i);
            }
            for (unsigned y = 0; y < 4 && by + y < height; ++y) {
                for (unsigned x = 0; x < 4 && bx + x < width; ++x) {
                    const unsigned i = y * 4 + x;
                    auto pixel = colors[(color[4 + y] >> (2 * x)) & 3];
                    if (bc2)
                        pixel[3] = uint8_t(((block[i / 2] >> (4 * (i % 2))) & 15) * 17);
                    else if (!bc1)
                        pixel[3] = alpha[(alpha_bits >> (3 * i)) & 7];
                    memcpy(dst + ((by + y) * width + bx + x) * 4, pixel.data(), 4);
                }
            }
        }
    }
    return true;
}

} // namespace d3d9_gl
