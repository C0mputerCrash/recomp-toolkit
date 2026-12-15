#include "d3d9_program_cache.h"

namespace d3d9_gl {

D3d9ProgramCache::D3d9ProgramCache(ProgramApi api, size_t capacity) : programs_(api, capacity) {}

void D3d9ProgramCache::configure_binary_disk_cache(ProgramBinaryDiskCache *cache,
                                                   const ProgramBinaryApi *api,
                                                   std::string_view driver_vendor,
                                                   std::string_view driver_renderer,
                                                   std::string_view driver_version) {
    programs_.configure_binary_disk_cache(cache, api, driver_vendor, driver_renderer,
                                          driver_version);
}

ProgramResult D3d9ProgramCache::get_or_create(std::string_view vertex_source,
                                              std::string_view pixel_source) {
    return programs_.get_or_create(vertex_source, pixel_source);
}

ProgramResult D3d9ProgramCache::get_or_create(const std::vector<std::uint32_t> &vertex_bytecode,
                                              const std::vector<std::uint32_t> &pixel_bytecode,
                                              const shader_ir::GlslShaderVariant &vertex_variant,
                                              const shader_ir::GlslShaderVariant &pixel_variant,
                                              shader_ir::GlslShaderSource *vertex_output,
                                              shader_ir::GlslShaderSource *pixel_output) {
    shader_ir::GlslShaderSource vertex, pixel;
    std::string error;
    if (!shader_ir::translate_glsl_430(vertex_bytecode.data(), vertex_bytecode.size(), false,
                                       vertex_variant, &vertex, &error))
        return {0, false, "vertex shader translation failed: " + error};
    if (!shader_ir::translate_glsl_430(pixel_bytecode.data(), pixel_bytecode.size(), true,
                                       pixel_variant, &pixel, &error))
        return {0, false, "pixel shader translation failed: " + error};
    if (vertex_output)
        *vertex_output = vertex;
    if (pixel_output)
        *pixel_output = pixel;
    return programs_.get_or_create(vertex.source, pixel.source);
}

} // namespace d3d9_gl
