#pragma once

#include "gl_program_binary_disk_cache.h"
#include "gl_program_cache.h"
#include "glsl_translator.h"

#include <string>
#include <vector>

namespace d3d9_gl {

class D3d9ProgramCache {
  public:
    explicit D3d9ProgramCache(ProgramApi api, size_t capacity = 256);
    void configure_binary_disk_cache(ProgramBinaryDiskCache *cache, const ProgramBinaryApi *api,
                                     std::string_view driver_vendor,
                                     std::string_view driver_renderer,
                                     std::string_view driver_version);
    ProgramResult get_or_create(std::string_view vertex_source, std::string_view pixel_source);
    ProgramResult get_or_create(const std::vector<std::uint32_t> &vertex_bytecode,
                                const std::vector<std::uint32_t> &pixel_bytecode,
                                const shader_ir::GlslShaderVariant &vertex_variant,
                                const shader_ir::GlslShaderVariant &pixel_variant,
                                shader_ir::GlslShaderSource *vertex_output = nullptr,
                                shader_ir::GlslShaderSource *pixel_output = nullptr);
    void clear() {
        programs_.clear();
    }
    void forget_context_objects() noexcept {
        programs_.forget_context_objects();
    }
    size_t size() const {
        return programs_.size();
    }
    const std::string &binary_cache_warning() const {
        return programs_.binary_cache_warning();
    }

  private:
    ProgramCache programs_;
};

} // namespace d3d9_gl
