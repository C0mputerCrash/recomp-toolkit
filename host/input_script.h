// Timed, game-independent input subset of the smoke script language.
#pragma once
#include "script.h"
#include <functional>
#include <string>
#include <vector>

class HostInputScript {
  public:
    bool parse(const char *text, std::string &error, bool visual = false);
    void tick(uint32_t ms, uint32_t presents, uint32_t clock_step,
              const std::function<void(const HostScriptStep &)> &deliver, uint64_t wall_ms = 0);
    // Observe the next pending group on a fresh composed ARGB frame. No input
    // is delivered from inside the present callback.
    void observe(const uint32_t *pixels, int width, int height, int pitch);
    bool awaiting_pixels() const {
        return gate_end_ != 0;
    }
    bool failed() const {
        return failed_;
    }
    bool ends_with_visual_gate() const {
        return !steps_.empty() && steps_.back().op == HOST_SCRIPT_PROBE;
    }
    bool completed_visual_gate() const {
        return terminal_gate_matched_ && finished() && !failed_;
    }
    bool finished() const {
        return next_ == steps_.size() && !held_;
    }

  private:
    std::vector<HostScriptStep> steps_;
    size_t next_ = 0;
    bool started_ = false, held_ = false;
    uint32_t start_ = 0, release_ = 0, hold_start_ = 0;
    HostScriptStep held_step_{};
    size_t gate_end_ = 0;
    uint32_t gate_guest_start_ = 0;
    uint64_t gate_wall_start_ = 0;
    uint64_t gate_timeout_ms_ = 300000;
    unsigned matching_frames_ = 0;
    int best_gate_matches_ = -1;
    unsigned gate_diagnostics_ = 0;
    bool failed_ = false;
    bool terminal_gate_matched_ = false;
};

// Called before boot and under the guest scheduler baton, respectively.
bool host_input_script_load(bool visual = false, bool require_terminal_gate = false);
bool host_input_script_completed_visual_gate();
bool host_input_script_awaiting_pixels();
void host_input_script_observe(const uint32_t *pixels, int width, int height, int pitch);
bool host_input_script_failed();
void host_input_script_tick(uint32_t presents);
