#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>

#if defined(_WIN32)
#define D3D9_GL_APIENTRY __stdcall
#else
#define D3D9_GL_APIENTRY
#endif

namespace d3d9_gl {

class ProgramBinaryDiskCache;
struct ProgramBinaryApi;

using GlEnum = uint32_t;
using GlUInt = uint32_t;
using GlInt = int32_t;
using GlSize = int32_t;

struct ProgramApi {
    GlUInt(D3D9_GL_APIENTRY *create_shader)(GlEnum) = nullptr;
    void(D3D9_GL_APIENTRY *shader_source)(GlUInt, GlSize, const char *const *,
                                          const GlInt *) = nullptr;
    void(D3D9_GL_APIENTRY *compile_shader)(GlUInt) = nullptr;
    void(D3D9_GL_APIENTRY *get_shader_iv)(GlUInt, GlEnum, GlInt *) = nullptr;
    void(D3D9_GL_APIENTRY *get_shader_info_log)(GlUInt, GlSize, GlSize *, char *) = nullptr;
    void(D3D9_GL_APIENTRY *delete_shader)(GlUInt) = nullptr;
    GlUInt(D3D9_GL_APIENTRY *create_program)() = nullptr;
    void(D3D9_GL_APIENTRY *attach_shader)(GlUInt, GlUInt) = nullptr;
    void(D3D9_GL_APIENTRY *link_program)(GlUInt) = nullptr;
    void(D3D9_GL_APIENTRY *get_program_iv)(GlUInt, GlEnum, GlInt *) = nullptr;
    void(D3D9_GL_APIENTRY *get_program_info_log)(GlUInt, GlSize, GlSize *, char *) = nullptr;
    void(D3D9_GL_APIENTRY *delete_program)(GlUInt) = nullptr;
    void(D3D9_GL_APIENTRY *program_parameter_i)(GlUInt, GlEnum, GlInt) = nullptr;
};

using GlProcResolver = void *(*)(void *context, const char *name);

bool load_program_api(GlProcResolver resolver, void *context, ProgramApi &api, std::string &error);

struct ProgramResult {
    GlUInt program = 0;
    bool cache_hit = false;
    std::string error;

    explicit operator bool() const {
        return program != 0;
    }
};

// Owns linked GL programs. Call clear() while the owning GL context is current.
// The cache stores linked programs in memory and never reads or writes GL binaries.
class ProgramCache {
  public:
    explicit ProgramCache(ProgramApi api, size_t capacity = 256);
    ~ProgramCache();

    ProgramCache(const ProgramCache &) = delete;
    ProgramCache &operator=(const ProgramCache &) = delete;
    ProgramCache(ProgramCache &&) = delete;
    ProgramCache &operator=(ProgramCache &&) = delete;

    ProgramResult get_or_create(std::string_view vertex_source, std::string_view fragment_source);
    ProgramResult find(std::string_view vertex_source, std::string_view fragment_source);
    ProgramResult adopt(std::string_view vertex_source, std::string_view fragment_source,
                        GlUInt linked_program);
    void configure_binary_disk_cache(ProgramBinaryDiskCache *cache, const ProgramBinaryApi *api,
                                     std::string_view driver_vendor,
                                     std::string_view driver_renderer,
                                     std::string_view driver_version);
    void clear();
    void forget_context_objects() noexcept;
    size_t size() const {
        return entries_.size();
    }
    const std::string &binary_cache_warning() const {
        return binary_cache_warning_;
    }

  private:
    struct Entry {
        uint64_t hash;
        std::string vertex_source;
        std::string fragment_source;
        GlUInt program;
    };

    using EntryList = std::list<Entry>;
    using EntryIterator = EntryList::iterator;

    ProgramApi api_;
    size_t capacity_;
    EntryList entries_;
    std::unordered_multimap<uint64_t, EntryIterator> index_;
    ProgramBinaryDiskCache *binary_disk_cache_ = nullptr;
    const ProgramBinaryApi *binary_api_ = nullptr;
    std::string driver_vendor_, driver_renderer_, driver_version_, binary_cache_warning_;

    static uint64_t source_hash(std::string_view vertex_source, std::string_view fragment_source);
    GlUInt compile_shader(GlEnum type, std::string_view source, std::string &error);
    std::string shader_log(GlUInt shader);
    std::string program_log(GlUInt program);
    void erase(EntryIterator entry);
};

} // namespace d3d9_gl

#undef D3D9_GL_APIENTRY
