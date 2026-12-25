// Runs selected import calls of the main thread later, on a guest thread of
// their own. RECOMP_RENDER_THREAD=1 turns it on; it needs the parallel
// scheduler. The graphics layer decides which calls may wait.
#pragma once
#include <atomic>
#include <cstdint>

struct X86;

enum class ImportRun : uint8_t {
    now,    // drain the queue, then run on the caller
    beside, // run on the caller once ImportPlan::after has run
    later,  // queue it and answer with ImportPlan::eax
    done,   // the planner answered; nothing runs
};

struct ImportPlan {
    struct Copy {
        uint32_t arg, bytes;
    };
    Copy copy[2]; // guest memory behind pointer arguments, copied with the call
    uint32_t copies = 0;
    uint32_t eax = 0;
    bool frame_end = false;
    bool graphics_only = false; // needs nothing the baton protects
    uint64_t after = 0;
    uint64_t *position = nullptr; // receives the place of a queued call

    void take(uint32_t arg, uint32_t bytes) {
        copy[copies++] = {arg, bytes};
    }
};

struct ImportPlanner {
    static ImportRun later(X86 *, ImportPlan &) {
        return ImportRun::later;
    }

    ImportRun (*plan)(X86 *c, ImportPlan &plan) = nullptr; // null: always now
    void (*ran)(const uint32_t *args, uint32_t eax) = nullptr;
    bool starts_queue = false;
    bool graphics_only = false;
};

constexpr uint32_t IMPORT_PLAN_ARGS = 8;

// `find` never returns null; it is asked once per import.
void import_queue_set_planners(const ImportPlanner *(*find)(const char *dll, const char *name));
const ImportPlanner *import_queue_planner(const char *dll, const char *name);

bool import_queue_enabled();
extern std::atomic<bool> g_import_queue_active;
inline bool import_queue_active() {
    return g_import_queue_active.load(std::memory_order_relaxed);
}
bool import_queue_on_worker();
void import_queue_start(X86 *c);
void import_queue_stop(); // for good; the queue has to be drained
// Both the target and its name must stay valid until the worker has finished.
struct ImportQueueTarget {
    void (*fn)(X86 *);
    const char *what;
};
void import_queue_push(X86 *c, const ImportQueueTarget *target, uint32_t argc, uint32_t pop,
                       const ImportPlan &plan);
// Queues a graphics-only call of the graphics layer's own with the given stack arguments.
void import_queue_push_own(const ImportQueueTarget *target, const uint32_t *args, uint32_t argc);
// Main thread only: shows the queue the calls it does not know about yet. They are shown in
// batches, so this has to happen before anything another thread could react to.
void import_queue_publish();
// `flush` runs on the main thread before it waits for the whole queue.
void import_queue_set_flush(void (*flush)());
// Returns once every call queued so far has run. `what` is counted for the report.
void import_queue_drain(const char *what);
void import_queue_wait(uint64_t position);
uint64_t import_queue_end(); // the place behind the last queued call
bool import_queue_passed(uint64_t position);
// Counts graphics calls made by other guest threads.
uint32_t import_queue_foreign_calls();
void import_queue_note_foreign();
void import_queue_report(uint64_t frames);
