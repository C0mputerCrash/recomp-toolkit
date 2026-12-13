#pragma once

#include "dxt_decode.h"
#include "mip_chain.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <vector>

namespace d3d9_gl {

using TextureGlEnum = uint32_t;
using TextureGlUInt = uint32_t;
using TextureGlInt = int32_t;
using TextureGlSize = int32_t;

struct TextureUploadApi {
    void (*bind_texture)(TextureGlEnum, TextureGlUInt) = nullptr;
    void (*tex_image_2d)(TextureGlEnum, TextureGlInt, TextureGlInt, TextureGlSize, TextureGlSize,
                         TextureGlInt, TextureGlEnum, TextureGlEnum, const void *) = nullptr;
    void (*compressed_tex_image_2d)(TextureGlEnum, TextureGlInt, TextureGlEnum, TextureGlSize,
                                    TextureGlSize, TextureGlInt, TextureGlSize,
                                    const void *) = nullptr;
    void (*tex_parameter_i)(TextureGlEnum, TextureGlEnum, TextureGlInt) = nullptr;
};

enum class TextureUploadStatus {
    ok,
    invalid_request,
    unsupported_format,
    missing_entrypoint,
};

inline bool supported_texture_format(uint32_t format) {
    return format == 21 || format == 22 || format == 0x31545844 || format == 0x33545844 ||
           format == 0x35545844;
}

// Uploads a validated, contiguous D3D9 2D mip chain into a caller-owned GL
// texture. Call with the owning context current. native_dxt must describe the
// actual format-specific GL capability. scratch belongs to the caller so the
// renderer can reuse its allocation between resource uploads.
inline TextureUploadStatus upload_texture_2d(const TextureUploadApi &api, TextureGlUInt texture,
                                             uint32_t format, uint32_t width, uint32_t height,
                                             const MipSource *levels, size_t level_count,
                                             const uint8_t *source, size_t source_bytes,
                                             bool native_dxt, std::vector<uint8_t> &scratch) {
    if (!supported_texture_format(format))
        return TextureUploadStatus::unsupported_format;
    if (!texture || !source || !levels || !level_count || level_count > 32)
        return TextureUploadStatus::invalid_request;

    MipChain chain;
    if (!plan_mip_chain(format, width, height, levels, level_count, source_bytes,
                        std::numeric_limits<size_t>::max(), chain))
        return TextureUploadStatus::invalid_request;
    constexpr TextureGlInt max_gl_size = 0x7fffffff;
    size_t scratch_bytes = 0;
    std::array<DxtDecode, 32> decoded_levels{};
    for (size_t i = 0; i < chain.count; ++i) {
        const MipLevel &mip = chain.levels[i];
        size_t required = 0;
        if (mip.upload.compressed && native_dxt) {
            if (mip.upload.tight_bytes > static_cast<size_t>(max_gl_size))
                return TextureUploadStatus::invalid_request;
            if (mip.source_pitch != mip.upload.row_bytes)
                required = mip.upload.tight_bytes;
        } else if (mip.upload.compressed) {
            DxtDecode decoded;
            if (!describe_dxt_decode(format, mip.width, mip.height, mip.source_pitch, decoded) ||
                decoded.source_bytes > source_bytes - mip.source_offset)
                return TextureUploadStatus::invalid_request;
            decoded_levels[i] = decoded;
            required = decoded.rgba_bytes;
        } else if (mip.source_pitch != mip.upload.row_bytes) {
            required = mip.upload.tight_bytes;
        }
        if (required > scratch.max_size())
            return TextureUploadStatus::invalid_request;
        scratch_bytes = std::max(scratch_bytes, required);
    }
    if (!api.bind_texture || !api.tex_image_2d || !api.tex_parameter_i ||
        (native_dxt && format >= 0x31545844 && !api.compressed_tex_image_2d))
        return TextureUploadStatus::missing_entrypoint;
    if (scratch.capacity() < scratch_bytes)
        scratch.reserve(scratch_bytes);

    constexpr TextureGlEnum texture_2d = 0x0de1;
    constexpr TextureGlEnum rgba8 = 0x8058;
    constexpr TextureGlEnum rgba = 0x1908;
    constexpr TextureGlEnum unsigned_byte = 0x1401;
    constexpr TextureGlEnum texture_swizzle_a = 0x8e45;
    constexpr TextureGlEnum texture_base_level = 0x813c;
    constexpr TextureGlEnum texture_max_level = 0x813d;
    constexpr TextureGlInt one = 1;
    constexpr TextureGlInt alpha = 0x1906;
    api.bind_texture(texture_2d, texture);
    for (size_t i = 0; i < chain.count; ++i) {
        const MipLevel &mip = chain.levels[i];
        const uint8_t *bytes = source + mip.source_offset;
        if (mip.upload.compressed && native_dxt) {
            if (mip.source_pitch != mip.upload.row_bytes) {
                scratch.resize(mip.upload.tight_bytes);
                for (size_t row = 0; row < mip.upload.rows; ++row)
                    std::memcpy(scratch.data() + row * mip.upload.row_bytes,
                                bytes + row * mip.source_pitch, mip.upload.row_bytes);
                bytes = scratch.data();
            }
            api.compressed_tex_image_2d(
                texture_2d, static_cast<TextureGlInt>(i), mip.upload.internal_format,
                static_cast<TextureGlSize>(mip.width), static_cast<TextureGlSize>(mip.height), 0,
                static_cast<TextureGlSize>(mip.upload.tight_bytes), bytes);
            continue;
        }

        TextureGlInt internal_format = static_cast<TextureGlInt>(mip.upload.internal_format);
        TextureGlEnum external_format = mip.upload.external_format;
        TextureGlEnum type = mip.upload.type;
        if (mip.upload.compressed) {
            const DxtDecode &decoded = decoded_levels[i];
            scratch.resize(decoded.rgba_bytes);
            if (!decode_dxt_rgba(format, mip.width, mip.height, mip.source_pitch, bytes,
                                 decoded.source_bytes, scratch.data(), scratch.size()))
                return TextureUploadStatus::invalid_request;
            bytes = scratch.data();
            internal_format = static_cast<TextureGlInt>(rgba8);
            external_format = rgba;
            type = unsigned_byte;
        } else if (mip.source_pitch != mip.upload.row_bytes) {
            scratch.resize(mip.upload.tight_bytes);
            for (size_t row = 0; row < mip.upload.rows; ++row)
                std::memcpy(scratch.data() + row * mip.upload.row_bytes,
                            bytes + row * mip.source_pitch, mip.upload.row_bytes);
            bytes = scratch.data();
        }
        api.tex_image_2d(texture_2d, static_cast<TextureGlInt>(i), internal_format,
                         static_cast<TextureGlSize>(mip.width),
                         static_cast<TextureGlSize>(mip.height), 0, external_format, type, bytes);
    }

    api.tex_parameter_i(texture_2d, texture_base_level, 0);
    api.tex_parameter_i(texture_2d, texture_max_level, static_cast<TextureGlInt>(chain.count - 1));
    api.tex_parameter_i(texture_2d, texture_swizzle_a, format == 22 ? one : alpha);
    return TextureUploadStatus::ok;
}

} // namespace d3d9_gl
