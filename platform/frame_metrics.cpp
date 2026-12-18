#include "frame_metrics.h"
#ifdef __SWITCH__
#include "os.h"
#include <atomic>
#include <cstdio>

namespace {
constexpr unsigned count = unsigned(FrameMetric::Count);
std::atomic<bool> enabled{false};
std::atomic<uint64_t> elapsed[count]{};
thread_local int current = -1;
thread_local uint64_t since = 0;
uint64_t last = 0, frames = 0, sum = 0, maximum = 0;
unsigned interval = 120;
} // namespace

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
    fflush(stderr);
    const unsigned reported = unsigned(frames);
    frames = sum = maximum = 0;
    return reported;
}
#endif
