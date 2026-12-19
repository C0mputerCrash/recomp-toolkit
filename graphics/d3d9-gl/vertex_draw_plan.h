#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace d3d9_gl {

struct PrimitivePlan {
    uint32_t mode = 0, count = 0;
};

// D3DPT_* to GL topology, including fan. A zero primitive count is
// a no-op, not a strip/fan with two vertices.
inline bool primitive_plan(uint32_t type, uint32_t primitives, PrimitivePlan &out) {
    constexpr uint32_t modes[] = {0, 1, 3, 4, 5, 6};
    if (!type || type > 6)
        return false;
    uint64_t n = primitives;
    if (primitives) {
        switch (type) {
        case 2:
            n *= 2;
            break;
        case 3:
            n += 1;
            break;
        case 4:
            n *= 3;
            break;
        case 5:
        case 6:
            n += 2;
            break;
        }
    }
    if (n > INT32_MAX)
        return false;
    out = {modes[type - 1], uint32_t(n)};
    return true;
}

struct VertexElement {
    uint16_t stream, offset;
    uint8_t type, method, usage, usage_index;
};

struct AttributeFormat {
    uint32_t size = 0, gl_type = 0;
    int components = 0;
    bool normalized = false;
};

// D3D9 shader inputs are floating-point; use VertexAttribPointer, not
// VertexAttribIPointer. D3DCOLOR is packed BGRA with normalization.
inline bool attribute_format(uint8_t type, AttributeFormat &out, bool packed_3 = false) {
    constexpr AttributeFormat formats[] = {
        {4, 0x1406, 1, false},  {8, 0x1406, 2, false},     {12, 0x1406, 3, false},
        {16, 0x1406, 4, false}, {4, 0x1401, 0x80e1, true}, {4, 0x1401, 4, false},
        {4, 0x1402, 2, false},  {8, 0x1402, 4, false},     {4, 0x1401, 4, true},
        {4, 0x1402, 2, true},   {8, 0x1402, 4, true},      {4, 0x1403, 2, true},
        {8, 0x1403, 4, true}};
    if (type < sizeof formats / sizeof *formats) {
        out = formats[type];
        return true;
    }
    // The native deko3d path supplies the missing W component in its vertex shader.
    if (packed_3 && (type == 13 || type == 14)) {
        out = {4, type == 13 ? 0x8368u : 0x8d9fu, 4, type == 14};
        return true;
    }
    if (type == 15 || type == 16) {
        out = {type == 15 ? 4u : 8u, 0x140b, type == 15 ? 2 : 4, false};
        return true;
    }
    return false;
}

struct IndexRange {
    uint32_t first = 0, last = 0;
    size_t byte_offset = 0;
    uint32_t gl_type = 0;
};

// Validate actual little-endian indices against the D3D declared range
// before applying signed BaseVertexIndex. No unaligned native loads.
inline bool indexed_range(const uint8_t *data, size_t bytes, uint32_t format, uint32_t start,
                          uint32_t count, int32_t base, uint32_t min_vertex, uint32_t num_vertices,
                          IndexRange &out) {
    const size_t unit = format == 101 ? 2 : format == 102 ? 4 : 0;
    if (!unit || !data || !count || !num_vertices || start > bytes / unit)
        return false;
    const size_t offset = size_t(start) * unit;
    if (count > (bytes - offset) / unit)
        return false;
    const uint64_t end = uint64_t(min_vertex) + num_vertices;
    if (end > uint64_t(UINT32_MAX) + 1)
        return false;
    uint32_t lo = UINT32_MAX, hi = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *p = data + offset + size_t(i) * unit;
        uint32_t idx = uint32_t(p[0]) | uint32_t(p[1]) << 8;
        if (unit == 4)
            idx |= uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        if (idx < min_vertex || uint64_t(idx) >= end)
            return false;
        int64_t effective = int64_t(idx) + base;
        if (effective < 0 || effective > UINT32_MAX)
            return false;
        uint32_t v = uint32_t(effective);
        if (v < lo)
            lo = v;
        if (v > hi)
            hi = v;
    }
    out = {lo, hi, offset, unit == 2 ? 0x1403u : 0x1405u};
    return true;
}

struct Stream {
    size_t bytes = 0, offset = 0;
    uint32_t stride = 0, frequency = 1;
    bool bound = false;
};

struct Attribute {
    AttributeFormat format;
    size_t offset = 0;
    uint32_t stream = 0, stride = 0, divisor = 0;
    uint8_t usage = 0, usage_index = 0;
};

struct VertexPlan {
    std::array<Attribute, 16> attributes{};
    size_t count = 0;
    uint32_t instances = 1;
};

// One attribute per declaration element; shader semantic-to-location
// binding and missing components (D3D defaults) belong to the caller.
// Buffer sizes describe current uploaded storage, not guest pointers.
// Plan only nonempty draws; first/last are effective vertex indices.
inline bool vertex_plan(const VertexElement *elements, size_t count,
                        const std::array<Stream, 16> &streams, bool indexed, uint32_t first,
                        uint32_t last, VertexPlan &out, bool packed_3 = false) {
    constexpr uint32_t indexed_data = 0x40000000, instance_data = 0x80000000;
    constexpr uint32_t mask = 0x3fffffff;
    if (!elements || count < 2 || count > 17 || first > last)
        return false;
    const auto &end = elements[count - 1];
    if (end.stream != 0xff || end.offset || end.type != 17 || end.method || end.usage ||
        end.usage_index)
        return false;
    VertexPlan p;
    const uint32_t f0 = streams[0].frequency;
    if (f0 != 1) {
        if (!indexed || (f0 & ~mask) != indexed_data || !(f0 & mask))
            return false;
        p.instances = f0 & mask;
        if (p.instances > INT32_MAX)
            return false;
    }
    for (size_t i = 0; i + 1 < count; ++i) {
        const auto &e = elements[i];
        if (e.stream >= streams.size() || e.method || e.usage > 13 || e.usage_index > 15)
            return false;
        const auto &s = streams[e.stream];
        Attribute a;
        if (!s.bound || s.stride > INT32_MAX || !attribute_format(e.type, a.format, packed_3))
            return false;
        for (size_t j = 0; j < p.count; ++j)
            if (p.attributes[j].usage == e.usage && p.attributes[j].usage_index == e.usage_index)
                return false;
        uint32_t fetch_last = last;
        if (e.stream != 0 && s.frequency != 1) {
            if (!indexed || (f0 & ~mask) != indexed_data ||
                (s.frequency & ~mask) != instance_data || !(s.frequency & mask))
                return false;
            a.divisor = s.frequency & mask;
            fetch_last = (p.instances - 1) / a.divisor;
        }
        // Zero stride is rejected: GL's zero stride means tightly packed,
        // not D3D's repeated record. Do not silently change its semantics.
        if (!s.stride || uint32_t(e.offset) + a.format.size > s.stride || s.offset > s.bytes ||
            e.offset > s.bytes - s.offset)
            return false;
        a.offset = s.offset + e.offset;
        const size_t remaining = s.bytes - a.offset;
        if (remaining < a.format.size || fetch_last > (remaining - a.format.size) / s.stride)
            return false;
        a.stream = e.stream;
        a.stride = s.stride;
        a.usage = e.usage;
        a.usage_index = e.usage_index;
        p.attributes[p.count++] = a;
    }
    out = p;
    return true;
}

} // namespace d3d9_gl
