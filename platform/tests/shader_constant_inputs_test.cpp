#include "../shader_constant_inputs.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <vector>

int main() {
    std::array<float, 512 * 4> cached{}, source{};
    std::vector<std::uint32_t> registers;
    for (unsigned n = 0; n < 128; ++n)
        registers.push_back(n * 2);
    std::map<std::uint32_t, int> definitions{{12, 1}};
    auto matches = [&](std::size_t uploaded) {
        return shader_float_inputs_match(registers, definitions, cached.data(), source.data(),
                                         source.size(), uploaded);
    };
    int failures = 0;
    auto check = [&](bool ok) { failures += !ok; };
    check(matches(512));
    source[5 * 4] = 1; // Unreferenced register.
    check(matches(512));
    source[12 * 4] = 2; // Overridden by a shader-local definition.
    check(matches(512));
    source[200 * 4 + 3] = 3;
    check(!matches(512));
    check(matches(128)); // Outside the uploaded range.
    source[200 * 4 + 3] = 0;
    source[254 * 4] = 4;
    check(!matches(512));
    std::printf("shader constant inputs: %d failures\n", failures);
    return failures ? 1 : 0;
}
