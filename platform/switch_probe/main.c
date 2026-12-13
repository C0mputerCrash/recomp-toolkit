#include <switch.h>
#include "../switch_arena.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MIB (UINT64_C(1024) * 1024)
#define ARENA_BYTES (2048 * MIB)
#define HEAP_SPARSE_ARENA_BYTES (1536 * MIB)
#define FLAT_FALLBACK_BYTES (1280 * MIB)
#define WITNESS_BYTES (512 * MIB)
#define MAP_BYTES (32 * MIB)
#define HEADROOM_BYTES (64 * MIB)
#define REPORT_DIR "sdmc:/switch/recomp-probe"

#ifndef RECOMP_PROBE_HEAP_MIB
#define RECOMP_PROBE_HEAP_MIB 0
#endif
#if RECOMP_PROBE_HEAP_MIB != 0 && RECOMP_PROBE_HEAP_MIB != 128
#error "Only the default or bounded 128 MiB diagnostic heap is supported"
#endif
#if RECOMP_PROBE_HEAP_MIB
size_t __nx_heap_size = RECOMP_PROBE_HEAP_MIB * MIB;
#define REPORT_FILE REPORT_DIR "/heap128-latest.txt"
#else
#define REPORT_FILE REPORT_DIR "/latest.txt"
#endif

_Static_assert(sizeof(void *) == 8, "Switch probe requires a 64-bit target");
_Static_assert(sizeof(uint32_t) == 4, "guest addresses must be 32-bit");

static FILE *report;
static unsigned failures, skips;

static void line(const char *format, ...) {
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    if (report) {
        va_start(args, format);
        vfprintf(report, format, args);
        va_end(args);
        fflush(report);
    }
    consoleUpdate(NULL);
}

static void check(const char *name, bool pass) {
    line("%s %s\n", pass ? "PASS" : "FAIL", name);
    failures += !pass;
}

static void skip(const char *name) {
    line("SKIP %s\n", name);
    ++skips;
}

static bool memory_info(const char *stage, uint64_t *total, uint64_t *used) {
    u64 t = 0, u = 0;
    Result a = svcGetInfo(&t, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    Result b = svcGetInfo(&u, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    const bool valid = R_SUCCEEDED(a) && R_SUCCEEDED(b) && u <= t;
    line("memory %s total=%" PRIu64 " used=%" PRIu64 " unallocated=%" PRIu64
         " valid=%d rc=%08x/%08x\n",
         stage, (uint64_t)t, (uint64_t)u, valid ? (uint64_t)(t - u) : UINT64_C(0), valid,
         (unsigned)a, (unsigned)b);
    *total = t;
    *used = u;
    return R_SUCCEEDED(a) && R_SUCCEEDED(b) && u <= t;
}

static bool map_checked(SwitchArena *arena, size_t offset, size_t bytes) {
    uint32_t rc = 0;
    int status = switch_arena_map(arena, offset, bytes, &rc);
    line("map offset=%zx bytes=%zu status=%d rc=%08x\n", offset, bytes, status, rc);
    check("physical mapping", status == SWITCH_ARENA_OK);
    return status == SWITCH_ARENA_OK;
}

static bool unmap_checked(SwitchArena *arena, size_t offset, size_t bytes) {
    uint32_t rc = 0;
    int status = switch_arena_unmap(arena, offset, bytes, &rc);
    line("unmap offset=%zx bytes=%zu status=%d rc=%08x\n", offset, bytes, status, rc);
    check("physical mapping release", status == SWITCH_ARENA_OK);
    return status == SWITCH_ARENA_OK;
}

static void exercise_ranges(SwitchArena *arena) {
    const size_t page = SWITCH_ARENA_PAGE;
    const size_t high = ARENA_BYTES - 2 * page;
    const size_t middle = 1024 * MIB;
    if (!map_checked(arena, 0, MAP_BYTES))
        return;
    if (!map_checked(arena, middle, page) || !map_checked(arena, high, 2 * page))
        return;
    check("distinct physical range accounting", arena->mapped_bytes == MAP_BYTES + 3 * page);
    check("overlapping map rejected",
          switch_arena_map(arena, page, page, NULL) == SWITCH_ARENA_OVERLAP);
    check("partial unmap rejected",
          switch_arena_unmap(arena, high, page, NULL) == SWITCH_ARENA_INVALID);
    volatile uint8_t *bytes = arena->base;
    bool zero = true, readback = true;
    for (size_t off = 0; off < MAP_BYTES; off += page) {
        zero &= bytes[off] == 0;
        bytes[off] = (uint8_t)((off / page) ^ 0xa5);
    }
    zero &= bytes[middle] == 0 && bytes[high + page - 1] == 0 && bytes[high + page] == 0 &&
            bytes[ARENA_BYTES - 1] == 0;
    bytes[middle] = 0x36;
    const uint32_t marker = UINT32_C(0x89abcdef);
    uint32_t actual = 0;
    uint8_t *cross = (uint8_t *)arena->base + high + page - 2;
    memcpy(cross, &marker, sizeof marker);
    memcpy(&actual, cross, sizeof actual);
    bytes[ARENA_BYTES - 1] = 0xd4;
    for (size_t off = 0; off < MAP_BYTES; off += page)
        readback &= bytes[off] == (uint8_t)((off / page) ^ 0xa5);
    check("new mapped pages zero and writable", zero && readback);
    check("disjoint high offsets and cross-page access",
          bytes[middle] == 0x36 && actual == marker && bytes[ARENA_BYTES - 1] == 0xd4);
    uint64_t total, used;
    memory_info("mapped", &total, &used);
    if (!unmap_checked(arena, high, 2 * page))
        return;
    check("unmapped range accounting", arena->mapped_bytes == MAP_BYTES + page);
    if (!map_checked(arena, high, 2 * page))
        return;
    bool remap_zero = true;
    for (size_t off = high; off < ARENA_BYTES; ++off)
        remap_zero &= bytes[off] == 0;
    check("remapped high pages zero-filled", remap_zero);
    check("other mapped ranges survive remap", bytes[middle] == 0x36 && bytes[0] == 0xa5);
}

static void region_info(void) {
    u64 alias_sz = 0, heap_sz = 0, aslr_sz = 0, stack_sz = 0;
    Result r_alias = svcGetInfo(&alias_sz, InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0);
    Result r_heap = svcGetInfo(&heap_sz, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0);
    Result r_aslr = svcGetInfo(&aslr_sz, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0);
    Result r_stack = svcGetInfo(&stack_sz, InfoType_StackRegionSize, CUR_PROCESS_HANDLE, 0);
    line("regions stack=%" PRIu64 "(%08x) alias=%" PRIu64 "(%08x) heap=%" PRIu64
         "(%08x) aslr=%" PRIu64 "(%08x)\n",
         (uint64_t)stack_sz, (unsigned)r_stack, (uint64_t)alias_sz, (unsigned)r_alias,
         (uint64_t)heap_sz, (unsigned)r_heap, (uint64_t)aslr_sz, (unsigned)r_aslr);
}

static void heap_backed_arena_probe(bool full_application) {
    if (!full_application) {
        skip("heap-backed sparse arena (applet mode)");
        return;
    }
    SwitchArena arena = {0};
    int status = switch_arena_reserve_heap_backed(&arena, HEAP_SPARSE_ARENA_BYTES);
    line("heap_sparse reserve bytes=%" PRIu64 " status=%d base=%p\n",
         (uint64_t)HEAP_SPARSE_ARENA_BYTES, status, arena.base);
    check("1.5GiB stack-region virtual reservation", status == SWITCH_ARENA_OK);
    if (status == SWITCH_ARENA_OK) {
        const size_t page = SWITCH_ARENA_PAGE;
        const size_t img_off = (size_t)0x00400000u;
        const size_t img_sz = (size_t)(16 * MIB);
        const size_t heap_off = (size_t)0x11000000u;
        const size_t heap_sz = (size_t)(64 * MIB);
        const size_t top_off = (size_t)HEAP_SPARSE_ARENA_BYTES - 2 * page;
        const size_t top_sz = 2 * page;
        uint32_t rc = 0;
        int m1 = switch_arena_map(&arena, img_off, img_sz, &rc);
        line("heap_sparse map1 offset=%zx bytes=%zu status=%d rc=%08x\n", img_off, img_sz, m1, rc);
        int m2 = m1 == SWITCH_ARENA_OK ? switch_arena_map(&arena, heap_off, heap_sz, &rc)
                                       : SWITCH_ARENA_UNAVAILABLE;
        line("heap_sparse map2 offset=%zx bytes=%zu status=%d rc=%08x\n", heap_off, heap_sz, m2,
             rc);
        int m3 = m2 == SWITCH_ARENA_OK ? switch_arena_map(&arena, top_off, top_sz, &rc)
                                       : SWITCH_ARENA_UNAVAILABLE;
        line("heap_sparse map3 offset=%zx bytes=%zu status=%d rc=%08x\n", top_off, top_sz, m3, rc);
        check("svcMapMemory disjoint chunks mapped",
              m1 == SWITCH_ARENA_OK && m2 == SWITCH_ARENA_OK && m3 == SWITCH_ARENA_OK);
        if (m1 == SWITCH_ARENA_OK && m2 == SWITCH_ARENA_OK && m3 == SWITCH_ARENA_OK) {
            check("heap_sparse accounting", arena.mapped_bytes == img_sz + heap_sz + top_sz);
            check("heap_sparse overlap rejected",
                  switch_arena_map(&arena, heap_off + page, page, NULL) == SWITCH_ARENA_OVERLAP);
            volatile uint8_t *mem = arena.base;
            bool zero = true, rw = true;
            for (size_t o = 0; o < img_sz; o += page) {
                zero &= mem[img_off + o] == 0;
                mem[img_off + o] = (uint8_t)((o / page) ^ 0x5a);
            }
            for (size_t o = 0; o < heap_sz; o += 16 * page) {
                zero &= mem[heap_off + o] == 0;
                mem[heap_off + o] = (uint8_t)((o / page) ^ 0xa5);
            }
            zero &= mem[top_off] == 0 && mem[top_off + top_sz - 1] == 0;
            const uint32_t marker = UINT32_C(0x76543210);
            uint32_t actual = 0;
            uint8_t *cross = (uint8_t *)arena.base + top_off + page - 2;
            memcpy(cross, &marker, sizeof marker);
            memcpy(&actual, cross, sizeof actual);
            mem[top_off + top_sz - 1] = 0xc3;
            for (size_t o = 0; o < img_sz; o += page)
                rw &= mem[img_off + o] == (uint8_t)((o / page) ^ 0x5a);
            for (size_t o = 0; o < heap_sz; o += 16 * page)
                rw &= mem[heap_off + o] == (uint8_t)((o / page) ^ 0xa5);
            check("heap_sparse pages zero, writable, cross-page intact",
                  zero && rw && actual == marker && mem[top_off + top_sz - 1] == 0xc3);

            // Verify ordinary heap allocations still succeed while ranges are borrowed.
            volatile uint8_t *coexist = malloc(MAP_BYTES);
            bool coexist_ok = coexist != NULL;
            if (coexist) {
                coexist[0] = 0x11;
                coexist[MAP_BYTES - 1] = 0x22;
                coexist_ok = coexist[0] == 0x11 && coexist[MAP_BYTES - 1] == 0x22;
                free((void *)coexist);
            }
            check("heap malloc/free coexists with svcMapMemory", coexist_ok);

            int u3 = switch_arena_unmap(&arena, top_off, top_sz, &rc);
            int r3 = u3 == SWITCH_ARENA_OK ? switch_arena_map(&arena, top_off, top_sz, &rc)
                                           : SWITCH_ARENA_UNAVAILABLE;
            bool remap_ok = u3 == SWITCH_ARENA_OK && r3 == SWITCH_ARENA_OK;
            if (remap_ok) {
                for (size_t o = 0; o < top_sz; ++o)
                    remap_ok &= mem[top_off + o] == 0;
                remap_ok &= mem[img_off] == 0x5a && mem[heap_off] == 0xa5;
            }
            check("heap_sparse unmap/remap zeroed and isolated", remap_ok);
        }
        status = switch_arena_release(&arena, &rc);
        line("heap_sparse release status=%d rc=%08x remaining=%zu\n", status, rc,
             arena.mapped_bytes);
        check("heap_sparse release",
              status == SWITCH_ARENA_OK && !arena.reservation && !arena.mapped_bytes);
    }

    // Verify 0-syscall flat fallback: 512 MiB host witness + 1280 MiB contiguous malloc.
    volatile uint8_t *witness = malloc(WITNESS_BYTES);
    volatile uint8_t *flat = witness ? malloc(FLAT_FALLBACK_BYTES) : NULL;
    line("flat_fallback witness=%d flat1280=%d errno=%d\n", witness != NULL, flat != NULL, errno);
    bool flat_ok = witness != NULL && flat != NULL;
    if (flat_ok) {
        witness[0] = 0x3c;
        witness[WITNESS_BYTES - 1] = 0xc3;
        for (size_t o = 0; o < FLAT_FALLBACK_BYTES; o += MIB)
            flat[o] = (uint8_t)(o / MIB);
        flat[FLAT_FALLBACK_BYTES - 1] = 0x7e;
        for (size_t o = 0; o < FLAT_FALLBACK_BYTES; o += MIB)
            flat_ok &= flat[o] == (uint8_t)(o / MIB);
        flat_ok &= flat[FLAT_FALLBACK_BYTES - 1] == 0x7e && witness[0] == 0x3c &&
                   witness[WITNESS_BYTES - 1] == 0xc3;
    }
    free((void *)flat);
    free((void *)witness);
    check("1.25GiB flat malloc + 512MiB witness fallback", flat_ok);
}

static void arena_probe(bool can_map) {
    SwitchArena arena = {0};
    int status = switch_arena_reserve(&arena, ARENA_BYTES);
    check("2GiB virtual address reservation (unmapped)", status == SWITCH_ARENA_OK);
    if (status != SWITCH_ARENA_OK)
        return;
    check("unaligned map rejected",
          switch_arena_map(&arena, 1, SWITCH_ARENA_PAGE, NULL) == SWITCH_ARENA_INVALID);
    check("out-of-arena map rejected",
          switch_arena_map(&arena, ARENA_BYTES, SWITCH_ARENA_PAGE, NULL) == SWITCH_ARENA_INVALID);
    check("overflowing range rejected",
          switch_arena_map(&arena, ARENA_BYTES - SWITCH_ARENA_PAGE, 2 * SWITCH_ARENA_PAGE, NULL) ==
              SWITCH_ARENA_INVALID);
    uint64_t total, used;
    const bool valid = memory_info("reserved", &total, &used);
    const uint64_t required = MAP_BYTES + 3 * SWITCH_ARENA_PAGE + HEADROOM_BYTES;
    const bool headroom = valid && total - used >= required;
    const bool map_hint = envIsSyscallHinted(0x2c);
    const bool unmap_hint = envIsSyscallHinted(0x2d);
    line("mapping_gate application=%d memory_valid=%d headroom=%d required=%" PRIu64
         " map_hint=%d unmap_hint=%d\n",
         can_map, valid, headroom, required, map_hint, unmap_hint);
    if (!can_map || !headroom || !map_hint || !unmap_hint) {
        skip("physical mapping (see mapping_gate; no syscall attempted)");
    } else {
        exercise_ranges(&arena);
    }
    uint32_t rc = 0;
    status = switch_arena_release(&arena, &rc);
    line("release status=%d rc=%08x remaining=%zu\n", status, rc, arena.mapped_bytes);
    check("arena release", status == SWITCH_ARENA_OK && !arena.reservation && !arena.mapped_bytes);
    if (status != SWITCH_ARENA_OK)
        line("reservation retained after failed unmap until process exit\n");
    memory_info("released", &total, &used);
}

static void *worker(void *arg) {
    uint32_t *value = arg;
    *value = UINT32_C(0x1234abcd);
    return arg;
}

static void thread_probe(void) {
    pthread_t thread;
    uint32_t value = 0;
    void *result = NULL;
    pthread_attr_t attrs;
    int rc = pthread_attr_init(&attrs);
    check("pthread attributes", rc == 0);
    if (rc != 0)
        return;
    rc = pthread_attr_setstacksize(&attrs, (size_t)MIB);
    check("pthread 1MiB stack", rc == 0);
    if (rc == 0) {
        rc = pthread_create(&thread, &attrs, worker, &value);
        check("pthread create", rc == 0);
    }
    pthread_attr_destroy(&attrs);
    if (rc == 0) {
        rc = pthread_join(thread, &result);
        check("pthread join and visibility",
              rc == 0 && result == &value && value == UINT32_C(0x1234abcd));
        if (rc != 0)
            svcExitProcess();
    }
}

static void heap_probe(bool full_application) {
    if (!full_application) {
        skip("32MiB allocator test (applet mode)");
        return;
    }
    uint64_t total, used;
    memory_info("before-malloc", &total, &used);
    volatile uint8_t *bytes = malloc(MAP_BYTES);
    check("32MiB malloc", bytes != NULL);
    if (!bytes)
        return;
    MemoryInfo region = {0};
    uint32_t page_info = 0;
    Result query = svcQueryMemory(&region, &page_info, (uint64_t)(uintptr_t)bytes);
    line("malloc_region query_rc=%08x region_bytes=%" PRIu64 "\n", (unsigned)query,
         R_SUCCEEDED(query) ? (uint64_t)region.size : UINT64_C(0));
    for (size_t off = 0; off < MAP_BYTES; off += 4096)
        bytes[off] = (uint8_t)(off / 4096);
    bool ok = true;
    for (size_t off = 0; off < MAP_BYTES; off += 4096)
        ok &= bytes[off] == (uint8_t)(off / 4096);
    check("malloc pages writable", ok);
    memory_info("malloc-touched", &total, &used);
    free((void *)bytes);
    memory_info("malloc-freed", &total, &used);
}

static void time_probe(void) {
    struct timespec a = {0}, b = {0};
    int before = clock_gettime(CLOCK_MONOTONIC, &a);
    svcSleepThread(20 * 1000 * 1000);
    int after = clock_gettime(CLOCK_MONOTONIC, &b);
    int64_t delta = (int64_t)(b.tv_sec - a.tv_sec) * 1000000000 + b.tv_nsec - a.tv_nsec;
    line("sleep elapsed_ns=%" PRId64 "\n", delta);
    check("monotonic clock and sleep", before == 0 && after == 0 && delta > 0);
}

static void file_probe(void) {
    char path[128];
    snprintf(path, sizeof path, REPORT_DIR "/fixture-%016" PRIx64 ".tmp",
             (uint64_t)armGetSystemTick());
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    check("SD exclusive file create", fd >= 0);
    if (fd < 0)
        return;
    const uint8_t data[] = {0, 0x23, 0xfe, 0xff};
    uint8_t readback[sizeof data] = {0};
    bool ok = write(fd, data, sizeof data) == (ssize_t)sizeof data && lseek(fd, 0, SEEK_SET) == 0 &&
              read(fd, readback, sizeof readback) == (ssize_t)sizeof readback &&
              memcmp(data, readback, sizeof data) == 0;
    check("SD binary write/read/seek", ok);
    check("SD file close", close(fd) == 0);
    check("SD fixture cleanup", unlink(path) == 0);
}

int main(void) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    if (mkdir(REPORT_DIR, 0700) == 0 || errno == EEXIST)
        report = fopen(REPORT_FILE, "w");

    line("recomp Switch probe v4\n");
    check("report opened", report != NULL);
    const AppletType mode = appletGetAppletType();
    line("applet_type=%d pointer_bits=%zu hos_version=%08x\n", (int)mode, sizeof(void *) * 8,
         (unsigned)hosversionGet());
    region_info();
    const bool override = envHasHeapOverride();
    line("heap requested_mib=%d loader_override=%d override_bytes=%" PRIu64 "\n",
         RECOMP_PROBE_HEAP_MIB, override,
         override ? (uint64_t)envGetHeapOverrideSize() : UINT64_C(0));
    if (override && RECOMP_PROBE_HEAP_MIB)
        line("NOTE loader heap override takes precedence over requested heap size\n");
    uint64_t total, used;
    check("process memory query", memory_info("start", &total, &used));
    thread_probe();
    time_probe();
    file_probe();
    const bool full_application =
        mode == AppletType_Application || mode == AppletType_SystemApplication;
    heap_probe(full_application);
    heap_backed_arena_probe(full_application);
    arena_probe(full_application);
    line("result failures=%u skips=%u\n", failures, skips);
    if (report) {
        fclose(report);
        report = NULL;
    }
    line("Press PLUS to exit.\n");
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return failures ? 1 : 0;
}
