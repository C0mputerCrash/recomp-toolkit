#include "../programmable_session.h"
#include "../frame_device.h"
#include "../native_device.h"
#include "../wgl_context.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
std::string read(const char *path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}
bool check(bool condition, const char *why) {
    if (!condition)
        std::fprintf(stderr, "FAIL %s\n", why);
    return condition;
}
} // namespace

int main() {
    using namespace d3d9_gl;
    WglContext context;
    std::string error;
    if (!context.initialize(error)) {
        std::fprintf(stderr, "WGL setup failed: %s\n", error.c_str());
        return 77;
    }
    SessionApi api;
    if (!load_session_api(
            [](void *p, const char *name) {
                return static_cast<WglContext *>(p)->proc_address(name);
            },
            &context, api, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    bool allow = true;
    struct Current {
        WglContext *context;
        bool *allow;
    } current{&context, &allow};
    FrameDevice frame_device(
        [](void *p, const char *name) { return static_cast<WglContext *>(p)->proc_address(name); },
        [](void *p) { return static_cast<WglContext *>(p)->current(); }, &context);
    if (!check(frame_device.initialize(16, 16, 21, 75).status == FrameDeviceStatus::ok,
               "frame device initialize"))
        return 2;
    ProgrammableSession session(
        api,
        [](void *p) {
            const auto &c = *static_cast<Current *>(p);
            return *c.allow && c.context->current();
        },
        &current, frame_device.render_target());
    const SessionConfig config{16, 16, 21, 75, 4096, 16, 8, 2};
    allow = false;
    if (!check(session.initialize(config).status == SessionStatus::wrong_context, "wrong context"))
        return 2;
    allow = true;
    if (!check(bool(session.initialize(config)), "session initialize"))
        return 2;
    if (!check(session.initialize(config).status == SessionStatus::already_initialized,
               "duplicate initialize"))
        return 2;
    const auto vs = read("d3d9_vs3_passthrough.glsl");
    const auto ps = read("d3d9_ps3_mov_constant.glsl");
    const auto ps2 = read("d3d9_ps2_mov_constant.glsl");
    const ShaderVertexInput input{0, 0, 0};
    SessionShaders<ShaderVertexInput> shaders{vs, ps, &input, 1, true, false};
    const std::array<float, 12> vertices{-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    const std::array<uint16_t, 4> indices{99, 1, 2, 3};
    NativeD3d9Device native_device;
    auto &native_state = native_device.state();
    if (!native_state.set_target_size(16, 16) || !native_state.set_viewport({0, 0, 16, 16, 0, 1}))
        return 2;
    NativeResourceDescriptor vertex_descriptor;
    vertex_descriptor.kind = NativeResourceKind::vertex_buffer;
    vertex_descriptor.byte_size = sizeof(vertices);
    if (!native_device.resources().create(1, vertex_descriptor) ||
        !native_device.resources().update_buffer(
            1, 0, reinterpret_cast<const uint8_t *>(vertices.data()), sizeof(vertices)))
        return 2;
    NativeResourceDescriptor index_descriptor;
    index_descriptor.kind = NativeResourceKind::index_buffer;
    index_descriptor.byte_size = sizeof(indices);
    index_descriptor.format = 101;
    if (!native_device.resources().create(2, index_descriptor) ||
        !native_device.resources().update_buffer(
            2, 0, reinterpret_cast<const uint8_t *>(indices.data()), sizeof(indices)))
        return 2;
    const std::array<NativeVertexElement, 2> native_elements{
        {{0, 0, 3, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}}};
    uint32_t declaration = 0;
    const std::array<float, 4> initial_color{1, 0, 0, 1};
    if (!native_state.create_vertex_declaration(native_elements.data(), native_elements.size(),
                                                declaration) ||
        !native_state.set_declaration(declaration) ||
        !native_state.set_stream_source(0, {1, 0, 16, 1}) || !native_state.set_indices(2) ||
        !native_state.set_float_constants(true, 0, initial_color.data(), 1))
        return 2;
    const auto set_color = [&](const std::array<float, 4> &color) {
        return native_state.set_float_constants(true, 0, color.data(), 1);
    };
    const auto device = native_device.draw_view();
    const auto vertex_resource = native_device.resource_view(1);
    const auto index_resource = native_device.resource_view(2);
    const auto lookup = [&](uint32_t id,
                            BufferSnapshotKind kind) -> const NativeD3d9ResourceView * {
        if (id == 1 && kind == BufferSnapshotKind::vertex)
            return &vertex_resource;
        if (id == 2 && kind == BufferSnapshotKind::index)
            return &index_resource;
        return nullptr;
    };
    const auto *v = reinterpret_cast<const uint8_t *>(vertices.data());
    using Toggle = void(__stdcall *)(uint32_t);
    using ReadPixels =
        void(__stdcall *)(int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, void *);
    const auto disable = reinterpret_cast<Toggle>(context.proc_address("glDisable"));
    const auto read_pixels = reinterpret_cast<ReadPixels>(context.proc_address("glReadPixels"));
    if (!disable || !read_pixels)
        return 2;
    unsigned setups = 0;
    bool reject = false;
    const auto prepare = [&](RenderTarget &target, uint32_t program) {
        ++setups;
        if (reject || !program)
            return false;
        disable(0x0b44); // CULL_FACE
        disable(0x0b71); // DEPTH_TEST
        disable(0x0be2); // BLEND
        disable(0x0b90); // STENCIL_TEST
        disable(0x8f9d); // PRIMITIVE_RESTART
        disable(0x8d69); // PRIMITIVE_RESTART_FIXED_INDEX
        return target.set_viewport(0, 0, 16, 16, 0, 1) == RenderTargetStatus::ok &&
               target.set_scissor(0, 0, 16, 16, false) == RenderTargetStatus::ok;
    };
    const auto clear = [&] {
        return session.clear(7, 0xff000000, 1, 0, {0, 0, 16, 16}, nullptr, 0);
    };
    const auto pixel = [&](std::array<uint8_t, 4> expected) {
        std::vector<uint8_t> actual;
        if (frame_device.readback(actual).status != FrameDeviceStatus::ok ||
            actual.size() != 16u * 16u * 4u)
            return false;
        const size_t offset = (8u * 16u + 8u) * 4u;
        return std::equal(expected.begin(), expected.end(), actual.begin() + offset) &&
               !api.get_error();
    };
    const BoundDrawRequest nonindexed{4, 1, false, 0, 0, 0, 0};
    const BoundDrawRequest indexed{4, 1, true, 1, -1, 1, 3};
    const auto draw = [&](const BoundDrawRequest &r) {
        auto result = session.draw(device, lookup, r, shaders, prepare);
        if (!result)
            std::fprintf(stderr, "draw error session=%u geom=%u prepare=%u gl=%u %s\n",
                         unsigned(result.status), unsigned(result.geometry.status),
                         unsigned(result.geometry.preparation.status), result.gl_error,
                         result.message.c_str());
        return result;
    };
    bool ok = check(bool(clear()), "initial clear");
    auto r = draw(nonindexed);
    ok &= check(r && !r.program_cache_hit && r.may_have_submitted && pixel({255, 0, 0, 255}),
                "translated shader nonindexed red");
    ok &= check(set_color({0, 1, 0, 1}), "native pixel constant update");
    ok &= check(bool(clear()), "second clear");
    r = draw(indexed);
    ok &= check(r && r.program_cache_hit && r.may_have_submitted && pixel({0, 255, 0, 255}),
                "indexed base vertex and live green constants");
    shaders.pixel = ps2;
    ok &= check(bool(clear()), "third clear");
    r = draw(nonindexed);
    ok &= check(r && !r.program_cache_hit && pixel({0, 255, 0, 255}), "program switch");
    const InlineDrawRequest up_nonindexed{4, 1, 0, 0, 0, 16, false};
    ok &= check(bool(clear()), "clear before UP draw");
    r = session.draw_inline(device, up_nonindexed, v, sizeof(vertices), nullptr, 0, shaders,
                            prepare);
    ok &= check(r && r.may_have_submitted && pixel({0, 255, 0, 255}),
                "inline nonindexed vertices render on WGL");
    const std::array<uint16_t, 3> up_indices{0, 1, 2};
    const auto *up_index_bytes = reinterpret_cast<const uint8_t *>(up_indices.data());
    const InlineDrawRequest up_indexed{4, 1, 0, 3, 101, 16, true};
    ok &= check(bool(clear()), "clear before indexed UP draw");
    r = session.draw_inline(device, up_indexed, v, sizeof(vertices), up_index_bytes,
                            sizeof(up_indices), shaders, prepare);
    ok &= check(r && r.may_have_submitted && pixel({0, 255, 0, 255}),
                "inline indexed vertices render on WGL");
    ok &= check(bool(clear()), "clear before rejected state");
    reject = true;
    r = session.draw(device, lookup, nonindexed, shaders, prepare);
    ok &= check(r.status == SessionStatus::state_failed && !r.may_have_submitted &&
                    pixel({0, 0, 0, 255}),
                "state rejection cannot draw");
    reject = false;
    native_state.set_stream_source(0, {999, 0, 16, 1});
    const auto before = setups;
    r = session.draw(device, lookup, nonindexed, shaders, prepare);
    ok &= check(r.status == SessionStatus::geometry_failed && !r.may_have_submitted &&
                    setups == before,
                "invalid geometry rejected before state application");
    native_state.set_stream_source(0, {1, 0, 16, 1});
    ok &= check(bool(session.release_buffer(1)), "resource release");
    ok &= check(bool(draw(nonindexed)), "ID reuse after release");
    // WglContext owns a 1x1 hidden default framebuffer.
    ok &= check(bool(session.present_blit(1, 1)), "RT0 present blit");
    std::array<uint8_t, 4> presented{};
    read_pixels(0, 0, 1, 1, 0x1908, 0x1401, presented.data());
    ok &= check(presented[0] == 0 && presented[1] == 255 && presented[2] == 0 && !api.get_error(),
                "default framebuffer green readback");
    // A real GL error during state application faults the session without
    // entering geometry submission. Subsequent draws must not continue.
    const auto bad_state = [&](RenderTarget &, uint32_t) {
        api.geometry.BindVertexArray(0xffffffffu);
        return true;
    };
    r = session.draw(device, lookup, nonindexed, shaders, bad_state);
    ok &= check(r.status == SessionStatus::driver_error && r.gl_error && !r.may_have_submitted &&
                    !session.ready(),
                "GL state error faults session");
    r = session.draw(device, lookup, nonindexed, shaders, prepare);
    ok &= check(r.status == SessionStatus::faulted && !r.may_have_submitted,
                "faulted session refuses draw");
    ok &= check(bool(session.reset(config)), "reset after driver error");
    allow = false;
    ok &= check(session.shutdown().status == SessionStatus::wrong_context && session.ready(),
                "wrong-context shutdown preserves owner");
    allow = true;
    ok &= check(bool(session.reset(config)), "full reset");
    ok &= check(bool(clear()), "clear after reset");
    r = draw(nonindexed);
    ok &= check(r && !r.program_cache_hit && pixel({0, 255, 0, 255}),
                "reset recreates program, UBOs and geometry");
    ok &= check(bool(session.shutdown()) && !session.ready() && !session.framebuffer(), "shutdown");
    ok &= check(pixel({0, 255, 0, 255}), "borrowed frame target survives session shutdown");
    ok &= check(bool(session.shutdown()), "idempotent shutdown");
    ok &= check(frame_device.shutdown().status == FrameDeviceStatus::ok,
                "frame device shutdown after session");
    if (ok)
        std::puts("PASS combined programmable session translated draws, clear, blit and reset");
    return ok ? 0 : 3;
}
