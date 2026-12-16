#include "shader_ir.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using d3d9_gl::shader_ir::Program;

namespace {
constexpr std::uint32_t kEnd = 0x0000ffff;
constexpr std::uint32_t kParam = 0x80000000;
constexpr std::uint32_t kIdentitySwizzle = 0x00e40000;

std::uint32_t dst(std::uint32_t type, std::uint32_t index, std::uint32_t mask = 15) {
    return kParam | (index & 0x7ff) | ((type & 7) << 28) | ((type & 0x18) << 8) | (mask << 16);
}
std::uint32_t src(std::uint32_t type, std::uint32_t index) {
    return kParam | (index & 0x7ff) | ((type & 7) << 28) | ((type & 0x18) << 8) | kIdentitySwizzle;
}
std::uint32_t inst(std::uint32_t op, std::uint32_t length) {
    return (length << 24) | op;
}
void expect_ok(const std::vector<std::uint32_t> &words, bool pixel) {
    Program p;
    std::string error;
    if (!d3d9_gl::shader_ir::decode(words, pixel, &p, &error)) {
        std::cerr << "unexpected decode failure: " << error << '\n';
        assert(false);
    }
    assert(p.pixel == pixel);
}
void expect_bad(const std::vector<std::uint32_t> &words, bool pixel) {
    Program p;
    std::string error;
    assert(!d3d9_gl::shader_ir::decode(words, pixel, &p, &error));
    assert(!error.empty());
    assert(p.code.empty() && p.inputs.empty() && p.samplers.empty());
}
} // namespace

int main() {
    const std::vector<std::uint32_t> vs2 = {0xfffe0200, inst(1, 2), dst(4, 0), src(1, 0), kEnd};
    const std::vector<std::uint32_t> vs3 = {
        0xfffe0300, inst(31, 2), 0,         dst(1, 0), inst(31, 2), (0 << 27) | 0x00000005,
        dst(6, 0),  inst(1, 2),  dst(6, 0), src(1, 0), kEnd};
    const std::vector<std::uint32_t> ps2 = {0xffff0200, inst(1, 2), dst(8, 0), src(2, 0), kEnd};
    const std::vector<std::uint32_t> ps3 = {0xffff0300,  inst(31, 2), (2u << 27), dst(10, 0),
                                            inst(31, 2), 0,           dst(1, 0),  inst(1, 2),
                                            dst(8, 0),   src(1, 0),   kEnd};
    const std::vector<std::uint32_t> ps2_sampler = {0xffff0200, inst(31, 2), (2u << 27),
                                                    dst(10, 3), inst(66, 3), dst(8, 0),
                                                    src(1, 0),  src(10, 3),  kEnd};
    expect_ok(vs2, false);
    expect_ok(vs3, false);
    expect_ok(ps2, true);
    expect_ok(ps3, true);

    Program p;
    std::string error;
    assert(d3d9_gl::shader_ir::decode(ps3, true, &p, &error));
    assert(p.samplers.count(0) == 1 && p.samplers.at(0) == 2);
    assert(p.inputs.size() == 1 && p.inputs[0].index == 0);
    assert(p.code.size() == 1 && p.code[0].destination.type == d3d9_gl::shader_ir::kColorOut);
    assert(d3d9_gl::shader_ir::decode(ps2_sampler, true, &p, &error));
    assert(p.version() == "ps_2_0" && p.samples(3) && p.sampled_samplers().size() == 1);

    expect_bad({}, false);
    expect_bad({0xffff0300, kEnd}, false);                  // Wrong stage.
    expect_bad({0xfffe0400, kEnd}, false);                  // Unsupported model.
    expect_bad({0xfffe0200, inst(1, 2), dst(4, 0)}, false); // Truncated instruction.
    expect_bad({0xfffe0200, inst(0x123, 0), kEnd}, false);  // Unknown opcode.
    expect_bad({0xfffe0200, inst(1, 2), dst(1, 0), src(1, 0), kEnd}, false); // Invalid destination.
    expect_bad({0xffff0300, inst(46, 2), dst(3, 0), src(2, 0), kEnd},
               true); // Vertex-only opcode in a pixel shader.
    expect_bad({0xffff0200, inst(31, 2), (1u << 27), dst(10, 0), kEnd},
               true);                           // Invalid sampler type.
    expect_bad({0xffff0300, 0x0001ffff}, true); // Noncanonical END.
    expect_bad({0xffff0300, inst(81, 5), dst(8, 0), 0, 0, 0, 0, kEnd}, true); // DEF target.

    const std::vector<std::uint32_t> defs = {
        0xffff0200, inst(81, 5), dst(2, 3),  0x3f800000, 0x40000000, 0x40400000,
        0x40800000, inst(48, 5), dst(7, 2),  1,          2,          3,
        4,          inst(47, 2), dst(14, 1), 1,          kEnd};
    assert(d3d9_gl::shader_ir::decode(defs, true, &p, &error));
    assert(p.float_definitions.at(3)[0] == 1.0f && p.int_definitions.at(2)[3] == 4 &&
           p.bool_definitions.at(1));
    // vs_3_0 vertex texture fetch: dcl_2d s0..s3 and texldl.
    const std::vector<std::uint32_t> vs3_texldl = {
        0xfffe0300, inst(31, 2), 0,          dst(1, 0),  inst(31, 2), 0,
        dst(6, 0),  inst(31, 2), (2u << 27), dst(10, 3), inst(95, 3), dst(0, 0),
        src(1, 0),  src(10, 3),  inst(1, 2), dst(6, 0),  src(0, 0),   kEnd};
    assert(d3d9_gl::shader_ir::decode(vs3_texldl, false, &p, &error));
    assert(p.samples(3) && p.samplers.at(3) == 2 && p.sampled_samplers().size() == 1);
    expect_bad({0xfffe0300, inst(31, 2), (2u << 27), dst(10, 4), kEnd}, false);
    expect_bad({0xfffe0200, inst(31, 2), (2u << 27), dst(10, 0), kEnd}, false);
    std::cout << "shader_ir_test: valid VS2/VS3/PS2/PS3 and fail-closed streams passed\n";
}
