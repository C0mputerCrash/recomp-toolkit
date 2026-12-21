#include "switch_memory.h"

#include <switch.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <malloc.h>
#include <new>
#include <reent.h>
#include <unistd.h>

extern "C" char *fake_heap_end;

namespace {
constexpr std::size_t reserve_bytes = 48 * 1024 * 1024;
std::atomic<void *> reserve{nullptr};
std::atomic<unsigned> release_epoch{0};
std::atomic<bool> pressure{false};

void sync_log() {
    std::fflush(stderr);
    ::fsync(STDERR_FILENO);
}

void out_of_memory() {
    if (switch_memory_release_reserve())
        return;
    static std::atomic<unsigned> reported{0};
    if (reported.fetch_add(1, std::memory_order_relaxed) < 8)
        std::fprintf(stderr, "[memory] host allocation failed: free=%zu KiB\n",
                     switch_memory_free() / 1024);
    throw std::bad_alloc();
}

void terminate() {
    const char *reason = "no active exception";
    char text[160];
    if (const auto active = std::current_exception()) {
        try {
            std::rethrow_exception(active);
        } catch (const std::exception &e) {
            std::snprintf(text, sizeof text, "%s", e.what());
            reason = text;
        } catch (...) {
            reason = "unknown exception";
        }
    }
    std::fprintf(stderr, "[host] fatal: unhandled exception: %s, host heap free=%zu KiB\n", reason,
                 switch_memory_free() / 1024);
    std::abort();
}
} // namespace

// The C library's abort() returns to the homebrew loader, which unmaps the
// program while other threads still run in it. They then fault at unrelated
// addresses. Break on the failing thread, so the crash report names the cause.
extern "C" [[noreturn]] void abort() {
    static std::atomic<bool> aborting{false};
    if (!aborting.exchange(true)) {
        sync_log();
        svcBreak(BreakReason_Panic, 0, 0);
    }
    for (;;)
        svcExitProcess();
}

bool switch_memory_release_reserve() {
    thread_local unsigned seen = 0;
    pressure.store(true, std::memory_order_release);
    if (void *held = reserve.exchange(nullptr, std::memory_order_acq_rel)) {
        std::free(held);
        seen = release_epoch.fetch_add(1, std::memory_order_acq_rel) + 1;
        std::fprintf(stderr, "[memory] host heap exhausted; released the emergency reserve\n");
        return true;
    }
    // Another thread may have released the reserve after this one failed.
    const auto epoch = release_epoch.load(std::memory_order_acquire);
    if (seen == epoch)
        return false;
    seen = epoch;
    return true;
}

bool switch_memory_pressure() {
    return pressure.load(std::memory_order_acquire);
}

void switch_memory_rearm() {
    if (!reserve.load(std::memory_order_acquire)) {
        void *block = std::malloc(reserve_bytes);
        void *expected = nullptr;
        if (!block)
            return;
        if (!reserve.compare_exchange_strong(expected, block, std::memory_order_acq_rel))
            std::free(block);
    }
    pressure.store(false, std::memory_order_release);
}

std::size_t switch_memory_free() {
    const auto info = mallinfo();
    const auto *top = static_cast<const char *>(_sbrk_r(_REENT, 0));
    const auto untouched = top < fake_heap_end ? std::size_t(fake_heap_end - top) : 0;
    return untouched + info.fordblks;
}

void switch_memory_init() {
    switch_memory_rearm();
    std::set_new_handler(out_of_memory);
    std::set_terminate(terminate);
    std::fprintf(stderr, "[memory] host heap free=%zu MiB\n", switch_memory_free() / (1024 * 1024));
}
