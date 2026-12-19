#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace d3d9_gl::shader_ir {

enum RegisterType : std::uint32_t {
    kTemp = 0,
    kInput = 1,
    kConst = 2,
    kAddress = 3,
    kRasterOut = 4,
    kAttributeOut = 5,
    kTexcoordOut = 6,
    kConstInt = 7,
    kColorOut = 8,
    kDepthOut = 9,
    kSampler = 10,
    kConstBool = 14,
    kLoopRegister = 15,
    kMiscType = 17,
};

enum Opcode : std::uint32_t {
    kNop = 0,
    kMov = 1,
    kAdd = 2,
    kSub = 3,
    kMad = 4,
    kMul = 5,
    kRcp = 6,
    kRsq = 7,
    kDp3 = 8,
    kDp4 = 9,
    kMin = 10,
    kMax = 11,
    kSlt = 12,
    kSge = 13,
    kExp = 14,
    kLog = 15,
    kLit = 16,
    kDst = 17,
    kLrp = 18,
    kFrc = 19,
    kM4x4 = 20,
    kM4x3 = 21,
    kM3x4 = 22,
    kM3x3 = 23,
    kM3x2 = 24,
    kLoop = 27,
    kEndloop = 29,
    kDcl = 31,
    kPow = 32,
    kCrs = 33,
    kSgn = 34,
    kAbs = 35,
    kNrm = 36,
    kSincos = 37,
    kRep = 38,
    kEndrep = 39,
    kIf = 40,
    kIfc = 41,
    kElse = 42,
    kEndif = 43,
    kBreak = 44,
    kBreakc = 45,
    kMova = 46,
    kDefb = 47,
    kDefi = 48,
    kTexcoord = 64,
    kTexkill = 65,
    kTex = 66,
    kTexreg2ar = 69,
    kTexreg2gb = 70,
    kTexm3x2pad = 71,
    kTexm3x2tex = 72,
    kTexm3x3pad = 73,
    kTexm3x3tex = 74,
    kTexm3x3spec = 76,
    kTexm3x3vspec = 77,
    kExpp = 78,
    kLogp = 79,
    kCnd = 80,
    kDef = 81,
    kTexreg2rgb = 82,
    kTexdp3tex = 83,
    kTexdp3 = 85,
    kTexm3x3 = 86,
    kCmp = 88,
    kDp2add = 90,
    kDsx = 91,
    kDsy = 92,
    kTexldl = 95,
    kPhase = 0xfffd,
    kComment = 0xfffe,
    kEnd = 0xffff,
};

struct Destination {
    std::uint32_t type = 0, index = 0, mask = 0, modifiers = 0;
    bool saturate = false;
    std::int32_t shift = 0;
};
struct Source {
    std::uint32_t type = 0, index = 0, swizzle = 0, modifier = 0, relative_component = 0;
    bool relative = false;
};
struct Instruction {
    std::uint32_t opcode = 0, control = 0, source_count = 0;
    Destination destination{};
    std::array<Source, 4> sources{};
    bool coissue = false;
};
struct Declaration {
    std::uint32_t usage = 0, usage_index = 0, type = 0, index = 0;
};
struct Program {
    bool pixel = false, relative_constants = false;
    std::uint32_t major = 0, minor = 0, max_constant = 0, declaration_modifiers = 0;
    std::vector<Instruction> code;
    std::vector<Declaration> inputs, outputs;
    std::array<std::uint8_t, 2> misc_input_masks{};
    std::map<std::uint32_t, std::uint32_t> samplers;
    std::map<std::uint32_t, std::array<float, 4>> float_definitions;
    std::map<std::uint32_t, std::array<std::int32_t, 4>> int_definitions;
    std::map<std::uint32_t, bool> bool_definitions;
    std::uint16_t sampled_slots = 0;
    std::size_t word_count = 0;

    std::string version() const;
    std::uint32_t const_limit() const;
    bool samples(std::uint32_t slot) const;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> sampled_samplers() const;
};

// Returns false and leaves output empty for every malformed or unsupported stream.
bool decode(const std::uint32_t *words, std::size_t word_count, bool pixel, Program *output,
            std::string *error);
inline bool decode(const std::vector<std::uint32_t> &words, bool pixel, Program *output,
                   std::string *error) {
    return decode(words.data(), words.size(), pixel, output, error);
}

} // namespace d3d9_gl::shader_ir
