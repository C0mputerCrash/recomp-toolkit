#include "../arena_draw.h"

#ifdef NDEBUG
#undef NDEBUG // Tests must run even in Release builds.
#endif
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#define TEST_GL_CALL __stdcall
#else
#define TEST_GL_CALL
#endif

namespace {

constexpr uint32_t array_buffer = 0x8892;
constexpr uint32_t stream_draw = 0x88e0;
constexpr uint32_t no_error = 0;
constexpr uint32_t invalid_value = 0x0501;
constexpr uint32_t already_signaled = 0x911a;

struct FakeGl {
    std::vector<uint8_t> storage;
    uint32_t bound_buffer = 0;
    uint32_t error = no_error;
    uint32_t buffer_data_calls = 0;
    uint32_t buffer_sub_data_calls = 0;
    uint32_t fence_calls = 0;
    uint32_t wait_calls = 0;
    uint32_t deleted_syncs = 0;
    uint32_t deleted_buffers = 0;
    uint32_t next_buffer = 1;
    uintptr_t next_sync = 1;

    static FakeGl *active;

    static void TEST_GL_CALL gen_buffers(int32_t count, uint32_t *buffers) {
        assert(count == 1);
        *buffers = active->next_buffer++;
    }

    static void TEST_GL_CALL delete_buffers(int32_t count, const uint32_t *buffers) {
        assert(count == 1 && *buffers == active->bound_buffer);
        ++active->deleted_buffers;
        active->bound_buffer = 0;
        active->storage.clear();
    }

    static void TEST_GL_CALL bind_buffer(uint32_t target, uint32_t buffer) {
        if (target != array_buffer || (buffer && buffer >= active->next_buffer)) {
            active->error = invalid_value;
            return;
        }
        active->bound_buffer = buffer;
    }

    static void TEST_GL_CALL buffer_data(uint32_t target, ptrdiff_t size, const void *data,
                                         uint32_t usage) {
        ++active->buffer_data_calls;
        if (target != array_buffer || !active->bound_buffer || size <= 0 || data ||
            usage != stream_draw) {
            active->error = invalid_value;
            return;
        }
        active->storage.assign(size_t(size), 0);
    }

    static void TEST_GL_CALL buffer_sub_data(uint32_t target, ptrdiff_t offset, ptrdiff_t size,
                                             const void *data) {
        ++active->buffer_sub_data_calls;
        if (target != array_buffer || !active->bound_buffer || offset < 0 || size <= 0 || !data ||
            size_t(offset) > active->storage.size() ||
            size_t(size) > active->storage.size() - size_t(offset)) {
            active->error = invalid_value;
            return;
        }
        std::memcpy(active->storage.data() + offset, data, size_t(size));
    }

    static d3d9_gl::GlSync TEST_GL_CALL fence_sync(uint32_t condition, uint32_t flags) {
        assert(condition == 0x9117 && flags == 0);
        ++active->fence_calls;
        return reinterpret_cast<d3d9_gl::GlSync>(active->next_sync++);
    }

    static uint32_t TEST_GL_CALL client_wait_sync(d3d9_gl::GlSync sync, uint32_t flags,
                                                  uint64_t timeout) {
        assert(sync && timeout && (flags == 1 || flags == 0));
        ++active->wait_calls;
        return already_signaled;
    }

    static void TEST_GL_CALL delete_sync(d3d9_gl::GlSync sync) {
        assert(sync);
        ++active->deleted_syncs;
    }

    static uint32_t TEST_GL_CALL get_error() {
        const uint32_t result = active->error;
        active->error = no_error;
        return result;
    }

    d3d9_gl::BufferArenaApi api() {
        return {gen_buffers, delete_buffers,   bind_buffer, buffer_data, buffer_sub_data,
                fence_sync,  client_wait_sync, delete_sync, get_error};
    }
};

FakeGl *FakeGl::active = nullptr;

struct FakeDraw {
    uint32_t object = 0;
    unsigned calls = 0, draws = 0;
    size_t attribute_offset = 0, index_offset = 0;
    void BindVertexArray(uint32_t vao) {
        assert(vao == 7);
        ++calls;
    }
    void BindBuffer(uint32_t target, uint32_t buffer) {
        assert((target == 0x8892 || target == 0x8893) && buffer == object);
        ++calls;
    }
    void EnableVertexAttribArray(uint32_t location) {
        assert(location == 3);
        ++calls;
    }
    void DisableVertexAttribArray(uint32_t) {
        ++calls;
    }
    void VertexAttribDivisor(uint32_t location, uint32_t divisor) {
        assert(location == 3 && divisor == 0);
        ++calls;
    }
    void VertexAttribPointer(uint32_t location, int components, uint32_t type, bool normalized,
                             int stride, const void *offset) {
        assert(location == 3 && components == 1 && type == 0x1406 && !normalized && stride == 4);
        attribute_offset = reinterpret_cast<uintptr_t>(offset);
        ++calls;
    }
    void DrawElementsBaseVertex(uint32_t mode, int count, uint32_t type, const void *offset,
                                int base) {
        assert(mode == 4 && count == 3 && type == 0x1403 && base == -1);
        index_offset = reinterpret_cast<uintptr_t>(offset);
        ++calls;
        ++draws;
    }
    void DrawElementsInstancedBaseVertex(uint32_t, int, uint32_t, const void *, int, int) {
        assert(false);
    }
    void DrawArrays(uint32_t mode, int first, int count) {
        assert(mode == 4 && first == 0 && count == 3);
        ++calls;
        ++draws;
    }
};

void test_arena_draw() {
    using namespace d3d9_gl;
    using Status = BufferArenaStatus;
    FakeGl storage;
    FakeGl::active = &storage;
    GlBufferArena arena(storage.api(), 64, 8);
    assert(arena.initialize().status == Status::ok);
    const float vertices[] = {99, 1, 2, 3};
    const uint16_t indices[] = {99, 1, 2, 3};
    const uint8_t padding[24]{};
    BufferSlice prefix, index, tail, reused;
    std::array<BufferSlice, 16> slices{};
    assert(arena.upload(padding, 8, prefix).status == Status::ok);
    assert(arena.upload(reinterpret_cast<const uint8_t *>(vertices), sizeof vertices, slices[0])
               .status == Status::ok);
    assert(arena.upload(reinterpret_cast<const uint8_t *>(indices), sizeof indices, index).status ==
           Status::ok);
    assert(arena.upload(padding, sizeof padding, tail).status == Status::ok);
    assert(slices[0].offset == 8 && index.offset == 24);

    PrimitivePlan primitive;
    IndexRange range;
    assert(primitive_plan(4, 1, primitive));
    assert(indexed_range(reinterpret_cast<const uint8_t *>(indices), sizeof indices, 101, 1,
                         primitive.count, -1, 1, 3, range));
    std::array<Stream, 16> streams{};
    streams[0] = {sizeof vertices, 4, 4, 1, true};
    const VertexElement elements[] = {{0, 0, 0, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}};
    VertexPlan vertex;
    assert(vertex_plan(elements, 2, streams, true, range.first, range.last, vertex));
    const ShaderVertexInput input{0, 0, 3};
    ShaderVertexPlan plan;
    assert(bind_shader_inputs(vertex, &input, 1, plan) == ShaderVertexResult::ok);
    FakeDraw gl;
    gl.object = arena.buffer();
    DrawSubmissionState state;
    auto bad = slices;
    ++bad[0].size;
    auto result =
        submit_arena_shader_draw(gl, arena, primitive, &range, -1, 0, plan, 7, bad, index, state);
    assert(result.arena.status == Status::invalid_slice && result.serial == 0 && gl.calls == 0);
    auto bad_plan = plan;
    bad_plan.vertices.attributes[0].offset = 8;
    result = submit_arena_shader_draw(gl, arena, primitive, &range, -1, 0, bad_plan, 7, slices,
                                      index, state);
    assert(result.arena.status == Status::invalid_request && result.serial == 0 && gl.calls == 0);
    auto bad_range = range;
    bad_range.byte_offset = 4;
    result = submit_arena_shader_draw(gl, arena, primitive, &bad_range, -1, 0, plan, 7, slices,
                                      index, state);
    assert(result.arena.status == Status::invalid_request && gl.calls == 0);

    result = submit_arena_shader_draw(gl, arena, primitive, &range, -1, 0, plan, 7, slices, index,
                                      state);
    assert(result.arena.status == Status::ok && result.serial == 1 &&
           result.submission == DrawSubmissionResult::submitted);
    assert(gl.draws == 1 && gl.attribute_offset == 12 && gl.index_offset == 26);
    assert(arena.retire(prefix).status == Status::ok);
    assert(arena.retire(slices[0]).status == Status::ok);
    assert(arena.retire(index).status == Status::ok);
    assert(arena.retire(tail).status == Status::ok);
    const unsigned calls = gl.calls;
    result = submit_arena_shader_draw(gl, arena, primitive, &range, -1, 0, plan, 7, slices, index,
                                      state);
    assert(result.arena.status == Status::invalid_slice && gl.calls == calls);
    assert(arena.upload(padding, sizeof padding, reused).status == Status::ok);
    // The unused retired tail is reused directly; the still-used earlier
    // slices do not need to be fenced because the ranges do not overlap.
    assert(reused.offset == 32 && storage.fence_calls == 0 && storage.wait_calls == 0);
    assert(storage.buffer_data_calls == 1);
    assert(arena.retire(reused).status == Status::ok);

    assert(arena.upload(reinterpret_cast<const uint8_t *>(vertices), sizeof vertices, slices[0])
               .status == Status::ok);
    result =
        submit_arena_shader_draw(gl, arena, primitive, nullptr, 0, 0, plan, 7, slices, {}, state);
    assert(result.arena.status == Status::ok && result.serial == 2 &&
           result.submission == DrawSubmissionResult::submitted && gl.draws == 2);
    assert(gl.attribute_offset == 36);
    assert(arena.shutdown().status == Status::ok);
}

} // namespace

#undef TEST_GL_CALL

int main() {
    FakeGl gl;
    FakeGl::active = &gl;
    d3d9_gl::GlBufferArena arena(gl.api(), 32, 8);
    assert(arena.initialize().status == d3d9_gl::BufferArenaStatus::ok);
    assert(arena.buffer() == 1 && arena.capacity() == 32);
    assert(gl.buffer_data_calls == 1 && gl.storage.size() == 32);
    d3d9_gl::GlBufferArena invalid_arena(gl.api(), 32, 3);
    assert(invalid_arena.initialize().status == d3d9_gl::BufferArenaStatus::invalid_request);
    assert(gl.buffer_data_calls == 1);

    const uint8_t first_bytes[16] = {1, 2, 3, 4};
    const uint8_t second_bytes[16] = {5, 6, 7, 8};
    const uint8_t wrapped_bytes[16] = {9, 10, 11, 12};
    d3d9_gl::BufferSlice first, second, wrapped;
    assert(arena.upload(first_bytes, sizeof(first_bytes), first).status ==
           d3d9_gl::BufferArenaStatus::ok);
    assert(first.offset == 0 && gl.storage[0] == 1 && gl.storage[3] == 4);

    uint64_t serial = 0;
    d3d9_gl::BufferSlice forged = first;
    forged.offset = 8;
    assert(arena.record_draw(&forged, 1, serial).status ==
           d3d9_gl::BufferArenaStatus::invalid_slice);
    assert(serial == 0);
    assert(arena.record_draw(&first, 1, serial).status == d3d9_gl::BufferArenaStatus::ok);
    assert(serial == 1);
    assert(arena.retire(first).status == d3d9_gl::BufferArenaStatus::ok);
    // Retired but still GPU-live is not a valid new draw generation.
    assert(arena.record_draw(&first, 1, serial).status ==
           d3d9_gl::BufferArenaStatus::invalid_slice);
    assert(serial == 0);

    assert(arena.upload(second_bytes, sizeof(second_bytes), second).status ==
           d3d9_gl::BufferArenaStatus::ok);
    assert(second.offset == 16 && gl.storage[16] == 5 && gl.storage[19] == 8);
    assert(arena.record_draw(&second, 1, serial).status == d3d9_gl::BufferArenaStatus::ok);
    assert(serial == 2);
    assert(arena.retire(second).status == d3d9_gl::BufferArenaStatus::ok);

    assert(arena.upload(wrapped_bytes, sizeof(wrapped_bytes), wrapped).status ==
           d3d9_gl::BufferArenaStatus::ok);
    assert(wrapped.offset == 0 && gl.storage[0] == 9 && gl.storage[3] == 12);
    assert(gl.fence_calls == 1 && gl.wait_calls == 1 && gl.deleted_syncs == 1);
    assert(gl.buffer_data_calls == 1 && gl.buffer_sub_data_calls == 3);

    assert(arena.record_draw(&first, 1, serial).status ==
           d3d9_gl::BufferArenaStatus::invalid_slice);
    assert(arena.retire(wrapped).status == d3d9_gl::BufferArenaStatus::ok);
    d3d9_gl::BufferSlice full;
    const uint8_t full_bytes[32]{};
    assert(arena.upload(full_bytes, sizeof(full_bytes), full).status ==
           d3d9_gl::BufferArenaStatus::ok);
    assert(full.offset == 0 && gl.buffer_data_calls == 1);
    assert(arena.shutdown().status == d3d9_gl::BufferArenaStatus::ok);
    assert(gl.deleted_buffers == 1 && arena.buffer() == 0);
    test_arena_draw();
}
