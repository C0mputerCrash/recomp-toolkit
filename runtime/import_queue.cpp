#include "import_queue.h"

#include "imports.h"
#include "kernel32_internal.h"
#include "memory.h"
#include "platform/os.h"
#include "win32.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kRingBytes = 2u << 20;
constexpr uint32_t kHeaderBytes = 16;
constexpr uint32_t kGraphicsOnly = 1;
constexpr uint32_t kFrameEnd = 2;
constexpr uint32_t kFlags = kGraphicsOnly | kFrameEnd;
// Showing every call to the other side moves a cache line between two cores each time.
constexpr uint32_t kBatchBytes = 1024;
// While the queue keeps up, only this much of the ring is used and stays in the cache.
constexpr uint32_t kNearBytes = 128u << 10;
constexpr uint32_t kLookBytes = 16u << 10;   // how often the main thread looks where it is
constexpr size_t kHostStackBytes = 8u << 20; // a draw may compile a shader

struct Header {
    uint32_t bytes; // whole record; the rest of the ring when target is null. Low bits: kFlags
    uint32_t eax;
    const ImportQueueTarget *target;
};
static_assert(sizeof(Header) <= kHeaderBytes);

struct alignas(64) Position {
    std::atomic<uint64_t> at{0};
};

Position g_head, g_tail;
bool g_stopped = false; // main thread: started already or not wanted
alignas(64) std::atomic<bool> g_worker_sleeps{false};
std::atomic<uint64_t> g_wanted{0};
std::atomic<uint32_t> g_foreign{0};
std::mutex g_mutex;
std::condition_variable g_work, g_progress;

uint32_t g_ring = 0;
uint8_t *g_ring_host = nullptr;
// Main thread only, apart from what the queue's thread reads for every call.
struct alignas(64) Writer {
    uint64_t end = 0;   // behind the last queued call
    uint64_t shown = 0; // how far the queue knows about them
    uint64_t tail_seen = 0, frame_end = 0, look_at = 0;
} g_writer;
thread_local bool t_worker = false;

const ImportPlanner *(*g_find)(const char *, const char *) = nullptr;
void (*g_flush)() = nullptr;

struct alignas(64) Report {
    uint64_t queued = 0, bytes = 0, drain_ns = 0, full_ns = 0, frame_ns = 0, lock_ns = 0;
    std::map<std::string, uint64_t> drains;
} g_report;
std::atomic<uint64_t> g_idle_ns{0}, g_failed{0}, g_sleeps{0};

inline void relax() {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

inline uint32_t round_up(uint32_t value) {
    return (value + 15u) & ~15u;
}

template <class Done> bool spin(Done done) {
    for (unsigned round = 0; round < 400; ++round) {
        if (done())
            return true;
        for (unsigned n = 0; n < 16; ++n)
            relax();
    }
    return done();
}

uint64_t wait_for_tail(uint64_t target) {
    const auto done = [&] { return g_tail.at.load(std::memory_order_acquire) >= target; };
    if (done())
        return 0;
    const uint64_t start = os_monotonic_ns();
    SchedHostWait release(true);
    if (!spin(done)) {
        std::unique_lock<std::mutex> lock(g_mutex);
        while (!sched_exit_begun()) {
            const uint64_t wanted = g_wanted.load();
            if (!wanted || target < wanted)
                g_wanted.store(target);
            if (g_tail.at.load() >= target)
                break;
            g_progress.wait_for(lock, std::chrono::milliseconds(4));
        }
    }
    return os_monotonic_ns() - start;
}

void finish(uint64_t tail) {
    g_tail.at.store(tail);
    const uint64_t wanted = g_wanted.load();
    if (wanted && tail >= wanted) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_wanted.store(0);
        g_progress.notify_all();
    }
}

void wait_for_work(uint64_t tail) {
    const auto ready = [&] { return g_head.at.load(std::memory_order_acquire) != tail; };
    const uint64_t start = os_monotonic_ns();
    // Most gaps are shorter than giving the baton away and taking it back.
    const auto shared = [&] {
        sched_share_baton();
        return ready();
    };
    if (!spin(shared)) {
        sched_import_leave();
        g_sleeps.fetch_add(1, std::memory_order_relaxed);
        std::unique_lock<std::mutex> lock(g_mutex);
        for (;;) {
            g_worker_sleeps.store(true); // import_queue_publish() clears it with every wake-up
            if (g_head.at.load() != tail || sched_exit_begun())
                break;
            g_work.wait_for(lock, std::chrono::milliseconds(4));
        }
        g_worker_sleeps.store(false);
    }
    g_idle_ns.fetch_add(os_monotonic_ns() - start, std::memory_order_relaxed);
}

void note_failure(const Header &header, uint32_t eax) {
    static unsigned told = 0;
    g_failed.fetch_add(1, std::memory_order_relaxed);
    if (told < 16) {
        ++told;
        LOGW("import queue: %s returned %08x, the caller saw %08x", header.target->what, eax,
             header.eax);
    }
}

// Room for one record; returns its offset in the ring and moves `head` to it.
uint32_t reserve(uint32_t bytes, uint64_t &head) {
    head = g_writer.end;
    const uint32_t offset = uint32_t(head % kRingBytes);
    const uint32_t rest = kRingBytes - offset;
    bool again = false;
    if (head >= g_writer.look_at) {
        g_writer.look_at = head + kLookBytes;
        g_writer.tail_seen = g_tail.at.load(std::memory_order_acquire);
        again = offset >= kNearBytes && head - g_writer.tail_seen <= kNearBytes / 2;
    }
    const uint32_t skip = again || bytes + kHeaderBytes > rest ? rest : 0;
    if (head + skip + bytes - g_writer.tail_seen > kRingBytes) {
        g_writer.tail_seen = g_tail.at.load(std::memory_order_acquire);
        if (head + skip + bytes - g_writer.tail_seen > kRingBytes) {
            import_queue_publish();
            const uint64_t target = head + skip + bytes - kRingBytes + kRingBytes / 8;
            g_report.full_ns += wait_for_tail(std::min(target, head));
            g_writer.tail_seen = g_tail.at.load(std::memory_order_acquire);
        }
    }
    if (!skip)
        return offset;
    const Header filler{skip, 0, nullptr};
    std::memcpy(g_ring_host + offset, &filler, sizeof filler);
    head += skip;
    return 0;
}

void add(uint64_t head, uint32_t bytes) {
    g_writer.end = head;
    if (head - g_writer.shown >= kBatchBytes)
        import_queue_publish();
    ++g_report.queued;
    g_report.bytes += bytes;
}

void run_queue(X86 *c) {
    t_worker = true;
    os_thread_spread(0);
    const char *lead = recomp_env("RENDER_THREAD_PRIORITY");
    if (!lead || std::strcmp(lead, "0") != 0)
        os_thread_lead();
    const uint32_t esp = c->r[R_ESP];
    uint64_t tail = g_tail.at.load(), head = tail, told = tail;
    bool held = false;
    const auto release = [&] {
        if (held)
            sched_render_release();
        held = false;
    };
    while (!sched_exit_begun()) {
        if (head == tail) {
            head = g_head.at.load(std::memory_order_acquire);
            if (head == tail) {
                release();
                wait_for_work(tail);
                continue;
            }
        }
        const uint32_t offset = uint32_t(tail % kRingBytes);
        Header header;
        std::memcpy(&header, g_ring_host + offset, sizeof header);
        if (told != tail && (header.bytes & kFlags) != kGraphicsOnly) {
            finish(tail); // this one may take long
            told = tail;
        }
        if (header.target) {
            if (header.bytes & kGraphicsOnly) {
                if (sched_render_wanted())
                    release();
                if (!held)
                    sched_render_hold();
                held = true;
            } else {
                release();
                sched_share_baton();
                sched_attach();
                sched_render_enter();
            }
            c->r[R_ESP] = g_ring + offset + kHeaderBytes;
            c->eip = 0;
            header.target->fn(c);
            if (c->r[R_EAX] != header.eax)
                note_failure(header, c->r[R_EAX]);
        }
        tail += header.bytes & ~kFlags;
        if (tail == head || tail - told >= kBatchBytes) {
            finish(tail);
            told = tail;
        }
    }
    release();
    g_import_queue_active.store(false);
    c->r[R_ESP] = esp;
    set_eax(c, 0);
}

const ImportShim kShims[] = {{"recomp.dll", "RunImportQueue", 1, run_queue}};

} // namespace

std::atomic<bool> g_import_queue_active{false};

void import_queue_publish() {
    if (g_writer.shown == g_writer.end)
        return;
    g_writer.shown = g_writer.end;
    g_head.at.store(g_writer.end);
    // Waking takes longer than the next few batches, and the woken thread needs the mutex.
    if (g_worker_sleeps.load() && g_worker_sleeps.exchange(false)) {
        g_mutex.lock();
        g_mutex.unlock();
        g_work.notify_one();
    }
}

void import_queue_set_planners(const ImportPlanner *(*find)(const char *, const char *)) {
    g_find = find;
}

const ImportPlanner *import_queue_planner(const char *dll, const char *name) {
    static const ImportPlanner none;
    return g_find ? g_find(dll, name) : &none;
}

bool import_queue_enabled() {
    static const bool enabled = [] {
        const char *value = recomp_env("RENDER_THREAD");
        return value && std::strcmp(value, "1") == 0;
    }();
    return enabled && g_sched_parallel && g_find;
}

bool import_queue_on_worker() {
    return t_worker;
}

void import_queue_start(X86 *c) {
    if (g_stopped)
        return;
    g_stopped = true;
    imports_register(kShims, 1);
    const uint32_t start = imports_resolve(kShims[0].dll, kShims[0].name);
    g_ring = start ? heap_alloc(kRingBytes + 16, false, 16) : 0;
    if (!g_ring) {
        LOGW("import queue: no memory for the ring");
        return;
    }
    g_ring = round_up(g_ring);
    g_ring_host = static_cast<uint8_t *>(static_cast<void *>(gm_ptr(g_ring)));
    if (!kernel32_create_guest_thread(c, start, 0, 0, 0, kHostStackBytes)) {
        LOGW("import queue: no thread");
        return;
    }
    sched_main_always_detaches();
    g_import_queue_active.store(true);
    LOGW("import queue: graphics calls run on their own thread");
}

void import_queue_stop() {
    if (g_import_queue_active.exchange(false))
        LOGW("import queue: stopped");
    g_stopped = true;
}

void import_queue_push(X86 *c, const ImportQueueTarget *target, uint32_t argc, uint32_t pop,
                       const ImportPlan &plan) {
    const uint32_t frame = round_up(4 + argc * 4);
    uint32_t bytes = kHeaderBytes + frame;
    for (uint32_t n = 0; n < plan.copies; ++n)
        bytes += round_up(plan.copy[n].bytes);

    if (plan.frame_end) {
        import_queue_publish();
        g_report.frame_ns += wait_for_tail(g_writer.frame_end);
    }
    uint64_t head = 0;
    const uint32_t offset = reserve(bytes, head);

    const uint32_t flags =
        (plan.graphics_only ? kGraphicsOnly : 0) | (plan.frame_end ? kFrameEnd : 0);
    const Header header{bytes | flags, plan.eax, target};
    uint8_t *record = g_ring_host + offset;
    std::memcpy(record, &header, sizeof header);
    const uint32_t esp = c->r[R_ESP];
    uint8_t *stack = record + kHeaderBytes;
    const uint8_t *arguments = gm_ptr(esp);
    for (uint32_t n = 0; n < frame; n += 16) // whole blocks; the stack goes on behind them
        std::memcpy(stack + n, arguments + n, 16);
    std::memset(stack, 0, 4);
    uint32_t at = kHeaderBytes + frame;
    for (uint32_t n = 0; n < plan.copies; ++n) {
        const ImportPlan::Copy &copy = plan.copy[n];
        const uint32_t source = rd32(esp + 4 + 4 * copy.arg);
        std::memcpy(record + at, gm_ptr(source), copy.bytes);
        const uint32_t moved = g_ring + offset + at;
        std::memcpy(stack + 4 + 4 * copy.arg, &moved, 4);
        at += round_up(copy.bytes);
    }

    head += bytes;
    add(head, bytes);
    if (plan.frame_end) {
        g_writer.frame_end = head;
        import_queue_publish();
    }
    if (plan.position)
        *plan.position = head;

    const uint32_t ret_addr = rd32(esp);
    set_eax(c, plan.eax);
    c->r[R_ESP] = esp + pop;
    c->eip = ret_addr;
}

void import_queue_push_own(const ImportQueueTarget *target, const uint32_t *args, uint32_t argc) {
    const uint32_t bytes = kHeaderBytes + round_up(4 + argc * 4);
    uint64_t head = 0;
    uint8_t *record = g_ring_host + reserve(bytes, head);
    const Header header{bytes | kGraphicsOnly, 0, target};
    std::memcpy(record, &header, sizeof header);
    std::memset(record + kHeaderBytes, 0, 4);
    std::memcpy(record + kHeaderBytes + 4, args, argc * 4);
    add(head + bytes, bytes);
}

void import_queue_set_flush(void (*flush)()) {
    g_flush = flush;
}

void import_queue_wait(uint64_t position) {
    if (sched_current_is_main())
        import_queue_publish();
    g_report.lock_ns += wait_for_tail(position);
}

uint64_t import_queue_end() {
    return g_writer.end;
}

bool import_queue_passed(uint64_t position) {
    return g_tail.at.load(std::memory_order_acquire) >= position;
}

void import_queue_drain(const char *what) {
    if (!import_queue_active() || t_worker || sched_exit_begun())
        return;
    if (sched_current_is_main()) {
        if (g_flush)
            g_flush();
        import_queue_publish();
    }
    const uint64_t waited = wait_for_tail(g_head.at.load());
    if (sched_current_is_main()) {
        g_report.drain_ns += waited;
        ++g_report.drains[what];
    }
}

uint32_t import_queue_foreign_calls() {
    return g_foreign.load(std::memory_order_relaxed);
}

void import_queue_note_foreign() {
    g_foreign.fetch_add(1, std::memory_order_relaxed);
}

void import_queue_report(uint64_t frames) {
    if (!import_queue_active() || !frames)
        return;
    const double n = double(frames), ms = 1e6 * n;
    fprintf(stderr,
            "[render-thread] queued=%.1f kb=%.1f drain_ms=%.3f full_ms=%.3f lock_ms=%.3f "
            "frame_wait_ms=%.3f "
            "worker_idle_ms=%.3f sleeps=%.1f failed=%.1f foreign=%u\n",
            g_report.queued / n, g_report.bytes / 1024.0 / n, g_report.drain_ns / ms,
            g_report.full_ns / ms, g_report.lock_ns / ms, g_report.frame_ns / ms,
            g_idle_ns.exchange(0) / ms, g_sleeps.exchange(0) / n, g_failed.exchange(0) / n,
            g_foreign.load());
    std::vector<std::pair<uint64_t, std::string>> order;
    for (const auto &entry : g_report.drains)
        order.emplace_back(entry.second, entry.first);
    std::sort(order.rbegin(), order.rend());
    for (size_t i = 0; i < order.size() && i < 8; ++i)
        fprintf(stderr, "[render-thread] now=%.2f %s\n", order[i].first / n,
                order[i].second.c_str());
    g_report = {};
}
