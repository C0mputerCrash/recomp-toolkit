#include "../../d3d9-deko/raster_bindings.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

using namespace d3d9_deko;

int main() {
    const d3d9_gl::RasterPlan base{};
    assert(changed_raster_bindings(base, base) == 0);
    auto check = [&](auto change, unsigned expected) {
        auto modified = base;
        change(modified);
        assert(changed_raster_bindings(base, modified) == expected);
        assert(changed_raster_bindings(modified, base) == expected);
    };
    check([](auto &r) { ++r.x; }, viewport_binding);
    check([](auto &r) { r.max_z = .5f; }, viewport_binding);
    check([](auto &r) { ++r.right; }, scissor_binding);
    check([](auto &r) { r.draw.cull = !r.draw.cull; }, rasterizer_binding);
    check([](auto &r) { r.draw.depth_bias = 1; }, rasterizer_binding);
    check([](auto &r) { r.draw.slope_scale_depth_bias = 1; }, rasterizer_binding);
    check([](auto &r) { r.draw.blend = !r.draw.blend; }, color_binding);
    check([](auto &r) { r.draw.color_mask[3] = 0; }, color_mask_binding);
    check([](auto &r) { ++r.draw.src_rgb; }, blend_binding);
    check([](auto &r) { ++r.draw.dst_alpha; }, blend_binding);
    check([](auto &r) { ++r.draw.alpha_op; }, blend_binding);
    check([](auto &r) { r.draw.blend_color[2] = .25f; }, blend_color_binding);
    check([](auto &r) { r.draw.depth = !r.draw.depth; }, depth_stencil_binding);
    check([](auto &r) { ++r.draw.depth_func; }, depth_stencil_binding);
    check([](auto &r) { ++r.draw.front_stencil.zfail; }, depth_stencil_binding);
    check([](auto &r) { ++r.draw.back_stencil.pass; }, depth_stencil_binding);
    check([](auto &r) { ++r.draw.stencil_ref; }, stencil_ref_binding);
    check([](auto &r) { --r.draw.stencil_read_mask; }, stencil_ref_binding);
    check([](auto &r) { --r.draw.stencil_write_mask; }, stencil_ref_binding);
    check(
        [](auto &r) {
            ++r.x;
            ++r.draw.src_rgb;
        },
        viewport_binding | blend_binding);
    // Shader-only state has no corresponding fixed-function binding.
    check([](auto &r) { r.draw.alpha_test = !r.draw.alpha_test; }, 0);
}
