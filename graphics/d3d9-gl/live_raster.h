#pragma once

#include "render_state.h"
#include "render_target.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>

namespace d3d9_gl {

enum class RasterStatus {
    ok,
    getter_failed,
    unsupported_state,
    invalid_viewport,
    invalid_scissor,
    incompatible_target,
    missing_entrypoint,
    driver_error,
};

struct RasterResult {
    RasterStatus status = RasterStatus::ok;
    uint32_t state = 0, value = 0, gl_error = 0;
};

namespace raster_detail {
template <class Result> bool ok(const Result &r) {
    return r.status.code == decltype(r.status.code)::Ok;
}

inline float depth_bias_scale(uint32_t depth_format) {
    switch (depth_format) {
    case 71: // D3DFMT_D32
        return 4294967295.f;
    case 75: // D3DFMT_D24S8
    case 77: // D3DFMT_D24X8
        return 16777215.f;
    case 80: // D3DFMT_D16
        return 65535.f;
    default:
        return 0.f;
    }
}
} // namespace raster_detail

struct RasterShaderFeatures {
    bool fog = false;
    bool srgb_write = false;
    bool vertex_blending = false;
    bool point_size = false;
    bool point_sprites = false;
    bool point_scaling = false;
};

// Current programmable GLSL subset. Capture actual device state after any
// Effect/StateBlock changes, rather than mirroring SetRenderState calls.
// No GL calls and no publication on failure. The orientation convention is
// the same explicit contract as RenderState::plan.
template <class Device>
RasterResult capture_draw_state(const Device &device, uint32_t primitive_type,
                                bool guest_cw_is_gl_cw, DrawState &out,
                                RasterShaderFeatures features = {}) {
    RenderState state(false);
    constexpr uint32_t supported[] = {
        7,   14,  15,  19,  20,  22,  23,  24,  25,  27,  52,  53,  54,  55,  56,  57,  58,  59,
        168, 171, 174, 175, 185, 186, 187, 188, 189, 190, 191, 192, 193, 195, 206, 207, 208, 209,
    };
    for (uint32_t id : supported) {
        const auto v = device.render_state(id);
        if (!raster_detail::ok(v))
            return {RasterStatus::getter_failed, id};
        uint32_t value = v.value;
        // D3D BOOL accepts any nonzero value. ZENABLE is an enum, so do not
        // normalize it (2 is W-buffering and must be rejected).
        if (id == 14 || id == 15 || id == 27 || id == 52 || id == 174 || id == 185 || id == 206)
            value = value != 0;
        if (!state.set(id, value))
            return {RasterStatus::unsupported_state, id, v.value};
    }

    // Reject active features outside this renderer subset instead of drawing
    // a misleading approximation. In particular the current GLSL translator
    // does not yet append the WGPU alpha-test/fog/sRGB output wrapper.
    constexpr uint32_t one_float = 0x3f800000;
    struct Required {
        uint32_t id, value;
    };
    constexpr Required required[] = {
        {8, 3},   {9, 2},           {16, 1},
        {26, 0},  {28, 0},          {48, 0},
        {136, 1}, {152, 0},         {162, 0xffffffffu},
        {163, 0}, {167, 0},         {170, 0},
        {176, 0}, {178, one_float}, {179, one_float},
        {180, 0}, {181, 0},         {183, 0},
        {184, 0}, {194, 0},
    };
    for (const auto &r : required) {
        if ((features.fog && (r.id == 28 || r.id == 48)) || (features.srgb_write && r.id == 194) ||
            (features.vertex_blending && (r.id == 167 || r.id == 170)))
            continue;
        const auto v = device.render_state(r.id);
        if (!raster_detail::ok(v))
            return {RasterStatus::getter_failed, r.id};
        if (v.value != r.value)
            return {RasterStatus::unsupported_state, r.id, v.value};
    }
    for (uint32_t id = 128; id <= 205; ++id) {
        if (id > 135 && id < 198)
            continue;
        const auto v = device.render_state(id);
        if (!raster_detail::ok(v))
            return {RasterStatus::getter_failed, id};
        if (v.value)
            return {RasterStatus::unsupported_state, id, v.value};
    }
    if (primitive_type == 1) {
        for (const auto &r : {Required{154, one_float}, Required{156, 0}, Required{157, 0}}) {
            if ((r.id == 154 && features.point_size) || (r.id == 156 && features.point_sprites) ||
                (r.id == 157 && features.point_scaling))
                continue;
            const auto v = device.render_state(r.id);
            if (!raster_detail::ok(v))
                return {RasterStatus::getter_failed, r.id};
            if (v.value != r.value)
                return {RasterStatus::unsupported_state, r.id, v.value};
        }
    }
    out = state.plan(guest_cw_is_gl_cw);
    return {};
}

struct RasterPlan {
    DrawState draw;
    uint32_t target_width = 0, target_height = 0;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    float min_z = 0, max_z = 1;
    // Clipped top-left coordinates; zero-area scissor intentionally draws nothing.
    uint32_t left = 0, top = 0, right = 0, bottom = 0;
};

// Target dimensions are those of the actual selected color/depth attachment,
// not the window or viewport. Negative/outside scissor coordinates are clipped
// before conversion to GL. The device's signed rectangle is never cast to
// unsigned until after clipping.
template <class Device>
RasterResult capture_raster(const Device &device, uint32_t primitive_type, bool guest_cw_is_gl_cw,
                            uint32_t target_width, uint32_t target_height, RasterPlan &out,
                            RasterShaderFeatures features = {}) {
    RasterPlan p;
    auto r = capture_draw_state(device, primitive_type, guest_cw_is_gl_cw, p.draw, features);
    if (r.status != RasterStatus::ok)
        return r;
    const auto viewport = device.viewport();
    if (!raster_detail::ok(viewport))
        return {RasterStatus::getter_failed};
    const auto &v = viewport.viewport;
    if (!target_width || !target_height || target_width > INT32_MAX || target_height > INT32_MAX ||
        !v.width || !v.height || uint64_t(v.x) + v.width > target_width ||
        uint64_t(v.y) + v.height > target_height || !std::isfinite(v.min_z) ||
        !std::isfinite(v.max_z) || v.min_z < 0.f || v.max_z > 1.f || v.min_z > v.max_z)
        return {RasterStatus::invalid_viewport};
    p.target_width = target_width;
    p.target_height = target_height;
    p.x = v.x;
    p.y = v.y;
    p.width = v.width;
    p.height = v.height;
    p.min_z = v.min_z;
    p.max_z = v.max_z;
    p.right = target_width;
    p.bottom = target_height;
    if (p.draw.scissor) {
        const auto s = device.scissor();
        if (!raster_detail::ok(s))
            return {RasterStatus::getter_failed};
        if (s.right < s.left || s.bottom < s.top)
            return {RasterStatus::invalid_scissor};
        const auto clip = [](int32_t v, uint32_t limit) {
            return uint32_t(std::clamp(v, int32_t(0), int32_t(limit)));
        };
        p.left = clip(s.left, target_width);
        p.right = clip(s.right, target_width);
        p.top = clip(s.top, target_height);
        p.bottom = clip(s.bottom, target_height);
    }
    out = p;
    return {};
}

#if defined(_WIN32)
#define D9_RASTER_CALL __stdcall
#else
#define D9_RASTER_CALL
#endif
struct RasterApi {
    void(D9_RASTER_CALL *Enable)(uint32_t) = nullptr;
    void(D9_RASTER_CALL *Disable)(uint32_t) = nullptr;
    void(D9_RASTER_CALL *DepthMask)(uint8_t) = nullptr;
    void(D9_RASTER_CALL *DepthFunc)(uint32_t) = nullptr;
    void(D9_RASTER_CALL *BlendFuncSeparate)(uint32_t, uint32_t, uint32_t, uint32_t) = nullptr;
    void(D9_RASTER_CALL *BlendEquationSeparate)(uint32_t, uint32_t) = nullptr;
    void(D9_RASTER_CALL *BlendColor)(float, float, float, float) = nullptr;
    void(D9_RASTER_CALL *FrontFace)(uint32_t) = nullptr;
    void(D9_RASTER_CALL *CullFace)(uint32_t) = nullptr;
    void(D9_RASTER_CALL *StencilFuncSeparate)(uint32_t, uint32_t, int32_t, uint32_t) = nullptr;
    void(D9_RASTER_CALL *StencilOpSeparate)(uint32_t, uint32_t, uint32_t, uint32_t) = nullptr;
    void(D9_RASTER_CALL *StencilMaskSeparate)(uint32_t, uint32_t) = nullptr;
    void(D9_RASTER_CALL *ColorMaski)(uint32_t, uint8_t, uint8_t, uint8_t, uint8_t) = nullptr;
    void(D9_RASTER_CALL *PolygonMode)(uint32_t, uint32_t) = nullptr;
    void(D9_RASTER_CALL *PolygonOffset)(float, float) = nullptr;
    void(D9_RASTER_CALL *PointSize)(float) = nullptr;
    void(D9_RASTER_CALL *LineWidth)(float) = nullptr;
    uint32_t(D9_RASTER_CALL *GetError)() = nullptr;

    bool complete() const {
        return Enable && Disable && DepthMask && DepthFunc && BlendFuncSeparate &&
               BlendEquationSeparate && BlendColor && FrontFace && CullFace &&
               StencilFuncSeparate && StencilOpSeparate && StencilMaskSeparate && ColorMaski &&
               PolygonMode && PolygonOffset && PointSize && LineWidth && GetError;
    }
};
#undef D9_RASTER_CALL

inline bool load_raster_api(void *(*resolve)(void *, const char *), void *context, RasterApi &out,
                            std::string &error) {
    RasterApi api;
    if (!resolve) {
        error = "null GL raster resolver";
        return false;
    }
#define D9_LOAD(name)                                                                              \
    api.name = reinterpret_cast<decltype(api.name)>(resolve(context, "gl" #name));                 \
    if (!api.name) {                                                                               \
        error = "missing gl" #name;                                                                \
        return false;                                                                              \
    }
    D9_LOAD(Enable)
    D9_LOAD(Disable)
    D9_LOAD(DepthMask)
    D9_LOAD(DepthFunc)
    D9_LOAD(BlendFuncSeparate)
    D9_LOAD(BlendEquationSeparate)
    D9_LOAD(BlendColor)
    D9_LOAD(FrontFace)
    D9_LOAD(CullFace)
    D9_LOAD(StencilFuncSeparate)
    D9_LOAD(StencilOpSeparate)
    D9_LOAD(StencilMaskSeparate)
    D9_LOAD(ColorMaski)
    D9_LOAD(PolygonMode)
    D9_LOAD(PolygonOffset)
    D9_LOAD(PointSize)
    D9_LOAD(LineWidth)
    D9_LOAD(GetError)
#undef D9_LOAD
    out = api;
    error.clear();
    return true;
}

// Caller must own the current context and target. On failure no draw may
// follow; the next attempt reapplies complete state (no state cache).
// Target creation/attachment lifetime, shader outputs and samplers are separate.
inline RasterResult apply_raster(RasterApi &gl, RenderTarget &target, const RasterPlan &p) {
    if (!gl.complete())
        return {RasterStatus::missing_entrypoint};
    if (!target.framebuffer() || target.width() != p.target_width ||
        target.height() != p.target_height || target.color_attachment_count() > 4)
        return {RasterStatus::incompatible_target};
    if (auto e = gl.GetError())
        return {RasterStatus::driver_error, 0, 0, e};
    if (target.bind() != RenderTargetStatus::ok ||
        target.set_viewport(p.x, p.y, p.width, p.height, p.min_z, p.max_z) !=
            RenderTargetStatus::ok ||
        target.set_scissor(p.left, p.top, p.right, p.bottom, p.draw.scissor) !=
            RenderTargetStatus::ok)
        return {RasterStatus::incompatible_target};
    // Reset fixed raster features not represented by the supported D3D9
    // state, so an earlier fixture/draw cannot leak them into this draw.
    gl.PolygonMode(0x0408, 0x1b02); // FRONT_AND_BACK, FILL
    gl.PointSize(1.f);
    gl.LineWidth(1.f);
    for (uint32_t cap : {0x8642u, 0x8f9du, 0x8d69u, 0x8db9u, 0x8037u, 0x2a01u, 0x2a02u, 0x8c89u,
                         0x809eu, 0x809fu, 0x80a0u, 0x8e51u, 0x0b20u, 0x0b41u})
        gl.Disable(cap); // program point size, restart, sRGB, offsets, discard, sample overrides
    // D3D9 surfaces without matching depth or stencil storage pass those tests
    // without writing depth. Mirror that explicitly for FBOs with color only,
    // or depth formats that do not include stencil.
    DrawState draw = p.draw;
    if (!target.depth_format()) {
        draw.depth = false;
        draw.depth_write = false;
        draw.stencil = false;
    } else if (target.depth_format() != 75) {
        draw.stencil = false;
    }
    apply_draw_state(gl, draw);
    const bool has_bias = target.depth_format() != 0 &&
                          (draw.slope_scale_depth_bias != 0.f || draw.depth_bias != 0.f);
    if (has_bias) {
        const float depth_scale = raster_detail::depth_bias_scale(target.depth_format());
        if (depth_scale == 0.f)
            return {RasterStatus::incompatible_target, 195, target.depth_format()};
        gl.Enable(0x8037u); // GL_POLYGON_OFFSET_FILL
        gl.PolygonOffset(draw.slope_scale_depth_bias, draw.depth_bias * depth_scale);
    } else {
        gl.Disable(0x8037u);
        gl.PolygonOffset(0.f, 0.f);
    }
    if (auto e = gl.GetError())
        return {RasterStatus::driver_error, 0, 0, e};
    return {};
}

} // namespace d3d9_gl
