#include <switch.h>
#include "../os.h"

#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static FILE *report;
static unsigned failures;
#define LOG(...)                                                                                   \
    do {                                                                                           \
        printf(__VA_ARGS__);                                                                       \
        if (report) {                                                                              \
            fprintf(report, __VA_ARGS__);                                                          \
            fflush(report);                                                                        \
        }                                                                                          \
        consoleUpdate(NULL);                                                                       \
    } while (0)

static void check(const char *label, bool pass) {
    LOG("%s %s\n", pass ? "PASS" : "FAIL", label);
    failures += !pass;
}

typedef struct {
    OsThreadId id;
    uint32_t profile_id;
    int64_t process_id;
    unsigned marker;
} Worker;

static void *worker(void *data) {
    Worker *w = data;
    w->id = os_thread_self();
    w->profile_id = os_profile_thread_id();
    w->process_id = os_process_id();
    w->marker = 0x13572468;
    os_thread_exit();
    return NULL;
}

static atomic_bool detached_done;

static void *detached_worker(void *unused) {
    (void)unused;
    atomic_store_explicit(&detached_done, true, memory_order_release);
    return NULL;
}

static void test_threads(void) {
    const OsThreadId self = os_thread_self();
    const uint32_t profile_id = os_profile_thread_id();
    const int64_t process_id = os_process_id();
    LOG("process_id=%" PRId64 " profile_id=%" PRIu32 "\n", process_id, profile_id);
    check("main thread identity", self && profile_id && process_id > 0);
    for (unsigned i = 0; i < 2; ++i) {
        Worker w = {0};
        OsThread *t = os_thread_create(worker, &w, i ? 1024 * 1024 : 0);
        check(i ? "explicit 1MiB host stack" : "default host stack", t != NULL);
        if (!t)
            continue;
        OsThreadId id = os_thread_id_of(t);
        os_thread_join(t);
        check("worker identity and join visibility",
              w.id == id && w.id != self && w.profile_id && w.profile_id != profile_id &&
                  w.process_id == process_id && w.marker == 0x13572468);
    }
    atomic_store(&detached_done, false);
    OsThread *t = os_thread_create(detached_worker, NULL, 0);
    check("detached worker created", t != NULL);
    if (t) {
        os_thread_detach(t);
        for (unsigned i = 0;
             i < 1000 && !atomic_load_explicit(&detached_done, memory_order_acquire); ++i)
            os_sleep_us(1000);
        check("detached worker completed", atomic_load(&detached_done));
    }
}

static void test_time(void) {
    const uint64_t before = os_monotonic_ns();
    os_sleep_us(20000);
    const uint64_t after = os_monotonic_ns();
    LOG("monotonic_elapsed_ns=%" PRIu64 " wall_time_us=%" PRIu64 "\n",
        after >= before ? after - before : 0, os_wall_time_us());
    check("monotonic and sleep", before && after >= before && after - before >= 19000000);
    struct tm tm = {0};
    check("UTC conversion", os_gmtime(1704067200, &tm) == 0 && tm.tm_year == 124 &&
                                tm.tm_mon == 0 && tm.tm_mday == 1 && tm.tm_hour == 0);
    check("local time conversion", os_localtime(1704067200, &tm) == 0);
    check("wall time available", os_wall_time_us() > 0);
    check("timer resolution explicitly unsupported", !os_timer_resolution_begin(1));
}

typedef struct {
    unsigned entries;
    bool found;
} Directory;

static int visit(const char *name, void *data) {
    Directory *d = data;
    ++d->entries;
    d->found |= !strcmp(name, "fixture.bin");
    return 0;
}

static int visit_stop(const char *name, void *data) {
    (void)name;
    ++*(unsigned *)data;
    return 1;
}

static void test_files(void) {
    char dir[192], file[224];
    snprintf(dir, sizeof dir, "sdmc:/switch/recomp-probe/os-%" PRIx64 "-%" PRIx64,
             (uint64_t)os_process_id(), os_monotonic_ns());
    snprintf(file, sizeof file, "%s/fixture.bin", dir);
    const int made = os_mkdir(dir);
    check("unique SD fixture directory", made == 0);
    if (made)
        return;
    OsStat st = {0};
    check("directory stat", os_stat(dir, &st) == 0 && st.is_dir);
    uint64_t free_bytes = 0;
    check("SD free space query", os_free_space(dir, &free_bytes) == 0);
    LOG("sd_free_bytes=%" PRIu64 "\n", free_bytes);
    const int flags = OS_O_RDWR | OS_O_CREAT | OS_O_EXCL;
    int fd = os_fd_open(file, flags);
    check("exclusive SD create", fd >= 0);
    if (fd >= 0) {
        errno = 0;
        int other = os_fd_open(file, flags);
        const int exclusive_error = errno;
        check("existing file rejected", other < 0 && exclusive_error == EEXIST);
        if (other >= 0)
            os_fd_close(other);
        const uint8_t bytes[] = {0x41, 0, 0xff, 0x42, 0x43};
        uint8_t readback[sizeof bytes] = {0};
        errno = 0;
        check("oversized read rejected",
              os_fd_read(fd, readback, SIZE_MAX) == -1 && errno == EINVAL);
        errno = 0;
        check("oversized write rejected",
              os_fd_write(fd, bytes, SIZE_MAX) == -1 && errno == EINVAL);
        check("binary write", os_fd_write(fd, bytes, sizeof bytes) == sizeof bytes);
        check("flush", os_fd_fsync(fd) == 0);
        check("descriptor stat",
              os_fd_stat(fd, &st) == 0 && st.is_regular && st.size == sizeof bytes);
        check("binary seek/read",
              os_fd_seek(fd, 0, OS_SEEK_SET) == 0 &&
                  os_fd_read(fd, readback, sizeof readback) == sizeof readback &&
                  !memcmp(bytes, readback, sizeof bytes));
        check("read EOF", os_fd_read(fd, readback, 1) == 0);
        // No write at the large offset: this must not expand the fixture.
        const int64_t large = INT64_C(0x80000010);
        check("64-bit seek (no large write)", os_fd_seek(fd, large, OS_SEEK_SET) == large &&
                                                  os_fd_seek(fd, 0, OS_SEEK_CUR) == large);
        check("large seek did not grow file", os_fd_stat(fd, &st) == 0 && st.size == sizeof bytes);
        check("seek from end", os_fd_seek(fd, -2, OS_SEEK_END) == 3);
        int duplicate = os_fd_dup(fd);
        check("duplicate descriptor", duplicate >= 0);
        if (duplicate >= 0) {
            check("duplicate shares file position", os_fd_read(duplicate, readback, 1) == 1 &&
                                                        readback[0] == 0x42 &&
                                                        os_fd_seek(fd, 0, OS_SEEK_CUR) == 4);
            check("duplicate close", os_fd_close(duplicate) == 0);
        }
        check("truncate", os_fd_truncate(fd, 3) == 0 && os_fd_stat(fd, &st) == 0 && st.size == 3);
        check("path stat",
              os_lstat(file, &st) == 0 && st.is_regular && !st.is_symlink && st.size == 3);
        check("seek before fdopen", os_fd_seek(fd, 0, OS_SEEK_SET) == 0);
        FILE *stream = os_fdopen(fd, "rb");
        check("fdopen", stream != NULL);
        if (stream) {
            check("fdopen read", fread(readback, 1, 3, stream) == 3 && !memcmp(bytes, readback, 3));
            check("fdopen owns close", fclose(stream) == 0);
        } else {
            check("close", os_fd_close(fd) == 0);
        }
        Directory d = {0};
        check("directory enumeration",
              os_listdir(dir, visit, &d) == 0 && d.entries == 1 && d.found);
        unsigned visits = 0;
        check("directory early stop", os_listdir(dir, visit_stop, &visits) == 0 && visits == 1);
        check("fixture unlink", os_unlink(file) == 0);
    }
    check("fixture directory cleanup", os_rmdir(dir) == 0);
}

int main(void) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    os_mkdir("sdmc:/switch/recomp-probe");
    report = fopen("sdmc:/switch/recomp-probe/os-contract-latest.txt", "w");
    LOG("recomp Switch OS contract probe v1 applet_type=%d pointer_bits=%zu hos_version=%08x\n",
        (int)appletGetAppletType(), sizeof(void *) * 8, (unsigned)hosversionGet());
    check("report opened", report != NULL);
    if (report) {
        test_threads();
        test_time();
        test_files();
    }
    LOG("result=%s failures=%u\n", failures ? "FAIL" : "PASS", failures);
    if (report) {
        fclose(report);
        report = NULL;
    }
    LOG("Press PLUS to exit.\n");
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return failures ? 1 : 0;
}
