#pragma once

#include "../d3d9-gl/native_device.h"

namespace d3d9_deko {

// A shader only observes the sampler slots it actually uses. Changes to other
// slots need not rebuild its texture constants.
class TextureSamplingKey {
  public:
    void capture(const d3d9_gl::NativeDeviceSnapshot &state, bool pixel, unsigned mask) {
        for (unsigned n = 0; n < (pixel ? 16u : 4u); ++n) {
            if (!(mask & (1u << n)))
                continue;
            const auto slot = pixel ? n : 17u + n;
            auto &key = slots_[n];
            key.texture = state.textures[slot];
            if (key.texture) {
                key.states = state.sampler_states[slot];
                key.valid = state.sampler_state_valid[slot];
            }
        }
    }

    bool matches(const d3d9_gl::NativeDeviceSnapshot &state, bool pixel, unsigned mask) const {
        for (unsigned n = 0; n < (pixel ? 16u : 4u); ++n) {
            if (!(mask & (1u << n)))
                continue;
            const auto slot = pixel ? n : 17u + n;
            const auto &key = slots_[n];
            if (key.texture != state.textures[slot])
                return false;
            // An unbound texture uses a fixed fallback and ignores sampler state.
            if (key.texture && (key.states != state.sampler_states[slot] ||
                                key.valid != state.sampler_state_valid[slot]))
                return false;
        }
        return true;
    }

  private:
    struct Slot {
        std::uint32_t texture = 0;
        std::array<std::uint32_t, 14> states{};
        std::bitset<14> valid{};
    };
    std::array<Slot, 16> slots_{};
};

} // namespace d3d9_deko
