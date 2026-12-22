#pragma once

#include "../d3d9-gl/glsl_translator.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace d3d9_deko {

// Matches one uvec4 in the UAM shader's std430 instruction buffer.
using Word = std::array<std::uint32_t, 4>;

struct ShaderProgram {
    struct FastVertex {
        std::uint32_t mode = 0, position = 0;
        std::array<std::int32_t, 4> rows{};
        std::array<std::int32_t, 11> varyings{{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}};
    } fast_vertex;
    struct FastPixel {
        std::uint32_t mode = 0, texcoord = 0, color = 0, sampler = 0;
    } fast_pixel;
    std::vector<Word> words;
    std::vector<d3d9_gl::shader_ir::GlslShaderInput> inputs;
    std::vector<std::uint32_t> float_registers;
    std::uint32_t float_limit = 0; // registers the shader can read, from its constant table
    d3d9_gl::shader_ir::Program ir;
    bool writes_depth = false;
    std::uint32_t instruction_count() const {
        return static_cast<std::uint32_t>(words.size() / 6);
    }
};

// Rejects unsupported instructions and malformed control flow before publishing
// a GPU program. The caller must not submit a draw when compilation fails.
bool compile_shader(const std::uint32_t *bytecode, std::size_t count, bool pixel,
                    ShaderProgram &out, std::string &error);
bool jit_eligible(const ShaderProgram &program, bool pixel);

} // namespace d3d9_deko
