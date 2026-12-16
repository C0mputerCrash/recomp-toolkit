#include "../../live_sampler_bindings.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdio>
#include <map>

using namespace d3d9_gl;

struct RecordingGl {
    std::map<uint32_t, int> integer;
    std::map<uint32_t, float> scalar;
    std::array<float, 4> border{};
    void SamplerParameteri(uint32_t s, uint32_t p, int v) {
        assert(s == 71);
        integer[p] = v;
    }
    void SamplerParameterf(uint32_t s, uint32_t p, float v) {
        assert(s == 71);
        scalar[p] = v;
    }
    void SamplerParameterfv(uint32_t s, uint32_t p, const float *v) {
        assert(s == 71 && p == 0x1004);
        for (unsigned i = 0; i < 4; ++i)
            border[i] = v[i];
    }
};

static uint32_t bits(float v) {
    uint32_t out;
    memcpy(&out, &v, sizeof out);
    return out;
}

namespace {
enum class Code { Ok, Failed };
struct Status {
    Code code = Code::Ok;
};
struct Value {
    Status status{};
    uint32_t value = 0;
};
struct Shader {
    uint16_t sampled_stages = 0x85, bound_stages = 0x85;
    uint16_t cube_stages = 0, volume_stages = 0, depth_stages = 0;
};
struct Resource {
    struct Desc {
        uint32_t resource_type, depth, levels, pool, usage, format;
    };
    struct Result {
        Status status{};
        Desc descriptor;
    };
    Desc desc{3, 1, 4, 1, 0, 21};
    uint32_t level = 0;
    Result texture_descriptor() const {
        return {{}, desc};
    }
    Value lod() const {
        return {{}, level};
    }
};
struct Device {
    std::array<uint32_t, 16> ids{};
    std::array<std::array<uint32_t, 14>, 16> state{};
    uint32_t failed = 99;
    Device() {
        ids[0] = ids[7] = 11;
        for (auto &s : state) {
            s[1] = s[2] = s[3] = s[5] = s[6] = s[10] = 1;
            s[7] = 2;
            s[8] = bits(1.25f);
        }
        state[7][5] = 2;
    }
    Value texture(uint32_t stage) const {
        assert(stage == 0 || stage == 2 || stage == 7);
        return {{stage == failed ? Code::Failed : Code::Ok}, ids[stage]};
    }
    Value sampler_state(uint32_t stage, uint32_t s) const {
        assert(stage == 0 || stage == 7);
        return {{}, state[stage][s]};
    }
};
struct CapabilityGl {
    static inline int32_t extension_count = 1;
    static inline float lod_bias = 4.f;
    static inline float anisotropy = 16.f;
    static void get_integer_v(uint32_t name, int32_t *value) {
        assert(name == 0x821d);
        *value = extension_count;
    }
    static const unsigned char *get_string_i(uint32_t name, uint32_t index) {
        static constexpr unsigned char extension[] = "GL_EXT_texture_filter_anisotropic";
        assert(name == 0x1f03 && index == 0);
        return extension_count ? extension : nullptr;
    }
    static void get_float_v(uint32_t name, float *value) {
        if (name == 0x84fd)
            *value = lod_bias;
        else {
            assert(name == 0x84ff);
            *value = anisotropy;
        }
    }
    static SamplerCapabilityApi api() {
        return {get_string_i, get_integer_v, get_float_v};
    }
};
#if defined(_WIN32)
#define TEST_CALL __stdcall
#else
#define TEST_CALL
#endif
struct Gl {
    static inline uint32_t active = 0, error = 0, calls = 0, deleted = 0;
    static inline std::array<uint32_t, live_sampler_units> textures{}, samplers{}, mags{};
    static inline std::array<uint32_t, live_sampler_units> targets{};
    static void TEST_CALL gen(int32_t n, uint32_t *p) {
        assert(n == int32_t(live_sampler_units));
        for (int32_t i = 0; i < n; ++i)
            p[i] = 100 + i;
    }
    static void TEST_CALL del(int32_t n, const uint32_t *p) {
        for (int32_t i = 0; i < n; ++i)
            if (p[i])
                ++deleted;
    }
    static void TEST_CALL active_texture(uint32_t unit) {
        assert(unit >= 0x84c0 && unit < 0x84c0 + live_sampler_units);
        active = unit - 0x84c0;
        ++calls;
    }
    static void TEST_CALL texture(uint32_t target, uint32_t id) {
        textures[active] = id;
        targets[active] = target;
    }
    static void TEST_CALL sampler(uint32_t stage, uint32_t id) {
        samplers[stage] = id;
    }
    static void TEST_CALL integer(uint32_t id, uint32_t pname, int32_t value) {
        if (pname == 0x2800)
            mags[id - 100] = value;
    }
    static void TEST_CALL scalar(uint32_t, uint32_t pname, float value) {
        if (pname == 0x8501)
            assert(value == 0.f);
    }
    static void TEST_CALL vector(uint32_t, uint32_t, const float *) {}
    static uint32_t TEST_CALL get_error() {
        auto e = error;
        error = 0;
        return e;
    }
    static LiveSamplerApi api() {
        return {gen, del, sampler, active_texture, texture, integer, scalar, vector, get_error};
    }
};
#undef TEST_CALL
void live_sampler_regression() {
    Device d;
    Resource r;
    Shader shader;
    const auto lookup = [&](uint32_t id) -> const Resource * { return id == 11 ? &r : nullptr; };
    const SamplerCaps caps{false, false, 1.f, 4.f};
    LiveSamplerPlan plan;
    using S = LiveSamplerStatus;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::ok);
    assert(plan.bound == 0x81 && plan.unbound == 4 && plan.sampled == 0x85);
    assert(plan.stages[0].sampler.lod_bias == 0.f && plan.stages[7].sampler.mag == 0x2601);
    r.desc.format = 23;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::ok);
    for (uint32_t format = 111; format <= 116; ++format) {
        r.desc.format = format;
        assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::ok);
    }
    r.desc.format = 999;
    const auto rejected_format = capture_live_samplers(d, lookup, shader, caps, plan);
    assert(rejected_format.status == S::unsupported_texture && rejected_format.state == 7 &&
           rejected_format.value == 999 &&
           std::string(live_texture_reject_reason(rejected_format.state)) == "format");
    r.desc.format = 75;
    r.desc.pool = 0;
    r.desc.usage = 2;
    r.desc.levels = 1;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::ok);
    r.desc.levels = 2;
    const auto rejected_depth_mips = capture_live_samplers(d, lookup, shader, caps, plan);
    assert(rejected_depth_mips.status == S::unsupported_texture && rejected_depth_mips.state == 6);
    r.desc.usage = 0;
    r.desc.levels = 4;
    r.desc.pool = 1;
    r.desc.format = 21;
    d.state[0][13] = 256;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::ok);
    d.state[0][13] = 0;
    d.state[0][12] = 1;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::unsupported_state);
    d.state[0][12] = 0;
    d.state[7][9] = 1;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::unsupported_view);
    assert(plan.bound == 0x81 && plan.stages[7].sampler.first_level == 0);
    d.state[7][9] = 0;
    d.state[0][11] = 7;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::unsupported_view);
    d.state[0][11] = 0;
    d.failed = 2;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::getter_failed);
    d.failed = 99;
    shader.cube_stages = 1;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::unsupported_texture);
    r.desc.resource_type = 5;
    r.desc.format = 28;
    Shader cube_resource_shader;
    cube_resource_shader.sampled_stages = cube_resource_shader.bound_stages = 1;
    cube_resource_shader.cube_stages = 1;
    assert(capture_live_samplers(d, lookup, cube_resource_shader, caps, plan).status == S::ok);
    assert(plan.stages[0].target == 0x8513);
    r.desc = {4, 4, 3, 1, 0, 21};
    Shader volume_resource_shader;
    volume_resource_shader.sampled_stages = volume_resource_shader.bound_stages = 1;
    volume_resource_shader.volume_stages = 1;
    assert(capture_live_samplers(d, lookup, volume_resource_shader, caps, plan).status == S::ok);
    assert(plan.bound == 1 && plan.stages[0].id == 11 && plan.stages[0].levels == 3 &&
           plan.stages[0].target == 0x806f);
    const LiveSamplerPlan volume_plan = plan;
    r.desc.resource_type = 3;
    r.desc.depth = 1;
    r.desc.format = 21;
    shader.cube_stages = 0;
    r.level = 1;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::unsupported_view);
    r.level = 0;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::ok);
    bool current = false;
    LiveSamplerBindings owner(Gl::api(), [](void *p) { return *static_cast<bool *>(p); }, &current);
    assert(owner.initialize().status == S::wrong_context);
    current = true;
    assert(owner.initialize().status == S::ok);
    unsigned resolves = 0;
    const auto resolve = [&](uint32_t id) {
        assert(id == 11);
        ++resolves;
        return 73u;
    };
    assert(owner.bind(plan, 0x85, resolve).status == S::invalid_plan && !resolves);
    assert(owner.bind(plan, plan.bound, resolve).status == S::ok && resolves == 1);
    assert(Gl::textures[0] == 73 && Gl::textures[7] == 73 && Gl::textures[2] == 0);
    assert(Gl::targets[0] == 0x0de1 && Gl::targets[7] == 0x0de1);
    assert(Gl::samplers[0] == 100 && Gl::samplers[7] == 107 && !Gl::samplers[2]);
    assert(Gl::mags[0] == 0x2600 && Gl::mags[7] == 0x2601 && !Gl::active);
    assert(owner.bind(volume_plan, volume_plan.bound, resolve).status == S::ok && resolves == 2);
    assert(Gl::textures[0] == 73 && Gl::targets[0] == 0x806f && Gl::samplers[0] == 100);
    const auto calls = Gl::calls;
    assert(owner.bind(plan, plan.bound, [](uint32_t) { return 0u; }).status == S::missing_resource);
    assert(Gl::calls == calls);
    d.ids[7] = 0;
    assert(capture_live_samplers(d, lookup, shader, caps, plan).status == S::ok);
    assert(owner.bind(plan, plan.bound, resolve).status == S::ok && resolves == 3);
    assert(!Gl::textures[7] && !Gl::samplers[7] && Gl::textures[0] == 73);
    Shader cube_shader;
    cube_shader.sampled_stages = cube_shader.bound_stages = 1;
    cube_shader.cube_stages = 1;
    r.desc.resource_type = 5;
    r.desc.format = 28;
    LiveSamplerPlan cube_plan;
    assert(capture_live_samplers(d, lookup, cube_shader, caps, cube_plan).status == S::ok);
    assert(owner.bind(cube_plan, cube_plan.bound, resolve).status == S::ok);
    assert(Gl::textures[0] == 73 && Gl::targets[0] == 0x8513);
    current = false;
    assert(owner.shutdown().status == S::wrong_context && !Gl::deleted);
    current = true;
    const auto stopped = owner.shutdown();
    std::fprintf(stderr, "live sampler shutdown status=%u deleted=%u\n", unsigned(stopped.status),
                 Gl::deleted);
    assert(stopped.status == S::ok && Gl::deleted == live_sampler_units);
}
void sampler_capability_regression() {
    SamplerCaps caps{};
    std::string error;
    CapabilityGl::extension_count = 1;
    CapabilityGl::lod_bias = 4.f;
    CapabilityGl::anisotropy = 16.f;
    assert(query_sampler_caps(CapabilityGl::api(), caps, error));
    assert(error.empty() && caps.anisotropy && caps.max_anisotropy == 16.f &&
           caps.max_lod_bias == 4.f);

    SamplerState sampler;
    SamplerPlan plan;
    assert(sampler.set(6, 3) && sampler.set(10, 8));
    assert(sampler.plan(caps, {4, false}, plan) == SamplerResult::ok);
    assert(plan.anisotropy == 8.f);

    CapabilityGl::extension_count = 0;
    assert(query_sampler_caps(CapabilityGl::api(), caps, error));
    assert(!caps.anisotropy && caps.max_anisotropy == 1.f);
    assert(sampler.plan(caps, {4, false}, plan) == SamplerResult::unsupported_anisotropy);

    CapabilityGl::extension_count = 1;
    CapabilityGl::anisotropy = 0.f;
    assert(!query_sampler_caps(CapabilityGl::api(), caps, error));
    assert(error == "OpenGL returned an invalid maximum texture anisotropy");
    CapabilityGl::anisotropy = 16.f;
}
} // namespace

int main() {
    live_sampler_regression();
    sampler_capability_regression();
    const SamplerCaps caps{true, true, 16.f, 4.f}, no_ext{false, false, 1.f, 4.f};
    const SamplerTexture texture{8, true};
    SamplerState s;
    SamplerPlan p;
    assert(s.plan(caps, texture, p) == SamplerResult::ok);
    assert(p.first_level == 0 && p.level_count == 1 && !p.srgb && p.min == 0x2600);
    constexpr uint32_t wraps[] = {0x2901, 0x8370, 0x812f, 0x812d, 0x8743};
    constexpr uint32_t filters[3][2] = {{0x2600, 0x2601}, {0x2700, 0x2701}, {0x2702, 0x2703}};
    unsigned cases = 0;
    for (uint32_t u = 1; u <= 5; ++u)
        for (uint32_t v = 1; v <= 5; ++v)
            for (uint32_t w = 1; w <= 5; ++w)
                for (uint32_t mag = 1; mag <= 2; ++mag)
                    for (uint32_t min = 1; min <= 3; ++min)
                        for (uint32_t mip = 0; mip <= 2; ++mip) {
                            assert(s.set(1, u) && s.set(2, v) && s.set(3, w));
                            assert(s.set(5, mag) && s.set(6, min) && s.set(7, mip));
                            assert(s.set(10, 8));
                            assert(s.plan(caps, texture, p) == SamplerResult::ok);
                            assert(p.wrap[0] == wraps[u - 1] && p.wrap[1] == wraps[v - 1] &&
                                   p.wrap[2] == wraps[w - 1]);
                            assert(p.mag == (mag == 1 ? 0x2600u : 0x2601u));
                            assert(p.min == filters[mip][min != 1]);
                            assert(p.level_count == (mip ? 8u : 1u));
                            assert(p.anisotropy == (min == 3 ? 8.f : 1.f));
                            ++cases;
                        }

    s = SamplerState{};
    assert(s.set(1, 5));
    const auto old = p;
    assert(s.plan(no_ext, texture, p) == SamplerResult::unsupported_mirror_once);
    assert(p.wrap == old.wrap && p.min == old.min && p.anisotropy == old.anisotropy);
    assert(s.set(1, 4) && s.set(6, 3) && s.set(10, 8));
    assert(s.plan(no_ext, texture, p) == SamplerResult::unsupported_anisotropy);
    assert(s.set(10, 17));
    assert(s.plan(caps, texture, p) == SamplerResult::unsupported_anisotropy);
    assert(s.set(10, 16) && s.set(7, 2));
    assert(s.set(8, bits(-1.25f)));
    assert(s.set(9, 3) && s.set(11, 1));
    assert(s.set(4, 0x80402010));
    assert(s.plan(caps, {8, false}, p) == SamplerResult::unsupported_srgb);
    assert(s.plan(caps, {3, true}, p) == SamplerResult::invalid_texture);
    assert(s.plan(caps, {0, true}, p) == SamplerResult::invalid_texture);
    assert(s.plan(caps, texture, p) == SamplerResult::ok);
    assert(p.first_level == 3 && p.level_count == 5 && p.srgb);
    assert(p.lod_bias == -1.25f && p.anisotropy == 16.f);
    assert(!s.set(8, 0x7f800000) && !s.set(8, 0x7fc00000));
    assert(!s.set(1, 0) && !s.set(2, 6) && !s.set(5, 3) && !s.set(6, 0) && !s.set(7, 3) &&
           !s.set(10, 0) && !s.set(11, 2) && !s.set(12, 0));
    assert(s.plan(caps, texture, p) == SamplerResult::ok && p.lod_bias == -1.25f);
    assert(s.set(8, bits(4.5f)));
    assert(s.plan(caps, texture, p) == SamplerResult::unsupported_lod_bias);
    assert(p.lod_bias == -1.25f);
    assert(s.set(8, bits(-1.25f)));
    assert(s.plan(caps, texture, p) == SamplerResult::ok);

    RecordingGl gl;
    apply_sampler_state(gl, 71, p);
    assert(gl.integer[0x2802] == 0x812d && gl.integer[0x2803] == 0x2901 &&
           gl.integer[0x8072] == 0x2901);
    assert(gl.integer[0x2800] == 0x2600 && gl.integer[0x2801] == 0x2703);
    assert((gl.border == std::array<float, 4>{64 / 255.f, 32 / 255.f, 16 / 255.f, 128 / 255.f}));
    assert(gl.scalar[0x8501] == -1.25f && gl.scalar[0x84fe] == 16.f);
    assert(gl.scalar[0x813a] == -1000.f && gl.scalar[0x813b] == 1000.f);
    assert(gl.integer[0x884c] == 0 && gl.integer.size() == 6);
    // Mip NONE exposes only selected mip; no stale bias.
    assert(s.set(7, 0));
    assert(s.plan(caps, texture, p) == SamplerResult::ok);
    assert(p.first_level == 3 && p.level_count == 1 && p.lod_bias == 0.f && p.min == 0x2601);

    SamplerState defaults;
    assert(defaults.plan(caps, texture, p) == SamplerResult::ok);
    apply_sampler_state(gl, 71, p);
    assert(gl.scalar[0x84fe] == 1.f && gl.scalar[0x8501] == 0.f);
    assert(gl.integer[0x2802] == 0x2901 && gl.integer[0x2801] == 0x2600);
    assert((gl.border == std::array<float, 4>{0, 0, 0, 0}));
    RecordingGl no_ext_gl;
    assert(defaults.plan(no_ext, texture, p) == SamplerResult::ok);
    apply_sampler_state(no_ext_gl, 71, p);
    assert(!no_ext_gl.scalar.count(0x84fe));
    std::printf("%u sampler combinations and capability/transition regressions PASS\n", cases);
}
