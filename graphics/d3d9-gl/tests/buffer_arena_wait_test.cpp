#include "../buffer_arena.h"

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
    uint32_t wait_result = 0x911b;
    uint32_t wait_error = 0;
    d3d9_gl::GlSync last_waited = nullptr;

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
        assert(sync && timeout == 5000000ULL && flags == 1);
        ++active->wait_calls;
        active->last_waited = sync;
        active->error = active->wait_error;
        return active->wait_result;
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

} // namespace

#undef TEST_GL_CALL

int main() {
    using namespace d3d9_gl;
    using Status = BufferArenaStatus;
    FakeGl gl;
    FakeGl::active = &gl;
    GlBufferArena arena(gl.api(), 16, 8);
    assert(arena.initialize().status == Status::ok);
    const uint8_t original[16] = {1, 2, 3, 4};
    const uint8_t replacement[16] = {5, 6, 7, 8};
    BufferSlice first, next;
    assert(arena.upload(original, sizeof original, first).status == Status::ok);
    uint64_t serial = 0;
    assert(arena.record_draw(&first, 1, serial).status == Status::ok);
    assert(arena.retire(first).status == Status::ok);

    // Timeouts must return to the caller, preserve storage and reuse the fence.
    for (unsigned attempt = 1; attempt <= 3; ++attempt) {
        next = first;
        const auto result = arena.upload(replacement, sizeof replacement, next);
        assert(result.status == Status::pending_gpu_use && result.gl_error == 0);
        assert(!next.allocation && gl.wait_calls == attempt && gl.fence_calls == 1);
        assert(gl.deleted_syncs == 0 && gl.buffer_sub_data_calls == 1);
        assert(std::memcmp(gl.storage.data(), original, sizeof original) == 0);
    }
    const auto fence = gl.last_waited;
    gl.wait_result = 0x911d; // GL_WAIT_FAILED, with and without a driver error
    assert(arena.upload(replacement, sizeof replacement, next).status == Status::wait_failed);
    gl.wait_error = invalid_value;
    auto result = arena.upload(replacement, sizeof replacement, next);
    assert(result.status == Status::driver_error && result.gl_error == invalid_value);
    // Even an inconsistent signaled result plus error must not free storage.
    gl.wait_result = already_signaled;
    result = arena.upload(replacement, sizeof replacement, next);
    assert(result.status == Status::driver_error && !next.allocation);
    assert(gl.wait_calls == 6 && gl.fence_calls == 1 && gl.last_waited == fence);
    assert(gl.buffer_sub_data_calls == 1 && gl.deleted_syncs == 0);
    assert(std::memcmp(gl.storage.data(), original, sizeof original) == 0);

    gl.wait_error = 0;
    gl.wait_result = 0x911c; // GL_CONDITION_SATISFIED
    assert(arena.upload(replacement, sizeof replacement, next).status == Status::ok);
    assert(next.offset == 0 && next.allocation != first.allocation);
    assert(gl.wait_calls == 7 && gl.fence_calls == 1 && gl.deleted_syncs == 1);
    assert(gl.buffer_data_calls == 1 && gl.buffer_sub_data_calls == 2);
    assert(std::memcmp(gl.storage.data(), replacement, sizeof replacement) == 0);

    // An unresolved fence is also released by explicit shutdown.
    assert(arena.record_draw(&next, 1, serial).status == Status::ok);
    assert(arena.retire(next).status == Status::ok);
    gl.wait_result = 0x911b;
    assert(arena.upload(original, sizeof original, first).status == Status::pending_gpu_use);
    assert(gl.fence_calls == 2 && gl.deleted_syncs == 1);
    assert(arena.shutdown().status == Status::ok);
    assert(gl.deleted_syncs == 2 && gl.deleted_buffers == 1);
}
