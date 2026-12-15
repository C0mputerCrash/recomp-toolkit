#include "../render_target.h"

#ifdef NDEBUG
#undef NDEBUG // Tests must run even in Release builds.
#endif
#include <cassert>
#include <array>
#include <vector>
#include <cmath>

namespace {

using namespace d3d9_gl;

#if defined(_WIN32)
#define TEST_APIENTRY __stdcall
#else
#define TEST_APIENTRY
#endif

struct Calls {
    RtUInt next = 1;
    RtUInt framebuffer = 0;
    RtEnum depth_internal = 0;
    RtInt color_internal = 0;
    RtEnum color_external = 0;
    RtEnum color_type = 0;
    RtEnum attachment = 0;
    RtEnum framebuffer_status = 0x8cd5;
    RtBitfield clear_mask = 0;
    float clear_rgba[4]{};
    double clear_z = -1;
    RtInt clear_s = -1;
    std::array<std::array<RtBoolean, 4>, 8> masks{};
    RtBoolean depth_mask = 0;
    RtUInt stencil_mask = 0, stencil_front = 0, stencil_back = 0;
    RtEnum read_buffer_value = 0x8ce0;
    std::vector<std::array<RtInt, 4>> clear_regions;
    struct ColorClear {
        RtInt slot;
        float alpha;
    };
    std::vector<ColorClear> color_clears;
    std::vector<std::array<RtInt, 4>> color_clear_regions;
    bool check_full_masks = false, fail_clear = false;
    RtEnum error = 0;
    RtInt blit_source_width = 0;
    RtInt blit_destination_width = 0;
    std::array<RtInt, 8> blit_rect{};
    RtEnum blit_filter = 0;
    RtUInt read_framebuffer = 0, draw_framebuffer = 0;
    RtSize draw_buffer_count = 0;
    RtEnum draw_buffer_values[8]{};
    RtInt viewport_values[4]{};
    double depth_range_values[2]{};
    std::array<RtInt, 4> scissor_values{};
    bool scissor_enabled = false;
    int created = 0;
    int deleted = 0;
} calls;

void TEST_APIENTRY gen_textures(RtSize n, RtUInt *textures) {
    for (RtSize i = 0; i < n; ++i)
        textures[i] = calls.next++;
    calls.created += n;
}
void TEST_APIENTRY delete_textures(RtSize n, const RtUInt *) {
    calls.deleted += n;
}
void TEST_APIENTRY bind_texture(RtEnum, RtUInt) {}
void TEST_APIENTRY tex_image_2d(RtEnum, RtInt, RtInt internal, RtSize, RtSize, RtInt,
                                RtEnum external, RtEnum type, const void *) {
    calls.color_internal = internal;
    calls.color_external = external;
    calls.color_type = type;
}
void TEST_APIENTRY tex_parameter_i(RtEnum, RtEnum, RtInt) {}
void TEST_APIENTRY gen_framebuffers(RtSize n, RtUInt *ids) {
    for (RtSize i = 0; i < n; ++i)
        ids[i] = calls.next++;
    calls.created += n;
}
void TEST_APIENTRY delete_framebuffers(RtSize n, const RtUInt *) {
    calls.deleted += n;
}
void TEST_APIENTRY bind_framebuffer(RtEnum target, RtUInt id) {
    calls.framebuffer = id;
    if (target == 0x8ca8 || target == 0x8d40)
        calls.read_framebuffer = id;
    if (target == 0x8ca9 || target == 0x8d40)
        calls.draw_framebuffer = id;
}
void TEST_APIENTRY framebuffer_texture_2d(RtEnum, RtEnum, RtEnum, RtUInt, RtInt) {}
RtEnum TEST_APIENTRY check_framebuffer_status(RtEnum) {
    return calls.framebuffer_status;
}
void TEST_APIENTRY gen_renderbuffers(RtSize n, RtUInt *ids) {
    for (RtSize i = 0; i < n; ++i)
        ids[i] = calls.next++;
    calls.created += n;
}
void TEST_APIENTRY delete_renderbuffers(RtSize n, const RtUInt *) {
    calls.deleted += n;
}
void TEST_APIENTRY bind_renderbuffer(RtEnum, RtUInt) {}
void TEST_APIENTRY renderbuffer_storage(RtEnum, RtEnum format, RtSize, RtSize) {
    calls.depth_internal = format;
}
void TEST_APIENTRY framebuffer_renderbuffer(RtEnum, RtEnum attachment, RtEnum, RtUInt) {
    calls.attachment = attachment;
}
void TEST_APIENTRY draw_buffers(RtSize count, const RtEnum *buffers) {
    calls.draw_buffer_count = count;
    for (RtSize i = 0; i < count; ++i)
        calls.draw_buffer_values[i] = buffers[i];
}
void TEST_APIENTRY viewport(RtInt x, RtInt y, RtSize width, RtSize height) {
    calls.viewport_values[0] = x;
    calls.viewport_values[1] = y;
    calls.viewport_values[2] = width;
    calls.viewport_values[3] = height;
}
void TEST_APIENTRY depth_range(double min_z, double max_z) {
    calls.depth_range_values[0] = min_z;
    calls.depth_range_values[1] = max_z;
}
void TEST_APIENTRY scissor(RtInt x, RtInt y, RtSize width, RtSize height) {
    calls.scissor_values[0] = x;
    calls.scissor_values[1] = y;
    calls.scissor_values[2] = width;
    calls.scissor_values[3] = height;
}
void TEST_APIENTRY enable(RtEnum) {
    calls.scissor_enabled = true;
}
void TEST_APIENTRY disable(RtEnum) {
    calls.scissor_enabled = false;
}
void TEST_APIENTRY clear_color(float r, float g, float b, float a) {
    calls.clear_rgba[0] = r;
    calls.clear_rgba[1] = g;
    calls.clear_rgba[2] = b;
    calls.clear_rgba[3] = a;
}
void TEST_APIENTRY clear_depth(double depth) {
    calls.clear_z = depth;
}
void TEST_APIENTRY clear_stencil(RtInt stencil) {
    calls.clear_s = stencil;
}
void TEST_APIENTRY color_mask(RtBoolean r, RtBoolean g, RtBoolean b, RtBoolean a) {
    for (auto &mask : calls.masks)
        mask = {r, g, b, a};
}
void TEST_APIENTRY depth_mask(RtBoolean enabled) {
    calls.depth_mask = enabled;
}
void TEST_APIENTRY stencil_mask_separate(RtEnum face, RtUInt mask) {
    calls.stencil_mask = mask;
    if (face == 0x0404)
        calls.stencil_front = mask;
    else {
        assert(face == 0x0405);
        calls.stencil_back = mask;
    }
}
void TEST_APIENTRY clear(RtBitfield mask) {
    calls.clear_mask = mask;
    if (calls.check_full_masks) {
        assert(calls.scissor_enabled && calls.depth_mask);
        assert(calls.stencil_front == 0xff && calls.stencil_back == 0xff);
        calls.clear_regions.push_back(calls.scissor_values);
    }
    if (calls.fail_clear)
        calls.error = 0x0502;
}
void TEST_APIENTRY blit_framebuffer(RtInt sx0, RtInt sy0, RtInt sx1, RtInt sy1, RtInt dx0,
                                    RtInt dy0, RtInt dx1, RtInt dy1, RtBitfield, RtEnum filter) {
    assert(!calls.scissor_enabled && calls.read_buffer_value == 0x8ce0);
    calls.blit_source_width = sx1;
    calls.blit_destination_width = dx1;
    calls.blit_rect = {sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1};
    calls.blit_filter = filter;
}

void TEST_APIENTRY get_boolean_v(RtEnum name, RtBoolean *out) {
    assert(name == 0x0b72);
    *out = calls.depth_mask;
}
void TEST_APIENTRY get_boolean_i_v(RtEnum name, RtUInt index, RtBoolean *out) {
    assert(name == 0x0c23 && index < calls.masks.size());
    for (size_t i = 0; i < 4; ++i)
        out[i] = calls.masks[index][i];
}
void TEST_APIENTRY get_integer_v(RtEnum name, RtInt *out) {
    if (name == 0x0c10) {
        for (size_t i = 0; i < 4; ++i)
            out[i] = calls.scissor_values[i];
    } else if (name == 0x0b98)
        *out = static_cast<RtInt>(calls.stencil_front);
    else if (name == 0x8ca5)
        *out = static_cast<RtInt>(calls.stencil_back);
    else {
        assert(name == 0x0c02);
        *out = static_cast<RtInt>(calls.read_buffer_value);
    }
}
RtBoolean TEST_APIENTRY is_enabled(RtEnum name) {
    assert(name == 0x0c11);
    return calls.scissor_enabled;
}
void TEST_APIENTRY color_mask_i(RtUInt index, RtBoolean r, RtBoolean g, RtBoolean b, RtBoolean a) {
    assert(index < calls.masks.size());
    calls.masks[index] = {r, g, b, a};
}
void TEST_APIENTRY clear_buffer_fv(RtEnum buffer, RtInt slot, const float *rgba) {
    assert(buffer == 0x1800 && slot >= 0 && size_t(slot) < calls.masks.size());
    assert(calls.scissor_enabled);
    assert((calls.masks[slot] == std::array<RtBoolean, 4>{1, 1, 1, 1}));
    calls.color_clears.push_back({slot, rgba[3]});
    calls.color_clear_regions.push_back(calls.scissor_values);
    for (size_t i = 0; i < 4; ++i)
        calls.clear_rgba[i] = rgba[i];
}
void TEST_APIENTRY read_buffer(RtEnum value) {
    calls.read_buffer_value = value;
}
RtEnum TEST_APIENTRY get_error() {
    const RtEnum error = calls.error;
    calls.error = 0;
    return error;
}

RenderTargetApi api() {
    RenderTargetApi result{};
    result.gen_textures = gen_textures;
    result.delete_textures = delete_textures;
    result.bind_texture = bind_texture;
    result.tex_image_2d = tex_image_2d;
    result.tex_parameter_i = tex_parameter_i;
    result.gen_framebuffers = gen_framebuffers;
    result.delete_framebuffers = delete_framebuffers;
    result.bind_framebuffer = bind_framebuffer;
    result.framebuffer_texture_2d = framebuffer_texture_2d;
    result.check_framebuffer_status = check_framebuffer_status;
    result.gen_renderbuffers = gen_renderbuffers;
    result.delete_renderbuffers = delete_renderbuffers;
    result.bind_renderbuffer = bind_renderbuffer;
    result.renderbuffer_storage = renderbuffer_storage;
    result.framebuffer_renderbuffer = framebuffer_renderbuffer;
    result.draw_buffers = draw_buffers;
    result.viewport = viewport;
    result.depth_range = depth_range;
    result.scissor = scissor;
    result.enable = enable;
    result.disable = disable;
    result.clear_color = clear_color;
    result.clear_depth = clear_depth;
    result.clear_stencil = clear_stencil;
    result.color_mask = color_mask;
    result.depth_mask = depth_mask;
    result.stencil_mask_separate = stencil_mask_separate;
    result.clear = clear;
    result.blit_framebuffer = blit_framebuffer;
    result.get_boolean_v = get_boolean_v;
    result.get_boolean_i_v = get_boolean_i_v;
    result.get_integer_v = get_integer_v;
    result.is_enabled = is_enabled;
    result.color_mask_i = color_mask_i;
    result.clear_buffer_fv = clear_buffer_fv;
    result.read_buffer = read_buffer;
    result.get_error = get_error;
    return result;
}

} // namespace

int main() {
    RenderTarget target(api());
    assert(target.create(1280, 720, 21, 75) == RenderTargetStatus::ok);
    const RtUInt old_framebuffer = target.framebuffer();
    assert(old_framebuffer != 0 && target.width() == 1280 && target.height() == 720);
    assert(calls.depth_internal == 0x88f0 && calls.attachment == 0x821a);
    assert(calls.draw_buffer_count == 1 && calls.draw_buffer_values[0] == 0x8ce0);

    assert(target.set_viewport(10, 20, 100, 200, 0.1f, 0.9f) == RenderTargetStatus::ok);
    assert(calls.viewport_values[0] == 10 && calls.viewport_values[1] == 500 &&
           calls.viewport_values[2] == 100 && calls.viewport_values[3] == 200);
    assert(std::fabs(calls.depth_range_values[0] - 0.1) < 0.000001 &&
           std::fabs(calls.depth_range_values[1] - 0.9) < 0.000001);
    assert(target.set_scissor(5, 6, 20, 26, true) == RenderTargetStatus::ok);
    assert(calls.scissor_enabled && calls.scissor_values[0] == 5 &&
           calls.scissor_values[1] == 694 && calls.scissor_values[2] == 15 &&
           calls.scissor_values[3] == 20);
    assert(target.set_scissor(5, 6, 20, 26, false) == RenderTargetStatus::ok);
    assert(!calls.scissor_enabled);

    assert(target.attach_color(2, 900, 1280, 720, 22) == RenderTargetStatus::ok);
    assert(target.color_texture(2) == 900 && target.color_attachment_count() == 3);
    assert(calls.draw_buffer_count == 3 && calls.draw_buffer_values[0] == 0x8ce0 &&
           calls.draw_buffer_values[1] == 0 && calls.draw_buffer_values[2] == 0x8ce2);
    calls.framebuffer_status = 0x8cd6;
    assert(target.attach_color(1, 800, 1280, 720, 21) ==
           RenderTargetStatus::incomplete_framebuffer);
    assert(target.color_texture(1) == 0 && target.color_attachment_count() == 3);
    calls.framebuffer_status = 0x8cd5;
    assert(target.attach_color(2, 0, 1280, 720, 21) == RenderTargetStatus::ok);
    assert(target.color_texture(2) == 0 && target.color_attachment_count() == 1);

    for (uint32_t index = 1; index < 8; ++index)
        assert(target.attach_color(index, 900 + index, 1280, 720, 21) == RenderTargetStatus::ok);
    assert(target.color_attachment_count() == 8 && calls.draw_buffer_count == 8);
    for (uint32_t index = 0; index < 8; ++index)
        assert(calls.draw_buffer_values[index] == 0x8ce0 + index);
    for (uint32_t index = 7; index > 0; --index)
        assert(target.attach_color(index, 0, 1280, 720, 21) == RenderTargetStatus::ok);
    assert(target.color_attachment_count() == 1);

    assert(target.clear(7, 0x80402010, 0.25f, 0x7f, 5, true, 0x55aa) == RenderTargetStatus::ok);
    assert(calls.clear_mask == (0x00004000 | 0x00000100 | 0x00000400));
    assert(std::fabs(calls.clear_rgba[0] - 64.f / 255.f) < 0.0001f);
    assert(std::fabs(calls.clear_rgba[1] - 32.f / 255.f) < 0.0001f);
    assert(std::fabs(calls.clear_rgba[2] - 16.f / 255.f) < 0.0001f);
    assert(std::fabs(calls.clear_rgba[3] - 128.f / 255.f) < 0.0001f);
    assert(calls.clear_z == 0.25 && calls.clear_s == 0x7f);
    assert(calls.masks[0][0] && !calls.masks[0][1] && calls.masks[0][2] && !calls.masks[0][3]);
    assert(calls.depth_mask && calls.stencil_mask == 0x55aa);
    calls.scissor_enabled = true;
    calls.scissor_values = {9, 8, 7, 6};
    const auto old_scissor = calls.scissor_values;
    calls.depth_mask = 0;
    calls.stencil_front = 0x12;
    calls.stencil_back = 0x34;
    assert(target.attach_color(2, 900, 1280, 720, 22) == RenderTargetStatus::ok);
    assert(target.color_format(0) == 21 && target.color_format(2) == 22 &&
           target.color_format(1) == 0);
    calls.masks[1] = {0, 0, 0, 0}; // inactive hole, must not be modified
    calls.masks[2] = {0, 1, 0, 1};
    const auto old_masks = calls.masks;
    calls.check_full_masks = true;
    const auto verify_restored = [&] {
        assert(calls.scissor_enabled && calls.scissor_values == old_scissor);
        assert(calls.masks[0][0] && !calls.masks[0][1] && calls.masks[0][2] && !calls.masks[0][3] &&
               !calls.depth_mask);
        assert(calls.stencil_front == 0x12 && calls.stencil_back == 0x34);
        assert(calls.masks == old_masks);
    };
    const ClearViewport viewport{100, 50, 200, 150};
    const ClearRect rects[] = {
        {-10, 0, 120, 80}, {280, 190, 400, 300}, {900, 0, 1000, 10}, {180, 90, 170, 100}};
    assert(target.clear_d3d9(7, 0x80402010, 0.25f, 0x17f, viewport, rects, 4) ==
           RenderTargetStatus::ok);
    assert(calls.clear_regions.size() == 2);
    assert((calls.clear_regions[0] == std::array<RtInt, 4>{100, 640, 20, 30}));
    assert((calls.clear_regions[1] == std::array<RtInt, 4>{280, 520, 20, 10}));
    assert(calls.clear_s == 0x7f);
    assert(calls.color_clears.size() == 4);
    for (size_t i = 0; i < 4; i += 2) {
        assert(calls.color_clears[i].slot == 0 &&
               std::fabs(calls.color_clears[i].alpha - 128.f / 255.f) < 0.0001f);
        assert(calls.color_clears[i + 1].slot == 2 && calls.color_clears[i + 1].alpha == 1.f);
    }
    verify_restored();

    assert(target.clear_d3d9(7, 0, 1, 0, viewport, nullptr, 0) == RenderTargetStatus::ok);
    assert((calls.clear_regions.back() == std::array<RtInt, 4>{100, 520, 200, 150}));
    verify_restored();
    const auto count = calls.clear_regions.size();
    assert(target.clear_d3d9(7, 0, 1, 0, {UINT32_MAX, 0, UINT32_MAX, 5}, nullptr, 0) ==
           RenderTargetStatus::ok);
    assert(calls.clear_regions.size() == count);
    assert(target.clear_d3d9(7, 0, 1, 0, viewport, nullptr, 1) ==
           RenderTargetStatus::invalid_request);
    calls.fail_clear = true;
    assert(target.clear_d3d9(7, 0, 1, 0, viewport, rects, 4) == RenderTargetStatus::driver_error);
    assert(calls.clear_regions.size() == count + 1);
    verify_restored();
    calls.fail_clear = false;
    calls.scissor_enabled = false;
    assert(target.clear_d3d9(7, 0, 1, 0, viewport, nullptr, 0) == RenderTargetStatus::ok);
    assert(!calls.scissor_enabled && calls.scissor_values == old_scissor);
    calls.check_full_masks = false;
    calls.scissor_enabled = true;
    calls.read_buffer_value = 0x8ce2;
    assert(target.blit_to_default(1920, 1080) == RenderTargetStatus::ok);
    assert(calls.read_buffer_value == 0x8ce2);
    assert(calls.scissor_enabled && calls.scissor_values == old_scissor);
    assert(calls.blit_source_width == 1280 && calls.blit_destination_width == 1920);

    RenderTarget destination(api());
    assert(destination.create(200, 300, 21, 0) == RenderTargetStatus::ok);
    calls.scissor_enabled = true;
    calls.read_buffer_value = 0x8ce2;
    const ClearRect source_rect{2, 3, 14, 12};
    const ClearRect destination_rect{10, 20, 110, 220};
    assert(target.blit_to(destination, &source_rect, &destination_rect, true) ==
           RenderTargetStatus::ok);
    assert((calls.blit_rect == std::array<RtInt, 8>{2, 708, 14, 717, 10, 80, 110, 280}));
    assert(calls.blit_filter == 0x2601 && calls.read_framebuffer == destination.framebuffer() &&
           calls.draw_framebuffer == destination.framebuffer());
    assert(calls.read_buffer_value == 0x8ce2 && calls.scissor_enabled);
    const ClearRect invalid_source{-1, 0, 4, 4};
    assert(target.blit_to(destination, &invalid_source, nullptr, false) ==
           RenderTargetStatus::invalid_request);
    const ClearRect overlapping_source{0, 0, 8, 8};
    const ClearRect overlapping_destination{4, 4, 12, 12};
    assert(target.blit_to(target, &overlapping_source, &overlapping_destination, false) ==
           RenderTargetStatus::invalid_request);
    assert(target.blit_to(target, &source_rect, &source_rect, false) == RenderTargetStatus::ok);

    calls.framebuffer_status = 0x8cd6;
    assert(target.create(64, 64, 22, 0) == RenderTargetStatus::incomplete_framebuffer);
    assert(target.framebuffer() == old_framebuffer && target.width() == 1280);
    calls.framebuffer_status = 0x8cd5;
    assert(target.create(64, 64, 21, 73) == RenderTargetStatus::unsupported_depth_format);
    assert(target.create(64, 64, 23, 0) == RenderTargetStatus::ok);
    assert(calls.color_internal == 0x8d62 && calls.color_external == 0x1907 &&
           calls.color_type == 0x8363);
    assert(target.clear_d3d9(1, 0x00112233, 0, 0, {0, 0, 64, 64}, nullptr, 0) ==
           RenderTargetStatus::ok);
    assert(calls.color_clears.back().alpha == 1.f);
    assert(target.create(32, 16, 22, 0) == RenderTargetStatus::ok);
    assert(target.clear_d3d9(1, 0x00112233, 0, 0, {0, 0, 32, 16}, nullptr, 0) ==
           RenderTargetStatus::ok);
    assert(calls.clear_rgba[3] == 1.f);
    assert(target.clear_d3d9(2, 0, 1, 0, {0, 0, 32, 16}, nullptr, 0) ==
           RenderTargetStatus::unsupported_depth_format);
    // ColorFill is independent of the last device viewport and preserves
    // masks/scissor. It rejects inverted rectangles and MRT views.
    assert(target.set_viewport(10, 5, 2, 2, 0.f, 1.f) == RenderTargetStatus::ok);
    calls.masks[0] = {0, 1, 0, 0};
    const auto fill_mask = calls.masks[0];
    calls.scissor_enabled = true;
    const auto fills_before = calls.color_clears.size();
    const ClearRect fill_rect{-3, 1, 4, 6};
    assert(target.color_fill(0x00112233, &fill_rect) == RenderTargetStatus::ok);
    assert(calls.color_clears.size() == fills_before + 1);
    assert((calls.color_clear_regions.back() == std::array<RtInt, 4>{0, 10, 4, 5}));
    assert(calls.color_clears.back().alpha == 1.f);
    assert(calls.masks[0] == fill_mask && calls.scissor_enabled);
    const ClearRect inverted{4, 4, 3, 5}, outside{33, 0, 40, 4};
    assert(target.color_fill(0, &inverted) == RenderTargetStatus::invalid_request);
    assert(target.color_fill(0, &outside) == RenderTargetStatus::ok);
    assert(calls.color_clears.size() == fills_before + 1);
    assert(target.color_fill(0, nullptr) == RenderTargetStatus::ok);
    assert((calls.color_clear_regions.back() == std::array<RtInt, 4>{0, 0, 32, 16}));
    assert(target.attach_color(1, 901, 32, 16, 21) == RenderTargetStatus::ok);
    assert(target.color_fill(0, nullptr) == RenderTargetStatus::invalid_request);
    assert(calls.color_clears.size() == fills_before + 2);
    target.release();
    assert(target.framebuffer() == 0 && target.width() == 0);
}
