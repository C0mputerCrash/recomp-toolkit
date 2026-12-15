#pragma once

#include "draw_submission.h"

namespace d3d9_gl {

namespace detail {

template <class Input>
auto shader_input_register(const Input &input, int) -> decltype(input.shader_register) {
    return input.shader_register;
}

template <class Input>
auto shader_input_register(const Input &input, long) -> decltype(input.register_index) {
    return input.register_index;
}

} // namespace detail

// The bridge and native IR name the explicit GLSL location differently.
struct ShaderVertexInput {
    uint32_t usage, usage_index, shader_register;
};

enum class ShaderVertexResult {
    ok,
    invalid_shader_input,
    invalid_vertex_plan,
    missing_input,
};

struct ShaderVertexPlan {
    VertexPlan vertices;
    std::array<uint32_t, 16> locations{};

    int32_t location_for(uint8_t usage, uint8_t usage_index) const {
        for (size_t i = 0; i < vertices.count; ++i)
            if (vertices.attributes[i].usage == usage &&
                vertices.attributes[i].usage_index == usage_index)
                return int32_t(locations[i]);
        return -1;
    }
};

// Input may be ShaderVertexInput or the generated CXX D3d9GlslInput.
// Filter unused, already validated declaration elements. Do not invent
// missing shader inputs or use declaration order as a location fallback.
// On failure the output plan is unchanged.
template <class Input>
ShaderVertexResult bind_shader_inputs(const VertexPlan &vertices, const Input *inputs,
                                      size_t input_count, ShaderVertexPlan &out) {
    if (vertices.count > vertices.attributes.size() || !vertices.instances)
        return ShaderVertexResult::invalid_vertex_plan;
    if (input_count > 16 || (input_count && !inputs))
        return ShaderVertexResult::invalid_shader_input;
    for (size_t i = 0; i < vertices.count; ++i) {
        const auto &a = vertices.attributes[i];
        if (a.usage > 13 || a.usage_index > 15)
            return ShaderVertexResult::invalid_vertex_plan;
        for (size_t j = 0; j < i; ++j)
            if (a.usage == vertices.attributes[j].usage &&
                a.usage_index == vertices.attributes[j].usage_index)
                return ShaderVertexResult::invalid_vertex_plan;
    }
    ShaderVertexPlan p;
    p.vertices.instances = vertices.instances;
    for (size_t i = 0; i < input_count; ++i) {
        const auto &input = inputs[i];
        const auto location = detail::shader_input_register(input, 0);
        if (input.usage > 13 || input.usage_index > 15 || location >= 16)
            return ShaderVertexResult::invalid_shader_input;
        for (size_t j = 0; j < i; ++j)
            if (location == detail::shader_input_register(inputs[j], 0) ||
                (input.usage == inputs[j].usage && input.usage_index == inputs[j].usage_index))
                return ShaderVertexResult::invalid_shader_input;
        const Attribute *found = nullptr;
        for (size_t j = 0; j < vertices.count; ++j) {
            const auto &a = vertices.attributes[j];
            if (a.usage == input.usage && a.usage_index == input.usage_index) {
                found = &a;
                break;
            }
        }
        if (!found)
            return ShaderVertexResult::missing_input;
        p.locations[p.vertices.count] = location;
        p.vertices.attributes[p.vertices.count++] = *found;
    }
    out = p;
    return ShaderVertexResult::ok;
}

template <class Gl>
DrawSubmissionResult submit_shader_draw(Gl &gl, const PrimitivePlan &primitive,
                                        const IndexRange *indices, int32_t base_vertex,
                                        uint32_t first_vertex, const ShaderVertexPlan &plan,
                                        const DrawBuffers &buffers, DrawSubmissionState &state) {
    return submit_draw(
        gl, primitive, indices, base_vertex, first_vertex, plan.vertices, buffers, state,
        [&plan](uint8_t usage, uint8_t index) { return plan.location_for(usage, index); });
}

} // namespace d3d9_gl
