#include <stdbool.h>
#include "os.h"
#include "os_switch_sampler.h"
#include "os_switch_thread.h"
#include <switch.h>

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

struct OsThread {
    pthread_t handle;
    atomic_uint kernel_handle;
    void *(*fn)(void *);
    void *arg;
    struct OsThread *next;
};

// libnx 4.12.0's newlib.c does not implement __syscall_thread_detach.
// Keep the pthread joinable and transfer ownership to this queue instead.
// The actual thread signal (after TLS cleanup), not a user completion flag,
// is the condition for joining and freeing its stack.
static Mutex detached_mutex;
static OsThread *detached_head;

static void forget_frame_thread(void);

static void *thread_entry(void *arg) {
    OsThread *t = arg;
    atomic_store_explicit(&t->kernel_handle, threadGetCurHandle(), memory_order_release);
    os_switch_sampler_enter();
    void *result = t->fn(t->arg);
    forget_frame_thread();
    os_switch_sampler_leave();
    return result;
}

int os_switch_reap_detached(size_t *pending) {
    if (!pending) {
        errno = EINVAL;
        return -1;
    }
    int error = 0;
    *pending = 0;
    mutexLock(&detached_mutex);
    OsThread **link = &detached_head;
    while (*link) {
        OsThread *t = *link;
        Handle handle = atomic_load_explicit(&t->kernel_handle, memory_order_acquire);
        if (handle != INVALID_HANDLE) {
            s32 index = -1;
            Result rc = svcWaitSynchronization(&index, &handle, 1, 0);
            if (R_SUCCEEDED(rc)) {
                int joined = pthread_join(t->handle, NULL);
                if (!joined) {
                    *link = t->next;
                    free(t);
                    continue;
                }
                if (!error)
                    error = joined;
            } else if (R_VALUE(rc) != KERNELRESULT(TimedOut)) {
                if (!error)
                    error = EIO;
            }
        }
        ++*pending;
        link = &t->next;
    }
    mutexUnlock(&detached_mutex);
    if (error) {
        errno = error;
        return -1;
    }
    return 0;
}

OsThread *os_thread_create(void *(*fn)(void *), void *arg, size_t stack_bytes) {
    size_t pending;
    if (os_switch_reap_detached(&pending))
        return NULL;
    OsThread *t = malloc(sizeof *t);
    if (!t)
        return NULL;
    atomic_init(&t->kernel_handle, INVALID_HANDLE);
    t->fn = fn;
    t->arg = arg;
    t->next = NULL;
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
        rc = pthread_create(&t->handle, &attr, thread_entry, t);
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
    mutexLock(&detached_mutex);
    t->next = detached_head;
    detached_head = t;
    mutexUnlock(&detached_mutex);
    size_t pending;
    // Opportunistic nonblocking cleanup; a running thread remains queued.
    // The host's explicit reap call reports failures and outstanding work.
    (void)os_switch_reap_detached(&pending);
}

void os_thread_exit(void) {
    forget_frame_thread();
    os_switch_sampler_leave();
    pthread_exit(NULL);
}

void os_thread_prefer_performance(void) {}

enum {
    lead_priority = 0x2c,
    frame_priority = 0x3a,
    worker_priority = 0x3b,
    main_core = 0,
    pace_core = 2,
    spare_core = 3,
    lead_cores = 0x6,
    all_cores = 0xf
};

static uint32_t used_cores = 0x7;
static Handle main_thread = INVALID_HANDLE;
static struct {
    Handle thread;
    int core;
} leads[4];
static unsigned lead_count;
static bool main_reserved;
static Mutex cores_mutex;
static atomic_bool main_has_core;
static Handle frame_threads[2] = {INVALID_HANDLE, INVALID_HANDLE};
static bool frame_first;
static bool frame_cores;
static atomic_bool frame_threads_first;
static _Thread_local bool is_main;
static _Thread_local bool paces_frame;
static _Thread_local int first_core = 1;

bool os_thread_has_core(void) {
    return (is_main && atomic_load_explicit(&main_has_core, memory_order_relaxed)) ||
           ((is_main || paces_frame) &&
            atomic_load_explicit(&frame_threads_first, memory_order_relaxed));
}

void os_thread_yield(void) {
    // Yielding passes over the threads of lower priority.
    svcSleepThread(os_thread_has_core() ? 20000 : YieldType_WithCoreMigration);
}

uint32_t os_switch_use_cores(bool spare, uint32_t *allowed) {
    u64 mask = 0;
    if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)))
        mask = 0x7;
    *allowed = (uint32_t)mask;
    const uint32_t cores = (uint32_t)mask & (spare ? 0xf : 0x7);
    if (cores & 1u && R_SUCCEEDED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, 0, cores)))
        used_cores = cores;
    main_thread = threadGetCurHandle();
    is_main = true;
    return used_cores;
}

static void move_thread(Handle thread, int core, uint32_t cores) {
    // The kernel leaves a thread where it is as long as that core stays allowed.
    svcSetThreadCoreMask(thread, core, 1u << core);
    if (cores != 1u << core)
        svcSetThreadCoreMask(thread, core, cores);
}

static void place_lead(unsigned index) {
    const int core = leads[index].core;
    if (frame_cores && !main_reserved)
        move_thread(leads[index].thread, core == pace_core ? spare_core : core,
                    1u << (core == pace_core ? spare_core : core));
    else
        move_thread(leads[index].thread, core, main_reserved ? lead_cores : used_cores);
}

static void place_frame_thread(unsigned index) {
    const Handle thread = frame_threads[index];
    const uint32_t cores = used_cores & ~(1u << main_core);
    svcSetThreadPriority(thread, frame_first ? frame_priority : worker_priority);
    if (frame_cores && !main_reserved && !index)
        move_thread(thread, pace_core, 1u << pace_core);
    else
        move_thread(thread, cores & 1u << spare_core ? spare_core : pace_core,
                    frame_first ? cores : used_cores);
}

static void place_main_thread(void) {
    if (main_thread == INVALID_HANDLE || main_reserved)
        return;
    svcSetThreadPriority(main_thread, frame_first ? frame_priority : worker_priority);
    move_thread(main_thread, main_core,
                frame_cores   ? 1u << main_core
                : frame_first ? used_cores & ~(1u << spare_core)
                              : used_cores);
}

static void place_all(void) {
    place_main_thread();
    for (unsigned n = 0; n < lead_count; ++n)
        place_lead(n);
    for (unsigned n = 0; n < sizeof frame_threads / sizeof *frame_threads; ++n)
        if (frame_threads[n] != INVALID_HANDLE)
            place_frame_thread(n);
}

void os_switch_place_frame_threads(OsSwitchFrameThreads how) {
    mutexLock(&cores_mutex);
    const bool first = how != OS_SWITCH_FRAME_EQUAL;
    const bool cores = how == OS_SWITCH_FRAME_CORES && used_cores == all_cores;
    if ((first != frame_first || cores != frame_cores) && used_cores & 1u << pace_core) {
        frame_first = first;
        frame_cores = cores;
        atomic_store_explicit(&frame_threads_first, first, memory_order_relaxed);
        place_all();
    }
    mutexUnlock(&cores_mutex);
}

void os_thread_paces_frame(void) {
    if (is_main || paces_frame)
        return;
    mutexLock(&cores_mutex);
    for (unsigned n = 0; n < sizeof frame_threads / sizeof *frame_threads && !paces_frame; ++n)
        if (frame_threads[n] == INVALID_HANDLE) {
            frame_threads[n] = threadGetCurHandle();
            paces_frame = true;
            if (frame_first)
                place_frame_thread(n);
        }
    mutexUnlock(&cores_mutex);
}

// The kernel may give the handle to another thread.
static void forget_frame_thread(void) {
    if (!paces_frame)
        return;
    mutexLock(&cores_mutex);
    for (unsigned n = 0; n < sizeof frame_threads / sizeof *frame_threads; ++n)
        if (frame_threads[n] == threadGetCurHandle())
            frame_threads[n] = INVALID_HANDLE;
    paces_frame = false;
    mutexUnlock(&cores_mutex);
}

bool os_switch_reserve_main_core(bool reserve) {
    mutexLock(&cores_mutex);
    if (main_thread != INVALID_HANDLE && (used_cores & lead_cores) == lead_cores &&
        reserve != main_reserved) {
        const Result rc =
            svcSetThreadPriority(main_thread, reserve ? lead_priority : worker_priority);
        if (R_SUCCEEDED(rc)) {
            main_reserved = reserve;
            svcSetThreadCoreMask(main_thread, main_core, reserve ? 1u << main_core : used_cores);
            place_all();
            atomic_store_explicit(&main_has_core, reserve, memory_order_relaxed);
        }
    }
    const bool reserved = main_reserved;
    mutexUnlock(&cores_mutex);
    return reserved;
}

void os_thread_spread(unsigned index) {
    // Core 0 is the main thread's first choice.
    first_core = 1 + (int)(index & 1u);
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, first_core, used_cores);
}

void os_thread_lead(void) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, lead_priority);
    mutexLock(&cores_mutex);
    if (lead_count < sizeof leads / sizeof *leads) {
        leads[lead_count].thread = threadGetCurHandle();
        leads[lead_count].core = first_core;
        place_lead(lead_count++);
    }
    mutexUnlock(&cores_mutex);
}

uint32_t os_thread_cpu_token(void) {
    return threadGetCurHandle();
}

uint64_t os_thread_cpu_ns(uint32_t token) {
    u64 ticks = 0;
    if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, token, TickCountInfo_Total)) &&
        R_FAILED(
            svcGetInfo(&ticks, InfoType_ThreadTickCountDeprecated, token, TickCountInfo_Total)))
        return 0;
    return armTicksToNs(ticks);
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
