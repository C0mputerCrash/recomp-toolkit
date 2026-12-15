#include "../guest_buffer_shadow.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <vector>

using namespace d3d9_gl;

namespace {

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

std::uint32_t free(void *context, std::uint32_t address, std::uint64_t generation) {
    auto &heap = *static_cast<GuestHeap *>(context);
    if (generation != heap.generation)
        return 0;
    return heap.allocations.erase(address) == 1;
}

std::uint64_t current_generation(void *context) {
    return static_cast<GuestHeap *>(context)->generation;
}

NativeGuestMemory callbacks(GuestHeap &heap) {
    return {&heap, validate, read, write, allocate, free, current_generation};
}

std::uint32_t get_u32(const GuestHeap &heap, std::uint32_t address) {
    const auto *p = heap.bytes.data() + address;
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}

void native_guest_buffer_stages_writable_ranges_and_reuses_allocation() {
    CpuShadowResources resources;
    NativeResourceDescriptor descriptor;
    descriptor.kind = NativeResourceKind::vertex_buffer;
    descriptor.byte_size = 8;
    assert(resources.create(1, descriptor));
    const std::array<std::uint8_t, 8> initial{1, 2, 3, 4, 5, 6, 7, 8};
    assert(resources.update_buffer(1, 0, initial.data(), initial.size()));

    GuestHeap heap;
    const auto memory = callbacks(heap);
    NativeGuestBufferBudget budget;
    NativeGuestBuffer buffer;
    auto locked = buffer.lock(resources, 1, budget, memory, 2, 3, 0, 0x80);
    assert(locked && locked.pointer == buffer.staging_address() + 2);
    assert(get_u32(heap, 0x80) == locked.pointer);
    const auto staging = buffer.staging_address();
    assert(heap.bytes[staging] == 1 && heap.bytes[staging + 7] == 8);
    heap.bytes[staging] = 90;
    heap.bytes[staging + 2] = 30;
    heap.bytes[staging + 3] = 40;
    assert(buffer.sync(resources, 1, memory) == NativeGuestBufferStatus::ok);
    auto snapshot = resources.buffer_snapshot(1);
    assert(snapshot && (*snapshot.bytes)[0] == 1 && (*snapshot.bytes)[2] == 30 &&
           (*snapshot.bytes)[3] == 40);
    heap.bytes[staging + 4] = 50;
    assert(buffer.unlock(resources, 1, budget, memory) == NativeGuestBufferStatus::ok);
    snapshot = resources.buffer_snapshot(1);
    assert(snapshot && (*snapshot.bytes)[0] == 1 && (*snapshot.bytes)[4] == 50 && !buffer.locked());

    locked = buffer.lock(resources, 1, budget, memory, 0, 0, 0x10, 0x80);
    assert(locked && locked.pointer == staging);
    heap.bytes[staging] = 99;
    assert(buffer.unlock(resources, 1, budget, memory) == NativeGuestBufferStatus::ok);
    snapshot = resources.buffer_snapshot(1);
    assert(snapshot && (*snapshot.bytes)[0] == 1);
    assert(buffer.staging_address() == staging);
    assert(heap.allocations.size() == 1);

    auto first = buffer.lock(resources, 1, budget, memory, 0, 1, 0, 0x80);
    auto second = buffer.lock(resources, 1, budget, memory, 6, 1, 0, 0x80);
    assert(first && second && first.pointer == staging && second.pointer == staging + 6);
    heap.bytes[staging] = 11;
    heap.bytes[staging + 6] = 66;
    assert(buffer.sync(resources, 1, memory) == NativeGuestBufferStatus::ok);
    snapshot = resources.buffer_snapshot(1);
    assert(snapshot && (*snapshot.bytes)[0] == 11 && (*snapshot.bytes)[6] == 66);
    assert(buffer.unlock(resources, 1, budget, memory) == NativeGuestBufferStatus::ok);
    assert(buffer.locked());
    assert(buffer.unlock(resources, 1, budget, memory) == NativeGuestBufferStatus::ok);
    assert(!buffer.locked());

    assert(buffer.release(budget, memory) == NativeGuestBufferStatus::ok);
    assert(buffer.staging_address() == 0 && heap.allocations.empty());
}

void native_guest_buffer_rejects_bad_locks_and_detects_heap_reset() {
    CpuShadowResources resources;
    NativeResourceDescriptor descriptor;
    descriptor.kind = NativeResourceKind::index_buffer;
    descriptor.byte_size = 4;
    descriptor.usage = 0x8;
    assert(resources.create(2, descriptor));
    const std::array<std::uint8_t, 4> initial{0, 0, 0, 0};
    assert(resources.update_buffer(2, 0, initial.data(), initial.size()));

    GuestHeap heap;
    const auto memory = callbacks(heap);
    NativeGuestBufferBudget budget;
    NativeGuestBuffer buffer;
    assert(buffer.lock(resources, 2, budget, memory, 0, 0, 0x10, 0x80).status ==
           NativeGuestBufferStatus::invalid_request);
    assert(buffer.lock(resources, 2, budget, memory, 3, 2, 0, 0x80).status ==
           NativeGuestBufferStatus::invalid_request);
    assert(buffer.lock(resources, 2, budget, memory, 0, 1, 0x10 | 0x2000, 0x80).status ==
           NativeGuestBufferStatus::invalid_request);
    assert(buffer.lock(resources, 2, budget, memory, 0, 1, 0, 0).status ==
           NativeGuestBufferStatus::invalid_memory);

    const auto locked = buffer.lock(resources, 2, budget, memory, 0, 0, 0, 0x80);
    assert(locked && buffer.staging_address() != 0);
    ++heap.generation;
    assert(buffer.sync(resources, 2, memory) == NativeGuestBufferStatus::stale_generation);
    assert(buffer.unlock(resources, 2, budget, memory) ==
           NativeGuestBufferStatus::stale_generation);
    assert(buffer.release(budget, memory) == NativeGuestBufferStatus::ok);
    assert(heap.allocations.size() == 1); // The prior heap generation owns this allocation.
}

} // namespace

int main() {
    native_guest_buffer_stages_writable_ranges_and_reuses_allocation();
    native_guest_buffer_rejects_bad_locks_and_detects_heap_reset();
    std::cout << "guest_buffer_shadow_test: native guest staging PASS\n";
}
