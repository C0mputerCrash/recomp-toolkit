#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#if defined(_WIN32)
#define D3D9_GL_RT_APIENTRY __stdcall
#else
#define D3D9_GL_RT_APIENTRY
#endif

namespace d3d9_gl {

using RtEnum = uint32_t;
using RtUInt = uint32_t;
using RtInt = int32_t;
using RtSize = int32_t;
using RtBitfield = uint32_t;
using RtBoolean = uint8_t;

struct RenderTargetApi {
    void(D3D9_GL_RT_APIENTRY *gen_textures)(RtSize, RtUInt *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *delete_textures)(RtSize, const RtUInt *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *bind_texture)(RtEnum, RtUInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *tex_image_2d)(RtEnum, RtInt, RtInt, RtSize, RtSize, RtInt, RtEnum,
                                            RtEnum, const void *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *tex_parameter_i)(RtEnum, RtEnum, RtInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *gen_framebuffers)(RtSize, RtUInt *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *delete_framebuffers)(RtSize, const RtUInt *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *bind_framebuffer)(RtEnum, RtUInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *framebuffer_texture_2d)(RtEnum, RtEnum, RtEnum, RtUInt,
                                                      RtInt) = nullptr;
    RtEnum(D3D9_GL_RT_APIENTRY *check_framebuffer_status)(RtEnum) = nullptr;
    void(D3D9_GL_RT_APIENTRY *gen_renderbuffers)(RtSize, RtUInt *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *delete_renderbuffers)(RtSize, const RtUInt *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *bind_renderbuffer)(RtEnum, RtUInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *renderbuffer_storage)(RtEnum, RtEnum, RtSize, RtSize) = nullptr;
    void(D3D9_GL_RT_APIENTRY *framebuffer_renderbuffer)(RtEnum, RtEnum, RtEnum, RtUInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *draw_buffers)(RtSize, const RtEnum *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *viewport)(RtInt, RtInt, RtSize, RtSize) = nullptr;
    void(D3D9_GL_RT_APIENTRY *depth_range)(double, double) = nullptr;
    void(D3D9_GL_RT_APIENTRY *scissor)(RtInt, RtInt, RtSize, RtSize) = nullptr;
    void(D3D9_GL_RT_APIENTRY *enable)(RtEnum) = nullptr;
    void(D3D9_GL_RT_APIENTRY *disable)(RtEnum) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear_color)(float, float, float, float) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear_depth)(double) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear_stencil)(RtInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *color_mask)(RtBoolean, RtBoolean, RtBoolean, RtBoolean) = nullptr;
    void(D3D9_GL_RT_APIENTRY *depth_mask)(RtBoolean) = nullptr;
    void(D3D9_GL_RT_APIENTRY *stencil_mask_separate)(RtEnum, RtUInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear)(RtBitfield) = nullptr;
    void(D3D9_GL_RT_APIENTRY *blit_framebuffer)(RtInt, RtInt, RtInt, RtInt, RtInt, RtInt, RtInt,
                                                RtInt, RtBitfield, RtEnum) = nullptr;
    void(D3D9_GL_RT_APIENTRY *get_boolean_v)(RtEnum, RtBoolean *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *get_boolean_i_v)(RtEnum, RtUInt, RtBoolean *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *get_integer_v)(RtEnum, RtInt *) = nullptr;
    RtBoolean(D3D9_GL_RT_APIENTRY *is_enabled)(RtEnum) = nullptr;
    void(D3D9_GL_RT_APIENTRY *color_mask_i)(RtUInt, RtBoolean, RtBoolean, RtBoolean,
                                            RtBoolean) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear_buffer_fv)(RtEnum, RtInt, const float *) = nullptr;
    void(D3D9_GL_RT_APIENTRY *read_buffer)(RtEnum) = nullptr;
    RtEnum(D3D9_GL_RT_APIENTRY *get_error)() = nullptr;
    void(D3D9_GL_RT_APIENTRY *framebuffer_parameter_i)(RtEnum, RtEnum, RtInt) = nullptr;
};

using RenderTargetProcResolver = void *(*)(void *context, const char *name);

bool load_render_target_api(RenderTargetProcResolver resolver, void *context, RenderTargetApi &api,
                            std::string &error);

enum class RenderTargetStatus {
    ok,
    invalid_request,
    unsupported_color_format,
    unsupported_depth_format,
    missing_entrypoint,
    object_creation_failed,
    incomplete_framebuffer,
    driver_error,
};

struct ClearViewport {
    uint32_t x, y, width, height;
};

struct ClearRect {
    int32_t left, top, right, bottom;
};

// Owns one single-sample primary color target and optional depth target;
// additional color targets are borrowed, not owned.
// The caller must keep the GL context current for every method, including destruction.
class RenderTarget {
  public:
    explicit RenderTarget(RenderTargetApi api) : api_(api) {}
    ~RenderTarget();

    RenderTarget(const RenderTarget &) = delete;
    RenderTarget &operator=(const RenderTarget &) = delete;

    RenderTargetStatus create(uint32_t width, uint32_t height, uint32_t color_format,
                              uint32_t depth_format);
    RenderTargetStatus create_view(uint32_t width, uint32_t height, uint32_t color_format,
                                   uint32_t depth_format, RtUInt color_texture,
                                   RtEnum color_texture_target, uint32_t color_level,
                                   RtUInt depth_attachment, bool depth_texture = false);
    RenderTargetStatus bind();
    RenderTargetStatus attach_color(uint32_t index, RtUInt texture, uint32_t width, uint32_t height,
                                    uint32_t color_format);
    RenderTargetStatus set_viewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                                    float min_z, float max_z);
    RenderTargetStatus set_scissor(uint32_t left, uint32_t top, uint32_t right, uint32_t bottom,
                                   bool enabled);
    // Low-level masked clear for GL fixtures, not the D3D9 Clear contract.
    RenderTargetStatus clear(uint32_t flags, uint32_t argb, float depth, uint32_t stencil,
                             uint8_t color_write_mask, bool depth_write,
                             uint32_t stencil_write_mask);
    // D3D9 Clear: intersect guest top-left rectangles with viewport/target;
    // clear all active color attachments, ignore draw-time write masks and
    // scissor, restoring them afterward. count == 0 clears the viewport.
    // Leaves this FBO bound.
    RenderTargetStatus clear_d3d9(uint32_t flags, uint32_t argb, float depth, uint32_t stencil,
                                  const ClearViewport &viewport, const ClearRect *rects,
                                  size_t count);
    // ColorFill addresses a single surface, independent of the current
    // viewport and draw state. Reject MRT views to avoid filling siblings.
    RenderTargetStatus color_fill(uint32_t argb, const ClearRect *rect);
    RenderTargetStatus blit_to(RenderTarget &destination, const ClearRect *source_rect,
                               const ClearRect *destination_rect, bool linear_filter);
    RenderTargetStatus blit_to_default(uint32_t width, uint32_t height);
    void release();
    // Drop host-side names only after the owning GL context has irreversibly
    // disappeared. No GL entry point is called.
    void abandon_context() noexcept;
    // Only after permanent context loss; no GL calls.
    void forget_context_objects() noexcept;

    RtUInt framebuffer() const {
        return framebuffer_;
    }
    RtUInt color_texture(uint32_t index = 0) const {
        return index < color_textures_.size() ? color_textures_[index] : 0;
    }
    uint32_t color_attachment_count() const {
        return color_attachment_count_;
    }
    RtUInt depth_renderbuffer() const {
        return depth_renderbuffer_;
    }
    RtUInt depth_texture() const {
        return depth_texture_;
    }
    uint32_t width() const {
        return width_;
    }
    uint32_t height() const {
        return height_;
    }
    uint32_t color_format(uint32_t index = 0) const {
        return index < color_formats_.size() ? color_formats_[index] : 0;
    }
    uint32_t depth_format() const {
        return depth_format_;
    }

  private:
    RenderTargetApi api_;
    RtUInt framebuffer_ = 0;
    RtUInt owned_color_texture_ = 0;
    std::array<RtUInt, 8> color_textures_{};
    std::array<uint32_t, 8> color_formats_{};
    uint32_t color_attachment_count_ = 0;
    RtUInt depth_renderbuffer_ = 0;
    RtUInt depth_texture_ = 0;
    RtUInt owned_depth_renderbuffer_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t depth_format_ = 0;

    bool complete_api() const;
    void destroy_objects(RtUInt framebuffer, RtUInt texture, RtUInt renderbuffer) const;
};

} // namespace d3d9_gl

#undef D3D9_GL_RT_APIENTRY
