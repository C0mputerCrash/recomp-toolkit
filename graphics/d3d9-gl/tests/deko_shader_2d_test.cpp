#include "../../d3d9-deko/shader_2d.h"
#include "../../d3d9-deko/shader_simple_output.h"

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

    const std::string original =
        "#define D9_JIT 1\n#define D9_PIXEL 1\n"
        "void main(){keep();if(params[1].x>0.5){if(!pass)discard;}\n"
        "if(params[1].w>0.5){if(a){fog();}else{other();}}\n"
        "if(params[4].x>0.5){{convert();}}\ncolors[0]=o0;}\n";
    auto simple = original;
    assert(d3d9_deko::specialize_pixel_simple_output(simple));
    assert(simple.find("keep();") != std::string::npos);
    assert(simple.find("colors[0]=o0;") != std::string::npos);
    assert(simple.find("discard") == std::string::npos);
    assert(simple.find("fog()") == std::string::npos);
    assert(simple.find("convert()") == std::string::npos);
    const auto specialized = simple;
    assert(!d3d9_deko::specialize_pixel_simple_output(simple) && simple == specialized);
    for (const auto &bad : {
             std::string("#define D9_JIT 1\n#define D9_VERTEX 1\n"),
             original.substr(0, original.find("if(params[4].x")),
             original + "if(params[1].x>0.5){}",
             original.substr(0, original.find("if(!pass)"))}) {
        auto candidate = bad;
        assert(!d3d9_deko::specialize_pixel_simple_output(candidate) && candidate == bad);
    }
}
