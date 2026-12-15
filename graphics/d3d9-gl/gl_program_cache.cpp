#include "gl_program_cache.h"

#include "gl_program_binary.h"
#include "gl_program_binary_disk_cache.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <vector>

namespace d3d9_gl {
namespace {

constexpr GlEnum GL_VERTEX_SHADER = 0x8B31;
constexpr GlEnum GL_FRAGMENT_SHADER = 0x8B30;
constexpr GlEnum GL_COMPILE_STATUS = 0x8B81;
constexpr GlEnum GL_LINK_STATUS = 0x8B82;
constexpr GlEnum GL_INFO_LOG_LENGTH = 0x8B84;
constexpr uint64_t FNV_OFFSET = 14695981039346656037ull;
constexpr uint64_t FNV_PRIME = 1099511628211ull;

void hash_bytes(uint64_t &hash, std::string_view bytes) {
    for (unsigned char byte : bytes) {
        hash ^= byte;
        hash *= FNV_PRIME;
    }
}

void hash_length(uint64_t &hash, size_t length) {
    for (size_t byte = 0; byte < sizeof(uint64_t); ++byte) {
        hash ^= static_cast<uint8_t>(static_cast<uint64_t>(length) >> (byte * 8));
        hash *= FNV_PRIME;
    }
}

} // namespace

bool load_program_api(GlProcResolver resolver, void *context, ProgramApi &api, std::string &error) {
    api = {};
    if (!resolver) {
        error = "OpenGL function resolver is null";
        return false;
    }
#define D3D9_GL_LOAD_PROGRAM_PROC(field, name)                                                     \
    api.field = reinterpret_cast<decltype(api.field)>(resolver(context, name));                    \
    if (!api.field) {                                                                              \
        error = std::string("missing OpenGL entry point ") + name;                                 \
        api = {};                                                                                  \
        return false;                                                                              \
    }
    D3D9_GL_LOAD_PROGRAM_PROC(create_shader, "glCreateShader")
    D3D9_GL_LOAD_PROGRAM_PROC(shader_source, "glShaderSource")
    D3D9_GL_LOAD_PROGRAM_PROC(compile_shader, "glCompileShader")
    D3D9_GL_LOAD_PROGRAM_PROC(get_shader_iv, "glGetShaderiv")
    D3D9_GL_LOAD_PROGRAM_PROC(get_shader_info_log, "glGetShaderInfoLog")
    D3D9_GL_LOAD_PROGRAM_PROC(delete_shader, "glDeleteShader")
    D3D9_GL_LOAD_PROGRAM_PROC(create_program, "glCreateProgram")
    D3D9_GL_LOAD_PROGRAM_PROC(attach_shader, "glAttachShader")
    D3D9_GL_LOAD_PROGRAM_PROC(link_program, "glLinkProgram")
    D3D9_GL_LOAD_PROGRAM_PROC(get_program_iv, "glGetProgramiv")
    D3D9_GL_LOAD_PROGRAM_PROC(get_program_info_log, "glGetProgramInfoLog")
    D3D9_GL_LOAD_PROGRAM_PROC(delete_program, "glDeleteProgram")
#undef D3D9_GL_LOAD_PROGRAM_PROC
    api.program_parameter_i = reinterpret_cast<decltype(api.program_parameter_i)>(
        resolver(context, "glProgramParameteri"));
    error.clear();
    return true;
}

ProgramCache::ProgramCache(ProgramApi api, size_t capacity) : api_(api), capacity_(capacity) {
    if (capacity_ == 0)
        throw std::invalid_argument("OpenGL program cache capacity must be nonzero");
    if (!api_.create_shader || !api_.shader_source || !api_.compile_shader || !api_.get_shader_iv ||
        !api_.get_shader_info_log || !api_.delete_shader || !api_.create_program ||
        !api_.attach_shader || !api_.link_program || !api_.get_program_iv ||
        !api_.get_program_info_log || !api_.delete_program)
        throw std::invalid_argument(
            "OpenGL program cache requires a complete GL entry-point table");
}

ProgramCache::~ProgramCache() {
    clear();
}

uint64_t ProgramCache::source_hash(std::string_view vertex_source,
                                   std::string_view fragment_source) {
    uint64_t hash = FNV_OFFSET;
    hash_length(hash, vertex_source.size());
    hash_bytes(hash, vertex_source);
    hash_length(hash, fragment_source.size());
    hash_bytes(hash, fragment_source);
    return hash;
}

std::string ProgramCache::shader_log(GlUInt shader) {
    GlInt length = 0;
    api_.get_shader_iv(shader, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1)
        return {};
    std::vector<char> buffer(static_cast<size_t>(length), '\0');
    GlSize written = 0;
    api_.get_shader_info_log(shader, length, &written, buffer.data());
    return std::string(buffer.data(), static_cast<size_t>(std::max<GlSize>(0, written)));
}

std::string ProgramCache::program_log(GlUInt program) {
    GlInt length = 0;
    api_.get_program_iv(program, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1)
        return {};
    std::vector<char> buffer(static_cast<size_t>(length), '\0');
    GlSize written = 0;
    api_.get_program_info_log(program, length, &written, buffer.data());
    return std::string(buffer.data(), static_cast<size_t>(std::max<GlSize>(0, written)));
}

GlUInt ProgramCache::compile_shader(GlEnum type, std::string_view source, std::string &error) {
    if (source.size() > static_cast<size_t>(std::numeric_limits<GlSize>::max())) {
        error = "GLSL source exceeds the GLsizei limit";
        return 0;
    }
    const GlUInt shader = api_.create_shader(type);
    if (!shader) {
        error = "glCreateShader returned zero";
        return 0;
    }
    const char *text = source.data();
    const GlInt length = static_cast<GlInt>(source.size());
    api_.shader_source(shader, 1, &text, &length);
    api_.compile_shader(shader);
    GlInt compiled = 0;
    api_.get_shader_iv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled)
        return shader;

    const std::string log = shader_log(shader);
    api_.delete_shader(shader);
    error = log.empty() ? "GLSL shader compilation failed" : log;
    return 0;
}

ProgramResult ProgramCache::get_or_create(std::string_view vertex_source,
                                          std::string_view fragment_source) {
    if (vertex_source.empty() || fragment_source.empty())
        return {0, false, "both GLSL shader stages must have source"};
    const auto cached = find(vertex_source, fragment_source);
    if (cached)
        return cached;
    binary_cache_warning_.clear();
    const uint64_t binary_key = program_binary_cache_key(
        vertex_source, fragment_source, driver_vendor_, driver_renderer_, driver_version_);
    if (binary_disk_cache_ && binary_api_ && binary_disk_cache_->enabled() &&
        program_binary_supported(*binary_api_)) {
        const auto before = binary_disk_cache_->stats();
        GlUInt loaded_program = 0;
        std::string error;
        if (binary_disk_cache_->try_load_program(*binary_api_, binary_key, loaded_program, error)) {
            const auto adopted = adopt(vertex_source, fragment_source, loaded_program);
            if (adopted)
                return adopted;
            binary_cache_warning_ = adopted.error;
        } else {
            const auto &after = binary_disk_cache_->stats();
            if (after.corrupt_rejections != before.corrupt_rejections ||
                after.oversized_rejections != before.oversized_rejections ||
                after.io_errors != before.io_errors)
                binary_cache_warning_ = error;
        }
    }
    const uint64_t hash = source_hash(vertex_source, fragment_source);

    std::string error;
    const GlUInt vertex = compile_shader(GL_VERTEX_SHADER, vertex_source, error);
    if (!vertex)
        return {0, false, "vertex shader: " + error};
    const GlUInt fragment = compile_shader(GL_FRAGMENT_SHADER, fragment_source, error);
    if (!fragment) {
        api_.delete_shader(vertex);
        return {0, false, "fragment shader: " + error};
    }

    const GlUInt program = api_.create_program();
    if (!program) {
        api_.delete_shader(vertex);
        api_.delete_shader(fragment);
        return {0, false, "glCreateProgram returned zero"};
    }
    if (api_.program_parameter_i)
        api_.program_parameter_i(program, 0x8257u, 1);
    api_.attach_shader(program, vertex);
    api_.attach_shader(program, fragment);
    api_.link_program(program);
    GlInt linked = 0;
    api_.get_program_iv(program, GL_LINK_STATUS, &linked);
    api_.delete_shader(vertex);
    api_.delete_shader(fragment);
    if (!linked) {
        const std::string log = program_log(program);
        api_.delete_program(program);
        return {0, false, log.empty() ? "OpenGL program link failed" : log};
    }

    entries_.push_front({hash, std::string(vertex_source), std::string(fragment_source), program});
    index_.emplace(hash, entries_.begin());
    while (entries_.size() > capacity_)
        erase(std::prev(entries_.end()));
    if (binary_disk_cache_ && binary_api_ && binary_disk_cache_->enabled() &&
        program_binary_supported(*binary_api_)) {
        std::string error;
        if (!binary_disk_cache_->try_store_program(*binary_api_, binary_key, program, error))
            binary_cache_warning_ = error;
    }
    return {program, false, {}};
}

ProgramResult ProgramCache::find(std::string_view vertex_source, std::string_view fragment_source) {
    if (vertex_source.empty() || fragment_source.empty())
        return {0, false, "both GLSL shader stages must have source"};
    const uint64_t hash = source_hash(vertex_source, fragment_source);
    const auto [first, last] = index_.equal_range(hash);
    for (auto it = first; it != last; ++it) {
        EntryIterator entry = it->second;
        if (entry->vertex_source == vertex_source && entry->fragment_source == fragment_source) {
            entries_.splice(entries_.begin(), entries_, entry);
            return {entry->program, true, {}};
        }
    }
    return {};
}

ProgramResult ProgramCache::adopt(std::string_view vertex_source, std::string_view fragment_source,
                                  GlUInt linked_program) {
    if (vertex_source.empty() || fragment_source.empty() || !linked_program)
        return {0, false, "linked program and shader sources must be nonempty"};
    const auto cached = find(vertex_source, fragment_source);
    if (cached) {
        if (cached.program != linked_program)
            api_.delete_program(linked_program);
        return cached;
    }
    const uint64_t hash = source_hash(vertex_source, fragment_source);
    try {
        entries_.push_front(
            {hash, std::string(vertex_source), std::string(fragment_source), linked_program});
        index_.emplace(hash, entries_.begin());
    } catch (const std::bad_alloc &) {
        if (!entries_.empty() && entries_.front().program == linked_program &&
            entries_.front().hash == hash)
            entries_.pop_front();
        api_.delete_program(linked_program);
        return {0, false, "linked program cache allocation failed"};
    }
    while (entries_.size() > capacity_)
        erase(std::prev(entries_.end()));
    return {linked_program, true, {}};
}

void ProgramCache::configure_binary_disk_cache(ProgramBinaryDiskCache *cache,
                                               const ProgramBinaryApi *api,
                                               std::string_view driver_vendor,
                                               std::string_view driver_renderer,
                                               std::string_view driver_version) {
    binary_disk_cache_ = cache;
    binary_api_ = api;
    driver_vendor_.assign(driver_vendor);
    driver_renderer_.assign(driver_renderer);
    driver_version_.assign(driver_version);
    if (api && !api_.program_parameter_i)
        api_.program_parameter_i = api->program_parameter_i;
    binary_cache_warning_.clear();
}

void ProgramCache::erase(EntryIterator entry) {
    const auto [first, last] = index_.equal_range(entry->hash);
    for (auto it = first; it != last; ++it) {
        if (it->second == entry) {
            index_.erase(it);
            break;
        }
    }
    api_.delete_program(entry->program);
    entries_.erase(entry);
}

void ProgramCache::clear() {
    for (const Entry &entry : entries_)
        api_.delete_program(entry.program);
    entries_.clear();
    index_.clear();
}

void ProgramCache::forget_context_objects() noexcept {
    entries_.clear();
    index_.clear();
}

} // namespace d3d9_gl
