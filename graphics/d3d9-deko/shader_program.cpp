#include "shader_program.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace d3d9_deko {
namespace {
using namespace d3d9_gl::shader_ir;

// Canonical varying slots match the GPU shaders: color0/1, texcoord0..7, fog.
int semantic(std::uint32_t usage, std::uint32_t index) {
    if (usage == 10 && index < 2)
        return int(index);
    if (usage == 5 && index < 8)
        return int(index + 2);
    if (usage == 11 && index == 0)
        return 10;
    return -1;
}

struct Block {
    std::uint32_t opcode;
    std::size_t at;
    std::vector<std::size_t> breaks;
    bool has_else = false;
};

bool supported(std::uint32_t op) {
    return op <= kM3x2 || op == kLoop || op == kEndloop || (op >= kPow && op <= kMova) ||
           op == kTexkill || op == kTex || op == kExpp || op == kLogp || op == kCnd || op == kCmp ||
           op == kDp2add || op == kDsx || op == kDsy || op == kTexldl || op == kTexcoord ||
           op == kTexreg2ar || op == kTexreg2gb || op == kTexreg2rgb || op == kTexdp3 ||
           op == kTexdp3tex || op == kTexm3x2pad || op == kTexm3x2tex || op == kTexm3x3pad ||
           op == kTexm3x3 || op == kTexm3x3tex || op == kTexm3x3spec || op == kTexm3x3vspec;
}

bool pair_arithmetic(std::uint32_t op) {
    return (op >= kMov && op <= kM3x2) || (op >= kPow && op <= kSincos) || op == kExpp ||
           op == kLogp || op == kCnd || op == kCmp || op == kDp2add;
}
int varying_slot(const Program &p, const Source &s) {
    if (s.modifier || s.relative || s.swizzle != 0xe4)
        return -1;
    if (s.type == kAddress && p.major == 2 && s.index < 8)
        return int(s.index + 2);
    if (s.type != kInput)
        return -1;
    if (p.major == 2)
        return s.index < 2 ? int(s.index) : -1;
    for (const auto &d : p.inputs)
        if (d.type == kInput && d.index == s.index)
            return semantic(d.usage, d.usage_index);
    return -1;
}

ShaderProgram::FastPixel classify_pixel(const Program &p) {
    ShaderProgram::FastPixel fast{};
    if (p.major < 2 || p.code.empty() || p.code.size() > 2 ||
        std::any_of(p.code.begin(), p.code.end(), [](const Instruction &i) { return i.coissue; }))
        return fast;
    auto full_write = [](const Instruction &i) {
        return !i.coissue && i.destination.mask == 15 && !i.destination.saturate &&
               !i.destination.shift;
    };
    auto output = [&](const Instruction &i) {
        return full_write(i) && i.destination.type == kColorOut && i.destination.index == 0;
    };
    const auto &first = p.code[0];
    if (p.code.size() == 1 && first.opcode == kMov && output(first) && first.source_count == 1) {
        int color = varying_slot(p, first.sources[0]);
        if (color >= 0) {
            fast.mode = 1;
            fast.color = unsigned(color);
        }
        return fast;
    }
    if (first.opcode != kTex || first.control || first.source_count != 2 || !full_write(first) ||
        first.sources[1].type != kSampler || first.sources[1].index >= 16)
        return fast;
    int coord = varying_slot(p, first.sources[0]);
    if (coord < 0)
        return fast;
    fast.texcoord = unsigned(coord);
    fast.sampler = first.sources[1].index;
    if (p.code.size() == 1 && output(first)) {
        fast.mode = 2;
        return fast;
    }
    if (p.code.size() != 2 || first.destination.type != kTemp || !output(p.code[1]) ||
        p.code[1].opcode != kMul || p.code[1].source_count != 2)
        return {};
    const auto &a = p.code[1].sources[0];
    const auto &b = p.code[1].sources[1];
    auto temp = [&](const Source &s) {
        return s.type == kTemp && s.index == first.destination.index && s.swizzle == 0xe4 &&
               !s.modifier && !s.relative;
    };
    int color = temp(a) ? varying_slot(p, b) : temp(b) ? varying_slot(p, a) : -1;
    if (color >= 0) {
        fast.mode = 3;
        fast.color = unsigned(color);
    }
    return fast;
}

ShaderProgram::FastVertex classify_vertex(const std::vector<Word> &words) {
    ShaderProgram::FastVertex fast{};
    auto source = [](const Word &s) -> int {
        if (s[2] != 0xe4 || s[3])
            return -1;
        if (s[0] == kInput && s[1] < 16)
            return int(s[1]);
        if (s[0] == kConst && s[1] < 512)
            return int(s[1] + 16);
        return -1;
    };
    unsigned position_mask = 0;
    bool written[11]{};
    for (std::size_t n = 0; n < words.size(); n += 6) {
        const auto &h = words[n];
        const auto &d = words[n + 1];
        const auto &a = words[n + 2];
        const auto &b = words[n + 3];
        if (h[0] == kNop)
            continue;
        if (h[1] || d[0] != kRasterOut || d[3] || !d[2] || d[2] > 15)
            return {};
        int src = source(a);
        if (src < 0)
            return {};
        if (d[1] == 0) {
            if (h[0] == kMov && d[2] == 15 && !position_mask) {
                fast.mode = 1;
                fast.position = unsigned(src);
                position_mask = 15;
            } else if (h[0] == kM4x4 && d[2] == 15 && !position_mask && b[0] == kConst &&
                       b[1] <= 508 && b[2] == 0xe4 && !b[3]) {
                fast.mode = 2;
                fast.position = unsigned(src);
                for (unsigned k = 0; k < 4; ++k)
                    fast.rows[k] = std::int32_t(b[1] + k);
                position_mask = 15;
            } else if (h[0] == kDp4 && (d[2] & (d[2] - 1)) == 0 && !(position_mask & d[2]) &&
                       b[0] == kConst && b[1] < 512 && b[2] == 0xe4 && !b[3] &&
                       (!position_mask || (fast.mode == 2 && fast.position == unsigned(src)))) {
                unsigned component = 0;
                while ((1u << component) != d[2])
                    ++component;
                fast.mode = 2;
                fast.position = unsigned(src);
                fast.rows[component] = std::int32_t(b[1]);
                position_mask |= d[2];
            } else
                return {};
        } else {
            if (d[1] > 11 || h[0] != kMov || d[2] != 15 || written[d[1] - 1])
                return {};
            written[d[1] - 1] = true;
            fast.varyings[d[1] - 1] = src;
        }
    }
    return position_mask == 15 ? fast : ShaderProgram::FastVertex{};
}

// An indexed read can only reach registers of a declared array, and the constant
// table in front of the code lists those. Without a table every register counts.
std::uint32_t reachable_floats(const std::uint32_t *words, const Program &p) {
    if (!p.relative_constants)
        return p.const_limit();
    constexpr std::uint32_t table_tag = 0x42415443; // "CTAB"
    std::uint32_t limit = 0;
    for (std::size_t at = 1; at < p.word_count && (words[at] & 0xffff) == kComment;) {
        const std::size_t length = (words[at] >> 16) & 0x7fff;
        if (length >= p.word_count - at)
            break;
        if (length >= 8 && words[at + 1] == table_tag) {
            const std::uint32_t *table = words + at + 2;
            const std::size_t table_words = length - 1;
            const std::size_t entries = table[3], first = table[4] / 4;
            if (table[4] % 4 || first > table_words || entries > (table_words - first) / 5)
                return p.const_limit();
            for (std::size_t n = 0; n < entries; ++n) {
                const std::uint32_t *entry = table + first + n * 5;
                if ((entry[1] & 0xffff) == 2)
                    limit = std::max(limit, (entry[1] >> 16) + (entry[2] & 0xffff));
            }
        }
        at += length + 1;
    }
    if (!limit)
        return p.const_limit();
    for (const auto &inst : p.code)
        for (std::uint32_t n = 0; n < inst.source_count; ++n)
            if (inst.sources[n].type == kConst)
                limit = std::max(limit, inst.sources[n].index + 4);
    for (const auto &definition : p.float_definitions)
        limit = std::max(limit, definition.first + 1);
    return std::min(limit, p.const_limit());
}

} // namespace

bool compile_shader(const std::uint32_t *bytecode, std::size_t count, bool pixel,
                    ShaderProgram &out, std::string &error) {
    ShaderProgram result;
    if (!decode(bytecode, count, pixel, &result.ir, &error))
        return false;
    const auto &p = result.ir;
    result.float_limit = reachable_floats(bytecode, p);
    if (!p.relative_constants) {
        std::array<bool, 512> used{};
        for (const auto &inst : p.code) {
            for (std::uint32_t n = 0; n < inst.source_count; ++n) {
                const auto &source = inst.sources[n];
                if (source.type != kConst)
                    continue;
                std::uint32_t rows = 1;
                if (n == 1) {
                    switch (inst.opcode) {
                    case kM4x4:
                    case kM3x4:
                        rows = 4;
                        break;
                    case kM4x3:
                    case kM3x3:
                        rows = 3;
                        break;
                    case kM3x2:
                        rows = 2;
                        break;
                    }
                }
                for (std::uint32_t row = 0; row < rows && source.index + row < used.size(); ++row)
                    used[source.index + row] = true;
            }
        }
        for (std::uint32_t n = 0; n < used.size(); ++n)
            if (used[n])
                result.float_registers.push_back(n);
    }
    if (p.code.size() > 65535) {
        error = "D3D9 shader exceeds instruction limit";
        return false;
    }
    std::array<int, 16> inputs{}, outputs{};
    inputs.fill(-1);
    outputs.fill(-1);
    if (pixel && p.major < 3) {
        inputs[0] = 0;
        inputs[1] = 1;
    }
    for (const auto &d : p.inputs) {
        if (d.type != kInput)
            continue;
        if (d.index >= inputs.size()) {
            error = "input register out of range";
            return false;
        }
        if (pixel && p.major >= 3)
            inputs[d.index] = semantic(d.usage, d.usage_index);
        else
            inputs[d.index] = int(d.index);
        if (inputs[d.index] < 0) {
            error = "unsupported pixel input semantic";
            return false;
        }
        if (!pixel)
            result.inputs.push_back({d.usage, d.usage_index, d.index});
    }
    for (const auto &d : p.outputs) {
        const int slot = ((d.usage == 0 || d.usage == 9) && d.usage_index == 0) ? -2
                         : d.usage == 4 && d.usage_index == 0 ? 11
                                                              : semantic(d.usage, d.usage_index);
        if (d.index >= outputs.size() || slot == -1) {
            error = "unsupported vertex output semantic";
            return false;
        }
        outputs[d.index] = slot == -2 ? 0 : slot + 1;
    }
    std::vector<Block> blocks;
    std::vector<std::uint32_t> texture_rows;
    result.words.resize(p.code.size() * 6);
    auto jump = [&](std::size_t at, std::size_t target) {
        result.words[at * 6][3] = std::uint32_t(target);
    };
    for (std::size_t at = 0; at < p.code.size(); ++at) {
        const auto &i = p.code[at];
        if (!supported(i.opcode)) {
            error = "unsupported D3D9 opcode or coissue at instruction " + std::to_string(at) +
                    " (opcode " + std::to_string(i.opcode) + ")";
            return false;
        }
        const bool legacy_texture = i.opcode == kTexcoord ||
                                    (i.opcode >= kTexreg2ar && i.opcode <= kTexm3x3vspec) ||
                                    i.opcode == kTexreg2rgb || i.opcode == kTexdp3tex ||
                                    i.opcode == kTexdp3 || i.opcode == kTexm3x3;
        if (legacy_texture && (!pixel || p.major != 1 || i.destination.index >= 8)) {
            error = "legacy texture instruction outside pixel shader 1.x";
            return false;
        }
        if (i.opcode == kTexm3x2pad || i.opcode == kTexm3x3pad) {
            if (texture_rows.size() >= 2 ||
                (!texture_rows.empty() &&
                 (i.opcode != kTexm3x3pad || texture_rows.back() != kTexm3x3pad))) {
                error = "invalid texture matrix padding";
                return false;
            }
            texture_rows.push_back(i.opcode);
        } else if (i.opcode == kTexm3x2tex || i.opcode == kTexm3x3 || i.opcode == kTexm3x3tex ||
                   i.opcode == kTexm3x3spec || i.opcode == kTexm3x3vspec) {
            const bool two = i.opcode == kTexm3x2tex;
            if (texture_rows.size() != (two ? 1u : 2u) ||
                texture_rows.front() != (two ? kTexm3x2pad : kTexm3x3pad)) {
                error = "texture matrix instruction lacks matching padding";
                return false;
            }
            texture_rows.clear();
        } else if (!texture_rows.empty()) {
            error = "interrupted texture matrix instruction";
            return false;
        }
        if (i.coissue) {
            if (!at || p.code[at - 1].coissue || !pair_arithmetic(i.opcode) ||
                !pair_arithmetic(p.code[at - 1].opcode)) {
                error = "invalid coissue pair";
                return false;
            }
            const auto &previous = p.code[at - 1].destination;
            if (previous.type == i.destination.type && previous.index == i.destination.index &&
                (previous.mask & i.destination.mask)) {
                error = "overlapping coissue destinations";
                return false;
            }
        }
        auto *w = result.words.data() + at * 6;
        w[0] = {i.opcode, i.control, i.source_count, 0};
        if (i.coissue)
            w[0][2] |= 0x40000000u;
        else if (at + 1 < p.code.size() && p.code[at + 1].coissue)
            w[0][2] |= 0x80000000u;
        auto d = i.destination;
        std::uint32_t type = d.type, index = d.index;
        if (i.opcode == kTexkill) {
            type = kTemp;
            index = 0;
        } else if (pixel && (type == kColorOut || type == kDepthOut)) {
            index = type == kDepthOut ? 4 : index;
            result.writes_depth |= type == kDepthOut;
            type = kRasterOut;
        } else if (!pixel &&
                   (type == kRasterOut || type == kAttributeOut || type == kTexcoordOut)) {
            if (type == kRasterOut) {
                if (index > 2) {
                    error = "invalid raster output";
                    return false;
                }
                index = index == 0 ? 0 : index == 1 ? 11 : 12;
            } else if (type == kAttributeOut)
                index += 1;
            else if (p.major >= 3) {
                if (index >= outputs.size() || outputs[index] < 0) {
                    error = "undeclared vertex output";
                    return false;
                }
                index = std::uint32_t(outputs[index]);
            } else
                index += 3;
            type = kRasterOut;
        }
        std::uint32_t slot = 0;
        if (i.opcode == kTex || i.opcode == kTexldl) {
            slot = p.major >= 2 && i.source_count > 1 ? i.sources[1].index : d.index;
            if (slot >= (pixel ? 16u : 4u)) {
                error = "sampler out of range";
                return false;
            }
            auto kind = p.samplers.find(slot);
            const auto k = kind == p.samplers.end() ? 2u : kind->second;
            slot |= (k == 3 ? 1u : k == 4 ? 2u : 0u) << 4;
        }
        w[1] = {type, index, d.mask,
                (std::uint32_t(d.shift) & 255u) | (d.saturate ? 256u : 0u) | (slot << 16)};
        for (std::size_t n = 0; n < i.sources.size(); ++n) {
            auto s = i.sources[n];
            if (s.type == kMiscType) {
                s.type = kInput;
                s.index = 14 + s.index;
            } else if (s.type == kInput && pixel) {
                if (s.index >= inputs.size() || inputs[s.index] < 0) {
                    error = "undeclared pixel input";
                    return false;
                }
                s.index = std::uint32_t(inputs[s.index]);
            } else if (s.type == kAddress && !pixel)
                s.type = 18;
            w[n + 2] = {s.type, s.index, s.swizzle,
                        s.modifier | (s.relative ? 256u | (s.relative_component << 9) : 0u)};
        }
        // PS 1.1–1.3 TEX reads the destination texture register implicitly.
        if (pixel && p.major == 1 && i.opcode == kTex && i.source_count == 0)
            w[2] = {kAddress, d.index, 0xe4u, 0};
        // TEXKILL encodes its register as a destination token: the decoded source
        // swizzle holds the write mask. PS 1.1–1.3 tests the texture coordinates.
        if (i.opcode == kTexkill) {
            w[2][2] = 0xe4u;
            w[2][3] = 0;
            if (pixel && p.major == 1 && p.minor <= 3 && w[2][0] == kAddress)
                w[2] = {kInput, w[2][1] + 2, 0xe4u, 0};
        }
        switch (i.opcode) {
        case kLoop:
        case kRep:
        case kIf:
        case kIfc:
            if (blocks.size() >= 8) {
                error = "control flow nesting exceeds limit";
                return false;
            }
            blocks.push_back({i.opcode, at, {}, false});
            break;
        case kElse:
            if (blocks.empty() || blocks.back().opcode == kRep || blocks.back().opcode == kLoop ||
                blocks.back().has_else) {
                error = "unmatched ELSE";
                return false;
            }
            jump(blocks.back().at, at + 1);
            blocks.back().at = at;
            blocks.back().has_else = true;
            break;
        case kEndif:
            if (blocks.empty() || blocks.back().opcode == kRep || blocks.back().opcode == kLoop) {
                error = "unmatched ENDIF";
                return false;
            }
            jump(blocks.back().at, at + 1);
            blocks.pop_back();
            break;
        case kEndrep:
        case kEndloop:
            if (blocks.empty() || blocks.back().opcode != (i.opcode == kEndrep ? kRep : kLoop)) {
                error = "unmatched ENDREP or ENDLOOP";
                return false;
            }
            jump(blocks.back().at, at + 1);
            for (auto b : blocks.back().breaks)
                jump(b, at + 1);
            blocks.pop_back();
            break;
        case kBreak:
        case kBreakc: {
            auto it = std::find_if(blocks.rbegin(), blocks.rend(), [](const Block &b) {
                return b.opcode == kRep || b.opcode == kLoop;
            });
            if (it == blocks.rend()) {
                error = "BREAK outside REP";
                return false;
            }
            it->breaks.push_back(at);
            break;
        }
        default:
            break;
        }
    }
    if (!blocks.empty() || !texture_rows.empty()) {
        error = "unterminated shader control flow";
        return false;
    }
    if (pixel)
        result.fast_pixel = classify_pixel(p);
    else
        result.fast_vertex = classify_vertex(result.words);
    out = std::move(result);
    error.clear();
    return true;
}
bool jit_eligible(const ShaderProgram &program, bool pixel) {
    using namespace d3d9_gl::shader_ir;
    if (program.words.size() % 6 || program.instruction_count() == 0 ||
        program.instruction_count() > 128)
        return false;
    std::vector<std::uint32_t> loops;
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        if (program.words[n][2] & 0xc0000000u)
            return false;
        const auto op = program.words[n][0];
        if (!(op <= kM3x2 || op == kLoop || op == kEndloop || (op >= kPow && op <= kMova) ||
              op == kTexkill || op == kTex || op == kExpp || op == kLogp || op == kCnd ||
              op == kCmp || op == kDp2add || op == kDsx || op == kDsy || op == kTexldl) ||
            (!pixel && (op == kTexkill || op == kDsx || op == kDsy)))
            return false;
        if (op == kLoop || op == kRep) {
            if (loops.size() >= 8)
                return false;
            loops.push_back(op);
        } else if (op == kEndloop || op == kEndrep) {
            if (loops.empty() || loops.back() != (op == kEndloop ? kLoop : kRep))
                return false;
            loops.pop_back();
        } else if ((op == kBreak || op == kBreakc) && loops.empty())
            return false;
    }
    return loops.empty();
}
} // namespace d3d9_deko
