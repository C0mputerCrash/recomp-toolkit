#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace d3d9_gl {

struct SamplerCaps {
    bool mirror_once = false;
    bool anisotropy = false;
    float max_anisotropy = 1.f;
    float max_lod_bias = 0.f;
};

// Information about a particular resource. Levels must be contiguous and
// defined from mip 0. srgb_view means the caller can actually bind a
// compatible sRGB-decoding view/resource, not merely that GL supports sRGB.
struct SamplerTexture {
    uint32_t levels = 0;
    bool srgb_view = false;
};

struct SamplerPlan {
    std::array<uint32_t, 3> wrap = {0x2901, 0x2901, 0x2901}; // REPEAT
    uint32_t mag = 0x2600, min = 0x2600;                     // NEAREST
    std::array<float, 4> border = {0, 0, 0, 0};
    float lod_bias = 0.f, anisotropy = 1.f;
    bool set_anisotropy = false;
    // Resource/view contract, not sampler parameters:
    uint32_t first_level = 0, level_count = 1;
    bool srgb = false;
};

enum class SamplerResult {
    ok,
    invalid_texture,
    unsupported_mirror_once,
    unsupported_anisotropy,
    unsupported_lod_bias,
    unsupported_srgb,
};

class SamplerState {
    std::array<uint32_t, 3> address_ = {1, 1, 1};
    uint32_t border_ = 0, mag_ = 1, min_ = 1, mip_ = 0;
    float lod_bias_ = 0.f;
    uint32_t first_level_ = 0, max_anisotropy_ = 1;
    bool srgb_ = false;

  public:
    // D3DSAMPLERSTATETYPE values. Keep unsupported modes explicit instead
    // of approximating their behavior. A rejected update leaves state intact.
    bool set(uint32_t state, uint32_t value) {
        switch (state) {
        case 1:
        case 2:
        case 3:
            if (value < 1 || value > 5)
                return false;
            address_[state - 1] = value;
            return true;
        case 4:
            border_ = value;
            return true;
        case 5:
            // Anisotropic magnification is not modeled by this GL subset.
            if (value < 1 || value > 2)
                return false;
            mag_ = value;
            return true;
        case 6:
            if (value < 1 || value > 3)
                return false;
            min_ = value;
            return true;
        case 7:
            if (value > 2)
                return false;
            mip_ = value;
            return true;
        case 8: {
            static_assert(sizeof(float) == sizeof(value), "DWORD float representation");
            float bias;
            memcpy(&bias, &value, sizeof bias);
            if (!std::isfinite(bias))
                return false;
            lod_bias_ = bias == 0.f ? 0.f : bias;
            return true;
        }
        case 9:
            first_level_ = value;
            return true;
        case 10:
            if (!value)
                return false;
            max_anisotropy_ = value;
            return true;
        case 11:
            if (value > 1)
                return false;
            srgb_ = value != 0;
            return true;
        default:
            return false;
        }
    }

    // Transactional planning: leave out untouched on failure. Do not silently
    // clamp mip index/anisotropy or invent missing sRGB capabilities.
    SamplerResult plan(const SamplerCaps &caps, const SamplerTexture &texture,
                       SamplerPlan &out) const {
        if (!texture.levels || first_level_ >= texture.levels)
            return SamplerResult::invalid_texture;
        SamplerPlan p;
        constexpr uint32_t wraps[] = {0x2901, 0x8370, 0x812f, 0x812d, 0x8743};
        for (unsigned i = 0; i < 3; ++i) {
            if (address_[i] == 5 && !caps.mirror_once)
                return SamplerResult::unsupported_mirror_once;
            p.wrap[i] = wraps[address_[i] - 1];
        }
        p.border = {float((border_ >> 16) & 255) / 255.f, float((border_ >> 8) & 255) / 255.f,
                    float(border_ & 255) / 255.f, float(border_ >> 24) / 255.f};
        p.mag = mag_ == 1 ? 0x2600 : 0x2601;
        const bool linear = min_ != 1;
        constexpr uint32_t filters[3][2] = {{0x2600, 0x2601}, {0x2700, 0x2701}, {0x2702, 0x2703}};
        p.min = filters[mip_][linear ? 1 : 0];
        p.set_anisotropy = caps.anisotropy;
        if (min_ == 3) {
            if (!caps.anisotropy || !std::isfinite(caps.max_anisotropy) ||
                double(max_anisotropy_) > double(caps.max_anisotropy))
                return SamplerResult::unsupported_anisotropy;
            p.anisotropy = float(max_anisotropy_);
        }
        // With MIPFILTER=NONE there is only one exposed level and no LOD
        // bias is needed. A mipmapped sampler uses the configured bias.
        if (mip_ && lod_bias_ != 0.f) {
            if (!std::isfinite(caps.max_lod_bias) || caps.max_lod_bias < 0.f ||
                std::abs(lod_bias_) > caps.max_lod_bias)
                return SamplerResult::unsupported_lod_bias;
            p.lod_bias = lod_bias_;
        }
        if (srgb_ && !texture.srgb_view)
            return SamplerResult::unsupported_srgb;
        p.first_level = first_level_;
        p.level_count = mip_ ? texture.levels - first_level_ : 1;
        p.srgb = srgb_;
        out = p;
        return SamplerResult::ok;
    }
};

// Only sampler-object state. The caller must bind a texture resource/view
// exposing the plan's levels and encoding; never mutate a shared texture's
// BASE_LEVEL/MAX_LEVEL/internal format just to satisfy another sampler.
// The caller owns sampler lifetime, unit binding, GL error checks, and
// capabilities. This adapter does not create views or emulate sRGB.
template <class Gl>
inline void apply_sampler_state(Gl &gl, uint32_t sampler, const SamplerPlan &p) {
    gl.SamplerParameteri(sampler, 0x2802, int(p.wrap[0])); // WRAP_S
    gl.SamplerParameteri(sampler, 0x2803, int(p.wrap[1])); // WRAP_T
    gl.SamplerParameteri(sampler, 0x8072, int(p.wrap[2])); // WRAP_R
    gl.SamplerParameteri(sampler, 0x2800, int(p.mag));
    gl.SamplerParameteri(sampler, 0x2801, int(p.min));
    gl.SamplerParameterfv(sampler, 0x1004, p.border.data());
    gl.SamplerParameterf(sampler, 0x8501, p.lod_bias);
    gl.SamplerParameterf(sampler, 0x813a, -1000.f); // MIN_LOD
    gl.SamplerParameterf(sampler, 0x813b, 1000.f);  // MAX_LOD
    gl.SamplerParameteri(sampler, 0x884c, 0);       // COMPARE_MODE = NONE
    if (p.set_anisotropy)
        gl.SamplerParameterf(sampler, 0x84fe, p.anisotropy);
}

} // namespace d3d9_gl
