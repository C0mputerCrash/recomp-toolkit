#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace uam {
enum class Stage { Vertex, TessCtrl, TessEval, Geometry, Fragment, Compute };
struct Result {
    bool ok = false;
    std::vector<std::uint8_t> dksh;
    std::string log;
};
inline void init(bool = true) {}
inline void shutdown() {}
inline Result compile(Stage, const char *) {
    return {};
}
} // namespace uam
