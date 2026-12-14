#pragma once

#include "gl_program_cache.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#if defined(_WIN32)
#define D3D9_GL_BIN_APIENTRY __stdcall
#else
#define D3D9_GL_BIN_APIENTRY
#endif

namespace d3d9_gl {

constexpr GlEnum gl_program_binary_retrievable_hint = 0x8257u;
constexpr GlEnum gl_program_binary_length = 0x8741u;
constexpr GlEnum gl_num_program_binary_formats = 0x87feu;
constexpr GlEnum gl_link_status_enum = 0x8b82u;

struct ProgramBinaryApi {
    void(D3D9_GL_BIN_APIENTRY *get_integer_v)(GlEnum, GlInt *) = nullptr;
    void(D3D9_GL_BIN_APIENTRY *program_parameter_i)(GlUInt, GlEnum, GlInt) = nullptr;
    void(D3D9_GL_BIN_APIENTRY *get_program_iv)(GlUInt, GlEnum, GlInt *) = nullptr;
    void(D3D9_GL_BIN_APIENTRY *get_program_binary)(GlUInt, GlSize, GlSize *, GlEnum *,
                                                   void *) = nullptr;
    void(D3D9_GL_BIN_APIENTRY *program_binary)(GlUInt, GlEnum, const void *, GlSize) = nullptr;
    GlUInt(D3D9_GL_BIN_APIENTRY *create_program)() = nullptr;
    void(D3D9_GL_BIN_APIENTRY *delete_program)(GlUInt) = nullptr;
};

inline bool load_program_binary_api(GlProcResolver resolver, void *context, ProgramBinaryApi &out,
                                    std::string &error) {
    out = {};
    if (!resolver) {
        error = "GL program binary proc resolver is null";
        return false;
    }
    auto load = [&](auto &fn, const char *name) -> bool {
        void *proc = resolver(context, name);
        if (!proc) {
            error = std::string("missing OpenGL program binary symbol: ") + name;
            return false;
        }
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(proc);
        return true;
    };
    ProgramBinaryApi loaded{};
    if (!load(loaded.get_integer_v, "glGetIntegerv") ||
        !load(loaded.program_parameter_i, "glProgramParameteri") ||
        !load(loaded.get_program_iv, "glGetProgramiv") ||
        !load(loaded.get_program_binary, "glGetProgramBinary") ||
        !load(loaded.program_binary, "glProgramBinary") ||
        !load(loaded.create_program, "glCreateProgram") ||
        !load(loaded.delete_program, "glDeleteProgram")) {
        return false;
    }
    out = loaded;
    error.clear();
    return true;
}

inline bool program_binary_supported(const ProgramBinaryApi &api) {
    if (!api.get_integer_v || !api.program_parameter_i || !api.get_program_iv ||
        !api.get_program_binary || !api.program_binary || !api.create_program ||
        !api.delete_program)
        return false;
    GlInt count = 0;
    api.get_integer_v(gl_num_program_binary_formats, &count);
    return count > 0;
}

inline void mark_program_binary_retrievable(const ProgramBinaryApi &api, GlUInt program) {
    if (program && api.program_parameter_i)
        api.program_parameter_i(program, gl_program_binary_retrievable_hint, 1);
}

inline uint64_t program_binary_cache_key(std::string_view vertex_source,
                                         std::string_view fragment_source,
                                         std::string_view driver_vendor,
                                         std::string_view driver_renderer,
                                         std::string_view driver_version) {
    uint64_t hash = 14695981039346656037ull;
    auto feed_u64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            hash ^= (v >> (i * 8)) & 0xffu;
            hash *= 1099511628211ull;
        }
    };
    auto feed_str = [&](std::string_view s) {
        feed_u64(uint64_t(s.size()));
        for (const char ch : s) {
            hash ^= uint8_t(ch);
            hash *= 1099511628211ull;
        }
    };
    feed_str(driver_vendor);
    feed_str(driver_renderer);
    feed_str(driver_version);
    feed_str(vertex_source);
    feed_str(fragment_source);
    return hash;
}

inline uint32_t program_binary_crc32(const uint8_t *data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

struct ProgramBinaryBlob {
    uint64_t cache_key = 0;
    GlEnum binary_format = 0;
    std::vector<uint8_t> bytes;
};

namespace detail {

constexpr size_t kProgramBinaryHeaderBytes = 28;
constexpr uint32_t kProgramBinaryVersion = 1u;

inline void write_u32_le(uint8_t *dst, uint32_t value) {
    dst[0] = uint8_t(value & 0xffu);
    dst[1] = uint8_t((value >> 8) & 0xffu);
    dst[2] = uint8_t((value >> 16) & 0xffu);
    dst[3] = uint8_t((value >> 24) & 0xffu);
}

inline void write_u64_le(uint8_t *dst, uint64_t value) {
    write_u32_le(dst, uint32_t(value & 0xffffffffu));
    write_u32_le(dst + 4, uint32_t(value >> 32));
}

inline uint32_t read_u32_le(const uint8_t *src) {
    return uint32_t(src[0]) | (uint32_t(src[1]) << 8) | (uint32_t(src[2]) << 16) |
           (uint32_t(src[3]) << 24);
}

inline uint64_t read_u64_le(const uint8_t *src) {
    return uint64_t(read_u32_le(src)) | (uint64_t(read_u32_le(src + 4)) << 32);
}

} // namespace detail

inline bool encode_program_binary_blob(uint64_t cache_key, GlEnum binary_format,
                                       const uint8_t *data, size_t size,
                                       std::vector<uint8_t> &out) {
    out.clear();
    if (!data || !size || size > size_t(std::numeric_limits<uint32_t>::max()) ||
        out.max_size() < detail::kProgramBinaryHeaderBytes ||
        size > out.max_size() - detail::kProgramBinaryHeaderBytes)
        return false;
    try {
        out.resize(detail::kProgramBinaryHeaderBytes + size);
    } catch (const std::bad_alloc &) {
        out.clear();
        return false;
    }
    out[0] = 'D';
    out[1] = '9';
    out[2] = 'P';
    out[3] = 'B';
    detail::write_u32_le(out.data() + 4, detail::kProgramBinaryVersion);
    detail::write_u64_le(out.data() + 8, cache_key);
    detail::write_u32_le(out.data() + 16, binary_format);
    detail::write_u32_le(out.data() + 20, uint32_t(size));
    detail::write_u32_le(out.data() + 24, program_binary_crc32(data, size));
    std::memcpy(out.data() + detail::kProgramBinaryHeaderBytes, data, size);
    return true;
}

inline bool decode_program_binary_blob(const uint8_t *blob, size_t blob_size, uint64_t expected_key,
                                       ProgramBinaryBlob &out, std::string &error) {
    out = {};
    if (!blob || blob_size < detail::kProgramBinaryHeaderBytes) {
        error = "program binary blob is truncated";
        return false;
    }
    if (blob[0] != 'D' || blob[1] != '9' || blob[2] != 'P' || blob[3] != 'B') {
        error = "program binary blob has invalid magic";
        return false;
    }
    const uint32_t version = detail::read_u32_le(blob + 4);
    if (version != detail::kProgramBinaryVersion) {
        error = "program binary blob version mismatch";
        return false;
    }
    const uint64_t key = detail::read_u64_le(blob + 8);
    if (key != expected_key) {
        error = "program binary blob cache key mismatch";
        return false;
    }
    const GlEnum format = detail::read_u32_le(blob + 16);
    const uint32_t payload_size = detail::read_u32_le(blob + 20);
    const uint32_t expected_crc = detail::read_u32_le(blob + 24);
    if (!payload_size || size_t(payload_size) != blob_size - detail::kProgramBinaryHeaderBytes) {
        error = "program binary blob payload length mismatch";
        return false;
    }
    const uint8_t *payload = blob + detail::kProgramBinaryHeaderBytes;
    if (program_binary_crc32(payload, payload_size) != expected_crc) {
        error = "program binary blob CRC32 mismatch";
        return false;
    }
    if (size_t(payload_size) > out.bytes.max_size()) {
        error = "program binary payload exceeds the host container limit";
        return false;
    }
    out.cache_key = key;
    out.binary_format = format;
    try {
        out.bytes.assign(payload, payload + payload_size);
    } catch (const std::bad_alloc &) {
        out = {};
        error = "program binary payload allocation failed";
        return false;
    }
    error.clear();
    return true;
}

inline bool extract_program_binary(const ProgramBinaryApi &api, GlUInt program, GlEnum &out_format,
                                   std::vector<uint8_t> &out_bytes, std::string &error) {
    out_format = 0;
    out_bytes.clear();
    if (!program || !program_binary_supported(api)) {
        error = "OpenGL program binary extraction is unavailable";
        return false;
    }
    GlInt length = 0;
    api.get_program_iv(program, gl_program_binary_length, &length);
    if (length <= 0) {
        error = "linked program produced no retrievable binary";
        return false;
    }
    if (size_t(length) > out_bytes.max_size()) {
        error = "OpenGL program binary exceeds the host container limit";
        return false;
    }
    try {
        out_bytes.resize(size_t(length));
    } catch (const std::bad_alloc &) {
        error = "OpenGL program binary allocation failed";
        return false;
    }
    GlSize written = 0;
    GlEnum format = 0;
    api.get_program_binary(program, GlSize(length), &written, &format, out_bytes.data());
    if (written <= 0 || written > GlSize(length)) {
        out_bytes.clear();
        error = "glGetProgramBinary returned an invalid byte count";
        return false;
    }
    out_bytes.resize(size_t(written));
    out_format = format;
    error.clear();
    return true;
}

inline GlUInt load_program_binary(const ProgramBinaryApi &api, GlEnum binary_format,
                                  const uint8_t *bytes, size_t size, std::string &error) {
    if (!bytes || !size || size > size_t(std::numeric_limits<GlSize>::max()) ||
        !program_binary_supported(api)) {
        error = "OpenGL program binary loading is unavailable";
        return 0;
    }
    const GlUInt program = api.create_program();
    if (!program) {
        error = "glCreateProgram failed while loading binary";
        return 0;
    }
    api.program_binary(program, binary_format, bytes, GlSize(size));
    GlInt linked = 0;
    api.get_program_iv(program, gl_link_status_enum, &linked);
    if (!linked) {
        api.delete_program(program);
        error = "driver rejected cached OpenGL program binary";
        return 0;
    }
    error.clear();
    return program;
}

} // namespace d3d9_gl

#undef D3D9_GL_BIN_APIENTRY
