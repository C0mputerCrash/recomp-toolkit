#pragma once

#include "buffer_arena.h"
#include "vertex_draw_plan.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace d3d9_gl {

enum class UpDrawStatus {
    ok,
    empty,
    invalid_request,
    arena_error,
};

struct UpDrawResult {
    UpDrawStatus status = UpDrawStatus::ok;
    BufferArenaStatus arena_status = BufferArenaStatus::ok;
    uint32_t gl_error = 0;
    PrimitivePlan primitive{};
    BufferSlice vertex_slice{};
    BufferSlice index_slice{};
    bool indexed = false;
    IndexRange index_range{};
    uint32_t vertex_stride = 0;
    uint32_t vertex_count = 0;
};

inline UpDrawResult stage_draw_primitive_up(GlBufferArena &arena, uint32_t primitive_type,
                                            uint32_t primitive_count, const uint8_t *vertex_data,
                                            uint32_t vertex_stride, size_t vertex_data_bytes) {
    PrimitivePlan plan{};
    if (!primitive_plan(primitive_type, primitive_count, plan))
        return {UpDrawStatus::invalid_request};
    if (plan.count == 0)
        return {UpDrawStatus::empty, BufferArenaStatus::ok, 0, plan};
    if (!vertex_data || !vertex_stride)
        return {UpDrawStatus::invalid_request};
    if (size_t(plan.count) > std::numeric_limits<size_t>::max() / size_t(vertex_stride))
        return {UpDrawStatus::invalid_request};
    const size_t required_bytes = size_t(plan.count) * size_t(vertex_stride);
    if (required_bytes > vertex_data_bytes)
        return {UpDrawStatus::invalid_request};

    BufferSlice vertex_slice{};
    const BufferArenaResult upload = arena.upload(vertex_data, required_bytes, vertex_slice);
    if (upload.status != BufferArenaStatus::ok)
        return {UpDrawStatus::arena_error, upload.status, upload.gl_error};

    UpDrawResult out{};
    out.status = UpDrawStatus::ok;
    out.primitive = plan;
    out.vertex_slice = vertex_slice;
    out.vertex_stride = vertex_stride;
    out.vertex_count = plan.count;
    return out;
}

inline UpDrawResult stage_draw_indexed_primitive_up(
    GlBufferArena &arena, uint32_t primitive_type, uint32_t min_vertex_index, uint32_t num_vertices,
    uint32_t primitive_count, const uint8_t *index_data, uint32_t index_format,
    size_t index_data_bytes, const uint8_t *vertex_data, uint32_t vertex_stride,
    size_t vertex_data_bytes, std::vector<uint8_t> &index_scratch) {
    PrimitivePlan plan{};
    if (!primitive_plan(primitive_type, primitive_count, plan))
        return {UpDrawStatus::invalid_request};
    if (plan.count == 0)
        return {UpDrawStatus::empty, BufferArenaStatus::ok, 0, plan};
    if (!vertex_data || !vertex_stride || !num_vertices)
        return {UpDrawStatus::invalid_request};

    IndexRange range{};
    if (!indexed_range(index_data, index_data_bytes, index_format, 0, plan.count, 0,
                       min_vertex_index, num_vertices, range))
        return {UpDrawStatus::invalid_request};

    const uint64_t vertex_end = uint64_t(min_vertex_index) + uint64_t(num_vertices);
    if (vertex_end > std::numeric_limits<size_t>::max() / size_t(vertex_stride))
        return {UpDrawStatus::invalid_request};
    const size_t vertex_end_bytes = size_t(vertex_end) * size_t(vertex_stride);
    if (vertex_end_bytes > vertex_data_bytes)
        return {UpDrawStatus::invalid_request};

    const size_t vertex_start_bytes = size_t(min_vertex_index) * size_t(vertex_stride);
    const size_t vertex_upload_bytes = size_t(num_vertices) * size_t(vertex_stride);
    const size_t index_unit = range.gl_type == 0x1403u ? 2u : 4u;
    const size_t index_upload_bytes = size_t(plan.count) * index_unit;

    const uint8_t *staged_indices = index_data;
    if (min_vertex_index != 0) {
        try {
            index_scratch.resize(index_upload_bytes);
        } catch (const std::bad_alloc &) {
            return {UpDrawStatus::arena_error, BufferArenaStatus::allocation_failure};
        }
        for (uint32_t i = 0; i < plan.count; ++i) {
            const uint8_t *src = index_data + size_t(i) * index_unit;
            uint8_t *dst = index_scratch.data() + size_t(i) * index_unit;
            uint32_t idx = uint32_t(src[0]) | (uint32_t(src[1]) << 8);
            if (index_unit == 4u)
                idx |= (uint32_t(src[2]) << 16) | (uint32_t(src[3]) << 24);
            idx -= min_vertex_index;
            dst[0] = uint8_t(idx & 0xffu);
            dst[1] = uint8_t((idx >> 8) & 0xffu);
            if (index_unit == 4u) {
                dst[2] = uint8_t((idx >> 16) & 0xffu);
                dst[3] = uint8_t((idx >> 24) & 0xffu);
            }
        }
        staged_indices = index_scratch.data();
        range.first -= min_vertex_index;
        range.last -= min_vertex_index;
    }

    BufferSlice vertex_slice{};
    const BufferArenaResult v_upload =
        arena.upload(vertex_data + vertex_start_bytes, vertex_upload_bytes, vertex_slice);
    if (v_upload.status != BufferArenaStatus::ok)
        return {UpDrawStatus::arena_error, v_upload.status, v_upload.gl_error};

    BufferSlice index_slice{};
    const BufferArenaResult i_upload =
        arena.upload(staged_indices, index_upload_bytes, index_slice);
    if (i_upload.status != BufferArenaStatus::ok) {
        const BufferArenaResult retired = arena.retire(vertex_slice);
        if (retired.status != BufferArenaStatus::ok)
            return {UpDrawStatus::arena_error, retired.status, retired.gl_error};
        return {UpDrawStatus::arena_error, i_upload.status, i_upload.gl_error};
    }

    UpDrawResult out{};
    out.status = UpDrawStatus::ok;
    out.primitive = plan;
    out.vertex_slice = vertex_slice;
    out.index_slice = index_slice;
    out.indexed = true;
    out.index_range = range;
    out.vertex_stride = vertex_stride;
    out.vertex_count = num_vertices;
    return out;
}

} // namespace d3d9_gl
