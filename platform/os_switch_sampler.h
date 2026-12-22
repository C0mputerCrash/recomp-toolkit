#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Samples the native call stacks of all threads made by os_thread_create and
// writes them to `path` for tools/switch_samples.py. Unlike the guest profiler
// it changes no dispatch route.
bool os_switch_sampler_start(const char *path, uint32_t period_ms);
void os_switch_sampler_stop(void);

void os_switch_sampler_enter(void);
void os_switch_sampler_leave(void);

#ifdef __cplusplus
}
#endif
