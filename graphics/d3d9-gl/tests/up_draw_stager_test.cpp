#include "up_draw_stager.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

#if defined(_WIN32)
#define TEST_CALL __stdcall
#else
#define TEST_CALL
#endif

struct FakeArenaGl {
    uint32_t next_buffer = 1;
    std::vector<uint8_t> storage;
    uint32_t error = 0;
} g_gl;

void TEST_CALL gen_buffers(int32_t n, uint32_t *out) {
    for (int32_t i = 0; i < n; ++i)
        out[i] = g_gl.next_buffer++;
}
void TEST_CALL delete_buffers(int32_t, const uint32_t *) {}
void TEST_CALL bind_buffer(uint32_t, uint32_t) {}
void TEST_CALL buffer_data(uint32_t, ptrdiff_t size, const void *data, uint32_t) {
    g_gl.storage.assign(size_t(size), 0);
    if (data && size > 0)
        std::memcpy(g_gl.storage.data(), data, size_t(size));
}
void TEST_CALL buffer_sub_data(uint32_t, ptrdiff_t offset, ptrdiff_t size, const void *data) {
    std::memcpy(g_gl.storage.data() + size_t(offset), data, size_t(size));
}
d3d9_gl::GlSync TEST_CALL fence_sync(uint32_t, uint32_t) {
    return reinterpret_cast<d3d9_gl::GlSync>(uintptr_t(0x1234));
}
uint32_t TEST_CALL client_wait_sync(d3d9_gl::GlSync, uint32_t, uint64_t) {
    return 0x911au;
}
void TEST_CALL delete_sync(d3d9_gl::GlSync) {}
uint32_t TEST_CALL get_error() {
    const uint32_t e = g_gl.error;
    g_gl.error = 0;
    return e;
}

d3d9_gl::BufferArenaApi make_api() {
    return {gen_buffers, delete_buffers,   bind_buffer, buffer_data, buffer_sub_data,
            fence_sync,  client_wait_sync, delete_sync, get_error};
}

} // namespace

int main() {
    using namespace d3d9_gl;
    g_gl = {};

    GlBufferArena arena(make_api(), 1024, 16);
    assert(arena.initialize().status == BufferArenaStatus::ok);

    // Non-indexed DrawPrimitiveUP: triangle strip (type 5) with 2 primitives => 4 vertices.
    std::vector<uint8_t> verts(4 * 16, 0);
    for (size_t i = 0; i < verts.size(); ++i)
        verts[i] = uint8_t(i + 1);

    const auto empty = stage_draw_primitive_up(arena, 4, 0, verts.data(), 16, verts.size());
    assert(empty.status == UpDrawStatus::empty && empty.primitive.count == 0);

    const auto up = stage_draw_primitive_up(arena, 5, 2, verts.data(), 16, verts.size());
    assert(up.status == UpDrawStatus::ok && !up.indexed);
    assert(up.primitive.mode == 5 && up.primitive.count == 4);
    assert(up.vertex_slice.size == 64 && up.vertex_stride == 16 && up.vertex_count == 4);
    assert(std::memcmp(g_gl.storage.data() + up.vertex_slice.offset, verts.data(), 64) == 0);

    // Bounds rejection: fewer bytes than needed.
    assert(stage_draw_primitive_up(arena, 5, 2, verts.data(), 16, 63).status ==
           UpDrawStatus::invalid_request);
    assert(stage_draw_primitive_up(arena, 99, 1, verts.data(), 16, 64).status ==
           UpDrawStatus::invalid_request);

    // Indexed DrawIndexedPrimitiveUP with non-zero min_vertex_index (compact + index rebase).
    std::vector<uint8_t> big_verts(10 * 12, 0);
    for (uint32_t v = 0; v < 10; ++v)
        big_verts[v * 12] = uint8_t(0xa0 + v);
    const uint16_t indices16[] = {4, 5, 6, 4, 6, 7};
    std::vector<uint8_t> scratch;
    const auto iup = stage_draw_indexed_primitive_up(
        arena, 4, 4, 4, 2, reinterpret_cast<const uint8_t *>(indices16), 101, sizeof(indices16),
        big_verts.data(), 12, big_verts.size(), scratch);
    assert(iup.status == UpDrawStatus::ok && iup.indexed);
    assert(iup.primitive.mode == 4 && iup.primitive.count == 6);
    assert(iup.vertex_slice.size == 48 && iup.index_slice.size == 12);
    assert(iup.index_range.first == 0 && iup.index_range.last == 3 &&
           iup.index_range.gl_type == 0x1403u);
    assert(g_gl.storage[iup.vertex_slice.offset] == 0xa4);
    assert(g_gl.storage[iup.vertex_slice.offset + 36] == 0xa7);
    const uint16_t expected_rebased[] = {0, 1, 2, 0, 2, 3};
    assert(std::memcmp(g_gl.storage.data() + iup.index_slice.offset, expected_rebased, 12) == 0);

    // Out-of-range index fails closed.
    const uint16_t bad_indices[] = {4, 5, 8};
    assert(stage_draw_indexed_primitive_up(
               arena, 4, 4, 4, 1, reinterpret_cast<const uint8_t *>(bad_indices), 101,
               sizeof(bad_indices), big_verts.data(), 12, big_verts.size(), scratch)
               .status == UpDrawStatus::invalid_request);

    // 32-bit indices with min_vertex_index == 0 upload directly without scratch.
    const uint32_t indices32[] = {0, 1, 2};
    scratch.clear();
    const auto iup32 = stage_draw_indexed_primitive_up(
        arena, 4, 0, 3, 1, reinterpret_cast<const uint8_t *>(indices32), 102, sizeof(indices32),
        big_verts.data(), 12, big_verts.size(), scratch);
    assert(iup32.status == UpDrawStatus::ok && iup32.index_range.gl_type == 0x1405u &&
           scratch.empty());

    assert(arena.shutdown().status == BufferArenaStatus::ok);
    std::puts("PASS D3D9 GL UP draw stager");
    return 0;
}
