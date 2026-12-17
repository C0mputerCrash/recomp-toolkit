#pragma once

#include <stdint.h>

// Switch diagnostics use wall time. Nested scopes on the same thread are
// exclusive, while work on different threads may overlap.
#ifdef __SWITCH__
enum class FrameMetric { Draw, Effect, Present, Audio, Io, Scheduler, Count };
struct FrameMetricScope {
    explicit FrameMetricScope(FrameMetric kind);
    ~FrameMetricScope();
    FrameMetricScope(const FrameMetricScope &) = delete;
    FrameMetricScope &operator=(const FrameMetricScope &) = delete;
    int previous = -1;
    uint64_t started = 0;
    bool active = false;
};
void frame_metrics_enable(unsigned frames);
unsigned frame_metrics_present();
#define FRAME_METRIC_SCOPE(kind) FrameMetricScope frame_metric_scope_##kind(FrameMetric::kind)
#else
#define FRAME_METRIC_SCOPE(kind) ((void)0)
#endif
