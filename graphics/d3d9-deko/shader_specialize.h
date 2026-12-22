#pragma once

#include "shader_program.h"

namespace d3d9_deko {

// Draw state compiled into a pixel shader instead of being tested per pixel.
// Fog, sRGB output, point sprites and unbound textures use the generic shader.
struct PixelState {
    std::uint16_t shadow_slots = 0; // 2D samplers that read a depth texture
    std::uint8_t alpha_func = 0;    // D3DCMPFUNC, or zero without an alpha test
    std::uint8_t outputs = 1;       // number of bound color targets
};

constexpr std::uint32_t pixel_state_key(const PixelState &state) {
    return state.shadow_slots | std::uint32_t(state.alpha_func) << 16 |
           std::uint32_t(state.outputs) << 20;
}

struct PixelSamplers {
    std::uint16_t cube = 0, volume = 0;
    std::uint16_t projected = 0; // 2D slots only sampled with projection
};

std::string specialize(const ShaderProgram &program, bool pixel, const char *common,
                       const char *vertex, const char *fragment);
std::string specialize_pixel_state(const ShaderProgram &program, const PixelState &state);
PixelSamplers pixel_samplers(const ShaderProgram &program);

} // namespace d3d9_deko
