#include "../../d3d9-deko/shader_2d.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main() {
    std::array<std::uint32_t, 16> flags{};
    assert(d3d9_deko::pixel_samplers_are_2d(0xffff, flags));
    for (unsigned kind = 1; kind <= 3; ++kind) {
        flags[3] = kind;
        assert(!d3d9_deko::pixel_samplers_are_2d(1u << 3, flags));
        assert(d3d9_deko::pixel_samplers_are_2d(1u << 2, flags));
        flags[3] |= 4;
        assert(d3d9_deko::pixel_samplers_are_2d(1u << 3, flags));
    }
    flags[3] = 8 | 16;
    assert(d3d9_deko::pixel_samplers_are_2d(1u << 3, flags));
    std::string source =
        "#define D9_JIT 1\n#define D9_PIXEL 1\n"
        "vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {\n"
        "    if(true) {\n    }\n}\nvoid main(){}\n";
    assert(d3d9_deko::specialize_pixel_sampler_2d(source));
    assert(source.find("sampler2D(handle)") != std::string::npos);
    assert(source.find("void main(){}") != std::string::npos);
    const auto once = source;
    assert(!d3d9_deko::specialize_pixel_sampler_2d(source) || source == once);
    std::string invalid = "#define D9_JIT 1\n";
    assert(!d3d9_deko::specialize_pixel_sampler_2d(invalid));
}
