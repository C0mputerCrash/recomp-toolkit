#pragma once

#include "lanczos_table.h"

namespace audio_lanczos {
inline float weight(float x) {
    if (!(x > -3.0f && x < 3.0f))
        return 0.0f;
    const float scaled = (x < 0.0f ? -x : x) * float(samples_per_unit);
    const unsigned index = static_cast<unsigned>(scaled);
    const float fraction = scaled - float(index);
    return weights[index] + fraction * (weights[index + 1] - weights[index]);
}
} // namespace audio_lanczos
