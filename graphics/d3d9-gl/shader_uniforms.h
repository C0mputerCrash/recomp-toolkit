#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace d3d9_gl {

enum class ShaderUniformBinding : uint32_t {
    vertex_float = 0,
    vertex_parameters = 1,
    vertex_int = 2,
    vertex_bool = 3,
    pixel_float = 4,
    pixel_parameters = 5,
    pixel_int = 6,
    pixel_bool = 7,
};

struct ShaderRasterParameters {
    uint32_t viewport_width = 0, viewport_height = 0;
    uint32_t alpha_test_enabled = 0, alpha_ref = 0, alpha_func = 8;
    uint32_t fog_mode = 0, fog_enabled = 0, fog_color = 0;
    uint32_t fog_start = 0, fog_end = 0, fog_density = 0, srgb_write = 0;
    std::array<uint32_t, 16> sampler_lod_bias{};
};

struct ShaderUniformInput {
    const float *vertex_float = nullptr;
    size_t vertex_float_count = 0;
    const float *pixel_float = nullptr;
    size_t pixel_float_count = 0;
    const int32_t *vertex_int = nullptr;
    size_t vertex_int_count = 0;
    const int32_t *pixel_int = nullptr;
    size_t pixel_int_count = 0;
    const uint32_t *vertex_bool = nullptr;
    size_t vertex_bool_count = 0;
    const uint32_t *pixel_bool = nullptr;
    size_t pixel_bool_count = 0;
    ShaderRasterParameters raster;
};

struct ShaderUniformBlocks {
    std::array<float, 256 * 4> vertex_float{};
    std::array<float, 224 * 4> pixel_float{};
    std::array<int32_t, 16 * 4> vertex_int{};
    std::array<int32_t, 16 * 4> pixel_int{};
    std::array<uint32_t, 16> vertex_bool{};
    std::array<uint32_t, 16> pixel_bool{};
    std::array<uint8_t, 272> vertex_parameters{};
    std::array<uint8_t, 112> pixel_parameters{};

    const void *data(uint32_t binding) const {
        switch (static_cast<ShaderUniformBinding>(binding)) {
        case ShaderUniformBinding::vertex_float:
            return vertex_float.data();
        case ShaderUniformBinding::vertex_parameters:
            return vertex_parameters.data();
        case ShaderUniformBinding::vertex_int:
            return vertex_int.data();
        case ShaderUniformBinding::vertex_bool:
            return vertex_bool.data();
        case ShaderUniformBinding::pixel_float:
            return pixel_float.data();
        case ShaderUniformBinding::pixel_parameters:
            return pixel_parameters.data();
        case ShaderUniformBinding::pixel_int:
            return pixel_int.data();
        case ShaderUniformBinding::pixel_bool:
            return pixel_bool.data();
        }
        return nullptr;
    }

    size_t size(uint32_t binding) const {
        switch (static_cast<ShaderUniformBinding>(binding)) {
        case ShaderUniformBinding::vertex_float:
            return sizeof(vertex_float);
        case ShaderUniformBinding::vertex_parameters:
            return sizeof(vertex_parameters);
        case ShaderUniformBinding::vertex_int:
            return sizeof(vertex_int);
        case ShaderUniformBinding::vertex_bool:
            return sizeof(vertex_bool);
        case ShaderUniformBinding::pixel_float:
            return sizeof(pixel_float);
        case ShaderUniformBinding::pixel_parameters:
            return sizeof(pixel_parameters);
        case ShaderUniformBinding::pixel_int:
            return sizeof(pixel_int);
        case ShaderUniformBinding::pixel_bool:
            return sizeof(pixel_bool);
        }
        return 0;
    }
};

inline bool build_shader_uniform_blocks(const ShaderUniformInput &input, ShaderUniformBlocks &out,
                                        std::string &error) {
    if (input.vertex_float_count != out.vertex_float.size() || !input.vertex_float ||
        input.pixel_float_count != out.pixel_float.size() || !input.pixel_float ||
        input.vertex_int_count != out.vertex_int.size() || !input.vertex_int ||
        input.pixel_int_count != out.pixel_int.size() || !input.pixel_int ||
        input.vertex_bool_count != out.vertex_bool.size() || !input.vertex_bool ||
        input.pixel_bool_count != out.pixel_bool.size() || !input.pixel_bool) {
        error = "D3D9 shader constants do not match the GLSL uniform block layouts";
        return false;
    }
    if (!input.raster.viewport_width || !input.raster.viewport_height ||
        input.raster.alpha_test_enabled > 1 || input.raster.fog_enabled > 1 ||
        input.raster.srgb_write > 1 || input.raster.alpha_func < 1 || input.raster.alpha_func > 8) {
        error = "D3D9 raster parameters are outside the translated shader interface";
        return false;
    }

    ShaderUniformBlocks blocks{};
    std::memcpy(blocks.vertex_float.data(), input.vertex_float, sizeof(blocks.vertex_float));
    std::memcpy(blocks.pixel_float.data(), input.pixel_float, sizeof(blocks.pixel_float));
    std::memcpy(blocks.vertex_int.data(), input.vertex_int, sizeof(blocks.vertex_int));
    std::memcpy(blocks.pixel_int.data(), input.pixel_int, sizeof(blocks.pixel_int));
    std::memcpy(blocks.vertex_bool.data(), input.vertex_bool, sizeof(blocks.vertex_bool));
    std::memcpy(blocks.pixel_bool.data(), input.pixel_bool, sizeof(blocks.pixel_bool));

    std::array<float, 68> vertex_parameters{};
    vertex_parameters[0] = 1.0f / static_cast<float>(input.raster.viewport_width);
    vertex_parameters[1] = -1.0f / static_cast<float>(input.raster.viewport_height);
    for (size_t i = 4; i < vertex_parameters.size(); ++i)
        vertex_parameters[i] = 1.0f;
    std::memcpy(blocks.vertex_parameters.data(), vertex_parameters.data(),
                sizeof(blocks.vertex_parameters));

    const auto color = input.raster.fog_color;
    const std::array<uint32_t, 12> raster_words = {
        0,
        input.raster.alpha_test_enabled ? input.raster.alpha_func : 8,
        input.raster.fog_mode,
        input.raster.fog_enabled,
        0,
        0,
        0,
        0,
        input.raster.fog_start,
        input.raster.fog_end,
        input.raster.fog_density,
        0};
    std::memcpy(blocks.pixel_parameters.data(), raster_words.data(), 16);
    const std::array<float, 4> fog_color = {static_cast<float>((color >> 16) & 0xff) / 255.0f,
                                            static_cast<float>((color >> 8) & 0xff) / 255.0f,
                                            static_cast<float>(color & 0xff) / 255.0f,
                                            static_cast<float>((color >> 24) & 0xff) / 255.0f};
    std::memcpy(blocks.pixel_parameters.data() + 16, fog_color.data(), sizeof(fog_color));
    std::memcpy(blocks.pixel_parameters.data() + 32, &input.raster.fog_start, 4);
    std::memcpy(blocks.pixel_parameters.data() + 36, &input.raster.fog_end, 4);
    std::memcpy(blocks.pixel_parameters.data() + 40, &input.raster.fog_density, 4);
    const float srgb_write = input.raster.srgb_write ? 1.0f : 0.0f;
    std::memcpy(blocks.pixel_parameters.data() + 44, &srgb_write, 4);
    std::memcpy(blocks.pixel_parameters.data() + 48, input.raster.sampler_lod_bias.data(),
                sizeof(input.raster.sampler_lod_bias));

    const uint32_t alpha_ref = input.raster.alpha_ref > 255 ? 255 : input.raster.alpha_ref;
    const float alpha_ref_float = static_cast<float>(alpha_ref) / 255.0f;
    std::memcpy(blocks.pixel_parameters.data(), &alpha_ref_float, sizeof(alpha_ref_float));
    out = blocks;
    error.clear();
    return true;
}

} // namespace d3d9_gl
