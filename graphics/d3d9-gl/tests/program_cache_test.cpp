#include "../gl_program_binary.h"
#include "../gl_program_binary_disk_cache.h"
#include "../gl_program_cache.h"
#include "../d3d9_program_cache.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct FakeGl {
    uint32_t next_handle = 1;
    uint32_t shader_creates = 0;
    uint32_t program_creates = 0;
    uint32_t shader_deletes = 0;
    uint32_t program_deletes = 0;
    bool compile_ok = true;
    bool link_ok = true;
};

FakeGl fake;

uint32_t create_shader(uint32_t) {
    ++fake.shader_creates;
    return fake.next_handle++;
}
void shader_source(uint32_t, int32_t, const char *const *, const int32_t *) {}
void compile_shader(uint32_t) {}
void get_shader_iv(uint32_t, uint32_t pname, int32_t *value) {
    *value = pname == 0x8B81 ? fake.compile_ok : (pname == 0x8B84 ? 64 : 1);
}
void get_shader_info_log(uint32_t, int32_t, int32_t *length, char *log) {
    constexpr char message[] = "test shader compile error";
    std::memcpy(log, message, sizeof(message));
    *length = sizeof(message) - 1;
}
void delete_shader(uint32_t) {
    ++fake.shader_deletes;
}
uint32_t create_program() {
    ++fake.program_creates;
    return fake.next_handle++;
}
void attach_shader(uint32_t, uint32_t) {}
void link_program(uint32_t) {}
void get_program_iv(uint32_t, uint32_t pname, int32_t *value) {
    *value = pname == 0x8B82 ? fake.link_ok : (pname == 0x8B84 ? 64 : 1);
}
void get_program_info_log(uint32_t, int32_t, int32_t *length, char *log) {
    constexpr char message[] = "test program link error";
    std::memcpy(log, message, sizeof(message));
    *length = sizeof(message) - 1;
}
void delete_program(uint32_t) {
    ++fake.program_deletes;
}

d3d9_gl::ProgramApi api() {
    return {create_shader,       shader_source,  compile_shader,       get_shader_iv,
            get_shader_info_log, delete_shader,  create_program,       attach_shader,
            link_program,        get_program_iv, get_program_info_log, delete_program};
}

void cache_hit_reuses_the_linked_program() {
    fake = {};
    d3d9_gl::ProgramCache cache(api());
    const auto first = cache.get_or_create("vertex", "fragment");
    const auto second = cache.get_or_create("vertex", "fragment");
    assert(first && !first.cache_hit);
    assert(second && second.cache_hit && second.program == first.program);
    assert(fake.shader_creates == 2 && fake.program_creates == 1);
    assert(cache.size() == 1);
    cache.clear();
    assert(fake.program_deletes == 1 && cache.size() == 0);
}

void cache_evicts_least_recently_used_programs() {
    fake = {};
    d3d9_gl::ProgramCache cache(api(), 2);
    const auto first = cache.get_or_create("v1", "p1");
    cache.get_or_create("v2", "p2");
    assert(cache.get_or_create("v1", "p1").cache_hit);
    cache.get_or_create("v3", "p3");
    assert(fake.program_deletes == 1 && cache.size() == 2);
    assert(cache.get_or_create("v1", "p1").cache_hit);
    assert(!cache.get_or_create("v2", "p2").cache_hit);
    assert(first.program != 0);
}

void shader_and_link_failures_are_reported_without_caching() {
    fake = {};
    d3d9_gl::ProgramCache cache(api());
    fake.compile_ok = false;
    const auto shader_failure = cache.get_or_create("vertex", "fragment");
    assert(!shader_failure &&
           shader_failure.error.find("test shader compile error") != std::string::npos);
    assert(cache.size() == 0 && fake.shader_deletes == 1);

    fake.compile_ok = true;
    fake.link_ok = false;
    const auto link_failure = cache.get_or_create("vertex", "fragment");
    assert(!link_failure &&
           link_failure.error.find("test program link error") != std::string::npos);
    assert(cache.size() == 0 && fake.shader_deletes == 3 && fake.program_deletes == 1);
}

void empty_sources_are_rejected_before_gl_calls() {
    fake = {};
    d3d9_gl::ProgramCache cache(api());
    const auto result = cache.get_or_create("", "fragment");
    assert(!result && result.error.find("both GLSL shader stages") != std::string::npos);
    assert(fake.shader_creates == 0 && fake.program_creates == 0);
}

void missing_program_proc_is_reported() {
    d3d9_gl::ProgramApi loaded{};
    std::string error;
    assert(!d3d9_gl::load_program_api(nullptr, nullptr, loaded, error));
    assert(error.find("resolver is null") != std::string::npos);
    assert(!loaded.create_shader);
}

struct FakeBinaryGl {
    d3d9_gl::GlInt num_formats = 1;
    d3d9_gl::GlEnum stored_format = 0x9999u;
    std::vector<uint8_t> stored_bytes{0x10, 0x20, 0x30, 0x40, 0x50};
    bool accept_binary = true;
    d3d9_gl::GlUInt next_program = 500;
    int deletes = 0;
    int retrievable_hints = 0;
} g_bin;

#if defined(_WIN32)
#define TEST_BIN_CALL __stdcall
#else
#define TEST_BIN_CALL
#endif

void TEST_BIN_CALL bin_get_integer_v(d3d9_gl::GlEnum pname, d3d9_gl::GlInt *out) {
    if (pname == d3d9_gl::gl_num_program_binary_formats && out)
        *out = g_bin.num_formats;
}
void TEST_BIN_CALL bin_program_parameter_i(d3d9_gl::GlUInt, d3d9_gl::GlEnum pname,
                                           d3d9_gl::GlInt value) {
    if (pname == d3d9_gl::gl_program_binary_retrievable_hint && value == 1)
        ++g_bin.retrievable_hints;
}
void TEST_BIN_CALL bin_get_program_iv(d3d9_gl::GlUInt, d3d9_gl::GlEnum pname, d3d9_gl::GlInt *out) {
    if (!out)
        return;
    if (pname == d3d9_gl::gl_program_binary_length)
        *out = d3d9_gl::GlInt(g_bin.stored_bytes.size());
    else if (pname == d3d9_gl::gl_link_status_enum)
        *out = g_bin.accept_binary ? 1 : 0;
}
void TEST_BIN_CALL bin_get_program_binary(d3d9_gl::GlUInt, d3d9_gl::GlSize buf_size,
                                          d3d9_gl::GlSize *length, d3d9_gl::GlEnum *format,
                                          void *binary) {
    const size_t n = std::min(size_t(buf_size), g_bin.stored_bytes.size());
    std::memcpy(binary, g_bin.stored_bytes.data(), n);
    if (length)
        *length = d3d9_gl::GlSize(n);
    if (format)
        *format = g_bin.stored_format;
}
void TEST_BIN_CALL bin_program_binary(d3d9_gl::GlUInt, d3d9_gl::GlEnum format, const void *data,
                                      d3d9_gl::GlSize length) {
    if (format != g_bin.stored_format || size_t(length) != g_bin.stored_bytes.size() ||
        std::memcmp(data, g_bin.stored_bytes.data(), size_t(length)) != 0)
        g_bin.accept_binary = false;
}
d3d9_gl::GlUInt TEST_BIN_CALL bin_create_program() {
    return g_bin.next_program++;
}
void TEST_BIN_CALL bin_delete_program(d3d9_gl::GlUInt) {
    ++g_bin.deletes;
}

void program_binary_roundtrip_and_integrity() {
    using namespace d3d9_gl;
    g_bin = {};
    ProgramBinaryApi bin_api{bin_get_integer_v,      bin_program_parameter_i, bin_get_program_iv,
                             bin_get_program_binary, bin_program_binary,      bin_create_program,
                             bin_delete_program};
    assert(program_binary_supported(bin_api));
    mark_program_binary_retrievable(bin_api, 42);
    assert(g_bin.retrievable_hints == 1);

    const uint64_t key1 = program_binary_cache_key("vs", "ps", "Mesa", "NV12B", "4.3 Mesa 24.0");
    const uint64_t key2 = program_binary_cache_key("vs", "ps", "Mesa", "NV12B", "4.3 Mesa 24.1");
    assert(key1 != key2);

    GlEnum fmt = 0;
    std::vector<uint8_t> raw;
    std::string error;
    assert(extract_program_binary(bin_api, 42, fmt, raw, error));
    assert(fmt == 0x9999u && raw == g_bin.stored_bytes);

    std::vector<uint8_t> encoded;
    assert(encode_program_binary_blob(key1, fmt, raw.data(), raw.size(), encoded));

    ProgramBinaryBlob decoded;
    assert(decode_program_binary_blob(encoded.data(), encoded.size(), key1, decoded, error));
    assert(decoded.binary_format == fmt && decoded.bytes == raw);

    assert(!decode_program_binary_blob(encoded.data(), encoded.size(), key2, decoded, error));
    assert(error.find("cache key") != std::string::npos);

    encoded.back() ^= 0x01u;
    assert(!decode_program_binary_blob(encoded.data(), encoded.size(), key1, decoded, error));
    assert(error.find("CRC32") != std::string::npos);
    encoded.back() ^= 0x01u;

    const GlUInt prog = load_program_binary(bin_api, fmt, raw.data(), raw.size(), error);
    assert(prog == 500 && g_bin.deletes == 0);

    g_bin.accept_binary = false;
    assert(load_program_binary(bin_api, fmt, raw.data(), raw.size(), error) == 0);
    assert(g_bin.deletes == 1);

    g_bin.num_formats = 0;
    assert(!program_binary_supported(bin_api));
    assert(!extract_program_binary(bin_api, 42, fmt, raw, error));
}

struct FakeFs {
    std::unordered_map<std::string, std::vector<uint8_t>> files;
    int removes = 0;
};

bool fake_read_file(void *u, const std::string &path, size_t max_bytes, std::vector<uint8_t> &out,
                    bool &not_found, bool &too_large) {
    auto &fs = *static_cast<FakeFs *>(u);
    auto it = fs.files.find(path);
    if (it == fs.files.end()) {
        not_found = true;
        return false;
    }
    if (it->second.size() > max_bytes) {
        too_large = true;
        return false;
    }
    out = it->second;
    return true;
}

bool fake_write_replace(void *u, const std::string &path, const uint8_t *data, size_t size) {
    auto &fs = *static_cast<FakeFs *>(u);
    fs.files[path].assign(data, data + size);
    return true;
}

void fake_remove(void *u, const std::string &path) {
    auto &fs = *static_cast<FakeFs *>(u);
    if (fs.files.erase(path) > 0)
        ++fs.removes;
}

void program_binary_disk_cache_lifecycle() {
    using namespace d3d9_gl;
    g_bin = {};
    FakeFs fs;
    ProgramBinaryFileOps ops{fake_read_file, fake_write_replace, fake_remove, &fs};
    ProgramBinaryDiskCache cache({"cache_dir", 1024, 2}, ops);
    ProgramBinaryApi bin_api{bin_get_integer_v,      bin_program_parameter_i, bin_get_program_iv,
                             bin_get_program_binary, bin_program_binary,      bin_create_program,
                             bin_delete_program};

    const uint64_t key = program_binary_cache_key("vs_a", "ps_a", "Mesa", "NV12B", "4.3 Mesa 24.0");
    std::string error;
    GlUInt loaded_prog = 0;
    assert(!cache.try_load_program(bin_api, key, loaded_prog, error));
    assert(cache.stats().misses == 1);

    assert(cache.try_store_program(bin_api, key, 42, error));
    assert(cache.stats().stores == 1 && fs.files.size() == 1);

    assert(cache.try_load_program(bin_api, key, loaded_prog, error));
    assert(loaded_prog == 500 && cache.stats().hits == 1);

    // Corrupting the on-disk blob rejects it and removes the bad file.
    fs.files[cache.blob_path(key)].back() ^= 0xffu;
    assert(!cache.try_load_program(bin_api, key, loaded_prog, error));
    assert(cache.stats().corrupt_rejections == 1 && fs.removes == 1 && fs.files.empty());

    // Driver rejection of a valid blob cleans up the stale file.
    assert(cache.try_store_program(bin_api, key, 42, error));
    g_bin.accept_binary = false;
    assert(!cache.try_load_program(bin_api, key, loaded_prog, error));
    assert(fs.files.empty() && g_bin.deletes == 1);

    // Entry cap is enforced.
    g_bin.accept_binary = true;
    assert(cache.try_store_program(bin_api, key + 1, 42, error));
    assert(!cache.try_store_program(bin_api, key + 2, 42, error));
}

void native_shader_ir_flows_through_program_and_binary_caches() {
    using namespace d3d9_gl;
    constexpr std::uint32_t param = 0x80000000u;
    constexpr std::uint32_t identity = 0x00e40000u;
    const auto dst = [=](std::uint32_t type, std::uint32_t index) {
        return param | (index & 0x7ffu) | ((type & 7u) << 28) | ((type & 0x18u) << 8) | (15u << 16);
    };
    const auto src = [=](std::uint32_t type, std::uint32_t index) {
        return param | (index & 0x7ffu) | ((type & 7u) << 28) | ((type & 0x18u) << 8) | identity;
    };
    const std::vector<std::uint32_t> vertex{0xfffe0200u, (2u << 24) | 31u, 0,
                                            dst(1, 0),   (2u << 24) | 1u,  dst(4, 0),
                                            src(1, 0),   0x0000ffffu};
    const std::vector<std::uint32_t> pixel{0xffff0200u, (2u << 24) | 1u, dst(8, 0), src(2, 0),
                                           0x0000ffffu};

    fake = {};
    g_bin = {};
    FakeFs fs;
    ProgramBinaryFileOps file_ops{fake_read_file, fake_write_replace, fake_remove, &fs};
    ProgramBinaryDiskCache disk_cache({"native-only-cache", 1024, 8}, file_ops);
    ProgramBinaryApi binaries{bin_get_integer_v,      bin_program_parameter_i, bin_get_program_iv,
                              bin_get_program_binary, bin_program_binary,      bin_create_program,
                              bin_delete_program};
    shader_ir::GlslShaderVariant vertex_variant, pixel_variant;
    shader_ir::GlslShaderSource translated_vertex, translated_pixel;
    GlUInt first_program = 0;
    {
        D3d9ProgramCache programs(api());
        programs.configure_binary_disk_cache(&disk_cache, &binaries, "Mesa", "test GPU", "4.3");
        const auto first = programs.get_or_create(vertex, pixel, vertex_variant, pixel_variant,
                                                  &translated_vertex, &translated_pixel);
        assert(first && !first.cache_hit);
        first_program = first.program;
        assert(translated_vertex.source.rfind("#version 430 core", 0) == 0);
        assert(translated_pixel.source.rfind("#version 430 core", 0) == 0);
        assert(translated_vertex.inputs.size() == 1);
        assert(programs.size() == 1 && disk_cache.stats().stores == 1 && fs.files.size() == 1);
        assert(programs.get_or_create(vertex, pixel, vertex_variant, pixel_variant).cache_hit);
    }

    fake = {};
    g_bin = {};
    {
        D3d9ProgramCache programs(api());
        programs.configure_binary_disk_cache(&disk_cache, &binaries, "Mesa", "test GPU", "4.3");
        const auto restored = programs.get_or_create(vertex, pixel, vertex_variant, pixel_variant);
        assert(restored && restored.cache_hit && restored.program == 500);
        assert(fake.shader_creates == 0 && fake.program_creates == 0);
        assert(programs.size() == 1 && disk_cache.stats().hits == 1);
        const auto memory_hit =
            programs.get_or_create(vertex, pixel, vertex_variant, pixel_variant);
        assert(memory_hit.cache_hit && memory_hit.program == restored.program);
        assert(g_bin.next_program == 501);
    }

    fake = {};
    D3d9ProgramCache rejects_invalid_shader(api());
    const auto invalid =
        rejects_invalid_shader.get_or_create({}, pixel, vertex_variant, pixel_variant);
    assert(!invalid && invalid.error.find("vertex shader translation failed") != std::string::npos);
    assert(fake.shader_creates == 0 && fake.program_creates == 0);
    assert(first_program != 0);
}

} // namespace

int main() {
    cache_hit_reuses_the_linked_program();
    cache_evicts_least_recently_used_programs();
    shader_and_link_failures_are_reported_without_caching();
    empty_sources_are_rejected_before_gl_calls();
    missing_program_proc_is_reported();
    program_binary_roundtrip_and_integrity();
    program_binary_disk_cache_lifecycle();
    native_shader_ir_flows_through_program_and_binary_caches();
}
