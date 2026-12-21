#include "../../d3d9-deko/texture_sampling_cache.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main() {
    d3d9_gl::NativeDeviceSnapshot state;
    d3d9_deko::TextureSamplingKey key;
    state.textures[0] = 10;
    state.textures[3] = 20;
    state.textures[17] = 30;
    state.sampler_state_valid[0].set(5);
    state.sampler_states[0][5] = 1;
    key.capture(state, true, 0x9);
    assert(key.matches(state, true, 0x9));
    state.textures[1] = 99;
    state.sampler_states[1][5] = 2;
    state.textures[17] = 31;
    assert(key.matches(state, true, 0x9));
    state.sampler_states[0][5] = 2;
    assert(!key.matches(state, true, 0x9));
    state.sampler_states[0][5] = 1;
    state.sampler_state_valid[0].reset(5);
    assert(!key.matches(state, true, 0x9));
    state.sampler_state_valid[0].set(5);
    state.textures[3] = 21;
    assert(!key.matches(state, true, 0x9));

    state.textures[3] = 0;
    key.capture(state, true, 0x9);
    state.sampler_state_valid[3].set(5);
    state.sampler_states[3][5] = 123;
    assert(key.matches(state, true, 0x9));
    state.textures[3] = 1;
    assert(!key.matches(state, true, 0x9));

    key.capture(state, false, 1);
    state.textures[0] = 40;
    assert(key.matches(state, false, 1));
    state.textures[17] = 32;
    assert(!key.matches(state, false, 1));
}
