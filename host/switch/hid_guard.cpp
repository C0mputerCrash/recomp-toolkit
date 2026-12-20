#include <switch.h>

#include <cstring>

extern "C" void switch_hid_guard_log_unavailable(const char *api);

extern "C" void __real_padUpdate(PadState *pad);
extern "C" size_t __real_hidGetTouchScreenStates(HidTouchScreenState *states, size_t count);
extern "C" size_t __real_hidGetMouseStates(HidMouseState *states, size_t count);

extern "C" void __wrap_padUpdate(PadState *pad) {
    if (hidGetSharedmemAddr() == nullptr) {
        switch_hid_guard_log_unavailable("padUpdate");
        if (pad != nullptr) {
            pad->active_id_mask = 0;
            pad->active_handheld = false;
            pad->style_set = 0;
            pad->attributes = 0;
            pad->buttons_old = pad->buttons_cur;
            pad->buttons_cur = 0;
            std::memset(pad->sticks, 0, sizeof(pad->sticks));
            std::memset(pad->gc_triggers, 0, sizeof(pad->gc_triggers));
        }
        return;
    }

    __real_padUpdate(pad);
}

extern "C" size_t __wrap_hidGetTouchScreenStates(HidTouchScreenState *states, size_t count) {
    if (hidGetSharedmemAddr() == nullptr) {
        switch_hid_guard_log_unavailable("hidGetTouchScreenStates");
        return 0;
    }

    return __real_hidGetTouchScreenStates(states, count);
}

extern "C" size_t __wrap_hidGetMouseStates(HidMouseState *states, size_t count) {
    if (hidGetSharedmemAddr() == nullptr) {
        switch_hid_guard_log_unavailable("hidGetMouseStates");
        return 0;
    }

    return __real_hidGetMouseStates(states, count);
}
