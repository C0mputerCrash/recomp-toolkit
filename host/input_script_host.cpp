#include "input_script.h"
#include "../dx/host_api.h"
#include "input.h"
#include "input_gate.h"
#include "boot.h"
#include "../runtime/win32.h"
#include "../platform/os.h"
#include <cstdio>
#include <fstream>
#include <iterator>

namespace {
HostInputScript script;
bool enabled = false;
int32_t x = 0, y = 0;
void deliver(const HostScriptStep &step) {
    printf("[input-script] op=%d at=%u x=%d y=%d down=%d key=%s\n", step.op, step.at_ms, step.x,
           step.y, step.down, step.name);
    switch (step.op) {
    case HOST_SCRIPT_MOVE:
    case HOST_SCRIPT_MOVEBY: {
        int32_t dx =
            step.op == HOST_SCRIPT_MOVEBY ? step.x : (int32_t)((uint32_t)step.x - (uint32_t)x);
        int32_t dy =
            step.op == HOST_SCRIPT_MOVEBY ? step.y : (int32_t)((uint32_t)step.y - (uint32_t)y);
        x = step.op == HOST_SCRIPT_MOVEBY ? (int32_t)((uint32_t)x + dx) : step.x;
        y = step.op == HOST_SCRIPT_MOVEBY ? (int32_t)((uint32_t)y + dy) : step.y;
        if (!host_gate_motion(x, y, dx, dy)) {
            host_input_motion(x, y, dx, dy);
            if (!dinput_host_mouse_exclusive())
                host_post_client_mouse_message(host_main_window(), 0x200, 0, (int16_t)x,
                                               (int16_t)y);
        }
        break;
    }
    case HOST_SCRIPT_CLICK:
    case HOST_SCRIPT_GUESTCLICK:
        // Ordinary click supplies relative motion as a physical mouse does;
        // guestclick uses the existing absolute guest-coordinate injection.
        if (step.down && step.op == HOST_SCRIPT_CLICK &&
            !host_gate_motion(step.x, step.y, (int32_t)((uint32_t)step.x - (uint32_t)x),
                              (int32_t)((uint32_t)step.y - (uint32_t)y)))
            host_input_motion(step.x, step.y, (int32_t)((uint32_t)step.x - (uint32_t)x),
                              (int32_t)((uint32_t)step.y - (uint32_t)y));
        x = step.x;
        y = step.y;
        host_gate_inject_guest_click(x, y, step.button, step.down != 0);
        break;
    case HOST_SCRIPT_BUTTON:
        host_gate_inject_guest_click(x, y, step.button, step.down != 0);
        break;
    case HOST_SCRIPT_KEY:
        host_key_event(host_key_mapping_for_dik(step.dik).mac, step.down != 0, 0);
        break;
    case HOST_SCRIPT_QUIT:
        host_input_release_all();
        boot_request_close("input script quit");
        break;
    }
    fflush(stdout);
}
} // namespace

bool host_input_script_load(bool visual, bool require_terminal_gate) {
    const char *path = recomp_env("INPUT_SCRIPT");
    if (!path || !*path) {
        if (require_terminal_gate)
            fprintf(stderr, "input-script: completion cap requires a visual input script\n");
        return !require_terminal_gate;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        fprintf(stderr, "input-script: cannot open %s\n", path);
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string error;
    if (!script.parse(text.c_str(), error, visual)) {
        fprintf(stderr, "input-script: %s: %s\n", path, error.c_str());
        return false;
    }
    if (require_terminal_gate && !script.ends_with_visual_gate()) {
        fprintf(stderr, "input-script: completion cap requires a terminal visual gate\n");
        return false;
    }
    enabled = true;
    printf("[input-script] loaded %s\n", path);
    return true;
}

bool host_input_script_awaiting_pixels() {
    return enabled && !boot_close_requested() && script.awaiting_pixels();
}

void host_input_script_observe(const uint32_t *pixels, int width, int height, int pitch) {
    if (host_input_script_awaiting_pixels())
        script.observe(pixels, width, height, pitch);
}

bool host_input_script_completed_visual_gate() {
    return enabled && script.completed_visual_gate();
}

bool host_input_script_failed() {
    return enabled && script.failed();
}

void host_input_script_tick(uint32_t presents) {
    if (!enabled || boot_close_requested())
        return;
    const bool waiting = script.awaiting_pixels();
    script.tick(boot_guest_millis(), presents, host_pinned_clock_step(), deliver,
                os_monotonic_ns() / 1000000);
    if (script.failed()) {
        fprintf(stderr, "[input-script] visual gate timed out; no subsequent input delivered\n");
        host_input_release_all();
        boot_request_close("input script visual gate timeout");
    } else if (waiting != script.awaiting_pixels()) {
        printf("[input-script] visual gate %s at frame=%u elapsed_ms=%.3f\n",
               waiting ? "matched" : "armed", presents, boot_elapsed() * 1000.0);
        fflush(stdout);
    }
}
