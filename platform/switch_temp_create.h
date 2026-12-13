#pragma once

#include <errno.h>
#include <stdint.h>
#include <string.h>

// The callback must atomically create the candidate (mkdir or O_EXCL open)
// and return a nonnegative success value or -1 with errno. Only EEXIST
// is retried. Never stat then create, truncate, or unlink a candidate.
typedef int (*SwitchTempCreate)(const char *candidate);

static inline int switch_temp_create(char *path, uint64_t seed, SwitchTempCreate create) {
    if (!path || !create) {
        errno = EINVAL;
        return -1;
    }
    const size_t n = strlen(path);
    if (n < 6 || memcmp(path + n - 6, "XXXXXX", 6)) {
        errno = EINVAL;
        return -1;
    }
    static const char digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    const uint64_t space = UINT64_C(2176782336); // 36^6, FAT case insensitive
    const uint64_t start = seed % space;
    char *suffix = path + n - 6;
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
        uint64_t value = (start + attempt) % space;
        for (unsigned i = 6; i > 0; --i) {
            suffix[i - 1] = digits[value % 36];
            value /= 36;
        }
        int rc = create(path);
        if (rc >= 0)
            return rc;
        int saved = errno;
        if (saved != EEXIST) {
            memcpy(suffix, "XXXXXX", 6);
            errno = saved;
            return -1;
        }
    }
    memcpy(suffix, "XXXXXX", 6);
    errno = EEXIST;
    return -1;
}
