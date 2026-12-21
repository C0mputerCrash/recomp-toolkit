#include "../audio/resample.h"
#include <cmath>
#include <cstdio>
#include <vector>

static void reference(const float *left, const float *right, int n, bool loop, double pos,
                      float &l, float &r) {
    const int i = int(pos);
    const float frac = float(pos - i);
    l = r = 0;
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
        l += left[j] * w;
        r += right[j] * w;
    }
}

int main() {
    unsigned seed = 0x12345678;
    unsigned cases = 0;
    for (int n : {1, 2, 3, 4, 5, 6, 7, 16, 63, 512}) {
        std::vector<float> left(n), right(n);
        for (auto *channel : {&left, &right})
            for (float &v : *channel) {
                seed = seed * 1664525u + 1013904223u;
                v = float(int(seed >> 16) - 32768) / 32768.f;
            }
        for (bool loop : {false, true})
            for (int p = -24; p <= (n + 3) * 8; ++p) {
                const double pos = double(p) / 8;
                float l, r, a, b;
                reference(left.data(), right.data(), n, loop, pos, a, b);
                audio_resample::sample(left.data(), right.data(), n, loop, pos, &l, &r);
                if (std::abs(l - a) > 0.000001f || std::abs(r - b) > 0.000001f) {
                    std::fprintf(stderr, "resample mismatch n=%d loop=%d pos=%f\n", n, loop, pos);
                    return 1;
                }
                ++cases;
            }
        for (int trial = 0; trial < 10000; ++trial) {
            seed = seed * 1664525u + 1013904223u;
            const double pos = double(seed) / 4294967296.0 * (n + 4) - 2;
            const bool loop = (seed & 1u) != 0;
            float l, r, a, b;
            reference(left.data(), right.data(), n, loop, pos, a, b);
            audio_resample::sample(left.data(), right.data(), n, loop, pos, &l, &r);
            if (std::abs(l - a) > 0.000002f || std::abs(r - b) > 0.000002f) {
                std::fprintf(stderr, "fractional resample mismatch n=%d pos=%f\n", n, pos);
                return 1;
            }
            ++cases;
        }
    }
    std::printf("Audio resample: %u cases passed\n", cases);
}
