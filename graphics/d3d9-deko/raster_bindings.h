#pragma once

#include "../d3d9-gl/live_raster.h"
#include <tuple>

namespace d3d9_deko {
// Each bit covers one independently emitted deko3d state command or group.
enum RasterBinding : unsigned {
    viewport_binding = 1u << 0,
    scissor_binding = 1u << 1,
    rasterizer_binding = 1u << 2,
    color_binding = 1u << 3,
    color_mask_binding = 1u << 4,
    blend_binding = 1u << 5,
    blend_color_binding = 1u << 6,
    depth_stencil_binding = 1u << 7,
    stencil_ref_binding = 1u << 8,
    all_raster_bindings = (1u << 9) - 1,
};

inline bool same_face(const d3d9_gl::StencilFace &a, const d3d9_gl::StencilFace &b) {
    return std::tie(a.func, a.fail, a.zfail, a.pass) == std::tie(b.func, b.fail, b.zfail, b.pass);
}

inline unsigned changed_raster_bindings(const d3d9_gl::RasterPlan &a,
                                        const d3d9_gl::RasterPlan &b) {
    const auto &x = a.draw;
    const auto &y = b.draw;
    unsigned mask = 0;
    if (std::tie(a.x, a.y, a.width, a.height, a.min_z, a.max_z) !=
        std::tie(b.x, b.y, b.width, b.height, b.min_z, b.max_z))
        mask |= viewport_binding;
    if (std::tie(a.left, a.top, a.right, a.bottom) != std::tie(b.left, b.top, b.right, b.bottom))
        mask |= scissor_binding;
    if (std::tie(x.cull, x.front_face, x.cull_face, x.depth_bias, x.slope_scale_depth_bias) !=
        std::tie(y.cull, y.front_face, y.cull_face, y.depth_bias, y.slope_scale_depth_bias))
        mask |= rasterizer_binding;
    if (x.blend != y.blend)
        mask |= color_binding;
    if (x.color_mask != y.color_mask)
        mask |= color_mask_binding;
    if (std::tie(x.src_rgb, x.dst_rgb, x.src_alpha, x.dst_alpha, x.rgb_op, x.alpha_op) !=
        std::tie(y.src_rgb, y.dst_rgb, y.src_alpha, y.dst_alpha, y.rgb_op, y.alpha_op))
        mask |= blend_binding;
    if (x.blend_color != y.blend_color)
        mask |= blend_color_binding;
    if (std::tie(x.depth, x.depth_write, x.depth_func, x.stencil) !=
            std::tie(y.depth, y.depth_write, y.depth_func, y.stencil) ||
        !same_face(x.front_stencil, y.front_stencil) || !same_face(x.back_stencil, y.back_stencil))
        mask |= depth_stencil_binding;
    if (std::tie(x.stencil_ref, x.stencil_read_mask, x.stencil_write_mask) !=
        std::tie(y.stencil_ref, y.stencil_read_mask, y.stencil_write_mask))
        mask |= stencil_ref_binding;
    return mask;
}
} // namespace d3d9_deko
