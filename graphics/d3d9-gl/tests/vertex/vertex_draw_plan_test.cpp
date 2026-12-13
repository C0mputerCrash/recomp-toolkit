#include "../../vertex_draw_plan.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>

using namespace d3d9_gl;

int main() {
    PrimitivePlan primitive;
    const uint32_t modes[] = {0, 1, 3, 4, 5, 6}, counts[] = {3, 6, 4, 9, 5, 5};
    for (uint32_t t = 1; t <= 6; ++t) {
        assert(primitive_plan(t, 3, primitive));
        assert(primitive.mode == modes[t - 1] && primitive.count == counts[t - 1]);
        assert(primitive_plan(t, 0, primitive) && primitive.count == 0);
        assert(!primitive_plan(t, UINT32_MAX, primitive) && primitive.count == 0);
    }
    assert(!primitive_plan(0, 1, primitive));
    assert(!primitive_plan(7, 1, primitive));
    assert(primitive_plan(4, INT32_MAX / 3, primitive));
    assert(!primitive_plan(4, INT32_MAX / 3 + 1, primitive));

    const uint32_t sizes[] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 0, 0, 4, 8};
    for (unsigned t = 0; t < 18; ++t) {
        AttributeFormat f;
        assert(attribute_format(t, f) == (t < 17 && sizes[t] != 0));
        if (t < 17 && sizes[t])
            assert(f.size == sizes[t]);
    }
    AttributeFormat color;
    assert(attribute_format(4, color) && color.components == 0x80e1 && color.gl_type == 0x1401 &&
           color.normalized);

    const uint8_t indices[] = {99, 0, 4, 0, 6, 0, 5, 0};
    IndexRange range;
    assert(indexed_range(indices, sizeof indices, 101, 1, 3, -4, 4, 3, range));
    assert(range.first == 0 && range.last == 2 && range.byte_offset == 2 &&
           range.gl_type == 0x1403);
    assert(!indexed_range(indices, sizeof indices - 1, 101, 1, 3, -4, 4, 3, range));
    assert(!indexed_range(indices, sizeof indices, 101, 1, 3, -5, 4, 3, range));
    assert(!indexed_range(indices, sizeof indices, 101, 1, 3, -4, 4, 2, range));
    assert(!indexed_range(indices, sizeof indices, 101, UINT32_MAX, 3, 0, 4, 3, range));
    assert(range.first == 0 && range.last == 2 && range.byte_offset == 2);
    const uint8_t wide[] = {0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0};
    assert(indexed_range(wide, sizeof wide, 102, 0, 1, -1, UINT32_MAX, 1, range));
    assert(range.first == UINT32_MAX - 1 && range.gl_type == 0x1405);
    assert(!indexed_range(wide, sizeof wide, 102, 0, 1, 1, UINT32_MAX, 1, range));
    assert(!indexed_range(wide, sizeof wide, 102, 0, 1, 0, UINT32_MAX, 2, range));

    const VertexElement elements[] = {
        {0, 0, 2, 0, 0, 0}, {0, 12, 4, 0, 10, 0}, {1, 0, 3, 0, 5, 0}, {0xff, 0, 17, 0, 0, 0}};
    std::array<Stream, 16> streams{};
    streams[0] = {56, 8, 16, 0x40000005, true};
    streams[1] = {52, 4, 16, 0x80000002, true};
    VertexPlan plan;
    assert(vertex_plan(elements, 4, streams, true, 0, 2, plan));
    assert(plan.count == 3 && plan.instances == 5);
    assert(plan.attributes[1].offset == 20 && plan.attributes[1].divisor == 0);
    assert(plan.attributes[2].offset == 4 && plan.attributes[2].divisor == 2);
    for (uint32_t instances = 1; instances <= 32; ++instances) {
        for (uint32_t divisor = 1; divisor <= 8; ++divisor) {
            streams[0].frequency = 0x40000000 | instances;
            streams[1].frequency = 0x80000000 | divisor;
            streams[1].bytes = 4 + 16 * (1 + (instances - 1) / divisor);
            assert(vertex_plan(elements, 4, streams, true, 0, 2, plan));
            assert(plan.instances == instances && plan.attributes[2].divisor == divisor);
            --streams[1].bytes;
            assert(!vertex_plan(elements, 4, streams, true, 0, 2, plan));
            assert(plan.instances == instances && plan.attributes[2].divisor == divisor);
        }
    }
    streams[1].bytes = 1024;
    assert(!vertex_plan(elements, 4, streams, false, 0, 2, plan));
    streams[0].frequency = 1;
    assert(!vertex_plan(elements, 4, streams, true, 0, 2, plan));
    streams[1].frequency = 1;
    assert(vertex_plan(elements, 4, streams, false, 0, 2, plan));
    assert(plan.instances == 1 && plan.attributes[2].divisor == 0);
    assert(!vertex_plan(elements, 3, streams, false, 0, 2, plan));
    streams[0].stride = 0;
    assert(!vertex_plan(elements, 4, streams, false, 0, 2, plan));
    streams[0].stride = 16;
    streams[0].offset = SIZE_MAX;
    assert(!vertex_plan(elements, 4, streams, false, 0, 2, plan));
    std::puts("vertex/index/primitive planning and 256 instance-boundary combinations PASS");
}
