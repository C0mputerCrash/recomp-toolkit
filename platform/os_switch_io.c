#include <stdbool.h>
#include "os.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

static size_t max_ssize_count(void) {
    const size_t size_bits = sizeof(size_t) * CHAR_BIT;
    const size_t ssize_bits = sizeof(ssize_t) * CHAR_BIT;
    if (ssize_bits >= size_bits)
        return (size_t)-1 >> 1;
    return ((size_t)1 << (ssize_bits - 1)) - 1;
}

static void fill_stat(const struct stat *st, OsStat *out) {
    *out = (OsStat){
        .size = (uint64_t)st->st_size,
        .atime = st->st_atime,
        .mtime = st->st_mtime,
        .ctime = st->st_ctime,
        .ino = (uint64_t)st->st_ino,
        .is_dir = S_ISDIR(st->st_mode),
        .is_regular = S_ISREG(st->st_mode),
        .is_symlink = S_ISLNK(st->st_mode),
        .is_readonly = !(st->st_mode & S_IWUSR),
    };
}

int os_stat(const char *path, OsStat *out) {
    struct stat st;
    if (stat(path, &st))
        return -1;
    fill_stat(&st, out);
    return 0;
}

int os_lstat(const char *path, OsStat *out) {
    // libnx fsdev has no symbolic links and aliases lstat_r to stat_r.
    // Use the working stat entry point for explicit SD paths, rather than
    // depending on newlib's separate lstat dispatch. Do not follow links
    // on other devices that might implement them.
    if (path && !strncmp(path, "sdmc:/", 6))
        return os_stat(path, out);
    struct stat st;
    if (lstat(path, &st))
        return -1;
    fill_stat(&st, out);
    return 0;
}

int os_mkdir(const char *path) {
    return mkdir(path, 0755);
}

int os_unlink(const char *path) {
    return unlink(path);
}

int os_rmdir(const char *path) {
    return rmdir(path);
}

int os_getcwd(char *buf, size_t cap) {
    return getcwd(buf, cap) ? 0 : -1;
}

int os_chdir(const char *path) {
    return chdir(path);
}

int os_listdir(const char *path, OsListDirFn fn, void *user) {
    DIR *dir = opendir(path);
    if (!dir)
        return -1;
    int error = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            error = errno;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        if (fn(entry->d_name, user))
            break;
    }
    if (closedir(dir) && !error)
        error = errno;
    if (error) {
        errno = error;
        return -1;
    }
    return 0;
}

int os_free_space(const char *path, uint64_t *bytes_out) {
    struct statvfs st;
    if (statvfs(path, &st))
        return -1;
    uint64_t unit = st.f_frsize ? st.f_frsize : st.f_bsize;
    if (unit && (uint64_t)st.f_bavail > UINT64_MAX / unit) {
        errno = EOVERFLOW;
        return -1;
    }
    *bytes_out = unit * (uint64_t)st.f_bavail;
    return 0;
}

int os_fd_open(const char *path, int flags) {
    int native;
    switch (flags & 3) {
    case OS_O_RDONLY:
        native = O_RDONLY;
        break;
    case OS_O_WRONLY:
        native = O_WRONLY;
        break;
    case OS_O_RDWR:
        native = O_RDWR;
        break;
    default:
        errno = EINVAL;
        return -1;
    }
    if (flags & ~(3 | OS_O_CREAT | OS_O_EXCL | OS_O_TRUNC)) {
        errno = EINVAL;
        return -1;
    }
    if (flags & OS_O_CREAT)
        native |= O_CREAT;
    if (flags & OS_O_EXCL)
        native |= O_EXCL;
    if (flags & OS_O_TRUNC)
        native |= O_TRUNC;
    return open(path, native, 0644);
}

int64_t os_fd_read(int fd, void *buf, size_t n) {
    if (n > max_ssize_count()) {
        errno = EINVAL;
        return -1;
    }
    return read(fd, buf, n);
}

int64_t os_fd_write(int fd, const void *buf, size_t n) {
    if (n > max_ssize_count()) {
        errno = EINVAL;
        return -1;
    }
    return write(fd, buf, n);
}

int64_t os_fd_seek(int fd, int64_t off, int whence) {
    off_t pos = (off_t)off;
    if ((int64_t)pos != off) {
        errno = EOVERFLOW;
        return -1;
    }
    int native;
    switch (whence) {
    case OS_SEEK_SET:
        native = SEEK_SET;
        break;
    case OS_SEEK_CUR:
        native = SEEK_CUR;
        break;
    case OS_SEEK_END:
        native = SEEK_END;
        break;
    default:
        errno = EINVAL;
        return -1;
    }
    return (int64_t)lseek(fd, pos, native);
}

int os_fd_close(int fd) {
    return close(fd);
}

int os_fd_dup(int fd) {
    return dup(fd);
}

int os_fd_fsync(int fd) {
    return fsync(fd);
}

int os_fd_truncate(int fd, int64_t length) {
    off_t n = (off_t)length;
    if (length < 0 || (int64_t)n != length) {
        errno = length < 0 ? EINVAL : EOVERFLOW;
        return -1;
    }
    return ftruncate(fd, n);
}

int os_fd_stat(int fd, OsStat *out) {
    struct stat st;
    if (fstat(fd, &st))
        return -1;
    fill_stat(&st, out);
    return 0;
}

void *os_fdopen(int fd, const char *mode) {
    return fdopen(fd, mode);
}
