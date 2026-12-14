#pragma once

#include "sampler_state.h"

#include <string>

namespace d3d9_gl {

enum class LiveSamplerStatus {
    ok,
    getter_failed,
    unsupported_texture,
    unsupported_state,
    missing_resource,
    unsupported_view,
    invalid_plan,
    wrong_context,
    missing_entrypoint,
    driver_error,
};

struct LiveSamplerResult {
    LiveSamplerStatus status = LiveSamplerStatus::ok;
    uint32_t stage = 0, state = 0, value = 0, gl_error = 0;
};

struct LiveSamplerStage {
    uint32_t id = 0;
    uint32_t levels = 0;
    SamplerPlan sampler;
    uint32_t target = 0x0de1; // GL_TEXTURE_2D
};
struct LiveSamplerPlan {
    uint16_t sampled = 0, bound = 0, unbound = 0;
    std::array<LiveSamplerStage, 16> stages{};
};

// Lookup must return an owner-checked D3d9HostResource (or equivalent).
// Default translation metadata includes sampled stages before unbound
// specialization. Do not query unused slots or invent a dummy texture.
// Current snapshots cover CPU-authoritative 2D and cube views. Volume and
// depth sampling remain explicit unsupported cases.
template <class Device, class Lookup, class Shader>
LiveSamplerResult capture_live_samplers(const Device &device, Lookup lookup, const Shader &shader,
                                        const SamplerCaps &caps, LiveSamplerPlan &out) {
    LiveSamplerPlan p;
    p.sampled = shader.sampled_stages;
    if (shader.bound_stages != shader.sampled_stages)
        return {LiveSamplerStatus::invalid_plan};
    for (uint32_t stage = 0; stage < 16; ++stage) {
        const uint16_t bit = uint16_t(1u << stage);
        if (!(p.sampled & bit))
            continue;
        const auto bound = device.texture(stage);
        if (bound.status.code != decltype(bound.status.code)::Ok)
            return {LiveSamplerStatus::getter_failed, stage};
        if (!bound.value) {
            p.unbound |= bit;
            continue;
        }
        if ((shader.volume_stages | shader.depth_stages) & bit)
            return {LiveSamplerStatus::unsupported_texture, stage};
        const auto *resource = lookup(bound.value);
        if (!resource)
            return {LiveSamplerStatus::missing_resource, stage};
        const auto result = resource->texture_descriptor();
        const auto lod = resource->lod();
        if (result.status.code != decltype(result.status.code)::Ok ||
            lod.status.code != decltype(lod.status.code)::Ok)
            return {LiveSamplerStatus::getter_failed, stage};
        const auto &d = result.descriptor;
        const bool cube = d.resource_type == 5;
        if ((d.resource_type != 3 && !cube) || cube != ((shader.cube_stages & bit) != 0) ||
            d.depth != 1 || !d.levels || d.pool > 1 || (d.usage & 0x402u) ||
            !(d.format == 21 || d.format == 22 || d.format == 23 || d.format == 111 ||
              d.format == 0x31545844 || d.format == 0x33545844 || d.format == 0x35545844 ||
              d.format == 28))
            return {LiveSamplerStatus::unsupported_texture, stage, 0, d.resource_type};
        if (lod.value)
            return {LiveSamplerStatus::unsupported_view, stage};
        SamplerState sampler;
        for (uint32_t state = 1; state <= 13; ++state) {
            const auto v = device.sampler_state(stage, state);
            if (v.status.code != decltype(v.status.code)::Ok)
                return {LiveSamplerStatus::getter_failed, stage, state};
            // ELEMENTINDEX selects a multi-element texture, which this path
            // does not expose. DMAPOFFSET applies only to D3DDMAPSAMPLER,
            // not the ordinary 0..15 texture samplers captured here.
            if (state == 12) {
                if (v.value)
                    return {LiveSamplerStatus::unsupported_state, stage, state, v.value};
                continue;
            }
            if (state == 13)
                continue;
            if (!sampler.set(state, state == 11 ? uint32_t(v.value != 0) : v.value))
                return {LiveSamplerStatus::unsupported_state, stage, state, v.value};
        }
        SamplerPlan s;
        const auto planned = sampler.plan(caps, {d.levels, false}, s);
        if (planned != SamplerResult::ok || s.first_level != 0)
            return {LiveSamplerStatus::unsupported_view, stage, 0, uint32_t(planned)};
        // specialize.rs emits PSP.lod_bias in textureSampleBias. GL adds
        // sampler LOD bias to shader bias; applying both doubles guest bias.
        s.lod_bias = 0.f;
        p.stages[stage] = {bound.value, d.levels, s, cube ? 0x8513u : 0x0de1u};
        p.bound |= bit;
    }
    out = p;
    return {};
}

#if defined(_WIN32)
#define D9_SAMPLER_CALL __stdcall
#else
#define D9_SAMPLER_CALL
#endif
struct LiveSamplerApi {
    void(D9_SAMPLER_CALL *GenSamplers)(int32_t, uint32_t *) = nullptr;
    void(D9_SAMPLER_CALL *DeleteSamplers)(int32_t, const uint32_t *) = nullptr;
    void(D9_SAMPLER_CALL *BindSampler)(uint32_t, uint32_t) = nullptr;
    void(D9_SAMPLER_CALL *ActiveTexture)(uint32_t) = nullptr;
    void(D9_SAMPLER_CALL *BindTexture)(uint32_t, uint32_t) = nullptr;
    void(D9_SAMPLER_CALL *SamplerParameteri)(uint32_t, uint32_t, int32_t) = nullptr;
    void(D9_SAMPLER_CALL *SamplerParameterf)(uint32_t, uint32_t, float) = nullptr;
    void(D9_SAMPLER_CALL *SamplerParameterfv)(uint32_t, uint32_t, const float *) = nullptr;
    uint32_t(D9_SAMPLER_CALL *GetError)() = nullptr;
    bool complete() const {
        return GenSamplers && DeleteSamplers && BindSampler && ActiveTexture && BindTexture &&
               SamplerParameteri && SamplerParameterf && SamplerParameterfv && GetError;
    }
};
#undef D9_SAMPLER_CALL

inline bool load_live_sampler_api(void *(*resolve)(void *, const char *), void *context,
                                  LiveSamplerApi &out, std::string &error) {
    LiveSamplerApi api;
    if (!resolve) {
        error = "null GL sampler resolver";
        return false;
    }
#define D9_LOAD(name)                                                                              \
    api.name = reinterpret_cast<decltype(api.name)>(resolve(context, "gl" #name));                 \
    if (!api.name) {                                                                               \
        error = "missing gl" #name;                                                                \
        return false;                                                                              \
    }
    D9_LOAD(GenSamplers)
    D9_LOAD(DeleteSamplers)
    D9_LOAD(BindSampler)
    D9_LOAD(ActiveTexture)
    D9_LOAD(BindTexture)
    D9_LOAD(SamplerParameteri)
    D9_LOAD(SamplerParameterf)
    D9_LOAD(SamplerParameterfv)
    D9_LOAD(GetError)
#undef D9_LOAD
    out = api;
    error.clear();
    return true;
}

// One sampler object per stage, not per texture. Resolving all texture
// objects BEFORE binding matters: uploads can replace names and change
// active texture bindings. Resolver must return the latest object and not
// evict anything in this draw; identical resource IDs resolve once.
class LiveSamplerBindings {
  public:
    using Current = bool (*)(void *);
    LiveSamplerBindings(LiveSamplerApi api, Current current, void *context)
        : api_(api), current_(current), context_(context) {}
    LiveSamplerBindings(const LiveSamplerBindings &) = delete;
    LiveSamplerBindings &operator=(const LiveSamplerBindings &) = delete;

    LiveSamplerResult initialize() {
        if (!is_current())
            return {LiveSamplerStatus::wrong_context};
        if (ready_)
            return {LiveSamplerStatus::invalid_plan};
        if (!api_.complete())
            return {LiveSamplerStatus::missing_entrypoint};
        if (auto e = api_.GetError())
            return {LiveSamplerStatus::driver_error, 0, 0, 0, e};
        api_.GenSamplers(16, ids_.data());
        auto e = api_.GetError();
        bool complete = true;
        for (auto id : ids_)
            complete &= id != 0;
        if (e || !complete) {
            shutdown();
            return {LiveSamplerStatus::driver_error, 0, 0, 0, e};
        }
        ready_ = true;
        return {};
    }

    // Shader must have been translated with plan.unbound. Its actual
    // bound_stages must equal plan.bound; check before touching GL.
    // Caller owns texture lifetime and context; no draw on any failure.
    template <class ResolveTexture>
    LiveSamplerResult bind(const LiveSamplerPlan &p, uint16_t shader_bound,
                           ResolveTexture resolve_texture) {
        if (!is_current())
            return {LiveSamplerStatus::wrong_context};
        if (!ready_ || p.bound != shader_bound || (p.bound & p.unbound) ||
            (p.bound | p.unbound) != p.sampled)
            return {LiveSamplerStatus::invalid_plan};
        if (auto e = api_.GetError())
            return {LiveSamplerStatus::driver_error, 0, 0, 0, e};
        std::array<uint32_t, 16> objects{};
        for (uint32_t stage = 0; stage < 16; ++stage) {
            if (!(p.bound & (1u << stage)))
                continue;
            const auto &s = p.stages[stage];
            if (!s.id || !s.levels || s.sampler.first_level || s.sampler.srgb ||
                s.sampler.lod_bias != 0.f || (s.target != 0x0de1 && s.target != 0x8513))
                return {LiveSamplerStatus::invalid_plan, stage};
            for (uint32_t prior = 0; prior < stage; ++prior)
                if (p.stages[prior].id == s.id && objects[prior]) {
                    objects[stage] = objects[prior];
                    break;
                }
            if (!objects[stage])
                objects[stage] = resolve_texture(s.id);
            if (!objects[stage])
                return {LiveSamplerStatus::missing_resource, stage};
        }
        for (uint32_t stage = 0; stage < 16; ++stage) {
            api_.ActiveTexture(0x84c0 + stage);
            api_.BindTexture(p.stages[stage].target, objects[stage]);
            if (objects[stage])
                apply_sampler_state(api_, ids_[stage], p.stages[stage].sampler);
            api_.BindSampler(stage, objects[stage] ? ids_[stage] : 0);
            if (auto e = api_.GetError())
                return {LiveSamplerStatus::driver_error, stage, 0, 0, e};
        }
        api_.ActiveTexture(0x84c0);
        if (auto e = api_.GetError())
            return {LiveSamplerStatus::driver_error, 0, 0, 0, e};
        return {};
    }

    LiveSamplerResult shutdown() {
        if (!is_current())
            return {LiveSamplerStatus::wrong_context};
        if (!api_.DeleteSamplers || !api_.GetError)
            return {LiveSamplerStatus::missing_entrypoint};
        const auto initial_error = api_.GetError();
        api_.DeleteSamplers(16, ids_.data());
        ids_.fill(0);
        ready_ = false;
        const auto error = api_.GetError();
        if (initial_error || error)
            return {LiveSamplerStatus::driver_error, 0, 0, 0,
                    initial_error ? initial_error : error};
        return {};
    }
    // Only after permanent context destruction.
    void abandon_context() {
        ids_.fill(0);
        ready_ = false;
    }

  private:
    bool is_current() const {
        return current_ && current_(context_);
    }
    LiveSamplerApi api_;
    Current current_;
    void *context_;
    std::array<uint32_t, 16> ids_{};
    bool ready_ = false;
};

} // namespace d3d9_gl
