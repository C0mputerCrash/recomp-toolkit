#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

#include "../draw_submission.h"
#include "../dxt_decode.h"
#include "../mip_chain.h"
#include "../render_state.h"
#include "../sampler_state.h"
#include "../live_sampler_bindings.h"
#include "../query_device.h"
#include "../shader_vertex_plan.h"
#include "../arena_draw.h"
#include "../geometry_device.h"
#include "../texture_resource.h"
#include "../texture_store.h"
#include "../texture_upload.h"
#include "../vertex_draw_plan.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <vector>

using GLchar = char;
using GLsizeiptr = std::ptrdiff_t;

#ifndef GL_VERTEX_SHADER
#define GL_VERTEX_SHADER 0x8b31
#define GL_FRAGMENT_SHADER 0x8b30
#define GL_COMPILE_STATUS 0x8b81
#define GL_LINK_STATUS 0x8b82
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_STATIC_DRAW 0x88e4
#define GL_TEXTURE0 0x84c0
#define GL_TEXTURE1 0x84c1
#define GL_TEXTURE_3D 0x806f
#define GL_TEXTURE_WRAP_R 0x8072
#define GL_TEXTURE_BASE_LEVEL 0x813c
#define GL_TEXTURE_MAX_LEVEL 0x813d
#define GL_TEXTURE_MIN_LOD 0x813a
#define GL_TEXTURE_MAX_LOD 0x813b
#define GL_TEXTURE_LOD_BIAS 0x8501
#define GL_TEXTURE_COMPARE_MODE 0x884c
#define GL_TEXTURE_MAX_ANISOTROPY 0x84fe
#define GL_MAX_TEXTURE_LOD_BIAS 0x84fd
#define GL_MAX_TEXTURE_IMAGE_UNITS 0x8872
#define GL_NUM_EXTENSIONS 0x821d
#define GL_MAJOR_VERSION 0x821b
#define GL_MINOR_VERSION 0x821c
#define GL_BGRA 0x80e1
#define GL_RGBA8 0x8058
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83f1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83f2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83f3
#define GL_TEXTURE_SWIZZLE_A 0x8e45
#define GL_CLAMP_TO_BORDER 0x812d
#define GL_PRIMITIVE_RESTART 0x8f9d
#define GL_FRAMEBUFFER 0x8d40
#define GL_RENDERBUFFER 0x8d41
#define GL_COLOR_ATTACHMENT0 0x8ce0
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821a
#define GL_DEPTH24_STENCIL8 0x88f0
#define GL_FRAMEBUFFER_COMPLETE 0x8cd5
#define GL_TEXTURE_SWIZZLE_A 0x8e45
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83f1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83f2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83f3
#define GL_S3TC_DXT1_EXT 0x83f0
#define GL_ONE 1
#define GL_ALPHA 0x1906
#endif

#define D9GL_PROC(name, result, arguments)                                                         \
    using name##Proc = result(APIENTRY *) arguments;                                               \
    static name##Proc p##name = nullptr

D9GL_PROC(GetString, const GLubyte *, (GLenum));
D9GL_PROC(GetStringi, const GLubyte *, (GLenum, GLuint));
D9GL_PROC(GetIntegerv, void, (GLenum, GLint *));
D9GL_PROC(GetFloatv, void, (GLenum, GLfloat *));
D9GL_PROC(GetError, GLenum, (void));
D9GL_PROC(GenTextures, void, (GLsizei, GLuint *));
D9GL_PROC(BindTexture, void, (GLenum, GLuint));
D9GL_PROC(TexImage2D, void,
          (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *));
D9GL_PROC(TexImage3D, void,
          (GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *));
D9GL_PROC(CompressedTexImage2D, void,
          (GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *));
D9GL_PROC(TexParameteri, void, (GLenum, GLenum, GLint));
D9GL_PROC(PixelStorei, void, (GLenum, GLint));
D9GL_PROC(GetTexParameteriv, void, (GLenum, GLenum, GLint *));
D9GL_PROC(GetTexImage, void, (GLenum, GLint, GLenum, GLenum, void *));
D9GL_PROC(DeleteTextures, void, (GLsizei, const GLuint *));
D9GL_PROC(Viewport, void, (GLint, GLint, GLsizei, GLsizei));
D9GL_PROC(ClearColor, void, (GLfloat, GLfloat, GLfloat, GLfloat));
D9GL_PROC(Clear, void, (GLbitfield));
D9GL_PROC(ReadPixels, void, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *));
D9GL_PROC(Enable, void, (GLenum));
D9GL_PROC(Disable, void, (GLenum));
D9GL_PROC(DepthFunc, void, (GLenum));
D9GL_PROC(DepthMask, void, (GLboolean));
D9GL_PROC(FrontFace, void, (GLenum));
D9GL_PROC(CullFace, void, (GLenum));
D9GL_PROC(Scissor, void, (GLint, GLint, GLsizei, GLsizei));
D9GL_PROC(ClearStencil, void, (GLint));
D9GL_PROC(CreateShader, GLuint, (GLenum));
D9GL_PROC(ShaderSource, void, (GLuint, GLsizei, const GLchar *const *, const GLint *));
D9GL_PROC(CompileShader, void, (GLuint));
D9GL_PROC(GetShaderiv, void, (GLuint, GLenum, GLint *));
D9GL_PROC(GetShaderInfoLog, void, (GLuint, GLsizei, GLsizei *, GLchar *));
D9GL_PROC(DeleteShader, void, (GLuint));
D9GL_PROC(CreateProgram, GLuint, (void));
D9GL_PROC(AttachShader, void, (GLuint, GLuint));
D9GL_PROC(LinkProgram, void, (GLuint));
D9GL_PROC(GetProgramiv, void, (GLuint, GLenum, GLint *));
D9GL_PROC(GetProgramInfoLog, void, (GLuint, GLsizei, GLsizei *, GLchar *));
D9GL_PROC(DeleteProgram, void, (GLuint));
D9GL_PROC(UseProgram, void, (GLuint));
D9GL_PROC(GetUniformLocation, GLint, (GLuint, const GLchar *));
D9GL_PROC(Uniform1i, void, (GLint, GLint));
D9GL_PROC(ActiveTexture, void, (GLenum));
D9GL_PROC(GenVertexArrays, void, (GLsizei, GLuint *));
D9GL_PROC(BindVertexArray, void, (GLuint));
D9GL_PROC(DeleteVertexArrays, void, (GLsizei, const GLuint *));
D9GL_PROC(GenBuffers, void, (GLsizei, GLuint *));
D9GL_PROC(BindBuffer, void, (GLenum, GLuint));
D9GL_PROC(BufferData, void, (GLenum, GLsizeiptr, const void *, GLenum));
D9GL_PROC(BufferSubData, void, (GLenum, GLsizeiptr, GLsizeiptr, const void *));
D9GL_PROC(GetBufferSubData, void, (GLenum, GLsizeiptr, GLsizeiptr, void *));
D9GL_PROC(DeleteBuffers, void, (GLsizei, const GLuint *));
D9GL_PROC(FenceSync, void *, (GLenum, GLbitfield));
D9GL_PROC(ClientWaitSync, GLenum, (void *, GLbitfield, uint64_t));
D9GL_PROC(DeleteSync, void, (void *));
D9GL_PROC(EnableVertexAttribArray, void, (GLuint));
D9GL_PROC(DisableVertexAttribArray, void, (GLuint));
D9GL_PROC(VertexAttribPointer, void, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *));
D9GL_PROC(VertexAttribDivisor, void, (GLuint, GLuint));
D9GL_PROC(DrawElementsInstanced, void, (GLenum, GLsizei, GLenum, const void *, GLsizei));
D9GL_PROC(DrawElementsInstancedBaseVertex, void,
          (GLenum, GLsizei, GLenum, const void *, GLsizei, GLint));
D9GL_PROC(DrawElementsBaseVertex, void, (GLenum, GLsizei, GLenum, const void *, GLint));
D9GL_PROC(DrawArrays, void, (GLenum, GLint, GLsizei));
D9GL_PROC(GenSamplers, void, (GLsizei, GLuint *));
D9GL_PROC(DeleteSamplers, void, (GLsizei, const GLuint *));
D9GL_PROC(BindSampler, void, (GLuint, GLuint));
D9GL_PROC(SamplerParameteri, void, (GLuint, GLenum, GLint));
D9GL_PROC(SamplerParameterf, void, (GLuint, GLenum, GLfloat));
D9GL_PROC(SamplerParameterfv, void, (GLuint, GLenum, const GLfloat *));
D9GL_PROC(BlendFuncSeparate, void, (GLenum, GLenum, GLenum, GLenum));
D9GL_PROC(BlendEquationSeparate, void, (GLenum, GLenum));
D9GL_PROC(BlendColor, void, (GLfloat, GLfloat, GLfloat, GLfloat));
D9GL_PROC(StencilFuncSeparate, void, (GLenum, GLenum, GLint, GLuint));
D9GL_PROC(StencilOpSeparate, void, (GLenum, GLenum, GLenum, GLenum));
D9GL_PROC(StencilMaskSeparate, void, (GLenum, GLuint));
D9GL_PROC(ColorMaski, void, (GLuint, GLboolean, GLboolean, GLboolean, GLboolean));
D9GL_PROC(GenFramebuffers, void, (GLsizei, GLuint *));
D9GL_PROC(BindFramebuffer, void, (GLenum, GLuint));
D9GL_PROC(FramebufferTexture2D, void, (GLenum, GLenum, GLenum, GLuint, GLint));
D9GL_PROC(CheckFramebufferStatus, GLenum, (GLenum));
D9GL_PROC(DeleteFramebuffers, void, (GLsizei, const GLuint *));
D9GL_PROC(GenRenderbuffers, void, (GLsizei, GLuint *));
D9GL_PROC(BindRenderbuffer, void, (GLenum, GLuint));
D9GL_PROC(RenderbufferStorage, void, (GLenum, GLenum, GLsizei, GLsizei));
D9GL_PROC(FramebufferRenderbuffer, void, (GLenum, GLenum, GLenum, GLuint));
D9GL_PROC(DeleteRenderbuffers, void, (GLsizei, const GLuint *));

#undef D9GL_PROC

#define LOG(...) std::fprintf(stderr, __VA_ARGS__)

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

template <typename T> bool load(T &function, const char *name) {
    function = reinterpret_cast<T>(load_gl(name));
    return function != nullptr;
}

#define D9GL_LOAD(name)                                                                            \
    if (!load(p##name, "gl" #name)) {                                                              \
        std::fprintf(stderr, "missing OpenGL entry point gl%s\n", #name);                          \
        return false;                                                                              \
    }

bool load_functions() {
    D9GL_LOAD(GetString)
    D9GL_LOAD(GetStringi)
    D9GL_LOAD(GetIntegerv)
    D9GL_LOAD(GetFloatv)
    D9GL_LOAD(GetError)
    D9GL_LOAD(GenTextures)
    D9GL_LOAD(BindTexture)
    D9GL_LOAD(TexImage2D)
    D9GL_LOAD(TexImage3D)
    D9GL_LOAD(CompressedTexImage2D)
    D9GL_LOAD(TexParameteri)
    D9GL_LOAD(PixelStorei)
    D9GL_LOAD(GetTexParameteriv)
    D9GL_LOAD(GetTexImage)
    D9GL_LOAD(DeleteTextures)
    D9GL_LOAD(Viewport)
    D9GL_LOAD(ClearColor)
    D9GL_LOAD(Clear)
    D9GL_LOAD(ReadPixels)
    D9GL_LOAD(Enable)
    D9GL_LOAD(Disable)
    D9GL_LOAD(DepthFunc)
    D9GL_LOAD(DepthMask)
    D9GL_LOAD(FrontFace)
    D9GL_LOAD(CullFace)
    D9GL_LOAD(Scissor)
    D9GL_LOAD(ClearStencil)
    D9GL_LOAD(CreateShader)
    D9GL_LOAD(ShaderSource)
    D9GL_LOAD(CompileShader)
    D9GL_LOAD(GetShaderiv)
    D9GL_LOAD(GetShaderInfoLog)
    D9GL_LOAD(DeleteShader)
    D9GL_LOAD(CreateProgram)
    D9GL_LOAD(AttachShader)
    D9GL_LOAD(LinkProgram)
    D9GL_LOAD(GetProgramiv)
    D9GL_LOAD(GetProgramInfoLog)
    D9GL_LOAD(DeleteProgram)
    D9GL_LOAD(UseProgram)
    D9GL_LOAD(GetUniformLocation)
    D9GL_LOAD(Uniform1i)
    D9GL_LOAD(ActiveTexture)
    D9GL_LOAD(GenVertexArrays)
    D9GL_LOAD(BindVertexArray)
    D9GL_LOAD(DeleteVertexArrays)
    D9GL_LOAD(GenBuffers)
    D9GL_LOAD(BindBuffer)
    D9GL_LOAD(BufferData)
    D9GL_LOAD(BufferSubData)
    D9GL_LOAD(GetBufferSubData)
    D9GL_LOAD(DeleteBuffers)
    D9GL_LOAD(FenceSync)
    D9GL_LOAD(ClientWaitSync)
    D9GL_LOAD(DeleteSync)
    D9GL_LOAD(EnableVertexAttribArray)
    D9GL_LOAD(DisableVertexAttribArray)
    D9GL_LOAD(VertexAttribPointer)
    D9GL_LOAD(VertexAttribDivisor)
    D9GL_LOAD(DrawElementsInstanced)
    D9GL_LOAD(DrawElementsInstancedBaseVertex)
    D9GL_LOAD(DrawElementsBaseVertex)
    D9GL_LOAD(DrawArrays)
    D9GL_LOAD(GenSamplers)
    D9GL_LOAD(DeleteSamplers)
    D9GL_LOAD(BindSampler)
    D9GL_LOAD(SamplerParameteri)
    D9GL_LOAD(SamplerParameterf)
    D9GL_LOAD(SamplerParameterfv)
    D9GL_LOAD(BlendFuncSeparate)
    D9GL_LOAD(BlendEquationSeparate)
    D9GL_LOAD(BlendColor)
    D9GL_LOAD(StencilFuncSeparate)
    D9GL_LOAD(StencilOpSeparate)
    D9GL_LOAD(StencilMaskSeparate)
    D9GL_LOAD(ColorMaski)
    D9GL_LOAD(GenFramebuffers)
    D9GL_LOAD(BindFramebuffer)
    D9GL_LOAD(FramebufferTexture2D)
    D9GL_LOAD(CheckFramebufferStatus)
    D9GL_LOAD(DeleteFramebuffers)
    D9GL_LOAD(GenRenderbuffers)
    D9GL_LOAD(BindRenderbuffer)
    D9GL_LOAD(RenderbufferStorage)
    D9GL_LOAD(FramebufferRenderbuffer)
    D9GL_LOAD(DeleteRenderbuffers)
    return true;
}

#undef D9GL_LOAD

struct StateGl {
    void Enable(GLenum value) {
        pEnable(value);
    }
    void Disable(GLenum value) {
        pDisable(value);
    }
    void DepthMask(bool value) {
        pDepthMask(value ? GL_TRUE : GL_FALSE);
    }
    void DepthFunc(GLenum value) {
        pDepthFunc(value);
    }
    void BlendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d) {
        pBlendFuncSeparate(a, b, c, d);
    }
    void BlendEquationSeparate(GLenum a, GLenum b) {
        pBlendEquationSeparate(a, b);
    }
    void BlendColor(float a, float b, float c, float d) {
        pBlendColor(a, b, c, d);
    }
    void FrontFace(GLenum value) {
        pFrontFace(value);
    }
    void CullFace(GLenum value) {
        pCullFace(value);
    }
    void StencilFuncSeparate(GLenum a, GLenum b, GLint c, GLuint d) {
        pStencilFuncSeparate(a, b, c, d);
    }
    void StencilOpSeparate(GLenum a, GLenum b, GLenum c, GLenum d) {
        pStencilOpSeparate(a, b, c, d);
    }
    void StencilMaskSeparate(GLenum a, GLuint b) {
        pStencilMaskSeparate(a, b);
    }
    void Scissor(GLint a, GLint b, GLsizei c, GLsizei d) {
        pScissor(a, b, c, d);
    }
    void ColorMaski(GLuint a, bool b, bool c, bool d, bool e) {
        pColorMaski(a, b ? GL_TRUE : GL_FALSE, c ? GL_TRUE : GL_FALSE, d ? GL_TRUE : GL_FALSE,
                    e ? GL_TRUE : GL_FALSE);
    }
};

struct FixtureDrawGl {
    void BindVertexArray(GLuint value) {
        pBindVertexArray(value);
    }
    void BindBuffer(GLenum target, GLuint value) {
        pBindBuffer(target, value);
    }
    void EnableVertexAttribArray(GLuint location) {
        pEnableVertexAttribArray(location);
    }
    void DisableVertexAttribArray(GLuint location) {
        pDisableVertexAttribArray(location);
    }
    void VertexAttribPointer(GLuint location, GLint size, GLenum type, bool normalized,
                             GLsizei stride, const void *offset) {
        pVertexAttribPointer(location, size, type, normalized ? GL_TRUE : GL_FALSE, stride, offset);
    }
    void VertexAttribDivisor(GLuint location, GLuint divisor) {
        pVertexAttribDivisor(location, divisor);
    }
    void DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *offset,
                                GLint base_vertex) {
        pDrawElementsBaseVertex(mode, count, type, offset, base_vertex);
    }
    void DrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type,
                                         const void *offset, GLsizei instances, GLint base_vertex) {
        pDrawElementsInstancedBaseVertex(mode, count, type, offset, instances, base_vertex);
    }
    void DrawArrays(GLenum mode, GLint first, GLsizei count) {
        pDrawArrays(mode, first, count);
    }
};

bool pixel_is(int x, int y, const uint8_t expected[4]) {
    uint8_t actual[4]{};
    pReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual);
    bool ok = true;
    for (unsigned i = 0; i < 4; ++i)
        ok &= std::abs(int(actual[i]) - int(expected[i])) <= 1;
    LOG("%s pixel %d,%d rgba=%u,%u,%u,%u expected=%u,%u,%u,%u\n", ok ? "PASS" : "FAIL", x, y,
        unsigned(actual[0]), unsigned(actual[1]), unsigned(actual[2]), unsigned(actual[3]),
        unsigned(expected[0]), unsigned(expected[1]), unsigned(expected[2]), unsigned(expected[3]));
    return ok;
}

GLuint compile_shader(GLenum type, const char *source);

bool exercise_live_vertex_plan() {
    using namespace d3d9_gl;
    constexpr char vertex_source[] = R"GLSL(#version 430 core
layout(location=0) in vec2 position;
layout(location=1) in vec2 instance_offset;
layout(location=2) in vec4 instance_color;
flat out vec4 tint;
void main() {
    tint = instance_color;
    float y = (gl_InstanceID & 1) == 0 ? -0.5 : 0.5;
    gl_Position = vec4(position + instance_offset + vec2(0.0, y), 0.0, 1.0);
}
)GLSL";
    constexpr char fragment_source[] = R"GLSL(#version 430 core
flat in vec4 tint;
out vec4 color;
void main() { color = tint; }
)GLSL";
    const GLuint vertex_shader = compile_shader(GL_VERTEX_SHADER, vertex_source);
    const GLuint fragment_shader = compile_shader(GL_FRAGMENT_SHADER, fragment_source);
    GLuint program = 0, vao = 0, buffers[3]{};
    bool ok = vertex_shader && fragment_shader;
    if (ok) {
        program = pCreateProgram();
        if (program) {
            pAttachShader(program, vertex_shader);
            pAttachShader(program, fragment_shader);
            pLinkProgram(program);
            GLint linked = 0;
            pGetProgramiv(program, GL_LINK_STATUS, &linked);
            ok = linked != 0;
        } else {
            ok = false;
        }
    }

    const float positions[] = {99.0f, 99.0f, -0.3f, -0.3f, 0.3f, -0.3f, -0.3f, 0.3f, 0.3f, 0.3f};
    const uint16_t indices[] = {99, 4, 5, 6, 7};
    struct Instance {
        float x, y;
        uint8_t bgra[4];
    };
    struct InstanceData {
        uint32_t prefix;
        Instance items[2];
    };
    static_assert(sizeof(Instance) == 12 && offsetof(InstanceData, items) == 4,
                  "vertex fixture stream layout");
    const InstanceData instances = {
        0, {{-0.5f, 0.0f, {16, 32, 64, 128}}, {0.5f, 0.0f, {192, 64, 16, 255}}}};
    const VertexElement elements[] = {
        {0, 0, 1, 0, 0, 0}, {1, 0, 1, 0, 5, 0}, {1, 8, 4, 0, 10, 0}, {0xff, 0, 17, 0, 0, 0}};
    std::array<Stream, 16> streams{};
    streams[0] = {sizeof positions, 8, 8, 0x40000004, true};
    streams[1] = {sizeof instances, 4, 12, 0x80000002, true};
    PrimitivePlan primitive;
    IndexRange range;
    VertexPlan vertices;
    ShaderVertexPlan shader_plan;
    QueryPollResult samples{};
    const ShaderVertexInput inputs[] = {{10, 0, 2}, {0, 0, 0}, {5, 0, 1}};
    ok = ok && primitive_plan(5, 2, primitive) &&
         indexed_range(reinterpret_cast<const uint8_t *>(indices), sizeof indices, 101, 1,
                       primitive.count, -4, 4, 4, range) &&
         vertex_plan(elements, sizeof(elements) / sizeof(*elements), streams, true, range.first,
                     range.last, vertices) &&
         bind_shader_inputs(vertices, inputs, sizeof(inputs) / sizeof(*inputs), shader_plan) ==
             ShaderVertexResult::ok &&
         shader_plan.vertices.instances == 4 && shader_plan.vertices.attributes[0].divisor == 2 &&
         shader_plan.vertices.attributes[2].divisor == 2;

    if (ok) {
        pGenVertexArrays(1, &vao);
        pGenBuffers(3, buffers);
        ok = vao && buffers[0] && buffers[1] && buffers[2];
    }
    if (ok) {
        pBindVertexArray(vao);
        pBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        pBufferData(GL_ARRAY_BUFFER, sizeof positions, positions, GL_STATIC_DRAW);
        pBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
        pBufferData(GL_ARRAY_BUFFER, sizeof instances, &instances, GL_STATIC_DRAW);
        pBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[2]);
        pBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof indices, indices, GL_STATIC_DRAW);
        pDisable(GL_DEPTH_TEST);
        pDisable(GL_BLEND);
        pDisable(GL_CULL_FACE);
        pDisable(GL_SCISSOR_TEST);
        pDisable(GL_PRIMITIVE_RESTART);
        pColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        pClearColor(0, 0, 0, 1);
        pClear(GL_COLOR_BUFFER_BIT);
        pUseProgram(program);
        DrawBuffers draw_buffers;
        draw_buffers.vertex_array = vao;
        draw_buffers.streams[0] = buffers[0];
        draw_buffers.streams[1] = buffers[1];
        draw_buffers.indices = buffers[2];
        DrawSubmissionState state;
        FixtureDrawGl gl;
        QueryApi query_api{};
        std::string query_error;
        if (ok &&
            !load_query_api(
                [](void *, const char *name) { return reinterpret_cast<void *>(load_gl(name)); },
                nullptr, query_api, query_error)) {
            LOG("FAIL GL query API load: %s\n", query_error.c_str());
            ok = false;
        }
        GlQueryDevice queries(
            query_api,
            [](void *context) { return wglGetCurrentContext() == static_cast<HGLRC>(context); },
            wglGetCurrentContext());
        QueryDeviceResult query_init{QueryDeviceStatus::missing_api};
        QueryDeviceResult occlusion{QueryDeviceStatus::missing_api};
        if (ok) {
            query_init = queries.initialize();
            if (query_init.status == QueryDeviceStatus::ok)
                occlusion = queries.create(d3d9_query_occlusion);
            ok = query_init.status == QueryDeviceStatus::ok &&
                 occlusion.status == QueryDeviceStatus::ok;
        }
        bool query_active = false;
        if (ok) {
            ok = queries.issue(occlusion.value, 2).status == QueryDeviceStatus::ok;
            query_active = ok;
        }
        if (ok)
            ok = submit_shader_draw(gl, primitive, &range, -4, 0, shader_plan, draw_buffers,
                                    state) == DrawSubmissionResult::submitted &&
                 pGetError() == GL_NO_ERROR;
        if (query_active) {
            const auto ended = queries.issue(occlusion.value, 1);
            query_active = false;
            ok = ok && ended.status == QueryDeviceStatus::ok;
        }
        constexpr uint8_t left[] = {64, 32, 16, 128};
        constexpr uint8_t right[] = {16, 64, 192, 255};
        if (ok) {
            ok = pixel_is(16, 8, left) && pixel_is(16, 24, left) && pixel_is(48, 8, right) &&
                 pixel_is(48, 24, right);
        }
        if (ok) {
            for (unsigned attempt = 0; attempt < 100; ++attempt) {
                samples = queries.get_data(occlusion.value, true);
                if (samples.status != QueryDeviceStatus::ok || samples.ready)
                    break;
                Sleep(1);
            }
            ok = samples.status == QueryDeviceStatus::ok && samples.ready && samples.value != 0;
        }
        if (ok) {
            const auto event = queries.create(d3d9_query_event);
            ok = event.status == QueryDeviceStatus::ok &&
                 queries.issue(event.value, 1).status == QueryDeviceStatus::ok;
            QueryPollResult completed{};
            for (unsigned attempt = 0; attempt < 100 && ok; ++attempt) {
                completed = queries.get_data(event.value, true);
                if (completed.status != QueryDeviceStatus::ok || completed.ready)
                    break;
                Sleep(1);
            }
            ok = ok && completed.status == QueryDeviceStatus::ok && completed.ready &&
                 completed.value == 1 &&
                 queries.destroy(event.value).status == QueryDeviceStatus::ok;
        }
        if (queries.shutdown().status != QueryDeviceStatus::ok)
            ok = false;
    }
    if (!ok)
        LOG("FAIL desktop GL vertex fixture (stream offsets, signed base vertex, BGRA or divisor "
            "2) or native D3D9 event/occlusion queries\n");
    else {
        LOG("PASS desktop GL occlusion query samples=%u and event fence\n", samples.value);
        LOG("PASS desktop GL vertex fixture (stream offsets, signed base vertex, BGRA and divisor "
            "2)\n");
    }

    pUseProgram(0);
    if (vao) {
        pBindVertexArray(0);
        pDeleteVertexArrays(1, &vao);
    }
    pDeleteBuffers(3, buffers);
    if (program)
        pDeleteProgram(program);
    if (vertex_shader)
        pDeleteShader(vertex_shader);
    if (fragment_shader)
        pDeleteShader(fragment_shader);
    return ok;
}

GLuint compile_shader(GLenum type, const char *source) {
    const GLuint shader = pCreateShader(type);
    if (!shader)
        return 0;
    pShaderSource(shader, 1, &source, nullptr);
    pCompileShader(shader);
    GLint compiled = 0;
    pGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char message[2048]{};
        pGetShaderInfoLog(shader, sizeof(message), nullptr, message);
        LOG("FAIL GL shader 0x%x: %s\n", unsigned(type), message);
        pDeleteShader(shader);
        return 0;
    }
    return shader;
}

bool SDL_GL_ExtensionSupported(const char *extension) {
    GLint count = 0;
    pGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const auto *name = reinterpret_cast<const char *>(pGetStringi(GL_EXTENSIONS, GLuint(i)));
        if (name && std::strcmp(name, extension) == 0)
            return true;
    }
    return false;
}

bool level_pixels(const char *name, GLint level, uint32_t width, uint32_t height,
                  const std::array<uint8_t, 4> &expected) {
    std::vector<uint8_t> pixels(size_t(width) * height * 4);
    pGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    for (size_t i = 0; i < pixels.size(); i += 4) {
        for (size_t channel = 0; channel < 4; ++channel) {
            if (pixels[i + channel] != expected[channel]) {
                std::fprintf(stderr, "FAIL %s mip=%d pixel=%zu channel=%zu got=%u expected=%u\n",
                             name, level, i / 4, channel, unsigned(pixels[i + channel]),
                             unsigned(expected[channel]));
                return false;
            }
        }
    }
    return pGetError() == GL_NO_ERROR;
}

void make_solid_dxt(uint32_t format, uint16_t color, uint8_t alpha, uint8_t *block) {
    const size_t color_offset = format == 0x31545844 ? 0 : 8;
    if (format == 0x33545844) {
        const uint8_t nibble = uint8_t(alpha / 17);
        std::memset(block, uint8_t(nibble | (nibble << 4)), 8);
    } else if (format == 0x35545844) {
        block[0] = alpha;
        block[1] = 0;
        std::memset(block + 2, 0, 6);
    }
    block[color_offset] = uint8_t(color);
    block[color_offset + 1] = uint8_t(color >> 8);
    block[color_offset + 2] = 0;
    block[color_offset + 3] = 0;
    std::memset(block + color_offset + 4, 0, 4);
}

bool exercise_texture_formats() {
    using namespace d3d9_gl;
    constexpr char vertex_source[] = R"GLSL(#version 430 core
void main() {
    vec2 positions[3] = vec2[3](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
    gl_Position = vec4(positions[gl_VertexID], 0.0, 1.0);
}
)GLSL";
    constexpr char fragment_source[] = R"GLSL(#version 430 core
uniform sampler2D source_texture;
uniform int mip_level;
out vec4 color;
void main() {
    color = texelFetch(source_texture, ivec2(0), mip_level);
}
)GLSL";
    const GLuint vertex_shader = compile_shader(GL_VERTEX_SHADER, vertex_source);
    const GLuint fragment_shader = compile_shader(GL_FRAGMENT_SHADER, fragment_source);
    if (!vertex_shader || !fragment_shader)
        return false;
    const GLuint program = pCreateProgram();
    if (!program)
        return false;
    pAttachShader(program, vertex_shader);
    pAttachShader(program, fragment_shader);
    pLinkProgram(program);
    GLint linked = 0;
    pGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[2048]{};
        pGetProgramInfoLog(program, sizeof(message), nullptr, message);
        std::fprintf(stderr, "FAIL texture readback shader link: %s\n", message);
        return false;
    }
    pUseProgram(program);
    const GLint sampler_location = pGetUniformLocation(program, "source_texture");
    const GLint mip_location = pGetUniformLocation(program, "mip_level");
    if (sampler_location < 0 || mip_location < 0)
        return false;
    pUniform1i(sampler_location, 0);
    GLuint vao = 0;
    pGenVertexArrays(1, &vao);
    if (!vao)
        return false;
    pBindVertexArray(vao);
    const auto sample_mip = [&](GLint level, const std::array<uint8_t, 4> &expected) {
        pDisable(GL_DEPTH_TEST);
        pDisable(GL_BLEND);
        pDisable(GL_CULL_FACE);
        pDisable(GL_SCISSOR_TEST);
        pDisable(GL_STENCIL_TEST);
        pColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        pUniform1i(mip_location, level);
        pDrawArrays(GL_TRIANGLES, 0, 3);
        std::array<uint8_t, 4> actual{};
        pReadPixels(32, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
        if (actual != expected) {
            std::fprintf(stderr,
                         "FAIL texture sample mip=%d got=%u,%u,%u,%u expected=%u,%u,%u,%u\n", level,
                         unsigned(actual[0]), unsigned(actual[1]), unsigned(actual[2]),
                         unsigned(actual[3]), unsigned(expected[0]), unsigned(expected[1]),
                         unsigned(expected[2]), unsigned(expected[3]));
            return false;
        }
        return pGetError() == GL_NO_ERROR;
    };
    GLuint texture = 0;
    pGenTextures(1, &texture);
    if (!texture)
        return false;
    pBindTexture(GL_TEXTURE_2D, texture);
    pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 2);

    constexpr uint32_t dimensions[] = {4, 2, 1};
    for (uint32_t format : {21u, 22u}) {
        std::array<uint8_t, 84> source{};
        MipSource sources[3]{};
        std::array<std::array<uint8_t, 4>, 3> expected{};
        size_t offset = 0;
        for (size_t level = 0; level < 3; ++level) {
            const uint32_t dim = dimensions[level];
            const uint8_t b = uint8_t(16 + level), g = uint8_t(32 + level), r = uint8_t(64 + level),
                          a = uint8_t(128 + level);
            sources[level] = {offset, size_t(dim) * 4};
            expected[level] = {r, g, b, format == 22 ? uint8_t(0) : a};
            for (size_t i = 0; i < size_t(dim) * dim; ++i) {
                source[offset + i * 4] = b;
                source[offset + i * 4 + 1] = g;
                source[offset + i * 4 + 2] = r;
                source[offset + i * 4 + 3] = format == 22 ? 0 : a;
            }
            offset += size_t(dim) * dim * 4;
        }
        std::array<uint8_t, 84> packed{};
        MipChain chain;
        if (!pack_mip_chain(format, 4, 4, sources, 3, source.data(), offset, packed.data(),
                            packed.size(), chain))
            return false;
        for (size_t level = 0; level < chain.count; ++level) {
            const auto &mip = chain.levels[level];
            pTexImage2D(GL_TEXTURE_2D, GLint(level), GLint(mip.upload.internal_format),
                        GLsizei(mip.width), GLsizei(mip.height), 0, mip.upload.external_format,
                        mip.upload.type, packed.data() + mip.packed_offset);
        }
        pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, format == 22 ? GL_ONE : GL_ALPHA);
        GLint swizzle = 0;
        pGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, &swizzle);
        if (swizzle != (format == 22 ? GL_ONE : GL_ALPHA))
            return false;
        for (size_t level = 0; level < chain.count; ++level) {
            if (!level_pixels(format == 22 ? "X8R8G8B8" : "A8R8G8B8", GLint(level),
                              dimensions[level], dimensions[level], expected[level]))
                return false;
            auto sampled = expected[level];
            if (format == 22)
                sampled[3] = 255;
            if (!sample_mip(GLint(level), sampled))
                return false;
        }
        std::printf("PASS %s three-level GL mip upload\n", format == 22 ? "X8R8G8B8" : "A8R8G8B8");
    }

    constexpr uint32_t formats[] = {0x31545844, 0x33545844, 0x35545844};
    constexpr uint16_t colors[] = {0xf800, 0x07e0, 0x001f};
    for (uint32_t format : formats) {
        const size_t block_bytes = format == 0x31545844 ? 8 : 16;
        std::array<uint8_t, 48> source{};
        MipSource sources[3]{};
        for (size_t level = 0; level < 3; ++level) {
            sources[level] = {level * block_bytes, block_bytes};
            make_solid_dxt(format, colors[level],
                           format == 0x31545844   ? 255
                           : format == 0x33545844 ? 136
                                                  : 128,
                           source.data() + level * block_bytes);
        }
        std::array<uint8_t, 48> packed{};
        MipChain chain;
        if (!pack_mip_chain(format, 4, 4, sources, 3, source.data(), 3 * block_bytes, packed.data(),
                            packed.size(), chain))
            return false;
        pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
        std::array<std::array<uint8_t, 4>, 3> expected_mips{};
        for (size_t level = 0; level < chain.count; ++level) {
            const auto &mip = chain.levels[level];
            DxtDecode decode;
            std::vector<uint8_t> rgba(size_t(mip.width) * mip.height * 4);
            if (!describe_dxt_decode(format, mip.width, mip.height, mip.upload.row_bytes, decode) ||
                decode.rgba_bytes != rgba.size() ||
                !decode_dxt_rgba(format, mip.width, mip.height, mip.upload.row_bytes,
                                 packed.data() + mip.packed_offset, mip.upload.tight_bytes,
                                 rgba.data(), rgba.size()))
                return false;
            pTexImage2D(GL_TEXTURE_2D, GLint(level), GL_RGBA8, GLsizei(mip.width),
                        GLsizei(mip.height), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            const uint8_t red = colors[level] >> 11;
            const uint8_t green = (colors[level] >> 5) & 63;
            const uint8_t blue = colors[level] & 31;
            const std::array<uint8_t, 4> expected = {uint8_t((red << 3) | (red >> 2)),
                                                     uint8_t((green << 2) | (green >> 4)),
                                                     uint8_t((blue << 3) | (blue >> 2)),
                                                     uint8_t(format == 0x31545844   ? 255
                                                             : format == 0x33545844 ? 136
                                                                                    : 128)};
            expected_mips[level] = expected;
            if (!level_pixels("DXT CPU fallback", GLint(level), mip.width, mip.height, expected))
                return false;
        }
        for (size_t level = 0; level < chain.count; ++level)
            if (!sample_mip(GLint(level), expected_mips[level]))
                return false;
        std::printf("PASS DXT%u CPU fallback three-level GL mip upload\n", format == 0x31545844 ? 1
                                                                           : format == 0x33545844
                                                                               ? 3
                                                                               : 5);
        const bool s3tc = SDL_GL_ExtensionSupported("GL_EXT_texture_compression_s3tc");
        const bool native_supported =
            s3tc ||
            SDL_GL_ExtensionSupported(format == 0x31545844   ? "GL_EXT_texture_compression_dxt1"
                                      : format == 0x33545844 ? "GL_ANGLE_texture_compression_dxt3"
                                                             : "GL_ANGLE_texture_compression_dxt5");
        if (native_supported) {
            for (size_t level = 0; level < chain.count; ++level) {
                const auto &mip = chain.levels[level];
                pCompressedTexImage2D(GL_TEXTURE_2D, GLint(level), mip.upload.internal_format,
                                      GLsizei(mip.width), GLsizei(mip.height), 0,
                                      GLsizei(mip.upload.tight_bytes),
                                      packed.data() + mip.packed_offset);
            }
            if (pGetError() != GL_NO_ERROR)
                return false;
            for (size_t level = 0; level < chain.count; ++level) {
                const auto &mip = chain.levels[level];
                if (!level_pixels("native DXT mip", GLint(level), mip.width, mip.height,
                                  expected_mips[level]) ||
                    !sample_mip(GLint(level), expected_mips[level]))
                    return false;
            }
            std::printf("PASS DXT%u native compressed three-level GL mip upload\n",
                        format == 0x31545844   ? 1
                        : format == 0x33545844 ? 3
                                               : 5);
        } else {
            std::printf("SKIP DXT%u native compressed upload unsupported; CPU fallback tested\n",
                        format == 0x31545844   ? 1
                        : format == 0x33545844 ? 3
                                               : 5);
        }
    }
    pBindVertexArray(0);
    pUseProgram(0);
    pDeleteVertexArrays(1, &vao);
    pDeleteProgram(program);
    pDeleteShader(vertex_shader);
    pDeleteShader(fragment_shader);
    pDeleteTextures(1, &texture);
    return true;
}

#include "../../../platform/switch_gl_probe/resource_fixture.h"

// CXX-shaped live resource/device stubs drive the same owner used by the
// future COM dispatch. The GL objects, uploads, draws and readbacks are real.
enum class GeometryFixtureCode { Ok };
struct GeometryFixtureStatus {
    GeometryFixtureCode code = GeometryFixtureCode::Ok;
};
struct GeometryFixtureResource {
    enum class Kind { Vertex, Index };
    struct Descriptor {
        Kind kind;
        uint32_t size, format;
        uint64_t generation;
    };
    struct Result {
        GeometryFixtureStatus status{};
        Descriptor descriptor;
    };
    Descriptor descriptor{};
    std::vector<uint8_t> bytes;
    Result buffer_descriptor() const {
        return {{}, descriptor};
    }
    const std::vector<uint8_t> &buffer_bytes() const {
        return bytes;
    }
};
struct GeometryFixtureDevice {
    struct Value {
        GeometryFixtureStatus status{};
        uint32_t value;
    };
    struct Binding {
        GeometryFixtureStatus status{};
        uint32_t buffer, offset, stride;
    };
    struct Element {
        uint16_t stream, offset;
        uint8_t element_type, method, usage, usage_index;
    };
    struct Declaration {
        GeometryFixtureStatus status{};
        std::array<Element, 2> elements;
    };
    Value vertex_declaration() const {
        return {{}, 1};
    }
    Declaration declaration_elements(uint32_t) const {
        return {{}, {{{0, 0, 1, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}}}};
    }
    Value stream_freq(uint32_t) const {
        return {{}, 1};
    }
    Binding stream_source(uint32_t) const {
        return {{}, 1, 0, 8};
    }
    Value indices() const {
        return {{}, 2};
    }
};

bool exercise_geometry_device(const std::array<std::array<float, 4>, 3> &vertices,
                              const std::array<std::array<int, 2>, 3> &pixels,
                              const std::array<uint8_t, 4> &expected) {
    using namespace d3d9_gl;
    GeometryApi api;
    std::string error;
    if (!load_geometry_api(
            [](void *, const char *name) { return reinterpret_cast<void *>(load_gl(name)); },
            nullptr, api, error)) {
        LOG("FAIL GL geometry device resolver: %s\n", error.c_str());
        return false;
    }
    GeometryDevice owner(
        api, [](void *context) { return wglGetCurrentContext() == static_cast<HGLRC>(context); },
        wglGetCurrentContext());
    if (owner.initialize(64, 8, 4).status != GeometryDeviceStatus::ok)
        return false;
    GeometryFixtureDevice device;
    GeometryFixtureResource vb, ib;
    vb.descriptor = {GeometryFixtureResource::Kind::Vertex, 16, 0, 0};
    ib.descriptor = {GeometryFixtureResource::Kind::Index, 6, 101, 0};
    const uint16_t indices[] = {99, 1, 2};
    const auto *index_bytes = reinterpret_cast<const uint8_t *>(indices);
    ib.bytes.assign(index_bytes, index_bytes + sizeof(indices));
    const auto lookup = [&](uint32_t id,
                            BufferSnapshotKind kind) -> const GeometryFixtureResource * {
        if (id == 1 && kind == BufferSnapshotKind::vertex)
            return &vb;
        if (id == 2 && kind == BufferSnapshotKind::index)
            return &ib;
        return nullptr;
    };
    const ShaderVertexInput input{0, 0, 0};
    const BoundDrawRequest req{1, 2, true, 1, -1, 1, 2};
    pClear(GL_COLOR_BUFFER_BIT);
    bool ok = true;
    for (size_t i = 0; i < vertices.size() && ok; ++i) {
        const auto *bytes = reinterpret_cast<const uint8_t *>(vertices[i].data());
        vb.bytes.assign(bytes, bytes + sizeof(vertices[i]));
        vb.descriptor.generation = i;
        const auto result = owner.draw(device, lookup, req, &input, 1);
        ok = result.status == GeometryDeviceStatus::ok &&
             result.draw.submission == DrawSubmissionResult::submitted &&
             pixel_is(pixels[i][0], pixels[i][1], expected.data());
        if (!ok)
            LOG("FAIL live geometry device draw status=%u error=0x%x\n", unsigned(result.status),
                unsigned(result.gl_error));
        // Release the ID while the submitted draw may still be GPU-live;
        // the next generation must allocate/fence rather than resurrect it.
        if (ok)
            ok = owner.release_resource(1).status == BufferArenaStatus::ok;
    }
    const auto stopped = owner.shutdown();
    ok = ok && stopped.status == GeometryDeviceStatus::ok && pGetError() == GL_NO_ERROR;
    if (ok)
        LOG("PASS live GL geometry device owner draw/readback and release\n");
    return ok;
}

bool exercise_live_sampler_bindings() {
    using namespace d3d9_gl;
    LiveSamplerApi api;
    std::string error;
    if (!load_live_sampler_api(
            [](void *, const char *name) { return reinterpret_cast<void *>(load_gl(name)); },
            nullptr, api, error)) {
        LOG("FAIL GL sampler binding resolver: %s\n", error.c_str());
        return false;
    }
    using GetSamplerParameter = void(WINAPI *)(GLuint, GLenum, GLint *);
    auto get_sampler = reinterpret_cast<GetSamplerParameter>(load_gl("glGetSamplerParameteriv"));
    if (!get_sampler)
        return false;
    LiveSamplerBindings owner(
        api, [](void *p) { return wglGetCurrentContext() == static_cast<HGLRC>(p); },
        wglGetCurrentContext());
    if (owner.initialize().status != LiveSamplerStatus::ok)
        return false;
    GLuint texture = 0;
    pGenTextures(1, &texture);
    pActiveTexture(GL_TEXTURE0);
    pBindTexture(GL_TEXTURE_2D, texture);
    constexpr uint8_t rgba[] = {51, 102, 153, 255};
    pTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    GLuint volume_texture = 0;
    pGenTextures(1, &volume_texture);
    pBindTexture(GL_TEXTURE_3D, volume_texture);
    pTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    LiveSamplerPlan plan;
    plan.sampled = plan.bound = 0x81;
    plan.stages[0].id = plan.stages[7].id = 11;
    plan.stages[0].levels = plan.stages[7].levels = 1;
    plan.stages[7].sampler.mag = 0x2601;
    unsigned resolves = 0;
    auto resolve = [&](uint32_t id) {
        if (id != 11)
            return 0u;
        ++resolves;
        return texture;
    };
    bool ok = texture && owner.bind(plan, plan.bound, resolve).status == LiveSamplerStatus::ok;
    GLint sampler0 = 0, sampler7 = 0, bound = 0, mag0 = 0, mag7 = 0;
    pGetIntegerv(0x8919, &sampler0); // GL_SAMPLER_BINDING for current texture unit
    pActiveTexture(GL_TEXTURE0 + 7);
    pGetIntegerv(0x8919, &sampler7);
    pGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    if (sampler0 && sampler7) {
        get_sampler(sampler0, GL_TEXTURE_MAG_FILTER, &mag0);
        get_sampler(sampler7, GL_TEXTURE_MAG_FILTER, &mag7);
    }
    ok = ok && resolves == 1 && sampler0 && sampler7 && sampler0 != sampler7 &&
         uint32_t(bound) == texture && mag0 == 0x2600 && mag7 == 0x2601;
    if (!ok)
        LOG("FAIL GL sampler initial bind resolves=%u sampler0=%d sampler7=%d bound=%d mag=%x/%x\n",
            resolves, sampler0, sampler7, bound, mag0, mag7);
    LiveSamplerPlan volume_plan;
    volume_plan.sampled = volume_plan.bound = 1;
    volume_plan.stages[0].id = 12;
    volume_plan.stages[0].levels = 1;
    volume_plan.stages[0].target = GL_TEXTURE_3D;
    const auto volume_resolve = [&](uint32_t id) { return id == 12 ? volume_texture : 0u; };
    ok = ok && volume_texture &&
         owner.bind(volume_plan, volume_plan.bound, volume_resolve).status == LiveSamplerStatus::ok;
    GLint bound_volume = 0;
    pGetIntegerv(0x806a, &bound_volume); // GL_TEXTURE_BINDING_3D
    ok = ok && uint32_t(bound_volume) == volume_texture;
    if (!ok)
        LOG("FAIL GL volume sampler binding texture=%u bound=%d error=0x%x\n", volume_texture,
            bound_volume, pGetError());
    plan.bound = 1;
    plan.unbound = 0x80;
    ok = ok && owner.bind(plan, plan.bound, resolve).status == LiveSamplerStatus::ok;
    pActiveTexture(GL_TEXTURE0 + 7);
    pGetIntegerv(0x8919, &sampler7);
    pGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    ok = ok && resolves == 2 && !sampler7 && !bound;
    if (!ok)
        LOG("FAIL GL sampler unbind resolves=%u sampler7=%d bound=%d\n", resolves, sampler7, bound);
    pActiveTexture(GL_TEXTURE0);
    const auto stopped = owner.shutdown();
    pDeleteTextures(1, &volume_texture);
    pDeleteTextures(1, &texture);
    ok = ok && stopped.status == LiveSamplerStatus::ok && pGetError() == GL_NO_ERROR;
    if (!ok)
        LOG("FAIL GL sampler shutdown status=%u GL error=0x%x\n", unsigned(stopped.status),
            unsigned(pGetError()));
    if (ok)
        LOG("PASS live GL per-stage sampler objects and unbound transition\n");
    return ok;
}

bool exercise_buffer_arena() {
    using namespace d3d9_gl;
    const BufferArenaApi api{pGenBuffers, pDeleteBuffers,  pBindBuffer, pBufferData, pBufferSubData,
                             pFenceSync,  pClientWaitSync, pDeleteSync, pGetError};
    GlBufferArena arena(api, 32, 8);
    const auto initialized = arena.initialize();
    if (initialized.status != BufferArenaStatus::ok) {
        std::fprintf(stderr, "FAIL GL buffer arena initialization status=%u error=0x%x\n",
                     unsigned(initialized.status), unsigned(initialized.gl_error));
        return false;
    }

    GLuint vertex_shader = compile_shader(
        GL_VERTEX_SHADER, "#version 430 core\nlayout(location=0) in vec2 position;\nvoid main() { "
                          "gl_Position=vec4(position,0.0,1.0); gl_PointSize=5.0; }\n");
    GLuint fragment_shader = compile_shader(
        GL_FRAGMENT_SHADER,
        "#version 430 core\nout vec4 color;\nvoid main() { color=vec4(0.25,0.5,0.75,1.0); }\n");
    GLuint program = 0;
    GLuint vao = 0;
    bool ok = vertex_shader && fragment_shader;
    if (ok) {
        program = pCreateProgram();
        if (program) {
            pAttachShader(program, vertex_shader);
            pAttachShader(program, fragment_shader);
            pLinkProgram(program);
            GLint linked = 0;
            pGetProgramiv(program, GL_LINK_STATUS, &linked);
            ok = linked != 0;
        } else {
            ok = false;
        }
    }
    if (ok) {
        pGenVertexArrays(1, &vao);
        ok = vao != 0;
    }

    const std::array<std::array<float, 4>, 3> vertices = {
        std::array<float, 4>{-0.5f, -0.5f, 0.0f, 0.0f},
        std::array<float, 4>{0.5f, -0.5f, 0.0f, 0.0f},
        std::array<float, 4>{-0.5f, 0.5f, 0.0f, 0.0f},
    };
    const std::array<std::array<int, 2>, 3> pixels = {
        std::array<int, 2>{16, 8},
        std::array<int, 2>{48, 8},
        std::array<int, 2>{16, 24},
    };
    constexpr std::array<uint8_t, 4> expected = {64, 128, 191, 255};
    pDisable(GL_DEPTH_TEST);
    pDisable(GL_BLEND);
    pDisable(GL_CULL_FACE);
    pDisable(GL_SCISSOR_TEST);
    pDisable(GL_STENCIL_TEST);
    pEnable(0x8642);
    pColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    pClearColor(0, 0, 0, 1);
    pClear(GL_COLOR_BUFFER_BIT);
    if (ok) {
        pUseProgram(program);
        pDisable(GL_PRIMITIVE_RESTART);
        DrawGl draw_gl;
        DrawSubmissionState draw_state;
        const uint16_t indices[] = {99, 1, 2};
        PrimitivePlan primitive;
        IndexRange range;
        std::array<Stream, 16> streams{};
        streams[0] = {sizeof(vertices[0]), 0, 8, 1, true};
        const VertexElement elements[] = {{0, 0, 1, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}};
        VertexPlan vertex;
        const ShaderVertexInput input{0, 0, 0};
        ShaderVertexPlan plan;
        ok = primitive_plan(1, 2, primitive) &&
             indexed_range(reinterpret_cast<const uint8_t *>(indices), sizeof indices, 101, 1,
                           primitive.count, -1, 1, 2, range) &&
             vertex_plan(elements, 2, streams, true, range.first, range.last, vertex) &&
             bind_shader_inputs(vertex, &input, 1, plan) == ShaderVertexResult::ok;
        for (size_t i = 0; i < vertices.size() && ok; ++i) {
            BufferSlice slice;
            const auto uploaded = arena.upload(
                reinterpret_cast<const uint8_t *>(vertices[i].data()), sizeof(vertices[i]), slice);
            if (uploaded.status != BufferArenaStatus::ok) {
                std::fprintf(stderr, "FAIL GL buffer upload status=%u error=0x%x\n",
                             unsigned(uploaded.status), unsigned(uploaded.gl_error));
                ok = false;
                break;
            }
            std::array<float, 4> readback{};
            pBindBuffer(GL_ARRAY_BUFFER, arena.buffer());
            pGetBufferSubData(GL_ARRAY_BUFFER, GLsizeiptr(slice.offset), sizeof(readback),
                              readback.data());
            if (pGetError() != GL_NO_ERROR ||
                std::memcmp(readback.data(), vertices[i].data(), sizeof(readback)) != 0) {
                std::fprintf(stderr, "FAIL GL buffer upload readback at byte offset=%zu\n",
                             slice.offset);
                ok = false;
                break;
            }
            BufferSlice index;
            if (arena.upload(reinterpret_cast<const uint8_t *>(indices), sizeof indices, index)
                    .status != BufferArenaStatus::ok) {
                ok = false;
                break;
            }
            std::array<BufferSlice, 16> slices{};
            slices[0] = slice;
            const auto submitted = submit_arena_shader_draw(
                draw_gl, arena, primitive, &range, -1, 0, plan, vao, slices, index, draw_state);
            ok = submitted.arena.status == BufferArenaStatus::ok &&
                 submitted.submission == DrawSubmissionResult::submitted &&
                 submitted.serial == i + 1 && pixel_is(pixels[i][0], pixels[i][1], expected.data());
            if (!ok) {
                std::fprintf(stderr, "FAIL GL buffer draw/sync submission status=%u\n",
                             unsigned(submitted.arena.status));
                break;
            }
            const auto retired = arena.retire(slice);
            ok = retired.status == BufferArenaStatus::ok &&
                 arena.retire(index).status == BufferArenaStatus::ok;
        }
    }

    if (ok)
        ok = exercise_geometry_device(vertices, pixels, expected);

    if (vao) {
        pBindVertexArray(0);
        pDeleteVertexArrays(1, &vao);
    }
    if (program)
        pDeleteProgram(program);
    if (vertex_shader)
        pDeleteShader(vertex_shader);
    if (fragment_shader)
        pDeleteShader(fragment_shader);
    const auto shutdown = arena.shutdown();
    ok &= shutdown.status == BufferArenaStatus::ok && pGetError() == GL_NO_ERROR;
    if (ok)
        std::printf("PASS fixed-store GL buffer upload, draw, and fence reuse\n");
    else
        std::fprintf(stderr, "FAIL GL buffer arena shutdown status=%u error=0x%x\n",
                     unsigned(shutdown.status), unsigned(shutdown.gl_error));
    return ok;
}

} // namespace

int main() {
    const HINSTANCE instance = GetModuleHandleA(nullptr);
    WNDCLASSA window_class{};
    window_class.style = CS_OWNDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.lpszClassName = "D3D9GlResourceFixtureTest";
    if (!RegisterClassA(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return 1;
    HWND window = CreateWindowA(window_class.lpszClassName, "", WS_OVERLAPPEDWINDOW, 0, 0, 64, 32,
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

    int result = 0;
    if (!load_functions()) {
        result = 5;
    } else {
        const auto *vendor = reinterpret_cast<const char *>(pGetString(GL_VENDOR));
        const auto *renderer = reinterpret_cast<const char *>(pGetString(GL_RENDERER));
        const auto *version = reinterpret_cast<const char *>(pGetString(GL_VERSION));
        std::printf("OpenGL vendor=%s renderer=%s version=%s\n", vendor ? vendor : "?",
                    renderer ? renderer : "?", version ? version : "?");
        GLint major = 0, minor = 0;
        pGetIntegerv(GL_MAJOR_VERSION, &major);
        pGetIntegerv(GL_MINOR_VERSION, &minor);
        if (major < 4 || (major == 4 && minor < 3)) {
            std::fprintf(stderr, "OpenGL 4.3 Core required, got %d.%d\n", major, minor);
            result = 77;
        } else {
            GLuint framebuffer = 0, color = 0, depth = 0;
            pGenFramebuffers(1, &framebuffer);
            pBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            pGenTextures(1, &color);
            pBindTexture(GL_TEXTURE_2D, color);
            pTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            pFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
            pGenRenderbuffers(1, &depth);
            pBindRenderbuffer(GL_RENDERBUFFER, depth);
            pRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 64, 32);
            pFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                                     depth);
            const GLenum framebuffer_status = pCheckFramebufferStatus(GL_FRAMEBUFFER);
            if (framebuffer_status != GL_FRAMEBUFFER_COMPLETE) {
                std::fprintf(stderr, "incomplete OpenGL test framebuffer: 0x%x\n",
                             unsigned(framebuffer_status));
                result = 6;
            }
            pViewport(0, 0, 64, 32);
            if (!result && (!exercise_resource_fixture() || !exercise_texture_formats() ||
                            !exercise_live_vertex_plan() || !exercise_buffer_arena() ||
                            !exercise_live_sampler_bindings() || pGetError() != GL_NO_ERROR))
                result = 7;
            pBindFramebuffer(GL_FRAMEBUFFER, 0);
            pDeleteRenderbuffers(1, &depth);
            pDeleteTextures(1, &color);
            pDeleteFramebuffers(1, &framebuffer);
        }
    }

    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    UnregisterClassA(window_class.lpszClassName, instance);
    return result;
}

#undef LOG
