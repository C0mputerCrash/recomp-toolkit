#include "../render_target_cache.h"
#include "../color_target_format.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <tuple>
#include <vector>

namespace {

using namespace d3d9_gl;

#if defined(_WIN32)
#define TEST_APIENTRY __stdcall
#else
#define TEST_APIENTRY
#endif

struct State {
    RtUInt next = 1;
    RtUInt framebuffer = 0;
    RtUInt renderbuffer = 0;
    std::vector<std::tuple<RtEnum, RtInt, RtSize, RtSize, RtInt, RtEnum, RtEnum>> images;
    std::vector<std::tuple<RtUInt, RtEnum, RtUInt, RtInt>> color_attachments;
    std::vector<std::tuple<RtEnum, RtEnum, RtInt>> parameters;
    std::vector<std::pair<RtEnum, RtInt>> framebuffer_parameters;
    std::vector<RtEnum> draw_attachments;
    RtEnum read_attachment = 0x8ce0;
    std::vector<std::tuple<RtUInt, RtEnum, RtUInt>> depth_attachments;
    std::vector<std::tuple<RtUInt, RtEnum, RtUInt, RtInt>> depth_texture_attachments;
    int texture_deletes = 0;
    int framebuffer_deletes = 0;
    int renderbuffer_deletes = 0;
    int depth_allocations = 0;
    std::vector<RtUInt> deleted_renderbuffers;
    std::vector<RtBitfield> clear_masks;
    std::vector<std::array<float, 4>> color_clears;
    double last_depth = 0;
    RtInt last_stencil = 0;
} state;

void TEST_APIENTRY gen_textures(RtSize n, RtUInt *out) {
    while (n--)
        *out++ = state.next++;
}
void TEST_APIENTRY delete_textures(RtSize n, const RtUInt *) {
    state.texture_deletes += n;
}
void TEST_APIENTRY bind_texture(RtEnum, RtUInt) {}
void TEST_APIENTRY tex_image_2d(RtEnum target, RtInt level, RtInt internal, RtSize width,
                                RtSize height, RtInt, RtEnum external, RtEnum type, const void *) {
    state.images.emplace_back(target, level, width, height, internal, external, type);
}
void TEST_APIENTRY tex_parameter_i(RtEnum target, RtEnum name, RtInt value) {
    state.parameters.emplace_back(target, name, value);
}
void TEST_APIENTRY gen_framebuffers(RtSize n, RtUInt *out) {
    while (n--)
        *out++ = state.next++;
}
void TEST_APIENTRY delete_framebuffers(RtSize n, const RtUInt *) {
    state.framebuffer_deletes += n;
}
void TEST_APIENTRY bind_framebuffer(RtEnum, RtUInt id) {
    state.framebuffer = id;
}
void TEST_APIENTRY framebuffer_texture_2d(RtEnum, RtEnum attachment, RtEnum target, RtUInt texture,
                                          RtInt level) {
    state.color_attachments.emplace_back(state.framebuffer, target, texture, level);
    if (attachment == 0x821a || attachment == 0x8d00)
        state.depth_texture_attachments.emplace_back(state.framebuffer, attachment, texture, level);
}
RtEnum TEST_APIENTRY check_framebuffer_status(RtEnum) {
    return 0x8cd5;
}
void TEST_APIENTRY gen_renderbuffers(RtSize n, RtUInt *out) {
    while (n--)
        *out++ = state.next++;
}
void TEST_APIENTRY delete_renderbuffers(RtSize n, const RtUInt *ids) {
    state.renderbuffer_deletes += n;
    state.deleted_renderbuffers.insert(state.deleted_renderbuffers.end(), ids, ids + n);
}
void TEST_APIENTRY bind_renderbuffer(RtEnum, RtUInt id) {
    state.renderbuffer = id;
}
void TEST_APIENTRY renderbuffer_storage(RtEnum, RtEnum, RtSize, RtSize) {
    ++state.depth_allocations;
}
void TEST_APIENTRY framebuffer_renderbuffer(RtEnum, RtEnum attachment, RtEnum, RtUInt object) {
    state.depth_attachments.emplace_back(state.framebuffer, attachment, object);
}
void TEST_APIENTRY draw_buffers(RtSize count, const RtEnum *buffers) {
    state.draw_attachments.assign(buffers, buffers + count);
}
void TEST_APIENTRY read_buffer(RtEnum buffer) {
    state.read_attachment = buffer;
}
void TEST_APIENTRY framebuffer_parameter_i(RtEnum, RtEnum name, RtInt value) {
    state.framebuffer_parameters.emplace_back(name, value);
}
void TEST_APIENTRY viewport(RtInt, RtInt, RtSize, RtSize) {}
void TEST_APIENTRY depth_range(double, double) {}
void TEST_APIENTRY scissor(RtInt, RtInt, RtSize, RtSize) {}
void TEST_APIENTRY enable(RtEnum) {}
void TEST_APIENTRY disable(RtEnum) {}
void TEST_APIENTRY clear_color(float, float, float, float) {}
void TEST_APIENTRY clear_depth(double depth) {
    state.last_depth = depth;
}
void TEST_APIENTRY clear_stencil(RtInt stencil) {
    state.last_stencil = stencil;
}
void TEST_APIENTRY color_mask(RtBoolean, RtBoolean, RtBoolean, RtBoolean) {}
void TEST_APIENTRY depth_mask(RtBoolean) {}
void TEST_APIENTRY stencil_mask_separate(RtEnum, RtUInt) {}
void TEST_APIENTRY clear(RtBitfield mask) {
    state.clear_masks.push_back(mask);
}
void TEST_APIENTRY get_boolean_v(RtEnum, RtBoolean *out) {
    *out = 1;
}
void TEST_APIENTRY get_boolean_i_v(RtEnum, RtUInt, RtBoolean *out) {
    out[0] = out[1] = out[2] = out[3] = 1;
}
void TEST_APIENTRY get_integer_v(RtEnum pname, RtInt *out) {
    *out = 0;
    if (pname == 0x0c10)
        out[1] = out[2] = out[3] = 0;
}
RtBoolean TEST_APIENTRY is_enabled(RtEnum) {
    return 0;
}
void TEST_APIENTRY color_mask_i(RtUInt, RtBoolean, RtBoolean, RtBoolean, RtBoolean) {}
void TEST_APIENTRY clear_buffer_fv(RtEnum, RtInt, const float *rgba) {
    state.color_clears.push_back({rgba[0], rgba[1], rgba[2], rgba[3]});
}
void TEST_APIENTRY blit_framebuffer(RtInt, RtInt, RtInt, RtInt, RtInt, RtInt, RtInt, RtInt,
                                    RtBitfield, RtEnum) {}
RtEnum TEST_APIENTRY get_error() {
    return 0;
}

RenderTargetApi make_api() {
    RenderTargetApi api{};
    api.gen_textures = gen_textures;
    api.delete_textures = delete_textures;
    api.bind_texture = bind_texture;
    api.tex_image_2d = tex_image_2d;
    api.tex_parameter_i = tex_parameter_i;
    api.gen_framebuffers = gen_framebuffers;
    api.delete_framebuffers = delete_framebuffers;
    api.bind_framebuffer = bind_framebuffer;
    api.framebuffer_texture_2d = framebuffer_texture_2d;
    api.check_framebuffer_status = check_framebuffer_status;
    api.gen_renderbuffers = gen_renderbuffers;
    api.delete_renderbuffers = delete_renderbuffers;
    api.bind_renderbuffer = bind_renderbuffer;
    api.renderbuffer_storage = renderbuffer_storage;
    api.framebuffer_renderbuffer = framebuffer_renderbuffer;
    api.draw_buffers = draw_buffers;
    api.read_buffer = read_buffer;
    api.framebuffer_parameter_i = framebuffer_parameter_i;
    api.viewport = viewport;
    api.depth_range = depth_range;
    api.scissor = scissor;
    api.enable = enable;
    api.disable = disable;
    api.clear_color = clear_color;
    api.clear_depth = clear_depth;
    api.clear_stencil = clear_stencil;
    api.color_mask = color_mask;
    api.depth_mask = depth_mask;
    api.stencil_mask_separate = stencil_mask_separate;
    api.clear = clear;
    api.get_boolean_v = get_boolean_v;
    api.get_boolean_i_v = get_boolean_i_v;
    api.get_integer_v = get_integer_v;
    api.is_enabled = is_enabled;
    api.color_mask_i = color_mask_i;
    api.clear_buffer_fv = clear_buffer_fv;
    api.blit_framebuffer = blit_framebuffer;
    api.get_error = get_error;
    return api;
}

D3d9ColorView cube_view(uint32_t view, uint32_t face, uint32_t level) {
    return {view, 500, 5, face, level, 21, 32, 32, 1, 3, 0, false};
}

void shared_implicit_depth() {
    state = {};
    RenderTarget implicit(make_api());
    assert(implicit.create(1024, 768, 22, 75) == RenderTargetStatus::ok);
    const auto shared = implicit.depth_renderbuffer();
    assert(shared && state.depth_allocations == 1);

    RenderTargetCache cache(make_api());
    const D3d9ColorView color{530, 529, 3, 0, 0, 21, 1024, 768, 1, 1, 0, false};
    const D3d9DepthView depth{UINT32_MAX, UINT32_MAX, 75, 1024, 768, shared};
    auto malformed = depth;
    malformed.view_id = 0;
    assert(cache.resolve(color, malformed).status == RenderTargetCacheStatus::invalid_view);

    const auto attached = cache.resolve(color, depth);
    assert(attached.status == RenderTargetCacheStatus::ok && attached.target && attached.texture);
    assert(attached.target->depth_format() == 75 &&
           attached.target->depth_renderbuffer() == shared && !attached.target->depth_texture());
    assert(cache.resolve(color, depth).target == attached.target);
    assert(state.depth_allocations == 1);

    const auto detached = cache.resolve(color, {});
    assert(detached.status == RenderTargetCacheStatus::ok && detached.target &&
           detached.target != attached.target && detached.texture == attached.texture &&
           !detached.target->depth_renderbuffer() && !detached.target->depth_format());
    assert(cache.resolve(color, malformed).status == RenderTargetCacheStatus::invalid_view);
    malformed = depth;
    malformed.texture_backed = true;
    assert(cache.resolve(color, malformed).status == RenderTargetCacheStatus::invalid_view);
    malformed = {};
    malformed.external_renderbuffer = shared;
    assert(cache.resolve(color, malformed).status == RenderTargetCacheStatus::invalid_view);

    auto other_color = color;
    other_color.view_id = 532;
    other_color.resource_id = 531;
    const auto other = cache.resolve(other_color, depth);
    assert(other.status == RenderTargetCacheStatus::ok && other.target &&
           other.target->depth_renderbuffer() == shared && other.texture != attached.texture);
    assert(state.depth_allocations == 1 && state.depth_attachments.size() == 3);
    for (const auto &attachment : state.depth_attachments)
        assert(std::get<1>(attachment) == 0x821a && std::get<2>(attachment) == shared);

    const ClearViewport vp{0, 0, 1024, 768};
    assert(attached.target->clear_d3d9(7, 0xff00ff00, 0.25f, 0x5a, vp, nullptr, 0) ==
           RenderTargetStatus::ok);
    assert(state.framebuffer == attached.target->framebuffer() && state.clear_masks.size() == 1 &&
           state.clear_masks.back() == 0x500 && state.last_depth == 0.25 &&
           state.last_stencil == 0x5a && state.color_clears.size() == 1);
    const std::array<float, 4> green{0.f, 1.f, 0.f, 1.f};
    assert(state.color_clears.back() == green);
    assert(detached.target->clear_d3d9(6, 0, 1.f, 0, vp, nullptr, 0) ==
           RenderTargetStatus::unsupported_depth_format);

    uint32_t gl_error = 0;
    assert(cache.release(UINT32_MAX, gl_error) == RenderTargetCacheStatus::ok && gl_error == 0);
    assert(state.framebuffer_deletes == 2 && state.renderbuffer_deletes == 0);
    assert(cache.resolve(color, {}).target == detached.target);
    assert(cache.shutdown(gl_error) == RenderTargetCacheStatus::ok && gl_error == 0);
    assert(state.framebuffer_deletes == 3 && state.texture_deletes == 2 &&
           state.renderbuffer_deletes == 0);
    implicit.release();
    assert(state.framebuffer_deletes == 4 && state.texture_deletes == 3 &&
           state.renderbuffer_deletes == 1 && state.deleted_renderbuffers.front() == shared);
}

void float_targets() {
    struct Format {
        uint32_t d3d, internal, external, type;
        RtInt green, blue, alpha;
    };
    const Format formats[] = {
        {111, 0x822d, 0x1903, 0x140b, 1, 1, 1},
        {112, 0x822f, 0x8227, 0x140b, 0x1904, 1, 1},
        {113, 0x881a, 0x1908, 0x140b, 0x1904, 0x1905, 0x1906},
        {114, 0x822e, 0x1903, 0x1406, 1, 1, 1},
        {115, 0x8230, 0x8227, 0x1406, 0x1904, 1, 1},
        {116, 0x8814, 0x1908, 0x1406, 0x1904, 0x1905, 0x1906},
    };
    for (const auto &f : formats) {
        state = {};
        RenderTargetCache cache(make_api());
        const D3d9ColorView color{100, 200, 3, 0, 0, f.d3d, 8, 4, 1, 2, 0, false};
        const auto result = cache.resolve(color, {});
        assert(result.status == RenderTargetCacheStatus::ok && result.target &&
               cache.texture(color.resource_id) == result.texture);
        assert(state.images.size() == 2);
        for (const auto &image : state.images) {
            assert(std::get<4>(image) == static_cast<RtInt>(f.internal) &&
                   std::get<5>(image) == f.external && std::get<6>(image) == f.type);
        }
        const auto has_param = [&](RtEnum name, RtInt value) {
            for (const auto &param : state.parameters)
                if (param == std::make_tuple(RtEnum(0x0de1), name, value))
                    return true;
            return false;
        };
        assert(has_param(0x813c, 0) && has_param(0x813d, 1));
        assert(has_param(0x8e43, f.green) && has_param(0x8e44, f.blue) &&
               has_param(0x8e45, f.alpha));
        assert(result.target->clear_d3d9(1, 0x0000ff00, 0.f, 0, {0, 0, 8, 4}, nullptr, 0) ==
               RenderTargetStatus::ok);
        const std::array<float, 4> expected{0.f, 1.f, 0.f, f.alpha == 1 ? 1.f : 0.f};
        assert(state.color_clears.back() == expected);
        auto mip = color;
        mip.view_id = 101;
        mip.level = 1;
        const auto second = cache.resolve(mip, {});
        assert(second.status == RenderTargetCacheStatus::ok && second.texture == result.texture &&
               second.target->width() == 4 && second.target->height() == 2 &&
               state.images.size() == 2);
        RenderTarget primary(make_api());
        assert(primary.create(8, 4, 21, 0) == RenderTargetStatus::ok);
        assert(primary.attach_color(1, result.texture, 8, 4, f.d3d) == RenderTargetStatus::ok);
        assert(primary.clear_d3d9(1, 0x0000ff00, 0.f, 0, {0, 0, 8, 4}, nullptr, 0) ==
               RenderTargetStatus::ok);
        assert(state.color_clears.back() == expected);
        primary.release();
        uint32_t error = 0;
        assert(cache.shutdown(error) == RenderTargetCacheStatus::ok && !error);
    }
}

void null_targets() {
    state = {};
    RenderTargetCache cache(make_api());
    const D3d9ColorView color{100, 200, 3, 0, 0, null_render_target_format, 8, 4,
                              1, 1, 0, false};
    const auto empty = cache.resolve(color, {});
    assert(empty.status == RenderTargetCacheStatus::ok && empty.target && !empty.texture);
    assert(empty.target->color_format() == null_render_target_format &&
           !empty.target->color_texture() && !cache.texture(200) &&
           empty.target->color_attachment_count() == 0 && state.images.empty());
    const std::vector<std::pair<RtEnum, RtInt>> dimensions{{0x9310, 8}, {0x9311, 4}};
    assert(state.framebuffer_parameters == dimensions && state.read_attachment == 0 &&
           state.draw_attachments == std::vector<RtEnum>{0});
    assert(empty.target->clear_d3d9(1, 0xffffffffu, 0, 0, {0, 0, 8, 4}, nullptr, 0) ==
           RenderTargetStatus::ok && state.color_clears.empty());
    assert(empty.target->blit_to_default(8, 4) == RenderTargetStatus::invalid_request);
    const D3d9DepthView depth{300, 300, 75, 8, 4, 17};
    const auto attached = cache.resolve(color, depth);
    assert(attached.status == RenderTargetCacheStatus::ok && attached.target &&
           !attached.texture && attached.target->depth_renderbuffer() == 17);
    assert(cache.resolve(color, depth).target == attached.target &&
           state.depth_allocations == 0 && state.images.empty());
    assert(attached.target->clear_d3d9(7, 0xffffffffu, 0.25f, 0x5a, {0, 0, 8, 4},
                                       nullptr, 0) == RenderTargetStatus::ok);
    assert(state.color_clears.empty() && state.clear_masks.back() == 0x500 &&
           state.last_depth == 0.25 && state.last_stencil == 0x5a);
    const D3d9ColorView rgba{101, 201, 3, 0, 0, 21, 8, 4, 1, 1, 0, false};
    const auto secondary = cache.resolve(rgba, {});
    assert(secondary.status == RenderTargetCacheStatus::ok && secondary.texture);
    assert(attached.target->attach_color(1, secondary.texture, 8, 4, 21) ==
           RenderTargetStatus::ok);
    const std::vector<RtEnum> mrt{0, 0x8ce1};
    assert(state.draw_attachments == mrt && attached.target->color_attachment_count() == 2);
    assert(attached.target->clear_d3d9(1, 0xff00ff00, 0, 0, {0, 0, 8, 4}, nullptr, 0) ==
           RenderTargetStatus::ok && state.color_clears.size() == 1);
    assert(attached.target->attach_color(1, 0, 8, 4, 0) == RenderTargetStatus::ok &&
           attached.target->color_attachment_count() == 0);
    auto invalid = color;
    invalid.view_id = 102;
    invalid.levels = 2;
    assert(cache.resolve(invalid, {}).status == RenderTargetCacheStatus::unsupported_color);
    invalid = color;
    invalid.view_id = 103;
    invalid.usage = 0;
    assert(cache.resolve(invalid, {}).status == RenderTargetCacheStatus::invalid_view);
    auto no_params = make_api();
    no_params.framebuffer_parameter_i = nullptr;
    RenderTargetCache limited(no_params);
    assert(limited.resolve(color, {}).status == RenderTargetCacheStatus::missing_entrypoint);
    uint32_t error = 0;
    assert(cache.shutdown(error) == RenderTargetCacheStatus::ok && !error);
    assert(state.texture_deletes == 1 && state.framebuffer_deletes == 3 &&
           state.renderbuffer_deletes == 0);
}

} // namespace

int main() {
    RenderTargetCache cache(make_api());
    const auto face0 = cache.resolve(cube_view(101, 0, 0), {});
    const auto face1 = cache.resolve(cube_view(102, 1, 0), {});
    assert(face0.status == RenderTargetCacheStatus::ok && face0.target && face0.texture);
    assert(face1.status == RenderTargetCacheStatus::ok && face1.target && face1.texture);
    assert(face0.texture == face1.texture && cache.texture(500) == face0.texture);
    assert(state.images.size() == 18);
    assert(std::get<0>(state.images.front()) == 0x8515 && std::get<2>(state.images.back()) == 8 &&
           std::get<3>(state.images.back()) == 8);
    assert(state.color_attachments.size() == 2);
    assert(std::get<1>(state.color_attachments[0]) == 0x8515 &&
           std::get<1>(state.color_attachments[1]) == 0x8516);

    const auto mip_view = cube_view(103, 2, 1);
    D3d9DepthView depth{700, 700, 75, 16, 16, 0};
    const auto mip = cache.resolve(mip_view, depth);
    assert(mip.status == RenderTargetCacheStatus::ok && mip.target);
    const auto repeated = cache.resolve(mip_view, depth);
    assert(repeated.target == mip.target && state.depth_allocations == 1);
    assert(std::get<1>(state.color_attachments.back()) == 0x8517 &&
           std::get<3>(state.color_attachments.back()) == 1);
    assert(state.depth_attachments.size() == 1 &&
           std::get<1>(state.depth_attachments.front()) == 0x821a);

    D3d9ColorView hdr_view{104, 501, 3, 0, 0, 111, 2048, 2048, 1, 1, 0, false};
    const auto hdr = cache.resolve(hdr_view, {});
    assert(hdr.status == RenderTargetCacheStatus::ok && hdr.target && hdr.texture);
    assert(std::get<4>(state.images.back()) == 0x822d &&
           std::get<5>(state.images.back()) == 0x1903 &&
           std::get<6>(state.images.back()) == 0x140b);

    D3d9ColorView rgb565_view{105, 502, 3, 0, 0, 23, 384, 384, 1, 1, 0, false};
    const auto rgb565 = cache.resolve(rgb565_view, {});
    assert(rgb565.status == RenderTargetCacheStatus::ok && rgb565.target && rgb565.texture);
    assert(std::get<2>(state.images.back()) == 384 && std::get<3>(state.images.back()) == 384 &&
           std::get<4>(state.images.back()) == 0x8d62 &&
           std::get<5>(state.images.back()) == 0x1907 &&
           std::get<6>(state.images.back()) == 0x8363);

    D3d9ColorView depth_color{106, 503, 3, 0, 0, 21, 64, 64, 1, 1, 0, false};
    D3d9DepthView sampled_depth{701, 701, 75, 64, 64, 0, true};
    const auto depth_texture = cache.resolve(depth_color, sampled_depth);
    assert(depth_texture.status == RenderTargetCacheStatus::ok && depth_texture.target &&
           depth_texture.target->depth_texture() &&
           cache.texture(701) == depth_texture.target->depth_texture());
    assert(state.depth_texture_attachments.size() == 1 &&
           std::get<1>(state.depth_texture_attachments.back()) == 0x821a &&
           std::get<2>(state.depth_texture_attachments.back()) ==
               depth_texture.target->depth_texture() &&
           std::get<3>(state.depth_texture_attachments.back()) == 0);
    assert(std::get<4>(state.images.back()) == 0x88f0 &&
           std::get<5>(state.images.back()) == 0x84f9 &&
           std::get<6>(state.images.back()) == 0x84fa);

    uint32_t gl_error = 0;
    assert(cache.shutdown(gl_error) == RenderTargetCacheStatus::ok && gl_error == 0);
    assert(state.texture_deletes == 5 && state.framebuffer_deletes == 6 &&
           state.renderbuffer_deletes == 1);
    shared_implicit_depth();
    float_targets();
    null_targets();
}
