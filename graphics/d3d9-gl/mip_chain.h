#pragma once

#include "texture_upload.h"

#include <array>

namespace d3d9_gl {

struct MipSource {
    size_t offset = 0, pitch = 0;
};

struct MipLevel {
    uint32_t width = 0, height = 0;
    size_t source_offset = 0, source_pitch = 0, packed_offset = 0;
    TextureUpload upload;
};

struct MipChain {
    std::array<MipLevel, 32> levels{};
    size_t count = 0, packed_bytes = 0, rgba8_bytes = 0;
};

inline size_t full_mip_count(uint32_t width, uint32_t height) {
    if (!width || !height)
        return 0;
    size_t n = 1;
    while (width > 1 || height > 1) {
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
        ++n;
    }
    return n;
}

// A contiguous chain starting at mip zero, possibly shorter than the full
// chain. Sources must appear in ascending, nonoverlapping order. Padding
// between levels is allowed. All sizes are logical byte counts, not measured
// driver allocations. budget limits the packed native-format payload.
inline bool plan_mip_chain(uint32_t format, uint32_t width, uint32_t height,
                           const MipSource *sources, size_t count, size_t source_bytes,
                           size_t budget, MipChain &out) {
    if (!sources || !count || count > full_mip_count(width, height))
        return false;
    MipChain p;
    size_t previous_end = 0;
    constexpr size_t max = std::numeric_limits<size_t>::max();
    for (size_t i = 0; i < count; ++i) {
        const auto &s = sources[i];
        auto &m = p.levels[i];
        if (!describe_texture(format, width, height, s.pitch, m.upload) ||
            s.offset < previous_end || s.offset > source_bytes ||
            m.upload.source_bytes > source_bytes - s.offset ||
            m.upload.tight_bytes > budget - p.packed_bytes)
            return false;
        // Report the alternative RGBA8 payload, including tiny BC mips.
        // describe_texture has already bounded both dimensions to INT32_MAX,
        // so their RGBA8 product is representable in uint64_t.
        const uint64_t rgba = uint64_t(width) * height * 4;
        if (rgba > max - p.rgba8_bytes)
            return false;
        m.width = width;
        m.height = height;
        m.source_offset = s.offset;
        m.source_pitch = s.pitch;
        m.packed_offset = p.packed_bytes;
        p.packed_bytes += m.upload.tight_bytes;
        p.rgba8_bytes += size_t(rgba);
        previous_end = s.offset + m.upload.source_bytes;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }
    p.count = count;
    out = p;
    return true;
}

// Caller-owned nonoverlapping source/destination spans. Validate the whole
// chain before writing any byte; the result plan is unchanged on failure.
// The output is native-format rows/blocks, NOT a BC-to-RGBA decode.
inline bool pack_mip_chain(uint32_t format, uint32_t width, uint32_t height,
                           const MipSource *sources, size_t count,
                           const uint8_t *source, size_t source_bytes,
                           uint8_t *destination, size_t destination_bytes,
                           MipChain &out) {
    MipChain p;
    if (!source || !destination ||
        !plan_mip_chain(format, width, height, sources, count, source_bytes,
                        destination_bytes, p))
        return false;
    for (size_t i = 0; i < p.count; ++i) {
        const auto &m = p.levels[i];
        for (size_t row = 0; row < m.upload.rows; ++row)
            memcpy(destination + m.packed_offset + row * m.upload.row_bytes,
                   source + m.source_offset + row * m.source_pitch, m.upload.row_bytes);
    }
    out = p;
    return true;
}

} // namespace d3d9_gl
