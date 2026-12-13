#pragma once
#include <errno.h>

// A managed directory containing three reserved regular-file slots. The
// caller owns exclusive access across inspection, publication and recovery.
// move must refuse existing destinations. No unlink operation is provided.
typedef enum { PUB_CURRENT, PUB_INCOMING, PUB_PREVIOUS } PubSlot;
typedef enum {
    PUB_EMPTY, PUB_CURRENT_ONLY, PUB_FIRST_READY, PUB_REPLACE_READY,
    PUB_INTERRUPTED, PUB_PUBLISHED, PUB_CONFLICT
} PubState;
typedef struct {
    void *context;
    int (*exists)(void *, PubSlot); // 1 regular file, 0 absent, -1 error
    int (*move)(void *, PubSlot, PubSlot); // 0 success, -1 errno
} PubOps;

static inline int pub_inspect(const PubOps *ops, PubState *out) {
    if (!ops || !ops->exists || !out) {
        errno = EINVAL;
        return -1;
    }
    unsigned mask = 0;
    for (unsigned i = 0; i < 3; ++i) {
        int rc = ops->exists(ops->context, (PubSlot)i);
        if (rc < 0)
            return -1;
        if (rc > 1) {
            errno = EINVAL;
            return -1;
        }
        mask |= (unsigned)rc << i;
    }
    static const PubState states[] = {
        PUB_EMPTY, PUB_CURRENT_ONLY, PUB_FIRST_READY, PUB_REPLACE_READY,
        PUB_CONFLICT, PUB_PUBLISHED, PUB_INTERRUPTED, PUB_CONFLICT
    };
    *out = states[mask];
    return 0;
}

// Incoming must already be fully written, flushed, closed and validated.
// On any reported failure, inspect again before retry/recovery. In particular
// a failed move must not be assumed to have left its source/dest unchanged.
static inline int pub_publish(const PubOps *ops) {
    PubState state;
    if (!ops || !ops->move) {
        errno = EINVAL;
        return -1;
    }
    if (pub_inspect(ops, &state))
        return -1;
    if (state != PUB_FIRST_READY && state != PUB_REPLACE_READY) {
        errno = EBUSY;
        return -1;
    }
    if (state == PUB_REPLACE_READY && ops->move(ops->context, PUB_CURRENT, PUB_PREVIOUS))
        return -1;
    return ops->move(ops->context, PUB_INCOMING, PUB_CURRENT);
}

// Recover the interrupted two-rename window by restoring the old current.
// A published state keeps previous until the caller independently verifies
// current and explicitly archives/discards previous. Ambiguous states fail
// closed. No promise of power-loss durability or atomic replacement.
static inline int pub_recover(const PubOps *ops) {
    PubState state;
    if (!ops || !ops->move) {
        errno = EINVAL;
        return -1;
    }
    if (pub_inspect(ops, &state))
        return -1;
    if (state == PUB_INTERRUPTED)
        return ops->move(ops->context, PUB_PREVIOUS, PUB_CURRENT);
    if (state == PUB_CONFLICT) {
        errno = EBUSY;
        return -1;
    }
    return 0;
}
