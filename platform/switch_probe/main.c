#include <switch.h>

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
#define MAP_BYTES (32 * MIB)
#define HEADROOM_BYTES (64 * MIB)
#define REPORT_DIR "sdmc:/switch/recomp-probe"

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
    line("memory %s total=%" PRIu64 " used=%" PRIu64 " rc=%08x/%08x\n",
         stage, (uint64_t)t, (uint64_t)u, (unsigned)a, (unsigned)b);
    *total = t;
    *used = u;
    return R_SUCCEEDED(a) && R_SUCCEEDED(b) && u <= t;
}

static void arena_probe(bool can_map) {
    virtmemLock();
    void *base = virtmemFindAslr((size_t)ARENA_BYTES, 0x1000);
    VirtmemReservation *reservation = base ? virtmemAddReservation(base, (size_t)ARENA_BYTES) : NULL;
    virtmemUnlock();
    check("2GiB virtual address reservation (unmapped)", reservation != NULL);
    if (!reservation)
        return;

    uint64_t total, used;
    if (!memory_info("reserved", &total, &used) || !can_map ||
        total - used < MAP_BYTES + HEADROOM_BYTES || !envIsSyscallHinted(0x2c) ||
        !envIsSyscallHinted(0x2d)) {
        skip("32MiB physical mapping (memory/mode/syscall gate)");
    } else {
        Result rc = svcMapPhysicalMemory(base, MAP_BYTES);
        line("map rc=%08x\n", (unsigned)rc);
        check("32MiB physical mapping", R_SUCCEEDED(rc));
        if (R_SUCCEEDED(rc)) {
            volatile uint8_t *bytes = base;
            bool zero = true, readback = true;
            for (size_t off = 0; off < MAP_BYTES; off += 4096) {
                zero &= bytes[off] == 0;
                bytes[off] = (uint8_t)((off / 4096) ^ 0xa5);
            }
            for (size_t off = 0; off < MAP_BYTES; off += 4096)
                readback &= bytes[off] == (uint8_t)((off / 4096) ^ 0xa5);
            check("new mapped pages zero and writable", zero && readback);
            memory_info("mapped", &total, &used);
            rc = svcUnmapPhysicalMemory(base, MAP_BYTES);
            line("unmap rc=%08x\n", (unsigned)rc);
            check("physical mapping release", R_SUCCEEDED(rc));
            if (R_FAILED(rc)) {
                line("reservation retained after failed unmap until process exit\n");
                return;
            }
        }
    }
    virtmemLock();
    virtmemRemoveReservation(reservation);
    virtmemUnlock();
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
        check("pthread join and visibility", rc == 0 && result == &value &&
              value == UINT32_C(0x1234abcd));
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
    bool ok = write(fd, data, sizeof data) == (ssize_t)sizeof data &&
              lseek(fd, 0, SEEK_SET) == 0 &&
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
        report = fopen(REPORT_DIR "/latest.txt", "w");

    line("recomp Switch probe v1\n");
    check("report opened", report != NULL);
    const AppletType mode = appletGetAppletType();
    line("applet_type=%d pointer_bits=%zu\n", (int)mode, sizeof(void *) * 8);
    uint64_t total, used;
    check("process memory query", memory_info("start", &total, &used));
    thread_probe();
    time_probe();
    file_probe();
    const bool full_application =
        mode == AppletType_Application || mode == AppletType_SystemApplication;
    heap_probe(full_application);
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
