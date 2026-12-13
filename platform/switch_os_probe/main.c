#include <switch.h>
#include "../os.h"
#include "../os_switch_paths.h"
#include "../os_switch_publication.h"
#include "../os_switch_thread.h"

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

static atomic_bool detached_release;
static atomic_uint detached_done;

static void *detached_worker(void *arg) {
    while (!atomic_load_explicit(&detached_release, memory_order_acquire))
        os_sleep_us(1000);
    atomic_fetch_add_explicit(&detached_done, 1, memory_order_release);
    if (arg)
        os_thread_exit();
    return NULL;
}

static bool drain_detached(const char *phase) {
    size_t pending = 0;
    for (unsigned i = 0; i < 2000; ++i) {
        const int rc = os_switch_reap_detached(&pending);
        if (rc || !pending) {
            LOG("detached_reap phase=%s rc=%d pending=%zu errno=%d\n", phase, rc, pending,
                rc ? errno : 0);
            return rc == 0;
        }
        os_sleep_us(1000);
    }
    LOG("detached_reap phase=%s timeout pending=%zu\n", phase, pending);
    return false;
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
    for (unsigned round = 0; round < 8; ++round) {
        atomic_store(&detached_release, false);
        atomic_store(&detached_done, 0);
        unsigned created = 0;
        for (unsigned i = 0; i < 4; ++i) {
            OsThread *t = os_thread_create(detached_worker, i % 2 ? &detached_done : NULL, 0);
            check("detached worker created", t != NULL);
            if (t) {
                ++created;
                os_thread_detach(t);
            }
        }
        size_t pending = 0;
        check("running detached workers remain queued", os_switch_reap_detached(&pending) == 0 &&
                                                            pending == created &&
                                                            atomic_load(&detached_done) == 0);
        atomic_store_explicit(&detached_release, true, memory_order_release);
        const bool drained = drain_detached("thread-regression");
        check("detached kernel exit and join", drained);
        check("detached worker results visible", atomic_load(&detached_done) == created);
        // Do not reset the shared gate or counters while any thread remains.
        if (!drained)
            break;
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

// The FS result is meaningful on a failed fsdev operation only; successful
// calls need not clear libnx's last-result slot.
static bool path_stat_check(const char *phase, const char *path, bool follow,
                            uint64_t expected_size, bool required) {
    OsStat st = {0};
    errno = 0;
    int rc = follow ? os_stat(path, &st) : os_lstat(path, &st);
    const int error = errno;
    const unsigned fs_result = rc ? (unsigned)fsdevGetLastResult() : 0;
    bool ok = rc == 0 && st.is_regular && !st.is_dir && !st.is_symlink && st.size == expected_size;
    LOG("path_metadata phase=%s api=%s rc=%d errno=%d fs_result=%08x"
        " regular=%d dir=%d symlink=%d size=%" PRIu64 " expected=%" PRIu64 "\n",
        phase, follow ? "stat" : "lstat", rc, error, fs_result, st.is_regular, st.is_dir,
        st.is_symlink, st.size, expected_size);
    if (required)
        check(follow ? "closed file stat" : "closed file lstat", ok);
    else
        LOG("capability open_writer_%s=%s\n", follow ? "stat" : "lstat",
            ok ? "PASS" : "UNAVAILABLE_OR_INCONSISTENT");
    return ok;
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
        // libnx 4.12.0 fsdev_stat opens a second read handle for files.
        // Separate open-writer compatibility from the closed-file contract.
        path_stat_check("writer-open", file, true, 3, false);
        path_stat_check("writer-open", file, false, 3, false);
        check("seek before fdopen", os_fd_seek(fd, 0, OS_SEEK_SET) == 0);
        FILE *stream = os_fdopen(fd, "rb");
        check("fdopen", stream != NULL);
        if (stream) {
            check("fdopen read", fread(readback, 1, 3, stream) == 3 && !memcmp(bytes, readback, 3));
            check("fdopen owns close", fclose(stream) == 0);
        } else {
            check("close", os_fd_close(fd) == 0);
        }
        path_stat_check("writer-closed", file, true, 3, true);
        path_stat_check("writer-closed", file, false, 3, true);
        Directory d = {0};
        check("directory enumeration",
              os_listdir(dir, visit, &d) == 0 && d.entries == 1 && d.found);
        unsigned visits = 0;
        check("directory early stop", os_listdir(dir, visit_stop, &visits) == 0 && visits == 1);
        check("fixture unlink", os_unlink(file) == 0);
    }
    check("fixture directory cleanup", os_rmdir(dir) == 0);
}

static bool read_marker(const char *path, uint8_t expected) {
    int fd = os_fd_open(path, OS_O_RDONLY);
    if (fd < 0)
        return false;
    uint8_t value = 0, extra = 0;
    bool ok = os_fd_read(fd, &value, 1) == 1 && value == expected && os_fd_read(fd, &extra, 1) == 0;
    return os_fd_close(fd) == 0 && ok;
}

static bool write_marker(int fd, uint8_t value) {
    bool ok = os_fd_write(fd, &value, 1) == 1;
    return os_fd_close(fd) == 0 && ok;
}

static void test_paths(void) {
    char dir[] = "sdmc:/switch/recomp-probe/path-XXXXXX";
    errno = 0;
    int made = os_mkdtemp(dir);
    LOG("temporary_directory rc=%d errno=%d fs_result=%08x\n", made, errno,
        made ? (unsigned)fsdevGetLastResult() : 0);
    check("exclusive temporary directory", made == 0);
    if (made)
        return;
    char sub[256], source[256], target[256], request[512], resolved[1024], cwd[1024];
    snprintf(sub, sizeof sub, "%s/MixedCase", dir);
    snprintf(source, sizeof source, "%s/source-XXXXXX", dir);
    snprintf(target, sizeof target, "%s/target-XXXXXX", dir);
    errno = 0;
    int src = os_mkstemp(source);
    LOG("temporary_source fd=%d errno=%d\n", src, errno);
    errno = 0;
    int dst = os_mkstemp(target);
    LOG("temporary_target fd=%d errno=%d\n", dst, errno);
    check("two exclusive temporary files", src >= 0 && dst >= 0 && strcmp(source, target));
    bool src_ok = src >= 0 && write_marker(src, 0x37);
    bool dst_ok = dst >= 0 && write_marker(dst, 0x91);
    check("temporary file contents", src_ok && dst_ok);
    const int sub_created = os_mkdir(sub);
    check("case fixture directory", sub_created == 0);

    snprintf(request, sizeof request, "%s//MixedCase/.././", dir);
    check("normalize dot and repeated separators",
          os_realpath(request, resolved, sizeof resolved) == 0 && !strcmp(resolved, dir));
    snprintf(request, sizeof request, "%s/missing/..", dir);
    check("missing intermediate rejected", os_realpath(request, resolved, sizeof resolved) != 0);
    if (src_ok) {
        snprintf(request, sizeof request, "%s/..", source);
        check("file intermediate rejected", os_realpath(request, resolved, sizeof resolved) != 0);
        snprintf(request, sizeof request, "%s/", source);
        check("file trailing slash rejected", os_realpath(request, resolved, sizeof resolved) != 0);
    }
    check("foreign device rejected", os_realpath("romfs:/", resolved, sizeof resolved) != 0);
    char tiny[2] = {0x37, 0x12};
    check("short realpath buffer unchanged",
          os_realpath(dir, tiny, sizeof tiny) != 0 && tiny[0] == 0x37 && tiny[1] == 0x12);
    check("SD root parent clamps", os_realpath("sdmc:/../..", resolved, sizeof resolved) == 0 &&
                                       !strcmp(resolved, "sdmc:/"));
    check("case-insensitive directory lookup", os_directory_contains(dir, "mixedcase") != 0);
    if (src_ok)
        check("directory lookup rejects file",
              !os_directory_contains(dir, strrchr(source, '/') + 1));
    check("directory lookup rejects path", !os_directory_contains(dir, "../MixedCase"));

    const int got_cwd = os_getcwd(cwd, sizeof cwd);
    check("capture original cwd", got_cwd == 0);
    if (!got_cwd) {
        const int changed = os_chdir(dir);
        check("chdir SD fixture", changed == 0);
        if (!changed) {
            check("relative realpath",
                  os_realpath("MixedCase/..", resolved, sizeof resolved) == 0 &&
                      !strcmp(resolved, dir));
            check("restore original cwd", os_chdir(cwd) == 0);
        }
    }

    if (src_ok) {
        check("explicit path initialization", os_switch_configure_paths(source, dir) == 0);
        check("executable path",
              os_exe_path(resolved, sizeof resolved) == 0 && !strcmp(resolved, source));
        check("temporary directory", !strcmp(os_temp_dir(), dir));
        snprintf(request, sizeof request, "%s/data/Fixture-1", dir);
        check("user data path", os_user_data_dir("Fixture-1", resolved, sizeof resolved) == 0 &&
                                    !strcmp(resolved, request));
        check("invalid app component",
              os_user_data_dir(".. ", resolved, sizeof resolved) != 0 &&
                  os_user_data_dir("../bad", resolved, sizeof resolved) != 0);
        check("invalid root rejected without changing configuration",
              os_switch_configure_paths(source, "sdmc:/") != 0 && !strcmp(os_temp_dir(), dir));
        check("invalid executable rejected without changing configuration",
              os_switch_configure_paths(dir, dir) != 0 &&
                  os_exe_path(resolved, sizeof resolved) == 0 && !strcmp(resolved, source));
    }

    bool source_removed = false;
    if (src_ok && dst_ok) {
        errno = 0;
        const int renamed = os_rename(source, target);
        const int rename_error = errno;
        LOG("rename_replace rc=%d errno=%d\n", renamed, rename_error);
        LOG("capability native_rename_replace=%s\n",
            !renamed ? "SUPPORTED" : rename_error == EEXIST ? "UNSUPPORTED" : "ERROR");
        check("native rename outcome classified", !renamed || rename_error == EEXIST);
        if (!renamed) {
            OsStat st;
            check("replacement contents and source removed",
                  read_marker(target, 0x37) && os_lstat(source, &st) != 0 && errno == ENOENT);
            source_removed = true;
        } else {
            check("refused replacement preserved both files",
                  read_marker(source, 0x37) && read_marker(target, 0x91));
        }
    }
    if (src >= 0 && !source_removed)
        check("source cleanup", os_unlink(source) == 0);
    if (dst >= 0)
        check("target cleanup", os_unlink(target) == 0);
    if (!sub_created)
        check("case fixture cleanup", os_rmdir(sub) == 0);
    check("temporary directory cleanup", os_rmdir(dir) == 0);
}

static bool create_publication_marker(const char *path, uint8_t value) {
    int fd = os_fd_open(path, OS_O_RDWR | OS_O_CREAT | OS_O_EXCL);
    if (fd < 0)
        return false;
    bool ok = os_fd_write(fd, &value, 1) == 1 && os_fd_fsync(fd) == 0;
    return os_fd_close(fd) == 0 && ok;
}

static bool publication_state(const PubOps *ops, PubState expected) {
    PubState state = PUB_CONFLICT;
    int rc = pub_inspect(ops, &state);
    LOG("publication state=%d expected=%d rc=%d errno=%d\n",
        (int)state, (int)expected, rc, rc ? errno : 0);
    return rc == 0 && state == expected;
}

static void test_publication(void) {
    char dir[] = "sdmc:/switch/recomp-probe/publication-XXXXXX";
    if (os_mkdtemp(dir)) {
        check("publication private directory", false);
        return;
    }
    SwitchPublication p;
    if (switch_pub_open(dir, &p)) {
        check("publication initialization", false);
        return;
    }
    PubOps ops = switch_pub_ops(&p);
    const char *current = p.paths[PUB_CURRENT];
    const char *incoming = p.paths[PUB_INCOMING];
    const char *previous = p.paths[PUB_PREVIOUS];

    bool ok = publication_state(&ops, PUB_EMPTY) &&
              create_publication_marker(incoming, 0x31) &&
              pub_publish(&ops) == 0 &&
              publication_state(&ops, PUB_CURRENT_ONLY) && read_marker(current, 0x31);
    check("publication first file", ok);
    if (!ok)
        goto preserve;
    ok = create_publication_marker(incoming, 0x72) &&
         publication_state(&ops, PUB_REPLACE_READY);
    check("publication replacement staged", ok);
    if (!ok)
        goto preserve;
    // Simulate process interruption at the boundary between the two native
    // renames; reopen the protocol from its directory, not in-memory state.
    ok = ops.move(ops.context, PUB_CURRENT, PUB_PREVIOUS) == 0 &&
         publication_state(&ops, PUB_INTERRUPTED) &&
         read_marker(previous, 0x31) && read_marker(incoming, 0x72);
    check("publication interrupted window preserves both files", ok);
    if (!ok)
        goto preserve;
    ok = switch_pub_open(dir, &p) == 0 && pub_recover(&ops) == 0 &&
         pub_recover(&ops) == 0 && publication_state(&ops, PUB_REPLACE_READY) &&
         read_marker(current, 0x31) && read_marker(incoming, 0x72);
    check("publication restart recovery and repeat", ok);
    if (!ok)
        goto preserve;
    ok = pub_publish(&ops) == 0 && publication_state(&ops, PUB_PUBLISHED) &&
         pub_recover(&ops) == 0 && read_marker(current, 0x72) && read_marker(previous, 0x31);
    check("publication replacement retains previous", ok);
    if (!ok)
        goto preserve;
    errno = 0;
    ok = pub_publish(&ops) == -1 && errno == EBUSY &&
         read_marker(current, 0x72) && read_marker(previous, 0x31);
    check("publication rejects second commit before archive", ok);
    if (!ok)
        goto preserve;
    // Only the synthetic fixture may be removed, after verification.
    check("publication fixture current cleanup", os_unlink(current) == 0);
    check("publication fixture previous cleanup", os_unlink(previous) == 0);
    check("publication fixture directory cleanup", os_rmdir(dir) == 0);
    return;

preserve:
    LOG("publication fixture preserved for inspection: %s\n", dir);
}

static void test_environment(void) {
    const char *name = "RECOMP_SWITCH_PROBE_TEST_ENV";
    check("environment write", os_setenv(name, "with spaces") == 0);
    const char *value = os_getenv(name);
    check("environment read", value && !strcmp(value, "with spaces"));
    check("environment empty value",
          os_setenv(name, "") == 0 && os_getenv(name) && !*os_getenv(name));
    check("environment unset", os_unsetenv(name) == 0 && !os_getenv(name));
    check("ASCII case comparison", os_strcasecmp("FiXtUrE", "fixture") == 0);
}

int main(void) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    os_mkdir("sdmc:/switch/recomp-probe");
    report = fopen("sdmc:/switch/recomp-probe/os-contract-v4-latest.txt", "w");
    LOG("recomp Switch OS contract probe v4 applet_type=%d pointer_bits=%zu hos_version=%08x\n",
        (int)appletGetAppletType(), sizeof(void *) * 8, (unsigned)hosversionGet());
    check("report opened", report != NULL);
    if (report) {
        test_threads();
        test_time();
        test_files();
        test_paths();
        test_publication();
        test_environment();
    }
    LOG("tests_result=%s failures=%u\n", failures ? "FAIL" : "PASS", failures);
    LOG("Press PLUS to exit.\n");
    bool plus = false;
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) {
            plus = true;
            break;
        }
        consoleUpdate(NULL);
    }
    LOG("exit_stage=request reason=%s\n", plus ? "plus" : "applet");
    check("detached queue drained before shutdown", drain_detached("shutdown"));
    // No console calls after consoleExit. Keep the report open to distinguish
    // console teardown from later libc/libnx/loader teardown.
    LOG("exit_stage=before-console-exit\n");
    consoleExit(NULL);
    if (report) {
        fprintf(report, "exit_stage=after-console-exit\n");
        fflush(report);
        fprintf(report, "result=%s failures=%u\n", failures ? "FAIL" : "PASS", failures);
        fprintf(report, "exit_stage=before-report-close-and-main-return\n");
        fflush(report);
        if (fclose(report))
            ++failures;
        report = NULL;
    }
    return failures ? 1 : 0;
}
