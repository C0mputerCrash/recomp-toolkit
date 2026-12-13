#include "../draw_submission.h"

#include <cstdint>
#include <cstdlib>

namespace {

void check(bool condition) {
    if (!condition)
        std::abort();
}

struct FakeGl {
    uint32_t vao = 0, array_buffer = 0, index_buffer = 0;
    uint32_t enabled = 0, disabled = 0, divisor_location = 0, divisor = 0;
    uint32_t draw_mode = 0, draw_type = 0;
    int32_t draw_count = 0, draw_first = 0, draw_base = 0, draw_instances = 0;
    size_t index_offset = 0;
    bool indexed = false, instanced = false;

    void BindVertexArray(uint32_t value) {
        vao = value;
    }
    void BindBuffer(uint32_t target, uint32_t value) {
        if (target == 0x8892)
            array_buffer = value;
        else if (target == 0x8893)
            index_buffer = value;
    }
    void EnableVertexAttribArray(uint32_t location) {
        enabled |= 1u << location;
    }
    void DisableVertexAttribArray(uint32_t location) {
        disabled |= 1u << location;
    }
    void VertexAttribPointer(uint32_t, int32_t, uint32_t, bool, int32_t, const void *) {}
    void VertexAttribDivisor(uint32_t location, uint32_t value) {
        divisor_location = location;
        divisor = value;
    }
    void DrawElementsBaseVertex(uint32_t mode, int32_t count, uint32_t type, const void *offset,
                                int32_t base) {
        indexed = true;
        draw_mode = mode;
        draw_count = count;
        draw_type = type;
        index_offset = size_t(offset);
        draw_base = base;
        draw_instances = 1;
    }
    void DrawElementsInstancedBaseVertex(uint32_t mode, int32_t count, uint32_t type,
                                         const void *offset, int32_t instances, int32_t base) {
        DrawElementsBaseVertex(mode, count, type, offset, base);
        instanced = true;
        draw_instances = instances;
    }
    void DrawArrays(uint32_t mode, int32_t first, int32_t count) {
        indexed = false;
        draw_mode = mode;
        draw_first = first;
        draw_count = count;
    }
};

d3d9_gl::VertexPlan vertex_plan(uint32_t instances = 1, uint32_t divisor = 0) {
    d3d9_gl::VertexPlan plan;
    plan.count = 1;
    plan.instances = instances;
    plan.attributes[0] = {{8, 0x1406, 2, false}, 12, 0, 16, divisor, 0, 0};
    return plan;
}

int32_t location_for(uint8_t usage, uint8_t usage_index) {
    return usage == 0 && usage_index == 0 ? 2 : -1;
}

void test_indexed_draw() {
    FakeGl gl;
    d3d9_gl::DrawBuffers buffers;
    buffers.vertex_array = 4;
    buffers.streams[0] = 5;
    buffers.indices = 6;
    d3d9_gl::DrawSubmissionState state;
    state.enabled_count = 1;
    state.enabled_locations[0] = 7;
    state.vertex_array = buffers.vertex_array;
    const d3d9_gl::PrimitivePlan primitive{4, 3};
    const d3d9_gl::IndexRange indices{1, 3, 2, 0x1403};
    auto plan = vertex_plan();
    const auto result =
        d3d9_gl::submit_draw(gl, primitive, &indices, -2, 0, plan, buffers, state, location_for);
    check(result == d3d9_gl::DrawSubmissionResult::submitted);
    check(gl.vao == 4 && gl.array_buffer == 5 && gl.index_buffer == 6);
    check(gl.enabled == (1u << 2) && gl.disabled == (1u << 7));
    check(gl.draw_mode == 4 && gl.draw_count == 3 && gl.draw_type == 0x1403);
    check(gl.index_offset == 2 && gl.draw_base == -2 && gl.draw_instances == 1);
    check(state.enabled_count == 1 && state.enabled_locations[0] == 2);
}

void test_instanced_and_array_draws() {
    FakeGl gl;
    d3d9_gl::DrawBuffers buffers;
    buffers.vertex_array = 4;
    buffers.streams[0] = 5;
    buffers.indices = 6;
    d3d9_gl::DrawSubmissionState state;
    const d3d9_gl::PrimitivePlan primitive{4, 6};
    const d3d9_gl::IndexRange indices{0, 5, 0, 0x1405};
    auto plan = vertex_plan(3, 2);
    check(d3d9_gl::submit_draw(gl, primitive, &indices, 1, 0, plan, buffers, state, location_for) ==
          d3d9_gl::DrawSubmissionResult::submitted);
    check(gl.instanced && gl.draw_instances == 3 && gl.draw_base == 1);
    check(gl.divisor_location == 2 && gl.divisor == 2);

    state = {};
    plan = vertex_plan();
    check(d3d9_gl::submit_draw(gl, primitive, nullptr, 0, 5, plan, buffers, state, location_for) ==
          d3d9_gl::DrawSubmissionResult::submitted);
    check(!gl.indexed && gl.draw_mode == 4 && gl.draw_first == 5 && gl.draw_count == 6);
}

void test_rejections_do_not_touch_gl() {
    FakeGl gl;
    d3d9_gl::DrawBuffers buffers;
    buffers.vertex_array = 4;
    buffers.streams[0] = 5;
    d3d9_gl::DrawSubmissionState state;
    const d3d9_gl::PrimitivePlan primitive{4, 3};
    const d3d9_gl::IndexRange indices{0, 2, 0, 0x1403};
    auto plan = vertex_plan();
    check(d3d9_gl::submit_draw(gl, primitive, &indices, 0, 0, plan, buffers, state, location_for) ==
          d3d9_gl::DrawSubmissionResult::missing_buffer);
    check(gl.vao == 0);
    check(d3d9_gl::submit_draw(gl, primitive, nullptr, 1, 0, plan, buffers, state, location_for) ==
          d3d9_gl::DrawSubmissionResult::invalid_plan);
    check(gl.vao == 0);
    check(d3d9_gl::submit_draw(gl, primitive, nullptr, 0, 0, plan, buffers, state,
                               [](uint8_t, uint8_t) { return -1; }) ==
          d3d9_gl::DrawSubmissionResult::invalid_location);
    check(gl.vao == 0);
    const d3d9_gl::PrimitivePlan empty{4, 0};
    check(d3d9_gl::submit_draw(gl, empty, nullptr, 0, 0, plan, buffers, state, location_for) ==
          d3d9_gl::DrawSubmissionResult::empty);
}

} // namespace

int main() {
    test_indexed_draw();
    test_instanced_and_array_draws();
    test_rejections_do_not_touch_gl();
}
