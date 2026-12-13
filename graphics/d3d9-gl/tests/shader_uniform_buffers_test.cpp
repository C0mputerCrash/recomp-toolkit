#include "../shader_uniform_buffers.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstring>
#include <map>
#include <vector>

#if defined(_WIN32)
#define TEST_APIENTRY __stdcall
#else
#define TEST_APIENTRY
#endif

namespace {

struct FakeGl {
    uint32_t next_buffer = 10;
    uint32_t generated = 0, deleted = 0, data_calls = 0, sub_data_calls = 0, base_calls = 0;
    uint32_t program = 0, uniform_1f_calls = 0, uniform_2f_calls = 0;
    int32_t uniform_1f_location = -1, uniform_2f_location = -1;
    float uniform_1f_value = 0, uniform_2f_x = 0, uniform_2f_y = 0;
    uint32_t bound_buffer = 0;
    std::map<uint32_t, std::vector<uint8_t>> buffers;
    std::map<uint32_t, uint32_t> bindings;
} gl;

void TEST_APIENTRY gen_buffers(int32_t count, uint32_t *ids) {
    for (int32_t i = 0; i < count; ++i) {
        ids[i] = gl.next_buffer++;
        ++gl.generated;
    }
}
void TEST_APIENTRY delete_buffers(int32_t count, const uint32_t *ids) {
    for (int32_t i = 0; i < count; ++i) {
        gl.buffers.erase(ids[i]);
        ++gl.deleted;
    }
}
void TEST_APIENTRY bind_buffer(uint32_t, uint32_t id) {
    gl.bound_buffer = id;
}
void TEST_APIENTRY buffer_data(uint32_t, ptrdiff_t size, const void *data, uint32_t) {
    auto &bytes = gl.buffers[gl.bound_buffer];
    bytes.resize(static_cast<size_t>(size));
    std::memcpy(bytes.data(), data, bytes.size());
    ++gl.data_calls;
}
void TEST_APIENTRY buffer_sub_data(uint32_t, ptrdiff_t offset, ptrdiff_t size, const void *data) {
    auto &bytes = gl.buffers[gl.bound_buffer];
    std::memcpy(bytes.data() + offset, data, static_cast<size_t>(size));
    ++gl.sub_data_calls;
}
void TEST_APIENTRY bind_buffer_base(uint32_t, uint32_t binding, uint32_t id) {
    gl.bindings[binding] = id;
    ++gl.base_calls;
}
uint32_t TEST_APIENTRY get_error() {
    return 0;
}
void TEST_APIENTRY use_program(uint32_t id) {
    gl.program = id;
}
void TEST_APIENTRY uniform_1f(int32_t location, float value) {
    gl.uniform_1f_location = location;
    gl.uniform_1f_value = value;
    ++gl.uniform_1f_calls;
}
void TEST_APIENTRY uniform_2f(int32_t location, float x, float y) {
    gl.uniform_2f_location = location;
    gl.uniform_2f_x = x;
    gl.uniform_2f_y = y;
    ++gl.uniform_2f_calls;
}

d3d9_gl::UniformBufferApi api() {
    return {gen_buffers,      delete_buffers, bind_buffer, buffer_data, buffer_sub_data,
            bind_buffer_base, get_error,      use_program, uniform_1f,  uniform_2f};
}

float read_float(const uint8_t *bytes, size_t offset) {
    float value = 0;
    std::memcpy(&value, bytes + offset, sizeof(value));
    return value;
}

void packed_blocks_match_the_translated_std140_layout() {
    std::vector<float> vertex_float(256 * 4);
    std::vector<float> pixel_float(224 * 4);
    std::vector<int32_t> vertex_int(16 * 4);
    std::vector<int32_t> pixel_int(16 * 4);
    std::vector<uint32_t> vertex_bool(16), pixel_bool(16);
    vertex_float[0] = 2.5f;
    pixel_float.back() = 9.5f;
    vertex_int[3] = -7;
    pixel_int[4] = 17;
    vertex_bool[5] = 1;
    pixel_bool[6] = 1;
    d3d9_gl::ShaderUniformInput input{
        vertex_float.data(),
        vertex_float.size(),
        pixel_float.data(),
        pixel_float.size(),
        vertex_int.data(),
        vertex_int.size(),
        pixel_int.data(),
        pixel_int.size(),
        vertex_bool.data(),
        vertex_bool.size(),
        pixel_bool.data(),
        pixel_bool.size(),
        {1280, 720, 1, 128, 5, 3, 1, 0x80402010, 0x3f000000, 0x40000000, 0x40400000, 1, {}}};
    input.raster.sampler_lod_bias[15] = 0x3f800000;
    d3d9_gl::ShaderUniformBlocks blocks;
    std::string error;
    assert(d3d9_gl::build_shader_uniform_blocks(input, blocks, error));
    assert(error.empty());
    assert(blocks.size(0) == 4096 && blocks.size(1) == 272 && blocks.size(2) == 256 &&
           blocks.size(3) == 64 && blocks.size(4) == 3584 && blocks.size(5) == 112 &&
           blocks.size(6) == 256 && blocks.size(7) == 64);
    assert(blocks.vertex_float[0] == 2.5f && blocks.pixel_float.back() == 9.5f);
    assert(blocks.vertex_int[3] == -7 && blocks.pixel_int[4] == 17);
    assert(blocks.vertex_bool[5] == 1 && blocks.pixel_bool[6] == 1);
    assert(read_float(blocks.vertex_parameters.data(), 0) == 1.0f / 1280.0f);
    assert(read_float(blocks.vertex_parameters.data(), 4) == -1.0f / 720.0f);
    assert(read_float(blocks.vertex_parameters.data(), 16) == 1.0f);
    assert(read_float(blocks.pixel_parameters.data(), 0) == 128.0f / 255.0f);
    assert(read_float(blocks.pixel_parameters.data(), 16) == 64.0f / 255.0f);
    assert(read_float(blocks.pixel_parameters.data(), 20) == 32.0f / 255.0f);
    assert(read_float(blocks.pixel_parameters.data(), 24) == 16.0f / 255.0f);
    assert(read_float(blocks.pixel_parameters.data(), 28) == 128.0f / 255.0f);
    uint32_t packed = 0;
    std::memcpy(&packed, blocks.pixel_parameters.data() + 4, sizeof(packed));
    assert(packed == 5);
    std::memcpy(&packed, blocks.pixel_parameters.data() + 8, sizeof(packed));
    assert(packed == 3);
    std::memcpy(&packed, blocks.pixel_parameters.data() + 12, sizeof(packed));
    assert(packed == 1);
    std::memcpy(&packed, blocks.pixel_parameters.data() + 48 + 15 * 4, sizeof(packed));
    assert(packed == 0x3f800000);

    input.raster.viewport_width = 0;
    assert(!d3d9_gl::build_shader_uniform_blocks(input, blocks, error));
    assert(!error.empty());
}

void uniform_buffers_upload_once_then_only_changed_blocks() {
    gl = {};
    d3d9_gl::ShaderUniformBlocks blocks;
    blocks.vertex_float[0] = 1.0f;
    std::string error;
    {
        d3d9_gl::ShaderUniformBuffers buffers(api());
        assert(buffers.initialize(error));
        assert(gl.generated == 8 && buffers.buffers()[0] != 0 && buffers.buffers()[7] != 0);
        assert(buffers.bind(42, blocks, true, true, 1280, 720, error));
        assert(gl.program == 42 && gl.data_calls == 8 && gl.sub_data_calls == 0);
        assert(gl.base_calls == 8 && gl.bindings.size() == 8);
        assert(gl.uniform_1f_calls == 1 && gl.uniform_1f_location == 0 &&
               gl.uniform_1f_value == 720.0f);
        assert(gl.uniform_2f_calls == 1 && gl.uniform_2f_location == 1 &&
               gl.uniform_2f_x == 1280.0f && gl.uniform_2f_y == 720.0f);
        assert(buffers.bind(42, blocks, false, false, 1280, 720, error));
        assert(gl.data_calls == 8 && gl.sub_data_calls == 0 && gl.base_calls == 16);
        blocks.pixel_parameters[48] = 0x7f;
        assert(buffers.bind(42, blocks, false, false, 1280, 720, error));
        assert(gl.data_calls == 8 && gl.sub_data_calls == 1);
        assert(gl.buffers.at(buffers.buffers()[5])[48] == 0x7f);
    }
    assert(gl.deleted == 8 && gl.buffers.empty());
}

void invalid_bind_does_not_issue_gl_calls() {
    gl = {};
    d3d9_gl::ShaderUniformBuffers buffers(api());
    std::string error;
    d3d9_gl::ShaderUniformBlocks blocks;
    assert(!buffers.bind(1, blocks, false, false, 1, 1, error));
    assert(!error.empty() && gl.program == 0 && gl.generated == 0);
}

} // namespace

int main() {
    packed_blocks_match_the_translated_std140_layout();
    uniform_buffers_upload_once_then_only_changed_blocks();
    invalid_bind_does_not_issue_gl_calls();
}
