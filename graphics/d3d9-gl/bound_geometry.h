#pragma once

#include "arena_draw.h"
#include "buffer_generation_cache.h"

namespace d3d9_gl {

struct BoundDrawRequest {
    uint32_t type = 0, primitive_count = 0;
    bool indexed = false;
    // StartVertex for DrawPrimitive, StartIndex for DrawIndexedPrimitive.
    uint32_t start = 0;
    int32_t base_vertex = 0;
    uint32_t min_vertex = 0, num_vertices = 0;
};

struct InlineDrawRequest {
    uint32_t type = 0, primitive_count = 0, min_vertex = 0, num_vertices = 0;
    uint32_t index_format = 0, stride = 0;
    bool indexed = false;
};

enum class BoundGeometryStatus {
    ok,
    invalid_primitive,
    missing_declaration,
    invalid_declaration,
    invalid_stream,
    invalid_index,
    invalid_shader_inputs,
    upload_failed,
};

struct BoundGeometry {
    PrimitivePlan primitive;
    ShaderVertexPlan shader;
    IndexRange index;
    bool indexed = false;
    int32_t base_vertex = 0;
    uint32_t first_vertex = 0;
    std::array<BufferSlice, 16> streams{};
    BufferSlice index_slice{};
    bool uploaded = false;
};

struct BoundGeometryResult {
    BoundGeometryStatus status = BoundGeometryStatus::ok;
    BufferArenaResult arena{};
};

namespace bound_detail {
template <class Result> bool ok(const Result &result) {
    return result.status.code == decltype(result.status.code)::Ok;
}

struct Snapshot {
    uint32_t id = 0, format = 0;
    uint64_t generation = 0;
    const uint8_t *bytes = nullptr;
    size_t size = 0;
};

template <class Resource>
bool snapshot(const Resource &resource, uint32_t id, BufferSnapshotKind expected, Snapshot &out) {
    const auto result = resource.buffer_descriptor();
    if (!ok(result))
        return false;
    const auto &desc = result.descriptor;
    using Kind = decltype(desc.kind);
    if ((expected == BufferSnapshotKind::vertex && desc.kind != Kind::Vertex) ||
        (expected == BufferSnapshotKind::index && desc.kind != Kind::Index))
        return false;
    const auto &bytes = resource.buffer_bytes();
    if (!bytes.data() || !desc.size || bytes.size() != desc.size)
        return false;
    out = {id, desc.format, desc.generation, bytes.data(), bytes.size()};
    return true;
}
} // namespace bound_detail

using IndexRangeResolver = bool (*)(void *, const bound_detail::Snapshot &,
                                    const BoundDrawRequest &, std::uint32_t, IndexRange &);

// Device matches the existing D3d9HostDevice CXX accessors. Lookup must return
// an owner-checked D3d9HostResource pointer for a live COM resource ID.
// Run synchronously after guest buffer synchronization; no resource mutation,
// reentry, eviction or context switch until submission. A null cache performs
// CPU validation only. A non-null cache resolves all used slices before draw;
// a failed prepare never publishes a partially drawable plan. Successful
// uploads before a later failure may remain cached for a future retry.
template <class Device, class Lookup, class Input>
BoundGeometryResult prepare_bound_geometry(const Device &device, Lookup lookup,
                                           const BoundDrawRequest &request, const Input *inputs,
                                           size_t input_count, BufferGenerationCache *cache,
                                           BoundGeometry &out, bool packed_3 = false,
                                           IndexRangeResolver resolve_index = nullptr,
                                           void *resolve_context = nullptr) {
    out = {};
    using Status = BoundGeometryStatus;
    BoundGeometry plan;
    if (!primitive_plan(request.type, request.primitive_count, plan.primitive))
        return {Status::invalid_primitive};
    if (!plan.primitive.count) {
        plan.uploaded = cache != nullptr;
        out = plan;
        return {};
    }
    plan.indexed = request.indexed;
    plan.base_vertex = request.base_vertex;
    plan.first_vertex = request.indexed ? 0 : request.start;

    uint32_t first = request.start, last = 0;
    bound_detail::Snapshot index;
    if (request.indexed) {
        const auto binding = device.indices();
        if (!bound_detail::ok(binding) || !binding.value)
            return {Status::invalid_index};
        const auto *resource = lookup(binding.value, BufferSnapshotKind::index);
        if (!resource ||
            !bound_detail::snapshot(*resource, binding.value, BufferSnapshotKind::index, index))
            return {Status::invalid_index};
        const bool valid_index =
            resolve_index
                ? resolve_index(resolve_context, index, request, plan.primitive.count, plan.index)
                : indexed_range(index.bytes, index.size, index.format, request.start,
                                plan.primitive.count, request.base_vertex, request.min_vertex,
                                request.num_vertices, plan.index);
        if (!valid_index)
            return {Status::invalid_index};
        first = plan.index.first;
        last = plan.index.last;
    } else {
        const uint64_t end = uint64_t(first) + plan.primitive.count - 1;
        if (request.base_vertex || first > uint32_t(INT32_MAX) || end > UINT32_MAX)
            return {Status::invalid_primitive};
        last = uint32_t(end);
    }

    const auto declaration = device.vertex_declaration();
    if (!bound_detail::ok(declaration) || !declaration.value)
        return {Status::missing_declaration};
    const auto elements = device.declaration_elements(declaration.value);
    if (!bound_detail::ok(elements) || elements.elements.size() < 2 ||
        elements.elements.size() > 17)
        return {Status::invalid_declaration};

    std::array<VertexElement, 17> decl{};
    std::array<Stream, 16> streams{};
    std::array<bound_detail::Snapshot, 16> snapshots{};
    const auto stream_zero_freq = device.stream_freq(0);
    if (!bound_detail::ok(stream_zero_freq))
        return {Status::invalid_stream};
    streams[0].frequency = stream_zero_freq.value;
    for (size_t i = 0; i < elements.elements.size(); ++i) {
        const auto &e = elements.elements[i];
        decl[i] = {e.stream, e.offset, e.element_type, e.method, e.usage, e.usage_index};
        if (i + 1 == elements.elements.size())
            break; // vertex_plan validates the terminator
        if (e.stream >= streams.size())
            return {Status::invalid_declaration};
        if (streams[e.stream].bound)
            continue;
        const auto binding = device.stream_source(e.stream);
        const auto frequency = device.stream_freq(e.stream);
        if (!bound_detail::ok(binding) || !bound_detail::ok(frequency) || !binding.buffer)
            return {Status::invalid_stream};
        const auto *resource = lookup(binding.buffer, BufferSnapshotKind::vertex);
        auto &snapshot = snapshots[e.stream];
        if (!resource || !bound_detail::snapshot(*resource, binding.buffer,
                                                 BufferSnapshotKind::vertex, snapshot))
            return {Status::invalid_stream};
        streams[e.stream] = {snapshot.size, binding.offset, binding.stride, frequency.value, true};
    }

    VertexPlan vertices;
    if (!vertex_plan(decl.data(), elements.elements.size(), streams, request.indexed, first, last,
                     vertices, packed_3))
        return {Status::invalid_declaration};
    if (bind_shader_inputs(vertices, inputs, input_count, plan.shader) != ShaderVertexResult::ok)
        return {Status::invalid_shader_inputs};

    if (cache) {
        // Only upload streams actually fetched by the translated shader.
        // No automatic eviction: resolving one input cannot invalidate another.
        for (size_t i = 0; i < plan.shader.vertices.count; ++i) {
            const uint32_t stream = plan.shader.vertices.attributes[i].stream;
            if (plan.streams[stream].allocation)
                continue;
            const auto &s = snapshots[stream];
            auto result = cache->resolve(s.id, BufferSnapshotKind::vertex, s.generation, s.bytes,
                                         s.size, plan.streams[stream]);
            if (result.status != BufferArenaStatus::ok)
                return {Status::upload_failed, result};
        }
        if (request.indexed) {
            const auto result =
                cache->resolve(index.id, BufferSnapshotKind::index, index.generation, index.bytes,
                               index.size, plan.index_slice);
            if (result.status != BufferArenaStatus::ok)
                return {Status::upload_failed, result};
        }
        plan.uploaded = true;
    }
    out = plan;
    return {};
}

// D3D9 UP calls replace stream zero with caller-owned bytes for one draw.
// This initial implementation requires all declaration elements on stream
// zero and frequency one; it validates the same declaration/shader plans as
// bound draws without pretending the guest pointer is a persistent resource.
template <class Device, class Input>
BoundGeometryResult prepare_inline_geometry(const Device &device, const InlineDrawRequest &request,
                                            const uint8_t *vertices, size_t vertex_bytes,
                                            const uint8_t *indices, size_t index_bytes,
                                            const Input *inputs, size_t input_count,
                                            BoundGeometry &out, bool packed_3 = false) {
    out = {};
    using Status = BoundGeometryStatus;
    BoundGeometry plan;
    if (!primitive_plan(request.type, request.primitive_count, plan.primitive))
        return {Status::invalid_primitive};
    if (!plan.primitive.count) {
        out = plan;
        return {};
    }
    if (!vertices || !vertex_bytes || !request.stride ||
        (request.indexed && (!indices || !index_bytes)) ||
        (!request.indexed && (indices || index_bytes)))
        return {Status::invalid_stream};

    uint32_t first = 0, last = plan.primitive.count - 1;
    if (request.indexed) {
        if (!indexed_range(indices, index_bytes, request.index_format, 0, plan.primitive.count, 0,
                           request.min_vertex, request.num_vertices, plan.index))
            return {Status::invalid_index};
        first = plan.index.first;
        last = plan.index.last;
    }

    const auto declaration = device.vertex_declaration();
    if (!bound_detail::ok(declaration) || !declaration.value)
        return {Status::missing_declaration};
    const auto elements = device.declaration_elements(declaration.value);
    if (!bound_detail::ok(elements) || elements.elements.size() < 2 ||
        elements.elements.size() > 17)
        return {Status::invalid_declaration};

    std::array<VertexElement, 17> decl{};
    for (size_t i = 0; i < elements.elements.size(); ++i) {
        const auto &element = elements.elements[i];
        decl[i] = {element.stream, element.offset, element.element_type,
                   element.method, element.usage,  element.usage_index};
        if (i + 1 < elements.elements.size() && element.stream != 0)
            return {Status::invalid_stream};
    }
    std::array<Stream, 16> streams{};
    streams[0] = {vertex_bytes, 0, request.stride, 1, true};
    VertexPlan vertices_plan;
    if (!vertex_plan(decl.data(), elements.elements.size(), streams, request.indexed, first, last,
                     vertices_plan, packed_3))
        return {Status::invalid_declaration};
    if (bind_shader_inputs(vertices_plan, inputs, input_count, plan.shader) !=
        ShaderVertexResult::ok)
        return {Status::invalid_shader_inputs};

    plan.indexed = request.indexed;
    plan.first_vertex = 0;
    out = plan;
    return {};
}

// Use immediately after successful preparation with a non-null cache. Caller
// has already installed program, target, uniforms and draw state.
template <class Gl>
ArenaDrawResult submit_bound_geometry(Gl &gl, GlBufferArena &arena, const BoundGeometry &plan,
                                      uint32_t vao, DrawSubmissionState &state) {
    if (!plan.uploaded)
        return {{BufferArenaStatus::invalid_request, 0}};
    return submit_arena_shader_draw(gl, arena, plan.primitive, plan.indexed ? &plan.index : nullptr,
                                    plan.base_vertex, plan.first_vertex, plan.shader, vao,
                                    plan.streams, plan.index_slice, state);
}

} // namespace d3d9_gl
