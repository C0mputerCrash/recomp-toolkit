#include "../guest_texture_shadow.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <utility>
#include <vector>

using namespace d3d9_gl;

namespace {

constexpr std::uint32_t a8r8g8b8 = 21;
constexpr std::uint32_t dxt1 = 0x31545844;
constexpr std::uint32_t dxt5 = 0x35545844;
constexpr std::uint32_t pool_default = 0;
constexpr std::uint32_t pool_managed = 1;
constexpr std::uint32_t pool_system = 2;
constexpr std::uint32_t usage_dynamic = 0x200;
constexpr std::uint32_t usage_autogen = 0x400;
constexpr std::uint32_t lock_readonly = 0x10;
constexpr std::uint32_t lock_nooverwrite = 0x1000;
constexpr std::uint32_t lock_discard = 0x2000;
constexpr std::uint32_t lock_donotwait = 0x4000;
constexpr std::uint32_t lock_no_dirty_update = 0x8000;
constexpr std::uint32_t out_pointer = 0x80;

using Status = NativeGuestTextureStatus;

struct GuestHeap {
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(1u << 20);
    std::map<std::uint32_t, std::uint32_t> allocations;
    std::uint32_t next = 0x1000;
    std::uint64_t generation = 1;
};

std::uint32_t validate(void *context, std::uint32_t address, std::uint32_t size) {
    auto &heap = *static_cast<GuestHeap *>(context);
    return address != 0 && address <= heap.bytes.size() && size <= heap.bytes.size() - address;
}

std::uint32_t read(void *context, std::uint32_t address, std::uint8_t *out, std::uint32_t size) {
    if (!validate(context, address, size))
        return 0;
    if (size)
        std::memcpy(out, static_cast<GuestHeap *>(context)->bytes.data() + address, size);
    return 1;
}

std::uint32_t write(void *context, std::uint32_t address, const std::uint8_t *bytes,
                    std::uint32_t size) {
    if (!validate(context, address, size))
        return 0;
    if (size)
        std::memcpy(static_cast<GuestHeap *>(context)->bytes.data() + address, bytes, size);
    return 1;
}

std::uint32_t allocate(void *context, std::uint32_t size, std::uint32_t alignment) {
    auto &heap = *static_cast<GuestHeap *>(context);
    if (!size || !alignment || (alignment & (alignment - 1)))
        return 0;
    const std::uint32_t address = (heap.next + alignment - 1) & ~(alignment - 1);
    if (!validate(context, address, size))
        return 0;
    heap.allocations.emplace(address, size);
    heap.next = address + size;
    return address;
}

std::uint32_t release_block(void *context, std::uint32_t address, std::uint64_t generation) {
    auto &heap = *static_cast<GuestHeap *>(context);
    if (generation != heap.generation)
        return 0;
    return heap.allocations.erase(address) == 1;
}

std::uint64_t current_generation(void *context) {
    return static_cast<GuestHeap *>(context)->generation;
}

NativeGuestMemory callbacks(GuestHeap &heap) {
    return {&heap, validate, read, write, allocate, release_block, current_generation};
}

std::uint32_t get_u32(const GuestHeap &heap, std::uint32_t address) {
    const auto *p = heap.bytes.data() + address;
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}

NativeTextureBox rect(int left, int top, int right, int bottom) {
    return {left, top, right, bottom, 0, 1};
}

struct Fixture {
    CpuShadowResources resources;
    GuestHeap heap;
    NativeGuestMemory memory = callbacks(heap);
    NativeGuestTextureBudget budget;
    NativeGuestTexture texture;
};

void create_texture(Fixture &f, std::uint32_t id, NativeResourceKind kind, std::uint32_t width,
                    std::uint32_t height, std::uint32_t depth, std::uint32_t levels,
                    std::uint32_t format, std::uint32_t usage = 0,
                    std::uint32_t pool = pool_managed) {
    assert(f.resources.create(id, make_native_texture_descriptor(kind, width, height, depth, levels,
                                                                 format, usage, pool)));
}

void lock_rect_stages_writes_and_reports_pitch() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::texture_2d, 4, 4, 1, 1, a8r8g8b8);
    assert(!f.resources.texture_snapshot(1, 0, 0));

    const auto region = rect(1, 1, 3, 3);
    auto locked =
        f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, &region, 0, out_pointer);
    assert(locked && locked.pitch == 16);
    const auto staging = f.texture.staging_address(0, 0);
    assert(locked.pointer == staging + 16 + 4);
    assert(get_u32(f.heap, out_pointer) == 16 &&
           get_u32(f.heap, out_pointer + 4) == locked.pointer);
    assert(f.texture.locked(0, 0) && f.texture.any_locked() && f.texture.sync_pending());
    for (std::uint32_t i = 0; i < 64; ++i)
        assert(f.heap.bytes[staging + i] == 0);

    std::memset(f.heap.bytes.data() + locked.pointer, 0xaa, 8);
    std::memset(f.heap.bytes.data() + locked.pointer + 16, 0xbb, 8);
    f.heap.bytes[staging] = 0x77; // outside the locked region: never copied back
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    assert(!f.texture.locked(0, 0) && !f.texture.sync_pending());

    auto snapshot = f.resources.texture_snapshot(1, 0, 0);
    assert(snapshot && snapshot.bytes->size() == 64);
    assert(snapshot.subresource.row_pitch == 16 && snapshot.subresource.slice_pitch == 64);
    assert((*snapshot.bytes)[0] == 0 && (*snapshot.bytes)[20] == 0xaa &&
           (*snapshot.bytes)[27] == 0xaa && (*snapshot.bytes)[28] == 0 &&
           (*snapshot.bytes)[36] == 0xbb && (*snapshot.bytes)[43] == 0xbb);
    assert(f.texture.generation(0, 0) == 1);
    NativeTextureBox dirty;
    assert(f.texture.dirty_box(0, 0, dirty) && dirty.left == 1 && dirty.top == 1 &&
           dirty.right == 3 && dirty.bottom == 3);
    f.texture.clear_dirty(0, 0);
    assert(!f.texture.dirty_box(0, 0, dirty));

    const auto before = snapshot.generation;
    locked = f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, lock_readonly,
                                 out_pointer);
    assert(locked && locked.pointer == staging && f.texture.staging_address(0, 0) == staging);
    assert(f.heap.bytes[staging + 20] == 0xaa && f.heap.bytes[staging] == 0);
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    assert(f.resources.texture_snapshot(1, 0, 0).generation == before);
    assert(f.texture.generation(0, 0) == 1 && !f.texture.dirty_box(0, 0, dirty));

    assert(f.texture.release(f.budget, f.memory) == Status::ok);
    assert(f.heap.allocations.empty() && !f.texture.any_locked());
}

void unchanged_writes_keep_generation_and_no_dirty_update_is_honored() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::texture_2d, 2, 2, 1, 1, a8r8g8b8);
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr,
                               lock_no_dirty_update, out_pointer));
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    NativeTextureBox dirty;
    assert(!f.texture.dirty_box(0, 0, dirty));
    // The first write materializes the shadow even when every byte is zero.
    auto snapshot = f.resources.texture_snapshot(1, 0, 0);
    assert(snapshot && f.texture.generation(0, 0) == 1);
    const auto generation = snapshot.generation;
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer));
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    assert(f.resources.texture_snapshot(1, 0, 0).generation == generation);
    assert(f.texture.generation(0, 0) == 1 && f.texture.dirty_box(0, 0, dirty));
    assert(dirty.right == 2 && dirty.bottom == 2);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);
}

void lock_state_and_flag_validation() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::texture_2d, 4, 4, 1, 1, a8r8g8b8);
    create_texture(f, 2, NativeResourceKind::texture_2d, 4, 4, 1, 1, a8r8g8b8, usage_dynamic,
                   pool_default);
    create_texture(f, 3, NativeResourceKind::texture_2d, 4, 4, 1, 1, a8r8g8b8, 0, pool_default);
    assert(
        f.resources.create(4, make_native_surface_descriptor(4, 4, a8r8g8b8, 0, pool_system, 0)));
    auto attempt = [&](std::uint32_t id, std::uint32_t flags, const NativeTextureBox *r = nullptr,
                       std::uint32_t face = 0, std::uint32_t level = 0) {
        NativeGuestTexture scratch;
        NativeGuestTextureBudget budget;
        return scratch.lock_rect(f.resources, id, budget, f.memory, face, level, r, flags,
                                 out_pointer);
    };
    assert(attempt(1, 0x40000).status == Status::invalid_request);
    assert(attempt(1, lock_nooverwrite).status == Status::invalid_request);
    assert(attempt(1, lock_donotwait).status == Status::invalid_request);
    assert(attempt(4, lock_donotwait).status == Status::ok);
    assert(attempt(1, lock_readonly | lock_discard).status == Status::invalid_request);
    assert(attempt(1, lock_discard).status == Status::invalid_request);
    assert(attempt(2, lock_discard).status == Status::ok);
    assert(attempt(3, 0).status == Status::invalid_request);
    assert(attempt(2, 0).status == Status::ok);
    assert(attempt(99, 0).status == Status::invalid_resource);
    assert(attempt(1, 0, nullptr, 1, 0).status == Status::invalid_request);
    assert(attempt(1, 0, nullptr, 0, 1).status == Status::invalid_request);
    const auto empty = rect(2, 2, 2, 3);
    const auto negative = rect(-1, 0, 2, 2);
    const auto outside = rect(0, 0, 5, 2);
    assert(attempt(1, 0, &empty).status == Status::invalid_request);
    assert(attempt(1, 0, &negative).status == Status::invalid_request);
    assert(attempt(1, 0, &outside).status == Status::invalid_request);

    NativeGuestTexture texture;
    NativeGuestTextureBudget budget;
    assert(texture.unlock(f.resources, 1, budget, f.memory, 0, 0) == Status::not_locked);
    assert(texture.lock_rect(f.resources, 1, budget, f.memory, 0, 0, nullptr, 0, out_pointer));
    assert(
        texture.lock_rect(f.resources, 1, budget, f.memory, 0, 0, nullptr, 0, out_pointer).status ==
        Status::already_locked);
    assert(texture.lock_box(f.resources, 1, budget, f.memory, 0, nullptr, 0, out_pointer).status ==
           Status::invalid_resource);
    assert(texture.unlock(f.resources, 1, budget, f.memory, 0, 0) == Status::ok);
    assert(texture.lock_rect(f.resources, 1, budget, f.memory, 0, 0, nullptr, 0, 0).status ==
           Status::invalid_memory);
    assert(
        texture.lock_rect(f.resources, 1, budget, f.memory, 0, 0, nullptr, 0, 0xfffffffc).status ==
        Status::invalid_memory);
    NativeGuestMemory broken = f.memory;
    broken.read = nullptr;
    assert(
        texture.lock_rect(f.resources, 1, budget, broken, 0, 0, nullptr, 0, out_pointer).status ==
        Status::invalid_memory);
    assert(texture.release(budget, f.memory) == Status::ok);
}

void independent_levels_and_cube_faces_lock_concurrently() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::cube, 4, 4, 1, 3, a8r8g8b8);
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 5, 1, nullptr, 0, out_pointer));
    assert(get_u32(f.heap, out_pointer) == 8);
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer));
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 5, 2, nullptr, 0, out_pointer));
    assert(get_u32(f.heap, out_pointer) == 4);
    f.heap.bytes[f.texture.staging_address(5, 1) + 7] = 9;
    assert(f.texture.sync(f.resources, 1, f.memory) == Status::ok);
    assert(f.resources.texture_snapshot(1, 5, 1).bytes->at(7) == 9);
    assert(f.texture.locked(5, 1) && f.texture.locked(0, 0) && !f.texture.locked(5, 0));
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> open{{5, 1}, {0, 0}, {5, 2}};
    for (const auto &[face, level] : open)
        assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, face, level) == Status::ok);
    assert(f.resources.texture_snapshot(1, 5, 2).bytes->size() == 4);
    assert(f.resources.texture_snapshot(1, 0, 0).bytes->size() == 64);
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 6, 0, nullptr, 0, out_pointer)
               .status == Status::invalid_request);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);
    assert(f.heap.allocations.empty());
}

void compressed_locks_enforce_block_rules() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::texture_2d, 10, 6, 1, 3, dxt1);
    create_texture(f, 2, NativeResourceKind::texture_2d, 8, 8, 1, 1, dxt5);
    auto locked =
        f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer);
    assert(locked && locked.pitch == 24 && f.heap.allocations.begin()->second == 48);
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    const auto level1 = f.resources.texture_snapshot(1, 0, 0);
    assert(level1.subresource.row_pitch == 24 && level1.subresource.slice_pitch == 48);

    auto try_lock = [&](std::uint32_t id, std::uint32_t level, const NativeTextureBox &box) {
        NativeGuestTexture scratch;
        NativeGuestTextureBudget budget;
        const auto result =
            scratch.lock_rect(f.resources, id, budget, f.memory, 0, level, &box, 0, out_pointer);
        scratch.release(budget, f.memory);
        return result;
    };
    assert(try_lock(1, 0, rect(4, 4, 10, 6)));
    assert(try_lock(1, 0, rect(0, 0, 10, 6)));
    assert(try_lock(1, 0, rect(8, 4, 10, 6)));
    assert(try_lock(1, 0, rect(4, 0, 8, 4)));
    assert(!try_lock(1, 0, rect(1, 0, 8, 4)));
    assert(!try_lock(1, 0, rect(0, 2, 8, 4)));
    assert(!try_lock(1, 0, rect(0, 0, 6, 4)));
    assert(!try_lock(1, 0, rect(0, 0, 8, 5)));
    const auto tail = try_lock(1, 0, rect(8, 4, 10, 6));
    assert(tail.pitch == 24);

    // Level 2 of a 10x6 texture is 2x1: one block.
    locked = f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 2, nullptr, 0, out_pointer);
    assert(locked && locked.pitch == 8);
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 2) == Status::ok);
    assert(f.resources.texture_snapshot(1, 0, 2).bytes->size() == 8);

    // DXT5 sub-block row: offset and size follow block rows and pitch.
    const auto bottom = rect(4, 4, 8, 8);
    NativeGuestTexture second;
    locked = second.lock_rect(f.resources, 2, f.budget, f.memory, 0, 0, &bottom, 0, out_pointer);
    assert(locked && locked.pitch == 32 &&
           locked.pointer == second.staging_address(0, 0) + 32 + 16);
    assert(second.unlock(f.resources, 2, f.budget, f.memory, 0, 0) == Status::ok);
    assert(second.release(f.budget, f.memory) == Status::ok);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);

    create_texture(f, 3, NativeResourceKind::texture_2d, 4, 4, 1, 1, 0x32545844);
    assert(f.texture.lock_rect(f.resources, 3, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer)
               .status == Status::unsupported_format);
}

void volume_locks_report_slice_pitch_and_box_offsets() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::volume, 4, 4, 4, 3, a8r8g8b8);
    const NativeTextureBox box{1, 1, 3, 3, 1, 3};
    auto locked = f.texture.lock_box(f.resources, 1, f.budget, f.memory, 0, &box, 0, out_pointer);
    assert(locked && locked.pitch == 16 && locked.slice_pitch == 64);
    assert(locked.pointer == f.texture.staging_address(0, 0) + 64 + 16 + 4);
    assert(get_u32(f.heap, out_pointer) == 16 && get_u32(f.heap, out_pointer + 4) == 64 &&
           get_u32(f.heap, out_pointer + 8) == locked.pointer);
    f.heap.bytes[locked.pointer] = 5;
    f.heap.bytes[locked.pointer + 64] = 6;
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    const auto snapshot = f.resources.texture_snapshot(1, 0, 0);
    assert(snapshot && snapshot.bytes->size() == 256 && snapshot.subresource.depth == 4 &&
           snapshot.subresource.slice_pitch == 64);
    assert((*snapshot.bytes)[84] == 5 && (*snapshot.bytes)[148] == 6);
    NativeTextureBox dirty;
    assert(f.texture.dirty_box(0, 0, dirty) && dirty.front == 1 && dirty.back == 3);

    const auto bad_depth = NativeTextureBox{0, 0, 4, 4, 2, 5};
    const auto empty_depth = NativeTextureBox{0, 0, 4, 4, 2, 2};
    assert(f.texture.lock_box(f.resources, 1, f.budget, f.memory, 0, &bad_depth, 0, out_pointer)
               .status == Status::invalid_request);
    assert(f.texture.lock_box(f.resources, 1, f.budget, f.memory, 0, &empty_depth, 0, out_pointer)
               .status == Status::invalid_request);
    // Level 2 is 1x1x1.
    locked = f.texture.lock_box(f.resources, 1, f.budget, f.memory, 2, nullptr, 0, out_pointer);
    assert(locked && locked.pitch == 4 && locked.slice_pitch == 4);
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 2) == Status::ok);
    assert(f.texture.add_dirty_box(f.resources, 1, nullptr) == Status::ok);
    assert(f.texture.dirty_box(0, 0, dirty) && dirty.right == 4 && dirty.back == 4 &&
           dirty.front == 0);
    const auto outside = NativeTextureBox{0, 0, 5, 4, 0, 1};
    assert(f.texture.add_dirty_box(f.resources, 1, &outside) == Status::invalid_request);
    assert(f.texture.add_dirty_rect(f.resources, 1, 0, nullptr) == Status::invalid_resource);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);
}

void surface_dirty_rects_and_discard() {
    Fixture f;
    assert(f.resources.create(
        1, make_native_surface_descriptor(8, 8, a8r8g8b8, usage_dynamic, pool_system, 0)));
    NativeTextureBox dirty;
    const auto first = rect(2, 2, 4, 4);
    const auto second = rect(6, 1, 8, 3);
    assert(f.texture.add_dirty_rect(f.resources, 1, 0, &first) == Status::ok);
    assert(f.texture.add_dirty_rect(f.resources, 1, 0, &second) == Status::ok);
    assert(f.texture.dirty_box(0, 0, dirty) && dirty.left == 2 && dirty.top == 1 &&
           dirty.right == 8 && dirty.bottom == 4);
    const auto outside = rect(0, 0, 9, 4);
    assert(f.texture.add_dirty_rect(f.resources, 1, 0, &outside) == Status::invalid_request);
    assert(f.texture.add_dirty_rect(f.resources, 1, 1, nullptr) == Status::invalid_request);
    f.texture.clear_dirty(0, 0);

    const auto partial = rect(2, 2, 4, 4);
    auto locked = f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, &partial,
                                      lock_discard, out_pointer);
    assert(locked && locked.pointer == f.texture.staging_address(0, 0));
    assert(f.texture.dirty_box(0, 0, dirty) && dirty.left == 0 && dirty.right == 8 &&
           dirty.bottom == 8);
    f.heap.bytes[locked.pointer + 100] = 3;
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    assert(f.resources.texture_snapshot(1, 0, 0).bytes->at(100) == 3);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);
}

void retained_staging_refreshes_after_external_shadow_writes() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::texture_2d, 2, 2, 1, 1, a8r8g8b8);
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer));
    f.heap.bytes[f.texture.staging_address(0, 0)] = 1;
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    const auto staging = f.texture.staging_address(0, 0);
    assert(staging != 0 && f.heap.allocations.size() == 1);

    std::vector<std::uint8_t> replacement(16, 7);
    const auto snapshot = f.resources.texture_snapshot(1, 0, 0);
    assert(f.resources.write_subresource(1, snapshot.subresource, replacement.data(),
                                         replacement.size()));
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, lock_readonly,
                               out_pointer));
    assert(f.texture.staging_address(0, 0) == staging && f.heap.bytes[staging] == 7 &&
           f.heap.bytes[staging + 15] == 7);
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    assert(f.heap.allocations.size() == 1);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);
    assert(f.heap.allocations.empty());
}

void stale_heap_generation_and_budget_recovery() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::texture_2d, 2, 2, 1, 1, a8r8g8b8);
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer));
    ++f.heap.generation;
    assert(f.texture.sync(f.resources, 1, f.memory) == Status::stale_generation);
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::stale_generation);
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer)
               .status == Status::already_locked);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);
    assert(!f.texture.any_locked());
    f.heap.allocations.clear();
    // A fresh generation starts with a clean retained-byte budget.
    assert(f.texture.lock_rect(f.resources, 1, f.budget, f.memory, 0, 0, nullptr, 0, out_pointer));
    assert(f.texture.unlock(f.resources, 1, f.budget, f.memory, 0, 0) == Status::ok);
    assert(f.texture.release(f.budget, f.memory) == Status::ok);
    assert(f.heap.allocations.empty());

    // Allocation failure leaves no half-open lock behind.
    Fixture full;
    create_texture(full, 1, NativeResourceKind::texture_2d, 512, 512, 1, 1, a8r8g8b8);
    assert(
        full.texture
            .lock_rect(full.resources, 1, full.budget, full.memory, 0, 0, nullptr, 0, out_pointer)
            .status == Status::out_of_memory);
    assert(!full.texture.any_locked() && full.heap.allocations.empty());
}

void fill_surface(Fixture &f, std::uint32_t id, std::uint32_t face, std::uint32_t level,
                  std::uint8_t value) {
    f.texture = NativeGuestTexture{};
    NativeGuestTexture writer;
    NativeGuestTextureBudget budget;
    auto locked =
        writer.lock_rect(f.resources, id, budget, f.memory, face, level, nullptr, 0, out_pointer);
    assert(locked);
    NativeResourceDescriptor descriptor;
    assert(f.resources.descriptor(id, descriptor));
    const auto bytes = writer.staging_address(face, level);
    for (std::uint32_t i = 0;
         i < 4096 && f.heap.allocations.count(bytes) && i < f.heap.allocations.at(bytes); ++i)
        f.heap.bytes[bytes + i] = std::uint8_t(value + (i & 3));
    assert(writer.unlock(f.resources, id, budget, f.memory, face, level) == Status::ok);
    assert(writer.release(budget, f.memory) == Status::ok);
}

void update_surface_copies_rects_between_pools() {
    Fixture f;
    assert(
        f.resources.create(1, make_native_surface_descriptor(8, 8, a8r8g8b8, 0, pool_system, 0)));
    assert(
        f.resources.create(2, make_native_surface_descriptor(8, 8, a8r8g8b8, 0, pool_default, 0)));
    fill_surface(f, 1, 0, 0, 0x10);
    const auto source = f.resources.texture_snapshot(1, 0, 0);
    assert(source && source.bytes->size() == 256);

    NativeGuestTexture destination_locks;
    const auto src_rect = rect(2, 3, 5, 5);
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, &src_rect, 2, &destination_locks, 0,
                                 0, 4, 1) == Status::ok);
    const auto copied = f.resources.texture_snapshot(2, 0, 0);
    assert(copied && copied.bytes->size() == 256);
    for (std::uint32_t y = 0; y < 8; ++y)
        for (std::uint32_t x = 0; x < 8; ++x) {
            const bool inside = x >= 4 && x < 7 && y >= 1 && y < 3;
            for (std::uint32_t b = 0; b < 4; ++b) {
                const auto expected =
                    inside ? (*source.bytes)[(y + 2) * 32 + (x - 2) * 4 + b] : std::uint8_t(0);
                assert((*copied.bytes)[y * 32 + x * 4 + b] == expected);
            }
        }
    NativeTextureBox dirty;
    assert(destination_locks.dirty_box(0, 0, dirty) && dirty.left == 4 && dirty.top == 1 &&
           dirty.right == 7 && dirty.bottom == 3 && destination_locks.generation(0, 0) == 1);

    // A whole-surface update replaces everything, and a null rect is the full source.
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, nullptr, 2, nullptr, 0, 0, 0, 0) ==
           Status::ok);
    assert(*f.resources.texture_snapshot(2, 0, 0).bytes == *source.bytes);

    assert(native_update_surface(f.resources, 2, nullptr, 0, 0, nullptr, 1, nullptr, 0, 0, 0, 0) ==
           Status::invalid_request);
    const auto too_wide = rect(0, 0, 9, 2);
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, &too_wide, 2, nullptr, 0, 0, 0,
                                 0) == Status::invalid_request);
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, &src_rect, 2, nullptr, 0, 0, 6,
                                 0) == Status::invalid_request);
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, &src_rect, 2, nullptr, 0, 0, -1,
                                 0) == Status::invalid_request);
    assert(f.resources.create(3, make_native_surface_descriptor(8, 8, 22, 0, pool_default, 0)));
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, nullptr, 3, nullptr, 0, 0, 0, 0) ==
           Status::invalid_request);
    assert(
        f.resources.create(4, make_native_surface_descriptor(8, 8, a8r8g8b8, 0, pool_default, 4)));
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, nullptr, 4, nullptr, 0, 0, 0, 0) ==
           Status::invalid_request);

    NativeGuestTexture source_locks;
    NativeGuestTextureBudget budget;
    assert(source_locks.lock_rect(f.resources, 1, budget, f.memory, 0, 0, nullptr, lock_readonly,
                                  out_pointer));
    assert(native_update_surface(f.resources, 1, &source_locks, 0, 0, nullptr, 2, nullptr, 0, 0, 0,
                                 0) == Status::already_locked);
    assert(source_locks.unlock(f.resources, 1, budget, f.memory, 0, 0) == Status::ok);
    assert(source_locks.release(budget, f.memory) == Status::ok);
}

void update_surface_compressed_rectangles_follow_blocks() {
    Fixture f;
    assert(f.resources.create(1, make_native_surface_descriptor(8, 8, dxt1, 0, pool_system, 0)));
    assert(f.resources.create(2, make_native_surface_descriptor(8, 8, dxt1, 0, pool_default, 0)));
    fill_surface(f, 1, 0, 0, 0x40);
    const auto source = f.resources.texture_snapshot(1, 0, 0);
    assert(source && source.bytes->size() == 32);
    const auto block = rect(4, 4, 8, 8);
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, &block, 2, nullptr, 0, 0, 0, 4) ==
           Status::ok);
    const auto copied = f.resources.texture_snapshot(2, 0, 0);
    assert(copied && std::memcmp(copied.bytes->data() + 16, source.bytes->data() + 24, 8) == 0 &&
           (*copied.bytes)[0] == 0 && (*copied.bytes)[24] == 0);
    const auto misaligned = rect(2, 0, 8, 4);
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, &misaligned, 2, nullptr, 0, 0, 0,
                                 0) == Status::invalid_request);
    assert(native_update_surface(f.resources, 1, nullptr, 0, 0, &block, 2, nullptr, 0, 0, 2, 0) ==
           Status::invalid_request);
}

void update_texture_copies_matching_levels_and_validates_first() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::texture_2d, 8, 8, 1, 4, a8r8g8b8, 0, pool_system);
    create_texture(f, 2, NativeResourceKind::texture_2d, 8, 8, 1, 4, a8r8g8b8, 0, pool_default);
    create_texture(f, 3, NativeResourceKind::texture_2d, 4, 4, 1, 3, a8r8g8b8, 0, pool_default);
    for (std::uint32_t level = 0; level < 4; ++level)
        fill_surface(f, 1, 0, level, std::uint8_t(0x20 + level * 8));

    NativeGuestTexture destination_locks;
    assert(native_update_texture(f.resources, 1, nullptr, 2, &destination_locks) == Status::ok);
    for (std::uint32_t level = 0; level < 4; ++level) {
        const auto source = f.resources.texture_snapshot(1, 0, level);
        const auto copied = f.resources.texture_snapshot(2, 0, level);
        assert(copied && *copied.bytes == *source.bytes &&
               destination_locks.generation(0, level) == 1);
    }

    // A smaller destination takes the matching tail of the source chain.
    assert(native_update_texture(f.resources, 1, nullptr, 3, nullptr) == Status::ok);
    for (std::uint32_t level = 0; level < 3; ++level)
        assert(*f.resources.texture_snapshot(3, 0, level).bytes ==
               *f.resources.texture_snapshot(1, 0, level + 1).bytes);

    // Unwritten source levels copy as zeros.
    create_texture(f, 4, NativeResourceKind::texture_2d, 2, 2, 1, 2, a8r8g8b8, 0, pool_system);
    create_texture(f, 5, NativeResourceKind::texture_2d, 2, 2, 1, 2, a8r8g8b8, 0, pool_default);
    assert(native_update_texture(f.resources, 4, nullptr, 5, nullptr) == Status::ok);
    assert(f.resources.texture_snapshot(5, 0, 1).bytes->size() == 4);

    // Failures leave the destination untouched.
    create_texture(f, 6, NativeResourceKind::texture_2d, 8, 8, 1, 4, a8r8g8b8, 0, pool_default);
    NativeGuestTexture source_locks;
    NativeGuestTextureBudget budget;
    assert(source_locks.lock_rect(f.resources, 1, budget, f.memory, 0, 2, nullptr, lock_readonly,
                                  out_pointer));
    assert(native_update_texture(f.resources, 1, &source_locks, 6, nullptr) ==
           Status::already_locked);
    assert(!f.resources.texture_snapshot(6, 0, 0) && !f.resources.texture_snapshot(6, 0, 3));
    assert(source_locks.unlock(f.resources, 1, budget, f.memory, 0, 2) == Status::ok);
    assert(source_locks.release(budget, f.memory) == Status::ok);

    assert(native_update_texture(f.resources, 2, nullptr, 1, nullptr) == Status::invalid_request);
    assert(native_update_texture(f.resources, 3, nullptr, 2, nullptr) == Status::invalid_request);
    create_texture(f, 7, NativeResourceKind::cube, 8, 8, 1, 4, a8r8g8b8, 0, pool_default);
    assert(native_update_texture(f.resources, 1, nullptr, 7, nullptr) == Status::invalid_request);
    assert(
        f.resources.create(8, make_native_surface_descriptor(8, 8, a8r8g8b8, 0, pool_default, 0)));
    assert(native_update_texture(f.resources, 1, nullptr, 8, nullptr) == Status::invalid_resource);
}

void update_texture_handles_cubes_volumes_and_autogen() {
    Fixture f;
    create_texture(f, 1, NativeResourceKind::cube, 4, 4, 1, 2, a8r8g8b8, 0, pool_system);
    create_texture(f, 2, NativeResourceKind::cube, 4, 4, 1, 2, a8r8g8b8, 0, pool_default);
    for (std::uint32_t face = 0; face < 6; ++face)
        for (std::uint32_t level = 0; level < 2; ++level)
            fill_surface(f, 1, face, level, std::uint8_t(face * 16 + level));
    assert(native_update_texture(f.resources, 1, nullptr, 2, nullptr) == Status::ok);
    for (std::uint32_t face = 0; face < 6; ++face)
        for (std::uint32_t level = 0; level < 2; ++level)
            assert(*f.resources.texture_snapshot(2, face, level).bytes ==
                   *f.resources.texture_snapshot(1, face, level).bytes);

    create_texture(f, 3, NativeResourceKind::volume, 4, 4, 4, 3, a8r8g8b8, 0, pool_system);
    create_texture(f, 4, NativeResourceKind::volume, 4, 4, 4, 3, a8r8g8b8, 0, pool_default);
    NativeGuestTextureBudget budget;
    NativeGuestTexture writer;
    assert(writer.lock_box(f.resources, 3, budget, f.memory, 0, nullptr, 0, out_pointer));
    f.heap.bytes[writer.staging_address(0, 0) + 200] = 0x5a;
    assert(writer.unlock(f.resources, 3, budget, f.memory, 0, 0) == Status::ok);
    assert(writer.release(budget, f.memory) == Status::ok);
    assert(native_update_texture(f.resources, 3, nullptr, 4, nullptr) == Status::ok);
    const auto volume = f.resources.texture_snapshot(4, 0, 0);
    assert(volume && volume.subresource.depth == 4 && (*volume.bytes)[200] == 0x5a);
    assert(f.resources.texture_snapshot(4, 0, 2).bytes->size() == 4);

    // An autogen destination keeps one level and picks the matching source level.
    create_texture(f, 5, NativeResourceKind::texture_2d, 8, 8, 1, 4, a8r8g8b8, 0, pool_system);
    create_texture(f, 6, NativeResourceKind::texture_2d, 4, 4, 1, 1, a8r8g8b8, usage_autogen,
                   pool_default);
    fill_surface(f, 5, 0, 1, 0x33);
    assert(native_update_texture(f.resources, 5, nullptr, 6, nullptr) == Status::ok);
    assert(*f.resources.texture_snapshot(6, 0, 0).bytes ==
           *f.resources.texture_snapshot(5, 0, 1).bytes);
    create_texture(f, 7, NativeResourceKind::texture_2d, 16, 16, 1, 1, a8r8g8b8, usage_autogen,
                   pool_default);
    assert(native_update_texture(f.resources, 5, nullptr, 7, nullptr) == Status::invalid_request);
    create_texture(f, 8, NativeResourceKind::texture_2d, 8, 8, 1, 4, a8r8g8b8, usage_autogen,
                   pool_system);
    create_texture(f, 9, NativeResourceKind::texture_2d, 8, 8, 1, 1, a8r8g8b8, 0, pool_default);
    assert(native_update_texture(f.resources, 8, nullptr, 9, nullptr) == Status::invalid_request);
}

} // namespace

int main() {
    lock_rect_stages_writes_and_reports_pitch();
    unchanged_writes_keep_generation_and_no_dirty_update_is_honored();
    lock_state_and_flag_validation();
    independent_levels_and_cube_faces_lock_concurrently();
    compressed_locks_enforce_block_rules();
    volume_locks_report_slice_pitch_and_box_offsets();
    surface_dirty_rects_and_discard();
    retained_staging_refreshes_after_external_shadow_writes();
    stale_heap_generation_and_budget_recovery();
    update_surface_copies_rects_between_pools();
    update_surface_compressed_rectangles_follow_blocks();
    update_texture_copies_matching_levels_and_validates_first();
    update_texture_handles_cubes_volumes_and_autogen();
    std::cout << "guest_texture_shadow_test: native texture staging PASS\n";
    return 0;
}
