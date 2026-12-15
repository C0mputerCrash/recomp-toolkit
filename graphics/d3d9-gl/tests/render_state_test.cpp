#include "../live_raster.h"

#ifdef NDEBUG
#undef NDEBUG // Tests must run even in Release builds.
#endif
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <limits>

using d3d9_gl::RenderState;

static void enums() {
    RenderState state(true);
    for (uint32_t v = 1; v <= 8; ++v) {
        assert(state.set(23, v));
        assert(state.set(56, v));
        assert(state.set(189, v));
        assert(state.set(185, 1));
        const auto p = state.plan(true);
        assert(p.depth_func == 0x0200 + v - 1);
        assert(p.front_stencil.func == p.depth_func && p.back_stencil.func == p.depth_func);
    }
    for (uint32_t v : {0u, 9u, UINT32_MAX}) {
        assert(!state.set(23, v));
        assert(!state.set(56, v));
        assert(!state.set(189, v));
        assert(state.plan(true).depth_func == 0x0207);
    }

    const uint32_t ops[] = {0x8006, 0x800a, 0x800b, 0x8007, 0x8008};
    for (uint32_t v = 1; v <= 5; ++v) {
        assert(state.set(171, v));
        assert(state.set(209, v));
        assert(state.set(206, 1));
        assert(state.plan(true).rgb_op == ops[v - 1]);
        assert(state.plan(true).alpha_op == ops[v - 1]);
    }
    assert(!state.set(171, 0) && !state.set(209, 6));
    assert(state.plan(true).rgb_op == 0x8008 && state.plan(true).alpha_op == 0x8008);

    for (uint32_t v = 1; v <= 8; ++v) {
        assert(state.set(25, v));
        assert(state.plan(true).alpha_func == 0x0200 + v - 1);
    }
    assert(!state.set(25, 0) && !state.set(25, 9));
    assert(state.set(15, 1) && state.set(24, 128));
    assert(state.plan(true).alpha_test && state.plan(true).alpha_ref == 128);
    assert(!state.set(15, 2) && !state.set(24, 256));

    const uint32_t stencil[] = {0x1e00, 0, 0x1e01, 0x1e02, 0x1e03, 0x150a, 0x8507, 0x8508};
    for (uint32_t v = 1; v <= 8; ++v) {
        for (uint32_t rs : {53u, 54u, 55u, 186u, 187u, 188u})
            assert(state.set(rs, v));
        const auto p = state.plan(true);
        for (const auto &f : {p.front_stencil, p.back_stencil})
            assert(f.fail == stencil[v - 1] && f.zfail == f.fail && f.pass == f.fail);
    }
    assert(!state.set(53, 9) && !state.set(188, 0));
    assert(state.plan(true).front_stencil.fail == 0x8508);
    assert(state.plan(true).back_stencil.pass == 0x8508);

    for (uint32_t rs : {7u, 14u, 27u, 52u, 174u, 185u, 206u}) {
        assert(state.set(rs, 0) && state.set(rs, 1));
        assert(!state.set(rs, 2) && !state.set(rs, UINT32_MAX));
    }
    assert(state.plan(true).depth && state.plan(true).depth_write && state.plan(true).blend &&
           state.plan(true).stencil && state.plan(true).scissor);
    assert(state.set(175, 0x3f800000u) && state.set(195, 0xbf000000u));
    assert(state.plan(true).slope_scale_depth_bias == 1.f && state.plan(true).depth_bias == -0.5f);
    assert(!state.set(175, 0x7fc00000u) && !state.set(195, 0x7f800000u));
    assert(state.plan(true).slope_scale_depth_bias == 1.f && state.plan(true).depth_bias == -0.5f);
    assert(state.set(175, 0x80000000u) && state.set(195, 0x80000000u));
    assert(state.plan(true).slope_scale_depth_bias == 0.f && state.plan(true).depth_bias == 0.f);
    assert(!state.set(0xffffffffu, 0));
}

static void depth_bias_scales_follow_d3d9_depth_formats() {
    using d3d9_gl::raster_detail::depth_bias_scale;
    assert(depth_bias_scale(71) == 4294967295.f); // D32
    assert(depth_bias_scale(75) == 16777215.f);   // D24S8
    assert(depth_bias_scale(77) == 16777215.f);   // D24X8
    assert(depth_bias_scale(80) == 65535.f);      // D16
    assert(depth_bias_scale(0) == 0.f);           // no depth attachment
}

static void factors() {
    RenderState state(false);
    const uint32_t rgb[] = {0,      1,           0x0300,      0x0301, 0x0302,
                            0x0303, 0x0304,      0x0305,      0x0306, 0x0307,
                            0x0308, 0xffffffffu, 0xffffffffu, 0x8001, 0x8002};
    const uint32_t alpha[] = {0,      1,           0x0302,      0x0303, 0x0302,
                              0x0303, 0x0304,      0x0305,      0x0304, 0x0305,
                              1,      0xffffffffu, 0xffffffffu, 0x8003, 0x8004};
    for (uint32_t v = 0; v <= 18; ++v) {
        const bool source = v >= 1 && v <= 15 && v != 12 && v != 13;
        const bool dest = source && v != 11;
        for (uint32_t rs : {19u, 20u, 207u, 208u}) {
            const bool src = rs == 19 || rs == 207;
            const auto before = state.plan(true);
            assert(state.set(rs, v) == (src ? source : dest));
            const auto after = state.plan(true);
            if (!(src ? source : dest)) {
                assert(after.src_rgb == before.src_rgb && after.dst_rgb == before.dst_rgb &&
                       after.src_alpha == before.src_alpha && after.dst_alpha == before.dst_alpha);
            }
        }
        for (bool separate : {false, true}) {
            assert(state.set(206, separate));
            const auto p = state.plan(true);
            if (source)
                assert(p.src_rgb == rgb[v - 1] && p.src_alpha == alpha[v - 1]);
            if (dest)
                assert(p.dst_rgb == rgb[v - 1] && p.dst_alpha == alpha[v - 1]);
        }
    }
    assert(state.set(19, 5) && state.set(20, 6) && state.set(171, 1));
    assert(state.set(207, 14) && state.set(208, 2) && state.set(209, 3));
    assert(state.set(206, 1));
    auto p = state.plan(true);
    assert(p.src_rgb == 0x0302 && p.dst_rgb == 0x0303 && p.src_alpha == 0x8003 &&
           p.dst_alpha == 1 && p.rgb_op == 0x8006 && p.alpha_op == 0x800b);
    assert(!state.set(207, 16) && !state.set(208, 11) && !state.set(209, 8));
    p = state.plan(true);
    assert(p.src_alpha == 0x8003 && p.dst_alpha == 1 && p.alpha_op == 0x800b);
    assert(state.set(206, 0));
    p = state.plan(true);
    assert(p.src_alpha == p.src_rgb && p.dst_alpha == p.dst_rgb && p.alpha_op == p.rgb_op);
    assert(state.set(206, 1));
    assert(state.plan(true).src_alpha == 0x8003); // stored separate alpha survives disable
}

struct RecordingGl {
    std::array<bool, 5> enabled{};
    bool depth_write = false;
    uint32_t depth_func = 0, front = 0, cull = 0;
    std::array<uint32_t, 4> factors{};
    std::array<uint32_t, 2> equations{};
    std::array<float, 4> color{};
    std::array<uint32_t, 4> masks{};
    struct Face {
        uint32_t func = 0, mask = 0, write = 0;
        int ref = -1;
        std::array<uint32_t, 3> ops{};
    } faces[2];

    void toggle(uint32_t cap, bool value) {
        const uint32_t caps[] = {0x0b71, 0x0be2, 0x0b44, 0x0b90, 0x0c11};
        for (unsigned i = 0; i < 5; ++i)
            if (caps[i] == cap) {
                enabled[i] = value;
                return;
            }
        assert(false);
    }
    void Enable(uint32_t cap) {
        toggle(cap, true);
    }
    void Disable(uint32_t cap) {
        toggle(cap, false);
    }
    void DepthMask(bool v) {
        depth_write = v;
    }
    void DepthFunc(uint32_t v) {
        depth_func = v;
    }
    void BlendFuncSeparate(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        factors = {a, b, c, d};
    }
    void BlendEquationSeparate(uint32_t a, uint32_t b) {
        equations = {a, b};
    }
    void BlendColor(float r, float g, float b, float a) {
        color = {r, g, b, a};
    }
    void FrontFace(uint32_t v) {
        front = v;
    }
    void CullFace(uint32_t v) {
        cull = v;
    }
    Face &face(uint32_t v) {
        assert(v == 0x0404 || v == 0x0405);
        return faces[v == 0x0404 ? 0 : 1];
    }
    void StencilFuncSeparate(uint32_t f, uint32_t func, int ref, uint32_t mask) {
        auto &s = face(f);
        s.func = func;
        s.ref = ref;
        s.mask = mask;
    }
    void StencilOpSeparate(uint32_t f, uint32_t fail, uint32_t zfail, uint32_t pass) {
        face(f).ops = {fail, zfail, pass};
    }
    void StencilMaskSeparate(uint32_t f, uint32_t m) {
        face(f).write = m;
    }
    void ColorMaski(uint32_t i, bool r, bool g, bool b, bool a) {
        assert(i < masks.size());
        masks[i] = unsigned(r) | unsigned(g) << 1 | unsigned(b) << 2 | unsigned(a) << 3;
    }
};

static void apply() {
    RenderState state(true);
    assert(state.set(14, 0) && state.set(23, 5) && state.set(27, 1));
    assert(state.set(19, 14) && state.set(20, 15) && state.set(171, 2));
    assert(state.set(193, 0x80402010));
    assert(state.set(52, 1) && state.set(53, 3) && state.set(54, 7) && state.set(55, 4));
    assert(state.set(56, 3) && state.set(57, 91) && state.set(58, 0x1234) &&
           state.set(59, 0xff00ff0f));
    assert(state.set(57, 0x1234) && state.plan(true).stencil_ref == 0x34);
    assert(state.set(57, 91));
    assert(state.set(185, 1) && state.set(186, 8) && state.set(187, 5) && state.set(188, 6) &&
           state.set(189, 6));
    assert(state.set(174, 1));
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t rs = i ? i + 189 : 168;
        for (uint32_t m = 0; m < 16; ++m) {
            assert(state.set(rs, m));
            assert(state.plan(true).color_mask[i] == m);
        }
        assert(state.set(rs, 1u << i));
        assert(!state.set(rs, 16));
    }
    for (bool orientation : {false, true}) {
        for (uint32_t mode = 1; mode <= 3; ++mode) {
            assert(state.set(22, mode));
            const auto p = state.plan(orientation);
            assert(p.front_face == (orientation ? 0x0900u : 0x0901u));
            assert(p.cull == (mode != 1));
            assert(p.cull_face == (mode == 2 ? 0x0404u : 0x0405u));
        }
    }
    assert(state.set(22, 2) && !state.set(22, 0));
    RecordingGl gl;
    d3d9_gl::apply_draw_state(gl, state.plan(false));
    assert((gl.enabled == std::array<bool, 5>{true, true, true, true, true}));
    assert(!gl.depth_write && gl.depth_func == 0x0204 && gl.front == 0x0901 && gl.cull == 0x0404);
    assert((gl.factors == std::array<uint32_t, 4>{0x8001, 0x8002, 0x8003, 0x8004}));
    assert((gl.equations == std::array<uint32_t, 2>{0x800a, 0x800a}));
    assert((gl.color == std::array<float, 4>{64 / 255.f, 32 / 255.f, 16 / 255.f, 128 / 255.f}));
    assert((gl.masks == std::array<uint32_t, 4>{1, 2, 4, 8}));
    for (const auto &f : gl.faces)
        assert(f.ref == 91 && f.mask == 0x34 && f.write == 0x0f);
    assert(gl.faces[0].func == 0x0202 && gl.faces[1].func == 0x0205);
    assert((gl.faces[0].ops == std::array<uint32_t, 3>{0x1e01, 0x8507, 0x1e02}));
    assert((gl.faces[1].ops == std::array<uint32_t, 3>{0x8508, 0x1e03, 0x150a}));
    assert(state.set(185, 0));
    d3d9_gl::apply_draw_state(gl, state.plan(true));
    assert(gl.faces[1].func == gl.faces[0].func && gl.faces[1].ops == gl.faces[0].ops);
    assert(state.set(22, 1));
    d3d9_gl::apply_draw_state(gl, state.plan(true));
    assert(!gl.enabled[2]);

    // Reapply a fresh device's default state after deliberately different
    // state, verifying that disabled features and masks cannot leak.
    RenderState defaults(false);
    d3d9_gl::apply_draw_state(gl, defaults.plan(true));
    assert((gl.enabled == std::array<bool, 5>{false, false, true, false, false}));
    assert(gl.depth_write && gl.depth_func == 0x0203 && gl.front == 0x0900 && gl.cull == 0x0405);
    assert((gl.factors == std::array<uint32_t, 4>{1, 0, 1, 0}));
    assert((gl.equations == std::array<uint32_t, 2>{0x8006, 0x8006}));
    assert((gl.color == std::array<float, 4>{1, 1, 1, 1}));
    assert((gl.masks == std::array<uint32_t, 4>{15, 15, 15, 15}));
    for (const auto &f : gl.faces) {
        assert(f.func == 0x0207 && f.ref == 0 && f.mask == 255 && f.write == 255);
        assert((f.ops == std::array<uint32_t, 3>{0x1e00, 0x1e00, 0x1e00}));
    }
}

namespace {
enum class Code { Ok, Failed };
struct Status {
    Code code = Code::Ok;
};
struct LiveDevice {
    struct Value {
        Status status{};
        uint32_t value = 0;
    };
    struct Viewport {
        uint32_t x, y, width, height;
        float min_z, max_z;
    };
    struct VP {
        Status status{};
        Viewport viewport;
    };
    struct Scissor {
        Status status{};
        int32_t left, top, right, bottom;
    };
    std::array<uint32_t, 210> state{};
    uint32_t failed = UINT32_MAX;
    VP vp{{}, {4, 3, 10, 5, 0.1f, 0.9f}};
    Scissor rect{{}, -5, 2, 20, 20};
    LiveDevice() {
        for (auto id : {14, 16, 20, 25, 53, 54, 55, 136, 171, 186, 187, 188, 208, 209})
            state[id] = 1;
        state[19] = state[9] = state[207] = 2;
        state[8] = state[22] = 3;
        state[23] = 4;
        state[56] = state[189] = 8;
        state[58] = state[59] = state[162] = state[193] = UINT32_MAX;
        state[168] = state[190] = state[191] = state[192] = 15;
        state[154] = state[178] = state[179] = 0x3f800000;
    }
    Value render_state(uint32_t id) const {
        return {{id == failed ? Code::Failed : Code::Ok}, state.at(id)};
    }
    VP viewport() const {
        return vp;
    }
    Scissor scissor() const {
        return rect;
    }
};

void live_capture() {
    using namespace d3d9_gl;
    LiveDevice dev;
    RasterPlan p;
    dev.state[7] = 1;
    dev.state[174] = 5; // noncanonical but valid D3D BOOL
    dev.state[27] = UINT32_MAX;
    dev.state[168] = 3;
    assert(capture_raster(dev, 4, false, 16, 12, p).status == RasterStatus::ok);
    assert(p.draw.depth && p.draw.blend && p.draw.scissor && p.draw.front_face == 0x0901);
    assert(p.left == 0 && p.top == 2 && p.right == 16 && p.bottom == 12);
    assert(p.x == 4 && p.y == 3 && p.width == 10 && p.height == 5);
    assert(p.draw.color_mask[0] == 3);
    dev.state[27] = 0; // effect/state-block changes appear on next capture
    dev.state[168] = 15;
    dev.rect = {{}, -100, 30, -10, 40};
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::ok);
    assert(!p.draw.blend && p.draw.color_mask[0] == 15 && p.draw.front_face == 0x0900);
    assert(p.left == 0 && p.right == 0 && p.top == 12 && p.bottom == 12);
    dev.state[7] = 2;
    auto r = capture_raster(dev, 4, true, 16, 12, p);
    assert(r.status == RasterStatus::unsupported_state && r.state == 7 && r.value == 2);
    assert(p.draw.depth && p.top == 12); // no partial publication
    dev.state[7] = 1;
    dev.failed = 53;
    assert(capture_raster(dev, 4, true, 16, 12, p).state == 53);
    dev.failed = UINT32_MAX;
    dev.state[15] = 1;
    dev.state[24] = 73;
    dev.state[25] = 7;
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::ok);
    assert(p.draw.alpha_test && p.draw.alpha_ref == 73 && p.draw.alpha_func == 0x0206);
    for (auto id : {28u, 152u, 194u, 205u}) {
        dev.state[id] = 1;
        r = capture_raster(dev, 4, true, 16, 12, p);
        assert(r.status == RasterStatus::unsupported_state && r.state == id);
        dev.state[id] = 0;
    }
    dev.state[175] = 0x40000000u; // 2.0f
    dev.state[195] = 0x3a83126fu; // 0.001f
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::ok);
    assert(p.draw.slope_scale_depth_bias == 2.f && p.draw.depth_bias > 0.0009f &&
           p.draw.depth_bias < 0.0011f);
    dev.state[175] = 0x7fc00000u; // NaN rejected
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::unsupported_state);
    dev.state[175] = 0x80000000u;
    dev.state[195] = 0;
    dev.state[157] = 1;
    assert(capture_raster(dev, 1, true, 16, 12, p).state == 157);
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::ok);
    dev.vp.viewport.x = UINT32_MAX;
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::invalid_viewport);
    dev.vp.viewport.x = 4;
    dev.vp.viewport.min_z = std::numeric_limits<float>::quiet_NaN();
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::invalid_viewport);
    dev.vp.viewport.min_z = 0;
    dev.rect = {{}, 5, 0, 4, 2};
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::invalid_scissor);
    dev.state[174] = 0;
    dev.rect.status.code = Code::Failed; // disabled scissor doesn't read the rectangle
    assert(capture_raster(dev, 4, true, 16, 12, p).status == RasterStatus::ok);
    assert(!p.draw.scissor && p.right == 16 && p.bottom == 12);
}
} // namespace

int main() {
    enums();
    depth_bias_scales_follow_d3d9_depth_formats();
    factors();
    apply();
    live_capture();
    std::puts("D3D9 GL state translation and recording adapter PASS");
}
