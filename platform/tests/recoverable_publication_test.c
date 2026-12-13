#include "../recoverable_publication.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

typedef struct {
    int value[3];
    unsigned calls, fail_at;
    int fail_after;
} Fixture;

static int exists(void *ctx, PubSlot slot) {
    return ((Fixture *)ctx)->value[slot] != 0;
}

static int move(void *ctx, PubSlot from, PubSlot to) {
    Fixture *f = ctx;
    assert(f->value[from] && !f->value[to]);
    int fail = ++f->calls == f->fail_at;
    if (!fail || f->fail_after) {
        f->value[to] = f->value[from];
        f->value[from] = 0;
    }
    if (fail) {
        errno = EIO;
        return -1;
    }
    return 0;
}

static PubState inspect(PubOps *ops) {
    PubState state;
    assert(pub_inspect(ops, &state) == 0);
    return state;
}

int main(void) {
    static const PubState expected[] = {
        PUB_EMPTY, PUB_CURRENT_ONLY, PUB_FIRST_READY, PUB_REPLACE_READY,
        PUB_CONFLICT, PUB_PUBLISHED, PUB_INTERRUPTED, PUB_CONFLICT
    };
    for (unsigned mask = 0; mask < 8; ++mask) {
        Fixture f = {{mask & 1 ? 1 : 0, mask & 2 ? 2 : 0, mask & 4 ? 3 : 0},0,0,0};
        PubOps ops = {&f, exists, move};
        assert(inspect(&ops) == expected[mask]);
        if (mask != 2 && mask != 3) {
            assert(pub_publish(&ops) == -1 && errno == EBUSY && f.calls == 0);
        }
        if (expected[mask] == PUB_CONFLICT)
            assert(pub_recover(&ops) == -1 && errno == EBUSY && f.calls == 0);
    }
    for (unsigned fail = 0; fail <= 2; ++fail)
        for (int after = 0; after <= 1; ++after) {
            Fixture f = {{1,2,0},0,fail,after};
            PubOps ops = {&f, exists, move};
            assert(pub_publish(&ops) == (fail ? -1 : 0));
            assert((f.value[0] == 1 || f.value[2] == 1));
            assert((f.value[0] == 2 || f.value[1] == 2));
            f.fail_at = 0;
            assert(pub_recover(&ops) == 0);
            assert(pub_recover(&ops) == 0);
            if (!fail || (fail == 2 && after)) {
                assert(inspect(&ops) == PUB_PUBLISHED);
                assert(f.value[0] == 2 && f.value[2] == 1);
            } else {
                assert(inspect(&ops) == PUB_REPLACE_READY);
                assert(f.value[0] == 1 && f.value[1] == 2);
            }
        }
    for (int after = 0; after <= 1; ++after) {
        Fixture f = {{0,2,1},0,1,after};
        PubOps ops = {&f, exists, move};
        assert(pub_recover(&ops) == -1);
        f.fail_at = 0;
        assert(pub_recover(&ops) == 0);
        assert(f.value[0] == 1 && f.value[1] == 2 && !f.value[2]);
    }
    Fixture first = {{0,2,0},0,0,0};
    PubOps ops = {&first, exists, move};
    assert(pub_publish(&ops) == 0 && inspect(&ops) == PUB_CURRENT_ONLY);
    assert(first.value[0] == 2);
    puts("publication state and injected rename failure regression PASS");
}
