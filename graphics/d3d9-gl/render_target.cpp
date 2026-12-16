#include "render_target.h"
#include "color_target_format.h"

#include <algorithm>
#include <cmath>

namespace d3d9_gl {
namespace {

constexpr RtEnum gl_texture_2d = 0x0de1;
constexpr RtEnum gl_cube_face_first = 0x8515;
constexpr RtEnum gl_cube_face_last = 0x851a;
constexpr RtEnum gl_texture_min_filter = 0x2801;
constexpr RtEnum gl_texture_mag_filter = 0x2800;
constexpr RtEnum gl_texture_wrap_s = 0x2802;
constexpr RtEnum gl_texture_wrap_t = 0x2803;
constexpr RtInt gl_nearest = 0x2600;
constexpr RtInt gl_clamp_to_edge = 0x812f;
constexpr RtInt gl_rgba8 = 0x8058;
constexpr RtInt gl_rgb565 = 0x8d62;
constexpr RtEnum gl_rgba = 0x1908;
constexpr RtEnum gl_rgb = 0x1907;
constexpr RtEnum gl_unsigned_byte = 0x1401;
constexpr RtEnum gl_unsigned_short_5_6_5 = 0x8363;
constexpr RtEnum gl_framebuffer = 0x8d40;
constexpr RtEnum gl_read_framebuffer = 0x8ca8;
constexpr RtEnum gl_draw_framebuffer = 0x8ca9;
constexpr RtEnum gl_renderbuffer = 0x8d41;
constexpr RtEnum gl_color_attachment0 = 0x8ce0;
constexpr RtEnum gl_none = 0;
constexpr RtEnum gl_depth_attachment = 0x8d00;
constexpr RtEnum gl_stencil_attachment = 0x8d20;
constexpr RtEnum gl_depth_stencil_attachment = 0x821a;
constexpr RtEnum gl_depth_component16 = 0x81a5;
constexpr RtEnum gl_depth_component24 = 0x81a6;
constexpr RtEnum gl_depth_component32 = 0x81a7;
constexpr RtEnum gl_depth24_stencil8 = 0x88f0;
constexpr RtEnum gl_framebuffer_complete = 0x8cd5;
constexpr RtEnum gl_front = 0x0404;
constexpr RtEnum gl_back = 0x0405;
constexpr RtEnum gl_nearest_filter = 0x2600;
constexpr RtBitfield gl_color_buffer_bit = 0x00004000;
constexpr RtBitfield gl_depth_buffer_bit = 0x00000100;
constexpr RtBitfield gl_stencil_buffer_bit = 0x00000400;
constexpr RtEnum gl_nearest_blit = 0x2600;
constexpr RtEnum gl_linear_blit = 0x2601;
constexpr RtEnum gl_scissor_test = 0x0c11;
constexpr RtEnum gl_color = 0x1800;
constexpr RtEnum gl_read_buffer = 0x0c02;
constexpr RtEnum gl_scissor_box = 0x0c10;
constexpr RtEnum gl_color_writemask = 0x0c23;
constexpr RtEnum gl_depth_writemask = 0x0b72;
constexpr RtEnum gl_stencil_writemask = 0x0b98;
constexpr RtEnum gl_stencil_back_writemask = 0x8ca5;

bool clip_clear_rect(const ClearViewport &viewport, uint32_t width, uint32_t height,
                     const ClearRect *rect, ClearRect &out) {
    // Widen before addition: guest coordinates may exceed INT32_MAX.
    int64_t left = viewport.x, top = viewport.y;
    int64_t right = std::min(int64_t(width), left + viewport.width);
    int64_t bottom = std::min(int64_t(height), top + viewport.height);
    if (rect) {
        left = std::max(left, int64_t(rect->left));
        top = std::max(top, int64_t(rect->top));
        right = std::min(right, int64_t(rect->right));
        bottom = std::min(bottom, int64_t(rect->bottom));
    }
    if (right <= left || bottom <= top)
        return false;
    out = {int32_t(left), int32_t(top), int32_t(right), int32_t(bottom)};
    return true;
}

bool depth_internal_format(uint32_t format, RtEnum &internal, bool &stencil) {
    stencil = false;
    switch (format) {
    case 0: // No depth surface.
        internal = 0;
        return true;
    case 71: // D3DFMT_D32
        internal = gl_depth_component32;
        return true;
    case 75: // D3DFMT_D24S8
        internal = gl_depth24_stencil8;
        stencil = true;
        return true;
    case 77: // D3DFMT_D24X8
        internal = gl_depth_component24;
        return true;
    case 80: // D3DFMT_D16
        internal = gl_depth_component16;
        return true;
    default:
        return false;
    }
}

} // namespace

bool load_render_target_api(RenderTargetProcResolver resolver, void *context, RenderTargetApi &api,
                            std::string &error) {
    if (!resolver) {
        error = "OpenGL render-target resolver is null";
        return false;
    }
#define D3D9_GL_LOAD(field, symbol)                                                                \
    api.field = reinterpret_cast<decltype(api.field)>(resolver(context, "gl" symbol));             \
    if (!api.field) {                                                                              \
        error = std::string("missing OpenGL entry point gl") + symbol;                             \
        return false;                                                                              \
    }
    D3D9_GL_LOAD(gen_textures, "GenTextures")
    D3D9_GL_LOAD(delete_textures, "DeleteTextures")
    D3D9_GL_LOAD(bind_texture, "BindTexture")
    D3D9_GL_LOAD(tex_image_2d, "TexImage2D")
    D3D9_GL_LOAD(tex_parameter_i, "TexParameteri")
    D3D9_GL_LOAD(gen_framebuffers, "GenFramebuffers")
    D3D9_GL_LOAD(delete_framebuffers, "DeleteFramebuffers")
    D3D9_GL_LOAD(bind_framebuffer, "BindFramebuffer")
    D3D9_GL_LOAD(framebuffer_texture_2d, "FramebufferTexture2D")
    D3D9_GL_LOAD(check_framebuffer_status, "CheckFramebufferStatus")
    D3D9_GL_LOAD(gen_renderbuffers, "GenRenderbuffers")
    D3D9_GL_LOAD(delete_renderbuffers, "DeleteRenderbuffers")
    D3D9_GL_LOAD(bind_renderbuffer, "BindRenderbuffer")
    D3D9_GL_LOAD(renderbuffer_storage, "RenderbufferStorage")
    D3D9_GL_LOAD(framebuffer_renderbuffer, "FramebufferRenderbuffer")
    D3D9_GL_LOAD(draw_buffers, "DrawBuffers")
    D3D9_GL_LOAD(viewport, "Viewport")
    D3D9_GL_LOAD(depth_range, "DepthRange")
    D3D9_GL_LOAD(scissor, "Scissor")
    D3D9_GL_LOAD(enable, "Enable")
    D3D9_GL_LOAD(disable, "Disable")
    D3D9_GL_LOAD(clear_color, "ClearColor")
    D3D9_GL_LOAD(clear_depth, "ClearDepth")
    D3D9_GL_LOAD(clear_stencil, "ClearStencil")
    D3D9_GL_LOAD(color_mask, "ColorMask")
    D3D9_GL_LOAD(depth_mask, "DepthMask")
    D3D9_GL_LOAD(stencil_mask_separate, "StencilMaskSeparate")
    D3D9_GL_LOAD(clear, "Clear")
    D3D9_GL_LOAD(blit_framebuffer, "BlitFramebuffer")
    D3D9_GL_LOAD(get_boolean_v, "GetBooleanv")
    D3D9_GL_LOAD(get_boolean_i_v, "GetBooleani_v")
    D3D9_GL_LOAD(get_integer_v, "GetIntegerv")
    D3D9_GL_LOAD(is_enabled, "IsEnabled")
    D3D9_GL_LOAD(color_mask_i, "ColorMaski")
    D3D9_GL_LOAD(clear_buffer_fv, "ClearBufferfv")
    D3D9_GL_LOAD(read_buffer, "ReadBuffer")
    D3D9_GL_LOAD(get_error, "GetError")
    api.framebuffer_parameter_i = reinterpret_cast<decltype(api.framebuffer_parameter_i)>(
        resolver(context, "glFramebufferParameteri"));
#undef D3D9_GL_LOAD
    error.clear();
    return true;
}

RenderTarget::~RenderTarget() {
    release();
}

bool RenderTarget::complete_api() const {
    return api_.gen_textures && api_.delete_textures && api_.bind_texture && api_.tex_image_2d &&
           api_.tex_parameter_i && api_.gen_framebuffers && api_.delete_framebuffers &&
           api_.bind_framebuffer && api_.framebuffer_texture_2d && api_.check_framebuffer_status &&
           api_.gen_renderbuffers && api_.delete_renderbuffers && api_.bind_renderbuffer &&
           api_.renderbuffer_storage && api_.framebuffer_renderbuffer && api_.clear_color &&
           api_.draw_buffers && api_.viewport && api_.depth_range && api_.scissor && api_.enable &&
           api_.disable && api_.clear_depth && api_.clear_stencil && api_.color_mask &&
           api_.depth_mask && api_.stencil_mask_separate && api_.clear && api_.blit_framebuffer;
}

void RenderTarget::destroy_objects(RtUInt framebuffer, RtUInt texture, RtUInt renderbuffer) const {
    if (renderbuffer)
        api_.delete_renderbuffers(1, &renderbuffer);
    if (texture)
        api_.delete_textures(1, &texture);
    if (framebuffer)
        api_.delete_framebuffers(1, &framebuffer);
}

RenderTargetStatus RenderTarget::create(uint32_t width, uint32_t height, uint32_t color_format,
                                        uint32_t depth_format) {
    if (!width || !height || width > 0x7fffffffu || height > 0x7fffffffu)
        return RenderTargetStatus::invalid_request;
    if (color_format != 21 && color_format != 22 && color_format != 23)
        return RenderTargetStatus::unsupported_color_format;
    RtEnum depth_internal = 0;
    bool has_stencil = false;
    if (!depth_internal_format(depth_format, depth_internal, has_stencil))
        return RenderTargetStatus::unsupported_depth_format;
    if (!complete_api())
        return RenderTargetStatus::missing_entrypoint;

    RtUInt framebuffer = 0;
    RtUInt texture = 0;
    RtUInt renderbuffer = 0;
    api_.gen_framebuffers(1, &framebuffer);
    api_.gen_textures(1, &texture);
    if (depth_format)
        api_.gen_renderbuffers(1, &renderbuffer);
    if (!framebuffer || !texture || (depth_format && !renderbuffer)) {
        destroy_objects(framebuffer, texture, renderbuffer);
        return RenderTargetStatus::object_creation_failed;
    }

    api_.bind_texture(gl_texture_2d, texture);
    api_.tex_parameter_i(gl_texture_2d, gl_texture_min_filter, gl_nearest_filter);
    api_.tex_parameter_i(gl_texture_2d, gl_texture_mag_filter, gl_nearest);
    api_.tex_parameter_i(gl_texture_2d, gl_texture_wrap_s, gl_clamp_to_edge);
    api_.tex_parameter_i(gl_texture_2d, gl_texture_wrap_t, gl_clamp_to_edge);
    const RtInt internal_format = color_format == 23 ? gl_rgb565 : gl_rgba8;
    const RtEnum external_format = color_format == 23 ? gl_rgb : gl_rgba;
    const RtEnum pixel_type = color_format == 23 ? gl_unsigned_short_5_6_5 : gl_unsigned_byte;
    api_.tex_image_2d(gl_texture_2d, 0, internal_format, static_cast<RtSize>(width),
                      static_cast<RtSize>(height), 0, external_format, pixel_type, nullptr);
    api_.bind_framebuffer(gl_framebuffer, framebuffer);
    api_.framebuffer_texture_2d(gl_framebuffer, gl_color_attachment0, gl_texture_2d, texture, 0);
    const RtEnum draw_buffer = gl_color_attachment0;
    api_.draw_buffers(1, &draw_buffer);

    if (depth_format) {
        api_.bind_renderbuffer(gl_renderbuffer, renderbuffer);
        api_.renderbuffer_storage(gl_renderbuffer, depth_internal, static_cast<RtSize>(width),
                                  static_cast<RtSize>(height));
        const RtEnum attachment = has_stencil ? gl_depth_stencil_attachment : gl_depth_attachment;
        api_.framebuffer_renderbuffer(gl_framebuffer, attachment, gl_renderbuffer, renderbuffer);
    }
    const bool complete = api_.check_framebuffer_status(gl_framebuffer) == gl_framebuffer_complete;
    api_.bind_framebuffer(gl_framebuffer, 0);
    api_.bind_texture(gl_texture_2d, 0);
    api_.bind_renderbuffer(gl_renderbuffer, 0);
    if (!complete) {
        destroy_objects(framebuffer, texture, renderbuffer);
        return RenderTargetStatus::incomplete_framebuffer;
    }

    release();
    framebuffer_ = framebuffer;
    owned_color_texture_ = texture;
    color_textures_[0] = texture;
    color_attachment_count_ = 1;
    depth_renderbuffer_ = renderbuffer;
    owned_depth_renderbuffer_ = renderbuffer;
    width_ = width;
    height_ = height;
    color_formats_[0] = color_format;
    depth_format_ = depth_format;
    return RenderTargetStatus::ok;
}

RenderTargetStatus RenderTarget::create_view(uint32_t width, uint32_t height, uint32_t color_format,
                                             uint32_t depth_format, RtUInt color_texture,
                                             RtEnum color_texture_target, uint32_t color_level,
                                             RtUInt depth_attachment, bool depth_texture) {
    const bool null_color = color_format == null_render_target_format;
    if (!width || !height || width > 0x7fffffffu || height > 0x7fffffffu ||
        (null_color ? color_texture != 0 : (!color_texture || !color_target_format(color_format))) ||
        (color_texture_target != gl_texture_2d &&
         (color_texture_target < gl_cube_face_first || color_texture_target > gl_cube_face_last)) ||
        color_level > 31)
        return RenderTargetStatus::invalid_request;
    RtEnum depth_internal = 0;
    bool has_stencil = false;
    if (!depth_internal_format(depth_format, depth_internal, has_stencil))
        return RenderTargetStatus::unsupported_depth_format;
    if (depth_format && !depth_attachment)
        return RenderTargetStatus::invalid_request;
    if (!complete_api() ||
        (null_color && (!api_.read_buffer || (!depth_format && !api_.framebuffer_parameter_i))))
        return RenderTargetStatus::missing_entrypoint;

    RtUInt framebuffer = 0;
    RtUInt owned_renderbuffer = 0;
    api_.gen_framebuffers(1, &framebuffer);
    if (!framebuffer)
        return RenderTargetStatus::object_creation_failed;
    api_.bind_framebuffer(gl_framebuffer, framebuffer);
    if (!null_color)
        api_.framebuffer_texture_2d(gl_framebuffer, gl_color_attachment0, color_texture_target,
                                    color_texture, static_cast<RtInt>(color_level));
    else {
        api_.read_buffer(gl_none);
        if (!depth_format) {
            api_.framebuffer_parameter_i(gl_framebuffer, 0x9310, static_cast<RtInt>(width));
            api_.framebuffer_parameter_i(gl_framebuffer, 0x9311, static_cast<RtInt>(height));
        }
    }
    const RtEnum draw_buffer = null_color ? gl_none : gl_color_attachment0;
    api_.draw_buffers(1, &draw_buffer);
    if (depth_format) {
        const RtEnum depth_attachment_point =
            has_stencil ? gl_depth_stencil_attachment : gl_depth_attachment;
        if (depth_texture)
            api_.framebuffer_texture_2d(gl_framebuffer, depth_attachment_point, gl_texture_2d,
                                        depth_attachment, 0);
        else
            api_.framebuffer_renderbuffer(gl_framebuffer, depth_attachment_point, gl_renderbuffer,
                                          depth_attachment);
    }
    const bool complete = api_.check_framebuffer_status(gl_framebuffer) == gl_framebuffer_complete;
    api_.bind_framebuffer(gl_framebuffer, 0);
    if (!complete) {
        destroy_objects(framebuffer, 0, owned_renderbuffer);
        return RenderTargetStatus::incomplete_framebuffer;
    }

    release();
    framebuffer_ = framebuffer;
    color_textures_[0] = color_texture;
    color_attachment_count_ = null_color ? 0u : 1u;
    depth_renderbuffer_ = depth_texture ? 0 : depth_attachment;
    depth_texture_ = depth_texture ? depth_attachment : 0;
    owned_depth_renderbuffer_ = owned_renderbuffer;
    width_ = width;
    height_ = height;
    color_formats_[0] = color_format;
    depth_format_ = depth_format;
    return RenderTargetStatus::ok;
}

RenderTargetStatus RenderTarget::bind() {
    if (!framebuffer_)
        return RenderTargetStatus::invalid_request;
    if (!api_.bind_framebuffer)
        return RenderTargetStatus::missing_entrypoint;
    api_.bind_framebuffer(gl_framebuffer, framebuffer_);
    return RenderTargetStatus::ok;
}

RenderTargetStatus RenderTarget::attach_color(uint32_t index, RtUInt texture, uint32_t width,
                                              uint32_t height, uint32_t color_format) {
    if (!framebuffer_ || index >= color_textures_.size() || (index == 0 && !texture) ||
        width != width_ || height != height_ ||
        (texture && !color_target_format(color_format)))
        return RenderTargetStatus::invalid_request;
    if (!api_.bind_framebuffer || !api_.framebuffer_texture_2d || !api_.draw_buffers ||
        !api_.check_framebuffer_status)
        return RenderTargetStatus::missing_entrypoint;

    const RtUInt old_texture = color_textures_[index];
    color_textures_[index] = texture;
    uint32_t count = 0;
    for (size_t i = 0; i < color_textures_.size(); ++i)
        if (color_textures_[i])
            count = static_cast<uint32_t>(i + 1);
    std::array<RtEnum, 8> draw_buffers{};
    draw_buffers.fill(gl_none);
    for (uint32_t i = 0; i < count; ++i)
        if (color_textures_[i])
            draw_buffers[i] = gl_color_attachment0 + i;

    api_.bind_framebuffer(gl_framebuffer, framebuffer_);
    api_.framebuffer_texture_2d(gl_framebuffer, gl_color_attachment0 + index, gl_texture_2d,
                                texture, 0);
    api_.draw_buffers(static_cast<RtSize>(count), draw_buffers.data());
    const bool complete = api_.check_framebuffer_status(gl_framebuffer) == gl_framebuffer_complete;
    if (!complete) {
        color_textures_[index] = old_texture;
        api_.framebuffer_texture_2d(gl_framebuffer, gl_color_attachment0 + index, gl_texture_2d,
                                    old_texture, 0);
        count = 0;
        for (size_t i = 0; i < color_textures_.size(); ++i)
            if (color_textures_[i])
                count = static_cast<uint32_t>(i + 1);
        draw_buffers.fill(gl_none);
        for (uint32_t i = 0; i < count; ++i)
            if (color_textures_[i])
                draw_buffers[i] = gl_color_attachment0 + i;
        api_.draw_buffers(static_cast<RtSize>(count), draw_buffers.data());
    } else {
        color_attachment_count_ = count;
        color_formats_[index] = texture ? color_format : 0;
    }
    api_.bind_framebuffer(gl_framebuffer, 0);
    return complete ? RenderTargetStatus::ok : RenderTargetStatus::incomplete_framebuffer;
}

RenderTargetStatus RenderTarget::set_viewport(uint32_t x, uint32_t y, uint32_t width,
                                              uint32_t height, float min_z, float max_z) {
    if (!framebuffer_ || !width || !height || uint64_t(x) + width > width_ ||
        uint64_t(y) + height > height_ || !std::isfinite(min_z) || !std::isfinite(max_z) ||
        min_z < 0.f || max_z > 1.f || min_z > max_z)
        return RenderTargetStatus::invalid_request;
    if (!api_.viewport || !api_.depth_range)
        return RenderTargetStatus::missing_entrypoint;
    api_.viewport(static_cast<RtInt>(x), static_cast<RtInt>(height_ - (y + height)),
                  static_cast<RtSize>(width), static_cast<RtSize>(height));
    api_.depth_range(min_z, max_z);
    return RenderTargetStatus::ok;
}

RenderTargetStatus RenderTarget::set_scissor(uint32_t left, uint32_t top, uint32_t right,
                                             uint32_t bottom, bool enabled) {
    if (!framebuffer_ || left > right || top > bottom || right > width_ || bottom > height_)
        return RenderTargetStatus::invalid_request;
    if (!api_.scissor || !api_.enable || !api_.disable)
        return RenderTargetStatus::missing_entrypoint;
    if (enabled) {
        api_.enable(gl_scissor_test);
        api_.scissor(static_cast<RtInt>(left), static_cast<RtInt>(height_ - bottom),
                     static_cast<RtSize>(right - left), static_cast<RtSize>(bottom - top));
    } else {
        api_.disable(gl_scissor_test);
    }
    return RenderTargetStatus::ok;
}

RenderTargetStatus RenderTarget::clear(uint32_t flags, uint32_t argb, float depth, uint32_t stencil,
                                       uint8_t color_write_mask, bool depth_write,
                                       uint32_t stencil_write_mask) {
    constexpr uint32_t clear_color = 1;
    constexpr uint32_t clear_depth = 2;
    constexpr uint32_t clear_stencil = 4;
    constexpr uint32_t known_flags = clear_color | clear_depth | clear_stencil;
    if (!framebuffer_ || (flags & ~known_flags) || color_write_mask > 15 || !std::isfinite(depth) ||
        depth < 0.f || depth > 1.f)
        return RenderTargetStatus::invalid_request;
    if ((flags & (clear_depth | clear_stencil)) && !depth_format_)
        return RenderTargetStatus::unsupported_depth_format;
    if ((flags & clear_stencil) && depth_format_ != 75)
        return RenderTargetStatus::unsupported_depth_format;
    if (!complete_api())
        return RenderTargetStatus::missing_entrypoint;
    if (!flags)
        return RenderTargetStatus::ok;

    api_.bind_framebuffer(gl_framebuffer, framebuffer_);
    RtBitfield mask = 0;
    if (flags & clear_color) {
        api_.color_mask((color_write_mask & 1) != 0, (color_write_mask & 2) != 0,
                        (color_write_mask & 4) != 0, (color_write_mask & 8) != 0);
        api_.clear_color(float((argb >> 16) & 0xff) / 255.f, float((argb >> 8) & 0xff) / 255.f,
                         float(argb & 0xff) / 255.f, float((argb >> 24) & 0xff) / 255.f);
        mask |= gl_color_buffer_bit;
    }
    if (flags & clear_depth) {
        api_.depth_mask(depth_write);
        api_.clear_depth(depth);
        mask |= gl_depth_buffer_bit;
    }
    if (flags & clear_stencil) {
        api_.stencil_mask_separate(gl_front, stencil_write_mask);
        api_.stencil_mask_separate(gl_back, stencil_write_mask);
        api_.clear_stencil(static_cast<RtInt>(stencil));
        mask |= gl_stencil_buffer_bit;
    }
    api_.clear(mask);
    return RenderTargetStatus::ok;
}

RenderTargetStatus RenderTarget::clear_d3d9(uint32_t flags, uint32_t argb, float depth,
                                            uint32_t stencil, const ClearViewport &viewport,
                                            const ClearRect *rects, size_t count) {
    if (!framebuffer_ || (flags & ~7u) || (count && !rects) ||
        ((flags & 2) && (!std::isfinite(depth) || depth < 0.f || depth > 1.f)))
        return RenderTargetStatus::invalid_request;
    if (((flags & 6) && !depth_format_) || ((flags & 4) && depth_format_ != 75))
        return RenderTargetStatus::unsupported_depth_format;
    if (!flags)
        return RenderTargetStatus::ok;
    if (!complete_api() || !api_.get_boolean_v || !api_.get_boolean_i_v || !api_.get_integer_v ||
        !api_.is_enabled || !api_.enable || !api_.disable || !api_.scissor || !api_.color_mask_i ||
        !api_.clear_buffer_fv || !api_.get_error)
        return RenderTargetStatus::missing_entrypoint;

    ClearRect region;
    const size_t regions = count ? count : 1;
    size_t first = 0;
    while (first < regions &&
           !clip_clear_rect(viewport, width_, height_, count ? &rects[first] : nullptr, region))
        ++first;
    if (first == regions)
        return RenderTargetStatus::ok;

    if (api_.get_error())
        return RenderTargetStatus::driver_error;
    const RtBoolean scissor_enabled = api_.is_enabled(gl_scissor_test);
    RtInt old_scissor[4]{};
    std::array<std::array<RtBoolean, 4>, 8> old_colors{};
    RtBoolean old_depth = 0;
    RtInt old_front = 0, old_back = 0;
    api_.get_integer_v(gl_scissor_box, old_scissor);
    if (flags & 1)
        for (uint32_t i = 0; i < color_attachment_count_; ++i)
            if (color_textures_[i])
                api_.get_boolean_i_v(gl_color_writemask, i, old_colors[i].data());
    if (flags & 2)
        api_.get_boolean_v(gl_depth_writemask, &old_depth);
    if (flags & 4) {
        api_.get_integer_v(gl_stencil_writemask, &old_front);
        api_.get_integer_v(gl_stencil_back_writemask, &old_back);
    }
    if (api_.get_error())
        return RenderTargetStatus::driver_error;

    api_.bind_framebuffer(gl_framebuffer, framebuffer_);
    if (api_.get_error())
        return RenderTargetStatus::driver_error;

    api_.enable(gl_scissor_test);
    RtBitfield mask = 0;
    if (flags & 1)
        for (uint32_t i = 0; i < color_attachment_count_; ++i)
            if (color_textures_[i])
                api_.color_mask_i(i, 1, 1, 1, 1);
    if (flags & 2) {
        api_.depth_mask(1);
        api_.clear_depth(depth);
        mask |= gl_depth_buffer_bit;
    }
    if (flags & 4) {
        api_.stencil_mask_separate(gl_front, 0xff);
        api_.stencil_mask_separate(gl_back, 0xff);
        api_.clear_stencil(static_cast<RtInt>(stencil & 0xff));
        mask |= gl_stencil_buffer_bit;
    }

    bool ok = api_.get_error() == 0;
    for (size_t i = first; ok && i < regions; ++i) {
        if (!clip_clear_rect(viewport, width_, height_, count ? &rects[i] : nullptr, region))
            continue;
        // Guest origin is top-left; GL framebuffer scissor origin is bottom-left.
        api_.scissor(region.left, int32_t(height_) - region.bottom, region.right - region.left,
                     region.bottom - region.top);
        if (api_.get_error()) {
            ok = false;
            break;
        }
        if (flags & 1) {
            for (uint32_t slot = 0; slot < color_attachment_count_ && ok; ++slot) {
                if (!color_textures_[slot])
                    continue;
                const float rgba[] = {
                    float((argb >> 16) & 0xff) / 255.f,
                    float((argb >> 8) & 0xff) / 255.f,
                    float(argb & 0xff) / 255.f,
                    color_target_format(color_formats_[slot]).alpha
                        ? float((argb >> 24) & 0xff) / 255.f
                        : 1.f,
                };
                api_.clear_buffer_fv(gl_color, static_cast<RtInt>(slot), rgba);
                ok = api_.get_error() == 0;
            }
        }
        if (ok && mask) {
            api_.clear(mask);
            ok = api_.get_error() == 0;
        }
    }

    // Restore draw-state masks and scissor even on a driver error.
    if (flags & 1)
        for (uint32_t i = 0; i < color_attachment_count_; ++i)
            if (color_textures_[i]) {
                const auto &m = old_colors[i];
                api_.color_mask_i(i, m[0], m[1], m[2], m[3]);
            }
    if (flags & 2)
        api_.depth_mask(old_depth);
    if (flags & 4) {
        api_.stencil_mask_separate(gl_front, static_cast<RtUInt>(old_front));
        api_.stencil_mask_separate(gl_back, static_cast<RtUInt>(old_back));
    }
    api_.scissor(old_scissor[0], old_scissor[1], old_scissor[2], old_scissor[3]);
    if (!scissor_enabled)
        api_.disable(gl_scissor_test);
    const bool restored = api_.get_error() == 0;
    return ok && restored ? RenderTargetStatus::ok : RenderTargetStatus::driver_error;
}

RenderTargetStatus RenderTarget::color_fill(uint32_t argb, const ClearRect *rect) {
    if (!framebuffer_ || !color_texture() || color_attachment_count_ != 1)
        return RenderTargetStatus::invalid_request;
    if (rect && (rect->right < rect->left || rect->bottom < rect->top))
        return RenderTargetStatus::invalid_request;
    // ColorFill ignores the device viewport, but uses the same clipping,
    // format-specific color conversion and mask/scissor restore as Clear.
    return clear_d3d9(1, argb, 0.f, 0, {0, 0, width_, height_}, rect, rect ? 1 : 0);
}

RenderTargetStatus RenderTarget::blit_to(RenderTarget &destination, const ClearRect *source_rect,
                                         const ClearRect *destination_rect, bool linear_filter) {
    if (!framebuffer_ || !destination.framebuffer_ || !color_texture() ||
        !destination.color_texture() || width_ > 0x7fffffffu || height_ > 0x7fffffffu ||
        destination.width_ > 0x7fffffffu || destination.height_ > 0x7fffffffu)
        return RenderTargetStatus::invalid_request;
    if (!api_.bind_framebuffer || !api_.blit_framebuffer || !api_.draw_buffers ||
        !api_.get_integer_v || !api_.read_buffer || !api_.is_enabled || !api_.enable ||
        !api_.disable || !api_.get_error)
        return RenderTargetStatus::missing_entrypoint;
    const ClearRect source_full{0, 0, static_cast<int32_t>(width_), static_cast<int32_t>(height_)};
    const ClearRect destination_full{0, 0, static_cast<int32_t>(destination.width_),
                                     static_cast<int32_t>(destination.height_)};
    const ClearRect &src = source_rect ? *source_rect : source_full;
    const ClearRect &dst = destination_rect ? *destination_rect : destination_full;
    const auto valid_rect = [](const ClearRect &rect, uint32_t width, uint32_t height) {
        return rect.left >= 0 && rect.top >= 0 && rect.right > rect.left &&
               rect.bottom > rect.top && uint32_t(rect.right) <= width &&
               uint32_t(rect.bottom) <= height;
    };
    if (!valid_rect(src, width_, height_) ||
        !valid_rect(dst, destination.width_, destination.height_))
        return RenderTargetStatus::invalid_request;

    const bool aliases = framebuffer_ == destination.framebuffer_ ||
                         (color_texture() && color_texture() == destination.color_texture());
    if (aliases) {
        const bool same_rect = src.left == dst.left && src.top == dst.top &&
                               src.right == dst.right && src.bottom == dst.bottom;
        if (same_rect)
            return RenderTargetStatus::ok;
        const bool overlap = src.left < dst.right && dst.left < src.right && src.top < dst.bottom &&
                             dst.top < src.bottom;
        if (overlap)
            return RenderTargetStatus::invalid_request;
    }
    if (api_.get_error())
        return RenderTargetStatus::driver_error;

    const RtBoolean scissor_enabled = api_.is_enabled(gl_scissor_test);
    bool ok = api_.get_error() == 0;
    bool read_known = false;
    bool draw_changed = false;
    RtInt old_read = 0;
    if (ok && scissor_enabled)
        api_.disable(gl_scissor_test);
    ok = ok && api_.get_error() == 0;
    if (ok) {
        api_.bind_framebuffer(gl_read_framebuffer, framebuffer_);
        ok = api_.get_error() == 0;
    }
    if (ok) {
        api_.get_integer_v(gl_read_buffer, &old_read);
        read_known = ok = api_.get_error() == 0;
    }
    if (ok) {
        api_.read_buffer(gl_color_attachment0);
        api_.bind_framebuffer(gl_draw_framebuffer, destination.framebuffer_);
        api_.draw_buffers(1, &gl_color_attachment0);
        draw_changed = true;
        ok = api_.get_error() == 0;
    }
    if (ok) {
        api_.blit_framebuffer(src.left, static_cast<RtInt>(height_) - src.bottom, src.right,
                              static_cast<RtInt>(height_) - src.top, dst.left,
                              static_cast<RtInt>(destination.height_) - dst.bottom, dst.right,
                              static_cast<RtInt>(destination.height_) - dst.top,
                              gl_color_buffer_bit,
                              linear_filter ? gl_linear_blit : gl_nearest_blit);
        ok = api_.get_error() == 0;
    }
    if (draw_changed) {
        std::array<RtEnum, 8> draw_buffers{};
        draw_buffers.fill(gl_none);
        for (uint32_t i = 0; i < destination.color_attachment_count_; ++i)
            if (destination.color_textures_[i])
                draw_buffers[i] = gl_color_attachment0 + i;
        api_.draw_buffers(static_cast<RtSize>(destination.color_attachment_count_),
                          draw_buffers.data());
    }
    if (read_known)
        api_.read_buffer(static_cast<RtEnum>(old_read));
    if (scissor_enabled)
        api_.enable(gl_scissor_test);
    api_.bind_framebuffer(gl_framebuffer, destination.framebuffer_);
    const bool restored = api_.get_error() == 0;
    return ok && restored ? RenderTargetStatus::ok : RenderTargetStatus::driver_error;
}

RenderTargetStatus RenderTarget::blit_to_default(uint32_t width, uint32_t height) {
    if (!framebuffer_ || !color_texture() || !width || !height ||
        width > 0x7fffffffu || height > 0x7fffffffu)
        return RenderTargetStatus::invalid_request;
    if (!api_.bind_framebuffer || !api_.blit_framebuffer || !api_.is_enabled || !api_.enable ||
        !api_.disable || !api_.get_integer_v || !api_.read_buffer || !api_.get_error)
        return RenderTargetStatus::missing_entrypoint;
    if (api_.get_error())
        return RenderTargetStatus::driver_error;

    const RtBoolean scissor_enabled = api_.is_enabled(gl_scissor_test);
    if (api_.get_error())
        return RenderTargetStatus::driver_error;
    if (scissor_enabled)
        api_.disable(gl_scissor_test);
    api_.bind_framebuffer(gl_read_framebuffer, framebuffer_);
    bool ok = api_.get_error() == 0;
    RtInt old_read = 0;
    bool read_known = false;
    if (ok) {
        api_.get_integer_v(gl_read_buffer, &old_read);
        ok = read_known = api_.get_error() == 0;
    }
    if (ok) {
        // Present always uses RT0, not whichever MRT attachment was last
        // selected by readback. Restore the FBO's previous read selection.
        api_.read_buffer(gl_color_attachment0);
        api_.bind_framebuffer(gl_draw_framebuffer, 0);
        ok = api_.get_error() == 0;
    }
    if (ok) {
        api_.blit_framebuffer(0, 0, static_cast<RtInt>(width_), static_cast<RtInt>(height_), 0, 0,
                              static_cast<RtInt>(width), static_cast<RtInt>(height),
                              gl_color_buffer_bit, gl_nearest_blit);
        ok = api_.get_error() == 0;
    }
    if (read_known)
        api_.read_buffer(static_cast<RtEnum>(old_read));
    api_.bind_framebuffer(gl_read_framebuffer, 0);
    if (scissor_enabled)
        api_.enable(gl_scissor_test);
    const bool restored = api_.get_error() == 0;
    return ok && restored ? RenderTargetStatus::ok : RenderTargetStatus::driver_error;
}

void RenderTarget::release() {
    if (framebuffer_ || owned_color_texture_ || owned_depth_renderbuffer_)
        destroy_objects(framebuffer_, owned_color_texture_, owned_depth_renderbuffer_);
    forget_context_objects();
}

void RenderTarget::forget_context_objects() noexcept {
    framebuffer_ = owned_color_texture_ = depth_renderbuffer_ = depth_texture_ =
        owned_depth_renderbuffer_ = 0;
    color_textures_.fill(0);
    color_attachment_count_ = 0;
    color_formats_.fill(0);
    width_ = height_ = depth_format_ = 0;
}

void RenderTarget::abandon_context() noexcept {
    forget_context_objects();
}

} // namespace d3d9_gl
