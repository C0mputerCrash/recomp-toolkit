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
    void (*tex_image_3d)(TextureGlEnum, TextureGlInt, TextureGlInt, TextureGlSize, TextureGlSize,
                         TextureGlSize, TextureGlInt, TextureGlEnum, TextureGlEnum,
                         const void *) = nullptr;
    void (*compressed_tex_image_2d)(TextureGlEnum, TextureGlInt, TextureGlEnum, TextureGlSize,
                                    TextureGlSize, TextureGlInt, TextureGlSize,
                                    const void *) = nullptr;
    void (*compressed_tex_image_3d)(TextureGlEnum, TextureGlInt, TextureGlEnum, TextureGlSize,
                                    TextureGlSize, TextureGlSize, TextureGlInt, TextureGlSize,
                                    const void *) = nullptr;
    void (*tex_parameter_i)(TextureGlEnum, TextureGlEnum, TextureGlInt) = nullptr;
    void (*pixel_store_i)(TextureGlEnum, TextureGlInt) = nullptr;
};

enum class TextureUploadStatus {
    ok,
    invalid_request,
    unsupported_format,
    missing_entrypoint,
};

inline bool supported_texture_format(uint32_t format) {
    return format == 21 || format == 22 || format == 23 || format == 28 || format == 50 ||
           format == 51 || format == 0x31545844 || format == 0x33545844 || format == 0x35545844 ||
           bool(float_color_format(format));
}

// Uploads a validated, contiguous D3D9 2D mip chain into a caller-owned GL
// texture. Call with the owning context current. native_dxt must describe the
// actual format-specific GL capability. scratch belongs to the caller so the
// renderer can reuse its allocation between resource uploads.
inline TextureUploadStatus upload_texture_target(const TextureUploadApi &api, TextureGlUInt texture,
                                                 TextureGlEnum texture_target,
                                                 TextureGlEnum image_target, uint32_t format,
                                                 uint32_t width, uint32_t height,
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
        } else if (mip.upload.alpha_only) {
            if (mip.height && mip.width > std::numeric_limits<size_t>::max() / 4 / mip.height)
                return TextureUploadStatus::invalid_request;
            required = size_t(mip.width) * mip.height * 4;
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
    const bool narrow_rows =
        format == 23 || format == 50 || format == 51 || format == 60 || format == 111;
    if (!api.bind_texture || !api.tex_image_2d || !api.tex_parameter_i ||
        (narrow_rows && !api.pixel_store_i) ||
        (native_dxt && format >= 0x31545844 && !api.compressed_tex_image_2d))
        return TextureUploadStatus::missing_entrypoint;
    if (scratch.capacity() < scratch_bytes)
        scratch.reserve(scratch_bytes);

    constexpr TextureGlEnum rgba8 = 0x8058;
    constexpr TextureGlEnum rgba = 0x1908;
    constexpr TextureGlEnum unsigned_byte = 0x1401;
    constexpr TextureGlEnum texture_swizzle_a = 0x8e45;
    constexpr TextureGlEnum texture_base_level = 0x813c;
    constexpr TextureGlEnum texture_max_level = 0x813d;
    constexpr TextureGlEnum unpack_alignment = 0x0cf5;
    api.bind_texture(texture_target, texture);
    if (narrow_rows)
        api.pixel_store_i(unpack_alignment, format == 50 ? 1 : 2);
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
                image_target, static_cast<TextureGlInt>(i), mip.upload.internal_format,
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
        } else if (mip.upload.alpha_only) {
            const size_t rgba_bytes = size_t(mip.width) * mip.height * 4;
            scratch.resize(rgba_bytes);
            for (size_t y = 0; y < mip.height; ++y) {
                const uint8_t *row = bytes + y * mip.source_pitch;
                for (size_t x = 0; x < mip.width; ++x) {
                    uint8_t *pixel = scratch.data() + (y * mip.width + x) * 4;
                    pixel[0] = pixel[1] = pixel[2] = 0;
                    pixel[3] = row[x];
                }
            }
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
        api.tex_image_2d(image_target, static_cast<TextureGlInt>(i), internal_format,
                         static_cast<TextureGlSize>(mip.width),
                         static_cast<TextureGlSize>(mip.height), 0, external_format, type, bytes);
    }

    if (narrow_rows)
        api.pixel_store_i(unpack_alignment, 4);

    api.tex_parameter_i(texture_target, texture_base_level, 0);
    api.tex_parameter_i(texture_target, texture_max_level,
                        static_cast<TextureGlInt>(chain.count - 1));
    const auto swizzle = texture_sampling_swizzle(format);
    api.tex_parameter_i(texture_target, 0x8e43, swizzle.green);
    api.tex_parameter_i(texture_target, 0x8e44, swizzle.blue);
    api.tex_parameter_i(texture_target, texture_swizzle_a, swizzle.alpha);
    return TextureUploadStatus::ok;
}

inline TextureUploadStatus upload_texture_2d(const TextureUploadApi &api, TextureGlUInt texture,
                                             uint32_t format, uint32_t width, uint32_t height,
                                             const MipSource *levels, size_t level_count,
                                             const uint8_t *source, size_t source_bytes,
                                             bool native_dxt, std::vector<uint8_t> &scratch) {
    constexpr TextureGlEnum texture_2d = 0x0de1;
    return upload_texture_target(api, texture, texture_2d, texture_2d, format, width, height,
                                 levels, level_count, source, source_bytes, native_dxt, scratch);
}

inline TextureUploadStatus upload_texture_cube(const TextureUploadApi &api, TextureGlUInt texture,
                                               uint32_t format, uint32_t width, uint32_t height,
                                               const MipSource *const levels[6],
                                               const uint8_t *const sources[6],
                                               const size_t source_bytes[6], size_t level_count,
                                               bool native_dxt, std::vector<uint8_t> &scratch) {
    constexpr TextureGlEnum texture_cube_map = 0x8513;
    constexpr TextureGlEnum texture_cube_face_first = 0x8515;
    if (!levels || !sources || !source_bytes)
        return TextureUploadStatus::invalid_request;
    for (uint32_t face = 0; face < 6; ++face) {
        const auto result = upload_texture_target(
            api, texture, texture_cube_map, texture_cube_face_first + face, format, width, height,
            levels[face], level_count, sources[face], source_bytes[face], native_dxt, scratch);
        if (result != TextureUploadStatus::ok)
            return result;
    }
    return TextureUploadStatus::ok;
}

inline TextureUploadStatus upload_texture_3d(const TextureUploadApi &api, TextureGlUInt texture,
                                             uint32_t format, uint32_t width, uint32_t height,
                                             uint32_t depth, const MipSource *levels,
                                             size_t level_count, const uint8_t *source,
                                             size_t source_bytes, bool native_dxt,
                                             std::vector<uint8_t> &scratch) {
    constexpr TextureGlEnum texture_3d = 0x806f;
    if (!supported_texture_format(format))
        return TextureUploadStatus::unsupported_format;
    if (!texture || !source || !levels || !level_count || level_count > 32)
        return TextureUploadStatus::invalid_request;
    VolumeMipChain chain;
    if (!plan_volume_mip_chain(format, width, height, depth, levels, level_count, source_bytes,
                               std::numeric_limits<size_t>::max(), chain))
        return TextureUploadStatus::invalid_request;
    constexpr TextureGlInt max_gl_size = 0x7fffffff;
    constexpr TextureGlEnum unpack_alignment = 0x0cf5;
    constexpr TextureGlEnum rgba8 = 0x8058;
    constexpr TextureGlEnum rgba = 0x1908;
    constexpr TextureGlEnum unsigned_byte = 0x1401;
    constexpr TextureGlEnum texture_swizzle_a = 0x8e45;
    constexpr TextureGlEnum texture_base_level = 0x813c;
    constexpr TextureGlEnum texture_max_level = 0x813d;
    size_t scratch_bytes = 0;
    std::array<DxtDecode, 32> decoded_levels{};
    for (size_t i = 0; i < chain.count; ++i) {
        const VolumeMipLevel &mip = chain.levels[i];
        if (mip.depth > static_cast<uint32_t>(max_gl_size) ||
            mip.width > static_cast<uint32_t>(max_gl_size) ||
            mip.height > static_cast<uint32_t>(max_gl_size))
            return TextureUploadStatus::invalid_request;
        size_t required = 0;
        if (mip.upload.compressed && native_dxt) {
            if (mip.tight_slice_bytes > static_cast<size_t>(max_gl_size) / mip.depth)
                return TextureUploadStatus::invalid_request;
            if (mip.source_pitch != mip.upload.row_bytes)
                required = mip.tight_slice_bytes * mip.depth;
        } else if (mip.upload.alpha_only) {
            if (mip.width && mip.height > std::numeric_limits<size_t>::max() / 4 / mip.width)
                return TextureUploadStatus::invalid_request;
            const size_t rgba_slice = size_t(mip.width) * mip.height * 4;
            if (mip.depth > std::numeric_limits<size_t>::max() / rgba_slice)
                return TextureUploadStatus::invalid_request;
            required = rgba_slice * mip.depth;
        } else if (mip.upload.compressed) {
            DxtDecode decoded;
            if (!describe_dxt_decode(format, mip.width, mip.height, mip.source_pitch, decoded) ||
                decoded.source_bytes != mip.source_slice_bytes ||
                decoded.rgba_bytes > std::numeric_limits<size_t>::max() / mip.depth)
                return TextureUploadStatus::invalid_request;
            decoded_levels[i] = decoded;
            required = decoded.rgba_bytes * mip.depth;
        } else if (mip.source_pitch != mip.upload.row_bytes) {
            required = mip.tight_slice_bytes * mip.depth;
        }
        if (required > scratch.max_size())
            return TextureUploadStatus::invalid_request;
        scratch_bytes = std::max(scratch_bytes, required);
    }
    if (!api.bind_texture || !api.tex_image_3d || !api.tex_parameter_i || !api.pixel_store_i ||
        (native_dxt && format >= 0x31545844 && !api.compressed_tex_image_3d))
        return TextureUploadStatus::missing_entrypoint;
    if (scratch.capacity() < scratch_bytes)
        scratch.reserve(scratch_bytes);
    api.bind_texture(texture_3d, texture);
    api.pixel_store_i(unpack_alignment, 1);
    for (size_t i = 0; i < chain.count; ++i) {
        const VolumeMipLevel &mip = chain.levels[i];
        const uint8_t *bytes = source + mip.source_offset;
        TextureGlInt internal_format = static_cast<TextureGlInt>(mip.upload.internal_format);
        TextureGlEnum external_format = mip.upload.external_format;
        TextureGlEnum type = mip.upload.type;
        if (mip.upload.compressed && native_dxt) {
            if (mip.source_pitch != mip.upload.row_bytes) {
                scratch.resize(mip.tight_slice_bytes * mip.depth);
                for (uint32_t z = 0; z < mip.depth; ++z)
                    for (size_t row = 0; row < mip.upload.rows; ++row)
                        std::memcpy(scratch.data() + size_t(z) * mip.tight_slice_bytes +
                                        row * mip.upload.row_bytes,
                                    bytes + size_t(z) * mip.source_slice_bytes +
                                        row * mip.source_pitch,
                                    mip.upload.row_bytes);
                bytes = scratch.data();
            }
            api.compressed_tex_image_3d(
                texture_3d, static_cast<TextureGlInt>(i), mip.upload.internal_format,
                static_cast<TextureGlSize>(mip.width), static_cast<TextureGlSize>(mip.height),
                static_cast<TextureGlSize>(mip.depth), 0,
                static_cast<TextureGlSize>(mip.tight_slice_bytes * mip.depth), bytes);
            continue;
        }
        if (mip.upload.compressed) {
            const DxtDecode &decoded = decoded_levels[i];
            scratch.resize(decoded.rgba_bytes * mip.depth);
            for (uint32_t z = 0; z < mip.depth; ++z)
                if (!decode_dxt_rgba(
                        format, mip.width, mip.height, mip.source_pitch,
                        bytes + size_t(z) * mip.source_slice_bytes, mip.source_slice_bytes,
                        scratch.data() + size_t(z) * decoded.rgba_bytes, decoded.rgba_bytes)) {
                    api.pixel_store_i(unpack_alignment, 4);
                    return TextureUploadStatus::invalid_request;
                }
            bytes = scratch.data();
            internal_format = static_cast<TextureGlInt>(rgba8);
            external_format = rgba;
            type = unsigned_byte;
        } else if (mip.upload.alpha_only) {
            const size_t pixels_per_slice = size_t(mip.width) * mip.height;
            scratch.resize(pixels_per_slice * mip.depth * 4);
            for (uint32_t z = 0; z < mip.depth; ++z)
                for (uint32_t y = 0; y < mip.height; ++y) {
                    const uint8_t *row =
                        bytes + size_t(z) * mip.source_slice_bytes + size_t(y) * mip.source_pitch;
                    for (uint32_t x = 0; x < mip.width; ++x) {
                        uint8_t *pixel =
                            scratch.data() +
                            (size_t(z) * pixels_per_slice + size_t(y) * mip.width + x) * 4;
                        pixel[0] = pixel[1] = pixel[2] = 0;
                        pixel[3] = row[x];
                    }
                }
            bytes = scratch.data();
            internal_format = static_cast<TextureGlInt>(rgba8);
            external_format = rgba;
            type = unsigned_byte;
        } else if (mip.source_pitch != mip.upload.row_bytes) {
            scratch.resize(mip.tight_slice_bytes * mip.depth);
            for (uint32_t z = 0; z < mip.depth; ++z)
                for (size_t row = 0; row < mip.upload.rows; ++row)
                    std::memcpy(scratch.data() + size_t(z) * mip.tight_slice_bytes +
                                    row * mip.upload.row_bytes,
                                bytes + size_t(z) * mip.source_slice_bytes + row * mip.source_pitch,
                                mip.upload.row_bytes);
            bytes = scratch.data();
        }
        api.tex_image_3d(texture_3d, static_cast<TextureGlInt>(i), internal_format,
                         static_cast<TextureGlSize>(mip.width),
                         static_cast<TextureGlSize>(mip.height),
                         static_cast<TextureGlSize>(mip.depth), 0, external_format, type, bytes);
    }
    api.pixel_store_i(unpack_alignment, 4);
    api.tex_parameter_i(texture_3d, texture_base_level, 0);
    api.tex_parameter_i(texture_3d, texture_max_level, static_cast<TextureGlInt>(chain.count - 1));
    const auto swizzle = texture_sampling_swizzle(format);
    api.tex_parameter_i(texture_3d, 0x8e43, swizzle.green);
    api.tex_parameter_i(texture_3d, 0x8e44, swizzle.blue);
    api.tex_parameter_i(texture_3d, texture_swizzle_a, swizzle.alpha);
    return TextureUploadStatus::ok;
}

} // namespace d3d9_gl
