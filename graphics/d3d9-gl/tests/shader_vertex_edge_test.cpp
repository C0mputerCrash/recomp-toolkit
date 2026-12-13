#include "../shader_vertex_plan.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>

using namespace d3d9_gl;

struct FakeGl {
    unsigned calls = 0;
    uint32_t enabled = 0, disabled = 0, mode = 99;
    std::array<uint32_t, 16> divisors{};
    void BindVertexArray(uint32_t) {
        ++calls;
    }
    void BindBuffer(uint32_t, uint32_t) {
        ++calls;
    }
    void EnableVertexAttribArray(uint32_t i) {
        enabled |= 1u << i;
        ++calls;
    }
    void DisableVertexAttribArray(uint32_t i) {
        disabled |= 1u << i;
        ++calls;
    }
    void VertexAttribPointer(uint32_t, int, uint32_t, bool, int32_t, const void *) {
        ++calls;
    }
    void VertexAttribDivisor(uint32_t i, uint32_t d) {
        divisors[i] = d;
        ++calls;
    }
    void DrawArrays(uint32_t m, int32_t, int32_t) {
        mode = m;
        ++calls;
    }
    void DrawElementsBaseVertex(uint32_t m, int32_t, uint32_t, const void *, int32_t) {
        mode = m;
        ++calls;
    }
    void DrawElementsInstancedBaseVertex(uint32_t m, int32_t, uint32_t, const void *, int32_t,
                                         int32_t) {
        mode = m;
        ++calls;
    }
};

int main() {
    VertexPlan vertices;
    vertices.count = 3;
    vertices.attributes[0] = {{8, 0x1406, 2, false}, 8, 0, 16, 0, 0, 0};
    vertices.attributes[1] = {{4, 0x1401, 0x80e1, true}, 4, 1, 8, 0, 10, 0};
    vertices.attributes[2] = {{8, 0x1406, 2, false}, 16, 0, 16, 0, 5, 3};
    ShaderVertexPlan plan;
    const ShaderVertexInput inputs[] = {{5, 3, 7}, {0, 0, 2}};
    assert(bind_shader_inputs(vertices, inputs, 2, plan) == ShaderVertexResult::ok);
    assert(plan.vertices.count == 2 && plan.locations[0] == 7 && plan.locations[1] == 2);
    assert(plan.vertices.attributes[0].offset == 16 && plan.location_for(10, 0) == -1);
    DrawBuffers buffers;
    buffers.vertex_array = 4;
    buffers.streams[0] = 5; // unused COLOR stream is not submitted
    buffers.indices = 6;
    DrawSubmissionState state;
    state.enabled_count = 1;
    state.enabled_locations[0] = 1;
    state.vertex_array = buffers.vertex_array;
    FakeGl gl;
    PrimitivePlan point;
    assert(primitive_plan(1, 1, point));
    assert(submit_shader_draw(gl, point, nullptr, 0, 0, plan, buffers, state) ==
           DrawSubmissionResult::submitted);
    assert(gl.mode == 0 && gl.enabled == ((1u << 7) | (1u << 2)) && gl.disabled == 2);
    const IndexRange range{0, 0, 0, 0x1403};
    assert(submit_shader_draw(gl, point, &range, 0, 0, plan, buffers, state) ==
           DrawSubmissionResult::submitted);
    assert(gl.mode == 0);
    const ShaderVertexInput invalid[][2] = {{{5, 3, 7}, {0, 0, 7}},
                                            {{5, 3, 7}, {5, 3, 2}},
                                            {{5, 3, 16}, {0, 0, 2}},
                                            {{14, 0, 7}, {0, 0, 2}},
                                            {{5, 16, 7}, {0, 0, 2}}};
    for (const auto &pair : invalid) {
        assert(bind_shader_inputs(vertices, pair, 2, plan) ==
               ShaderVertexResult::invalid_shader_input);
        assert(plan.vertices.count == 2 && plan.locations[0] == 7);
    }
    const ShaderVertexInput missing[] = {{5, 0, 3}};
    assert(bind_shader_inputs(vertices, missing, 1, plan) == ShaderVertexResult::missing_input);
    assert(bind_shader_inputs(vertices, inputs, 17, plan) ==
           ShaderVertexResult::invalid_shader_input);
    auto duplicate = vertices;
    duplicate.attributes[1] = duplicate.attributes[0];
    assert(bind_shader_inputs(duplicate, inputs, 2, plan) ==
           ShaderVertexResult::invalid_vertex_plan);
    unsigned calls = gl.calls;
    assert(state.vertex_array == 4);
    auto wrong_vao = buffers;
    wrong_vao.vertex_array = 9;
    assert(submit_shader_draw(gl, point, nullptr, 0, 0, plan, wrong_vao, state) ==
           DrawSubmissionResult::invalid_plan);
    auto invalid_state = state;
    invalid_state.enabled_locations[0] = 32;
    assert(submit_shader_draw(gl, point, nullptr, 0, 0, plan, buffers, invalid_state) ==
           DrawSubmissionResult::invalid_plan);
    invalid_state = state;
    invalid_state.enabled_locations[1] = invalid_state.enabled_locations[0];
    assert(submit_shader_draw(gl, point, nullptr, 0, 0, plan, buffers, invalid_state) ==
           DrawSubmissionResult::invalid_plan);
    assert(gl.calls == calls && state.vertex_array == 4);
    invalid_state = state;
    invalid_state.vertex_array = 0;
    assert(submit_shader_draw(gl, point, nullptr, 0, 0, plan, buffers, invalid_state) ==
           DrawSubmissionResult::invalid_plan);
    assert(gl.calls == calls && state.vertex_array == 4);
    assert(submit_shader_draw(gl, {2, 1}, nullptr, 0, 0, plan, buffers, state) ==
           DrawSubmissionResult::invalid_plan);
    assert(submit_shader_draw(gl, {7, 1}, nullptr, 0, 0, plan, buffers, state) ==
           DrawSubmissionResult::invalid_plan);
    assert(gl.calls == calls);
    assert(bind_shader_inputs<ShaderVertexInput>(vertices, nullptr, 0, plan) ==
           ShaderVertexResult::ok);
    assert(plan.vertices.count == 0);
    assert(submit_shader_draw(gl, point, nullptr, 0, 0, plan, buffers, state) ==
           DrawSubmissionResult::submitted);
    assert(state.enabled_count == 0 && (gl.disabled & ((1u << 7) | (1u << 2))) != 0);
    std::puts("shader semantic edges, point submission and VAO state isolation PASS");
}
