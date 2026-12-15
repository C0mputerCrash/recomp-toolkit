#include "../live_raster.h"
#include "../render_target_cache.h"
#include "../wgl_context.h"

#include <cmath>
#include <cstdio>
#include <string>

namespace {

void *resolve(void *context, const char *name) {
    return static_cast<d3d9_gl::WglContext *>(context)->proc_address(name);
}

using ReadPixels = void(__stdcall *)(int, int, int, int, unsigned int, unsigned int, void *);
using GetError = unsigned int(__stdcall *)(void);
using ReadBuffer = void(__stdcall *)(unsigned int);

constexpr unsigned int gl_rgba = 0x1908;
constexpr unsigned int gl_unsigned_byte = 0x1401;
constexpr unsigned int gl_no_error = 0;
constexpr unsigned int gl_texture_2d = 0x0de1;
constexpr unsigned int gl_rgba8 = 0x8058;
constexpr unsigned int gl_color_attachment1 = 0x8ce1;
constexpr unsigned int gl_color_attachment7 = 0x8ce7;

} // namespace

int main() {
    d3d9_gl::WglContext context;
    std::string error;
    if (!context.initialize(error)) {
        std::fprintf(stderr, "WGL setup failed: %s\n", error.c_str());
        return 77;
    }
    d3d9_gl::RenderTargetApi api{};
    if (!d3d9_gl::load_render_target_api(resolve, &context, api, error)) {
        std::fprintf(stderr, "OpenGL entrypoint loading failed: %s\n", error.c_str());
        return 1;
    }
    const auto read_pixels = reinterpret_cast<ReadPixels>(context.proc_address("glReadPixels"));
    const auto get_error = reinterpret_cast<GetError>(context.proc_address("glGetError"));
    const auto read_buffer = reinterpret_cast<ReadBuffer>(context.proc_address("glReadBuffer"));
    if (!read_pixels || !get_error || !read_buffer) {
        std::fprintf(stderr, "OpenGL readback entrypoints are unavailable\n");
        return 1;
    }

    d3d9_gl::RenderTarget target(api);
    if (target.create(16, 8, 21, 75) != d3d9_gl::RenderTargetStatus::ok ||
        target.bind() != d3d9_gl::RenderTargetStatus::ok ||
        target.set_viewport(0, 0, 16, 8, 0.f, 1.f) != d3d9_gl::RenderTargetStatus::ok ||
        target.set_scissor(0, 0, 16, 8, true) != d3d9_gl::RenderTargetStatus::ok ||
        target.set_scissor(0, 0, 16, 8, false) != d3d9_gl::RenderTargetStatus::ok ||
        target.clear(7, 0xff336699, 0.5f, 3, 0xf, true, 0xff) != d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "OpenGL target creation or clear failed\n");
        return 2;
    }
    unsigned char pixel[4]{};
    read_pixels(0, 0, 1, 1, gl_rgba, gl_unsigned_byte, pixel);
    if (pixel[0] != 0x33 || pixel[1] != 0x66 || pixel[2] != 0x99 || pixel[3] != 0xff ||
        get_error() != gl_no_error) {
        std::fprintf(stderr, "OpenGL framebuffer clear/readback mismatch: %u,%u,%u,%u\n", pixel[0],
                     pixel[1], pixel[2], pixel[3]);
        return 3;
    }
    d3d9_gl::RtUInt second_color = 0;
    api.gen_textures(1, &second_color);
    api.bind_texture(gl_texture_2d, second_color);
    api.tex_image_2d(gl_texture_2d, 0, gl_rgba8, 16, 8, 0, gl_rgba, gl_unsigned_byte, nullptr);
    if (target.attach_color(1, second_color, 16, 8, 22) != d3d9_gl::RenderTargetStatus::ok ||
        target.color_attachment_count() != 2 || target.bind() != d3d9_gl::RenderTargetStatus::ok ||
        target.clear(1, 0xff336699, 0.5f, 3, 0xf, true, 0xff) != d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "OpenGL MRT attachment or clear failed\n");
        return 4;
    }
    read_buffer(gl_color_attachment1);
    unsigned char second_pixel[4]{};
    read_pixels(0, 0, 1, 1, gl_rgba, gl_unsigned_byte, second_pixel);
    if (second_pixel[0] != 0x33 || second_pixel[1] != 0x66 || second_pixel[2] != 0x99 ||
        second_pixel[3] != 0xff || get_error() != gl_no_error) {
        std::fprintf(stderr, "OpenGL MRT clear/readback mismatch: %u,%u,%u,%u\n", second_pixel[0],
                     second_pixel[1], second_pixel[2], second_pixel[3]);
        return 5;
    }
    std::array<d3d9_gl::RtUInt, 6> additional_colors{};
    api.gen_textures(static_cast<d3d9_gl::RtSize>(additional_colors.size()),
                     additional_colors.data());
    for (size_t offset = 0; offset < additional_colors.size(); ++offset) {
        api.bind_texture(gl_texture_2d, additional_colors[offset]);
        api.tex_image_2d(gl_texture_2d, 0, gl_rgba8, 16, 8, 0, gl_rgba, gl_unsigned_byte, nullptr);
        if (target.attach_color(static_cast<uint32_t>(offset + 2), additional_colors[offset], 16, 8,
                                21) != d3d9_gl::RenderTargetStatus::ok) {
            std::fprintf(stderr, "OpenGL MRT attachment %zu failed\n", offset + 2);
            return 6;
        }
    }
    if (target.color_attachment_count() != 8 || target.bind() != d3d9_gl::RenderTargetStatus::ok ||
        target.clear(1, 0xff336699, 0.5f, 3, 0xf, true, 0xff) != d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "OpenGL eight-target MRT clear failed\n");
        return 6;
    }
    read_buffer(gl_color_attachment7);
    unsigned char last_pixel[4]{};
    read_pixels(0, 0, 1, 1, gl_rgba, gl_unsigned_byte, last_pixel);
    if (last_pixel[0] != 0x33 || last_pixel[1] != 0x66 || last_pixel[2] != 0x99 ||
        last_pixel[3] != 0xff || get_error() != gl_no_error) {
        std::fprintf(stderr, "OpenGL attachment 7 clear/readback mismatch: %u,%u,%u,%u\n",
                     last_pixel[0], last_pixel[1], last_pixel[2], last_pixel[3]);
        return 6;
    }
    // Deliberately install draw state that would suppress/clamp a raw glClear.
    // D3D9 clear must ignore it and clip against its own viewport and rectangles.
    api.color_mask_i(0, 0, 1, 0, 1);
    api.color_mask_i(1, 1, 0, 1, 0);
    api.depth_mask(0);
    api.stencil_mask_separate(0x0404, 0x12);
    api.stencil_mask_separate(0x0405, 0x34);
    api.scissor(0, 0, 1, 1);
    api.enable(0x0c11);
    const d3d9_gl::ClearViewport viewport{2, 1, 10, 6};
    const d3d9_gl::ClearRect rect{-1, -2, 5, 3};
    if (target.clear_d3d9(7, 0x80402010, 0.25f, 0x5a, viewport, &rect, 1) !=
        d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "D3D9 rectangle clear failed\n");
        return 7;
    }
    const auto pixel_matches = [&](int x, int y, bool changed, bool x8) {
        unsigned char color[4]{}, stencil = 0;
        float depth = 0;
        read_pixels(x, y, 1, 1, gl_rgba, gl_unsigned_byte, color);
        read_pixels(x, y, 1, 1, 0x1902, 0x1406, &depth);             // DEPTH_COMPONENT / FLOAT
        read_pixels(x, y, 1, 1, 0x1901, gl_unsigned_byte, &stencil); // STENCIL_INDEX
        return color[0] == (changed ? 0x40 : 0x33) && color[1] == (changed ? 0x20 : 0x66) &&
               color[2] == (changed ? 0x10 : 0x99) && color[3] == (changed && !x8 ? 0x80 : 0xff) &&
               std::fabs(depth - (changed ? 0.25f : 0.5f)) < 0.0001f &&
               stencil == (changed ? 0x5a : 3) && get_error() == gl_no_error;
    };
    const auto check_attachment = [&](unsigned int attachment, bool x8) {
        read_buffer(attachment);
        return pixel_matches(3, 6, true, x8) && pixel_matches(3, 1, false, x8) &&
               pixel_matches(0, 6, false, x8) && pixel_matches(5, 6, false, x8);
    };
    if (!check_attachment(0x8ce0, false) || !check_attachment(0x8ce1, true) ||
        !check_attachment(gl_color_attachment7, false)) {
        std::fprintf(stderr, "D3D9 rectangle clear pixel/depth/stencil mismatch\n");
        return 8;
    }
    d3d9_gl::RtBoolean color_mask[4]{}, second_mask[4]{}, depth_mask = 1;
    d3d9_gl::RtInt box[4]{}, front = 0, back = 0;
    api.get_boolean_i_v(0x0c23, 0, color_mask);
    api.get_boolean_i_v(0x0c23, 1, second_mask);
    api.get_boolean_v(0x0b72, &depth_mask);
    api.get_integer_v(0x0c10, box);
    api.get_integer_v(0x0b98, &front);
    api.get_integer_v(0x8ca5, &back);
    if (color_mask[0] || !color_mask[1] || color_mask[2] || !color_mask[3] || depth_mask ||
        !second_mask[0] || second_mask[1] || !second_mask[2] || second_mask[3] ||
        !api.is_enabled(0x0c11) || box[0] || box[1] || box[2] != 1 || box[3] != 1 ||
        front != 0x12 || back != 0x34 || get_error() != gl_no_error) {
        std::fprintf(stderr, "D3D9 rectangle clear did not restore draw state\n");
        return 7;
    }
    if (target.blit_to_default(16, 8) != d3d9_gl::RenderTargetStatus::ok ||
        get_error() != gl_no_error) {
        std::fprintf(stderr, "OpenGL framebuffer blit failed\n");
        return 6;
    }
    if (!api.is_enabled(0x0c11) || target.bind() != d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "Blit did not restore scissor enable\n");
        return 9;
    }
    d3d9_gl::RtInt previous_read = 0;
    api.get_integer_v(0x0c02, &previous_read);
    if (previous_read != int(gl_color_attachment7) || get_error() != gl_no_error) {
        std::fprintf(stderr, "Blit did not restore MRT read-buffer selection\n");
        return 10;
    }
    read_buffer(0x8ce0);
    for (uint32_t index = 1; index < 8; ++index)
        if (target.attach_color(index, 0, 16, 8, 21) != d3d9_gl::RenderTargetStatus::ok) {
            std::fprintf(stderr, "OpenGL MRT detach %u failed\n", index);
            return 6;
        }
    api.delete_textures(1, &second_color);
    api.delete_textures(static_cast<d3d9_gl::RtSize>(additional_colors.size()),
                        additional_colors.data());
    d3d9_gl::RenderTarget destination(api);
    const d3d9_gl::ClearViewport source_viewport{0, 0, 16, 8};
    const d3d9_gl::ClearViewport destination_viewport{0, 0, 32, 16};
    if (destination.create(32, 16, 21, 0) != d3d9_gl::RenderTargetStatus::ok ||
        target.bind() != d3d9_gl::RenderTargetStatus::ok ||
        target.clear_d3d9(1, 0xff336699, 1.f, 0, source_viewport, nullptr, 0) !=
            d3d9_gl::RenderTargetStatus::ok ||
        destination.bind() != d3d9_gl::RenderTargetStatus::ok ||
        destination.clear_d3d9(1, 0xff000000, 1.f, 0, destination_viewport, nullptr, 0) !=
            d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "D3D9 StretchRect source/destination setup failed\n");
        return 12;
    }
    const d3d9_gl::ClearRect source_rect{4, 2, 12, 6};
    const d3d9_gl::ClearRect destination_rect{8, 4, 24, 12};
    if (target.blit_to(destination, &source_rect, &destination_rect, true) !=
            d3d9_gl::RenderTargetStatus::ok ||
        !api.is_enabled(0x0c11) || destination.bind() != d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "D3D9 StretchRect GL blit or scissor restoration failed\n");
        return 13;
    }
    unsigned char blit_pixel[4]{}, untouched_pixel[4]{};
    read_pixels(16, 8, 1, 1, gl_rgba, gl_unsigned_byte, blit_pixel);
    read_pixels(2, 2, 1, 1, gl_rgba, gl_unsigned_byte, untouched_pixel);
    if (blit_pixel[0] != 0x33 || blit_pixel[1] != 0x66 || blit_pixel[2] != 0x99 ||
        blit_pixel[3] != 0xff || untouched_pixel[0] || untouched_pixel[1] || untouched_pixel[2] ||
        untouched_pixel[3] != 0xff || get_error() != gl_no_error) {
        std::fprintf(stderr, "D3D9 StretchRect scaled rectangle pixels mismatch\n");
        return 14;
    }
    d3d9_gl::RasterApi raster_api;
    if (!d3d9_gl::load_raster_api(resolve, &context, raster_api, error)) {
        std::fprintf(stderr, "Raster resolver failed: %s\n", error.c_str());
        return 11;
    }
    d3d9_gl::RasterPlan raster;
    raster.target_width = 16;
    raster.target_height = 8;
    raster.x = 2;
    raster.y = 1;
    raster.width = 10;
    raster.height = 6;
    raster.left = 3;
    raster.top = 2;
    raster.right = 8;
    raster.bottom = 5;
    raster.draw.depth = true;
    raster.draw.depth_write = false;
    raster.draw.scissor = true;
    raster.draw.stencil = true;
    raster.draw.stencil_ref = 17;
    raster.draw.color_mask = {5, 10, 15, 15};
    if (d3d9_gl::apply_raster(raster_api, target, raster).status != d3d9_gl::RasterStatus::ok)
        return 12;
    d3d9_gl::RtInt vp[4]{};
    api.get_integer_v(0x0ba2, vp);
    api.get_integer_v(0x0c10, box);
    api.get_boolean_i_v(0x0c23, 0, color_mask);
    api.get_boolean_i_v(0x0c23, 1, second_mask);
    api.get_boolean_v(0x0b72, &depth_mask);
    if (vp[0] != 2 || vp[1] != 1 || vp[2] != 10 || vp[3] != 6 || box[0] != 3 || box[1] != 3 ||
        box[2] != 5 || box[3] != 3 || !api.is_enabled(0x0c11) || !api.is_enabled(0x0b71) ||
        !api.is_enabled(0x0b90) || depth_mask || !color_mask[0] || color_mask[1] ||
        !color_mask[2] || color_mask[3] || second_mask[0] || !second_mask[1] || second_mask[2] ||
        !second_mask[3] || get_error() != gl_no_error)
        return 13;
    raster.target_height = 9;
    if (d3d9_gl::apply_raster(raster_api, target, raster).status !=
        d3d9_gl::RasterStatus::incompatible_target)
        return 14;
    raster.target_height = 8;
    raster.draw = {};
    if (d3d9_gl::apply_raster(raster_api, target, raster).status != d3d9_gl::RasterStatus::ok ||
        api.is_enabled(0x0c11) || api.is_enabled(0x0b71) || api.is_enabled(0x0b90))
        return 15;
    api.get_boolean_i_v(0x0c23, 1, second_mask);
    api.get_boolean_v(0x0b72, &depth_mask);
    if (!second_mask[0] || !second_mask[1] || !second_mask[2] || !second_mask[3] || !depth_mask ||
        get_error() != gl_no_error)
        return 16;
    target.release();
    api.delete_textures(1, &second_color);
    d3d9_gl::RenderTarget color_only(api);
    if (color_only.create(16, 8, 21, 0) != d3d9_gl::RenderTargetStatus::ok)
        return 17;
    raster.draw.depth = true;
    raster.draw.depth_write = true;
    raster.draw.stencil = true;
    if (d3d9_gl::apply_raster(raster_api, color_only, raster).status != d3d9_gl::RasterStatus::ok ||
        api.is_enabled(0x0b71) || api.is_enabled(0x0b90))
        return 18;
    color_only.release();

    d3d9_gl::RenderTargetCache target_cache(api);
    const d3d9_gl::D3d9ColorView rgb565_view{101, 201, 3, 0, 0, 23, 16, 8, 1, 1, 0, false};
    const auto rgb565 = target_cache.resolve(rgb565_view, {});
    if (rgb565.status != d3d9_gl::RenderTargetCacheStatus::ok || !rgb565.target ||
        rgb565.target->bind() != d3d9_gl::RenderTargetStatus::ok ||
        rgb565.target->clear_d3d9(1, 0xff336699, 0, 0, {0, 0, 16, 8}, nullptr, 0) !=
            d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "OpenGL R5G6B5 target creation or clear failed (status=%u)\n",
                     unsigned(rgb565.status));
        return 19;
    }
    unsigned char rgb565_pixel[4]{};
    read_pixels(0, 0, 1, 1, gl_rgba, gl_unsigned_byte, rgb565_pixel);
    const auto close_to = [](unsigned char value, int expected) {
        return std::abs(int(value) - expected) <= 5;
    };
    uint32_t cache_gl_error = 0;
    if (!close_to(rgb565_pixel[0], 0x33) || !close_to(rgb565_pixel[1], 0x66) ||
        !close_to(rgb565_pixel[2], 0x99) || rgb565_pixel[3] != 0xff || get_error() != gl_no_error) {
        std::fprintf(stderr, "OpenGL R5G6B5 target readback/cleanup mismatch: %u,%u,%u,%u\n",
                     rgb565_pixel[0], rgb565_pixel[1], rgb565_pixel[2], rgb565_pixel[3]);
        return 20;
    }
    // ColorFill must work on an unbound destination surface, ignoring the
    // last viewport and draw-time masks/scissor, without touching its siblings.
    const d3d9_gl::D3d9ColorView fill_view{103, 203, 3, 0, 0, 22, 16, 8, 1, 1, 0, false};
    const auto fill = target_cache.resolve(fill_view, {});
    if (fill.status != d3d9_gl::RenderTargetCacheStatus::ok || !fill.target ||
        fill.target->color_fill(0x00112233, nullptr) != d3d9_gl::RenderTargetStatus::ok ||
        fill.target->set_viewport(10, 4, 2, 2, 0, 1) != d3d9_gl::RenderTargetStatus::ok)
        return 23;
    api.color_mask_i(0, 0, 1, 0, 0);
    api.scissor(10, 4, 1, 1);
    api.enable(0x0c11);
    const d3d9_gl::ClearRect fill_rect{-3, 1, 4, 3};
    if (fill.target->color_fill(0x004080c0, &fill_rect) != d3d9_gl::RenderTargetStatus::ok)
        return 24;
    unsigned char inside[4]{}, outside[4]{};
    read_pixels(0, 6, 1, 1, gl_rgba, gl_unsigned_byte, inside);
    read_pixels(4, 6, 1, 1, gl_rgba, gl_unsigned_byte, outside);
    api.get_boolean_i_v(0x0c23, 0, color_mask);
    api.get_integer_v(0x0c10, box);
    if (inside[0] != 0x40 || inside[1] != 0x80 || inside[2] != 0xc0 || inside[3] != 0xff ||
        outside[0] != 0x11 || outside[1] != 0x22 || outside[2] != 0x33 || outside[3] != 0xff ||
        color_mask[0] || !color_mask[1] || color_mask[2] || color_mask[3] ||
        !api.is_enabled(0x0c11) || box[0] != 10 || box[1] != 4 || box[2] != 1 || box[3] != 1 ||
        get_error() != gl_no_error)
        return 25;
    if (rgb565.target->bind() != d3d9_gl::RenderTargetStatus::ok)
        return 26;
    read_pixels(0, 0, 1, 1, gl_rgba, gl_unsigned_byte, rgb565_pixel);
    if (!close_to(rgb565_pixel[0], 0x33) || !close_to(rgb565_pixel[1], 0x66) ||
        !close_to(rgb565_pixel[2], 0x99) || get_error() != gl_no_error)
        return 27;
    const d3d9_gl::D3d9ColorView depth_color{102, 202, 3, 0, 0, 21, 16, 8, 1, 1, 0, false};
    const d3d9_gl::D3d9DepthView depth_view{302, 301, 75, 16, 8, 0, true};
    const auto depth_texture = target_cache.resolve(depth_color, depth_view);
    float depth_pixel = 0.f;
    if (depth_texture.status != d3d9_gl::RenderTargetCacheStatus::ok || !depth_texture.target ||
        !depth_texture.target->depth_texture() ||
        target_cache.texture(301) != depth_texture.target->depth_texture() ||
        depth_texture.target->bind() != d3d9_gl::RenderTargetStatus::ok ||
        depth_texture.target->clear_d3d9(2, 0, 0.375f, 0, {0, 0, 16, 8}, nullptr, 0) !=
            d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "OpenGL D24S8 sampled depth texture target failed (status=%u)\n",
                     unsigned(depth_texture.status));
        return 21;
    }
    read_pixels(0, 0, 1, 1, 0x1902, 0x1406, &depth_pixel);
    if (std::fabs(depth_pixel - 0.375f) > 0.0001f || get_error() != gl_no_error ||
        target_cache.shutdown(cache_gl_error) != d3d9_gl::RenderTargetCacheStatus::ok ||
        cache_gl_error) {
        std::fprintf(stderr, "OpenGL D24S8 depth texture readback/cleanup mismatch: %.6f\n",
                     depth_pixel);
        return 22;
    }
    std::printf("PASS WGL D3D9 color/depth targets, sampled depth texture, RGB565 cache, MRT, "
                "readback and blit\n");
    return 0;
}
