#include "shader_specialize.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace d3d9_deko {
namespace {

struct Usage {
    std::uint32_t temps = 0;
    std::uint32_t inputs = 0;
    std::uint32_t tex_temps = 0;
    std::uint32_t outputs = 0;
    bool address = false;
    bool loop_address = false;
    bool tex = false;
    bool compare = false;
    bool uniform_component = false;
    bool proj_z = false;
    bool proj_w = false;
};

constexpr char kComp[] = "xyzw";

std::string reg_name(std::uint32_t type, std::uint32_t index, bool pixel) {
    switch (type) {
    case 0:
        if (index < 32)
            return "r" + std::to_string(index);
        break;
    case 1:
        if (index < 16)
            return "v" + std::to_string(index);
        break;
    case 2:
        return "fc[" + std::to_string(std::min(index, 511u)) + ']';
    case 3:
        return pixel && index < 8 ? "t" + std::to_string(index) : "address";
    case 7:
        if (index < 16)
            return "vec4(ic[" + std::to_string(index) + "])";
        break;
    case 14:
        if (index < 16)
            return "vec4(bc[" + std::to_string(index >> 2) + "][" + std::to_string(index & 3u) +
                   "]!=0u?1.0:0.0)";
        break;
    case 18:
        return "address";
    }
    return {};
}

void mark_source(const Word &word, bool pixel, Usage &usage) {
    if (word[0] == 2 && (word[3] & 256u)) {
        if (word[3] & 2048u)
            usage.loop_address = true;
        else
            usage.address = true;
    } else if (word[0] == 0 && word[1] < 32) {
        usage.temps |= 1u << word[1];
    } else if (word[0] == 1 && word[1] < 16) {
        usage.inputs |= 1u << word[1];
    } else if (word[0] == 3) {
        if (pixel && word[1] < 8)
            usage.tex_temps |= 1u << word[1];
        else
            usage.address = true;
    } else if (word[0] == 18) {
        usage.address = true;
    }
    const auto modifier = word[3] & 255u;
    if (modifier == 9)
        usage.proj_z = true;
    else if (modifier == 10)
        usage.proj_w = true;
}

void mark_dest(const Word &dest, bool pixel, Usage &usage) {
    if (!(dest[2] & 15u))
        return;
    if (dest[0] == 0 && dest[1] < 32)
        usage.temps |= 1u << dest[1];
    else if (dest[0] == 3) {
        if (pixel && dest[1] < 8)
            usage.tex_temps |= 1u << dest[1];
        else
            usage.address = true;
    } else if (dest[0] == 4 && dest[1] < 16) {
        usage.outputs |= 1u << dest[1];
    }
}

std::string apply_modifier(std::string value, std::uint32_t modifier) {
    switch (modifier) {
    case 0:
        return value;
    case 1:
        return "(-" + value + ')';
    case 2:
        return '(' + value + "-0.5)";
    case 3:
        return "(-(" + value + "-0.5))";
    case 4:
        return "(2.0*" + value + "-1.0)";
    case 5:
        return "(-(2.0*" + value + "-1.0))";
    case 6:
        return "(1.0-" + value + ')';
    case 7:
        return "(2.0*" + value + ')';
    case 8:
        return "(-2.0*" + value + ')';
    case 9:
        return "projDivZ(" + value + ')';
    case 10:
        return "projDivW(" + value + ')';
    case 11:
        return "abs(" + value + ')';
    case 12:
        return "(-abs(" + value + "))";
    case 13:
        return "vec4(equal(" + value + ",vec4(0.0)))";
    default:
        return "vec4(0.0)";
    }
}

// Constants from def instructions, so that the compiler can fold zeros and ones.
std::string literal(const ShaderProgram &program, std::uint32_t index) {
    const auto found = program.ir.float_definitions.find(index);
    if (found == program.ir.float_definitions.end())
        return {};
    std::string result = "vec4(";
    for (const float value : found->second) {
        if (!std::isfinite(value))
            return {};
        char text[40];
        std::snprintf(text, sizeof(text), "%.9g", double(value));
        if (result.back() != '(')
            result += ',';
        result += text;
        if (std::string_view(text).find_first_of(".e") == std::string_view::npos)
            result += ".0";
    }
    return result + ')';
}

std::string operand(const Word &word, bool pixel, const ShaderProgram *literals = nullptr) {
    std::string reg;
    if (word[0] == 2 && (word[3] & 256u)) {
        const std::string offset =
            (word[3] & 2048u) ? "loopAddress"
                              : std::string("int(address.") + kComp[(word[3] >> 9u) & 3u] + ')';
        const std::string limit = pixel ? "params[4].y>=3.0?223:31" : "511";
        reg = "fc[clamp(" + std::to_string(int(word[1])) + '+' + offset + ",0," + limit + ")]";
    } else {
        if (literals && word[0] == 2)
            reg = literal(*literals, word[1]);
        if (reg.empty())
            reg = reg_name(word[0], word[1], pixel);
    }
    if (reg.empty())
        return "vec4(0.0)";
    if (word[2] != 0xe4u) {
        std::string swizzle;
        for (unsigned n = 0; n < 4; ++n)
            swizzle += kComp[(word[2] >> (2 * n)) & 3u];
        reg = '(' + reg + ")." + swizzle;
    }
    return apply_modifier(std::move(reg), word[3] & 255u);
}

unsigned op_arity(std::uint32_t op) {
    using namespace d3d9_gl::shader_ir;
    switch (op) {
    case kMov:
    case kMova:
    case kRcp:
    case kRsq:
    case kExp:
    case kLog:
    case kLit:
    case kFrc:
    case kSgn:
    case kAbs:
    case kNrm:
    case kSincos:
    case kTex:
    case kTexldl:
    case kTexkill:
    case kDsx:
    case kDsy:
    case kExpp:
    case kLogp:
        return 1;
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
    case kPow:
    case kCrs:
    case kM4x4:
    case kM4x3:
    case kM3x4:
    case kM3x3:
    case kM3x2:
        return 2;
    case kMad:
    case kLrp:
    case kCnd:
    case kCmp:
    case kDp2add:
        return 3;
    default:
        return 0;
    }
}

std::string arithmetic_expression(std::uint32_t op, bool pixel) {
    using namespace d3d9_gl::shader_ir;
    switch (op) {
    case kMov:
    case kMova:
        return "a";
    case kAdd:
        return "a+b";
    case kSub:
        return "a-b";
    case kMad:
        return "a*b+c";
    case kMul:
        return "a*b";
    case kRcp:
        return "vec4(1.0/a.x)";
    case kRsq:
        return "vec4(inversesqrt(abs(a.x)))";
    case kDp3:
        return "vec4(dot(a.xyz,b.xyz))";
    case kDp4:
        return "vec4(dot(a,b))";
    case kMin:
        return "min(a,b)";
    case kMax:
        return "max(a,b)";
    case kSlt:
        return "vec4(lessThan(a,b))";
    case kSge:
        return "vec4(greaterThanEqual(a,b))";
    case kExp:
        return "vec4(exp2(a.x))";
    case kLog:
        return "vec4(log2(abs(a.x)))";
    case kLit:
        return "vec4(1.0,max(a.x,0.0),a.x>0.0&&a.y>0.0?pow(a.y,clamp(a.w,-127.9961,127.9961)):0.0,"
               "1.0)";
    case kDst:
        return "vec4(1.0,a.y*b.y,a.z,b.w)";
    case kExpp:
        return "params[4].y==1.0?vec4(exp2(floor(a.x)),fract(a.x),exp2(a.x),1.0):vec4(exp2(a.x))";
    case kLogp:
        return "params[4].y==1.0?vec4(floor(log2(abs(a.x))),abs(a.x)/"
               "exp2(floor(log2(abs(a.x)))),log2(abs(a.x)),1.0):vec4(log2(abs(a.x)))";
    case kLrp:
        return "mix(c,b,a)";
    case kFrc:
        return "fract(a)";
    case kPow:
        return "vec4(abs(a.x)==0.0?(b.x==0.0?1.0:0.0):pow(abs(a.x),b.x))";
    case kCrs:
        return "vec4(cross(a.xyz,b.xyz),0.0)";
    case kSgn:
        return "sign(a)";
    case kAbs:
        return "abs(a)";
    case kNrm:
        return "length(a.xyz)>0.0?a/length(a.xyz):vec4(0.0)";
    case kSincos:
        return "vec4(cos(a.x),sin(a.x),0.0,0.0)";
    case kCnd:
        return pixel ? "((params[4].y==1.0&&params[4].z==4.0)?mix(c,b,greaterThan(a,vec4(0.5))):(a."
                       "w>0.5?b:c))"
                     : "(a.w>0.5?b:c)";
    case kCmp:
        return "mix(c,b,greaterThanEqual(a,vec4(0.0)))";
    case kDp2add:
        return "vec4(dot(a.xy,b.xy)+c.x)";
    default:
        return "vec4(0.0)";
    }
}

std::string store(const Word &dest, bool pixel) {
    if (!(dest[2] & 15u))
        return {};
    std::string reg;
    if (dest[0] == 0 && dest[1] < 32)
        reg = "r" + std::to_string(dest[1]);
    else if (dest[0] == 3)
        reg = pixel && dest[1] < 8 ? "t" + std::to_string(dest[1]) : "address";
    else if (dest[0] == 4 && dest[1] < 16)
        reg = "o" + std::to_string(dest[1]);
    if (reg.empty())
        return {};
    std::string mask;
    for (unsigned n = 0; n < 4; ++n)
        if (dest[2] & (1u << n))
            mask += kComp[n];
    return reg + '.' + mask + "=value." + mask + ';';
}

std::string known_sample(std::uint32_t slot, std::uint32_t mode, bool explicit_lod,
                         const PixelState &state) {
    const auto n = slot & 15u, type = slot >> 4u;
    const bool projected = mode == 1, biased = mode == 2;
    const bool shadow = !type && ((state.shadow_slots >> n) & 1u);
    const std::string handle =
        "uvec2(handles[" + std::to_string(n >> 2u) + "]." + kComp[n & 3u] + ",0u)";
    const std::string sampler = type == 1   ? "samplerCube("
                                : type == 2 ? "sampler3D("
                                : shadow    ? "sampler2DShadow("
                                            : "sampler2D(";
    std::string coord = type || shadow ? "a.xyz" : "a.xy";
    if (projected)
        coord += "/a.w";
    if (shadow)
        coord = "vec3((" + coord + ").xy,clamp((" + coord + ").z,0.0,1.0))";
    std::string result = (explicit_lod ? "textureLod(" : "texture(") + sampler + handle + ")," +
                         coord + (explicit_lod || biased ? ",a.w)" : ")");
    return shadow ? "vec4(vec3(" + result + "),1.0)" : result;
}

// Compare in the rounded 8-bit domain that the generic shader uses, but without
// its floor and function dispatch.
std::string alpha_pass(std::uint32_t function) {
    const std::string alpha = "clamp(o0.a,0.0,1.0)*255.0";
    switch (function) {
    case 2:
        return alpha + "<params[1].z-0.5";
    case 3:
        return "floor(" + alpha + "+0.5)==params[1].z";
    case 4:
        return alpha + "<params[1].z+0.5";
    case 5:
        return alpha + ">=params[1].z+0.5";
    case 6:
        return "floor(" + alpha + "+0.5)!=params[1].z";
    case 7:
        return alpha + ">=params[1].z-0.5";
    default:
        return {};
    }
}

// The word after which alpha is final and no implicit derivative is left. Zero
// means that control flow or a later sample prevents an early decision.
std::size_t early_alpha_word(const ShaderProgram &program) {
    using namespace d3d9_gl::shader_ir;
    std::size_t last = 0;
    unsigned depth = 0;
    bool nested = false, written = false;
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        const auto *w = program.words.data() + n;
        const auto op = w[0][0];
        if (op == kLoop || op == kRep || op == kIf || op == kIfc) {
            ++depth;
            continue;
        }
        if (op == kEndloop || op == kEndrep || op == kEndif) {
            --depth;
            if (nested && !depth) {
                last = n + 6;
                nested = false;
            }
            continue;
        }
        const bool alpha = w[1][0] == 4 && w[1][1] == 0 && (w[1][2] & 8u) && op != kNop &&
                           op != kElse && op != kBreak && op != kBreakc && op != kTexkill;
        if (!alpha && op != kTex && op != kDsx && op != kDsy)
            continue;
        written |= alpha;
        if (depth)
            nested = true;
        else
            last = n + 6;
    }
    return written ? last : 0;
}

Usage analyze_usage(const ShaderProgram &program, bool pixel) {
    using namespace d3d9_gl::shader_ir;
    Usage usage;
    usage.outputs |= 1u;
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        const auto *w = program.words.data() + n;
        const auto op = w[0][0];
        if (op == kNop || op == kEndloop || op == kEndrep || op == kElse || op == kEndif ||
            op == kBreak)
            continue;
        if (op == kLoop) {
            usage.loop_address = true;
            mark_source(w[3], pixel, usage);
            continue;
        }
        if (op == kRep || op == kIf) {
            mark_source(w[2], pixel, usage);
            continue;
        }
        if (op == kIfc || op == kBreakc) {
            usage.compare = true;
            mark_source(w[2], pixel, usage);
            mark_source(w[3], pixel, usage);
            continue;
        }
        if (op == kTexkill) {
            mark_source(w[2], pixel, usage);
            continue;
        }
        if (op == kTex || op == kTexldl) {
            usage.tex = true;
            usage.uniform_component = true;
        }
        const unsigned arity = op_arity(op);
        if (arity >= 1)
            mark_source(w[2], pixel, usage);
        if (op >= kM4x4 && op <= kM3x2) {
            const unsigned rows = op == kM4x4 || op == kM3x4 ? 4 : op == kM3x2 ? 2 : 3;
            for (unsigned row = 0; row < rows; ++row) {
                Word row_operand = w[3];
                row_operand[1] += row;
                mark_source(row_operand, pixel, usage);
            }
        } else {
            if (arity >= 2)
                mark_source(w[3], pixel, usage);
            if (arity >= 3)
                mark_source(w[4], pixel, usage);
        }
        mark_dest(w[1], pixel, usage);
    }
    return usage;
}

} // namespace

namespace {

std::string generate(const ShaderProgram &program, bool pixel, const PixelState *state) {
    using namespace d3d9_gl::shader_ir;
    if (!jit_eligible(program, pixel))
        return {};
    const Usage usage = analyze_usage(program, pixel);
    const ShaderProgram *literals = state ? &program : nullptr;
    std::string source =
        "#version 460\n#extension GL_ARB_bindless_texture : require\n#define D9_JIT 1\n";
    if (pixel)
        source += "#define D9_PIXEL 1\n";
    if (pixel && program.writes_depth)
        source += "#define D9_DEPTH 1\n";
    source += R"(layout(std140, binding=0) uniform Constants { vec4 fc[512]; };
layout(std140, binding=1) uniform DrawState {
    ivec4 ic[16];
    uvec4 bc[4];
    vec4 params[8];
    uvec4 handles[4];
    uvec4 sampleFlags[4];
    vec4 lodBias[4];
};
)";
    if (pixel) {
        source += "layout(location=0) in vec4 varyings[12];\n";
        if (!state)
            source += "layout(location=0) out vec4 colors[4];\n";
        else if (state->outputs)
            source +=
                "layout(location=0) out vec4 colors[" + std::to_string(state->outputs) + "];\n";
    } else {
        source += "layout(location=0) in vec4 attributes[16];\n"
                  "layout(location=0) out vec4 varyings[12];\n";
    }
    if (usage.uniform_component && !state) {
        source +=
            "uint uniformComponent(uvec4 v, uint i){return i==0u?v.x:i==1u?v.y:i==2u?v.z:v.w;}\n"
            "float uniformComponent(vec4 v, uint i){return i==0u?v.x:i==1u?v.y:i==2u?v.z:v.w;}\n";
    }
    if (usage.proj_z)
        source += "vec4 projDivZ(vec4 x){return vec4(x.xy/x.z,x.zw);}\n";
    if (usage.proj_w)
        source += "vec4 projDivW(vec4 x){return vec4(x.xy/x.w,x.zw);}\n";
    if (usage.compare) {
        source += R"(bool compareValues(uint control, float a, float b) {
    switch(control) {
    case 1u: return a>b;
    case 2u: return a==b;
    case 3u: return a>=b;
    case 4u: return a<b;
    case 5u: return a!=b;
    case 6u: return a<=b;
    default: return false;
    }
}
)";
    }
    if (usage.tex && !state) {
        if (pixel) {
            source +=
                R"(vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {
    uint n=slot&15u, flags=uniformComponent(sampleFlags[n>>2u],n&3u), kind=flags&3u;
    if((flags&4u)!=0u) return vec4(0.0,0.0,0.0,1.0);
    uvec2 handle=uvec2(uniformComponent(handles[n>>2u],n&3u),0u);
    if(projected) coord.xyz/=coord.w;
    float lod=uniformComponent(lodBias[n>>2u],n&3u)+(bias?coord.w:0.0);
    vec4 color;
    if(kind==1u) color=explicitLod?textureLod(samplerCube(handle),coord.xyz,coord.w):texture(samplerCube(handle),coord.xyz,lod);
    else if(kind==2u) color=explicitLod?textureLod(sampler3D(handle),coord.xyz,coord.w):texture(sampler3D(handle),coord.xyz,lod);
    else if(kind==3u) {
        vec3 depthCoord=vec3(coord.xy,clamp(coord.z,0.0,1.0));
        float depth=explicitLod?textureLod(sampler2DShadow(handle),depthCoord,coord.w):texture(sampler2DShadow(handle),depthCoord,lod);
        color=vec4(vec3(depth),1.0);
    } else {
        if((flags&16u)!=0u) coord.y=1.0-coord.y;
        color=explicitLod?textureLod(sampler2D(handle),coord.xy,coord.w):texture(sampler2D(handle),coord.xy,lod);
    }
    return (flags&8u)!=0u?vec4(0.0,0.0,0.0,color.a):color;
}
)";
        } else {
            source +=
                R"(vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {
    uint n=slot&15u, flags=uniformComponent(sampleFlags[n>>2u],n&3u), kind=flags&3u;
    if((flags&4u)!=0u) return vec4(0.0,0.0,0.0,1.0);
    uvec2 handle=uvec2(uniformComponent(handles[n>>2u],n&3u),0u);
    if(projected) coord.xyz/=coord.w;
    vec4 color;
    if(kind==1u) color=textureLod(samplerCube(handle),coord.xyz,coord.w);
    else if(kind==2u) color=textureLod(sampler3D(handle),coord.xyz,coord.w);
    else if(kind==3u) color=vec4(vec3(textureLod(sampler2DShadow(handle),vec3(coord.xy,clamp(coord.z,0.0,1.0)),coord.w)),1.0);
    else color=textureLod(sampler2D(handle),coord.xy,coord.w);
    return (flags&8u)!=0u?vec4(0.0,0.0,0.0,color.a):color;
}
)";
        }
    }
    source += "void main(){\n";
    for (unsigned i = 0; i < 16; ++i) {
        if (!(usage.inputs & (1u << i)))
            continue;
        if (!pixel) {
            source += "vec4 v" + std::to_string(i) + "=attributes[" + std::to_string(i) +
                      "];if((uint(params[7].w)&" + std::to_string(1u << i) + "u)!=0u)v" +
                      std::to_string(i) + ".w=1.0;\n";
        } else if (i >= 2 && i < 10 && !state) {
            source += "vec4 v" + std::to_string(i) +
                      "=params[4].w>0.5?vec4(gl_PointCoord,0.0,1.0):varyings[" + std::to_string(i) +
                      "];\n";
        } else if (i < 12) {
            source += "vec4 v" + std::to_string(i) + "=varyings[" + std::to_string(i) + "];\n";
        } else if (i == 14) {
            source += program.ir.misc_input_masks[0]
                          ? "vec4 v14=vec4(gl_FragCoord.xy-vec2(0.5),0.0,0.0);\n"
                          : "vec4 v14=vec4(gl_FragCoord.xyz,gl_FragCoord.w);\n";
        } else if (i == 15) {
            source += "vec4 v15=vec4(gl_FrontFacing?1.0:-1.0,0.0,0.0,0.0);\n";
        } else {
            source += "vec4 v" + std::to_string(i) + "=vec4(0.0);\n";
        }
    }
    if (pixel) {
        for (unsigned i = 0; i < 8; ++i) {
            if (usage.tex_temps & (1u << i)) {
                source += "vec4 t" + std::to_string(i) +
                          (state ? "=varyings["
                                 : "=params[4].w>0.5?vec4(gl_PointCoord,0.0,1.0):varyings[") +
                          std::to_string(i + 2) + "];\n";
            }
        }
    }
    for (unsigned i = 0; i < 32; ++i)
        if (usage.temps & (1u << i))
            source += "vec4 r" + std::to_string(i) + "=vec4(0.0);\n";
    for (unsigned i = 0; i < 16; ++i) {
        if (!(usage.outputs & (1u << i)))
            continue;
        if (pixel && i == 0)
            source += "vec4 o0=vec4(0.0,0.0,0.0,1.0);\n";
        else if (!pixel && i == 11)
            source += "vec4 o11=vec4(1.0,0.0,0.0,0.0);\n";
        else if (!pixel && i == 12)
            source += "vec4 o12=vec4(params[0].w,0.0,0.0,0.0);\n";
        else
            source += "vec4 o" + std::to_string(i) + "=vec4(0.0);\n";
    }
    if (usage.address)
        source += "vec4 address=vec4(0.0);\n";
    if (usage.loop_address)
        source += "int loopAddress=0;\n";

    const std::string pass = state ? alpha_pass(state->alpha_func) : std::string{};
    const std::size_t early = pass.empty() ? 0 : early_alpha_word(program);
    // Skipping only pays when it saves more than the branch itself costs.
    const bool skip_rest = early && program.words.size() - early >= 8 * 6;
    auto test_alpha = [&](std::size_t word) {
        if (!early || word != early)
            return;
        source += "bool visible=" + pass + ";\nif(!visible)discard;\n";
        if (skip_rest)
            source += "if(visible){\n";
    };
    std::vector<std::string> loops;
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        test_alpha(n);
        const auto *w = program.words.data() + n;
        const auto op = w[0][0];
        if (op == kNop)
            continue;
        if (op == kLoop || op == kRep) {
            const auto loop_id = std::to_string(n / 6);
            loops.push_back(loop_id);
            source += "{vec4 data" + loop_id + '=' +
                      operand(w[op == kLoop ? 3 : 2], pixel, literals) + ";uint count" + loop_id +
                      "=uint(clamp(data" + loop_id + ".x,0.0,255.0));";
            if (usage.loop_address)
                source += "int saved" + loop_id + "=loopAddress;";
            if (op == kLoop)
                source += "loopAddress=int(data" + loop_id + ".y);";
            source += "for(uint iter" + loop_id + "=0u;iter" + loop_id + "<count" + loop_id +
                      ";++iter" + loop_id + "){\n";
            continue;
        }
        if (op == kEndloop || op == kEndrep) {
            const auto &loop_id = loops.back();
            if (op == kEndloop)
                source += "if(iter" + loop_id + "+1u<count" + loop_id + ")loopAddress+=int(data" +
                          loop_id + ".z);";
            source += '}';
            if (usage.loop_address)
                source += "loopAddress=saved" + loop_id + ';';
            source += "}\n";
            loops.pop_back();
            continue;
        }
        if (op == kBreak || op == kBreakc) {
            if (op == kBreak)
                source += "break;\n";
            else
                source += "if(compareValues(" + std::to_string(w[0][1]) + "u,(" +
                          operand(w[2], pixel, literals) + ").x,(" +
                          operand(w[3], pixel, literals) + ").x))break;\n";
            continue;
        }
        if (op == kIf || op == kIfc) {
            const auto a = '(' + operand(w[2], pixel, literals) + ").x";
            if (op == kIf)
                source += "if(" + a + "!=0.0){\n";
            else
                source += "if(compareValues(" + std::to_string(w[0][1]) + "u," + a + ",(" +
                          operand(w[3], pixel, literals) + ").x)){\n";
            continue;
        }
        if (op == kElse) {
            source += "}else{\n";
            continue;
        }
        if (op == kEndif) {
            source += "}\n";
            continue;
        }
        if (op == kTexkill) {
            source += "if(any(lessThan((" + operand(w[2], pixel, literals) +
                      ").xyz,vec3(0.0))))discard;\n";
            continue;
        }
        const std::string target = store(w[1], pixel);
        const bool side_effect = op == kTex || op == kTexldl;
        if (target.empty() && !side_effect)
            continue;
        const unsigned arity = op_arity(op);
        source += '{';
        if (arity >= 1)
            source += "vec4 a=" + operand(w[2], pixel, literals) + ';';
        if (arity >= 2 && !(op >= kM4x4 && op <= kM3x2))
            source += "vec4 b=" + operand(w[3], pixel, literals) + ';';
        if (arity >= 3)
            source += "vec4 c=" + operand(w[4], pixel, literals) + ';';
        source += "vec4 value";
        if (op >= kM4x4 && op <= kM3x2) {
            const unsigned rows = op == kM4x4 || op == kM3x4 ? 4 : op == kM3x2 ? 2 : 3;
            const bool four = op == kM4x4 || op == kM4x3;
            source += "=vec4(0.0);";
            for (unsigned row = 0; row < rows; ++row) {
                Word row_operand = w[3];
                row_operand[1] += row;
                source += "value[" + std::to_string(row) + "]=dot(" + (four ? "a," : "a.xyz,(") +
                          (four ? '(' + operand(row_operand, pixel, literals) + ')'
                                : operand(row_operand, pixel, literals) + ").xyz") +
                          ");";
            }
        } else if (op == kTex || op == kTexldl) {
            const auto slot = w[1][3] >> 16;
            if (state)
                source += '=' + known_sample(slot, w[0][1], op == kTexldl, *state) + ';';
            else
                source += "=sampleD9(" + std::to_string(slot) + "u,a," +
                          (op == kTexldl ? "true" : "false") + ',' +
                          (w[0][1] == 1 ? "true" : "false") + ',' +
                          (w[0][1] == 2 ? "true" : "false") + ");";
        } else if (op == kDsx || op == kDsy) {
            source += op == kDsx ? "=dFdx(a);" : "=dFdy(a);";
        } else if (state && op == kNrm) {
            source += "=a*min(inversesqrt(dot(a.xyz,a.xyz)),3.402823e38);";
        } else {
            source += '=' + arithmetic_expression(op, pixel) + ';';
        }
        const auto shift = static_cast<std::int8_t>(w[1][3] & 255u);
        if (shift)
            source += "value*=exp2(" + std::to_string(shift) + ".0);";
        if (w[1][3] & 256u)
            source += "value=clamp(value,0.0,1.0);";
        if (w[1][0] == 3 && !pixel)
            source += "value=sign(value)*floor(abs(value)+0.5);";
        source += target + "}\n";
    }

    if (!pixel) {
        source += "gl_Position=o0;\n";
        source += (usage.outputs & (1u << 12))
                      ? "gl_PointSize=clamp(o12.x,params[4].z,params[4].w);\n"
                      : "gl_PointSize=clamp(params[0].w,params[4].z,params[4].w);\n";
        source += "gl_Position.xy+=params[0].xy*gl_Position.w;\n";
        for (unsigned i = 0; i < 11; ++i) {
            source +=
                "varyings[" + std::to_string(i) + "]=" +
                ((usage.outputs & (1u << (i + 1))) ? "o" + std::to_string(i + 1) : "vec4(0.0)") +
                ";\n";
        }
        source += "varyings[11]=vec4(gl_Position.z);\n}\n";
    } else if (state) {
        test_alpha(program.words.size());
        if (skip_rest)
            source += "}\n";
        if (!pass.empty() && !early)
            source += "if(!(" + pass + "))discard;\n";
        for (unsigned i = 0; i < state->outputs; ++i)
            source += "colors[" + std::to_string(i) +
                      "]=" + ((usage.outputs & (1u << i)) ? "o" + std::to_string(i) : "vec4(0.0)") +
                      ";\n";
        source += "}\n";
    } else {
        if (program.ir.major == 1) {
            source += (usage.temps & 1u) ? "if(params[4].y==1.0)o0=clamp(r0,0.0,1.0);\n"
                                         : "if(params[4].y==1.0)o0=vec4(0.0);\n";
        }
        source += R"(if(params[1].x>0.5){
    float a=floor(clamp(o0.a,0.0,1.0)*255.0+0.5);
    uint f=uint(params[1].y);
    float ref=params[1].z;
    bool pass=f==8u||(f==2u&&a<ref)||(f==3u&&a==ref)||(f==4u&&a<=ref)||(f==5u&&a>ref)||(f==6u&&a!=ref)||(f==7u&&a>=ref);
    if(!pass)discard;
}
if(params[1].w>0.5){
    float f=varyings[10].x,z=abs(varyings[11].x);
    if(params[3].x==1.0)f=exp(-params[3].w*z);
    else if(params[3].x==2.0){float d=params[3].w*z;f=exp(-d*d);}
    else if(params[3].x==3.0)f=params[3].z!=params[3].y?(params[3].z-z)/(params[3].z-params[3].y):0.0;
    o0.rgb=mix(params[2].rgb,o0.rgb,clamp(f,0.0,1.0));
}
)";
        source += "if(params[4].x>0.5){\n";
        for (unsigned i = 0; i < 4; ++i) {
            if (!(usage.outputs & (1u << i)))
                continue;
            const std::string o = "o" + std::to_string(i);
            source += "{vec3 c=clamp(" + o + ".rgb,0.0,1.0);" + o +
                      ".rgb=mix(1.055*pow(c,vec3(1.0/"
                      "2.4))-0.055,12.92*c,lessThanEqual(c,vec3(0.0031308)));}\n";
        }
        source += "}\n";
        for (unsigned i = 0; i < 4; ++i) {
            source += "colors[" + std::to_string(i) +
                      "]=" + ((usage.outputs & (1u << i)) ? "o" + std::to_string(i) : "vec4(0.0)") +
                      ";\n";
        }
        if (program.writes_depth) {
            source += (usage.outputs & (1u << 4)) ? "gl_FragDepth=o4.x;\n" : "gl_FragDepth=0.0;\n";
        }
        source += "}\n";
    }
    return source;
}

} // namespace

std::string specialize(const ShaderProgram &program, bool pixel, const char *, const char *,
                       const char *) {
    return generate(program, pixel, nullptr);
}

std::string specialize_pixel_state(const ShaderProgram &program, const PixelState &state) {
    if (program.ir.major < 2 || program.writes_depth || state.outputs > 4 ||
        (state.alpha_func && alpha_pass(state.alpha_func).empty()))
        return {};
    return generate(program, true, &state);
}

PixelSamplers pixel_samplers(const ShaderProgram &program) {
    using namespace d3d9_gl::shader_ir;
    PixelSamplers result;
    std::uint16_t plain = 0;
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        const auto *w = program.words.data() + n;
        if (w[0][0] != kTex && w[0][0] != kTexldl)
            continue;
        const auto slot = w[1][3] >> 16;
        const auto bit = std::uint16_t(1u << (slot & 15u));
        if (slot >> 4u == 1)
            result.cube |= bit;
        else if (slot >> 4u == 2)
            result.volume |= bit;
        else if (w[0][0] == kTex && w[0][1] == 1)
            result.projected |= bit;
        else
            plain |= bit;
    }
    result.projected &= std::uint16_t(~plain);
    return result;
}

} // namespace d3d9_deko
