#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace d3d9_deko {

// Draws that differ in nothing but a few vertex constants become the instances
// of one draw. These constants then come from an array with the values of every
// instance, one after the other.
constexpr unsigned merged_vectors = 1024, merged_draws_limit = 64;

// Reads "0-3,12"; the result is sorted and has no duplicates.
inline std::vector<std::uint16_t> parse_registers(const char *text) {
    std::vector<bool> wanted(256);
    while (text && *text) {
        char *end = nullptr;
        const auto first = std::strtoul(text, &end, 10);
        if (end == text)
            break;
        auto last = first;
        if (*end == '-') {
            text = end + 1;
            last = std::strtoul(text, &end, 10);
            if (end == text)
                break;
        }
        for (auto n = first; n <= last && n < wanted.size(); ++n)
            wanted[n] = true;
        if (*end != ',')
            break;
        text = end + 1;
    }
    std::vector<std::uint16_t> result;
    for (std::size_t n = 0; n < wanted.size(); ++n)
        if (wanted[n])
            result.push_back(std::uint16_t(n));
    return result;
}

// `used` receives the registers that the shader reads, in the order of the array.
inline bool specialize_vertex_merged(std::string &source,
                                     const std::vector<std::uint16_t> &registers,
                                     std::vector<std::uint16_t> &used) {
    constexpr char inputs[] = "layout(location=0) in vec4 attributes[16];\n";
    constexpr char body[] = "void main(){\n";
    used.clear();
    if (source.find("#define D9_JIT 1\n") == std::string::npos ||
        source.find("#define D9_PIXEL 1\n") != std::string::npos ||
        source.find("uniform Merged ") != std::string::npos ||
        source.find(inputs) == std::string::npos || source.find(body) == std::string::npos)
        return false;
    std::string result = source;
    for (const auto n : registers) {
        const std::string index = std::to_string(n);
        const std::string from = "fc[" + index + ']',
                          to = "merged[first+" + std::to_string(used.size()) + ']';
        auto pos = result.find(from);
        if (pos == std::string::npos)
            continue;
        // Part of an array that the shader also reads by a computed index.
        if (result.find("fc[clamp(" + index + '+') != std::string::npos)
            return false;
        for (; pos != std::string::npos; pos = result.find(from, pos + to.size()))
            result.replace(pos, from.size(), to);
        used.push_back(n);
    }
    if (used.empty())
        return false;
    result.insert(result.find(body) + sizeof(body) - 1,
                  "int first=gl_InstanceID*" + std::to_string(used.size()) + ";\n");
    result.insert(result.find(inputs), "layout(std140, binding=2) uniform Merged { vec4 merged[" +
                                           std::to_string(merged_vectors) + "]; };\n");
    source = std::move(result);
    return true;
}

} // namespace d3d9_deko
