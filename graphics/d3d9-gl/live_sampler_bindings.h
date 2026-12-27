#pragma once

#include "sampler_state.h"
#include "color_target_format.h"

#include <string>
#include <string_view>

namespace d3d9_gl {

struct SamplerCapabilityApi {
    const unsigned char *(*get_string_i)(uint32_t, uint32_t) = nullptr;
    void (*get_integer_v)(uint32_t, int32_t *) = nullptr;
    void (*get_float_v)(uint32_t, float *) = nullptr;

    bool complete() const {
        return get_string_i && get_integer_v && get_float_v;
    }
};

inline bool query_sampler_caps(const SamplerCapabilityApi &api, SamplerCaps &out,
                               std::string &error) {
    if (!api.complete()) {
        error = "OpenGL sampler capability query is missing an entrypoint";
        return false;
    }

    constexpr uint32_t gl_extensions = 0x1f03;
    constexpr uint32_t gl_num_extensions = 0x821d;
    constexpr uint32_t gl_max_texture_lod_bias = 0x84fd;
    constexpr uint32_t gl_max_texture_max_anisotropy = 0x84ff;
    int32_t extension_count = 0;
    api.get_integer_v(gl_num_extensions, &extension_count);
    if (extension_count < 0) {
        error = "OpenGL returned a negative extension count";
        return false;
    }

    SamplerCaps caps{};
    api.get_float_v(gl_max_texture_lod_bias, &caps.max_lod_bias);
    if (!std::isfinite(caps.max_lod_bias) || caps.max_lod_bias < 0.f) {
        error = "OpenGL returned an invalid maximum texture LOD bias";
        return false;
    }

    bool anisotropy_extension = false;
    for (int32_t index = 0; index < extension_count; ++index) {
        const auto *extension = api.get_string_i(gl_extensions, uint32_t(index));
        if (!extension) {
            error = "OpenGL returned a null extension name";
            return false;
        }
        const std::string_view name(reinterpret_cast<const char *>(extension));
        anisotropy_extension |= name == "GL_EXT_texture_filter_anisotropic" ||
                                name == "GL_ARB_texture_filter_anisotropic";
    }
    if (anisotropy_extension) {
        api.get_float_v(gl_max_texture_max_anisotropy, &caps.max_anisotropy);
        if (!std::isfinite(caps.max_anisotropy) || caps.max_anisotropy < 1.f) {
            error = "OpenGL returned an invalid maximum texture anisotropy";
            return false;
        }
        caps.anisotropy = true;
    }
    out = caps;
    error.clear();
    return true;
}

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

inline const char *live_texture_reject_reason(uint32_t state) {
    switch (state) {
    case 1:
        return "resource_type";
    case 2:
        return "shader_view_mismatch";
    case 3:
        return "depth";
    case 4:
        return "missing_mip_levels";
    case 5:
        return "unsupported_pool";
    case 6:
        return "unsupported_usage";
    case 7:
        return "format";
    case 8:
        return "shader_requires_depth_view";
    default:
        return "unknown_texture_constraint";
    }
}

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
// GL texture units: 0..15 are D3D9 pixel samplers, 16..19 are the vertex
// samplers D3DVERTEXTEXTURESAMPLER0..3 (D3D9 stages 257..260).
constexpr uint32_t live_sampler_units = 20;
constexpr uint32_t live_vertex_sampler_unit = 16;
inline uint32_t live_sampler_device_stage(uint32_t unit) {
    return unit < live_vertex_sampler_unit ? unit : 257u + (unit - live_vertex_sampler_unit);
}

struct LiveSamplerPlan {
    uint32_t sampled = 0, bound = 0, unbound = 0;
    std::array<LiveSamplerStage, live_sampler_units> stages{};
};

// Lookup must return an owner-checked D3d9HostResource (or equivalent).
// Default translation metadata includes sampled stages before unbound
// specialization. Do not query unused slots or invent a dummy texture.
// Current snapshots cover CPU-authoritative 2D, cube and volume views. Depth
// sampling remains an explicit unsupported case.
template <class Device, class Lookup, class Shader>
LiveSamplerResult capture_live_samplers(const Device &device, Lookup lookup, const Shader &shader,
                                        const SamplerCaps &caps, LiveSamplerPlan &out) {
    LiveSamplerPlan p;
    p.sampled = shader.sampled_stages;
    if (shader.bound_stages != shader.sampled_stages)
        return {LiveSamplerStatus::invalid_plan};
    if (p.sampled >> live_sampler_units)
        return {LiveSamplerStatus::invalid_plan};
    for (uint32_t stage = 0; stage < live_sampler_units; ++stage) {
        const uint32_t bit = 1u << stage;
        if (!(p.sampled & bit))
            continue;
        const uint32_t device_stage = live_sampler_device_stage(stage);
        const auto bound = device.texture(device_stage);
        if (bound.status.code != decltype(bound.status.code)::Ok)
            return {LiveSamplerStatus::getter_failed, stage};
        if (!bound.value) {
            p.unbound |= bit;
            continue;
        }
        if (shader.depth_stages & bit)
            return {LiveSamplerStatus::unsupported_texture, stage, 8, 2};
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
        const bool volume = d.resource_type == 4;
        if (d.resource_type != 3 && !cube && !volume)
            return {LiveSamplerStatus::unsupported_texture, stage, 1, d.resource_type};
        if (cube != ((shader.cube_stages & bit) != 0))
            return {LiveSamplerStatus::unsupported_texture, stage, 2, uint32_t(cube)};
        if (volume != ((shader.volume_stages & bit) != 0))
            return {LiveSamplerStatus::unsupported_texture, stage, 3, uint32_t(volume)};
        if ((!volume && d.depth != 1) || !d.depth)
            return {LiveSamplerStatus::unsupported_texture, stage, 3, d.depth};
        if (!d.levels)
            return {LiveSamplerStatus::unsupported_texture, stage, 4, d.levels};
        if (d.pool > 1)
            return {LiveSamplerStatus::unsupported_texture, stage, 5, d.pool};
        const bool depth_format =
            d.format == 71 || d.format == 75 || d.format == 77 || d.format == 80;
        const bool depth_texture = (d.usage & 2u) && depth_format && d.pool == 0 && d.levels == 1;
        if ((d.usage & 0x400u) || ((d.usage & 2u) && !depth_texture))
            return {LiveSamplerStatus::unsupported_texture, stage, 6, d.usage};
        if (!(d.format == 21 || d.format == 22 || d.format == 23 || float_color_format(d.format) ||
              d.format == 0x31545844 || d.format == 0x33545844 || d.format == 0x35545844 ||
              d.format == 28 || d.format == 50 || d.format == 51 || depth_texture))
            return {LiveSamplerStatus::unsupported_texture, stage, 7, d.format};
        if (lod.value)
            return {LiveSamplerStatus::unsupported_view, stage};
        SamplerState sampler;
        for (uint32_t state = 1; state <= 13; ++state) {
            const auto v = device.sampler_state(device_stage, state);
            if (v.status.code != decltype(v.status.code)::Ok)
                return {LiveSamplerStatus::getter_failed, stage, state};
            // ELEMENTINDEX selects a multi-element texture, which this path
            // does not expose. DMAPOFFSET applies only to D3DDMAPSAMPLER,
            // not the pixel or vertex texture samplers captured here.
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
        p.stages[stage] = {bound.value, d.levels, s, cube ? 0x8513u : volume ? 0x806fu : 0x0de1u};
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
        api_.GenSamplers(int32_t(ids_.size()), ids_.data());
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
    LiveSamplerResult bind(const LiveSamplerPlan &p, uint32_t shader_bound,
                           ResolveTexture resolve_texture) {
        if (!is_current())
            return {LiveSamplerStatus::wrong_context};
        if (!ready_ || p.bound != shader_bound || (p.bound & p.unbound) ||
            (p.bound | p.unbound) != p.sampled)
            return {LiveSamplerStatus::invalid_plan};
        if (auto e = api_.GetError())
            return {LiveSamplerStatus::driver_error, 0, 0, 0, e};
        std::array<uint32_t, live_sampler_units> objects{};
        for (uint32_t stage = 0; stage < live_sampler_units; ++stage) {
            if (!(p.bound & (1u << stage)))
                continue;
            const auto &s = p.stages[stage];
            if (!s.id || !s.levels || s.sampler.first_level || s.sampler.srgb ||
                s.sampler.lod_bias != 0.f ||
                (s.target != 0x0de1 && s.target != 0x8513 && s.target != 0x806f))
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
        for (uint32_t stage = 0; stage < live_sampler_units; ++stage) {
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
        api_.DeleteSamplers(int32_t(ids_.size()), ids_.data());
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
    std::array<uint32_t, live_sampler_units> ids_{};
    bool ready_ = false;
};

} // namespace d3d9_gl
