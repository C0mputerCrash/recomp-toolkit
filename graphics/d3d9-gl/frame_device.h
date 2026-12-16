#pragma once

#include "render_target.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace d3d9_gl {

#if defined(_WIN32)
#define D3D9_GL_FRAME_APIENTRY __stdcall
#else
#define D3D9_GL_FRAME_APIENTRY
#endif

struct FrameReadbackApi {
    void(D3D9_GL_FRAME_APIENTRY *bind_framebuffer)(uint32_t, uint32_t) = nullptr;
    void(D3D9_GL_FRAME_APIENTRY *bind_buffer)(uint32_t, uint32_t) = nullptr;
    void(D3D9_GL_FRAME_APIENTRY *read_buffer)(uint32_t) = nullptr;
    void(D3D9_GL_FRAME_APIENTRY *read_pixels)(int32_t, int32_t, int32_t, int32_t, uint32_t,
                                              uint32_t, void *) = nullptr;
    void(D3D9_GL_FRAME_APIENTRY *get_integer_v)(uint32_t, int32_t *) = nullptr;
    void(D3D9_GL_FRAME_APIENTRY *pixel_store_i)(uint32_t, int32_t) = nullptr;
    uint32_t(D3D9_GL_FRAME_APIENTRY *get_error)() = nullptr;
};

using FrameProcResolver = void *(*)(void *context, const char *name);
using FrameContextCurrent = bool (*)(void *context);

enum class FrameDeviceStatus {
    ok,
    invalid_request,
    wrong_context,
    missing_entrypoint,
    target_failed,
    readback_failed,
    out_of_memory,
};

struct FrameDeviceResult {
    FrameDeviceStatus status = FrameDeviceStatus::ok;
    uint32_t gl_error = 0;
};

// First executable D3D9-to-GL device slice: owns the backbuffer FBO, implements
// D3D9 Clear semantics, and returns top-left RGBA8 pixels for the host presenter.
// The caller owns context creation, thread affinity, guest-state capture, and
// unsupported-operation policy. Every GL operation requires the same context
// to be current; no fallback to another renderer is performed here.
class FrameDevice {
  public:
    FrameDevice(FrameProcResolver resolver, FrameContextCurrent current, void *context);
    ~FrameDevice();

    FrameDevice(const FrameDevice &) = delete;
    FrameDevice &operator=(const FrameDevice &) = delete;

    FrameDeviceResult initialize(uint32_t width, uint32_t height, uint32_t color_format,
                                 uint32_t depth_format);
    FrameDeviceResult clear(uint32_t flags, uint32_t argb, float depth, uint32_t stencil,
                            const ClearViewport &viewport, const ClearRect *rects, size_t count);
    // Reads only RT0; preserves read/draw FBO, read selection and pixel-pack state.
    // On failure the output is unchanged.
    FrameDeviceResult readback(std::vector<uint8_t> &rgba);
    // Same contract for another RT0-backed framebuffer of this context.
    FrameDeviceResult readback_framebuffer(uint32_t framebuffer, uint32_t width, uint32_t height,
                                           std::vector<uint8_t> &rgba);
    FrameDeviceResult shutdown();
    void abandon_context() noexcept;

    bool ready() const {
        return target_ && target_->framebuffer() != 0;
    }
    uint32_t width() const {
        return target_ ? target_->width() : 0;
    }
    uint32_t height() const {
        return target_ ? target_->height() : 0;
    }
    RenderTarget *render_target() const {
        return target_.get();
    }

  private:
    bool is_current() const;
    FrameProcResolver resolver_;
    FrameContextCurrent current_;
    void *context_;
    FrameReadbackApi readback_api_{};
    std::unique_ptr<RenderTarget> target_;
};

} // namespace d3d9_gl

#undef D3D9_GL_FRAME_APIENTRY
