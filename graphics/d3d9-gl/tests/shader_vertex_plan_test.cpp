#include "../shader_vertex_plan.h"
#include "../glsl_translator.h"

#include <cstdint>
#include <cstdlib>

namespace {

void check(bool condition) {
    if (!condition)
        std::abort();
}

struct FakeGl {
    uint32_t enabled = 0;
    uint32_t draw_mode = 0;
    int32_t draw_count = 0;

    void BindVertexArray(uint32_t) {}
    void BindBuffer(uint32_t, uint32_t) {}
    void EnableVertexAttribArray(uint32_t location) {
        enabled |= 1u << location;
    }
    void DisableVertexAttribArray(uint32_t) {}
    void VertexAttribPointer(uint32_t, int32_t, uint32_t, bool, int32_t, const void *) {}
    void VertexAttribDivisor(uint32_t, uint32_t) {}
    void DrawElementsBaseVertex(uint32_t mode, int32_t count, uint32_t, const void *, int32_t) {
        draw_mode = mode;
        draw_count = count;
    }
    void DrawElementsInstancedBaseVertex(uint32_t mode, int32_t count, uint32_t type,
                                         const void *offset, int32_t, int32_t base) {
        DrawElementsBaseVertex(mode, count, type, offset, base);
    }
    void DrawArrays(uint32_t mode, int32_t, int32_t count) {
        draw_mode = mode;
        draw_count = count;
    }
};

d3d9_gl::VertexPlan make_vertex_plan() {
    d3d9_gl::VertexPlan vertices;
    vertices.count = 4;
    vertices.attributes[0] = {{12, 0x1406, 3, false}, 0, 0, 32, 0, 0, 0};
    vertices.attributes[1] = {{8, 0x1406, 2, false}, 12, 0, 32, 0, 5, 0};
    vertices.attributes[2] = {{16, 0x1406, 4, false}, 20, 0, 32, 0, 10, 0};
    vertices.attributes[3] = {{16, 0x1406, 4, false}, 36, 0, 32, 0, 10, 1};
    return vertices;
}

void test_sparse_shader_locations_and_unused_declarations() {
    const auto vertices = make_vertex_plan();
    const d3d9_gl::ShaderVertexInput inputs[] = {{5, 0, 7}, {0, 0, 0}, {10, 0, 2}};
    d3d9_gl::ShaderVertexPlan shader;
    check(d3d9_gl::bind_shader_inputs(vertices, inputs, 3, shader) ==
          d3d9_gl::ShaderVertexResult::ok);
    check(shader.vertices.count == 3 && shader.vertices.instances == 1);
    check(shader.location_for(5, 0) == 7);
    check(shader.location_for(0, 0) == 0);
    check(shader.location_for(10, 0) == 2);
    check(shader.location_for(10, 1) == -1);

    FakeGl gl;
    d3d9_gl::DrawBuffers buffers;
    buffers.vertex_array = 1;
    buffers.streams[0] = 2;
    buffers.indices = 3;
    d3d9_gl::DrawSubmissionState state;
    const d3d9_gl::PrimitivePlan primitive{4, 3};
    const d3d9_gl::IndexRange indices{0, 2, 0, 0x1403};
    check(d3d9_gl::submit_shader_draw(gl, primitive, &indices, 0, 0, shader, buffers, state) ==
          d3d9_gl::DrawSubmissionResult::submitted);
    check(gl.enabled == ((1u << 7) | (1u << 0) | (1u << 2)));
    check(gl.draw_mode == 4 && gl.draw_count == 3);
}

void test_native_shader_ir_locations() {
    const auto vertices = make_vertex_plan();
    const d3d9_gl::shader_ir::GlslShaderInput inputs[] = {{5, 0, 7}, {0, 0, 0}, {10, 0, 2}};
    d3d9_gl::ShaderVertexPlan shader;
    check(d3d9_gl::bind_shader_inputs(vertices, inputs, 3, shader) ==
          d3d9_gl::ShaderVertexResult::ok);
    check(shader.location_for(5, 0) == 7);
    check(shader.location_for(0, 0) == 0);
    check(shader.location_for(10, 0) == 2);
}

void test_invalid_and_missing_inputs_preserve_output() {
    const auto vertices = make_vertex_plan();
    d3d9_gl::ShaderVertexPlan shader;
    shader.vertices.count = 1;
    shader.locations[0] = 15;

    const d3d9_gl::ShaderVertexInput duplicate[] = {{0, 0, 1}, {0, 0, 2}};
    check(d3d9_gl::bind_shader_inputs(vertices, duplicate, 2, shader) ==
          d3d9_gl::ShaderVertexResult::invalid_shader_input);
    check(shader.vertices.count == 1 && shader.locations[0] == 15);

    const d3d9_gl::ShaderVertexInput missing[] = {{5, 3, 7}};
    check(d3d9_gl::bind_shader_inputs(vertices, missing, 1, shader) ==
          d3d9_gl::ShaderVertexResult::missing_input);
    check(shader.vertices.count == 1 && shader.locations[0] == 15);

    const d3d9_gl::ShaderVertexInput invalid_location[] = {{5, 0, 16}};
    check(d3d9_gl::bind_shader_inputs(vertices, invalid_location, 1, shader) ==
          d3d9_gl::ShaderVertexResult::invalid_shader_input);
    check(shader.vertices.count == 1 && shader.locations[0] == 15);

    auto invalid_vertices = vertices;
    invalid_vertices.attributes[3].usage_index = 0;
    const d3d9_gl::ShaderVertexInput valid[] = {{0, 0, 0}};
    check(d3d9_gl::bind_shader_inputs(invalid_vertices, valid, 1, shader) ==
          d3d9_gl::ShaderVertexResult::invalid_vertex_plan);
    check(shader.vertices.count == 1 && shader.locations[0] == 15);
}

} // namespace

int main() {
    test_sparse_shader_locations_and_unused_declarations();
    test_native_shader_ir_locations();
    test_invalid_and_missing_inputs_preserve_output();
}
