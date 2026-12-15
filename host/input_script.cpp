#include "input_script.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

bool HostInputScript::parse(const char *text, std::string &error, bool visual) {
    *this = HostInputScript{};
    error.clear();
    steps_.resize(4096);
    char diagnostic[256];
    int count =
        host_script_parse(text, steps_.data(), (int)steps_.size(), diagnostic, sizeof diagnostic);
    if (count < 0) {
        error = diagnostic;
        steps_.clear();
        return false;
    }
    steps_.resize(count);
    for (const auto &step : steps_) {
        switch (step.op) {
        case HOST_SCRIPT_MOVE:
        case HOST_SCRIPT_MOVEBY:
        case HOST_SCRIPT_CLICK:
        case HOST_SCRIPT_GUESTCLICK:
        case HOST_SCRIPT_BUTTON:
        case HOST_SCRIPT_KEY:
        case HOST_SCRIPT_QUIT:
            break;
        case HOST_SCRIPT_PROBE:
            if (visual && step.tol <= 64)
                break;
            [[fallthrough]];
        default:
            error = "unsupported input script operation at step " +
                    std::to_string(&step - steps_.data() + 1);
            steps_.clear();
            return false;
        }
    }
    // Adjacent probes at the same script time form one AND gate. Require
    // three distinct pixels, so a single incidental match cannot click.
    for (size_t i = 0; i < steps_.size();) {
        if (steps_[i].op != HOST_SCRIPT_PROBE) {
            ++i;
            continue;
        }
        size_t end = i;
        std::set<std::pair<int32_t, int32_t>> coords;
        while (end < steps_.size() && steps_[end].op == HOST_SCRIPT_PROBE &&
               steps_[end].at_ms == steps_[i].at_ms) {
            coords.emplace(steps_[end].x, steps_[end].y);
            ++end;
        }
        if (coords.size() < 3) {
            error = "visual input gate needs at least three distinct pixels";
            steps_.clear();
            return false;
        }
        i = end;
    }
    return true;
}

void HostInputScript::observe(const uint32_t *pixels, int width, int height, int pitch) {
    if (!awaiting_pixels())
        return;
    if (!pixels || width <= 0 || height <= 0 || pitch < 0 ||
        uint64_t(pitch) < uint64_t(width) * 4) {
        // An invalid intervening observation cannot confirm a gate.
        matching_frames_ = 0;
        return;
    }
    int matched = 0;
    const HostScriptStep *first_miss = nullptr;
    uint32_t first_pixel = 0;
    bool first_outside = false;
    const auto *bytes = reinterpret_cast<const uint8_t *>(pixels);
    for (size_t i = next_; i < gate_end_; ++i) {
        const auto &p = steps_[i];
        const bool outside = p.x < 0 || p.y < 0 || p.x >= width || p.y >= height;
        uint32_t pixel = 0;
        if (!outside)
            std::memcpy(&pixel, bytes + size_t(p.y) * pitch + size_t(p.x) * 4, 4);
        if (!outside && std::abs(int((pixel >> 16) & 255) - p.r) <= p.tol &&
            std::abs(int((pixel >> 8) & 255) - p.g) <= p.tol &&
            std::abs(int(pixel & 255) - p.b) <= p.tol) {
            ++matched;
        } else if (!first_miss) {
            first_miss = &p;
            first_pixel = pixel;
            first_outside = outside;
        }
    }
    // A cap can end the run before the gate's own timeout. Emit bounded
    // near-match evidence as it improves, not only on timeout. Never loosen
    // the AND gate or its two-consecutive-frame requirement.
    if (matched > best_gate_matches_) {
        best_gate_matches_ = matched;
        if (first_miss && gate_diagnostics_ < 8) {
            ++gate_diagnostics_;
            const auto &p = *first_miss;
            fprintf(stderr,
                    "[input-gate] best step=%zu matched=%d/%zu first_miss=%d,%d "
                    "expected=%d,%d,%d tol=%d actual=%u,%u,%u outside=%d size=%dx%d\n",
                    next_ + 1, matched, gate_end_ - next_, p.x, p.y, p.r, p.g, p.b, p.tol,
                    (first_pixel >> 16) & 255, (first_pixel >> 8) & 255, first_pixel & 255,
                    int(first_outside), width, height);
            fflush(stderr);
        }
    }
    matching_frames_ = first_miss ? 0 : (matching_frames_ < 2 ? matching_frames_ + 1 : 2);
}

// A held click blocks later steps. Its time is removed from the script clock,
// preserving the waits after it even if several steps were overdue at a tick.
// Release needs completed presents, so a clock stall breaker cannot swallow it.
void HostInputScript::tick(uint32_t ms, uint32_t presents, uint32_t clock_step,
                           const std::function<void(const HostScriptStep &)> &deliver,
                           uint64_t wall_ms) {
    if (!started_) {
        started_ = true;
        start_ = ms;
    }
    if (failed_)
        return;
    if (gate_end_) {
        // Wall-clock timeout is independent of pinned/stalled guest time.
        if (wall_ms - gate_wall_start_ >= gate_timeout_ms_) {
            failed_ = true;
            gate_end_ = 0;
            next_ = steps_.size();
            return;
        }
        if (matching_frames_ < 2)
            return;
        start_ += ms - gate_guest_start_;
        next_ = gate_end_;
        terminal_gate_matched_ = next_ == steps_.size();
        gate_end_ = 0;
        matching_frames_ = 0;
        return;
    }
    if (held_) {
        if ((int32_t)(presents - release_) < 0)
            return;
        held_ = false;
        held_step_.down = 0;
        deliver(held_step_);
        start_ += ms - hold_start_;
        return;
    }
    if (next_ >= steps_.size() || ms - start_ < steps_[next_].at_ms)
        return;
    if (steps_[next_].op == HOST_SCRIPT_PROBE) {
        gate_end_ = next_;
        while (gate_end_ < steps_.size() && steps_[gate_end_].op == HOST_SCRIPT_PROBE &&
               steps_[gate_end_].at_ms == steps_[next_].at_ms)
            ++gate_end_;
        gate_guest_start_ = ms;
        gate_wall_start_ = wall_ms;
        gate_timeout_ms_ = steps_[next_].timeout_ms ? steps_[next_].timeout_ms : 300000;
        matching_frames_ = 0;
        best_gate_matches_ = -1;
        gate_diagnostics_ = 0;
        return;
    }
    auto step = steps_[next_++];
    if (step.op == HOST_SCRIPT_CLICK || step.op == HOST_SCRIPT_GUESTCLICK) {
        step.down = 1;
        held_step_ = step;
        held_ = true;
        hold_start_ = ms;
        release_ = presents +
                   host_script_input_hold_frames(step.press_ms ? step.press_ms : 120, clock_step);
    }
    deliver(step);
    if (step.op == HOST_SCRIPT_QUIT)
        next_ = steps_.size();
}
