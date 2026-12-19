#pragma once

#include "shader_program.h"

namespace d3d9_deko {

std::string specialize(const ShaderProgram &program, bool pixel, const char *common,
                       const char *vertex, const char *fragment);

} // namespace d3d9_deko
