#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Reap terminated detached OS threads without waiting for running threads.
// Returns 0 and the number still queued, or -1 on failure. Call periodically
// from the host and require zero pending before destroying its services.
// No new workers may be created/detached during the final shutdown check.
int os_switch_reap_detached(size_t *pending);

// Lets the calling thread, and every thread that is spread later, run on any core
// of the application. With `spare` also on the one the system keeps for itself,
// where system threads still go first. Returns the cores in use, and those the
// kernel allows in `allowed`.
uint32_t os_switch_use_cores(bool spare, uint32_t *allowed);

// Gives the thread that called os_switch_use_cores the first core and the priority
// of the leading threads, which then keep to the second and third core. Otherwise
// it is one of many: libnx starts it as a pthread, at the lowest priority.
// Any thread may switch between the two. Returns whether the main thread has its core.
bool os_switch_reserve_main_core(bool reserve);

typedef enum {
    OS_SWITCH_FRAME_EQUAL,
    OS_SWITCH_FRAME_FIRST,
    OS_SWITCH_FRAME_CORES
} OsSwitchFrameThreads;

// FIRST lets the main thread and those that called os_thread_paces_frame go ahead of
// the other workers, behind the leading threads. The main thread then keeps off the
// spare core and the others off the first, so that they do not wait for each other.
// CORES also keeps the main thread, the first that paces the frame and the two leading
// threads on a core each, because a busy core never hands a waiting thread to one
// that runs a less important thread. It needs all four cores, otherwise it is FIRST.
// Any thread may switch it. Does nothing to a main thread with a core of its own.
void os_switch_place_frame_threads(OsSwitchFrameThreads how);

#ifdef __cplusplus
}
#endif
