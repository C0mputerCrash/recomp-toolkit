#pragma once

#include <stdint.h>

// Switch diagnostics use wall time. Nested scopes on the same thread are
// exclusive, while work on different threads may overlap.
#ifdef __SWITCH__
#include <atomic>
extern std::atomic<bool> frame_metrics_enabled;
enum class FrameMetric { Draw, Effect, Present, Audio, Io, Scheduler, Count };
struct FrameMetricScope {
    explicit FrameMetricScope(FrameMetric kind) {
        if (frame_metrics_enabled.load(std::memory_order_relaxed)) {
            active = true;
            begin(kind);
        }
    }
    ~FrameMetricScope() {
        if (active)
            end();
    }
    FrameMetricScope(const FrameMetricScope &) = delete;
    FrameMetricScope &operator=(const FrameMetricScope &) = delete;
    int previous = -1;
    uint64_t started = 0;
    bool active = false;
    void begin(FrameMetric kind);
    void end();
};
enum class EffectMetric {
    Begin,
    BeginPass,
    Commit,
    EndPass,
    End,
    SavedBindings,
    Run,
    Dispatch,
    Count
};
struct EffectMetricScope {
    explicit EffectMetricScope(EffectMetric value) : kind(value) {
        if (frame_metrics_enabled.load(std::memory_order_relaxed))
            begin();
    }
    ~EffectMetricScope() {
        if (started)
            end();
    }
    EffectMetricScope(const EffectMetricScope &) = delete;
    EffectMetricScope &operator=(const EffectMetricScope &) = delete;
    EffectMetric kind;
    uint64_t started = 0;
    void begin();
    void end();
};
void frame_metrics_enable(unsigned frames);
unsigned frame_metrics_present();
void frame_timing_enable();
void frame_timing_present();
#define FRAME_METRIC_SCOPE(kind) FrameMetricScope frame_metric_scope_##kind(FrameMetric::kind)
#define EFFECT_METRIC_SCOPE(kind) EffectMetricScope effect_metric_scope_##kind(EffectMetric::kind)
#else
#define FRAME_METRIC_SCOPE(kind) ((void)0)
#define EFFECT_METRIC_SCOPE(kind) ((void)0)
#endif
