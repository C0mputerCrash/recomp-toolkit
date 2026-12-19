#include "glsl_translator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace d3d9_gl::shader_ir {
namespace {

constexpr std::uint32_t kCube = 3, kVolume = 4;
constexpr char kComponent[] = "xyzw";

std::uint32_t float_word(float value) {
    std::uint32_t word = 0;
    static_assert(sizeof(word) == sizeof(value), "GLSL float bit encoding");
    std::memcpy(&word, &value, sizeof(word));
    return word;
}

struct Emitter {
    const Program &p;
    const GlslShaderVariant &v;
    GlslShaderSource result;
    std::string body, failure;
    std::set<std::uint32_t> bound;
    std::uint32_t sampled = 0;
    unsigned serial = 0;
    std::vector<std::pair<std::uint32_t, std::string>> texm_rows;

    Emitter(const Program &program, const GlslShaderVariant &variant) : p(program), v(variant) {}

    void fail(std::string message) {
        if (failure.empty())
            failure = std::move(message);
    }
    bool bit(std::uint32_t bits, std::uint32_t i) const {
        return i < 32 && (bits & (1u << i));
    }
    std::uint32_t unit(std::uint32_t stage) const {
        return p.pixel ? stage : kGlslVertexSamplerUnit + stage;
    }
    std::string sampler_name(std::uint32_t stage) const {
        return "tx" + std::to_string(unit(stage));
    }
    std::uint32_t kind(std::uint32_t stage) const {
        const auto it = p.samplers.find(stage);
        if (it != p.samplers.end())
            return it->second;
        if (bit(v.cube, unit(stage)))
            return kCube;
        if (bit(v.volume, unit(stage)))
            return kVolume;
        return 2;
    }
    std::string stage(std::uint32_t i) const {
        return std::to_string(i);
    }
    std::string bank() const {
        return p.pixel ? "pcb" : "vcb";
    }
    std::string int_bank() const {
        return p.pixel ? "ps_icb" : "vs_icb";
    }
    std::string bool_bank() const {
        return p.pixel ? "ps_bcb" : "vs_bcb";
    }
    std::string swizzle(std::uint32_t bits) const {
        std::string s;
        for (unsigned i = 0; i < 4; ++i)
            s += kComponent[(bits >> (2 * i)) & 3];
        return s;
    }
    std::string base(const Source &s) {
        switch (s.type) {
        case kTemp:
            return "r[" + std::to_string(s.index) + "]";
        case kInput:
            if (!p.pixel) {
                const bool declared =
                    std::any_of(p.inputs.begin(), p.inputs.end(), [&](const Declaration &d) {
                        return d.type == kInput && d.index == s.index;
                    });
                if (!declared)
                    fail("vertex input v" + std::to_string(s.index) +
                         " is read without a declaration");
                return "vv[" + std::to_string(s.index) + "]";
            }
            return "iv[" + std::to_string(s.index) + "]";
        case kMiscType:
            if (s.index > 1 || p.misc_input_masks[s.index] == 0) {
                fail("miscellaneous input is read without a declaration");
                return "vec4(0.0)";
            }
            if (s.index == 0)
                return "vec4(gl_FragCoord.x, d9_viewport_height - gl_FragCoord.y, gl_FragCoord.zw)";
            return "vec4(gl_FrontFacing ? 1.0 : -1.0, 0.0, 0.0, 0.0)";
        case kConst: {
            if (!s.relative) {
                if (p.float_definitions.count(s.index))
                    return "d9_c" + std::to_string(s.index) + "()";
                return bank() + '[' + std::to_string(s.index) + ']';
            }
            const auto address =
                s.relative_component == 4
                    ? std::string("aL")
                    : "int(a0." + std::string(1, kComponent[s.relative_component & 3u]) + ")";
            const auto idx = "clamp(" + address + " + " + std::to_string(s.index) + ", 0, " +
                             std::to_string(p.const_limit() - 1) + ")";
            return p.float_definitions.empty() ? bank() + '[' + idx + ']' : "d9_const(" + idx + ')';
        }
        case kAddress:
            return p.pixel ? "t[" + std::to_string(s.index) + "]" : "a0";
        case kConstInt: {
            auto it = p.int_definitions.find(s.index);
            if (it == p.int_definitions.end()) {
                if (v.dynamic_int)
                    return "vec4(" + int_bank() + "[" + std::to_string(s.index) + "])";
                fail("integer constant i" + std::to_string(s.index) + " has no DEFI");
                return "vec4(0.0)";
            }
            std::ostringstream out;
            out << "vec4(";
            for (unsigned i = 0; i < 4; ++i) {
                if (i)
                    out << ',';
                out << it->second[i] << ".0";
            }
            return out.str() + ')';
        }
        case kConstBool: {
            auto it = p.bool_definitions.find(s.index);
            if (it != p.bool_definitions.end())
                return it->second ? "vec4(1.0)" : "vec4(0.0)";
            if (v.dynamic_bool)
                return "vec4(" + bool_bank() + "[" + std::to_string(s.index / 4) + "][" +
                       std::to_string(s.index % 4) + "] != 0u)";
            fail("boolean constant b" + std::to_string(s.index) + " has no DEFB");
            return "vec4(0.0)";
        }
        default:
            fail("unsupported source register type " + std::to_string(s.type));
            return "vec4(0.0)";
        }
    }
    std::string src(const Source &s) {
        const std::string x = "(" + base(s) + ")." + swizzle(s.swizzle);
        switch (s.modifier) {
        case 0:
            return x;
        case 1:
            return "(-" + x + ')';
        case 2:
            return '(' + x + " - vec4(0.5))";
        case 3:
            return "(-(" + x + " - vec4(0.5)))";
        case 4:
            return "(2.0 * " + x + " - vec4(1.0))";
        case 5:
            return "(-(2.0 * " + x + " - vec4(1.0)))";
        case 6:
            return "(vec4(1.0) - " + x + ')';
        case 7:
            return "(2.0 * " + x + ')';
        case 8:
            return "(-(2.0 * " + x + "))";
        case 9:
            return "d9_dz(" + x + ')';
        case 10:
            return "d9_dw(" + x + ')';
        case 11:
            return "abs(" + x + ')';
        case 12:
            return "(-abs(" + x + "))";
        case 13:
            return "vec4(equal(" + x + ", vec4(0.0)))";
        default:
            fail("unsupported source modifier " + std::to_string(s.modifier));
            return x;
        }
    }
    std::string dst(const Destination &d) {
        switch (d.type) {
        case kTemp:
            return "r[" + std::to_string(d.index) + ']';
        case kAddress:
            return p.pixel ? "t[" + std::to_string(d.index) + ']' : "a0";
        case kRasterOut:
            if (d.index == 0)
                return "opos";
            if (d.index == 1)
                return "ofog";
            fail("point-size output is not implemented");
            return "opsize";
        case kAttributeOut:
            return "od[" + std::to_string(d.index) + ']';
        case kTexcoordOut:
            return (p.major >= 3 ? "ov[" : "ot[") + std::to_string(d.index) + ']';
        case kColorOut:
            return "oc[" + std::to_string(d.index) + ']';
        case kDepthOut:
            return "od";
        default:
            fail("unsupported destination register type " + std::to_string(d.type));
            return "r[0]";
        }
    }
    std::string value(const Destination &d, std::string v0) {
        if (d.shift > 0)
            v0 = '(' + v0 + " * " + std::to_string(1u << d.shift) + ".0)";
        if (d.shift < 0)
            v0 = '(' + v0 + " / " + std::to_string(1u << -d.shift) + ".0)";
        if (d.saturate)
            v0 = "clamp(" + v0 + ", vec4(0.0), vec4(1.0))";
        if (!p.pixel && d.type == kAddress)
            v0 = "d9_round(" + v0 + ')';
        return v0;
    }
    void write(const Destination &d, const std::string &v0) {
        commit(d, value(d, v0));
    }
    void commit(const Destination &d, const std::string &val) {
        const std::string name = dst(d);
        if (d.mask == 15)
            body += name + " = " + val + ";\n";
        else {
            const auto temp = "d9_write" + std::to_string(serial++);
            body += "{ vec4 " + temp + " = " + val + ";\n";
            for (unsigned i = 0; i < 4; ++i)
                if (d.mask & (1u << i))
                    body += name + '.' + kComponent[i] + " = " + temp + '.' + kComponent[i] + ";\n";
            body += "}\n";
        }
    }
    // `lod` is TEXLDL: the level comes from coord.w and no pixel LOD bias or
    // implicit derivative is applied.
    std::string sample(std::uint32_t n, const std::string &coord, bool projected, bool bias,
                       bool lod = false) {
        if (n >= (p.pixel ? 16u : 4u)) {
            fail("sampler stage out of range");
            return "vec4(0.0)";
        }
        const auto u = unit(n);
        sampled |= 1u << u;
        if ((!p.pixel || p.major >= 2) && !p.samplers.count(n)) {
            fail(p.pixel ? "pixel shader samples an undeclared sampler"
                         : "vertex shader samples an undeclared sampler");
            return "vec4(0.0)";
        }
        if (bit(v.unbound, u))
            return "vec4(0.0, 0.0, 0.0, 1.0)";
        bound.insert(n);
        const bool shadow = bit(v.depth, u), cube = kind(n) == kCube, volume = kind(n) == kVolume;
        const std::string c = projected ? "((" + coord + ") / (" + coord + ").w)" : coord;
        const std::string tx = sampler_name(n);
        const std::string uv = cube || volume ? "(" + c + ").xyz"
                               : bit(v.render_target_2d, u)
                                   ? "vec2((" + c + ").x, 1.0 - (" + c + ").y)"
                                   : "(" + c + ").xy";
        std::string expr;
        if (shadow) {
            const std::string depth_coord = "vec3((" + c + ").xy, clamp((" + c + ").z, 0.0, 1.0))";
            expr = lod ? "vec4(vec3(textureLod(" + tx + ", " + depth_coord + ", (" + coord +
                             ").w)), 1.0)"
                       : "vec4(vec3(textureGrad(" + tx + ", " + depth_coord +
                             ", vec2(0.0), vec2(0.0))), 1.0)";
        } else if (lod)
            expr = "textureLod(" + tx + ", " + uv + ", (" + coord + ").w)";
        else if (p.pixel && bias)
            expr = "texture(" + tx + ", " + uv + ", d9_lod_bias[" + stage(n / 4) + "][" +
                   stage(n % 4) + "] + (" + coord + ").w)";
        else if (p.pixel)
            expr = "texture(" + tx + ", " + uv + ", d9_lod_bias[" + stage(n / 4) + "][" +
                   stage(n % 4) + "])";
        else
            expr = "texture(" + tx + ", " + uv + ')';
        if (bit(v.alpha, u))
            expr = "vec4(0.0, 0.0, 0.0, (" + expr + ").a)";
        return expr;
    }

    std::string pure(const Instruction &i) {
        const auto a = [&] { return src(i.sources[0]); };
        const auto b = [&] { return src(i.sources[1]); };
        const auto c = [&] { return src(i.sources[2]); };
        switch (i.opcode) {
        case kMov:
        case kMova:
            return a();
        case kAdd:
            return '(' + a() + " + " + b() + ')';
        case kSub:
            return '(' + a() + " - " + b() + ')';
        case kMul:
            return '(' + a() + " * " + b() + ')';
        case kMad:
            return '(' + a() + " * " + b() + " + " + c() + ')';
        case kMin:
            return "min(" + a() + ", " + b() + ')';
        case kMax:
            return "max(" + a() + ", " + b() + ')';
        case kSlt:
            return "vec4(lessThan(" + a() + ", " + b() + "))";
        case kSge:
            return "vec4(greaterThanEqual(" + a() + ", " + b() + "))";
        case kDp3:
            return "vec4(dot((" + a() + ").xyz, (" + b() + ").xyz))";
        case kDp4:
            return "vec4(dot(" + a() + ", " + b() + "))";
        case kDp2add:
            return "vec4(dot((" + a() + ").xy, (" + b() + ").xy) + (" + c() + ").x)";
        case kDsx:
            return "dFdx(" + a() + ')';
        case kDsy:
            return "dFdy(" + a() + ')';
        case kRcp:
            return "vec4(1.0 / (" + a() + ").x)";
        case kRsq:
            return "vec4(inversesqrt(abs((" + a() + ").x)))";
        case kFrc:
            return "fract(" + a() + ')';
        case kAbs:
            return "abs(" + a() + ')';
        case kExp:
            return "vec4(exp2((" + a() + ").x))";
        case kExpp:
            if (p.major == 1)
                return "vec4(exp2(floor((" + a() + ").x)), fract((" + a() + ").x), exp2((" + a() +
                       ").x), 1.0)";
            return "vec4(exp2((" + a() + ").x))";
        case kLog:
            return "vec4(log2(abs((" + a() + ").x)))";
        case kLogp:
            if (p.major == 1)
                return "vec4(floor(log2(abs((" + a() + ").x))), abs((" + a() +
                       ").x) / exp2(floor(log2(abs((" + a() + ").x)))), log2(abs((" + a() +
                       ").x)), 1.0)";
            return "vec4(log2(abs((" + a() + ").x)))";
        case kPow:
            return "vec4(d9_pow((" + a() + ").x, (" + b() + ").x))";
        case kCrs:
            return "vec4(cross((" + a() + ").xyz, (" + b() + ").xyz), 0.0)";
        case kSgn:
            return "sign(" + a() + ')';
        case kNrm:
            return "d9_nrm(" + a() + ')';
        case kLrp:
            return "mix(" + c() + ", " + b() + ", " + a() + ')';
        case kCnd:
            if (p.pixel && p.major == 1 && p.minor == 4)
                return "mix(" + c() + ", " + b() + ", greaterThan(" + a() + ", vec4(0.5)))";
            return "((" + a() + ").w > 0.5 ? " + b() + " : " + c() + ")";
        case kCmp:
            return "mix(" + c() + ", " + b() + ", greaterThanEqual(" + a() + ", vec4(0.0)))";
        case kLit:
            return "d9_lit(" + a() + ')';
        case kSincos:
            return "vec4(cos((" + a() + ").x), sin((" + a() + ").x), 0.0, 0.0)";
        case kDst:
            return "vec4(1.0, (" + a() + ").y * (" + b() + ").y, (" + a() + ").z, (" + b() + ").w)";
        case kM4x4:
        case kM4x3:
        case kM3x4:
        case kM3x3:
        case kM3x2: {
            const unsigned cols = (i.opcode == kM4x4 || i.opcode == kM4x3) ? 4 : 3;
            const unsigned rows =
                (i.opcode == kM4x4 || i.opcode == kM3x4) ? 4 : (i.opcode == kM3x2 ? 2 : 3);
            std::ostringstream e;
            e << "vec4(";
            for (unsigned row = 0; row < 4; ++row) {
                if (row)
                    e << ',';
                if (row >= rows)
                    e << "0.0";
                else {
                    auto m = i.sources[1];
                    m.index += row;
                    if (cols == 4)
                        e << "dot(" << a() << ',' << src(m) << ')';
                    else
                        e << "dot((" << a() << ").xyz, (" << src(m) << ").xyz)";
                }
            }
            return e.str() + ')';
        }
        default:
            fail("instruction " + std::to_string(i.opcode) + " has no GLSL translation");
            return "vec4(0.0)";
        }
    }

    void texcoord(const Instruction &i) {
        const auto n = i.destination.index;
        write(i.destination,
              i.source_count ? "vec4((" + src(i.sources[0]) + ").xyz, 1.0)"
                             : "vec4(clamp(t[" + stage(n) + "].xyz, vec3(0.0), vec3(1.0)), 1.0)");
    }
    void instruction(const Instruction &i) {
        const auto n = i.destination.index;
        switch (i.opcode) {
        case kNop:
            return;
        case kTexcoord:
            texcoord(i);
            return;
        case kTexkill: {
            const auto &operand = i.sources[0];
            const auto x = p.pixel && p.major == 1 && p.minor <= 3 && operand.type == kAddress
                               ? "tc[" + stage(operand.index) + "]"
                               : base(operand);
            body += "if (any(lessThan((" + x + ").xyz, vec3(0.0)))) discard;\n";
            return;
        }
        case kTexldl: {
            const auto &sampler = i.sources[1];
            if (sampler.type != kSampler || sampler.modifier != 0 || sampler.relative ||
                sampler.swizzle != 0xe4)
                fail("TEXLDL sampler operand is not canonical");
            write(i.destination, sample(sampler.index, src(i.sources[0]), false, false, true));
            return;
        }
        case kTex: {
            if (p.major >= 2) {
                const auto &sampler = i.sources[1];
                if (sampler.type != kSampler || sampler.modifier != 0 || sampler.relative ||
                    sampler.swizzle != 0xe4)
                    fail("TEX sampler operand is not canonical");
                write(i.destination,
                      sample(sampler.index, src(i.sources[0]), i.control == 1, i.control == 2));
            } else {
                const auto coord = i.source_count ? src(i.sources[0]) : "t[" + stage(n) + ']';
                write(i.destination, sample(n, coord, bit(v.projected, n), false));
            }
            return;
        }
        case kTexreg2ar:
        case kTexreg2gb:
        case kTexreg2rgb: {
            const auto s = src(i.sources[0]);
            std::string coord =
                i.opcode == kTexreg2ar
                    ? "vec4((" + s + ").w, (" + s + ").x, 0.0, 1.0)"
                    : (i.opcode == kTexreg2gb ? "vec4((" + s + ").y, (" + s + ").z, 0.0, 1.0)"
                                              : "vec4((" + s + ").xyz, 1.0)");
            write(i.destination, sample(n, coord, false, false));
            return;
        }
        case kTexdp3:
        case kTexdp3tex: {
            const auto dot = "dot(tc[" + stage(n) + "].xyz, (" + src(i.sources[0]) + ").xyz)";
            write(i.destination, i.opcode == kTexdp3
                                     ? "vec4(" + dot + ')'
                                     : sample(n, "vec4(" + dot + ", 0.0, 0.0, 1.0)", false, false));
            return;
        }
        case kTexm3x2pad:
        case kTexm3x3pad: {
            const auto id = serial++;
            const auto name = "texm" + std::to_string(id);
            body += "float " + name + " = dot(tc[" + stage(n) + "].xyz, (" + src(i.sources[0]) +
                    ").xyz);\n";
            texm_rows.emplace_back(n, name);
            return;
        }
        case kTexm3x2tex: {
            if (texm_rows.size() != 1) {
                fail("TEXM3x2TEX requires one preceding PAD");
                return;
            }
            const auto u = texm_rows.back().second;
            texm_rows.clear();
            auto coord = "vec4(" + u + ", dot(tc[" + stage(n) + "].xyz, (" + src(i.sources[0]) +
                         ").xyz), 0.0, 1.0)";
            write(i.destination, sample(n, coord, false, false));
            return;
        }
        case kTexm3x3:
        case kTexm3x3tex:
        case kTexm3x3spec:
        case kTexm3x3vspec: {
            if (texm_rows.size() != 2) {
                fail("TEXM3x3 requires two preceding PAD instructions");
                return;
            }
            const auto d0 = texm_rows[0].first;
            const auto d1 = texm_rows[1].first;
            const auto u = texm_rows[0].second;
            const auto v0 = texm_rows[1].second;
            texm_rows.clear();
            const auto w = "dot(tc[" + stage(n) + "].xyz, (" + src(i.sources[0]) + ").xyz)";
            const auto vec = "vec3(" + u + "," + v0 + "," + w + ')';
            if (i.opcode == kTexm3x3)
                write(i.destination, "vec4(" + vec + ",1.0)");
            else if (i.opcode == kTexm3x3tex)
                write(i.destination, sample(n, "vec4(" + vec + ",1.0)", false, false));
            else {
                const auto eye = i.opcode == kTexm3x3spec
                                     ? "(" + src(i.sources[1]) + ").xyz"
                                     : "vec3(tc[" + stage(d0) + "].w, tc[" + stage(d1) +
                                           "].w, tc[" + stage(n) + "].w)";
                const auto refl = "(2.0 * (dot(" + vec + ',' + eye + ") / max(dot(" + vec + ',' +
                                  vec + "),1e-12)) * " + vec + " - " + eye + ')';
                write(i.destination, sample(n, "vec4(" + refl + ",1.0)", false, false));
            }
            return;
        }
        default:
            write(i.destination, pure(i));
            return;
        }
    }

    std::string compare(const Instruction &i) {
        static const char *ops[] = {"", ">", "==", ">=", "<", "!=", "<="};
        if (i.control < 1 || i.control > 6) {
            fail("invalid comparison control");
            return "false";
        }
        return "((" + src(i.sources[0]) + ").x " + ops[i.control] + " (" + src(i.sources[1]) +
               ").x)";
    }
    std::size_t sequence(std::size_t at, const std::vector<std::uint32_t> &stops, unsigned loops) {
        while (at < p.code.size() && failure.empty()) {
            const auto &i = p.code[at];
            if (std::find(stops.begin(), stops.end(), i.opcode) != stops.end())
                return at;
            if (i.coissue) {
                fail("coissue instruction without a pair");
                return at;
            }
            if (at + 1 < p.code.size() && p.code[at + 1].coissue) {
                const auto &j = p.code[at + 1];
                auto va = pure(i), vb = pure(j);
                const auto da = dst(i.destination), db = dst(j.destination);
                if (da == db && (i.destination.mask & j.destination.mask))
                    fail("coissue destinations overlap");
                else {
                    const auto id = serial++;
                    body += "vec4 pair" + std::to_string(id) + "a=" + value(i.destination, va) +
                            ", pair" + std::to_string(id) + "b=" + value(j.destination, vb) + ";\n";
                    commit(i.destination, "pair" + std::to_string(id) + "a");
                    commit(j.destination, "pair" + std::to_string(id) + "b");
                }
                at += 2;
                continue;
            }
            switch (i.opcode) {
            case kLoop: {
                if (i.sources[1].type != kConstInt) {
                    fail("LOOP parameters are not an integer constant");
                    return at;
                }
                const auto id = std::to_string(serial++);
                body += "{int saved_al" + id + "=aL; ivec4 lp" + id + "=ivec4(" +
                        src(i.sources[1]) + "); aL=lp" + id + ".y; for(int li" + id + "=0; li" +
                        id + "<clamp(lp" + id + ".x,0,255); ++li" + id + ",aL+=lp" + id + ".z){\n";
                const auto stop = sequence(at + 1, {kEndloop}, loops + 1);
                if (stop >= p.code.size())
                    fail("LOOP lacks ENDLOOP");
                else
                    at = stop;
                body += "} aL=saved_al" + id + ";}\n";
                ++at;
                break;
            }
            case kRep: {
                if (i.sources[0].type != kConstInt) {
                    fail("REP count is not an integer constant");
                    return at;
                }
                const auto id = serial++;
                const auto limit_name = "rep_end" + std::to_string(id);
                const auto idx_name = "rep" + std::to_string(id);
                body += "int " + limit_name + " = int((" + src(i.sources[0]) + ").x);\nfor (int " +
                        idx_name + "=0; " + idx_name + "<" + limit_name + "; ++" + idx_name +
                        ") {\n";
                const auto stop = sequence(at + 1, {kEndrep}, loops + 1);
                if (stop >= p.code.size())
                    fail("REP lacks ENDREP");
                else
                    at = stop;
                body += "}\n";
                ++at;
                break;
            }
            case kIf:
            case kIfc: {
                const auto cond =
                    i.opcode == kIfc ? compare(i) : "((" + src(i.sources[0]) + ").x != 0.0)";
                body += "if (" + cond + ") {\n";
                auto stop = sequence(at + 1, {kElse, kEndif}, loops);
                if (stop >= p.code.size()) {
                    fail("IF lacks ENDIF");
                    return at;
                }
                if (p.code[stop].opcode == kElse) {
                    body += "} else {\n";
                    stop = sequence(stop + 1, {kEndif}, loops);
                    if (stop >= p.code.size())
                        fail("IF lacks ENDIF");
                }
                body += "}\n";
                at = stop + 1;
                break;
            }
            case kBreak:
                if (!loops)
                    fail("BREAK outside REP");
                else
                    body += "break;\n";
                ++at;
                break;
            case kBreakc:
                if (!loops)
                    fail("BREAKC outside REP");
                else
                    body += "if (" + compare(i) + ") break;\n";
                ++at;
                break;
            case kEndrep:
            case kEndloop:
            case kElse:
            case kEndif:
                fail("unexpected control instruction");
                ++at;
                break;
            default:
                instruction(i);
                ++at;
                break;
            }
        }
        return at;
    }

    void prelude() {
        result.source = "#version 430 core\n";
        if (!p.pixel)
            result.source += "layout(location=1) uniform vec2 d9_viewport_size;\n";
        if (p.pixel && p.misc_input_masks[0])
            result.source += "layout(location=0) uniform float d9_viewport_height;\n";
        if (p.pixel)
            result.source +=
                "layout(location=2) uniform float d9_alpha_test_enable;\nlayout(location=3) "
                "uniform float d9_alpha_test_func;\nlayout(location=4) uniform float "
                "d9_alpha_test_ref;\n";
        result.source += "layout(std140,binding=" + std::to_string(p.pixel ? 4 : 0) + ") uniform " +
                         (p.pixel ? "D9PixelConstants" : "D9VertexConstants") + " { vec4 " +
                         bank() + '[' + std::to_string(p.const_limit()) + "]; };\n";
        if (p.pixel)
            result.source += "layout(std140,binding=5) uniform D9PixelParams { float d9_alpha_ref; "
                             "int d9_alpha_func; int d9_fog_mode; int d9_pad0; vec4 "
                             "d9_ps_fog_color; float d9_fog_start; float d9_fog_end; float "
                             "d9_fog_density; float d9_pad1; vec4 d9_lod_bias[4]; };\n";
        else
            result.source += "layout(std140,binding=1) uniform D9VertexParams { vec4 halfpix; vec4 "
                             "ascale[16]; };\n";
        if (v.dynamic_int)
            result.source += "layout(std140,binding=" + std::to_string(p.pixel ? 6 : 2) +
                             ") uniform " +
                             (p.pixel ? "D9PixelIntConstants" : "D9VertexIntConstants") +
                             " { ivec4 " + int_bank() + "[16]; };\n";
        if (v.dynamic_bool)
            result.source += "layout(std140,binding=" + std::to_string(p.pixel ? 7 : 3) +
                             ") uniform " +
                             (p.pixel ? "D9PixelBoolConstants" : "D9VertexBoolConstants") +
                             " { uvec4 " + bool_bank() + "[4]; };\n";
        for (auto [index, vals] : p.float_definitions) {
            std::ostringstream s;
            s << "vec4 d9_c" << index << "(){return uintBitsToFloat(uvec4(" << std::hex
              << std::showbase;
            for (unsigned j = 0; j < 4; ++j) {
                if (j)
                    s << ',';
                s << float_word(vals[j]) << 'u';
            }
            s << "));}\n";
            result.source += s.str();
        }
        if (!p.float_definitions.empty() && p.relative_constants) {
            result.source += "vec4 d9_const(int index){switch(index){";
            for (const auto &d : p.float_definitions)
                result.source += "case " + std::to_string(d.first) + ":return d9_c" +
                                 std::to_string(d.first) + "();";
            result.source += "default:return " + bank() + "[index];}}\n";
        }
        result.source += R"GLSL(vec4 d9_dz(vec4 v){return vec4(v.x/v.z,v.y/v.z,v.z,v.w);}
vec4 d9_dw(vec4 v){return vec4(v.x/v.w,v.y/v.w,v.z,v.w);}
vec4 d9_round(vec4 v){return sign(v)*floor(abs(v)+vec4(0.5));}
vec4 d9_nrm(vec4 v){float l=length(v.xyz);return l>0.0?v/vec4(l):vec4(0.0);}
vec4 d9_lit(vec4 a){vec4 o=vec4(1.0,max(a.x,0.0),0.0,1.0);if(a.x>0.0&&a.y>0.0)o.z=pow(a.y,clamp(a.w,-127.9961,127.9961));return o;}
float d9_pow(float x,float y){float a=abs(x);return a==0.0?(y==0.0?1.0:0.0):pow(a,y);}
)GLSL";
    }
    void emit_samplers() {
        for (auto n : bound) {
            const bool shadow = bit(v.depth, unit(n));
            const auto type =
                shadow ? "sampler2DShadow"
                       : (kind(n) == kCube ? "samplerCube"
                                           : (kind(n) == kVolume ? "sampler3D" : "sampler2D"));
            result.source += "layout(binding=" + std::to_string(unit(n)) + ") uniform " + type +
                             " " + sampler_name(n) + ";\n";
        }
    }
    void emit_vertex() {
        std::set<std::uint32_t> inputs;
        for (const auto &d : p.inputs)
            if (d.type == kInput)
                inputs.insert(d.index);
        for (auto i : inputs) {
            result.source += "layout(location=" + stage(i) + ") in " +
                             (bit(v.raw_inputs, i) ? "uvec4" : "vec4") + " d9_in" + stage(i) +
                             ";\n";
            for (const auto &d : p.inputs)
                if (d.type == kInput && d.index == i)
                    result.inputs.push_back({d.usage, d.usage_index, i});
        }
        emit_samplers();
        for (unsigned i = 0; i < 12; ++i)
            result.source += "layout(location=" + stage(i) + ") smooth out " +
                             (i >= 10 ? "float" : "vec4") + " d9_v" + stage(i) + ";\n";
        result.source +=
            "void main(){ int aL=0; vec4 r[32]; for(int i=0;i<32;++i)r[i]=vec4(0.0); vec4 "
            "a0=vec4(0.0),opos=vec4(0.0),ofog=vec4(1.0),opsize=vec4(1.0); vec4 od[2]; "
            "od[0]=od[1]=vec4(0.0); vec4 ot[8]; for(int i=0;i<8;++i)ot[i]=vec4(0.0); "
            "vec4 ov[12]; for(int i=0;i<12;++i)ov[i]=vec4(0.0); vec4 vv[16]; "
            "for(int i=0;i<16;++i)vv[i]=vec4(0.0);\n";
        for (auto i : inputs)
            result.source +=
                "vv[" + stage(i) +
                "]=" + (bit(v.raw_inputs, i) ? "vec4(d9_in" + stage(i) + ")" : "d9_in" + stage(i)) +
                "*ascale[" + stage(i) + "];\n";
        result.source += body;
        std::string position = "opos";
        if (p.major >= 3) {
            for (unsigned i = 0; i < 10; ++i)
                result.source += "d9_v" + stage(i) + "=vec4(0.0);\n";
            result.source += "d9_v10=1.0;\n";
            for (const auto &d : p.outputs) {
                const auto val = "ov[" + stage(d.index) + ']';
                switch (d.usage) {
                case 0:
                case 9:
                    position = val;
                    break;
                case 4:
                    break;
                case 5:
                    if (d.usage_index < 8)
                        result.source += "d9_v" + stage(2 + d.usage_index) + '=' + val + ";\n";
                    else
                        fail("texcoord output index out of range");
                    break;
                case 10:
                    if (d.usage_index < 2)
                        result.source += "d9_v" + stage(d.usage_index) + '=' + val + ";\n";
                    else
                        fail("color output index out of range");
                    break;
                case 11:
                    result.source += "d9_v10=" + val + ".x;\n";
                    break;
                default:
                    fail("unsupported vertex output semantic");
                    break;
                }
            }
        } else {
            result.source += "d9_v0=od[0];d9_v1=od[1];\n";
            for (unsigned i = 0; i < 8; ++i)
                result.source += "d9_v" + stage(i + 2) + "=ot[" + stage(i) + "];\n";
            result.source += "d9_v10=ofog.x;\n";
        }
        result.source += "gl_Position=vec4(" + position + ".xy+halfpix.xy*" + position + ".w," +
                         position + ".zw);\n";
        result.source += "d9_v11=" + position +
                         ".z; gl_Position.z=gl_Position.z*2.0-gl_Position.w; "
                         "gl_Position.xy+=vec2(-1.0/d9_viewport_size.x,1.0/"
                         "d9_viewport_size.y)*gl_Position.w; }\n";
    }
    void emit_pixel() {
        for (unsigned i = 0; i < 12; ++i)
            result.source += "layout(location=" + stage(i) + ") smooth in " +
                             (i >= 10 ? "float" : "vec4") + " d9_v" + stage(i) + ";\n";
        emit_samplers();
        std::uint8_t outputs = 1;
        bool depth = false;
        for (const auto &i : p.code) {
            if (v.mrt)
                if (i.destination.type == kColorOut && i.destination.mask)
                    outputs |= static_cast<std::uint8_t>(1u << i.destination.index);
            if (i.destination.type == kDepthOut && i.destination.mask)
                depth = true;
        }
        for (unsigned i = 0; i < 4; ++i)
            if (outputs & (1u << i))
                result.source +=
                    "layout(location=" + stage(i) + ") out vec4 d9_color" + stage(i) + ";\n";
        if (depth)
            result.source += "layout(depth_any) out float gl_FragDepth;\n";
        result.source +=
            "bool d9_alpha_test_failed(float alpha){if(d9_alpha_test_enable<=0.5)return "
            "false;float a=floor(clamp(alpha,0.0,1.0)*255.0+0.5);float "
            "r=d9_alpha_test_ref;if(d9_alpha_test_func==1.0)return "
            "true;if(d9_alpha_test_func==2.0)return a>=r;if(d9_alpha_test_func==3.0)return "
            "a!=r;if(d9_alpha_test_func==4.0)return a>r;if(d9_alpha_test_func==5.0)return "
            "a<=r;if(d9_alpha_test_func==6.0)return a==r;if(d9_alpha_test_func==7.0)return "
            "a<r;return false;}\n";
        if (v.fog)
            result.source +=
                "vec3 d9_apply_fog(vec3 c,float f,float z){if(d9_pad0==0)return c;if(d9_fog_mode=="
                "1)f=exp(-d9_fog_density*abs(z));else if(d9_fog_mode==2){float "
                "d=d9_fog_density*abs(z);f=exp(-d*d);}else if(d9_fog_mode==3){float "
                "span=d9_fog_end-d9_fog_start;f=span!=0.0?(d9_fog_end-abs(z))/"
                "span:0.0;}return mix(d9_ps_fog_color.rgb,c,clamp(f,0.0,1.0));}\n";
        if (v.srgb_write)
            result.source += "vec3 d9_linear_to_srgb(vec3 c){c=clamp(c,vec3(0.0),vec3(1.0));vec3 "
                             "lo=12.92*c;vec3 hi=1.055*pow(c,vec3(1.0/2.4))-0.055;return "
                             "mix(hi,lo,lessThanEqual(c,vec3(0.0031308)));}\n";
        result.source += "void main(){int aL=0;vec4 r[32];for(int i=0;i<32;++i)r[i]=vec4(0.0);vec4 "
                         "tc[8]=vec4[8](d9_v2,d9_v3,d9_v4,d9_v5,d9_v6,d9_v7,d9_v8,d9_v9);vec4 "
                         "t[8]=tc;vec4 iv[16];for(int i=0;i<16;++i)iv[i]=vec4(0.0);\n";
        if (p.major >= 3) {
            for (const auto &d : p.inputs)
                if (d.type == kInput) {
                    std::string value;
                    switch (d.usage) {
                    case 5:
                        if (d.usage_index < 8)
                            value = "d9_v" + stage(2 + d.usage_index);
                        else
                            fail("texcoord input index out of range");
                        break;
                    case 10:
                        if (d.usage_index < 2)
                            value = "d9_v" + stage(d.usage_index);
                        else
                            fail("color input index out of range");
                        break;
                    case 11:
                        value = "vec4(d9_v10,0.0,0.0,0.0)";
                        break;
                    default:
                        fail("unsupported pixel input semantic");
                    }
                    if (!value.empty())
                        result.source += "iv[" + stage(d.index) + "]=" + value + ";\n";
                }
        } else
            result.source += "iv[0]=d9_v0;iv[1]=d9_v1;\n";
        result.source += "vec4 oc[4];oc[0]=vec4(0.0,0.0,0.0,1.0);oc[1]=oc[2]=oc[3]=vec4(0.0);vec4 "
                         "od=vec4(0.0);\n";
        result.source += body;
        if (p.major < 2)
            result.source += "oc[0]=clamp(r[0],vec4(0.0),vec4(1.0));\n";
        result.source += "if(d9_alpha_test_failed(oc[0].a))discard;\n";
        if (v.fog)
            result.source += "oc[0].rgb=d9_apply_fog(oc[0].rgb,d9_v10,d9_v11);\n";
        if (v.srgb_write)
            for (unsigned i = 0; i < 4; ++i)
                if (outputs & (1u << i))
                    result.source +=
                        "oc[" + stage(i) + "].rgb=d9_linear_to_srgb(oc[" + stage(i) + "].rgb);\n";
        for (unsigned i = 0; i < 4; ++i)
            if (outputs & (1u << i))
                result.source += "d9_color" + stage(i) + "=oc[" + stage(i) + "];\n";
        if (depth)
            result.source += "gl_FragDepth=od.x;\n";
        result.source += "}\n";
    }
    bool run() {
        if (p.pixel && p.major < 3 && p.misc_input_masks[1])
            fail("VFACE requires pixel shader model 3");
        result.pixel = p.pixel;
        result.uses_vpos = p.pixel && p.misc_input_masks[0];
        result.uses_viewport_size = !p.pixel;
        prelude();
        sequence(0, {}, 0);
        if (!failure.empty())
            return false;
        result.sampled_stages = sampled;
        for (auto n : bound) {
            const auto bit = 1u << unit(n);
            result.bound_stages |= bit;
            if (v.depth & bit)
                result.depth_stages |= bit;
            else if (kind(n) == kCube)
                result.cube_stages |= bit;
            else if (kind(n) == kVolume)
                result.volume_stages |= bit;
        }
        if (p.pixel)
            emit_pixel();
        else
            emit_vertex();
        if (!failure.empty())
            return false;
        return true;
    }
};

} // namespace

bool translate_glsl_430(const Program &program, const GlslShaderVariant &variant,
                        GlslShaderSource *output, std::string *error) {
    if (output)
        *output = GlslShaderSource{};
    if (error)
        error->clear();
    if (!output || !error)
        return false;
    Emitter emitter(program, variant);
    if (!emitter.run()) {
        *error = emitter.failure;
        return false;
    }
    *output = std::move(emitter.result);
    return true;
}

bool translate_glsl_430(const std::uint32_t *words, std::size_t word_count, bool pixel,
                        const GlslShaderVariant &variant, GlslShaderSource *output,
                        std::string *error) {
    Program program;
    if (!decode(words, word_count, pixel, &program, error)) {
        if (output)
            *output = GlslShaderSource{};
        return false;
    }
    return translate_glsl_430(program, variant, output, error);
}

} // namespace d3d9_gl::shader_ir
