#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

#include "../gl_program_cache.h"
#include "../glsl_translator.h"
#include "../gl_shader_diagnostics.h"
#include "../render_target.h"
#include "../shader_ir.h"
#include "../uniform_buffers.h"

#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace {

using CreateContextAttribs = HGLRC(WINAPI *)(HDC, HGLRC, const int *);

PROC load_gl(const char *name) {
    PROC proc = wglGetProcAddress(name);
    if (!proc || proc == reinterpret_cast<PROC>(1) || proc == reinterpret_cast<PROC>(2) ||
        proc == reinterpret_cast<PROC>(3) || proc == reinterpret_cast<PROC>(-1)) {
        const HMODULE module = GetModuleHandleA("opengl32.dll");
        proc = module ? GetProcAddress(module, name) : nullptr;
    }
    return proc;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcA(window, message, wparam, lparam);
}

void *resolve_program_proc(void *, const char *name) {
    return reinterpret_cast<void *>(load_gl(name));
}

std::string read_source(const char *path) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return {};
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

std::uint32_t token_dst(std::uint32_t type, std::uint32_t index) {
    constexpr std::uint32_t parameter = 0x80000000u;
    return parameter | index | ((type & 7) << 28) | ((type & 0x18) << 8) | (15u << 16);
}
std::uint32_t token_src(std::uint32_t type, std::uint32_t index) {
    constexpr std::uint32_t parameter = 0x80000000u;
    constexpr std::uint32_t identity = 0x00e40000u;
    return parameter | index | ((type & 7) << 28) | ((type & 0x18) << 8) | identity;
}
std::uint32_t instruction(std::uint32_t opcode, std::uint32_t operands) {
    return (operands << 24) | opcode;
}

bool compile_generated_shader_pairs(d3d9_gl::ProgramApi api, std::string &error) {
    using namespace d3d9_gl::shader_ir;
    constexpr std::uint32_t end_token = 0xffff;
    const std::vector<std::uint32_t> vs2 = {0xfffe0200,      instruction(31, 2), 0,
                                            token_dst(1, 0), instruction(1, 2),  token_dst(4, 0),
                                            token_src(1, 0), end_token};
    const std::vector<std::uint32_t> vs3 = {0xfffe0300,      instruction(31, 2), 0,
                                            token_dst(1, 0), instruction(31, 2), 0,
                                            token_dst(6, 0), instruction(31, 2), (5u << 16) | 5u,
                                            token_dst(6, 1), instruction(1, 2),  token_dst(6, 0),
                                            token_src(1, 0), instruction(1, 2),  token_dst(6, 1),
                                            token_src(1, 0), end_token};
    const std::vector<std::uint32_t> ps2 = {0xffff0200, instruction(1, 2), token_dst(8, 0),
                                            token_src(2, 0), end_token};
    const std::vector<std::uint32_t> ps3 = {0xffff0300,       instruction(31, 2), (2u << 27),
                                            token_dst(10, 0), instruction(31, 2), (5u << 16) | 5u,
                                            token_dst(1, 0),  instruction(66, 3), token_dst(8, 0),
                                            token_src(1, 0),  token_src(10, 0),   end_token};

    Program vertex2, pixel2, vertex3, pixel3;
    if (!decode(vs2.data(), vs2.size(), false, &vertex2, &error) ||
        !decode(ps2.data(), ps2.size(), true, &pixel2, &error) ||
        !decode(vs3.data(), vs3.size(), false, &vertex3, &error) ||
        !decode(ps3.data(), ps3.size(), true, &pixel3, &error))
        return false;
    GlslShaderSource source_vs2, source_ps2, source_vs3, source_ps3;
    const GlslShaderVariant variant{};
    if (!translate_glsl_430(vertex2, variant, &source_vs2, &error) ||
        !translate_glsl_430(pixel2, variant, &source_ps2, &error) ||
        !translate_glsl_430(vertex3, variant, &source_vs3, &error) ||
        !translate_glsl_430(pixel3, variant, &source_ps3, &error))
        return false;
    d3d9_gl::ProgramCache cache(api, 4);
    const auto pair2 = cache.get_or_create(source_vs2.source, source_ps2.source);
    if (!pair2) {
        error = "generated SM2 pair: " + pair2.error;
        return false;
    }
    const auto pair3 = cache.get_or_create(source_vs3.source, source_ps3.source);
    if (!pair3) {
        error = "generated SM3 pair: " + pair3.error;
        return false;
    }
    GlslShaderVariant dynamic_constants;
    dynamic_constants.dynamic_int = dynamic_constants.dynamic_bool = true;
    GlslShaderSource dynamic_vs2, dynamic_ps2;
    if (!translate_glsl_430(vertex2, dynamic_constants, &dynamic_vs2, &error) ||
        !translate_glsl_430(pixel2, dynamic_constants, &dynamic_ps2, &error))
        return false;
    const auto dynamic_pair = cache.get_or_create(dynamic_vs2.source, dynamic_ps2.source);
    if (!dynamic_pair) {
        error = "generated SM2 pair with dynamic constant declarations: " + dynamic_pair.error;
        return false;
    }
    GlslShaderVariant wrappers;
    wrappers.fog = true;
    wrappers.srgb_write = true;
    GlslShaderSource wrapped_pixel3;
    if (!translate_glsl_430(pixel3, wrappers, &wrapped_pixel3, &error))
        return false;
    const auto wrapped_pair3 = cache.get_or_create(source_vs3.source, wrapped_pixel3.source);
    if (!wrapped_pair3) {
        error = "generated fog/sRGB SM3 pair: " + wrapped_pair3.error;
        return false;
    }
    auto projected_words = ps3;
    projected_words[7] |= 1u << 16;
    Program projected_pixel3;
    GlslShaderSource projected_source;
    if (!decode(projected_words.data(), projected_words.size(), true, &projected_pixel3, &error) ||
        !translate_glsl_430(projected_pixel3, variant, &projected_source, &error))
        return false;
    const auto projected_pair3 = cache.get_or_create(source_vs3.source, projected_source.source);
    if (!projected_pair3) {
        error = "generated projected SM3 pair: " + projected_pair3.error;
        return false;
    }
    for (const auto &sampler_case :
         std::array<std::pair<std::uint32_t, const char *>, 2>{{{3, "cube"}, {4, "volume"}}}) {
        auto sampler_words = ps3;
        sampler_words[2] = sampler_case.first << 27;
        Program sampler_pixel;
        GlslShaderSource sampler_source;
        if (!decode(sampler_words.data(), sampler_words.size(), true, &sampler_pixel, &error) ||
            !translate_glsl_430(sampler_pixel, variant, &sampler_source, &error))
            return false;
        const auto sampler_pair = cache.get_or_create(source_vs3.source, sampler_source.source);
        if (!sampler_pair) {
            error = std::string("generated ") + sampler_case.second +
                    " SM3 pair: " + sampler_pair.error;
            return false;
        }
    }
    GlslShaderVariant shadow_variant;
    shadow_variant.depth = 1;
    GlslShaderSource shadow_source;
    if (!translate_glsl_430(pixel3, shadow_variant, &shadow_source, &error))
        return false;
    const auto shadow_pair = cache.get_or_create(source_vs3.source, shadow_source.source);
    if (!shadow_pair) {
        error = "generated shadow SM3 pair: " + shadow_pair.error;
        return false;
    }
    const std::vector<std::uint32_t> ps2_depth = {0xffff0200, instruction(1, 2), token_dst(9, 0),
                                                  token_src(2, 0), end_token};
    Program pixel_depth;
    GlslShaderSource source_ps2_depth;
    if (!decode(ps2_depth.data(), ps2_depth.size(), true, &pixel_depth, &error) ||
        !translate_glsl_430(pixel_depth, variant, &source_ps2_depth, &error))
        return false;
    const auto depth_pair = cache.get_or_create(source_vs2.source, source_ps2_depth.source);
    if (!depth_pair) {
        error = "generated depth-output SM2 pair: " + depth_pair.error;
        return false;
    }
    return true;
}

d3d9_gl::ProgramResult compile_dynamic_constants_pair(d3d9_gl::ProgramCache &cache) {
    using namespace d3d9_gl::shader_ir;
    const std::vector<std::uint32_t> vs = {
        0xfffe0300,
        instruction(kDcl, 2), 0, token_dst(kInput, 0),
        instruction(kDcl, 2), 0, token_dst(kTexcoordOut, 0),
        instruction(kDcl, 2), 5, token_dst(kTexcoordOut, 1),
        instruction(kMov, 2), token_dst(kTexcoordOut, 0), token_src(kInput, 0),
        instruction(kMov, 2), token_dst(kTemp, 0), token_src(kConst, 0),
        instruction(kIf, 1), token_src(kConstBool, 5),
        instruction(kRep, 1), token_src(kConstInt, 3),
        instruction(kAdd, 3), token_dst(kTemp, 0), token_src(kTemp, 0), token_src(kConst, 1),
        instruction(kEndrep, 0),
        instruction(kEndif, 0),
        instruction(kMov, 2), token_dst(kTexcoordOut, 1), token_src(kTemp, 0),
        0xffff};
    const std::vector<std::uint32_t> ps = {
        0xffff0300,
        instruction(kDcl, 2), 5, token_dst(kInput, 0),
        instruction(kMov, 2), token_dst(kTemp, 0), token_src(kInput, 0),
        instruction(kIf, 1), token_src(kConstBool, 5),
        instruction(kRep, 1), token_src(kConstInt, 3),
        instruction(kAdd, 3), token_dst(kTemp, 0), token_src(kTemp, 0), token_src(kConst, 0),
        instruction(kEndrep, 0),
        instruction(kEndif, 0),
        instruction(kMov, 2), token_dst(kColorOut, 0), token_src(kTemp, 0),
        0xffff};
    GlslShaderVariant variant;
    variant.dynamic_int = variant.dynamic_bool = true;
    GlslShaderSource vertex, pixel;
    std::string error;
    if (!translate_glsl_430(vs.data(), vs.size(), false, variant, &vertex, &error) ||
        !translate_glsl_430(ps.data(), ps.size(), true, variant, &pixel, &error))
        return {0, false, error};
    return cache.get_or_create(vertex.source, pixel.source);
}

// Execute the actual translated D3D9 SM2/SM3 fixture, rather than only
// compiling it. The VSP scale, pixel constant bank and viewport uniform
// must all be installed correctly for a covered pixel to appear.
bool exercise_uniforms(uint32_t sm2, uint32_t sm3, uint32_t mrt, uint32_t dynamic,
                       std::string &error) {
    using namespace d3d9_gl;
    constexpr uint32_t gl_color_attachment0 = 0x8ce0;
    UniformApi api{};
    RenderTargetApi rt_api{};
    if (!load_uniform_api(resolve_program_proc, nullptr, api, error) ||
        !load_render_target_api(resolve_program_proc, nullptr, rt_api, error))
        return false;
    using GenVao = void(WINAPI *)(int32_t, uint32_t *);
    using BindVao = void(WINAPI *)(uint32_t);
    using DeleteVao = void(WINAPI *)(int32_t, const uint32_t *);
    using EnableAttrib = void(WINAPI *)(uint32_t);
    using AttribPointer =
        void(WINAPI *)(uint32_t, int32_t, uint32_t, uint8_t, int32_t, const void *);
    using UseProgram = void(WINAPI *)(uint32_t);
    const auto gen_vao = reinterpret_cast<GenVao>(load_gl("glGenVertexArrays"));
    const auto bind_vao = reinterpret_cast<BindVao>(load_gl("glBindVertexArray"));
    const auto delete_vao = reinterpret_cast<DeleteVao>(load_gl("glDeleteVertexArrays"));
    const auto enable_attrib = reinterpret_cast<EnableAttrib>(load_gl("glEnableVertexAttribArray"));
    const auto attrib = reinterpret_cast<AttribPointer>(load_gl("glVertexAttribPointer"));
    const auto use = reinterpret_cast<UseProgram>(load_gl("glUseProgram"));
    if (!gen_vao || !bind_vao || !delete_vao || !enable_attrib || !attrib || !use) {
        error = "missing geometry entry point";
        return false;
    }
    RenderTarget target(rt_api);
    UniformBuffers uniforms(api);
    if (target.create(16, 16, 21, 0) != RenderTargetStatus::ok ||
        target.bind() != RenderTargetStatus::ok ||
        target.set_viewport(0, 0, 16, 16, 0, 1) != RenderTargetStatus::ok ||
        uniforms.initialize().status != UniformStatus::ok) {
        error = "target or uniform initialization failed";
        return false;
    }
    uint32_t vao = 0, vb = 0;
    gen_vao(1, &vao);
    api.gen_buffers(1, &vb);
    bind_vao(vao);
    api.bind_buffer(0x8892, vb);
    const float vertices[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    api.buffer_data(0x8892, sizeof(vertices), vertices, 0x88e4);
    enable_attrib(0);
    attrib(0, 4, GL_FLOAT, 0, 16, nullptr);
    UniformSnapshot snapshot;
    snapshot.viewport_width = snapshot.viewport_height = snapshot.target_height = 16;
    for (size_t i = 4; i < snapshot.vs_params.size(); ++i)
        snapshot.vs_params[i] = 1.f;
    const auto draw = [&](uint32_t program, bool green) {
        if (target.clear_d3d9(1, 0xff000000, 1, 0, {0, 0, 16, 16}, nullptr, 0) !=
            RenderTargetStatus::ok) {
            std::fprintf(stderr, "uniform draw clear failed\n");
            return false;
        }
        snapshot.ps_float[0] = green ? 0.f : 1.f;
        snapshot.ps_float[1] = green ? 1.f : 0.f;
        snapshot.ps_float[2] = 0.f;
        snapshot.ps_float[3] = 1.f;
        const auto bound = uniforms.bind(program, snapshot, true, false);
        if (bound.status != UniformStatus::ok) {
            std::fprintf(stderr, "uniform draw bind failed status=%d gl=%u\n",
                         static_cast<int>(bound.status), bound.gl_error);
            return false;
        }
        use(program);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        unsigned char pixel[4]{};
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        const auto error = glGetError();
        const bool passed = error == GL_NO_ERROR && pixel[0] == (green ? 0 : 255) &&
                            pixel[1] == (green ? 255 : 0) && pixel[2] == 0 && pixel[3] == 255;
        if (!passed)
            std::fprintf(
                stderr,
                "uniform draw readback mismatch program=%u green=%d rgba=%u,%u,%u,%u gl=%u\n",
                program, green, pixel[0], pixel[1], pixel[2], pixel[3], error);
        return passed;
    };
    bool ok = vao && vb && glGetError() == GL_NO_ERROR && draw(sm2, false) && draw(sm3, true) &&
              draw(sm2, true);
    snapshot.vs_float[3] = 1.f;
    snapshot.vs_float[4] = 0.25f;
    snapshot.ps_float[0] = 0.f;
    snapshot.ps_float[1] = 0.25f;
    snapshot.ps_float[2] = snapshot.ps_float[3] = 0.f;
    const auto draw_dynamic = [&](uint32_t vi, uint32_t pi, bool vb_enabled, bool pb_enabled,
                                  int red, int green) {
        snapshot.vs_int[3 * 4] = vi;
        snapshot.ps_int[3 * 4] = pi;
        snapshot.vs_bool[5] = vb_enabled;
        snapshot.ps_bool[5] = pb_enabled;
        if (target.clear_d3d9(1, 0xff000000, 1, 0, {0, 0, 16, 16}, nullptr, 0) !=
                RenderTargetStatus::ok ||
            uniforms.bind(dynamic, snapshot, true, false, true).status != UniformStatus::ok)
            return false;
        use(dynamic);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        unsigned char pixel[4]{};
        glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        const auto gl_error = glGetError();
        const bool passed = gl_error == GL_NO_ERROR && int(pixel[0]) >= red - 1 &&
                            int(pixel[0]) <= red + 1 && int(pixel[1]) >= green - 1 &&
                            int(pixel[1]) <= green + 1 && pixel[2] == 0 && pixel[3] == 255;
        if (!passed)
            std::fprintf(stderr,
                         "dynamic constants readback: VS i3=%u b5=%d PS i3=%u b5=%d "
                         "rgba=%u,%u,%u,%u expected=%d,%d,0,255 gl=%u\n",
                         vi, vb_enabled, pi, pb_enabled, pixel[0], pixel[1], pixel[2], pixel[3],
                         red, green, gl_error);
        return passed;
    };
    if (ok && !(draw_dynamic(2, 3, true, true, 128, 191) &&
                draw_dynamic(2, 3, false, true, 0, 191) &&
                draw_dynamic(1, 3, true, false, 64, 0) &&
                draw_dynamic(3, 1, true, true, 191, 64))) {
        error = "translated dynamic integer/boolean uniform draw/readback mismatch";
        ok = false;
    }
    std::array<uint32_t, 3> additional_colors{};
    if (ok) {
        constexpr uint32_t gl_texture_2d = 0x0de1;
        constexpr uint32_t gl_rgba8 = 0x8058;
        rt_api.gen_textures(static_cast<int32_t>(additional_colors.size()),
                            additional_colors.data());
        for (size_t i = 0; i < additional_colors.size() && ok; ++i) {
            rt_api.bind_texture(gl_texture_2d, additional_colors[i]);
            rt_api.tex_image_2d(gl_texture_2d, 0, gl_rgba8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                                nullptr);
            ok = additional_colors[i] &&
                 target.attach_color(static_cast<uint32_t>(i + 1), additional_colors[i], 16, 16,
                                     22) == RenderTargetStatus::ok;
        }
        ok = ok && target.bind() == RenderTargetStatus::ok;
    }
    if (ok) {
        if (target.clear_d3d9(1, 0xff000000, 1, 0, {0, 0, 16, 16}, nullptr, 0) !=
            RenderTargetStatus::ok) {
            error = "MRT draw clear failed";
            ok = false;
        } else {
            snapshot.ps_float[0] = 1.f;
            snapshot.ps_float[1] = 0.f;
            snapshot.ps_float[2] = 0.f;
            snapshot.ps_float[3] = 1.f;
            snapshot.ps_float[4] = 0.f;
            snapshot.ps_float[5] = 1.f;
            snapshot.ps_float[6] = 0.f;
            snapshot.ps_float[7] = 1.f;
            snapshot.ps_float[8] = 0.f;
            snapshot.ps_float[9] = 0.f;
            snapshot.ps_float[10] = 1.f;
            snapshot.ps_float[11] = 1.f;
            snapshot.ps_float[12] = 1.f;
            snapshot.ps_float[13] = 1.f;
            snapshot.ps_float[14] = 0.f;
            snapshot.ps_float[15] = 1.f;
            const auto bound = uniforms.bind(mrt, snapshot, true, false);
            if (bound.status != UniformStatus::ok) {
                error = "MRT uniform bind failed";
                ok = false;
            } else {
                use(mrt);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                const std::array<std::array<unsigned char, 4>, 4> expected = {
                    {{{255, 0, 0, 255}},
                     {{0, 255, 0, 255}},
                     {{0, 0, 255, 255}},
                     {{255, 255, 0, 255}}}};
                std::array<std::array<unsigned char, 4>, 4> pixels{};
                for (uint32_t index = 0; index < pixels.size(); ++index) {
                    rt_api.read_buffer(gl_color_attachment0 + index);
                    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels[index].data());
                }
                const auto gl_error = glGetError();
                ok = gl_error == GL_NO_ERROR && pixels == expected;
                if (!ok) {
                    for (size_t index = 0; index < pixels.size(); ++index)
                        if (pixels[index] != expected[index])
                            std::fprintf(stderr, "MRT oC%zu readback mismatch rgba=%u,%u,%u,%u\n",
                                         index, pixels[index][0], pixels[index][1],
                                         pixels[index][2], pixels[index][3]);
                    if (gl_error != GL_NO_ERROR)
                        std::fprintf(stderr, "MRT shader readback GL error=%u\n", gl_error);
                    error = "translated shader MRT draw/readback mismatch";
                }
            }
        }
    }
    rt_api.read_buffer(0x8ce0);
    for (uint32_t index = 3; index > 0; --index) {
        if (target.color_texture(index) &&
            target.attach_color(index, 0, 16, 16, 22) != RenderTargetStatus::ok) {
            error = "MRT attachment cleanup failed";
            ok = false;
        }
    }
    rt_api.delete_textures(static_cast<int32_t>(additional_colors.size()),
                           additional_colors.data());
    use(0);
    if (vao)
        delete_vao(1, &vao);
    if (vb)
        api.delete_buffers(1, &vb);
    const auto stopped = uniforms.shutdown();
    ok = ok && stopped.status == UniformStatus::ok && glGetError() == GL_NO_ERROR;
    if (!ok && error.empty())
        error = "translated shader uniform draw/readback mismatch";
    return ok;
}

} // namespace

int main() {
    const HINSTANCE instance = GetModuleHandleA(nullptr);
    WNDCLASSA window_class{};
    window_class.style = CS_OWNDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.lpszClassName = "D3D9GlProgramCacheTest";
    if (!RegisterClassA(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return 1;

    HWND window = CreateWindowA(window_class.lpszClassName, "", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                                nullptr, nullptr, instance, nullptr);
    if (!window)
        return 2;
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR descriptor{};
    descriptor.nSize = sizeof(descriptor);
    descriptor.nVersion = 1;
    descriptor.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    descriptor.iPixelType = PFD_TYPE_RGBA;
    descriptor.cColorBits = 32;
    descriptor.cDepthBits = 24;
    descriptor.cStencilBits = 8;
    descriptor.iLayerType = PFD_MAIN_PLANE;
    const int format = ChoosePixelFormat(dc, &descriptor);
    if (!format || !SetPixelFormat(dc, format, &descriptor))
        return 3;

    HGLRC bootstrap = wglCreateContext(dc);
    if (!bootstrap || !wglMakeCurrent(dc, bootstrap))
        return 4;
    const auto create_context =
        reinterpret_cast<CreateContextAttribs>(load_gl("wglCreateContextAttribsARB"));
    if (!create_context)
        return 77;
    constexpr int context_attributes[] = {0x2091, 4, 0x2092, 3, 0x9126, 0x00000001, 0};
    HGLRC context = create_context(dc, nullptr, context_attributes);
    if (!context || !wglMakeCurrent(dc, context))
        return 77;
    wglDeleteContext(bootstrap);

    d3d9_gl::ProgramApi api{};
    std::string load_error;
    if (!d3d9_gl::load_program_api(resolve_program_proc, nullptr, api, load_error)) {
        std::fprintf(stderr, "OpenGL program API load failed: %s\n", load_error.c_str());
        return 77;
    }

    constexpr char vertex[] =
        "#version 430 core\nvoid main(){gl_Position=vec4(0.0,0.0,0.0,1.0);}\n";
    constexpr char fragment_red[] =
        "#version 430 core\nout vec4 color; void main(){color=vec4(1.0,0.0,0.0,1.0);}\n";
    constexpr char fragment_green[] =
        "#version 430 core\nout vec4 color; void main(){color=vec4(0.0,1.0,0.0,1.0);}\n";
    constexpr char fragment_srgb[] = R"glsl(#version 430 core
out vec4 color;
vec3 d9_linear_to_srgb(vec3 linear_rgb) {
    vec3 c = clamp(linear_rgb, vec3(0.0), vec3(1.0));
    vec3 low = 12.92 * c;
    vec3 high = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return vec3(
        c.r <= 0.0031308 ? low.r : high.r,
        c.g <= 0.0031308 ? low.g : high.g,
        c.b <= 0.0031308 ? low.b : high.b);
}
void main() { color = vec4(d9_linear_to_srgb(vec3(0.25)), 1.0); }
)glsl";

    int result = 0;
    if (!compile_generated_shader_pairs(api, load_error)) {
        std::fprintf(stderr, "generated D3D9 GLSL failed WGL compile/link: %s\n",
                     load_error.c_str());
        result = 12;
    }
    {
        d3d9_gl::ProgramCache cache(api, 4);
        const std::string translated_vertex_sm2 = read_source("d3d9_vs2_passthrough.glsl");
        const std::string translated_vertex_sm3 = read_source("d3d9_vs3_passthrough.glsl");
        const std::string translated_pixel_sm2 = read_source("d3d9_ps2_mov_constant.glsl");
        const std::string translated_pixel_sm3 = read_source("d3d9_ps3_mov_constant.glsl");
        const std::string translated_pixel_mrt = read_source("d3d9_ps3_mrt_outputs.glsl");
        if (translated_vertex_sm2.empty() || translated_vertex_sm3.empty() ||
            translated_pixel_sm2.empty() || translated_pixel_sm3.empty() ||
            translated_pixel_mrt.empty()) {
            std::fprintf(stderr, "D3D9 GLSL translation fixtures could not be read\n");
            result = 6;
        } else {
            const auto translated_sm2 =
                cache.get_or_create(translated_vertex_sm2, translated_pixel_sm2);
            const auto translated_sm3 =
                cache.get_or_create(translated_vertex_sm3, translated_pixel_sm3);
            const auto translated_mrt =
                cache.get_or_create(translated_vertex_sm3, translated_pixel_mrt);
            const auto translated_dynamic = compile_dynamic_constants_pair(cache);
            if (!translated_sm2 || !translated_sm3 || !translated_mrt) {
                const auto &error = !translated_sm2   ? translated_sm2.error
                                    : !translated_sm3 ? translated_sm3.error
                                                      : translated_mrt.error;
                std::fprintf(stderr, "D3D9 SM2/SM3-translated GLSL failed to compile: %s\n",
                             error.c_str());
                result = 6;
            } else if (!translated_dynamic) {
                std::fprintf(stderr, "dynamic constants GLSL failed to link: %s\n",
                             translated_dynamic.error.c_str());
                result = 13;
            } else if (!exercise_uniforms(translated_sm2.program, translated_sm3.program,
                                          translated_mrt.program, translated_dynamic.program,
                                          load_error)) {
                std::fprintf(stderr, "OpenGL uniform fixture: %s\n", load_error.c_str());
                result = 10;
            }
        }
        cache.clear();

        const auto first = cache.get_or_create(vertex, fragment_red);
        const auto hit = cache.get_or_create(vertex, fragment_red);
        const auto second = cache.get_or_create(vertex, fragment_green);
        if (!first || first.cache_hit || !hit || !hit.cache_hit || first.program != hit.program ||
            !second || second.cache_hit || cache.size() != 2) {
            std::fprintf(stderr, "OpenGL program cache failed: %s\n", first.error.c_str());
            result = 5;
        }
        const auto srgb = cache.get_or_create(vertex, fragment_srgb);
        if (!srgb) {
            std::fprintf(stderr, "GLSL 4.30 sRGB wrapper failed to compile: %s\n",
                         srgb.error.c_str());
            result = 11;
        }
        cache.clear();
    }

    if (!wglMakeCurrent(nullptr, nullptr))
        return 8;
    {
        d3d9_gl::ShaderDiagnostics diagnostics;
        std::string error;
        constexpr std::string_view valid_shader =
            "#version 430 core\nvoid main(){gl_Position=vec4(0.0);}\n";
        constexpr std::string_view invalid_shader = "#version 430 core\nvoid main(){broken}\n";
        if (!diagnostics.compile(false, valid_shader, error)) {
            std::fprintf(stderr, "OpenGL shader validation rejected valid GLSL: %s\n",
                         error.c_str());
            result = 7;
        } else if (diagnostics.compile(false, invalid_shader, error) || error.empty()) {
            std::fprintf(stderr, "OpenGL shader validation accepted invalid GLSL\n");
            result = 7;
        }
        constexpr std::string_view valid_fragment =
            "#version 430 core\nout vec4 color; void main(){color=vec4(1.0);}\n";
        const auto first = diagnostics.link(valid_shader, valid_fragment);
        const auto hit = diagnostics.link(valid_shader, valid_fragment);
        if (!first || first.cache_hit || !hit || !hit.cache_hit || first.program != hit.program) {
            std::fprintf(stderr, "OpenGL diagnostic program cache failed: %s\n",
                         first.error.c_str());
            result = 8;
        }
        const auto invalid_pair = diagnostics.link(valid_shader, invalid_shader);
        if (invalid_pair || invalid_pair.error.empty()) {
            std::fprintf(stderr, "OpenGL diagnostic program cache accepted invalid GLSL\n");
            result = 8;
        }
        constexpr std::string_view pair_vertex =
            "#version 430 core\nout vec3 tint; void main(){tint=vec3(1); gl_Position=vec4(0);}\n";
        constexpr std::string_view pair_fragment =
            "#version 430 core\nin vec3 tint; out vec4 color; void main(){color=vec4(tint,1);}\n";
        constexpr std::string_view mismatched_fragment =
            "#version 430 core\nin vec4 tint; out vec4 color; void main(){color=tint;}\n";
        if (!diagnostics.compile(true, mismatched_fragment, error)) {
            std::fprintf(stderr, "mismatched fragment did not compile individually: %s\n",
                         error.c_str());
            result = 9;
        }
        const auto good = diagnostics.link(pair_vertex, pair_fragment);
        const auto bad = diagnostics.link(pair_vertex, mismatched_fragment);
        const auto again = diagnostics.link(pair_vertex, pair_fragment);
        if (!good || bad || bad.error.empty() || !again || !again.cache_hit ||
            wglGetCurrentContext()) {
            std::fprintf(stderr, "OpenGL pair interface validation regression failed\n");
            result = 9;
        }
        if (!wglMakeCurrent(dc, context))
            return 8;
        const auto foreign = diagnostics.link(pair_vertex, pair_fragment);
        if (foreign || foreign.error.empty() || wglGetCurrentContext() != context) {
            std::fprintf(stderr, "OpenGL diagnostic disturbed the caller context\n");
            result = 9;
        }
        // Destruction must also preserve the foreign context.
    }
    if (wglGetCurrentContext() != context)
        return 9;

    if (!wglMakeCurrent(dc, context))
        return 8;
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    UnregisterClassA(window_class.lpszClassName, instance);
    return result;
}
