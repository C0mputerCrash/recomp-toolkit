#include "../../sampler_state.h"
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

int main() {
    const SamplerCaps caps{true, true, 16.f, 4.f}, no_ext{false, false, 1.f, 4.f};
    const SamplerTexture texture{8, true};
    SamplerState s;
    SamplerPlan p;
    assert(s.plan(caps, texture, p) == SamplerResult::ok);
    assert(p.first_level == 0 && p.level_count == 1 && !p.srgb && p.min == 0x2600);
    constexpr uint32_t wraps[] = {0x2901, 0x8370, 0x812f, 0x812d, 0x8743};
    constexpr uint32_t filters[3][2] = {{0x2600, 0x2601}, {0x2700, 0x2701},
                                       {0x2702, 0x2703}};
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
    assert(!s.set(1, 0) && !s.set(2, 6) && !s.set(5, 3) && !s.set(6, 0) &&
           !s.set(7, 3) && !s.set(10, 0) && !s.set(11, 2) && !s.set(12, 0));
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
    assert((gl.border == std::array<float, 4>{64/255.f, 32/255.f, 16/255.f, 128/255.f}));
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
    assert((gl.border == std::array<float, 4>{0,0,0,0}));
    RecordingGl no_ext_gl;
    assert(defaults.plan(no_ext, texture, p) == SamplerResult::ok);
    apply_sampler_state(no_ext_gl, 71, p);
    assert(!no_ext_gl.scalar.count(0x84fe));
    std::printf("%u sampler combinations and capability/transition regressions PASS\n", cases);
}
