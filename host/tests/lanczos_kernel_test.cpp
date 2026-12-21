#include "../audio/lanczos_kernel.h"
#include <cmath>
#include <cstdio>
#include <limits>

int main() {
    constexpr double pi = 3.14159265358979323846;
    double worst = 0;
    int failures = 0;
    for (unsigned i = 1; i < 300000; ++i) {
        const float x = float(i) / 100000.f;
        const double px = pi * double(x);
        const double reference = 3 * std::sin(px) * std::sin(px / 3) / (px * px);
        const float actual = audio_lanczos::weight(x);
        worst = std::fmax(worst, std::abs(double(actual) - reference));
        failures += actual != audio_lanczos::weight(-x);
    }
    failures += worst > 0.000002;
    failures += audio_lanczos::weight(0) != 1 || audio_lanczos::weight(3) != 0 ||
                audio_lanczos::weight(-3) != 0 ||
                audio_lanczos::weight(std::numeric_limits<float>::quiet_NaN()) != 0;
    std::printf("Lanczos max error %.9g, failures %d\n", worst, failures);
    return failures ? 1 : 0;
}
