#pragma once

#include "lanczos_kernel.h"

namespace audio_resample {
static_assert(audio_lanczos::weights[0] == 1.0f &&
                  audio_lanczos::weights[audio_lanczos::samples_per_unit] == 0.0f &&
                  audio_lanczos::weights[2 * audio_lanczos::samples_per_unit] == 0.0f &&
                  audio_lanczos::weights[3 * audio_lanczos::samples_per_unit] == 0.0f,
              "Integer-position resampling requires an interpolating kernel");

template <class Samples>
inline void interior(Samples left, Samples right, int i, float frac, float *l, float *r) {
    constexpr unsigned unit = audio_lanczos::samples_per_unit;
    const float scaled = frac * float(unit);
    const unsigned index = static_cast<unsigned>(scaled);
    const float t = scaled - float(index);
    const auto &table = audio_lanczos::weights;
    auto forward = [&](unsigned base) {
        return table[base + index] + t * (table[base + index + 1] - table[base + index]);
    };
    auto backward = [&](unsigned base) {
        return table[base - index] + t * (table[base - index - 1] - table[base - index]);
    };
    const float weights[] = {forward(2 * unit), forward(unit),      forward(0),
                             backward(unit),    backward(2 * unit), backward(3 * unit)};
    float sl = 0, sr = 0;
    for (int k = 0; k < 6; ++k) {
        sl += left[i + k - 2] * weights[k];
        sr += right[i + k - 2] * weights[k];
    }
    *l = sl;
    *r = sr;
}

// n is positive and both channels contain n finite PCM samples.
template <class Samples>
inline void sample(Samples left, Samples right, int n, bool loop, double pos, float *l, float *r) {
    const int i = int(pos);
    const float frac = float(pos - i);
    if (frac == 0.0f) {
        // The table is exactly 1 at the center and 0 at integer offsets.
        int j = i;
        if (j < 0 || j >= n) {
            if (loop) {
                j %= n;
                if (j < 0)
                    j += n;
            } else {
                j = j < 0 ? 0 : n - 1;
            }
        }
        *l = left[j];
        *r = right[j];
        return;
    }
    if (i >= 2 && i <= n - 4 && frac > 0.0f && frac < 1.0f) {
        interior(left, right, i, frac, l, r);
        return;
    }
    float sl = 0.0f, sr = 0.0f;
    {
        for (int k = -2; k <= 3; ++k) {
            int j = i + k;
            if (loop) {
                j %= n;
                if (j < 0)
                    j += n;
            } else if (j < 0) {
                j = 0;
            } else if (j >= n) {
                j = n - 1;
            }
            const float w = audio_lanczos::weight(frac - float(k));
            sl += left[j] * w;
            sr += right[j] * w;
        }
    }
    *l = sl;
    *r = sr;
}
} // namespace audio_resample
