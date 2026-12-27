#pragma once

// The few libnx declarations the deko3d renderer needs, for a desktop build
// that records its commands without a GPU. See deko_null.cpp.

#include <cstddef>
#include <cstdint>
#include <cstdlib>

using Result = std::uint32_t;
#define R_FAILED(result) ((result) != 0)
#define R_SUCCEEDED(result) ((result) == 0)

struct NWindow {
    std::uint64_t slots_configured = 0;
    bool is_connected = false;
};
inline NWindow *nwindowGetDefault() {
    static NWindow window;
    return &window;
}
inline bool nwindowIsValid(const NWindow *window) {
    return window != nullptr;
}
inline Result nwindowSetDimensions(NWindow *, std::uint32_t, std::uint32_t) {
    return 0;
}
inline void armDCacheClean(void *, std::size_t) {}
inline void armDCacheFlush(void *, std::size_t) {}
inline void *memalign(std::size_t, std::size_t size) {
    return std::malloc(size);
}
