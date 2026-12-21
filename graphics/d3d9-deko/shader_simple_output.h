#pragma once

#include <string>
#include <utility>

namespace d3d9_deko {

// Remove only the three guarded D3D9 output operations whose state is
// guaranteed disabled by the caller. Keep the original shader as a fallback.
inline bool specialize_pixel_simple_output(std::string &source) {
    constexpr char pixel[] = "#define D9_PIXEL 1\n";
    constexpr char marker[] = "// D9 pixel without alpha test, fog or sRGB conversion\n";
    if (source.find("#define D9_JIT 1\n") == std::string::npos ||
        source.find(pixel) == std::string::npos || source.find(marker) != std::string::npos)
        return false;
    constexpr const char *guards[] = {"if(params[1].x>0.5){", "if(params[1].w>0.5){",
                                      "if(params[4].x>0.5){"};
    // Work on a copy so a malformed shader never leaves a partial rewrite.
    std::string result = source;
    for (const char *guard : guards) {
        const auto start = result.find(guard);
        if (start == std::string::npos || result.find(guard, start + 1) != std::string::npos)
            return false;
        auto pos = start + std::char_traits<char>::length(guard);
        unsigned depth = 1;
        while (pos < result.size() && depth) {
            if (result[pos] == '{')
                ++depth;
            else if (result[pos] == '}')
                --depth;
            ++pos;
        }
        if (depth)
            return false;
        result.erase(start, pos - start);
    }
    result.insert(result.find(pixel) + sizeof(pixel) - 1, marker);
    source = std::move(result);
    return true;
}

} // namespace d3d9_deko
