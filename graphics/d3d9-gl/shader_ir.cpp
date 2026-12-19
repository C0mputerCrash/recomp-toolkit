#include "shader_ir.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <sstream>

namespace d3d9_gl::shader_ir {
namespace {
constexpr std::uint32_t kVersionPixel = 0xffff0000u;
constexpr std::uint32_t kVersionVertex = 0xfffe0000u;

struct OpcodeRule {
    std::uint32_t opcode;
    std::uint16_t operands, minimum, maximum;
};
constexpr OpcodeRule kVsRules[] = {
    {0x0000, 0, 0, 0},       {0x0001, 2, 0, 0},       {0x002e, 2, 512, 65535},
    {0x0002, 3, 0, 0},       {0x0003, 3, 0, 0},       {0x0004, 4, 0, 0},
    {0x0005, 3, 0, 0},       {0x0006, 2, 0, 0},       {0x0007, 2, 0, 0},
    {0x0008, 3, 0, 0},       {0x0009, 3, 0, 0},       {0x000a, 3, 0, 0},
    {0x000b, 3, 0, 0},       {0x000c, 3, 0, 0},       {0x000d, 3, 0, 0},
    {0x0023, 2, 0, 0},       {0x000e, 2, 0, 0},       {0x000f, 2, 0, 0},
    {0x004e, 2, 0, 0},       {0x004f, 2, 0, 0},       {0x0010, 2, 0, 0},
    {0x0011, 3, 0, 0},       {0x0012, 4, 0, 0},       {0x0013, 2, 0, 0},
    {0x0020, 3, 0, 0},       {0x0021, 3, 0, 0},       {0x0022, 4, 512, 513},
    {0x0022, 2, 768, 65535}, {0x0024, 2, 0, 0},       {0x0025, 4, 512, 513},
    {0x0025, 2, 768, 65535}, {0x0014, 3, 0, 0},       {0x0015, 3, 0, 0},
    {0x0016, 3, 0, 0},       {0x0017, 3, 0, 0},       {0x0018, 3, 0, 0},
    {0x001f, 2, 0, 0},       {0x0051, 5, 0, 0},       {0x002f, 2, 0, 0},
    {0x0030, 5, 0, 0},       {0x0026, 1, 512, 65535}, {0x0027, 0, 512, 65535},
    {0x0028, 1, 512, 65535}, {0x0029, 2, 513, 65535}, {0x002a, 0, 512, 65535},
    {0x002b, 0, 512, 65535}, {0x002c, 0, 513, 65535}, {0x002d, 2, 513, 65535},
    {0x0060, 1, 0, 0},       {0x0019, 1, 512, 65535}, {0x001a, 2, 512, 65535},
    {0x001b, 2, 512, 65535}, {0x001c, 0, 512, 65535}, {0x001d, 0, 512, 65535},
    {0x001e, 1, 512, 65535}, {0x005e, 3, 0, 0},       {0x005f, 3, 768, 65535},
};
constexpr OpcodeRule kPsRules[] = {
    {0x0000, 0, 0, 0},       {0x0001, 2, 0, 0},       {0x0002, 3, 0, 0},
    {0x0003, 3, 0, 0},       {0x0004, 4, 0, 0},       {0x0005, 3, 0, 0},
    {0x0006, 2, 0, 0},       {0x0007, 2, 0, 0},       {0x0008, 3, 0, 0},
    {0x0009, 3, 0, 0},       {0x000a, 3, 0, 0},       {0x000b, 3, 0, 0},
    {0x000c, 3, 0, 0},       {0x000d, 3, 0, 0},       {0x0023, 2, 0, 0},
    {0x000e, 2, 0, 0},       {0x000f, 2, 0, 0},       {0x004e, 2, 0, 0},
    {0x004f, 2, 0, 0},       {0x0011, 3, 0, 0},       {0x0012, 4, 0, 0},
    {0x0013, 2, 0, 0},       {0x0050, 4, 256, 260},   {0x0058, 4, 258, 768},
    {0x0020, 3, 0, 0},       {0x0021, 3, 0, 0},       {0x0024, 2, 0, 0},
    {0x0025, 4, 512, 513},   {0x0025, 2, 768, 65535}, {0x005a, 4, 512, 65535},
    {0x0014, 3, 0, 0},       {0x0015, 3, 0, 0},       {0x0016, 3, 0, 0},
    {0x0017, 3, 0, 0},       {0x0018, 3, 0, 0},       {0x001f, 2, 0, 0},
    {0x0026, 1, 513, 65535}, {0x0027, 0, 513, 65535}, {0x0028, 1, 513, 65535},
    {0x0029, 2, 513, 65535}, {0x002a, 0, 513, 65535}, {0x002b, 0, 513, 65535},
    {0x002c, 0, 513, 65535}, {0x002d, 2, 513, 65535}, {0x0060, 1, 0, 0},
    {0x0019, 1, 513, 65535}, {0x001a, 2, 513, 65535}, {0x001b, 2, 768, 65535},
    {0x001c, 0, 513, 65535}, {0x001d, 0, 768, 65535}, {0x001e, 1, 513, 65535},
    {0x0051, 5, 0, 0},       {0x002f, 2, 0, 0},       {0x0030, 5, 0, 0},
    {0x0040, 1, 0, 259},     {0x0040, 2, 260, 260},   {0x0041, 1, 256, 768},
    {0x0042, 1, 0, 259},     {0x0042, 2, 260, 260},   {0x0042, 3, 512, 65535},
    {0x0043, 2, 0, 259},     {0x0044, 2, 256, 259},   {0x0045, 2, 256, 259},
    {0x0046, 2, 256, 259},   {0x0052, 2, 258, 259},   {0x0047, 2, 256, 259},
    {0x0048, 2, 256, 259},   {0x0049, 2, 256, 259},   {0x004b, 2, 0, 0},
    {0x004c, 3, 256, 259},   {0x004d, 2, 256, 259},   {0x004a, 2, 256, 259},
    {0x0053, 2, 258, 259},   {0x0054, 2, 259, 259},   {0x0055, 2, 258, 259},
    {0x0056, 2, 258, 259},   {0x0057, 1, 260, 260},   {0x0059, 3, 260, 260},
    {0x005b, 2, 513, 65535}, {0x005c, 2, 513, 65535}, {0x005d, 5, 513, 65535},
    {0x005e, 3, 0, 0},       {0x005f, 3, 768, 65535}, {0xfffd, 0, 0, 0},
};

bool opcode_operand_count(std::uint32_t op, bool pixel, std::uint32_t major, std::uint32_t minor,
                          std::uint32_t *operands) {
    const auto version = major * 256 + minor;
    const auto *rules = pixel ? kPsRules : kVsRules;
    const auto count =
        pixel ? sizeof(kPsRules) / sizeof(kPsRules[0]) : sizeof(kVsRules) / sizeof(kVsRules[0]);
    for (std::size_t i = 0; i < count; ++i) {
        const auto &rule = rules[i];
        if (rule.opcode == op && version >= rule.minimum &&
            (rule.maximum == 0 || version <= rule.maximum)) {
            *operands = rule.operands;
            return true;
        }
    }
    return false;
}

bool version_supported(bool pixel, std::uint32_t major, std::uint32_t minor) {
    if (pixel)
        return (major == 1 && minor >= 1 && minor <= 4) || (major == 2 && minor <= 1) ||
               (major == 3 && minor == 0);
    return (major == 1 && minor == 1) || (major == 2 && minor <= 1) || (major == 3 && minor == 0);
}

bool operand_count(std::uint32_t op, std::uint32_t major, std::uint32_t minor, bool pixel,
                   std::uint32_t *count) {
    switch (op) {
    case kNop:
    case kEndrep:
    case kEndloop:
    case kElse:
    case kEndif:
    case kBreak:
        *count = 0;
        return true;
    case kMov:
    case kMova:
    case kRcp:
    case kRsq:
    case kExp:
    case kLog:
    case kLit:
    case kFrc:
    case kAbs:
    case kNrm:
    case kExpp:
    case kLogp:
    case kTexdp3:
    case kDsx:
    case kDsy:
        *count = 2;
        return true;
    case kAdd:
    case kSub:
    case kMul:
    case kDp3:
    case kDp4:
    case kMin:
    case kMax:
    case kSlt:
    case kSge:
    case kDst:
    case kM4x4:
    case kM4x3:
    case kM3x4:
    case kM3x3:
    case kM3x2:
    case kPow:
    case kCrs:
        *count = 3;
        return true;
    case kMad:
    case kLrp:
    case kCnd:
    case kCmp:
    case kDp2add:
        *count = 4;
        return true;
    case kSgn:
        *count = major >= 3 ? 2 : 4;
        return true;
    case kTexcoord:
        *count = pixel && major == 1 && minor == 4 ? 2 : 1;
        return true;
    case kTexkill:
        *count = 1;
        return true;
    case kTexreg2ar:
    case kTexreg2gb:
    case kTexreg2rgb:
    case kTexm3x2pad:
    case kTexm3x2tex:
    case kTexm3x3pad:
    case kTexm3x3tex:
    case kTexm3x3vspec:
    case kTexm3x3:
    case kTexdp3tex:
        *count = 2;
        return true;
    case kTexm3x3spec:
    case kTexldl:
        *count = 3;
        return true;
    case kTex:
        *count = major >= 2 ? 3 : (major == 1 && minor == 4 ? 2 : 1);
        return true;
    case kSincos:
        *count = major >= 3 ? 2 : 4;
        return true;
    case kRep:
    case kIf:
        *count = 1;
        return true;
    case kIfc:
    case kBreakc:
    case kLoop:
        *count = 2;
        return true;
    case kDcl:
        *count = 2;
        return true;
    case kDef:
    case kDefi:
        *count = 5;
        return true;
    case kDefb:
        *count = 2;
        return true;
    default:
        return false;
    }
}

Destination destination(std::uint32_t t) {
    const auto shift = static_cast<std::int32_t>((t >> 24) & 0xf);
    return {((t >> 28) & 7) | ((t & 0x1800) >> 8),
            t & 0x7ff,
            (t >> 16) & 0xf,
            (t >> 20) & 0xf,
            ((t >> 20) & 1) != 0,
            shift > 7 ? shift - 16 : shift};
}
Source source(std::uint32_t t) {
    return {((t >> 28) & 7) | ((t & 0x1800) >> 8),
            t & 0x7ff,
            (t >> 16) & 0xff,
            (t >> 24) & 0xf,
            0,
            ((t >> 13) & 1) != 0};
}

bool check_register(std::uint32_t type, std::uint32_t index, bool pixel, std::uint32_t major,
                    std::uint32_t minor, bool dest, std::string *why) {
    auto invalid = [&](const char *kind) {
        std::ostringstream s;
        s << kind << " register type " << type << " index " << index << " is not valid for "
          << (pixel ? "ps_" : "vs_") << major << '_' << minor;
        *why = s.str();
        return false;
    };
    switch (type) {
    case kTemp: {
        const auto limit = !pixel ? ((major >= 3 || (major == 2 && minor == 1)) ? 31u : 11u)
                                  : (major == 1 && minor <= 3 ? 1u : (major == 1 ? 5u : 31u));
        if (index > limit)
            return invalid("temporary");
        break;
    }
    case kInput:
        if (dest || index > (pixel ? (major >= 3 ? 9u : 1u) : 15u))
            return invalid("input");
        break;
    case kConst: {
        const auto limit = !pixel ? 511u : (major >= 3 ? 223u : (major >= 2 ? 31u : 7u));
        if (index > limit)
            return invalid("constant");
        break;
    }
    case kAddress:
        if (!pixel) {
            if (index != 0)
                return invalid("address");
        } else {
            if (dest && major >= 2)
                return invalid("texture");
            if (index > (major == 1 && minor <= 3 ? 3u : (major == 1 ? 5u : 7u)))
                return invalid("texture");
        }
        break;
    case kRasterOut:
        if (pixel || !dest || index > 2)
            return invalid("rastout");
        break;
    case kAttributeOut:
        if (pixel || !dest || index > 1)
            return invalid("attribout");
        break;
    case kTexcoordOut:
        if (pixel || !dest || index > (major >= 3 ? 11u : 7u))
            return invalid("output");
        break;
    case kConstInt:
        if (dest || major < 2 || index > 15)
            return invalid("integer constant");
        break;
    case kColorOut:
        if (!pixel || major < 2 || !dest || index > 3)
            return invalid("colorout");
        break;
    case kDepthOut:
        if (!pixel || major < 2 || !dest || index != 0)
            return invalid("depthout");
        break;
    case kSampler:
        // Vertex texture fetch: vs_3_0 exposes s0..s3.
        if (dest || (pixel ? index > (major >= 2 ? 15u : 3u) : (major < 3 || index > 3)))
            return invalid("sampler");
        break;
    case kConstBool:
        if (dest || major < 2 || index > 15)
            return invalid("boolean constant");
        break;
    case kMiscType:
        if (!pixel || major < 3 || dest || index > 1)
            return invalid("miscellaneous input");
        break;
    default:
        return invalid("register type");
    }
    return true;
}

bool uniform_component(std::uint32_t swizzle, std::uint32_t *component) {
    *component = swizzle & 3;
    for (std::uint32_t i = 1; i < 4; ++i)
        if (((swizzle >> (2 * i)) & 3) != *component)
            return false;
    return true;
}

} // namespace

std::string Program::version() const {
    std::ostringstream result;
    result << (pixel ? "ps" : "vs") << '_' << major << '_' << minor;
    return result.str();
}

std::uint32_t Program::const_limit() const {
    if (relative_constants)
        return pixel ? (major >= 3 ? 224u : 32u) : 512u;
    return std::max(max_constant, 1u);
}

bool Program::samples(std::uint32_t slot) const {
    return slot < 16 && (sampled_slots & (std::uint16_t{1} << slot)) != 0;
}

std::vector<std::pair<std::uint32_t, std::uint32_t>> Program::sampled_samplers() const {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> result;
    for (const auto &sampler : samplers) {
        if (samples(sampler.first))
            result.push_back(sampler);
    }
    return result;
}

bool decode(const std::uint32_t *words, std::size_t size, bool pixel, Program *output,
            std::string *error) {
    if (output)
        *output = Program{};
    if (error)
        error->clear();
    auto fail = [&](const std::string &message) {
        if (error)
            *error = message;
        if (output)
            *output = Program{};
        return false;
    };
    if (!output || !error)
        return false;
    if (!words || size == 0)
        return fail("shader bytecode is empty");
    const auto high = words[0] >> 16;
    if (high != 0xffff && high != 0xfffe)
        return fail("shader bytecode does not start with a version token");
    if ((high == 0xffff) != pixel)
        return fail("shader version token does not match the shader stage");
    Program p{};
    p.pixel = pixel;
    p.major = (words[0] >> 8) & 0xff;
    p.minor = words[0] & 0xff;
    if (!version_supported(pixel, p.major, p.minor))
        return fail("shader model version is not implemented");

    std::size_t end = 0;
    bool phase_seen = false;
    for (std::size_t i = 1; i < size;) {
        const auto token = words[i], op = token & 0xffff;
        if (op == kEnd) {
            if (token != kEnd)
                return fail("END token is not the canonical 0x0000FFFF");
            end = i + 1;
            break;
        }
        if (op == kComment) {
            const auto extra = static_cast<std::size_t>((token >> 16) & 0x7fff);
            if (extra > size - i - 1)
                return fail("comment extends past staged bytecode");
            i += 1 + extra;
            continue;
        }
        if (op == kPhase) {
            if (token != kPhase)
                return fail("PHASE token carries unexpected bits");
            if (!pixel || p.major != 1 || p.minor != 4)
                return fail("PHASE is only legal in pixel shader model 1.4");
            if (phase_seen)
                return fail("pixel shader 1.x contains more than one PHASE marker");
            if (i + 1 >= size)
                return fail("PHASE marker is not followed by a second-phase instruction");
            phase_seen = true;
            ++i;
            continue;
        }
        std::uint32_t count = 0;
        std::uint32_t validated_count = 0;
        if (!opcode_operand_count(op, pixel, p.major, p.minor, &validated_count))
            return fail("instruction opcode is invalid for this shader model");
        if (!operand_count(op, p.major, p.minor, pixel, &count))
            return fail("instruction opcode is not implemented");
        if (validated_count != count)
            return fail("opcode operand metadata disagrees with decoder");
        const auto len = p.major >= 2 ? static_cast<std::size_t>((token >> 24) & 0xf) : count;
        const auto at = i + 1;
        if (len > size - at)
            return fail("shader instruction extends past staged bytecode");
        const auto instruction_end = at + len;

        if (op == kDcl) {
            if (len != 2)
                return fail("DCL requires two operands");
            const auto decl = words[at];
            const auto d = destination(words[at + 1]);
            p.declaration_modifiers |= d.modifiers;
            bool seen = false;
            std::string why;
            if (d.type == kMiscType) {
                if (!check_register(kMiscType, d.index, pixel, p.major, p.minor, false, &why))
                    return fail(why);
                const bool valid = d.index == 0 ? (d.mask == 1 || d.mask == 2 || d.mask == 3)
                                                : (d.index == 1 && d.mask == 1);
                if (!valid)
                    return fail("miscellaneous input declaration has invalid mask");
                auto &mask = p.misc_input_masks[d.index];
                if (mask && mask != d.mask)
                    return fail("miscellaneous input has conflicting masks");
                mask = static_cast<std::uint8_t>(d.mask);
            } else if (d.type == kSampler) {
                if (!check_register(kSampler, d.index, pixel, p.major, p.minor, false, &why))
                    return fail(why);
                const auto kind = (decl >> 27) & 0xf;
                if (kind != 2 && kind != 3 && kind != 4)
                    return fail("sampler texture type is unsupported");
                auto it = p.samplers.find(d.index);
                if (it != p.samplers.end() && it->second != kind)
                    return fail("sampler has conflicting texture types");
                p.samplers[d.index] = kind;
            } else if (d.type == kInput || (d.type == kTexcoordOut && !pixel && p.major >= 3) ||
                       (d.type == kAddress && pixel)) {
                if ((d.type == kInput || d.type == kTexcoordOut) && (decl & 0x1f) > 13)
                    return fail("declaration usage is invalid");
                if (!check_register(d.type, d.index, pixel, p.major, p.minor,
                                    d.type == kTexcoordOut, &why))
                    return fail(why);
                auto &list = d.type == kTexcoordOut ? p.outputs : p.inputs;
                for (auto &existing : list)
                    if (existing.type == d.type && existing.index == d.index) {
                        if (existing.usage != (decl & 0x1f) ||
                            existing.usage_index != ((decl >> 16) & 0xf))
                            return fail("register has conflicting declaration semantics");
                        seen = true;
                    }
                if (!seen)
                    list.push_back({decl & 0x1f, (decl >> 16) & 0xf, d.type, d.index});
            } else
                return fail("declaration register type is unsupported");
            i = instruction_end;
            continue;
        }

        if (op == kDef || op == kDefi || op == kDefb) {
            if (len != count)
                return fail("constant definition has invalid length");
            const auto d = destination(words[at]);
            std::string why;
            if (op == kDef) {
                if (d.type != kConst ||
                    !check_register(kConst, d.index, pixel, p.major, p.minor, false, &why))
                    return fail(why.empty() ? "DEF destination is not a float constant" : why);
                std::array<float, 4> values{};
                for (std::size_t c = 0; c < 4; ++c)
                    std::memcpy(&values[c], &words[at + 1 + c], sizeof(float));
                p.float_definitions[d.index] = values;
                p.max_constant = std::max(p.max_constant, d.index + 1);
            } else if (op == kDefi) {
                if (d.type != kConstInt || d.index > 15 || p.major < 2)
                    return fail("DEFI destination is not an integer constant register");
                p.int_definitions[d.index] = {static_cast<std::int32_t>(words[at + 1]),
                                              static_cast<std::int32_t>(words[at + 2]),
                                              static_cast<std::int32_t>(words[at + 3]),
                                              static_cast<std::int32_t>(words[at + 4])};
            } else {
                if (d.type != kConstBool || d.index > 15 || p.major < 2)
                    return fail("DEFB destination is not a boolean constant register");
                p.bool_definitions[d.index] = words[at + 1] != 0;
            }
            i = instruction_end;
            continue;
        }

        Instruction inst{};
        inst.opcode = op;
        inst.control = (token >> 16) & 0xff;
        inst.coissue = (token & 0x40000000u) != 0;
        if (token & 0x10000000u)
            return fail("predicated instructions are not implemented");
        if (inst.coissue && !(pixel && p.major == 1))
            return fail("coissue is only implemented for pixel shader model 1.x");
        const bool comparison = op == kIfc || op == kBreakc;
        if (comparison) {
            if (inst.control < 1 || inst.control > 6)
                return fail("comparison control is not implemented");
        } else if (inst.control != 0 && !(op == kTex && inst.control <= 2))
            return fail("instruction control is not implemented");
        std::uint32_t expected = 0;
        if (op == kLoop)
            expected = 2;
        else if (op == kRep || op == kIf)
            expected = 1;
        else if (comparison)
            expected = 2;
        else if (op == kEndrep || op == kEndloop || op == kElse || op == kEndif || op == kBreak)
            expected = 0;
        if (op == kLoop || op == kEndloop || op == kRep || op == kIf || comparison ||
            op == kEndrep || op == kElse || op == kEndif || op == kBreak) {
            std::size_t k = at;
            for (; k < instruction_end && inst.source_count < 4;) {
                if (k >= instruction_end)
                    return fail("source operand exceeds instruction");
                auto s = source(words[k++]);
                if (s.relative && p.major >= 2) {
                    if (k >= instruction_end)
                        return fail("relative address token exceeds instruction");
                    const auto addr = source(words[k++]);
                    std::uint32_t component = 0;
                    if (addr.type == kLoopRegister && addr.index == 0)
                        component = 4;
                    else if (addr.type != kAddress || addr.index != 0 ||
                             !uniform_component(addr.swizzle, &component))
                        return fail("relative address token is invalid");
                    s.relative_component = component;
                }
                if (s.relative && (s.type != kConst || (pixel && s.relative_component != 4)))
                    return fail(
                        "relative addressing requires a float constant and address register");
                std::string why;
                if (op == kLoop) {
                    if ((inst.source_count == 0 && (s.type != kLoopRegister || s.index != 0)) ||
                        (inst.source_count == 1 && s.type != kConstInt))
                        return fail("LOOP requires aL and an integer constant");
                }
                if (!(op == kLoop && inst.source_count == 0) &&
                    !check_register(s.type, s.index, pixel, p.major, p.minor, false, &why))
                    return fail(why);
                if (s.type == kConst) {
                    if (s.relative)
                        p.relative_constants = true;
                    p.max_constant = std::max(p.max_constant, s.index + 1);
                }
                inst.sources[inst.source_count++] = s;
            }
            if (inst.source_count != expected)
                return fail("control instruction has invalid source count");
            if (k != instruction_end)
                return fail("control instruction has trailing operands");
            p.code.push_back(inst);
            i = instruction_end;
            continue;
        }
        if (op == kTexkill) {
            if (len != 1)
                return fail("TEXKILL requires one register token");
            const auto s = source(words[at]);
            if (s.type != kAddress && (p.major < 2 || (s.type != kTemp && s.type != kInput)))
                return fail("TEXKILL requires a texture, temporary, or input register");
            std::string why;
            if (!check_register(s.type, s.index, pixel, p.major, p.minor, false, &why))
                return fail(why);
            inst.sources[0] = s;
            inst.source_count = 1;
            p.code.push_back(inst);
            i = instruction_end;
            continue;
        }
        std::size_t k = at;
        if (count > 0) {
            if (k >= instruction_end)
                return fail("instruction is missing destination");
            inst.destination = destination(words[k]);
            std::string why;
            if (!check_register(inst.destination.type, inst.destination.index, pixel, p.major,
                                p.minor, true, &why))
                return fail(why);
            if (inst.destination.mask == 0)
                return fail("instruction has an empty destination mask");
            if (p.major >= 2 && ((words[k] >> 13) & 1) != 0)
                return fail("relative destination addressing is not implemented");
            if (op == kMova && (pixel || inst.destination.type != kAddress))
                return fail("MOVA destination is not a0");
            ++k;
        }
        while (k < instruction_end && inst.source_count < 4) {
            auto s = source(words[k++]);
            if (s.relative && p.major >= 2) {
                if (k >= instruction_end)
                    return fail("relative address token exceeds instruction");
                const auto addr = source(words[k++]);
                std::uint32_t component = 0;
                if (addr.type == kLoopRegister && addr.index == 0)
                    component = 4;
                else if (addr.type != kAddress || addr.index != 0 ||
                         !uniform_component(addr.swizzle, &component))
                    return fail("relative address token is invalid");
                s.relative_component = component;
            }
            if (s.relative && (s.type != kConst || (pixel && s.relative_component != 4)))
                return fail("relative addressing requires a float constant and address register");
            std::string why;
            if (!check_register(s.type, s.index, pixel, p.major, p.minor, false, &why))
                return fail(why);
            if (s.type == kConst) {
                if (s.relative)
                    p.relative_constants = true;
                p.max_constant = std::max(p.max_constant, s.index + 1);
            }
            inst.sources[inst.source_count++] = s;
        }
        if (k != instruction_end || inst.source_count != count - (count > 0 ? 1u : 0u))
            return fail("instruction operand stream is malformed");
        if ((op == kM4x4 || op == kM4x3 || op == kM3x4 || op == kM3x3 || op == kM3x2) &&
            inst.source_count > 1) {
            const std::uint32_t rows = (op == kM4x4 || op == kM3x4) ? 4u : (op == kM3x2 ? 2u : 3u);
            const auto &mat = inst.sources[1];
            std::string why;
            for (std::uint32_t row = 1; row < rows; ++row) {
                if (!check_register(mat.type, mat.index + row, pixel, p.major, p.minor, false,
                                    &why))
                    return fail(why);
            }
            if (mat.type == kConst)
                p.max_constant = std::max(p.max_constant, mat.index + rows);
        }
        p.code.push_back(inst);
        i = instruction_end;
    }
    if (!end)
        return fail("shader bytecode has no END token");
    p.word_count = end;
    if (p.relative_constants)
        p.max_constant = pixel ? (p.major >= 3 ? 224u : 32u) : 512u;
    for (const auto &inst : p.code) {
        std::uint32_t stage = std::numeric_limits<std::uint32_t>::max();
        if ((inst.opcode == kTexldl || (inst.opcode == kTex && p.major >= 2)) &&
            inst.source_count > 1)
            stage = inst.sources[1].index;
        else if (inst.opcode == kTex || inst.opcode == kTexreg2ar || inst.opcode == kTexreg2gb ||
                 inst.opcode == kTexreg2rgb || inst.opcode == kTexm3x2tex ||
                 inst.opcode == kTexm3x3tex || inst.opcode == kTexm3x3spec ||
                 inst.opcode == kTexm3x3vspec || inst.opcode == kTexdp3tex)
            stage = inst.destination.index;
        if (stage < 16)
            p.sampled_slots = static_cast<std::uint16_t>(p.sampled_slots | (1u << stage));
    }
    *output = std::move(p);
    return true;
}

} // namespace d3d9_gl::shader_ir
