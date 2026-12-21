#pragma once

#include <cstddef>
#include <cstring>

// Compare only statically addressed registers. Shader-local definitions override
// device constants, and registers beyond the uploaded range are not visible.
template <class Registers, class Definitions>
bool shader_float_inputs_match(const Registers &registers, const Definitions &definitions,
                               const float *cached, const float *source, std::size_t source_floats,
                               std::size_t uploaded_registers) {
    for (const auto reg : registers) {
        if (reg >= uploaded_registers || reg >= source_floats / 4)
            continue;
        if (std::memcmp(cached + reg * 4, source + reg * 4, 4 * sizeof(float)) &&
            definitions.find(reg) == definitions.end())
            return false;
    }
    return true;
}
