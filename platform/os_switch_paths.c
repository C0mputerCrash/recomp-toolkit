#include <stdbool.h>
#include "os.h"
#include "os_switch_paths.h"
#include "switch_temp_create.h"
#include <stdatomic.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { PATH_CAP = 1024, SD_ROOT_LEN = 6 };
static const char sd_root[] = "sdmc:/";
static char exe_path[PATH_CAP];
static char writable_root[PATH_CAP];

static int error(int code) {
    errno = code;
    return -1;
}

static int copy_path(char *out, size_t cap, const char *path) {
    size_t n = strlen(path) + 1;
    if (!out || n > cap)
        return error(ERANGE);
    memcpy(out, path, n);
    return 0;
}

// fsdev on SD does not expose symlinks. Check each component before
// traversing it; a missing/file component followed by ".." is not valid.
static int walk(char *resolved, const char *tail, OsStat *st) {
    size_t len = strlen(resolved);
    while (*tail) {
        if (!st->is_dir)
            return error(ENOTDIR);
        while (*tail == '/')
            ++tail;
        if (!*tail)
            break;
        const char *end = strchr(tail, '/');
        size_t n = end ? (size_t)(end - tail) : strlen(tail);
        if (memchr(tail, ':', n) || memchr(tail, '\\', n))
            return error(EINVAL);
        if (n == 1 && tail[0] == '.') {
            // current directory
        } else if (n == 2 && tail[0] == '.' && tail[1] == '.') {
            if (len > SD_ROOT_LEN) {
                char *slash = strrchr(resolved, '/');
                len = (size_t)(slash - resolved);
                if (len < SD_ROOT_LEN)
                    len = SD_ROOT_LEN;
                resolved[len] = '\0';
            }
        } else {
            const size_t separator = len > SD_ROOT_LEN;
            if (n >= PATH_CAP - len - separator)
                return error(ENAMETOOLONG);
            if (separator)
                resolved[len++] = '/';
            memcpy(resolved + len, tail, n);
            len += n;
            resolved[len] = '\0';
        }
        if (os_lstat(resolved, st))
            return -1;
        if (st->is_symlink)
            return error(ENOTSUP);
        tail += n;
    }
    return 0;
}

int os_realpath(const char *path, char *out, size_t cap) {
    if (!path || !*path || !out)
        return error(EINVAL);
    if (strnlen(path, PATH_CAP) == PATH_CAP)
        return error(ENAMETOOLONG);
    char resolved[PATH_CAP] = "sdmc:/";
    OsStat st;
    if (os_lstat(resolved, &st))
        return -1;
    if (!strncmp(path, sd_root, SD_ROOT_LEN)) {
        path += SD_ROOT_LEN;
    } else {
        if (strchr(path, ':'))
            return error(ENOTSUP);
        char cwd[PATH_CAP];
        if (os_getcwd(cwd, sizeof cwd))
            return -1;
        if (strncmp(cwd, sd_root, SD_ROOT_LEN))
            return error(ENOTSUP);
        if (*path != '/' && walk(resolved, cwd + SD_ROOT_LEN, &st))
            return -1;
    }
    if (walk(resolved, path, &st))
        return -1;
    return copy_path(out, cap, resolved);
}

struct DirectoryQuery {
    const char *dir, *name;
    bool found;
};

static int find_directory(const char *entry, void *data) {
    struct DirectoryQuery *query = data;
    if (strcasecmp(entry, query->name))
        return 0;
    char path[PATH_CAP];
    int n = snprintf(path, sizeof path, "%s%s%s", query->dir,
                     !strcmp(query->dir, sd_root) ? "" : "/", entry);
    OsStat st;
    if (n >= 0 && (size_t)n < sizeof path && !os_stat(path, &st) && st.is_dir) {
        query->found = true;
        return 1;
    }
    return 0;
}

int os_directory_contains(const char *path, const char *name) {
    if (!path || !name || !*name || strpbrk(name, "/\\:") || !strcmp(name, ".") ||
        !strcmp(name, ".."))
        return 0;
    char resolved[PATH_CAP];
    if (os_realpath(path, resolved, sizeof resolved))
        return 0;
    struct DirectoryQuery query = {resolved, name, false};
    return os_listdir(resolved, find_directory, &query) == 0 && query.found;
}

int os_switch_configure_paths(const char *executable, const char *root) {
    char exe[PATH_CAP], dir[PATH_CAP];
    OsStat st;
    if (os_realpath(executable, exe, sizeof exe) || os_stat(exe, &st))
        return -1;
    if (!st.is_regular)
        return error(EINVAL);
    if (os_realpath(root, dir, sizeof dir) || os_stat(dir, &st))
        return -1;
    if (!st.is_dir || !strcmp(dir, sd_root))
        return error(EINVAL);
    memcpy(exe_path, exe, strlen(exe) + 1);
    memcpy(writable_root, dir, strlen(dir) + 1);
    return 0;
}

int os_exe_path(char *buf, size_t cap) {
    if (!*exe_path)
        return error(ENXIO);
    return copy_path(buf, cap, exe_path);
}

const char *os_temp_dir(void) {
    // Host initialization is required before runtime use. An unsupported
    // device prefix fails closed instead of silently writing to SD root.
    return *writable_root ? writable_root : "recomp-unconfigured:/";
}

int os_user_data_dir(const char *app, char *buf, size_t cap) {
    if (!*writable_root)
        return error(ENXIO);
    if (!app || !*app || *app == '.' || app[strlen(app) - 1] == '.')
        return error(EINVAL);
    for (const char *p = app; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
              *p == '-' || *p == '_' || *p == '.'))
            return error(EINVAL);
    char path[PATH_CAP];
    int n = snprintf(path, sizeof path, "%s/data/%s", writable_root, app);
    if (n < 0 || (size_t)n >= sizeof path)
        return error(ENAMETOOLONG);
    return copy_path(buf, cap, path);
}

int os_rename(const char *from, const char *to) {
    // Never delete the destination to emulate replacement on an SD backend
    // that refuses it: a failed second operation could destroy a save.
    return rename(from, to);
}

static atomic_uint temp_sequence;

static uint64_t temp_seed(void) {
    // Uniqueness comes from exclusive creation, not secrecy or the clock.
    return os_monotonic_ns() ^ ((uint64_t)os_process_id() << 32) ^
           atomic_fetch_add_explicit(&temp_sequence, 1, memory_order_relaxed);
}

static int create_temp_file(const char *path) {
    return os_fd_open(path, OS_O_RDWR | OS_O_CREAT | OS_O_EXCL);
}

int os_mkstemp(char *path) {
    return switch_temp_create(path, temp_seed(), create_temp_file);
}

int os_mkdtemp(char *path) {
    return switch_temp_create(path, temp_seed(), os_mkdir);
}

const char *os_getenv(const char *name) {
    return getenv(name);
}

int os_setenv(const char *name, const char *value) {
    return setenv(name, value, 1);
}

int os_unsetenv(const char *name) {
    return unsetenv(name);
}

int os_strcasecmp(const char *a, const char *b) {
    return strcasecmp(a, b);
}
