// Host teardown must never run concurrently with surviving guest workers.
#pragma once
#include "../platform/os.h"

inline void host_require_quiescent_workers(bool stopped) {
    if (stopped)
        return;
    // Do not run atexit handlers, C++ static destructors, or host report code:
    // a live worker may still be using their state.
    constexpr char message[] = "[host] shutdown: live guest workers; unsafe teardown skipped; "
                               "forced process exit (4), no final summary\n";
    os_write_stderr_raw(message, sizeof(message) - 1);
    os_exit_immediately(4);
}
