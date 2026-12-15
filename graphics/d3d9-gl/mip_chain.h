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

struct VolumeMipLevel {
    uint32_t width = 0, height = 0, depth = 0;
    size_t source_offset = 0, source_pitch = 0, source_slice_bytes = 0;
    size_t tight_slice_bytes = 0, packed_offset = 0;
    TextureUpload upload;
};

struct VolumeMipChain {
    std::array<VolumeMipLevel, 32> levels{};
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

inline size_t full_mip_count(uint32_t width, uint32_t height, uint32_t depth) {
    if (!width || !height || !depth)
        return 0;
    size_t count = 1;
    while (width > 1 || height > 1 || depth > 1) {
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
        depth = depth > 1 ? depth / 2 : 1;
        ++count;
    }
    return count;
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

inline bool plan_volume_mip_chain(uint32_t format, uint32_t width, uint32_t height, uint32_t depth,
                                  const MipSource *sources, size_t count, size_t source_bytes,
                                  size_t budget, VolumeMipChain &out) {
    if (!sources || !count || count > full_mip_count(width, height, depth))
        return false;
    VolumeMipChain plan;
    size_t previous_end = 0;
    constexpr size_t max = std::numeric_limits<size_t>::max();
    for (size_t i = 0; i < count; ++i) {
        const auto &source = sources[i];
        auto &mip = plan.levels[i];
        if (!describe_texture(format, width, height, source.pitch, mip.upload) ||
            depth > 0x7fffffffu || source.offset < previous_end || source.offset > source_bytes ||
            mip.upload.source_bytes > max / depth || mip.upload.tight_bytes > max / depth)
            return false;
        const size_t source_level_bytes = mip.upload.source_bytes * depth;
        const size_t tight_level_bytes = mip.upload.tight_bytes * depth;
        if (source_level_bytes > source_bytes - source.offset ||
            tight_level_bytes > budget - plan.packed_bytes)
            return false;
        size_t voxels = width;
        if (height > max / voxels)
            return false;
        voxels *= height;
        if (depth > max / voxels)
            return false;
        voxels *= depth;
        if (voxels > max / 4 || voxels * 4 > max - plan.rgba8_bytes)
            return false;
        mip.width = width;
        mip.height = height;
        mip.depth = depth;
        mip.source_offset = source.offset;
        mip.source_pitch = source.pitch;
        mip.source_slice_bytes = mip.upload.source_bytes;
        mip.tight_slice_bytes = mip.upload.tight_bytes;
        mip.packed_offset = plan.packed_bytes;
        plan.packed_bytes += tight_level_bytes;
        plan.rgba8_bytes += voxels * 4;
        previous_end = source.offset + source_level_bytes;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
        depth = depth > 1 ? depth / 2 : 1;
    }
    plan.count = count;
    out = plan;
    return true;
}

// Caller-owned nonoverlapping source/destination spans. Validate the whole
// chain before writing any byte; the result plan is unchanged on failure.
// The output is native-format rows/blocks, NOT a BC-to-RGBA decode.
inline bool pack_mip_chain(uint32_t format, uint32_t width, uint32_t height,
                           const MipSource *sources, size_t count, const uint8_t *source,
                           size_t source_bytes, uint8_t *destination, size_t destination_bytes,
                           MipChain &out) {
    MipChain p;
    if (!source || !destination ||
        !plan_mip_chain(format, width, height, sources, count, source_bytes, destination_bytes, p))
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
