#pragma once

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
    void(D3D9_GL_RT_APIENTRY *clear_color)(float, float, float, float) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear_depth)(double) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear_stencil)(RtInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *color_mask)(RtBoolean, RtBoolean, RtBoolean, RtBoolean) = nullptr;
    void(D3D9_GL_RT_APIENTRY *depth_mask)(RtBoolean) = nullptr;
    void(D3D9_GL_RT_APIENTRY *stencil_mask_separate)(RtEnum, RtUInt) = nullptr;
    void(D3D9_GL_RT_APIENTRY *clear)(RtBitfield) = nullptr;
    void(D3D9_GL_RT_APIENTRY *blit_framebuffer)(RtInt, RtInt, RtInt, RtInt, RtInt, RtInt, RtInt,
                                                RtInt, RtBitfield, RtEnum) = nullptr;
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
};

// Owns one single-sample D3D9-compatible color target and optional depth target.
// The caller must keep the GL context current for every method, including destruction.
class RenderTarget {
  public:
    explicit RenderTarget(RenderTargetApi api) : api_(api) {}
    ~RenderTarget();

    RenderTarget(const RenderTarget &) = delete;
    RenderTarget &operator=(const RenderTarget &) = delete;

    RenderTargetStatus create(uint32_t width, uint32_t height, uint32_t color_format,
                              uint32_t depth_format);
    RenderTargetStatus bind();
    RenderTargetStatus clear(uint32_t flags, uint32_t argb, float depth, uint32_t stencil,
                             uint8_t color_write_mask, bool depth_write,
                             uint32_t stencil_write_mask);
    RenderTargetStatus blit_to_default(uint32_t width, uint32_t height);
    void release();

    RtUInt framebuffer() const {
        return framebuffer_;
    }
    RtUInt color_texture() const {
        return color_texture_;
    }
    RtUInt depth_renderbuffer() const {
        return depth_renderbuffer_;
    }
    uint32_t width() const {
        return width_;
    }
    uint32_t height() const {
        return height_;
    }
    uint32_t color_format() const {
        return color_format_;
    }
    uint32_t depth_format() const {
        return depth_format_;
    }

  private:
    RenderTargetApi api_;
    RtUInt framebuffer_ = 0;
    RtUInt color_texture_ = 0;
    RtUInt depth_renderbuffer_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t color_format_ = 0;
    uint32_t depth_format_ = 0;

    bool complete_api() const;
    void destroy_objects(RtUInt framebuffer, RtUInt texture, RtUInt renderbuffer) const;
};

} // namespace d3d9_gl

#undef D3D9_GL_RT_APIENTRY
