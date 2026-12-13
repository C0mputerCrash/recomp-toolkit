#pragma once

#include "buffer_arena.h"
#include "shader_vertex_plan.h"

namespace d3d9_gl {

struct ArenaDrawResult {
    BufferArenaResult arena{};
    DrawSubmissionResult submission = DrawSubmissionResult::invalid_plan;
    uint64_t serial = 0;
};

// Join the existing shader/vertex planner, fixed-store buffer arena and VAO
// submitter. Plans use offsets relative to their individual buffer snapshots.
// IndexRange must describe the exact uploaded bytes (indexed_range); this
// helper does not read GPU memory. The caller owns shaders, textures, GL
// context and VAO state. No concurrent arena operations or reentrant GL calls.
template <class Gl>
ArenaDrawResult submit_arena_shader_draw(Gl &gl, GlBufferArena &arena,
                                         const PrimitivePlan &primitive, const IndexRange *indices,
                                         int32_t base_vertex, uint32_t first_vertex,
                                         const ShaderVertexPlan &plan, uint32_t vao,
                                         const std::array<BufferSlice, 16> &streams,
                                         const BufferSlice &index_slice,
                                         DrawSubmissionState &state) {
    if (!primitive.count)
        return {{}, DrawSubmissionResult::empty, 0};

    const ArenaDrawResult invalid{{BufferArenaStatus::invalid_request, 0}};
    const ArenaDrawResult stale{{BufferArenaStatus::invalid_slice, 0}};
    if (!arena.buffer() || !vao || !plan.vertices.instances ||
        plan.vertices.count > plan.vertices.attributes.size())
        return invalid;
    if (!indices && uint64_t(first_vertex) + primitive.count - 1 > UINT32_MAX)
        return invalid;

    const uint32_t last = indices ? indices->last : first_vertex + primitive.count - 1;
    ShaderVertexPlan adjusted = plan;
    DrawBuffers buffers;
    buffers.vertex_array = vao;
    std::array<BufferSlice, 17> used{};
    size_t used_count = 0;
    IndexRange adjusted_indices{};

    if (indices) {
        const size_t unit = indices->gl_type == 0x1403 ? 2 : indices->gl_type == 0x1405 ? 4 : 0;
        if (!arena.is_current(index_slice))
            return stale;
        if (!unit || indices->first > indices->last || indices->byte_offset % unit ||
            index_slice.offset % unit || indices->byte_offset > index_slice.size ||
            primitive.count > (index_slice.size - indices->byte_offset) / unit)
            return invalid;
        adjusted_indices = *indices;
        adjusted_indices.byte_offset += index_slice.offset;
        buffers.indices = arena.buffer();
        used[used_count++] = index_slice;
    }
    for (size_t i = 0; i < adjusted.vertices.count; ++i) {
        auto &attribute = adjusted.vertices.attributes[i];
        if (attribute.stream >= streams.size())
            return invalid;
        const auto &slice = streams[attribute.stream];
        if (!arena.is_current(slice))
            return stale;
        if (!attribute.stride || !attribute.format.size || attribute.offset > slice.size ||
            attribute.format.size > slice.size - attribute.offset)
            return invalid;
        const uint32_t fetch_last =
            attribute.divisor ? (plan.vertices.instances - 1) / attribute.divisor : last;
        if (fetch_last > (slice.size - attribute.offset - attribute.format.size) / attribute.stride)
            return invalid;
        attribute.offset += slice.offset;
        buffers.streams[attribute.stream] = arena.buffer();
        used[used_count++] = slice;
    }

    // Reserve usage BEFORE issuing any draw, so an exhausted serial or stale
    // slice cannot leave an untracked GPU read. If submit_shader_draw rejects
    // the plan, conservative usage accounting is safe (no commands issued).
    ArenaDrawResult result;
    result.arena = arena.record_draw(used.data(), used_count, result.serial);
    if (result.arena.status != BufferArenaStatus::ok)
        return result;
    result.submission = submit_shader_draw(gl, primitive, indices ? &adjusted_indices : nullptr,
                                           base_vertex, first_vertex, adjusted, buffers, state);
    return result;
}

} // namespace d3d9_gl
