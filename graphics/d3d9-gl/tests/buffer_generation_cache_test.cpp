#include "../buffer_generation_cache.h"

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
    bool fail_upload = false;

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
        if (active->fail_upload || target != array_buffer || !active->bound_buffer || offset < 0 ||
            size <= 0 || !data || size_t(offset) > active->storage.size() ||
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

} // namespace

#undef TEST_GL_CALL

// Matches the CXX field/method names without linking the Rust or WGPU backend.
struct Resource {
    enum class Code { Ok, InvalidArgument };
    enum class Kind { Vertex, Index };
    struct Descriptor {
        Kind kind;
        uint32_t size;
        uint64_t generation;
    };
    struct Result {
        struct {
            Code code;
        } status;
        Descriptor descriptor;
    };
    Result result{{Code::Ok}, {Kind::Vertex, 16, 0}};
    std::vector<uint8_t> bytes = std::vector<uint8_t>(16, 1);
    mutable unsigned reads = 0;
    Result buffer_descriptor() const {
        return result;
    }
    const std::vector<uint8_t> &buffer_bytes() const {
        ++reads;
        return bytes;
    }
};

int main() {
    using namespace d3d9_gl;
    using Status = BufferArenaStatus;
    using Kind = BufferSnapshotKind;
    FakeGl gl;
    FakeGl::active = &gl;
    GlBufferArena arena(gl.api(), 32, 8);
    assert(arena.initialize().status == Status::ok);
    BufferGenerationCache cache(arena, 3);
    Resource vb, ib, small;
    ib.result.descriptor.kind = Resource::Kind::Index;
    ib.bytes.assign(16, 2);
    small.result.descriptor.size = 1;
    small.bytes.assign(1, 5);
    BufferSlice v1, v2, idx, out;

    assert(cache.resolve_resource(0, Kind::vertex, vb, out).status == Status::invalid_request);
    vb.result.status.code = Resource::Code::InvalidArgument;
    const auto reads = vb.reads;
    assert(cache.resolve_resource(1, Kind::vertex, vb, out).status == Status::invalid_request);
    assert(vb.reads == reads);
    vb.result.status.code = Resource::Code::Ok;
    assert(cache.resolve_resource(1, Kind::index, vb, out).status == Status::invalid_request);
    assert(vb.reads == reads);
    vb.bytes.pop_back();
    assert(cache.resolve_resource(1, Kind::vertex, vb, out).status == Status::invalid_request);
    vb.bytes.push_back(1);
    assert(cache.size() == 0 && gl.buffer_sub_data_calls == 0);

    // Generation zero is valid; unchanged generation does not upload again.
    assert(cache.resolve_resource(1, Kind::vertex, vb, v1).status == Status::ok);
    assert(cache.resolve_resource(1, Kind::vertex, vb, out).status == Status::ok);
    assert(out.allocation == v1.allocation && gl.buffer_sub_data_calls == 1);
    assert(cache.resolve_resource(2, Kind::index, ib, idx).status == Status::ok);
    assert(idx.offset == 16 && cache.size() == 2);
    assert(cache.resolve_resource(3, Kind::vertex, small, out).status == Status::retained_capacity);
    assert(!out.allocation && gl.buffer_sub_data_calls == 2);

    uint64_t serial = 0;
    BufferSlice used[] = {v1, idx};
    assert(arena.record_draw(used, 2, serial).status == Status::ok);
    vb.result.descriptor.generation = 1;
    vb.bytes.assign(16, 3);
    assert(cache.resolve_resource(1, Kind::vertex, vb, v2).status == Status::ok);
    assert(v2.allocation != v1.allocation && v2.offset == 0);
    assert(gl.fence_calls == 1 && gl.buffer_data_calls == 1 && gl.buffer_sub_data_calls == 3);
    assert(gl.storage[0] == 3 && gl.storage[16] == 2);

    vb.result.descriptor.generation = 0;
    assert(cache.resolve_resource(1, Kind::vertex, vb, out).status == Status::invalid_request);
    vb.result.descriptor.generation = 2;
    vb.bytes.assign(16, 4);
    // Replacing a same-sized generation reuses its retired tail range safely.
    assert(cache.resolve_resource(1, Kind::vertex, vb, out).status == Status::ok);
    assert(out.allocation != v2.allocation && gl.buffer_sub_data_calls == 4);
    assert(gl.storage[out.offset] == 4);
    vb.result.descriptor.generation = 1;
    assert(cache.resolve_resource(1, Kind::vertex, vb, out).status == Status::invalid_request);
    vb.result.descriptor.generation = 2;
    // A third live resource really does exceed the arena capacity; it retains
    // metadata but receives no stale or partial slice until the caller evicts.
    assert(cache.resolve_resource(3, Kind::vertex, small, out).status == Status::retained_capacity);
    assert(!out.allocation && gl.buffer_sub_data_calls == 4);
    assert(cache.evict(2).status == Status::ok);
    gl.fail_upload = true;
    small.result.descriptor.generation = 1;
    assert(cache.resolve_resource(3, Kind::vertex, small, out).status == Status::upload_failed);
    assert(!out.allocation);
    gl.fail_upload = false;
    assert(cache.resolve_resource(3, Kind::vertex, small, out).status == Status::ok);
    assert(gl.storage[out.offset] == 5);
    small.result.descriptor.generation = 0;
    assert(cache.resolve_resource(3, Kind::vertex, small, out).status == Status::invalid_request);
    small.result.descriptor.generation = 1;

    // Re-resolving an evicted generation uploads again; kind and size are
    // immutable until release, even if the entry has no GPU allocation.
    assert(cache.evict(3).status == Status::ok);
    assert(cache.resolve_resource(2, Kind::index, ib, idx).status == Status::ok);
    assert(cache.evict(2).status == Status::ok);
    ib.result.descriptor.kind = Resource::Kind::Vertex;
    assert(cache.resolve_resource(2, Kind::vertex, ib, idx).status == Status::invalid_request);
    ib.result.descriptor.kind = Resource::Kind::Index;
    ib.result.descriptor.size = 8;
    ib.bytes.resize(8);
    assert(cache.resolve_resource(2, Kind::index, ib, idx).status == Status::invalid_request);
    assert(cache.release(2).status == Status::ok);
    assert(cache.resolve_resource(2, Kind::index, ib, idx).status == Status::ok);
    assert(idx.size == 8);
    assert(cache.clear().status == Status::ok && cache.size() == 0);

    // A whole-arena resource must be replaceable: old storage is retired
    // before allocating a new generation (including generation after eviction).
    uint8_t full[32]{};
    assert(cache.resolve(7, Kind::vertex, 9, full, sizeof full, v1).status == Status::ok);
    assert(arena.record_draw(&v1, 1, serial).status == Status::ok);
    full[0] = 9;
    assert(cache.resolve(7, Kind::vertex, 10, full, sizeof full, v2).status == Status::ok);
    assert(v2.offset == 0 && v2.allocation != v1.allocation && gl.storage[0] == 9);
    assert(cache.clear().status == Status::ok);
    assert(arena.shutdown().status == Status::ok);
    assert(gl.buffer_data_calls == 1 && gl.deleted_buffers == 1);
}
