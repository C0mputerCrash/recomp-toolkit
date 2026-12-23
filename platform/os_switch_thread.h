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

#ifdef __cplusplus
}
#endif
