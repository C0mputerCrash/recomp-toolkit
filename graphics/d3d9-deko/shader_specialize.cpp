#include "shader_specialize.h"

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
    source += R"(
void executeD9(uint count, bool pixel) {
    for(int i=0;i<32;++i) r[i]=vec4(0.0);
    for(int i=0;i<16;++i) outputs[i]=vec4(0.0);
    if(pixel) outputs[0].a=1.0; else outputs[11].x=1.0;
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
            source += "{vec4 data" + loop_id + "=sourceValue(" + literal(w[op == kLoop ? 3 : 2]) +
                      ");int saved" + loop_id + "=loopAddress;uint count" + loop_id +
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
                source += "if(compareValues(" + std::to_string(w[0][1]) + "u,sourceValue(" +
                          literal(w[2]) + ").x,sourceValue(" + literal(w[3]) + ").x))break;\n";
            continue;
        }
        if (op == kIf || op == kIfc) {
            const auto a = "sourceValue(" + literal(w[2]) + ").x";
            if (op == kIf)
                source += "if(" + a + "!=0.0){\n";
            else
                source += "if(compareValues(" + std::to_string(w[0][1]) + "u," + a +
                          ",sourceValue(" + literal(w[3]) + ").x)){\n";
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
        source += "{vec4 a=sourceValue(" + literal(w[2]) + ");";
        if (op == kTexkill) {
            source += "if(any(lessThan(a.xyz,vec3(0.0)))) discard; }\n";
            continue;
        }
        source += "vec4 b=sourceValue(" + literal(w[3]) + "), c=sourceValue(" + literal(w[4]) +
                  "), value;";
        if (op >= kM4x4 && op <= kM3x2) {
            const unsigned rows = op == kM4x4 || op == kM3x4 ? 4 : op == kM3x2 ? 2 : 3;
            const bool four = op == kM4x4 || op == kM4x3;
            source += "value=vec4(0.0);";
            for (unsigned row = 0; row < rows; ++row) {
                Word operand = w[3];
                operand[1] += row;
                source += "value[" + std::to_string(row) + "]=dot(" +
                          (four ? "a,sourceValue(" : "a.xyz,sourceValue(") + literal(operand) +
                          (four ? "));" : ").xyz);");
            }
        } else if (op == kTex || op == kTexldl) {
            const auto slot = w[1][3] >> 16;
            source += "value=sampleD9(" + std::to_string(slot) + "u,a," +
                      (op == kTexldl ? "true" : "false") + ',' + (w[0][1] == 2 ? "true" : "false") +
                      ',' + (w[0][1] == 1 ? "true" : "false") + ");";
        } else if (op == kDsx || op == kDsy) {
            source += op == kDsx ? "value=dFdx(a);" : "value=dFdy(a);";
        } else {
            source += "value=arithmetic(" + std::to_string(op) + "u,a,b,c);";
        }
        source += "uvec4 d=" + literal(w[1]) + R"(;
        int shift=int(d.w<<24u)>>24;
        value*=exp2(float(shift));
        if((d.w&256u)!=0u) value=clamp(value,0.0,1.0);
        if(d.x==3u && !pixel) value=sign(value)*floor(abs(value)+0.5);
        for(uint k=0u;k<4u;++k) if((d.z&(1u<<k))!=0u) {
            if(d.x==0u && d.y<32u) r[d.y][k]=value[k];
            else if(d.x==3u && pixel && d.y<8u) t[d.y][k]=value[k];
            else if(d.x==3u) address[k]=value[k];
            else if(d.x==4u && d.y<16u) outputs[d.y][k]=value[k];
        }}
)";
    }
    source += "}\n";
    source += pixel ? fragment : vertex;
    return source;
}

} // namespace d3d9_deko
