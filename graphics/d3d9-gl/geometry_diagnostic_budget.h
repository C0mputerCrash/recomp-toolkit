#pragma once

#include <atomic>
#include <cstdint>

namespace d3d9_gl {

enum class GeometryDiagnosticAction { skip, validate, trace, validation_cap };

// Keep the targeted trace budget independent of early unfiltered validation.
// Selected draws get priority; after the trace cap, ordinary validation can
// still use its own remaining budget without emitting more vertex traces.
class GeometryDiagnosticBudget {
  public:
    GeometryDiagnosticAction reserve(bool validate, bool trace_selected) {
        if (trace_selected && claim(trace_attempts_, 8) < 8)
            return GeometryDiagnosticAction::trace;
        if (!validate)
            return GeometryDiagnosticAction::skip;
        const auto attempt = claim(validation_attempts_, 65);
        if (attempt < 64)
            return GeometryDiagnosticAction::validate;
        if (attempt == 64)
            return GeometryDiagnosticAction::validation_cap;
        return GeometryDiagnosticAction::skip;
    }

  private:
    // Return the previous count, or the limit once exhausted. The extra
    // validation slot reserves the one-time cap warning, not a draw.
    static uint32_t claim(std::atomic<uint32_t> &counter, uint32_t limit) {
        auto attempt = counter.load(std::memory_order_relaxed);
        while (attempt < limit &&
               !counter.compare_exchange_weak(attempt, attempt + 1, std::memory_order_relaxed)) {
        }
        return attempt;
    }

    std::atomic<uint32_t> validation_attempts_{0};
    std::atomic<uint32_t> trace_attempts_{0};
};

} // namespace d3d9_gl
