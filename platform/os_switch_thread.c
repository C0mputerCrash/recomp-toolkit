#include <stdbool.h>
#include "os.h"
#include <switch.h>

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>

struct OsThread {
    pthread_t handle;
};

OsThread *os_thread_create(void *(*fn)(void *), void *arg, size_t stack_bytes) {
    OsThread *t = malloc(sizeof *t);
    if (!t)
        return NULL;
    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (rc) {
        free(t);
        errno = rc;
        return NULL;
    }
    // Generated guest C runs on these stacks. Keep the tested 1 MiB default.
    rc = pthread_attr_setstacksize(&attr, stack_bytes ? stack_bytes : 1024 * 1024);
    if (!rc)
        rc = pthread_create(&t->handle, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    if (rc) {
        free(t);
        errno = rc;
        return NULL;
    }
    return t;
}

void os_thread_join(OsThread *t) {
    pthread_join(t->handle, NULL);
    free(t);
}

void os_thread_detach(OsThread *t) {
    pthread_detach(t->handle);
    free(t);
}

void os_thread_exit(void) {
    pthread_exit(NULL);
}

void os_thread_prefer_performance(void) {
}

OsThreadId os_thread_self(void) {
    return (OsThreadId)(uintptr_t)pthread_self();
}

OsThreadId os_thread_id_of(const OsThread *t) {
    return (OsThreadId)(uintptr_t)t->handle;
}

uint32_t os_profile_thread_id(void) {
    u64 id = 0;
    return R_SUCCEEDED(svcGetThreadId(&id, CUR_THREAD_HANDLE)) ? (uint32_t)id : 0;
}

int64_t os_process_id(void) {
    u64 id = 0;
    return R_SUCCEEDED(svcGetProcessId(&id, CUR_PROCESS_HANDLE)) ? (int64_t)id : -1;
}

uint64_t os_monotonic_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

uint64_t os_wall_time_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) || ts.tv_sec < 0)
        return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000) + (uint64_t)ts.tv_nsec / 1000;
}

int os_localtime(int64_t seconds, struct tm *out) {
    time_t t = (time_t)seconds;
    if ((int64_t)t != seconds) {
        errno = EOVERFLOW;
        return -1;
    }
    return localtime_r(&t, out) ? 0 : -1;
}

int os_gmtime(int64_t seconds, struct tm *out) {
    time_t t = (time_t)seconds;
    if ((int64_t)t != seconds) {
        errno = EOVERFLOW;
        return -1;
    }
    return gmtime_r(&t, out) ? 0 : -1;
}

void os_sleep_us(uint64_t us) {
    const uint64_t day = UINT64_C(86400) * 1000000;
    while (us) {
        uint64_t chunk = us > day ? day : us;
        struct timespec ts = {(time_t)(chunk / 1000000), (long)(chunk % 1000000) * 1000};
        while (nanosleep(&ts, &ts)) {
            if (errno != EINTR)
                return;
        }
        us -= chunk;
    }
}

bool os_timer_resolution_begin(uint32_t ms) {
    (void)ms;
    return false;
}

void os_timer_resolution_end(uint32_t ms) {
    (void)ms;
}
