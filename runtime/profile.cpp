#include "profile.h"
#include "profile_timing.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include "../platform/os.h"
#include "x86.h"

static int init_profile_enabled() {
    const char *value = recomp_env("PROFILE");
    const bool on = value && std::strcmp(value, "1") == 0;
    if (on) {
        std::memset(recomp_slow, 1, recomp_func_count);
        recomp_slow_routes = 1;
    }
    return on ? 1 : 0;
}

extern "C" {
int recomp_profile_enabled = init_profile_enabled();
}
void profile_enable() {
    if (recomp_profile_enabled)
        return;
    std::memset(recomp_slow, 1, recomp_func_count);
    recomp_slow_routes = 1;
    recomp_profile_enabled = 1;
}
// Generated table supplies names; runtime-only tests need no generated table.
static const char *profile_name(uint32_t index);
extern "C" __attribute__((weak)) const char *recomp_profile_name(uint32_t) {
    return nullptr;
}
namespace {
struct ThreadState {
    ProfileSlot slot;
    std::vector<uint32_t> stack;
};
// Intentionally process-lifetime: a sampler snapshot can outlive thread exit.
thread_local ThreadState *local = nullptr;
struct State {
    std::atomic<bool> stop{false};
    std::thread sampler;
    std::mutex mutex;
    std::map<uint32_t, uint64_t> counts;
    std::map<uint32_t, uint64_t> interval_previous;
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> thread_counts;
    std::map<std::pair<uint32_t, uint32_t>, uint64_t> thread_previous;
    unsigned report_frames = 0;
    ProfileTiming timing;
    uint64_t idle = 0;
    uint64_t filtered = 0;
    double guest_ms = 0;
    uint64_t guest_frames = 0;
};
State &state() {
    static State *s = new State;
    return *s;
}
std::chrono::milliseconds sample_period() {
    if (const char *value = recomp_env("PROFILE_PERIOD_MS")) {
        char *end = nullptr;
        unsigned long parsed = std::strtoul(value, &end, 10);
        if (value[0] >= '0' && value[0] <= '9' && end && *end == '\0' && parsed >= 1 &&
            parsed <= 100)
            return std::chrono::milliseconds(parsed);
    }
    return std::chrono::milliseconds(1);
}
std::chrono::seconds report_period() {
    if (const char *value = recomp_env("PROFILE_REPORT_SECONDS")) {
        char *end = nullptr;
        unsigned long parsed = std::strtoul(value, &end, 10);
        if (value[0] >= '0' && value[0] <= '9' && end && *end == '\0' && parsed >= 1 &&
            parsed <= 3600)
            return std::chrono::seconds(parsed);
    }
    return std::chrono::seconds(0);
}
uint32_t profile_guest_tid() {
    static const uint32_t tid = [] {
        if (const char *value = recomp_env("PROFILE_GUEST_TID")) {
            char *end = nullptr;
            unsigned long long parsed = std::strtoull(value, &end, 10);
            if (value[0] >= '0' && value[0] <= '9' && end && *end == '\0' && parsed > 0 &&
                parsed <= UINT32_MAX)
                return static_cast<uint32_t>(parsed);
        }
        return uint32_t(0);
    }();
    return tid;
}
void report_thread_interval(size_t limit) {
    auto &s = state();
    decltype(s.thread_counts) current;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        current = s.thread_counts;
    }
    struct Row {
        uint32_t tid, index;
        uint64_t samples;
    };
    std::vector<Row> rows;
    std::map<uint32_t, uint64_t> totals;
    for (auto [key, count] : current) {
        uint64_t delta = count - s.thread_previous[key];
        if (delta) {
            rows.push_back({key.first, key.second, delta});
            totals[key.first] += delta;
        }
    }
    s.thread_previous.swap(current);
    for (auto [tid, samples] : totals) {
        double ms = samples * sample_period().count();
        fprintf(stderr, "[cpu-profile] tid=%u sampled_wall_ms=%.3f ms_per_frame=%.3f\n", tid, ms,
                s.report_frames ? ms / s.report_frames : 0.0);
    }
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
        return a.samples != b.samples ? a.samples > b.samples
                                      : (a.tid != b.tid ? a.tid < b.tid : a.index < b.index);
    });
    for (size_t i = 0; i < rows.size() && i < limit; ++i) {
        auto r = rows[i];
        const char *name = profile_name(r.index);
        fprintf(stderr, "[cpu-profile] tid=%u function=%s index=%u share=%.2f%% samples=%llu\n",
                r.tid, name ? name : "unknown", r.index, 100.0 * r.samples / totals[r.tid],
                (unsigned long long)r.samples);
    }
}
void report_interval(const std::vector<ProfileSample> &rows, size_t limit) {
    auto &previous = state().interval_previous;
    std::map<uint32_t, uint64_t> current;
    std::vector<ProfileSample> delta;
    uint64_t total = 0;
    for (auto row : rows) {
        current.emplace(row.index, row.samples);
        auto it = previous.find(row.index);
        uint64_t before = it == previous.end() ? 0 : it->second;
        if (row.samples > before) {
            uint64_t count = row.samples - before;
            delta.push_back({row.index, count});
            total += count;
        }
    }
    previous.swap(current);
    std::sort(delta.begin(), delta.end(), [](auto a, auto b) {
        return a.samples != b.samples ? a.samples > b.samples : a.index < b.index;
    });
    fprintf(stderr, "profile interval: attributed=%llu\n", (unsigned long long)total);
    for (size_t i = 0; i < delta.size() && i < limit; ++i) {
        auto row = delta[i];
        const char *name = profile_name(row.index);
        if (name)
            fprintf(stderr, "profile interval: %s %.2f%% %llu\n", name,
                    total ? 100.0 * row.samples / total : 0.0, (unsigned long long)row.samples);
        else
            fprintf(stderr, "profile interval: unresolved index=%u samples=%llu\n", row.index,
                    (unsigned long long)row.samples);
    }
}

void report(bool live) {
    if (live)
        fprintf(stderr, "profile: live cumulative snapshot begin\n");
    auto rows = profile_snapshot();
    uint64_t total = 0;
    for (auto row : rows)
        total += row.samples;
    fprintf(stderr,
            "profile: %lld ms nominal period; baton-holder wall samples; includes shims/host waits "
            "in caller\n",
            static_cast<long long>(sample_period().count()));
    uint64_t idle, filtered;
    {
        std::lock_guard<std::mutex> lock(state().mutex);
        idle = state().idle;
        filtered = state().filtered;
    }
    const uint64_t now_ns = os_monotonic_ns();
    const auto timing = state().timing.snapshot(now_ns, total, idle, filtered);
    fprintf(stderr,
            "profile timing: monotonic_ns=%llu elapsed_ms=%.3f interval_ms=%.3f "
            "samples=%llu attributed=%llu idle=%llu filtered=%llu actual_hz=%.3f\n",
            (unsigned long long)now_ns, timing.elapsed_ns / 1e6, timing.interval_ns / 1e6,
            (unsigned long long)timing.samples, (unsigned long long)timing.attributed,
            (unsigned long long)timing.idle, (unsigned long long)timing.filtered,
            timing.interval_ns ? timing.samples * 1e9 / timing.interval_ns : 0.0);
    if (uint32_t tid = profile_guest_tid())
        fprintf(stderr, "profile: guest_tid=%u filtered=%llu\n", tid, (unsigned long long)filtered);
    fprintf(stderr, "profile: attributed=%llu idle=%llu\n", (unsigned long long)total,
            (unsigned long long)idle);
    size_t limit = 30;
    if (const char *value = recomp_env("PROFILE_TOP")) {
        char *end = nullptr;
        unsigned long parsed = std::strtoul(value, &end, 10);
        if (value[0] >= '0' && value[0] <= '9' && end && *end == '\0' && parsed > 0 &&
            parsed <= 1000000)
            limit = static_cast<size_t>(parsed);
    }
    for (size_t i = 0; i < rows.size() && i < limit; ++i) {
        auto row = rows[i];
        const char *name = profile_name(row.index);
        if (!name) {
            fprintf(stderr, "profile: unresolved index=%u samples=%llu\n", row.index,
                    (unsigned long long)row.samples);
            continue;
        }
        fprintf(stderr, "profile: %s %.2f%% %llu\n", name,
                total ? 100.0 * row.samples / total : 0.0, (unsigned long long)row.samples);
    }
    auto &s = state();
    double guest_ms;
    uint64_t guest_frames;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        guest_ms = s.guest_ms;
        guest_frames = s.guest_frames;
    }
    if (guest_frames)
        fprintf(stderr, "profile: guest_ms_per_frame=%.3f\n", guest_ms / guest_frames);
    else
        fprintf(stderr, "profile: guest_ms_per_frame omitted: no phase stats supplied\n");
    if (live) {
        const char *interval = recomp_env("PROFILE_INTERVAL");
        if (interval && std::strcmp(interval, "1") == 0) {
            report_interval(rows, limit);
            report_thread_interval(limit);
        }
        fprintf(stderr, "profile: live cumulative snapshot end\n");
        fflush(stderr);
    }
}
void report_at_exit() {
    profile_stop();
    report(false);
}
void start() {
    static const bool started = [] {
        state().timing.start(os_monotonic_ns());
        std::atexit(report_at_exit);
        state().sampler = std::thread([] {
            auto &s = state();
            const auto period = sample_period();
            const uint32_t tid = profile_guest_tid();
            auto next = std::chrono::steady_clock::now();
            const auto reporting = report_period();
            auto next_report = next + reporting;
            while (!s.stop.load(std::memory_order_relaxed)) {
                next += period;
                std::this_thread::sleep_until(next);
                if (s.stop.load(std::memory_order_relaxed))
                    break;
                auto *slot = sched_current_holder_slot();
                uint32_t top = slot ? slot->top.load(std::memory_order_relaxed) : PROFILE_IDLE;
                {
                    std::lock_guard<std::mutex> lock(s.mutex);
                    if (tid && slot && slot->guest_tid != tid)
                        ++s.filtered;
                    else if (top == PROFILE_IDLE)
                        ++s.idle;
                    else {
                        ++s.counts[top];
                        ++s.thread_counts[{slot->guest_tid, top}];
                    }
                }
                if (reporting.count() && std::chrono::steady_clock::now() >= next_report) {
                    report(true);
                    next_report = std::chrono::steady_clock::now() + reporting;
                }
                // A stalled sampler must not manufacture catch-up samples.
                auto now = std::chrono::steady_clock::now();
                if (now > next + period)
                    next = now;
            }
        });
        return true;
    }();
    (void)started;
}
} // namespace
void profile_report_now(unsigned frames) {
    if (recomp_profile_enabled) {
        state().report_frames = frames;
        report(true);
    }
}
void profile_note_guest_ms(double milliseconds) {
    if (!recomp_profile_enabled || !std::isfinite(milliseconds) || milliseconds < 0)
        return;
    start();
    auto &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.guest_ms += milliseconds;
    ++s.guest_frames;
}
extern "C" void recomp_profile_push(uint32_t index) {
    if (!recomp_profile_enabled)
        return;
    if (!local) {
        local = new ThreadState;
        sched_register_profile_slot(&local->slot);
        start();
    }
    local->stack.push_back(index);
    local->slot.top.store(index, std::memory_order_relaxed);
}
constexpr uint32_t kModuleTag = 0x80000000u;
constexpr uint32_t kModuleIndexBits = 20;
extern "C" void recomp_profile_push_at(uint32_t addr, uint32_t index) {
    if (!recomp_profile_enabled)
        return;
    const RecompModule *m = recomp_module_containing(addr);
    uint32_t slot = 0;
    for (; m && slot < recomp_module_count() && recomp_module_at(slot) != m; ++slot) {
    }
    if (m && slot < 0x7ffu && index < (1u << kModuleIndexBits))
        index = kModuleTag | (slot << kModuleIndexBits) | index;
    recomp_profile_push(index);
}
static const char *profile_name(uint32_t index) {
    if (index == PROFILE_IDLE || !(index & kModuleTag))
        return recomp_profile_name(index);
    const RecompModule *m = recomp_module_at((index & ~kModuleTag) >> kModuleIndexBits);
    const uint32_t i = index & ((1u << kModuleIndexBits) - 1);
    if (!m || i >= m->func_count)
        return nullptr;
    thread_local char name[96];
    std::snprintf(name, sizeof name, "%s!%s", m->name,
                  m->profile_names && m->profile_names[i] ? m->profile_names[i] : "?");
    return name;
}
extern "C" uint32_t recomp_profile_depth() {
    if (!recomp_profile_enabled)
        return 0;
    return local ? static_cast<uint32_t>(local->stack.size()) : 0;
}
extern "C" void recomp_profile_truncate(uint32_t depth) {
    if (!recomp_profile_enabled || !local)
        return;
    if (depth < local->stack.size())
        local->stack.resize(depth);
    local->slot.top.store(local->stack.empty() ? PROFILE_IDLE : local->stack.back(),
                          std::memory_order_relaxed);
}
extern "C" void recomp_profile_pop() {
    uint32_t depth = recomp_profile_depth();
    if (depth)
        recomp_profile_truncate(depth - 1);
}
void profile_stop() {
    auto &s = state();
    s.stop.store(true, std::memory_order_relaxed);
    if (s.sampler.joinable())
        s.sampler.join();
}
std::vector<ProfileSample> profile_snapshot() {
    auto &s = state();
    std::vector<ProfileSample> rows;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        rows.reserve(s.counts.size());
        for (auto [index, samples] : s.counts)
            rows.push_back({index, samples});
    }
    std::sort(rows.begin(), rows.end(), [](auto a, auto b) {
        return a.samples != b.samples ? a.samples > b.samples : a.index < b.index;
    });
    return rows;
}
