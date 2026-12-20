#include "frame_metrics.h"
#ifdef __SWITCH__
#include "os.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>

namespace {
constexpr unsigned count = unsigned(FrameMetric::Count);
std::atomic<bool> enabled{false};
std::atomic<uint64_t> elapsed[count]{};
constexpr unsigned effect_count = unsigned(EffectMetric::Count);
constexpr const char *effect_names[effect_count] = {
    "begin", "begin_pass", "commit", "end_pass", "end", "saved_bindings", "run", "dispatch"};
std::atomic<uint64_t> effect_elapsed[effect_count]{}, effect_calls[effect_count]{};
thread_local int current = -1;
thread_local uint64_t since = 0;
uint64_t last = 0, frames = 0, sum = 0, maximum = 0;
unsigned interval = 120;
std::atomic<bool> timing_enabled{false};
std::array<uint64_t, 120> timing_samples{};
uint64_t timing_last = 0, timing_sum = 0;
unsigned timing_count = 0;
} // namespace

void frame_timing_enable() {
    timing_enabled.store(true, std::memory_order_release);
}

void frame_timing_present() {
    if (!timing_enabled.load(std::memory_order_relaxed))
        return;
    const uint64_t now = os_monotonic_ns();
    if (timing_last) {
        const uint64_t dt = now - timing_last;
        timing_samples[timing_count++] = dt;
        timing_sum += dt;
    }
    timing_last = now;
    if (!timing_count || (timing_count < timing_samples.size() && timing_sum < 10000000000ull))
        return;
    std::sort(timing_samples.begin(), timing_samples.begin() + timing_count);
    const unsigned p50 = (50 * timing_count + 99) / 100 - 1;
    const unsigned p95 = (95 * timing_count + 99) / 100 - 1;
    std::fprintf(
        stderr, "[frame-timing] frames=%u avg_ms=%.3f p50_ms=%.3f p95_ms=%.3f max_ms=%.3f\n",
        timing_count, double(timing_sum) / (1e6 * timing_count), double(timing_samples[p50]) / 1e6,
        double(timing_samples[p95]) / 1e6, double(timing_samples[timing_count - 1]) / 1e6);
    std::fflush(stderr);
    timing_count = 0;
    timing_sum = 0;
}

void frame_metrics_enable(unsigned n) {
    interval = n ? n : 120;
    enabled.store(true, std::memory_order_release);
}
FrameMetricScope::FrameMetricScope(FrameMetric kind) {
    if (!enabled.load(std::memory_order_relaxed))
        return;
    active = true;
    previous = current;
    started = os_monotonic_ns();
    if (previous >= 0)
        elapsed[previous].fetch_add(started - since, std::memory_order_relaxed);
    current = int(kind);
    since = started;
}
FrameMetricScope::~FrameMetricScope() {
    if (!active)
        return;
    const uint64_t now = os_monotonic_ns();
    elapsed[current].fetch_add(now - since, std::memory_order_relaxed);
    current = previous;
    since = now;
}
EffectMetricScope::EffectMetricScope(EffectMetric value) : kind(value) {
    if (enabled.load(std::memory_order_relaxed))
        started = os_monotonic_ns();
}
EffectMetricScope::~EffectMetricScope() {
    if (!started)
        return;
    const auto index = unsigned(kind);
    effect_elapsed[index].fetch_add(os_monotonic_ns() - started, std::memory_order_relaxed);
    effect_calls[index].fetch_add(1, std::memory_order_relaxed);
}
unsigned frame_metrics_present() {
    if (!enabled.load(std::memory_order_relaxed))
        return false;
    const uint64_t now = os_monotonic_ns();
    if (last) {
        const uint64_t dt = now - last;
        sum += dt;
        if (dt > maximum)
            maximum = dt;
        ++frames;
    }
    last = now;
    if (frames < interval && (frames < 2 || sum < 15000000000ull))
        return false;
    double ms[count];
    for (unsigned i = 0; i < count; ++i)
        ms[i] = elapsed[i].exchange(0, std::memory_order_relaxed) / (1e6 * frames);
    fprintf(stderr,
            "[cpu-profile] frames=%llu wall_avg_ms=%.3f wall_max_ms=%.3f "
            "draw_ms=%.3f effect_ms=%.3f present_ms=%.3f audio_ms=%.3f "
            "io_ms=%.3f scheduler_wait_ms=%.3f (thread wall times may overlap)\n",
            (unsigned long long)frames, sum / (1e6 * frames), maximum / 1e6, ms[0], ms[1], ms[2],
            ms[3], ms[4], ms[5]);
    for (unsigned i = 0; i < effect_count; ++i) {
        const auto calls = effect_calls[i].exchange(0, std::memory_order_relaxed);
        const auto ns = effect_elapsed[i].exchange(0, std::memory_order_relaxed);
        if (calls || ns)
            fprintf(stderr, "[effect-profile] %s calls=%llu wall_ms=%.3f ms_per_frame=%.3f\n",
                    effect_names[i], (unsigned long long)calls, ns / 1e6, ns / (1e6 * frames));
    }
    fflush(stderr);
    const unsigned reported = unsigned(frames);
    frames = sum = maximum = 0;
    return reported;
}
#endif
