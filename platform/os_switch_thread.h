#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Reap terminated detached OS threads without waiting for running threads.
// Returns 0 and the number still queued, or -1 on failure. Call periodically
// from the host and require zero pending before destroying its services.
// No new workers may be created/detached during the final shutdown check.
int os_switch_reap_detached(size_t *pending);

#ifdef __cplusplus
}
#endif
