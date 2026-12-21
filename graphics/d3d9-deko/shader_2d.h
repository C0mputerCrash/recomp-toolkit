#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace d3d9_deko {
// The generic sampler supports 2D, cube, volume and shadow textures. This
// variant is valid only while every sampled pixel slot is null or ordinary 2D.
inline bool pixel_samplers_are_2d(std::uint32_t mask, const std::array<std::uint32_t, 16> &flags) {
    for (unsigned n = 0; n < flags.size(); ++n)
        if ((mask & (1u << n)) && !(flags[n] & 4u) && (flags[n] & 3u))
            return false;
    return true;
}

inline bool specialize_pixel_sampler_2d(std::string &source) {
    constexpr char signature[] =
        "vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {";
    if (source.find("#define D9_JIT 1\n") == std::string::npos ||
        source.find("#define D9_PIXEL 1\n") == std::string::npos ||
        source.find("// D9 pixel shader with 2D samplers only\n") != std::string::npos)
        return false;
    const auto start = source.find(signature);
    if (start == std::string::npos)
        return false;
    const auto end = source.find("\n}\n", start);
    if (end == std::string::npos)
        return false;
    constexpr char replacement[] = R"(// D9 pixel shader with 2D samplers only
vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {
    uint n=slot&15u, flags=uniformComponent(sampleFlags[n>>2u],n&3u);
    if((flags&4u)!=0u) return vec4(0.0,0.0,0.0,1.0);
    uvec2 handle=uvec2(uniformComponent(handles[n>>2u],n&3u),0u);
    if(projected) coord.xyz/=coord.w;
    float lod=uniformComponent(lodBias[n>>2u],n&3u)+(bias?coord.w:0.0);
    if((flags&16u)!=0u) coord.y=1.0-coord.y;
    vec4 color=explicitLod?textureLod(sampler2D(handle),coord.xy,coord.w):texture(sampler2D(handle),coord.xy,lod);
    return (flags&8u)!=0u?vec4(0.0,0.0,0.0,color.a):color;
}
)";
    source.replace(start, end + 3 - start, replacement);
    return true;
}
} // namespace d3d9_deko
