#pragma once

#include "shader_ir.h"

#include <cstdint>
#include <string>
#include <vector>

namespace d3d9_gl::shader_ir {

// Sampler masks are indexed by GL texture unit: pixel sampler n uses unit n,
// vertex sampler n (D3DVERTEXTEXTURESAMPLER0 + n) uses unit 16 + n.
constexpr std::uint32_t kGlslVertexSamplerUnit = 16;
constexpr std::uint32_t kGlslSamplerUnits = 20;

struct GlslShaderVariant {
    std::uint32_t unbound = 0, cube = 0, volume = 0, projected = 0, depth = 0, alpha = 0;
    // GPU render targets have bottom-up GL storage, unlike uploaded D3D rows.
    std::uint32_t render_target_2d = 0;
    std::uint16_t raw_inputs = 0;
    bool dynamic_int = false, dynamic_bool = false, mrt = false, fog = false, srgb_write = false;
};

struct GlslShaderInput {
    std::uint32_t usage = 0, usage_index = 0, register_index = 0;
};

struct GlslShaderSource {
    bool pixel = false, uses_vpos = false, uses_viewport_size = false;
    std::vector<GlslShaderInput> inputs;
    std::uint32_t sampled_stages = 0, bound_stages = 0, cube_stages = 0;
    std::uint32_t volume_stages = 0, depth_stages = 0;
    std::string source;
};

bool translate_glsl_430(const Program &program, const GlslShaderVariant &variant,
                        GlslShaderSource *output, std::string *error);
bool translate_glsl_430(const std::uint32_t *words, std::size_t word_count, bool pixel,
                        const GlslShaderVariant &variant, GlslShaderSource *output,
                        std::string *error);

} // namespace d3d9_gl::shader_ir
