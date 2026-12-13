#include "../render_target.h"

#include <cassert>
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
    RtEnum attachment = 0;
    RtEnum framebuffer_status = 0x8cd5;
    RtBitfield clear_mask = 0;
    float clear_rgba[4]{};
    double clear_z = -1;
    RtInt clear_s = -1;
    RtBoolean color_masks[4]{};
    RtBoolean depth_mask = 0;
    RtUInt stencil_mask = 0;
    RtInt blit_source_width = 0;
    RtInt blit_destination_width = 0;
    RtSize draw_buffer_count = 0;
    RtEnum draw_buffer_values[8]{};
    RtInt viewport_values[4]{};
    double depth_range_values[2]{};
    RtInt scissor_values[4]{};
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
void TEST_APIENTRY tex_image_2d(RtEnum, RtInt, RtInt, RtSize, RtSize, RtInt, RtEnum, RtEnum,
                                const void *) {}
void TEST_APIENTRY tex_parameter_i(RtEnum, RtEnum, RtInt) {}
void TEST_APIENTRY gen_framebuffers(RtSize n, RtUInt *ids) {
    for (RtSize i = 0; i < n; ++i)
        ids[i] = calls.next++;
    calls.created += n;
}
void TEST_APIENTRY delete_framebuffers(RtSize n, const RtUInt *) {
    calls.deleted += n;
}
void TEST_APIENTRY bind_framebuffer(RtEnum, RtUInt id) {
    calls.framebuffer = id;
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
    calls.color_masks[0] = r;
    calls.color_masks[1] = g;
    calls.color_masks[2] = b;
    calls.color_masks[3] = a;
}
void TEST_APIENTRY depth_mask(RtBoolean enabled) {
    calls.depth_mask = enabled;
}
void TEST_APIENTRY stencil_mask_separate(RtEnum, RtUInt mask) {
    calls.stencil_mask = mask;
}
void TEST_APIENTRY clear(RtBitfield mask) {
    calls.clear_mask = mask;
}
void TEST_APIENTRY blit_framebuffer(RtInt, RtInt, RtInt x1, RtInt, RtInt, RtInt, RtInt x2, RtInt,
                                    RtBitfield, RtEnum) {
    calls.blit_source_width = x1;
    calls.blit_destination_width = x2;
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
    assert(calls.depth_range_values[0] == 0.1 && calls.depth_range_values[1] == 0.9);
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

    assert(target.clear(7, 0x80402010, 0.25f, 0x7f, 5, true, 0x55aa) == RenderTargetStatus::ok);
    assert(calls.clear_mask == (0x00004000 | 0x00000100 | 0x00000400));
    assert(std::fabs(calls.clear_rgba[0] - 64.f / 255.f) < 0.0001f);
    assert(std::fabs(calls.clear_rgba[1] - 32.f / 255.f) < 0.0001f);
    assert(std::fabs(calls.clear_rgba[2] - 16.f / 255.f) < 0.0001f);
    assert(std::fabs(calls.clear_rgba[3] - 128.f / 255.f) < 0.0001f);
    assert(calls.clear_z == 0.25 && calls.clear_s == 0x7f);
    assert(calls.color_masks[0] && !calls.color_masks[1] && calls.color_masks[2] &&
           !calls.color_masks[3]);
    assert(calls.depth_mask && calls.stencil_mask == 0x55aa);
    assert(target.blit_to_default(1920, 1080) == RenderTargetStatus::ok);
    assert(calls.blit_source_width == 1280 && calls.blit_destination_width == 1920);

    calls.framebuffer_status = 0x8cd6;
    assert(target.create(64, 64, 22, 0) == RenderTargetStatus::incomplete_framebuffer);
    assert(target.framebuffer() == old_framebuffer && target.width() == 1280);
    calls.framebuffer_status = 0x8cd5;
    assert(target.create(64, 64, 21, 73) == RenderTargetStatus::unsupported_depth_format);
    assert(target.create(64, 64, 23, 0) == RenderTargetStatus::unsupported_color_format);
    target.release();
    assert(target.framebuffer() == 0 && target.width() == 0);
}
