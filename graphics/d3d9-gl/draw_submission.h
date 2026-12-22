#pragma once

#include "vertex_draw_plan.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace d3d9_gl {

struct DrawBuffers {
    uint32_t vertex_array = 0;
    std::array<uint32_t, 16> streams{};
    uint32_t indices = 0;
};

struct DrawSubmissionState {
    std::array<uint32_t, 16> enabled_locations{};
    size_t enabled_count = 0;
    // State is specific to one VAO. Reset only for a newly created VAO.
    uint32_t vertex_array = 0;
};

struct SubmittedDraw {
    bool valid = false, indexed = false;
    uint32_t vertex_array = 0, mode = 0, count = 0, index_type = 0, instances = 1;
    uint32_t first_vertex = 0;
    int32_t base_vertex = 0;
    size_t index_offset = 0;
};

inline SubmittedDraw &last_submitted_draw() {
    // Draws are serialized, but not always issued by the same thread.
    static SubmittedDraw draw;
    return draw;
}

enum class DrawSubmissionResult {
    submitted,
    empty,
    invalid_plan,
    missing_buffer,
    invalid_location,
};

template <class Gl, class LocationFor>
DrawSubmissionResult submit_draw(Gl &gl, const PrimitivePlan &primitive, const IndexRange *indices,
                                 int32_t base_vertex, uint32_t first_vertex,
                                 const VertexPlan &vertices, const DrawBuffers &buffers,
                                 DrawSubmissionState &state, LocationFor location_for) {
    if (primitive.count == 0)
        return DrawSubmissionResult::empty;
    if (!buffers.vertex_array || primitive.mode > 6 || primitive.mode == 2 ||
        primitive.count > uint32_t(INT32_MAX) || !vertices.instances ||
        vertices.instances > uint32_t(INT32_MAX) || vertices.count > vertices.attributes.size() ||
        state.enabled_count > state.enabled_locations.size() ||
        (state.vertex_array != buffers.vertex_array &&
         (state.vertex_array != 0 || state.enabled_count != 0)))
        return DrawSubmissionResult::invalid_plan;
    uint32_t prior_locations = 0;
    for (size_t i = 0; i < state.enabled_count; ++i) {
        const uint32_t location = state.enabled_locations[i];
        if (location >= 16 || (prior_locations & (1u << location)))
            return DrawSubmissionResult::invalid_plan;
        prior_locations |= 1u << location;
    }
    if (indices) {
        const size_t index_size = indices->gl_type == 0x1403   ? 2
                                  : indices->gl_type == 0x1405 ? 4
                                                               : 0;
        if (!buffers.indices || !index_size || indices->byte_offset % index_size ||
            indices->byte_offset > size_t(INTPTR_MAX))
            return DrawSubmissionResult::missing_buffer;
    } else if (vertices.instances != 1 || base_vertex != 0) {
        return DrawSubmissionResult::invalid_plan;
    }
    if (first_vertex > uint32_t(INT32_MAX))
        return DrawSubmissionResult::invalid_plan;

    std::array<uint32_t, 16> locations{};
    for (size_t i = 0; i < vertices.count; ++i) {
        const Attribute &attribute = vertices.attributes[i];
        if (attribute.stream >= buffers.streams.size() || !buffers.streams[attribute.stream])
            return DrawSubmissionResult::missing_buffer;
        if (attribute.offset > size_t(INTPTR_MAX) || attribute.stride > uint32_t(INT32_MAX))
            return DrawSubmissionResult::invalid_plan;
        const int32_t location = location_for(attribute.usage, attribute.usage_index);
        if (location < 0 || uint32_t(location) >= 16)
            return DrawSubmissionResult::invalid_location;
        locations[i] = uint32_t(location);
        for (size_t j = 0; j < i; ++j)
            if (locations[j] == locations[i])
                return DrawSubmissionResult::invalid_location;
    }

    gl.BindVertexArray(buffers.vertex_array);
    for (size_t i = 0; i < state.enabled_count; ++i) {
        bool still_enabled = false;
        for (size_t j = 0; j < vertices.count; ++j)
            still_enabled |= state.enabled_locations[i] == locations[j];
        if (!still_enabled) {
            gl.DisableVertexAttribArray(state.enabled_locations[i]);
            gl.VertexAttribDivisor(state.enabled_locations[i], 0);
        }
    }
    for (size_t i = 0; i < vertices.count; ++i) {
        const Attribute &attribute = vertices.attributes[i];
        const uint32_t location = locations[i];
        gl.BindBuffer(0x8892, buffers.streams[attribute.stream]);
        gl.EnableVertexAttribArray(location);
        gl.VertexAttribPointer(location, attribute.format.components, attribute.format.gl_type,
                               attribute.format.normalized, int32_t(attribute.stride),
                               reinterpret_cast<const void *>(attribute.offset));
        gl.VertexAttribDivisor(location, attribute.divisor);
    }
    state.vertex_array = buffers.vertex_array;
    state.enabled_count = vertices.count;
    for (size_t i = 0; i < vertices.count; ++i)
        state.enabled_locations[i] = locations[i];

    auto &submitted = last_submitted_draw();
    submitted.valid = true;
    submitted.indexed = indices != nullptr;
    submitted.vertex_array = buffers.vertex_array;
    submitted.mode = primitive.mode;
    submitted.count = primitive.count;
    submitted.index_type = indices ? indices->gl_type : 0;
    submitted.index_offset = indices ? indices->byte_offset : 0;
    submitted.base_vertex = base_vertex;
    submitted.first_vertex = first_vertex;
    submitted.instances = vertices.instances;
    if (indices) {
        gl.BindBuffer(0x8893, buffers.indices);
        const void *offset = reinterpret_cast<const void *>(indices->byte_offset);
        if (vertices.instances == 1) {
            gl.DrawElementsBaseVertex(primitive.mode, int32_t(primitive.count), indices->gl_type,
                                      offset, base_vertex);
        } else {
            gl.DrawElementsInstancedBaseVertex(primitive.mode, int32_t(primitive.count),
                                               indices->gl_type, offset,
                                               int32_t(vertices.instances), base_vertex);
        }
    } else {
        gl.DrawArrays(primitive.mode, int32_t(first_vertex), int32_t(primitive.count));
    }
    return DrawSubmissionResult::submitted;
}

} // namespace d3d9_gl
