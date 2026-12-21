#include <stdbool.h>
#include "os.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <switch.h>

// Horizon offers a homebrew NRO no dynamic loader, child processes, directory
// notifications, registry or signal-based faults; each reports os.h's failure.

static const char *switch_dl_error = "dynamic loading is not available on Horizon";

void *os_dlopen(const char *path) {
    (void)path;
    errno = ENOSYS;
    return NULL;
}

void *os_dlopen_system(const char *name) {
    (void)name;
    errno = ENOSYS;
    return NULL;
}

void *os_dlopen_noload(const char *path) {
    (void)path;
    return NULL;
}

void *os_dlsym(void *handle, const char *name) {
    (void)handle;
    (void)name;
    errno = ENOSYS;
    return NULL;
}

int os_dlclose(void *handle) {
    (void)handle;
    errno = ENOSYS;
    return -1;
}

const char *os_dlerror(void) {
    return switch_dl_error;
}

const char *os_plugin_extension(void) {
    return ".so";
}

struct OsChildProcess {
    int unused;
};

OsChildProcess *os_child_spawn(const char *const argv[]) {
    (void)argv;
    errno = ENOSYS;
    return NULL;
}

uint32_t os_child_id(OsChildProcess *child, int primary_thread) {
    (void)child;
    (void)primary_thread;
    return 0;
}

int os_child_poll(OsChildProcess *child, int primary_thread, uint32_t *exit_code) {
    (void)child;
    (void)primary_thread;
    (void)exit_code;
    errno = ENOSYS;
    return -1;
}

void os_child_close(OsChildProcess *child) {
    (void)child;
}

int os_spawn(const char *const argv[], int64_t *pid_out) {
    (void)argv;
    (void)pid_out;
    errno = ENOSYS;
    return -1;
}

int os_wait(int64_t pid, int *exit_code) {
    (void)pid;
    (void)exit_code;
    errno = ENOSYS;
    return -1;
}

int os_set_mtime(const char *path, int64_t mtime) {
    (void)path;
    (void)mtime;
    errno = ENOSYS;
    return -1;
}

struct OsDirectoryWatch {
    int unused;
};

OsDirectoryWatch *os_directory_watch_create(const char *path, int subtree, uint32_t filter) {
    (void)path;
    (void)subtree;
    (void)filter;
    errno = ENOSYS;
    return NULL;
}

int os_directory_watch_poll(OsDirectoryWatch *watch) {
    (void)watch;
    errno = ENOSYS;
    return -1;
}

int os_directory_watch_next(OsDirectoryWatch *watch) {
    (void)watch;
    errno = ENOSYS;
    return -1;
}

void os_directory_watch_close(OsDirectoryWatch *watch) {
    (void)watch;
}

int os_registry_read(const char *key, const char *value, char *buf, size_t cap) {
    (void)key;
    (void)value;
    (void)buf;
    (void)cap;
    return -1;
}

const char *os_null_device(void) {
    return "/dev/null";
}

// Only this process uses the profile, so holding the file open is the lock.
struct OsFileLock {
    int fd;
};

OsFileLock *os_file_lock(const char *path) {
    if (!path) {
        errno = EINVAL;
        return NULL;
    }
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0)
        return NULL;
    OsFileLock *lock = (OsFileLock *)malloc(sizeof *lock);
    if (!lock) {
        close(fd);
        errno = ENOMEM;
        return NULL;
    }
    lock->fd = fd;
    return lock;
}

void os_file_unlock(OsFileLock *lock) {
    if (!lock)
        return;
    close(lock->fd);
    free(lock);
}

int os_compare_utf16(uint32_t lcid, uint32_t flags, const uint16_t *a, int a_len, const uint16_t *b,
                     int b_len) {
    (void)lcid;
    (void)flags;
    (void)a;
    (void)a_len;
    (void)b;
    (void)b_len;
    errno = ENOSYS;
    return 0;
}

int os_backtrace(int max_frames, OsFrameFn fn, void *ctx) {
    (void)max_frames;
    (void)fn;
    (void)ctx;
    return 0;
}

int os_install_fault_handlers(OsFaultFn fn) {
    (void)fn;
    return 0;
}

uint64_t os_fault_address(void) {
    return 0;
}

void os_write_stderr_raw(const char *s, size_t n) {
    while (s && n) {
        ssize_t written = write(STDERR_FILENO, s, n);
        if (written <= 0)
            return;
        s += written;
        n -= (size_t)written;
    }
}

void os_exit_immediately(int code) {
    // Leaving through the loader unmaps the program. Threads still running in it
    // would then fault, so end the whole process instead.
    (void)code;
    fsync(STDERR_FILENO);
    svcExitProcess();
    __builtin_unreachable();
}

// No socket service is initialised: every socket reports WSAENETDOWN.
enum { switch_wsaenetdown = 10050 };

int os_hostname(char *buf, size_t cap) {
    static const char name[] = "switch";
    if (!buf || cap == 0)
        return -1;
    snprintf(buf, cap, "%s", name);
    return 0;
}

int os_resolve_ipv4(const char *name, unsigned char addr[4]) {
    if (!name || !addr)
        return -1;
    if (strcmp(name, "localhost") == 0) {
        addr[0] = 127;
        addr[1] = 0;
        addr[2] = 0;
        addr[3] = 1;
        return 0;
    }
    return -1;
}

int os_primary_ipv4(unsigned char addr[4]) {
    (void)addr;
    return -1;
}

int os_socket_error(void) {
    return switch_wsaenetdown;
}

OsSocket os_socket_open(int stream) {
    (void)stream;
    return OS_SOCKET_INVALID;
}

int os_socket_close(OsSocket s) {
    (void)s;
    return -1;
}

int os_socket_bind(OsSocket s, uint32_t addr, uint16_t port) {
    (void)s;
    (void)addr;
    (void)port;
    return -1;
}

int os_socket_connect(OsSocket s, uint32_t addr, uint16_t port) {
    (void)s;
    (void)addr;
    (void)port;
    return -1;
}

int os_socket_listen(OsSocket s, int backlog) {
    (void)s;
    (void)backlog;
    return -1;
}

OsSocket os_socket_accept(OsSocket s, uint32_t *addr, uint16_t *port) {
    (void)s;
    (void)addr;
    (void)port;
    return OS_SOCKET_INVALID;
}

int os_socket_shutdown(OsSocket s, int how) {
    (void)s;
    (void)how;
    return -1;
}

int os_socket_send(OsSocket s, const void *buf, size_t len, int flags, const uint32_t *to_addr,
                   uint16_t to_port) {
    (void)s;
    (void)buf;
    (void)len;
    (void)flags;
    (void)to_addr;
    (void)to_port;
    return -1;
}

int os_socket_recv(OsSocket s, void *buf, size_t len, int flags, uint32_t *from_addr,
                   uint16_t *from_port) {
    (void)s;
    (void)buf;
    (void)len;
    (void)flags;
    (void)from_addr;
    (void)from_port;
    return -1;
}

int os_socket_set_option(OsSocket s, enum OsSocketOption option, int value) {
    (void)s;
    (void)option;
    (void)value;
    return -1;
}

int os_socket_get_option(OsSocket s, enum OsSocketOption option, int *value) {
    (void)s;
    (void)option;
    (void)value;
    return -1;
}

int os_socket_name(OsSocket s, int peer, uint32_t *addr, uint16_t *port) {
    (void)s;
    (void)peer;
    (void)addr;
    (void)port;
    return -1;
}

int os_socket_readable_bytes(OsSocket s, uint32_t *bytes) {
    (void)s;
    (void)bytes;
    return -1;
}

int os_socket_poll(const OsSocket *s, const int *want, int *got, int count, int timeout_ms) {
    (void)s;
    (void)want;
    (void)timeout_ms;
    for (int i = 0; got && i < count; ++i)
        got[i] = 0;
    return -1;
}
