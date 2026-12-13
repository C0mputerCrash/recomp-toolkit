#include "switch_arena.h"
#include <switch.h>

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static bool valid_range(const SwitchArena *arena, size_t offset, size_t bytes) {
    return arena && arena->reservation && bytes && !(offset % SWITCH_ARENA_PAGE) &&
           !(bytes % SWITCH_ARENA_PAGE) && offset < arena->bytes && bytes <= arena->bytes - offset;
}

static int reserve_region(SwitchArena *arena, size_t bytes, bool heap_backed) {
    if (!arena || arena->reservation || !bytes || bytes % SWITCH_ARENA_PAGE ||
        bytes > UINT32_MAX + UINT64_C(1))
        return SWITCH_ARENA_INVALID;
    virtmemLock();
    void *base = heap_backed ? virtmemFindStack(bytes, SWITCH_ARENA_PAGE)
                             : virtmemFindAslr(bytes, SWITCH_ARENA_PAGE);
    VirtmemReservation *reservation = base ? virtmemAddReservation(base, bytes) : NULL;
    virtmemUnlock();
    if (!reservation)
        return SWITCH_ARENA_UNAVAILABLE;
    memset(arena, 0, sizeof *arena);
    arena->base = base;
    arena->reservation = reservation;
    arena->bytes = bytes;
    arena->heap_backed = heap_backed ? 1 : 0;
    return SWITCH_ARENA_OK;
}

int switch_arena_reserve(SwitchArena *arena, size_t bytes) {
    return reserve_region(arena, bytes, false);
}

int switch_arena_reserve_heap_backed(SwitchArena *arena, size_t bytes) {
    return reserve_region(arena, bytes, true);
}

int switch_arena_map(SwitchArena *arena, size_t offset, size_t bytes, uint32_t *result) {
    if (result)
        *result = 0;
    if (!valid_range(arena, offset, bytes))
        return SWITCH_ARENA_INVALID;
    size_t vacant = SWITCH_ARENA_MAX_RANGES;
    for (size_t i = 0; i < SWITCH_ARENA_MAX_RANGES; ++i) {
        const SwitchArenaRange r = arena->ranges[i];
        if (!r.bytes) {
            if (vacant == SWITCH_ARENA_MAX_RANGES)
                vacant = i;
        } else if (offset < r.offset + r.bytes && r.offset < offset + bytes) {
            return SWITCH_ARENA_OVERLAP;
        }
    }
    if (vacant == SWITCH_ARENA_MAX_RANGES)
        return SWITCH_ARENA_LIMIT;
    if (arena->heap_backed) {
        // Stay below newlib's 0x7fffffff single-allocation ceiling and keep
        // one untouched 4 KiB guard page on each side of the borrowed range so
        // allocator chunk headers never share a page reprotected to Perm_None.
        if (bytes > (size_t)0x70000000u)
            return SWITCH_ARENA_INVALID;
        const size_t pad = 3 * (size_t)SWITCH_ARENA_PAGE;
        void *raw = malloc(bytes + pad);
        if (!raw)
            return SWITCH_ARENA_UNAVAILABLE;
        const uintptr_t mask = (uintptr_t)SWITCH_ARENA_PAGE - 1;
        void *src = (void *)(((uintptr_t)raw + 2 * (uintptr_t)SWITCH_ARENA_PAGE - 1) & ~mask);
        memset(src, 0, bytes);
        Result rc = svcMapMemory((uint8_t *)arena->base + offset, src, bytes);
        if (result)
            *result = rc;
        if (R_FAILED(rc)) {
            free(raw);
            return SWITCH_ARENA_OS_ERROR;
        }
        arena->ranges[vacant] = (SwitchArenaRange){offset, bytes, raw, src};
        arena->mapped_bytes += bytes;
        return SWITCH_ARENA_OK;
    }
    if (!envIsSyscallHinted(0x2c) || !envIsSyscallHinted(0x2d))
        return SWITCH_ARENA_UNAVAILABLE;
    Result rc = svcMapPhysicalMemory((uint8_t *)arena->base + offset, bytes);
    if (result)
        *result = rc;
    if (R_FAILED(rc))
        return SWITCH_ARENA_OS_ERROR;
    arena->ranges[vacant] = (SwitchArenaRange){offset, bytes, NULL, NULL};
    arena->mapped_bytes += bytes;
    return SWITCH_ARENA_OK;
}

int switch_arena_unmap(SwitchArena *arena, size_t offset, size_t bytes, uint32_t *result) {
    if (result)
        *result = 0;
    if (!valid_range(arena, offset, bytes))
        return SWITCH_ARENA_INVALID;
    for (size_t i = 0; i < SWITCH_ARENA_MAX_RANGES; ++i) {
        SwitchArenaRange *r = &arena->ranges[i];
        if (r->offset != offset || r->bytes != bytes)
            continue;
        Result rc = arena->heap_backed
                        ? svcUnmapMemory((uint8_t *)arena->base + offset, r->backing_src, bytes)
                        : svcUnmapPhysicalMemory((uint8_t *)arena->base + offset, bytes);
        if (result)
            *result = rc;
        if (R_FAILED(rc))
            return SWITCH_ARENA_OS_ERROR;
        if (arena->heap_backed)
            free(r->backing_raw);
        arena->mapped_bytes -= bytes;
        *r = (SwitchArenaRange){0, 0, NULL, NULL};
        return SWITCH_ARENA_OK;
    }
    return SWITCH_ARENA_INVALID;
}

int switch_arena_release(SwitchArena *arena, uint32_t *result) {
    if (result)
        *result = 0;
    if (!arena)
        return SWITCH_ARENA_INVALID;
    if (!arena->reservation)
        return SWITCH_ARENA_OK;
    int status = SWITCH_ARENA_OK;
    for (size_t i = 0; i < SWITCH_ARENA_MAX_RANGES; ++i) {
        const SwitchArenaRange r = arena->ranges[i];
        if (!r.bytes)
            continue;
        uint32_t rc = 0;
        int ret = switch_arena_unmap(arena, r.offset, r.bytes, &rc);
        if (ret != SWITCH_ARENA_OK && status == SWITCH_ARENA_OK) {
            status = ret;
            if (result)
                *result = rc;
        }
    }
    if (status != SWITCH_ARENA_OK)
        return status;
    virtmemLock();
    virtmemRemoveReservation(arena->reservation);
    virtmemUnlock();
    memset(arena, 0, sizeof *arena);
    return SWITCH_ARENA_OK;
}
