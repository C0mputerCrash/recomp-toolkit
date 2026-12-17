#include "glsl_translator.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace d3d9_gl::shader_ir;

namespace {
constexpr std::uint32_t kEndToken = 0xffff;
constexpr std::uint32_t kParam = 0x80000000;
constexpr std::uint32_t kIdentity = 0x00e40000;
std::uint32_t dst(std::uint32_t type, std::uint32_t index, std::uint32_t mask = 15) {
    return kParam | (index & 0x7ff) | ((type & 7) << 28) | ((type & 0x18) << 8) | (mask << 16);
}
std::uint32_t src(std::uint32_t type, std::uint32_t index) {
    return kParam | (index & 0x7ff) | ((type & 7) << 28) | ((type & 0x18) << 8) | kIdentity;
}
std::uint32_t inst(std::uint32_t op, std::uint32_t count) {
    return (count << 24) | op;
}
Program decode(const std::vector<std::uint32_t> &words, bool pixel) {
    Program p;
    std::string error;
    if (!d3d9_gl::shader_ir::decode(words, pixel, &p, &error)) {
        std::cerr << "decode failed: " << error << '\n';
        assert(false);
    }
    return p;
}
GlslShaderSource translate(const Program &p, GlslShaderVariant v = {}) {
    GlslShaderSource out;
    std::string error;
    if (!translate_glsl_430(p, v, &out, &error)) {
        std::cerr << "translation failed: " << error << '\n';
        assert(false);
    }
    return out;
}
} // namespace

int main() {
    const std::vector<std::uint32_t> vs2 = {0xfffe0200, inst(31, 2), 0,         dst(1, 0),
                                            inst(1, 2), dst(4, 0),   src(1, 0), kEndToken};
    const std::vector<std::uint32_t> vs3 = {0xfffe0300,  inst(31, 2), 0,         dst(1, 0),
                                            inst(31, 2), 0,           dst(6, 0), inst(1, 2),
                                            dst(6, 0),   src(1, 0),   kEndToken};
    const std::vector<std::uint32_t> ps2 = {0xffff0200, inst(1, 2), dst(8, 0), src(2, 0),
                                            kEndToken};
    const std::vector<std::uint32_t> ps3 = {
        0xffff0300,    inst(31, 2), (2u << 27), dst(10, 0),    inst(31, 2), 0,
        dst(17, 0, 3), inst(31, 2), 0,          dst(17, 1, 1), inst(31, 2), 5,
        dst(1, 0),     inst(66, 3), dst(8, 0),  src(1, 0),     src(10, 0),  inst(2, 3),
        dst(8, 1),     src(17, 0),  src(17, 1), kEndToken};

    auto v2 = translate(decode(vs2, false));
    auto v3 = translate(decode(vs3, false));
    auto p2 = translate(decode(ps2, true));
    GlslShaderVariant variant;
    variant.mrt = true;
    variant.fog = true;
    variant.srgb_write = true;
    auto p3 = translate(decode(ps3, true), variant);
    assert(v2.source.rfind("#version 430 core", 0) == 0 && v2.uses_viewport_size);
    assert(v2.source.find("binding=0") != std::string::npos &&
           v2.source.find("binding=1") != std::string::npos);
    assert(v2.source.find("d9_viewport_size") != std::string::npos &&
           v2.source.find("gl_Position.z=gl_Position.z*2.0-gl_Position.w") != std::string::npos);
    assert(v2.source.find("d9_v11=opos.z; gl_Position.z=") != std::string::npos);
    assert(v2.inputs.size() == 1 && v2.inputs[0].usage == 0 && v2.inputs[0].register_index == 0);
    assert(v3.source.find("layout(location=0) in vec4 d9_in0") != std::string::npos);
    assert(p2.source.find("binding=4") != std::string::npos &&
           p2.source.find("layout(location=2) uniform float d9_alpha_test_enable") !=
               std::string::npos);
    GlslShaderVariant dynamic_constants;
    dynamic_constants.dynamic_int = true;
    dynamic_constants.dynamic_bool = true;
    const auto v2_dynamic = translate(decode(vs2, false), dynamic_constants);
    const auto p2_dynamic = translate(decode(ps2, true), dynamic_constants);
    assert(v2_dynamic.source.find("binding=2) uniform D9VertexIntConstants { ivec4 vs_icb[16]") !=
           std::string::npos);
    assert(v2_dynamic.source.find("binding=3) uniform D9VertexBoolConstants { uvec4 vs_bcb[4]") !=
           std::string::npos);
    assert(p2_dynamic.source.find("binding=5") != std::string::npos);
    assert(p2_dynamic.source.find("binding=6) uniform D9PixelIntConstants { ivec4 ps_icb[16]") !=
           std::string::npos);
    assert(p2_dynamic.source.find("binding=7) uniform D9PixelBoolConstants { uvec4 ps_bcb[4]") !=
           std::string::npos);

    const auto with_dynamic_reads = [&](std::vector<std::uint32_t> words, bool pixel) {
        words.pop_back();
        words.insert(words.end(), {inst(kIf, 1), src(kConstBool, 5), inst(kRep, 1),
                                   src(kConstInt, 3), inst(kMov, 2), dst(kTemp, 0), src(kConst, 0),
                                   inst(kEndrep, 0), inst(kEndif, 0), kEndToken});
        return translate(decode(words, pixel), dynamic_constants);
    };
    const auto v3_reads = with_dynamic_reads(vs3, false);
    const auto p3_reads = with_dynamic_reads(ps3, true);
    assert(v3_reads.source.find("vec4(vs_icb[3])") != std::string::npos &&
           v3_reads.source.find("vec4(vs_bcb[1][1] != 0u)") != std::string::npos);
    assert(p3_reads.source.find("vec4(ps_icb[3])") != std::string::npos &&
           p3_reads.source.find("vec4(ps_bcb[1][1] != 0u)") != std::string::npos);
    assert(v3_reads.source.find("ps_icb") == std::string::npos &&
           v3_reads.source.find("ps_bcb") == std::string::npos &&
           p3_reads.source.find("vs_icb") == std::string::npos &&
           p3_reads.source.find("vs_bcb") == std::string::npos);
    auto mrt_words = ps3;
    mrt_words.pop_back();
    mrt_words.insert(mrt_words.end(), {inst(1, 2), dst(8, 2), src(2, 0), inst(1, 2), dst(8, 3),
                                       src(2, 0), kEndToken});
    const auto mrt = translate(decode(mrt_words, true), variant);
    for (unsigned location = 0; location < 4; ++location)
        assert(mrt.source.find("layout(location=" + std::to_string(location) +
                               ") out vec4 d9_color" + std::to_string(location)) !=
               std::string::npos);
    assert(p3.pixel && p3.uses_vpos && p3.sampled_stages == 1 && p3.bound_stages == 1);
    assert(p3.source.find("gl_FrontFacing") != std::string::npos);
    assert(p3.source.find("layout(location=1) out vec4 d9_color1") != std::string::npos);
    assert(p3.source.find("d9_apply_fog") != std::string::npos &&
           p3.source.find("d9_linear_to_srgb") != std::string::npos);

    auto projected_words = ps3;
    projected_words[13] |= 1u << 16;
    const auto projected = translate(decode(projected_words, true));
    assert(projected.source.find(" / (") != std::string::npos &&
           projected.source.find(".xyw") == std::string::npos);

    auto masked_words = ps2;
    masked_words[2] = dst(8, 0, 3);
    const auto masked = translate(decode(masked_words, true));
    assert(masked.source.find("vec4 d9_write") != std::string::npos);

    Program cnd_program;
    cnd_program.pixel = true;
    cnd_program.major = 2;
    Instruction cnd_instruction;
    cnd_instruction.opcode = kCnd;
    cnd_instruction.source_count = 3;
    cnd_instruction.destination = {kColorOut, 0, 15, 0, false, 0};
    cnd_instruction.sources[0] = {kInput, 0, 0xe4, 0, 0, false};
    cnd_instruction.sources[1] = {kInput, 0, 0xe4, 0, 0, false};
    cnd_instruction.sources[2] = {kInput, 0, 0xe4, 0, 0, false};
    cnd_program.code.push_back(cnd_instruction);
    const auto cnd = translate(cnd_program);
    assert(cnd.source.find(".w > 0.5 ?") != std::string::npos);

    Program not_program;
    not_program.pixel = true;
    not_program.major = 2;
    Instruction not_instruction;
    not_instruction.opcode = kMov;
    not_instruction.source_count = 1;
    not_instruction.destination = {kColorOut, 0, 15, 0, false, 0};
    not_instruction.sources[0] = {kInput, 0, 0xe4, 13, 0, false};
    not_program.code.push_back(not_instruction);
    const auto not_result = translate(not_program);
    assert(not_result.source.find("vec4(equal(") != std::string::npos);

    GlslShaderVariant unbound;
    unbound.unbound = 1;
    const auto p3_unbound = translate(decode(ps3, true), unbound);
    assert(p3_unbound.sampled_stages == 1 && p3_unbound.bound_stages == 0);

    GlslShaderVariant render_target;
    render_target.render_target_2d = 1;
    const auto flipped = translate(decode(ps3, true), render_target);
    assert(flipped.bound_stages == 1 && flipped.source.find("1.0 - (") != std::string::npos);
    const auto uploaded = translate(decode(ps3, true));
    assert(uploaded.source.find("1.0 - (") == std::string::npos);

    auto cube_words = ps3;
    cube_words[2] = (3u << 27);
    const auto cube = translate(decode(cube_words, true));
    assert(cube.cube_stages == 1 && cube.source.find("samplerCube tx0") != std::string::npos);
    auto volume_words = ps3;
    volume_words[2] = (4u << 27);
    const auto volume = translate(decode(volume_words, true));
    assert(volume.volume_stages == 1 && volume.source.find("sampler3D tx0") != std::string::npos);
    auto stage15_words = ps3;
    stage15_words[3] = dst(10, 15);
    stage15_words[16] = src(10, 15);
    const auto stage15 = translate(decode(stage15_words, true));
    assert(stage15.sampled_stages == 0x8000 && stage15.bound_stages == 0x8000 &&
           stage15.source.find("layout(binding=15) uniform sampler2D tx15") != std::string::npos);
    GlslShaderVariant shadow;
    shadow.depth = 1;
    const auto depth = translate(decode(ps3, true), shadow);
    assert(depth.depth_stages == 1 &&
           depth.source.find("sampler2DShadow tx0") != std::string::npos);

    Program invalid = decode(vs2, false);
    invalid.code[0].opcode = 0xffff;
    GlslShaderSource empty;
    std::string error;
    assert(!translate_glsl_430(invalid, {}, &empty, &error) && !error.empty() &&
           empty.source.empty());
    // Vertex samplers use GL units 16..19 and TEXLDL selects the LOD from w.
    const std::vector<std::uint32_t> vs3_texldl = {
        0xfffe0300, inst(31, 2), 0,          dst(1, 0),  inst(31, 2), 0,
        dst(6, 0),  inst(31, 2), (2u << 27), dst(10, 1), inst(95, 3), dst(0, 0),
        src(1, 0),  src(10, 1),  inst(1, 2), dst(6, 0),  src(0, 0),   kEndToken};
    const auto vtf = translate(decode(vs3_texldl, false));
    assert(vtf.sampled_stages == (1u << 17) && vtf.bound_stages == (1u << 17));
    assert(vtf.source.find("layout(binding=17) uniform sampler2D tx17;") != std::string::npos);
    assert(vtf.source.find("textureLod(tx17, ((vv[0]).xyzw).xy, ((vv[0]).xyzw).w)") !=
           std::string::npos);
    assert(vtf.source.find("tx1;") == std::string::npos);
    GlslShaderVariant vtf_unbound;
    vtf_unbound.unbound = 1u << 17;
    const auto vtf_missing = translate(decode(vs3_texldl, false), vtf_unbound);
    assert(vtf_missing.bound_stages == 0 && vtf_missing.sampled_stages == (1u << 17));
    assert(vtf_missing.source.find("tx17") == std::string::npos);
    const std::vector<std::uint32_t> ps3_texldl = {
        0xffff0300, inst(31, 2), (2u << 27),  dst(10, 2), inst(31, 2),
        5,          dst(1, 0),   inst(95, 3), dst(0, 0),  src(1, 0),
        src(10, 2), inst(1, 2),  dst(8, 0),   src(0, 0),  kEndToken};
    const auto ps_lod = translate(decode(ps3_texldl, true));
    assert(ps_lod.sampled_stages == (1u << 2));
    assert(ps_lod.source.find("textureLod(tx2, ((iv[0]).xyzw).xy, ((iv[0]).xyzw).w)") !=
           std::string::npos);
    assert(ps_lod.source.find("d9_lod_bias[0][2]") == std::string::npos);

    std::cout
        << "glsl_translator_test: VS2/VS3/PS2/PS3, bindings, wrappers and sampler metadata PASS\n";
}
