#include "../programmable_session.h"
#include "../frame_device.h"
#include "../wgl_context.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
enum class Code { Ok, Failed };
struct Status {
    Code code = Code::Ok;
};
struct Value {
    Status status{};
    uint32_t value = 0;
};
template <class T> struct Values {
    Status status{};
    std::vector<T> values;
};

struct Device {
    struct Element {
        uint16_t stream, offset;
        uint8_t element_type, method, usage, usage_index;
    };
    struct Declaration {
        Status status{};
        std::vector<Element> elements;
    };
    struct Binding {
        Status status{};
        uint32_t buffer, offset, stride;
    };
    struct Viewport {
        uint32_t x, y, width, height;
    };
    struct ViewportResult {
        Status status{};
        Viewport viewport;
    };
    std::array<float, 4> color{1, 0, 0, 1};
    uint32_t vertex_id = 1;
    ViewportResult viewport() const {
        return {{}, {0, 0, 16, 16}};
    }
    Values<float> shader_constants_f(bool pixel, uint32_t, uint32_t count) const {
        Values<float> r{{}, std::vector<float>(count * 4)};
        if (pixel)
            for (size_t i = 0; i < color.size(); ++i)
                r.values[i] = color[i];
        return r;
    }
    Values<uint32_t> shader_constants_i(bool, uint32_t, uint32_t count) const {
        return {{}, std::vector<uint32_t>(count * 4)};
    }
    Values<uint32_t> shader_constants_b(bool, uint32_t, uint32_t count) const {
        return {{}, std::vector<uint32_t>(count)};
    }
    Value render_state(uint32_t state) const {
        return {{}, state == 25 ? 8u : 0u};
    }
    Value sampler_state(uint32_t, uint32_t) const {
        return {};
    }
    Value vertex_declaration() const {
        return {{}, 99};
    }
    Declaration declaration_elements(uint32_t) const {
        return {{}, {{0, 0, 3, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}}};
    }
    Binding stream_source(uint32_t) const {
        return {{}, vertex_id, 0, 16};
    }
    Value stream_freq(uint32_t) const {
        return {{}, 1};
    }
    Value indices() const {
        return {{}, 2};
    }
};
struct Resource {
    enum class Kind { Vertex, Index };
    struct Descriptor {
        Kind kind;
        uint32_t size, format;
        uint64_t generation;
    };
    struct Result {
        Status status{};
        Descriptor descriptor;
    };
    Result result;
    std::vector<uint8_t> bytes;
    Result buffer_descriptor() const {
        return result;
    }
    const std::vector<uint8_t> &buffer_bytes() const {
        return bytes;
    }
};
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
    const auto *v = reinterpret_cast<const uint8_t *>(vertices.data());
    const auto *i = reinterpret_cast<const uint8_t *>(indices.data());
    Resource vb{{{}, {Resource::Kind::Vertex, uint32_t(sizeof vertices), 0, 0}},
                std::vector<uint8_t>(v, v + sizeof vertices)};
    Resource ib{{{}, {Resource::Kind::Index, uint32_t(sizeof indices), 101, 0}},
                std::vector<uint8_t>(i, i + sizeof indices)};
    const auto lookup = [&](uint32_t id, BufferSnapshotKind kind) -> const Resource * {
        if (id == 1 && kind == BufferSnapshotKind::vertex)
            return &vb;
        if (id == 2 && kind == BufferSnapshotKind::index)
            return &ib;
        return nullptr;
    };
    Device device;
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
    device.color = {0, 1, 0, 1};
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
    device.vertex_id = 999;
    const auto before = setups;
    r = session.draw(device, lookup, nonindexed, shaders, prepare);
    ok &= check(r.status == SessionStatus::geometry_failed && !r.may_have_submitted &&
                    setups == before,
                "invalid geometry rejected before state application");
    device.vertex_id = 1;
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
