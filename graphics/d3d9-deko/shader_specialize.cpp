#include "shader_specialize.h"

#include <algorithm>

namespace d3d9_deko {
namespace {

std::string literal(const Word &word) {
    std::string result = "uvec4(";
    for (unsigned i = 0; i < 4; ++i) {
        if (i)
            result += ',';
        result += std::to_string(word[i]) + 'u';
    }
    return result + ')';
}

std::string operand(const Word &word) {
    std::string reg;
    if (word[3] & 256u)
        return "sourceValue(" + literal(word) + ')';
    switch (word[0]) {
    case 0:
        if (word[1] < 32)
            reg = "r[" + std::to_string(word[1]) + ']';
        break;
    case 1:
        if (word[1] < 16)
            reg = "v[" + std::to_string(word[1]) + ']';
        break;
    case 2:
        reg = "fc[" + std::to_string(std::min(word[1], 511u)) + ']';
        break;
    case 3:
        reg = word[1] < 8 ? "t[" + std::to_string(word[1]) + ']' : "address";
        break;
    case 7:
        if (word[1] < 16)
            reg = "vec4(ic[" + std::to_string(word[1]) + "])";
        break;
    case 14:
        if (word[1] < 16)
            reg = "vec4(bc[" + std::to_string(word[1] >> 2) + "][" + std::to_string(word[1] & 3u) +
                  "]!=0u?1.0:0.0)";
        break;
    case 18:
        reg = "address";
        break;
    }
    const auto modifier = word[3] & 255u;
    if (reg.empty() || (modifier != 0 && modifier != 1 && modifier != 11 && modifier != 12))
        return "sourceValue(" + literal(word) + ')';
    if (word[2] != 0xe4u) {
        constexpr char components[] = "xyzw";
        std::string swizzle;
        for (unsigned n = 0; n < 4; ++n)
            swizzle += components[(word[2] >> (2 * n)) & 3u];
        reg = '(' + reg + ")." + swizzle;
    }
    if (modifier == 1)
        return "(-" + reg + ')';
    if (modifier == 11)
        return "abs(" + reg + ')';
    if (modifier == 12)
        return "(-abs(" + reg + "))";
    return reg;
}

std::string arithmetic_expression(std::uint32_t op) {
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
    case kCmp:
        return "mix(c,b,greaterThanEqual(a,vec4(0.0)))";
    case kDp2add:
        return "vec4(dot(a.xy,b.xy)+c.x)";
    default:
        return "arithmetic(" + std::to_string(op) + "u,a,b,c)";
    }
}

std::string store(const Word &destination, bool pixel) {
    std::string reg;
    if (destination[0] == 0 && destination[1] < 32)
        reg = "r[" + std::to_string(destination[1]) + ']';
    else if (destination[0] == 3)
        reg = pixel && destination[1] < 8 ? "t[" + std::to_string(destination[1]) + ']' : "address";
    else if (destination[0] == 4 && destination[1] < 16)
        reg = "outputs[" + std::to_string(destination[1]) + ']';
    if (reg.empty() || !(destination[2] & 15u))
        return {};
    constexpr char components[] = "xyzw";
    std::string mask;
    for (unsigned n = 0; n < 4; ++n)
        if (destination[2] & (1u << n))
            mask += components[n];
    return reg + '.' + mask + "=value." + mask + ';';
}

} // namespace

std::string specialize(const ShaderProgram &program, bool pixel, const char *common,
                       const char *vertex, const char *fragment) {
    using namespace d3d9_gl::shader_ir;
    if (!jit_eligible(program, pixel))
        return {};
    std::string source =
        "#version 460\n#extension GL_ARB_bindless_texture : require\n#define D9_JIT 1\n";
    if (pixel)
        source += "#define D9_PIXEL 1\n";
    if (pixel && program.writes_depth)
        source += "#define D9_DEPTH 1\n";
    source += common;
    // Preserve the existing cache key unless the pixel shader uses relative constants.
    if (!pixel || !program.ir.relative_constants) {
        constexpr char updated[] = "#ifdef D9_PIXEL\n"
                                   "        a=fc[clamp(i,0,params[4].y>=3.0?223:31)];\n"
                                   "#else\n"
                                   "        a=fc[clamp(i,0,511)];\n"
                                   "#endif";
        constexpr char original[] = "        a=fc[clamp(i,0,511)];";
        const auto position = source.find(updated);
        if (position != std::string::npos)
            source.replace(position, sizeof(updated) - 1, original);
    }
    source += R"(
void executeD9(uint count, bool pixel) {
    for(int i=0;i<32;++i) r[i]=vec4(0.0);
    for(int i=0;i<16;++i) outputs[i]=vec4(0.0);
    if(pixel) outputs[0].a=1.0;
    else { outputs[11].x=1.0; outputs[12].x=params[0].w; }
    address=vec4(0.0); loopAddress=0;
)";
    std::vector<std::string> loops;
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        const auto *w = program.words.data() + n;
        const auto op = w[0][0];
        if (op == kNop)
            continue;
        if (op == kLoop || op == kRep) {
            const auto loop_id = std::to_string(n / 6);
            loops.push_back(loop_id);
            source += "{vec4 data" + loop_id + '=' + operand(w[op == kLoop ? 3 : 2]) +
                      ";int saved" + loop_id + "=loopAddress;uint count" + loop_id +
                      "=uint(clamp(data" + loop_id + ".x,0.0,255.0));";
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
            source += "}loopAddress=saved" + loop_id + ";}\n";
            loops.pop_back();
            continue;
        }
        if (op == kBreak || op == kBreakc) {
            if (op == kBreak)
                source += "break;\n";
            else
                source += "if(compareValues(" + std::to_string(w[0][1]) + "u,(" + operand(w[2]) +
                          ").x,(" + operand(w[3]) + ").x))break;\n";
            continue;
        }
        if (op == kIf || op == kIfc) {
            const auto a = '(' + operand(w[2]) + ").x";
            if (op == kIf)
                source += "if(" + a + "!=0.0){\n";
            else
                source += "if(compareValues(" + std::to_string(w[0][1]) + "u," + a + ",(" +
                          operand(w[3]) + ").x)){\n";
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
        source += "{vec4 a=" + operand(w[2]) + ';';
        if (op == kTexkill) {
            source += "if(any(lessThan(a.xyz,vec3(0.0)))) discard; }\n";
            continue;
        }
        source += "vec4 b=" + operand(w[3]) + ",c=" + operand(w[4]) + ",value;";
        if (op >= kM4x4 && op <= kM3x2) {
            const unsigned rows = op == kM4x4 || op == kM3x4 ? 4 : op == kM3x2 ? 2 : 3;
            const bool four = op == kM4x4 || op == kM4x3;
            source += "value=vec4(0.0);";
            for (unsigned row = 0; row < rows; ++row) {
                Word row_operand = w[3];
                row_operand[1] += row;
                source +=
                    "value[" + std::to_string(row) + "]=dot(" + (four ? "a," : "a.xyz,(") +
                    (four ? '(' + operand(row_operand) + ')' : operand(row_operand) + ").xyz") +
                    ");";
            }
        } else if (op == kTex || op == kTexldl) {
            const auto slot = w[1][3] >> 16;
            source += "value=sampleD9(" + std::to_string(slot) + "u,a," +
                      (op == kTexldl ? "true" : "false") + ',' + (w[0][1] == 1 ? "true" : "false") +
                      ',' + (w[0][1] == 2 ? "true" : "false") + ");";
        } else if (op == kDsx || op == kDsy) {
            source += op == kDsx ? "value=dFdx(a);" : "value=dFdy(a);";
        } else {
            source += "value=" + arithmetic_expression(op) + ';';
        }
        const auto shift = static_cast<std::int8_t>(w[1][3] & 255u);
        if (shift)
            source += "value*=exp2(" + std::to_string(shift) + ".0);";
        if (w[1][3] & 256u)
            source += "value=clamp(value,0.0,1.0);";
        if (w[1][0] == 3 && !pixel)
            source += "value=sign(value)*floor(abs(value)+0.5);";
        source += store(w[1], pixel) + "}\n";
    }
    source += "}\n";
    source += pixel ? fragment : vertex;
    // Keep cached shader sources unchanged when VPOS is unused.
    if (pixel && !program.ir.misc_input_masks[0]) {
        constexpr char corrected[] = "v[14]=vec4(gl_FragCoord.xy-vec2(0.5),0.0,0.0);";
        constexpr char unused[] = "v[14]=vec4(gl_FragCoord.xyz,gl_FragCoord.w);";
        const auto position = source.rfind(corrected);
        if (position != std::string::npos)
            source.replace(position, sizeof(corrected) - 1, unused);
    }
    return source;
}

} // namespace d3d9_deko
