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

namespace {

std::uint64_t mix_hash(std::uint64_t h, std::uint64_t v) noexcept {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

} // namespace

bool D3d9ProgramCache::SourceKey::operator==(const SourceKey &other) const noexcept {
    return pixel == other.pixel && variant.unbound == other.variant.unbound &&
           variant.cube == other.variant.cube && variant.volume == other.variant.volume &&
           variant.projected == other.variant.projected && variant.depth == other.variant.depth &&
           variant.alpha == other.variant.alpha &&
           variant.render_target_2d == other.variant.render_target_2d &&
           variant.raw_inputs == other.variant.raw_inputs &&
           variant.dynamic_int == other.variant.dynamic_int &&
           variant.dynamic_bool == other.variant.dynamic_bool && variant.mrt == other.variant.mrt &&
           variant.fog == other.variant.fog && variant.srgb_write == other.variant.srgb_write &&
           bytecode == other.bytecode;
}

std::size_t D3d9ProgramCache::SourceKeyHash::operator()(const SourceKey &key) const noexcept {
    std::uint64_t h = key.pixel ? 0x100000001b3ull : 0xcbf29ce484222325ull;
    h = mix_hash(h, (std::uint64_t(key.variant.unbound) << 32) | key.variant.cube);
    h = mix_hash(h, (std::uint64_t(key.variant.volume) << 32) | key.variant.projected);
    h = mix_hash(h, (std::uint64_t(key.variant.depth) << 32) | key.variant.alpha);
    h = mix_hash(h, key.variant.render_target_2d);
    h = mix_hash(h, (std::uint64_t(key.variant.raw_inputs) << 16) |
                        (key.variant.dynamic_int ? 1u : 0u) | (key.variant.dynamic_bool ? 2u : 0u) |
                        (key.variant.mrt ? 4u : 0u) | (key.variant.fog ? 8u : 0u) |
                        (key.variant.srgb_write ? 16u : 0u));
    h = mix_hash(h, key.bytecode.size());
    for (std::uint32_t word : key.bytecode)
        h = mix_hash(h, word);
    return static_cast<std::size_t>(h);
}

const shader_ir::GlslShaderSource *
D3d9ProgramCache::translate_cached(const std::vector<std::uint32_t> &bytecode, bool pixel,
                                   const shader_ir::GlslShaderVariant &variant,
                                   std::string &error) {
    SourceKey key{pixel, variant, bytecode};
    if (const auto it = sources_.find(key); it != sources_.end())
        return &it->second;
    shader_ir::GlslShaderSource translated;
    if (!shader_ir::translate_glsl_430(bytecode.data(), bytecode.size(), pixel, variant,
                                       &translated, &error))
        return nullptr;
    const auto [it, inserted] = sources_.emplace(std::move(key), std::move(translated));
    (void)inserted;
    return &it->second;
}

ProgramResult D3d9ProgramCache::get_or_create(const std::vector<std::uint32_t> &vertex_bytecode,
                                              const std::vector<std::uint32_t> &pixel_bytecode,
                                              const shader_ir::GlslShaderVariant &vertex_variant,
                                              const shader_ir::GlslShaderVariant &pixel_variant,
                                              shader_ir::GlslShaderSource *vertex_output,
                                              shader_ir::GlslShaderSource *pixel_output) {
    if (vertex_output)
        *vertex_output = {};
    if (pixel_output)
        *pixel_output = {};
    std::string error;
    const auto *vertex = translate_cached(vertex_bytecode, false, vertex_variant, error);
    if (!vertex)
        return {0, false, "vertex shader translation failed: " + error};
    const auto *pixel = translate_cached(pixel_bytecode, true, pixel_variant, error);
    if (!pixel)
        return {0, false, "pixel shader translation failed: " + error};
    auto result = programs_.get_or_create(vertex->source, pixel->source);
    if (result) {
        if (vertex_output)
            *vertex_output = *vertex;
        if (pixel_output)
            *pixel_output = *pixel;
    }
    return result;
}

} // namespace d3d9_gl
