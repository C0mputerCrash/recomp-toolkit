#include "../switch_temp_create.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

static unsigned attempts, collisions;
static int terminal_error;
static char previous[64];
static int create(const char *candidate) {
    assert(strlen(candidate) < sizeof previous);
    assert(strcmp(previous, candidate) != 0);
    memcpy(previous, candidate, strlen(candidate) + 1);
    ++attempts;
    if (attempts <= collisions) {
        errno = EEXIST;
        return -1;
    }
    if (terminal_error) {
        errno = terminal_error;
        return -1;
    }
    return 17;
}

static void reset(unsigned n, int error) {
    attempts = 0;
    collisions = n;
    terminal_error = error;
    previous[0] = 0;
}

int main(void) {
    char path[64] = "sdmc:/test/item-XXXXXX";
    reset(2, 0);
    assert(switch_temp_create(path, 2176782335u, create) == 17);
    assert(attempts == 3 && !strcmp(path, "sdmc:/test/item-000001"));

    memcpy(path, "sdmc:/test/item-XXXXXX", sizeof "sdmc:/test/item-XXXXXX");
    reset(128, 0);
    assert(switch_temp_create(path, 123, create) == -1 && errno == EEXIST);
    assert(attempts == 128 && !strcmp(path, "sdmc:/test/item-XXXXXX"));

    reset(1, EIO);
    assert(switch_temp_create(path, 123, create) == -1 && errno == EIO);
    assert(attempts == 2 && !strcmp(path, "sdmc:/test/item-XXXXXX"));

    reset(0, EACCES);
    assert(switch_temp_create(path, 0, create) == -1 && errno == EACCES);
    assert(attempts == 1 && !strcmp(path, "sdmc:/test/item-XXXXXX"));

    reset(0, 0);
    memcpy(path, "sdmc:/test/item-XXXXX", sizeof "sdmc:/test/item-XXXXX");
    assert(switch_temp_create(path, 0, create) == -1 && errno == EINVAL);
    assert(attempts == 0 && !strcmp(path, "sdmc:/test/item-XXXXX"));
    assert(switch_temp_create(NULL, 0, create) == -1 && errno == EINVAL);
    puts("Switch temporary name regression PASS");
}
