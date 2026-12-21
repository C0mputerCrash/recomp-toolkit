#include "compositor.h"

// A host without the compositor draws no interface elements over the guest.
void compositor_set_pointer_position(bool, int32_t, int32_t) {}

LayoutSnapshot compositor_layout_snapshot(const CompositorInput *) {
    return {};
}

LayoutSnapshot compositor_resize_layout(const LayoutSnapshot &layout, int, int) {
    return layout;
}
