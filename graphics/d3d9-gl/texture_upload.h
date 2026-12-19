#pragma once

#include "color_target_format.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace d3d9_gl {

struct TextureUpload {
    uint32_t internal_format = 0, external_format = 0, type = 0;
    bool compressed = false, opaque_alpha = false, alpha_only = false;
    size_t row_bytes = 0, rows = 0, tight_bytes = 0, source_bytes = 0;
};

// D3D9 format values and GL enums are kept independent of desktop D3D/GL headers.
inline bool describe_texture(uint32_t format, uint32_t width, uint32_t height, size_t pitch,
                             TextureUpload &out) {
    out = {};
    if (!width || !height || width > 0x7fffffffu || height > 0x7fffffffu)
        return false;
    TextureUpload plan;
    size_t unit = 0, columns = width;
    plan.rows = height;
    switch (format) {
    case 21:                           // D3DFMT_A8R8G8B8
    case 22:                           // D3DFMT_X8R8G8B8
        plan.internal_format = 0x8058; // GL_RGBA8
        plan.external_format = 0x80e1; // GL_BGRA
        plan.type = 0x1401;            // GL_UNSIGNED_BYTE
        plan.opaque_alpha = format == 22;
        unit = 4;
        break;
    case 23:                           // D3DFMT_R5G6B5
        plan.internal_format = 0x8d62; // GL_RGB565
        plan.external_format = 0x1907; // GL_RGB
        plan.type = 0x8363;            // GL_UNSIGNED_SHORT_5_6_5
        plan.opaque_alpha = true;
        unit = 2;
        break;
    case 28:                           // D3DFMT_A8
        plan.internal_format = 0x8058; // Expanded to GL_RGBA8 with RGB=0.
        plan.external_format = 0x1903; // GL_RED
        plan.type = 0x1401;            // GL_UNSIGNED_BYTE
        plan.alpha_only = true;
        unit = 1;
        break;
    case 32:                                                   // D3DFMT_A8B8G8R8
    case 33:                                                   // D3DFMT_X8B8G8R8
        plan.internal_format = format == 32 ? 0x8058 : 0x8051; // RGBA8 / RGB8
        plan.external_format = 0x1908;                         // GL_RGBA
        plan.type = 0x1401;                                    // GL_UNSIGNED_BYTE
        unit = 4;
        break;
    case 50:                                                   // D3DFMT_L8
    case 51:                                                   // D3DFMT_A8L8
        plan.internal_format = format == 50 ? 0x8229 : 0x822b; // R8 / RG8
        plan.external_format = format == 50 ? 0x1903 : 0x8227; // RED / RG
        plan.type = 0x1401;
        unit = format == 50 ? 1 : 2;
        break;
    case 60:                                                   // D3DFMT_V8U8
    case 63:                                                   // D3DFMT_Q8W8V8U8
        plan.internal_format = format == 60 ? 0x8f95 : 0x8f97; // RG8_SNORM / RGBA8_SNORM
        plan.external_format = format == 60 ? 0x8227 : 0x1908;
        plan.type = 0x1400; // GL_BYTE
        unit = format == 60 ? 2 : 4;
        break;
    case 0x31545844:                   // DXT1
        plan.internal_format = 0x83f1; // GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
        unit = 8;
        break;
    case 0x33545844:                   // DXT3
        plan.internal_format = 0x83f2; // GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
        unit = 16;
        break;
    case 0x35545844:                   // DXT5
        plan.internal_format = 0x83f3; // GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
        unit = 16;
        break;
    default: {
        const auto floating = float_color_format(format);
        if (!floating)
            return false;
        plan.internal_format = floating.internal;
        plan.external_format = floating.external;
        plan.type = floating.type;
        unit = floating.bytes;
        break;
    }
    }
    if (!plan.external_format) {
        plan.compressed = true;
        columns = width / 4 + (width % 4 != 0);
        plan.rows = height / 4 + (height % 4 != 0);
    }
    constexpr size_t max = std::numeric_limits<size_t>::max();
    if (columns > max / unit)
        return false;
    plan.row_bytes = columns * unit;
    if (pitch < plan.row_bytes || plan.rows > max / plan.row_bytes ||
        (plan.rows - 1) > (max - plan.row_bytes) / pitch)
        return false;
    plan.tight_bytes = plan.rows * plan.row_bytes;
    plan.source_bytes = (plan.rows - 1) * pitch + plan.row_bytes;
    // glCompressedTexImage2D takes a GLsizei byte count.
    if (plan.compressed && plan.tight_bytes > 0x7fffffffu)
        return false;
    out = plan;
    return true;
}

// The upload ignores padding after each source row/block row. No trailing
// padding is required after the last row. Tight inputs need no extra copy.
inline bool prepare_texture(uint32_t format, uint32_t width, uint32_t height, size_t pitch,
                            const void *source, size_t source_size, TextureUpload &plan,
                            std::vector<uint8_t> &packed) {
    packed.clear();
    if (!describe_texture(format, width, height, pitch, plan) || !source ||
        source_size < plan.source_bytes) {
        plan = {};
        return false;
    }
    if (pitch != plan.row_bytes) {
        packed.resize(plan.tight_bytes);
        const auto *bytes = static_cast<const uint8_t *>(source);
        for (size_t y = 0; y < plan.rows; ++y)
            memcpy(packed.data() + y * plan.row_bytes, bytes + y * pitch, plan.row_bytes);
    }
    return true;
}

} // namespace d3d9_gl
