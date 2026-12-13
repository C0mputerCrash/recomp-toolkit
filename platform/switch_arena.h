#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SWITCH_ARENA_PAGE = 4096,
    SWITCH_ARENA_MAX_RANGES = 64,
    SWITCH_ARENA_OK = 0,
    SWITCH_ARENA_INVALID = -1,
    SWITCH_ARENA_OVERLAP = -2,
    SWITCH_ARENA_LIMIT = -3,
    SWITCH_ARENA_UNAVAILABLE = -4,
    SWITCH_ARENA_OS_ERROR = -5
};

typedef struct SwitchArenaRange {
    size_t offset, bytes;
    void *backing_raw;
    void *backing_src;
} SwitchArenaRange;

typedef struct SwitchArena {
    void *base;
    void *reservation;
    size_t bytes;
    size_t mapped_bytes;
    int heap_backed;
    SwitchArenaRange ranges[SWITCH_ARENA_MAX_RANGES];
} SwitchArena;

/* Zero-initialize before reserve. Single owner; callers synchronize access.
 * Only explicitly mapped ranges are accessible. This is not os_vm_reserve's
 * fully readable/writable arena contract. No implicit fault-driven mapping. */
int switch_arena_reserve(SwitchArena *arena, size_t bytes);
/* Reserves virtual space in Horizon's Stack region and maps ranges on demand
 * from the process heap via svcMapMemory (0x04) / svcUnmapMemory (0x05),
 * requiring zero unallocated kernel headroom under loader heap overrides. */
int switch_arena_reserve_heap_backed(SwitchArena *arena, size_t bytes);
int switch_arena_map(SwitchArena *arena, size_t offset, size_t bytes, uint32_t *result);
/* Unmap requires exactly one previously mapped range. */
int switch_arena_unmap(SwitchArena *arena, size_t offset, size_t bytes, uint32_t *result);
/* Releases mapped ranges and reservation. On failure it retains ownership
 * of any surviving mappings and reservation, allowing a retry. */
int switch_arena_release(SwitchArena *arena, uint32_t *result);

#ifdef __cplusplus
}
#endif
