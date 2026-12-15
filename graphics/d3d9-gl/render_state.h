#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace d3d9_gl {

// GL enum values, independent of host GL and Windows SDK headers.
namespace draw_detail {
constexpr uint32_t never = 0x0200, always = 0x0207, lequal = 0x0203;
constexpr uint32_t cw = 0x0900, ccw = 0x0901, front = 0x0404, back = 0x0405;
constexpr uint32_t keep = 0x1e00, add = 0x8006;
constexpr uint32_t src_alpha = 0x0302, inv_src_alpha = 0x0303;
constexpr uint32_t dst_alpha = 0x0304, inv_dst_alpha = 0x0305;
constexpr uint32_t constant_color = 0x8001, inv_constant_color = 0x8002;
constexpr uint32_t constant_alpha = 0x8003, inv_constant_alpha = 0x8004;
constexpr uint32_t src_alpha_sat = 0x0308;

inline bool boolean(uint32_t v, bool &out) {
    if (v > 1)
        return false;
    out = v != 0;
    return true;
}

template <size_t N> inline bool enum_value(uint32_t v, const uint32_t (&table)[N], uint32_t &out) {
    if (!v || v > N)
        return false;
    out = table[v - 1];
    return true;
}

inline bool comparison(uint32_t v, uint32_t &out) {
    if (v < 1 || v > 8)
        return false;
    out = never + v - 1;
    return true;
}

inline bool operation(uint32_t v, uint32_t &out) {
    constexpr uint32_t values[] = {add, 0x800a, 0x800b, 0x8007, 0x8008};
    return enum_value(v, values, out);
}

inline bool stencil_op(uint32_t v, uint32_t &out) {
    constexpr uint32_t values[] = {keep, 0, 0x1e01, 0x1e02, 0x1e03, 0x150a, 0x8507, 0x8508};
    return enum_value(v, values, out);
}

inline bool blend_factor(uint32_t v, bool source, uint32_t &out) {
    constexpr uint32_t values[] = {
        0,      1,      0x0300,       0x0301, src_alpha, inv_src_alpha, dst_alpha, inv_dst_alpha,
        0x0306, 0x0307, src_alpha_sat};
    // Obsolete BOTH* and 9Ex dual-source factors are not implemented.
    if (v == 14 || v == 15) {
        out = v == 14 ? constant_color : inv_constant_color;
        return true;
    }
    if (v == 11 && !source)
        return false;
    return enum_value(v, values, out);
}

inline uint32_t alpha_factor(uint32_t rgb) {
    switch (rgb) {
    case 0x0300:
        return src_alpha;
    case 0x0301:
        return inv_src_alpha;
    case 0x0306:
        return dst_alpha;
    case 0x0307:
        return inv_dst_alpha;
    case constant_color:
        return constant_alpha;
    case inv_constant_color:
        return inv_constant_alpha;
    case src_alpha_sat:
        return 1; // source-alpha-saturate's alpha component
    default:
        return rgb;
    }
}

inline bool color_mask(uint32_t v, uint8_t &out) {
    if (v > 15)
        return false;
    out = uint8_t(v);
    return true;
}

inline bool finite_float(uint32_t v, float &out) {
    static_assert(sizeof(float) == sizeof(v), "DWORD float representation");
    float f = 0.f;
    std::memcpy(&f, &v, sizeof f);
    if (!std::isfinite(f))
        return false;
    out = f == 0.f ? 0.f : f;
    return true;
}

inline std::array<float, 4> argb(uint32_t v) {
    return {float((v >> 16) & 255) / 255.f, float((v >> 8) & 255) / 255.f, float(v & 255) / 255.f,
            float(v >> 24) / 255.f};
}
} // namespace draw_detail

struct StencilFace {
    uint32_t func = draw_detail::always;
    uint32_t fail = draw_detail::keep, zfail = draw_detail::keep, pass = draw_detail::keep;
};

// Draw-time GL state; the caller owns attachment/viewport/scissor setup,
// shader-based alpha test/fog, and any clear-time mask overrides.
struct DrawState {
    bool depth = false, depth_write = true, blend = false, stencil = false, scissor = false;
    bool cull = true, alpha_test = false;
    uint32_t depth_func = draw_detail::lequal;
    uint32_t alpha_func = 8, alpha_ref = 0;
    uint32_t front_face = draw_detail::cw, cull_face = draw_detail::back;
    uint32_t src_rgb = 1, dst_rgb = 0, src_alpha = 1, dst_alpha = 0;
    uint32_t rgb_op = draw_detail::add, alpha_op = draw_detail::add;
    std::array<float, 4> blend_color = {1, 1, 1, 1};
    std::array<uint8_t, 4> color_mask = {15, 15, 15, 15};
    // This subset targets an 8-bit stencil attachment (e.g. D24S8).
    uint32_t stencil_ref = 0, stencil_read_mask = 255, stencil_write_mask = 255;
    StencilFace front_stencil, back_stencil;
    float depth_bias = 0.f, slope_scale_depth_bias = 0.f;
};

class RenderState {
    DrawState state_;
    bool separate_alpha_ = false, two_sided_ = false;
    uint32_t cull_ = 3; // D3DCULL_CCW (D3D clockwise faces are front)
    uint32_t alpha_src_ = 1, alpha_dst_ = 0, alpha_op_ = draw_detail::add;
    StencilFace ccw_;

  public:
    // D3D9's initial ZENABLE depends on automatic depth/stencil creation.
    explicit RenderState(bool auto_depth_stencil) {
        state_.depth = auto_depth_stencil;
    }

    // Supported subset of D3DRENDERSTATETYPE. Reject invalid/unsupported
    // values without altering state. No fake success for unimplemented states.
    bool set(uint32_t state, uint32_t v) {
        using namespace draw_detail;
        switch (state) {
        case 7:
            return boolean(v, state_.depth); // ZENABLE: no W-buffer
        case 15:
            return boolean(v, state_.alpha_test);
        case 14:
            return boolean(v, state_.depth_write);
        case 24:
            if (v > 255)
                return false;
            state_.alpha_ref = v;
            return true;
        case 25:
            return comparison(v, state_.alpha_func);
        case 19:
            return blend_factor(v, true, state_.src_rgb);
        case 20:
            return blend_factor(v, false, state_.dst_rgb);
        case 22:
            if (v < 1 || v > 3)
                return false;
            cull_ = v;
            return true;
        case 23:
            return comparison(v, state_.depth_func);
        case 27:
            return boolean(v, state_.blend);
        case 52:
            return boolean(v, state_.stencil);
        case 53:
            return stencil_op(v, state_.front_stencil.fail);
        case 54:
            return stencil_op(v, state_.front_stencil.zfail);
        case 55:
            return stencil_op(v, state_.front_stencil.pass);
        case 56:
            return comparison(v, state_.front_stencil.func);
        case 57:
            state_.stencil_ref = v & 255;
            return true;
        case 58:
            state_.stencil_read_mask = v & 255;
            return true;
        case 59:
            state_.stencil_write_mask = v & 255;
            return true;
        case 168:
            return color_mask(v, state_.color_mask[0]);
        case 171:
            return operation(v, state_.rgb_op);
        case 174:
            return boolean(v, state_.scissor);
        case 175:
            return finite_float(v, state_.slope_scale_depth_bias);
        case 185:
            return boolean(v, two_sided_);
        case 186:
            return stencil_op(v, ccw_.fail);
        case 187:
            return stencil_op(v, ccw_.zfail);
        case 188:
            return stencil_op(v, ccw_.pass);
        case 189:
            return comparison(v, ccw_.func);
        case 190:
        case 191:
        case 192:
            return color_mask(v, state_.color_mask[state - 189]);
        case 193:
            state_.blend_color = argb(v);
            return true;
        case 195:
            return finite_float(v, state_.depth_bias);
        case 206:
            return boolean(v, separate_alpha_);
        case 207:
            return blend_factor(v, true, alpha_src_);
        case 208:
            return blend_factor(v, false, alpha_dst_);
        case 209:
            return operation(v, alpha_op_);
        default:
            return false;
        }
    }

    // Explicit convention: true if the vertex/viewport conversion maps
    // D3D clockwise primitives to GL clockwise window-space primitives.
    // The shader must use the same convention for front-facing semantics.
    DrawState plan(bool guest_cw_is_gl_cw) const {
        using namespace draw_detail;
        DrawState out = state_;
        out.front_face = guest_cw_is_gl_cw ? cw : ccw;
        out.cull = cull_ != 1;
        out.cull_face = cull_ == 2 ? front : back;
        out.src_alpha = alpha_factor(separate_alpha_ ? alpha_src_ : out.src_rgb);
        out.dst_alpha = alpha_factor(separate_alpha_ ? alpha_dst_ : out.dst_rgb);
        out.alpha_op = separate_alpha_ ? alpha_op_ : out.rgb_op;
        out.back_stencil = two_sided_ ? ccw_ : out.front_stencil;
        return out;
    }
};

// GL 3.3+ entrypoint adapter (Gl exposes methods or loaded function pointers
// named as below). Requires at least four draw buffers. Apply full state,
// including disabled features, so consecutive draws cannot inherit masks or
// separate face/alpha settings. Clear-state and shader semantics are separate.
template <class Gl> inline void apply_draw_state(Gl &gl, const DrawState &s) {
    using namespace draw_detail;
    const auto toggle = [&gl](uint32_t cap, bool enabled) {
        if (enabled)
            gl.Enable(cap);
        else
            gl.Disable(cap);
    };
    toggle(0x0b71, s.depth); // GL_DEPTH_TEST
    gl.DepthMask(s.depth_write);
    gl.DepthFunc(s.depth_func);
    toggle(0x0be2, s.blend); // GL_BLEND
    gl.BlendFuncSeparate(s.src_rgb, s.dst_rgb, s.src_alpha, s.dst_alpha);
    gl.BlendEquationSeparate(s.rgb_op, s.alpha_op);
    gl.BlendColor(s.blend_color[0], s.blend_color[1], s.blend_color[2], s.blend_color[3]);
    gl.FrontFace(s.front_face);
    toggle(0x0b44, s.cull); // GL_CULL_FACE
    gl.CullFace(s.cull_face);
    toggle(0x0b90, s.stencil); // GL_STENCIL_TEST
    const auto stencil_face = [&gl, &s](uint32_t face, const StencilFace &f) {
        gl.StencilFuncSeparate(face, f.func, int(s.stencil_ref), s.stencil_read_mask);
        gl.StencilOpSeparate(face, f.fail, f.zfail, f.pass);
        gl.StencilMaskSeparate(face, s.stencil_write_mask);
    };
    stencil_face(front, s.front_stencil);
    stencil_face(back, s.back_stencil);
    toggle(0x0c11, s.scissor); // GL_SCISSOR_TEST
    for (uint32_t i = 0; i < s.color_mask.size(); ++i) {
        const uint8_t m = s.color_mask[i];
        gl.ColorMaski(i, (m & 1) != 0, (m & 2) != 0, (m & 4) != 0, (m & 8) != 0);
    }
}

} // namespace d3d9_gl
