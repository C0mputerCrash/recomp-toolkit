#include "../buffer_ring.h"

#ifdef NDEBUG
#undef NDEBUG // Tests must run even in Release builds.
#endif
#include <cassert>

using namespace d3d9_gl;

int main() {
    BufferRing ring(64, 8);
    BufferSlice first, second, third, wrapped;
    uint64_t wait_for = 0;

    assert(ring.allocate(24, first, wait_for) == BufferRingStatus::ok);
    assert(first.offset == 0 && first.size == 24);
    assert(ring.owns(first));
    BufferSlice forged = first;
    forged.offset = 8;
    assert(!ring.owns(forged));
    assert(ring.mark_used(first.allocation, 1));
    assert(ring.retire(first.allocation));

    assert(ring.allocate(24, second, wait_for) == BufferRingStatus::ok);
    assert(second.offset == 24);
    assert(ring.allocate(16, third, wait_for) == BufferRingStatus::ok);
    assert(third.offset == 48);

    assert(ring.allocate(8, wrapped, wait_for) == BufferRingStatus::pending_gpu_use);
    assert(wait_for == 1);
    assert(ring.live_allocations() == 3);

    ring.complete(wait_for);
    assert(ring.completed_serial() == 1);
    assert(ring.allocate(8, wrapped, wait_for) == BufferRingStatus::ok);
    assert(wrapped.offset == 0);
    assert(ring.live_allocations() == 3);

    assert(ring.retire(second.allocation));
    assert(ring.retire(third.allocation));
    assert(ring.retire(wrapped.allocation));
    ring.complete(1);
    assert(ring.live_allocations() == 0);

    // Reuse a retired newest range even while an older, larger allocation is
    // still current. Without tail rollback the wrap would spuriously overlap it.
    BufferSlice large, tail, reused_tail;
    assert(ring.allocate(48, large, wait_for) == BufferRingStatus::ok);
    assert(ring.allocate(16, tail, wait_for) == BufferRingStatus::ok);
    assert(tail.offset == 48);
    assert(ring.retire(tail.allocation));
    assert(ring.allocate(16, reused_tail, wait_for) == BufferRingStatus::ok);
    assert(reused_tail.offset == 48);
    assert(ring.retire(large.allocation));
    assert(ring.retire(reused_tail.allocation));
    assert(ring.live_allocations() == 0);

    BufferSlice full;
    assert(ring.allocate(64, full, wait_for) == BufferRingStatus::ok);
    assert(full.offset == 0 && full.size == 64);
    assert(ring.allocate(1, wrapped, wait_for) == BufferRingStatus::retained_capacity);
    assert(ring.cancel_latest(full.allocation));

    BufferSlice aligned;
    assert(ring.allocate(1, aligned, wait_for) == BufferRingStatus::ok);
    assert(aligned.offset == 0);
    assert(ring.cancel_latest(aligned.allocation));

    BufferRing invalid(64, 3);
    assert(!invalid.valid_configuration());
    assert(invalid.allocate(1, wrapped, wait_for) == BufferRingStatus::invalid_request);
    assert(ring.valid_configuration());
    assert(ring.allocate(65, wrapped, wait_for) == BufferRingStatus::invalid_request);
}
