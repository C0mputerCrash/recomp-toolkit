#pragma once
#include "os.h"
#include "recoverable_publication.h"
#include <stdio.h>
#include <string.h>

// The directory must be dedicated to this publication protocol and owned
// exclusively by the caller, including across restart recovery. Do not
// use these fixed names in arbitrary guest directories.
typedef struct {
    char paths[3][1024];
} SwitchPublication;

static inline int switch_pub_exists(void *context, PubSlot slot) {
    SwitchPublication *p = context;
    OsStat st;
    if (os_lstat(p->paths[slot], &st))
        return errno == ENOENT ? 0 : -1;
    if (!st.is_regular || st.is_symlink) {
        errno = EINVAL;
        return -1;
    }
    return 1;
}

static inline int switch_pub_move(void *context, PubSlot from, PubSlot to) {
    SwitchPublication *p = context;
    int present = switch_pub_exists(context, to);
    if (present < 0)
        return -1;
    if (present) {
        errno = EEXIST;
        return -1;
    }
    return os_rename(p->paths[from], p->paths[to]);
}

static inline int switch_pub_open(const char *directory, SwitchPublication *out) {
    char resolved[1024];
    OsStat st;
    if (!out || !directory) {
        errno = EINVAL;
        return -1;
    }
    if (os_realpath(directory, resolved, sizeof resolved) || os_lstat(resolved, &st))
        return -1;
    if (!st.is_dir || strcmp(resolved, "sdmc:/") == 0) {
        errno = EINVAL;
        return -1;
    }
    static const char *const names[] = {"current", "incoming", "previous"};
    SwitchPublication p;
    for (unsigned i = 0; i < 3; ++i) {
        int n = snprintf(p.paths[i], sizeof p.paths[i], "%s/%s", resolved, names[i]);
        if (n < 0 || (size_t)n >= sizeof p.paths[i]) {
            errno = ENAMETOOLONG;
            return -1;
        }
    }
    *out = p;
    return 0;
}

static inline PubOps switch_pub_ops(SwitchPublication *p) {
    PubOps ops = {p, switch_pub_exists, switch_pub_move};
    return ops;
}
