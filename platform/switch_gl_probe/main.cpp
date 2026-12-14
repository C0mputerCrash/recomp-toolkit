#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>
#include "../../graphics/d3d9-gl/gl_program_cache.h"
#include "../../graphics/d3d9-gl/uniform_buffers.h"
#include "../../graphics/d3d9-gl/render_target.h"
#include "../../graphics/d3d9-gl/buffer_arena.h"
#include "../../graphics/d3d9-gl/texture_upload.h"
#include "../../graphics/d3d9-gl/render_state.h"
#include "../../graphics/d3d9-gl/sampler_state.h"
#include "../../graphics/d3d9-gl/vertex_draw_plan.h"
#include "../../graphics/d3d9-gl/mip_chain.h"
#include "../../graphics/d3d9-gl/tests/dxt_decode_test.h"

#include <cmath>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <sys/stat.h>

using DrawArraysProc = void(APIENTRY *)(GLenum, GLint, GLsizei);

static FILE *report;
#define LOG(...)                                                                                   \
    do {                                                                                           \
        std::fprintf(report, __VA_ARGS__);                                                         \
        std::fflush(report);                                                                       \
    } while (0)

#define GL_BASE(X)                                                                                 \
    X(decltype(&glGetString), GetString)                                                           \
    X(decltype(&glGetIntegerv), GetIntegerv)                                                       \
    X(decltype(&glGetError), GetError)                                                             \
    X(decltype(&glGenTextures), GenTextures)                                                       \
    X(decltype(&glBindTexture), BindTexture)                                                       \
    X(decltype(&glTexImage2D), TexImage2D)                                                         \
    X(decltype(&glTexParameteri), TexParameteri)                                                   \
    X(decltype(&glPixelStorei), PixelStorei)                                                       \
    X(decltype(&glViewport), Viewport)                                                             \
    X(decltype(&glClearColor), ClearColor)                                                         \
    X(decltype(&glClear), Clear)                                                                   \
    X(decltype(&glEnable), Enable)                                                                 \
    X(decltype(&glDepthFunc), DepthFunc)                                                           \
    X(decltype(&glDisable), Disable)                                                               \
    X(decltype(&glDepthMask), DepthMask)                                                           \
    X(decltype(&glFrontFace), FrontFace)                                                           \
    X(decltype(&glCullFace), CullFace)                                                             \
    X(decltype(&glScissor), Scissor)                                                               \
    X(decltype(&glClearStencil), ClearStencil)                                                     \
    X(decltype(&glGetFloatv), GetFloatv)                                                           \
    X(decltype(&glDeleteTextures), DeleteTextures)                                                 \
    X(decltype(&glReadPixels), ReadPixels)                                                         \
    X(decltype(&glReadBuffer), ReadBuffer)
#define GL_MODERN(X)                                                                               \
    X(PFNGLCOMPRESSEDTEXIMAGE2DPROC, CompressedTexImage2D)                                         \
    X(PFNGLCREATESHADERPROC, CreateShader)                                                         \
    X(PFNGLSHADERSOURCEPROC, ShaderSource)                                                         \
    X(PFNGLCOMPILESHADERPROC, CompileShader)                                                       \
    X(PFNGLGETSHADERIVPROC, GetShaderiv)                                                           \
    X(PFNGLGETSHADERINFOLOGPROC, GetShaderInfoLog)                                                 \
    X(PFNGLCREATEPROGRAMPROC, CreateProgram)                                                       \
    X(PFNGLATTACHSHADERPROC, AttachShader)                                                         \
    X(PFNGLLINKPROGRAMPROC, LinkProgram)                                                           \
    X(PFNGLGETPROGRAMIVPROC, GetProgramiv)                                                         \
    X(PFNGLGETPROGRAMINFOLOGPROC, GetProgramInfoLog)                                               \
    X(PFNGLUSEPROGRAMPROC, UseProgram)                                                             \
    X(PFNGLGETUNIFORMLOCATIONPROC, GetUniformLocation)                                             \
    X(PFNGLUNIFORM1IPROC, Uniform1i)                                                               \
    X(PFNGLACTIVETEXTUREPROC, ActiveTexture)                                                       \
    X(PFNGLGENVERTEXARRAYSPROC, GenVertexArrays)                                                   \
    X(PFNGLBINDVERTEXARRAYPROC, BindVertexArray)                                                   \
    X(PFNGLGENBUFFERSPROC, GenBuffers)                                                             \
    X(PFNGLBINDBUFFERPROC, BindBuffer)                                                             \
    X(PFNGLBUFFERDATAPROC, BufferData)                                                             \
    X(PFNGLBUFFERSUBDATAPROC, BufferSubData)                                                       \
    X(PFNGLGETBUFFERSUBDATAPROC, GetBufferSubData)                                                 \
    X(PFNGLFENCESYNCPROC, FenceSync)                                                               \
    X(PFNGLCLIENTWAITSYNCPROC, ClientWaitSync)                                                     \
    X(PFNGLDELETESYNCPROC, DeleteSync)                                                             \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, EnableVertexAttribArray)                                   \
    X(PFNGLDISABLEVERTEXATTRIBARRAYPROC, DisableVertexAttribArray)                                 \
    X(PFNGLVERTEXATTRIBPOINTERPROC, VertexAttribPointer)                                           \
    X(PFNGLVERTEXATTRIBDIVISORPROC, VertexAttribDivisor)                                           \
    X(DrawArraysProc, DrawArrays)                                                                  \
    X(PFNGLDRAWELEMENTSINSTANCEDPROC, DrawElementsInstanced)                                       \
    X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers)                                                   \
    X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer)                                                   \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D)                                         \
    X(PFNGLGENRENDERBUFFERSPROC, GenRenderbuffers)                                                 \
    X(PFNGLBINDRENDERBUFFERPROC, BindRenderbuffer)                                                 \
    X(PFNGLRENDERBUFFERSTORAGEPROC, RenderbufferStorage)                                           \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, FramebufferRenderbuffer)                                   \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus)                                     \
    X(PFNGLBLENDFUNCSEPARATEPROC, BlendFuncSeparate)                                               \
    X(PFNGLBLENDEQUATIONSEPARATEPROC, BlendEquationSeparate)                                       \
    X(PFNGLBLENDCOLORPROC, BlendColor)                                                             \
    X(PFNGLSTENCILFUNCSEPARATEPROC, StencilFuncSeparate)                                           \
    X(PFNGLSTENCILOPSEPARATEPROC, StencilOpSeparate)                                               \
    X(PFNGLSTENCILMASKSEPARATEPROC, StencilMaskSeparate)                                           \
    X(PFNGLCOLORMASKIPROC, ColorMaski)                                                             \
    X(PFNGLGENSAMPLERSPROC, GenSamplers)                                                           \
    X(PFNGLDELETESAMPLERSPROC, DeleteSamplers)                                                     \
    X(PFNGLBINDSAMPLERPROC, BindSampler)                                                           \
    X(PFNGLSAMPLERPARAMETERIPROC, SamplerParameteri)                                               \
    X(PFNGLSAMPLERPARAMETERFPROC, SamplerParameterf)                                               \
    X(PFNGLSAMPLERPARAMETERFVPROC, SamplerParameterfv)                                             \
    X(PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC, DrawElementsInstancedBaseVertex)                   \
    X(PFNGLDRAWELEMENTSBASEVERTEXPROC, DrawElementsBaseVertex)                                     \
    X(PFNGLDELETEBUFFERSPROC, DeleteBuffers)                                                       \
    X(PFNGLDELETEVERTEXARRAYSPROC, DeleteVertexArrays)                                             \
    X(PFNGLDELETEPROGRAMPROC, DeleteProgram)                                                       \
    X(PFNGLDELETESHADERPROC, DeleteShader)                                                         \
    X(PFNGLBLITFRAMEBUFFERPROC, BlitFramebuffer)

#define DECLARE(type, name) static type p##name;
GL_BASE(DECLARE)
GL_MODERN(DECLARE)
#undef DECLARE

static bool load_gl() {
#define LOAD(type, name)                                                                           \
    p##name = reinterpret_cast<type>(SDL_GL_GetProcAddress("gl" #name));                           \
    if (!p##name) {                                                                                \
        LOG("FAIL missing gl%s\n", #name);                                                         \
        return false;                                                                              \
    }
    GL_BASE(LOAD)
    GL_MODERN(LOAD)
#undef LOAD
    return true;
}

static double elapsed_ms(uint64_t start) {
    return 1000.0 * double(SDL_GetPerformanceCounter() - start) /
           double(SDL_GetPerformanceFrequency());
}

static GLuint compile_shader(GLenum type, const char *source) {
    uint64_t start = SDL_GetPerformanceCounter();
    GLuint shader = pCreateShader(type);
    if (!shader)
        return 0;
    pShaderSource(shader, 1, &source, nullptr);
    pCompileShader(shader);
    GLint ok = 0;
    pGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    char message[2048]{};
    pGetShaderInfoLog(shader, sizeof message, nullptr, message);
    LOG("shader type=%x ok=%d ms=%.3f log=%s\n", unsigned(type), ok, elapsed_ms(start), message);
    return ok ? shader : 0;
}

static void *resolve_program_proc(void *, const char *name) {
    return SDL_GL_GetProcAddress(name);
}

static void *resolve_render_target_proc(void *, const char *name) {
    return SDL_GL_GetProcAddress(name);
}

static bool program_cache_tests() {
    d3d9_gl::ProgramApi api{};
    std::string error;
    if (!d3d9_gl::load_program_api(resolve_program_proc, nullptr, api, error)) {
        LOG("FAIL GL program API load: %s\n", error.c_str());
        return false;
    }
    constexpr char vertex[] =
        "#version 430 core\nvoid main(){gl_Position=vec4(0.0,0.0,0.0,1.0);}\n";
    constexpr char fragment[] =
        "#version 430 core\nout vec4 color; void main(){color=vec4(1.0,0.0,0.0,1.0);}\n";
    d3d9_gl::ProgramCache cache(api, 2);
    const uint64_t start = SDL_GetPerformanceCounter();
    const auto first = cache.get_or_create(vertex, fragment);
    const auto hit = cache.get_or_create(vertex, fragment);
    const double compile_link_ms = elapsed_ms(start);
    if (!first || first.cache_hit || !hit || !hit.cache_hit || first.program != hit.program) {
        const char *message = first ? hit.error.c_str() : first.error.c_str();
        LOG("FAIL GL program cache: first=%u/%d second=%u/%d error=%s\n", unsigned(first.program),
            int(first.cache_hit), unsigned(hit.program), int(hit.cache_hit), message);
        return false;
    }
    LOG("PASS GL program API loader; cache_hit=%d; cache_size=%u; compile_link_and_hit_ms=%.3f\n",
        int(hit.cache_hit), unsigned(cache.size()), compile_link_ms);
    return true;
}

static bool shader_uniform_buffer_tests() {
    d3d9_gl::ProgramApi program_api{};
    d3d9_gl::UniformApi uniform_api{};
    std::string error;
    if (!d3d9_gl::load_program_api(resolve_program_proc, nullptr, program_api, error) ||
        !d3d9_gl::load_uniform_api(resolve_program_proc, nullptr, uniform_api, error)) {
        LOG("FAIL D3D9 GL uniform API load: %s\n", error.c_str());
        return false;
    }

    constexpr char vertex[] = R"glsl(#version 430 core
layout(location = 1) uniform vec2 d9_viewport_size;
layout(std140, binding = 0) uniform VCB { vec4 vcb[512]; };
layout(std140, binding = 1) uniform VSP { vec4 halfpix; vec4 ascale[16]; };
layout(std140, binding = 2) uniform ICB { ivec4 icb[16]; };
layout(std140, binding = 3) uniform BCB { uvec4 bcb[4]; };
void main() {
    gl_Position = vcb[511] + halfpix + ascale[15] + vec4(icb[15]) + vec4(bcb[3]);
    gl_Position.xy += vec2(-1.0 / d9_viewport_size.x, 1.0 / d9_viewport_size.y);
}
)glsl";
    constexpr char fragment[] = R"glsl(#version 430 core
layout(location = 0) uniform float d9_viewport_height;
layout(std140, binding = 4) uniform PCB { vec4 pcb[224]; };
layout(std140, binding = 5) uniform PSP {
    float alpha_ref;
    int alpha_func;
    int fog_mode;
    int pad0;
    vec4 fog_color;
    float fog_start;
    float fog_end;
    float fog_density;
    float pad1;
    vec4 lod_bias[4];
};
layout(std140, binding = 6) uniform PICB { ivec4 picb[16]; };
layout(std140, binding = 7) uniform PBCB { uvec4 pbcb[4]; };
out vec4 color;
void main() {
    color = pcb[223] + fog_color * alpha_ref + vec4(float(alpha_func + fog_mode + pad0)) +
        vec4(fog_start + fog_end + fog_density + pad1) + lod_bias[3] +
        vec4(picb[15]) + vec4(pbcb[3]) + vec4(d9_viewport_height);
}
)glsl";

    d3d9_gl::ProgramCache programs(program_api, 1);
    const auto linked = programs.get_or_create(vertex, fragment);
    if (!linked) {
        LOG("FAIL D3D9 GL uniform fixture program: %s\n", linked.error.c_str());
        return false;
    }
    d3d9_gl::UniformSnapshot uniforms{};
    uniforms.viewport_width = 1280;
    uniforms.viewport_height = 720;
    uniforms.target_height = 720;
    uniforms.vs_float[511 * 4] = 1.f;
    uniforms.ps_float[223 * 4] = 1.f;
    for (size_t i = 4; i < uniforms.vs_params.size(); ++i)
        uniforms.vs_params[i] = 1.f;
    uniforms.ps_params[0] = d3d9_gl::float_word(0.5f);
    uniforms.ps_params[1] = 8;
    uniforms.ps_params[4] = d3d9_gl::float_word(0.25f);
    uniforms.ps_params[12 + 15] = d3d9_gl::float_word(1.f);

    d3d9_gl::UniformBuffers buffers(uniform_api);
    const auto initialized = buffers.initialize();
    if (initialized.status != d3d9_gl::UniformStatus::ok) {
        LOG("FAIL D3D9 GL uniform initialization status=%u gl_error=%u\n",
            unsigned(initialized.status), unsigned(initialized.gl_error));
        return false;
    }
    const auto bound = buffers.bind(linked.program, uniforms, true, true);
    if (bound.status != d3d9_gl::UniformStatus::ok) {
        LOG("FAIL D3D9 GL uniform upload/bind status=%u gl_error=%u\n", unsigned(bound.status),
            unsigned(bound.gl_error));
        buffers.shutdown();
        return false;
    }
    if (pGetError() != GL_NO_ERROR) {
        LOG("FAIL D3D9 GL uniform upload/bind left a GL error\n");
        buffers.shutdown();
        return false;
    }
    const auto stopped = buffers.shutdown();
    if (stopped.status != d3d9_gl::UniformStatus::ok) {
        LOG("FAIL D3D9 GL uniform shutdown status=%u gl_error=%u\n", unsigned(stopped.status),
            unsigned(stopped.gl_error));
        return false;
    }
    const auto banks = uniforms.banks();
    LOG("PASS D3D9 GL uniform blocks bindings=8 VS=%u/%u/%u/%u PS=%u/%u/%u/%u\n",
        unsigned(banks[0].bytes), unsigned(banks[1].bytes), unsigned(banks[2].bytes),
        unsigned(banks[3].bytes), unsigned(banks[4].bytes), unsigned(banks[5].bytes),
        unsigned(banks[6].bytes), unsigned(banks[7].bytes));
    return true;
}

static bool pixel_is(int x, int y, const uint8_t expected[4]) {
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

static d3d9_gl::GlSync arena_fence_sync(uint32_t condition, uint32_t flags) {
    return reinterpret_cast<d3d9_gl::GlSync>(pFenceSync(condition, flags));
}

static uint32_t arena_client_wait_sync(d3d9_gl::GlSync sync, uint32_t flags, uint64_t timeout) {
    return uint32_t(pClientWaitSync(reinterpret_cast<GLsync>(sync), flags, timeout));
}

static void arena_delete_sync(d3d9_gl::GlSync sync) {
    pDeleteSync(reinterpret_cast<GLsync>(sync));
}

static bool buffer_arena_tests() {
    const d3d9_gl::BufferArenaApi api{
        pGenBuffers,      pDeleteBuffers,         pBindBuffer,       pBufferData, pBufferSubData,
        arena_fence_sync, arena_client_wait_sync, arena_delete_sync, pGetError};
    d3d9_gl::GlBufferArena arena(api, 32, 8);
    const auto initialized = arena.initialize();
    if (initialized.status != d3d9_gl::BufferArenaStatus::ok) {
        LOG("FAIL buffer arena init status=%u gl_error=0x%x\n", unsigned(initialized.status),
            unsigned(initialized.gl_error));
        return false;
    }

    const char *vertex_source =
        "#version 430 core\nlayout(location=0) in vec2 position;\nvoid main() { "
        "gl_Position=vec4(position,0.0,1.0); gl_PointSize=5.0; }\n";
    const char *fragment_source =
        "#version 430 core\nout vec4 color;\nvoid main() { color=vec4(0.25,0.5,0.75,1.0); }\n";
    GLuint vertex_shader = compile_shader(GL_VERTEX_SHADER, vertex_source);
    GLuint fragment_shader = compile_shader(GL_FRAGMENT_SHADER, fragment_source);
    GLuint program = 0, vao = 0;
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
    const int pixels[][2] = {{16, 8}, {48, 8}, {16, 24}};
    constexpr uint8_t expected[4] = {64, 128, 191, 255};
    pDisable(GL_DEPTH_TEST);
    pDisable(GL_BLEND);
    pDisable(GL_CULL_FACE);
    pDisable(GL_SCISSOR_TEST);
    pDisable(GL_STENCIL_TEST);
    pEnable(GL_PROGRAM_POINT_SIZE);
    pColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    pClearColor(0, 0, 0, 1);
    pClear(GL_COLOR_BUFFER_BIT);
    if (ok) {
        pUseProgram(program);
        pBindVertexArray(vao);
        pBindBuffer(GL_ARRAY_BUFFER, arena.buffer());
        pEnableVertexAttribArray(0);
        for (size_t i = 0; i < vertices.size() && ok; ++i) {
            d3d9_gl::BufferSlice slice;
            const auto uploaded = arena.upload(
                reinterpret_cast<const uint8_t *>(vertices[i].data()), sizeof(vertices[i]), slice);
            if (uploaded.status != d3d9_gl::BufferArenaStatus::ok) {
                LOG("FAIL buffer arena upload status=%u gl_error=0x%x\n", unsigned(uploaded.status),
                    unsigned(uploaded.gl_error));
                ok = false;
                break;
            }
            std::array<float, 4> readback{};
            pBindBuffer(GL_ARRAY_BUFFER, arena.buffer());
            pGetBufferSubData(GL_ARRAY_BUFFER, GLsizeiptr(slice.offset), sizeof(readback),
                              readback.data());
            if (pGetError() != GL_NO_ERROR ||
                std::memcmp(readback.data(), vertices[i].data(), sizeof(readback)) != 0) {
                LOG("FAIL buffer arena readback offset=%u\n", unsigned(slice.offset));
                ok = false;
                break;
            }
            pVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * GLint(sizeof(float)),
                                 reinterpret_cast<const void *>(slice.offset));
            pDrawArrays(GL_POINTS, 0, 2);
            uint64_t serial = 0;
            const auto submitted = arena.record_draw(&slice, 1, serial);
            ok = submitted.status == d3d9_gl::BufferArenaStatus::ok && serial == i + 1 &&
                 pixel_is(pixels[i][0], pixels[i][1], expected);
            LOG("buffer arena generation=%u offset=%u draw_serial=%llu status=%u\n", unsigned(i),
                unsigned(slice.offset), static_cast<unsigned long long>(serial),
                unsigned(submitted.status));
            if (ok)
                ok = arena.retire(slice).status == d3d9_gl::BufferArenaStatus::ok;
        }
    }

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
    ok &= shutdown.status == d3d9_gl::BufferArenaStatus::ok && pGetError() == GL_NO_ERROR;
    LOG("%s fixed-store GL buffer upload/draw/fence reuse status=%u gl_error=0x%x\n",
        ok ? "PASS" : "FAIL", unsigned(shutdown.status), unsigned(shutdown.gl_error));
    return ok;
}

static bool texture_layout_tests() {
    using namespace d3d9_gl;
    TextureUpload plan;
    std::vector<uint8_t> packed;
    const uint8_t rows[] = {1, 2, 3, 4, 5, 6, 7, 8, 99, 99, 99, 99, 9, 10, 11, 12, 13, 14, 15, 16};
    bool ok =
        prepare_texture(21, 2, 2, 12, rows, sizeof rows, plan, packed) && plan.row_bytes == 8 &&
        plan.rows == 2 && plan.source_bytes == 20 && plan.tight_bytes == 16 && !plan.opaque_alpha &&
        packed == std::vector<uint8_t>({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
    ok &=
        prepare_texture(22, 2, 2, 8, rows, 16, plan, packed) && plan.opaque_alpha && packed.empty();
    ok &= !prepare_texture(21, 2, 2, 12, rows, 19, plan, packed) && plan.tight_bytes == 0 &&
          packed.empty();
    ok &= !describe_texture(21, 2, 2, 7, plan);
    ok &= !describe_texture(21, 0, 2, 8, plan);
    ok &= !describe_texture(0, 2, 2, 8, plan);
    ok &= !describe_texture(21, 2, 3, SIZE_MAX, plan);
    ok &= describe_texture(0x31545844, 5, 7, 24, plan) && plan.compressed && plan.row_bytes == 16 &&
          plan.rows == 2 && plan.tight_bytes == 32 && plan.source_bytes == 40;
    ok &= describe_texture(0x35545844, 1, 1, 16, plan) && plan.compressed && plan.tight_bytes == 16;
    ok &= !describe_texture(0x35545844, 0x7fffffffu, 0x7fffffffu, SIZE_MAX, plan);
    LOG("%s D3D9 texture upload layout tests\n", ok ? "PASS" : "FAIL");
    return ok;
}

static bool texture_draw(const char *name, uint32_t format, int width, int height, size_t pitch,
                         const uint8_t *source, size_t bytes, const uint8_t expected[4],
                         bool cpu_decode = false) {
    d3d9_gl::TextureUpload plan;
    std::vector<uint8_t> packed;
    if (cpu_decode) {
        d3d9_gl::DxtDecode decode;
        if (!d3d9_gl::describe_dxt_decode(format, width, height, pitch, decode) ||
            bytes < decode.source_bytes) {
            LOG("FAIL texture %s decode layout\n", name);
            return false;
        }
        // Synthetic fixture only; the renderer will need its own upload budget.
        packed.resize(decode.rgba_bytes);
        if (!d3d9_gl::decode_dxt_rgba(format, width, height, pitch, source, bytes, packed.data(),
                                      packed.size())) {
            LOG("FAIL texture %s decode\n", name);
            return false;
        }
        pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
        pTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                    packed.data());
    } else {
        if (!d3d9_gl::prepare_texture(format, width, height, pitch, source, bytes, plan, packed)) {
            LOG("FAIL texture %s layout\n", name);
            return false;
        }
        const void *data = packed.empty() ? source : packed.data();
        pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, plan.opaque_alpha ? GL_ONE : GL_ALPHA);
        if (plan.compressed) {
            pCompressedTexImage2D(GL_TEXTURE_2D, 0, plan.internal_format, width, height, 0,
                                  static_cast<GLsizei>(plan.tight_bytes), data);
        } else {
            pTexImage2D(GL_TEXTURE_2D, 0, plan.internal_format, width, height, 0,
                        plan.external_format, plan.type, data);
        }
    }
    GLenum error = pGetError();
    if (error != GL_NO_ERROR) {
        LOG("FAIL texture %s upload gl_error=0x%x\n", name, unsigned(error));
        return false;
    }
    pClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    pDrawElementsInstanced(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 1);
    bool ok = pixel_is(16, 16, expected);
    error = pGetError();
    LOG("%s texture %s gl_error=0x%x\n", ok && error == GL_NO_ERROR ? "PASS" : "FAIL", name,
        unsigned(error));
    return ok && error == GL_NO_ERROR;
}

static bool exercise_d3d9_textures(GLuint instance_buffer) {
    // The existing left-hand quad samples a uniform texture coordinate and
    // white tint, so the readback verifies the upload's channels directly.
    const float white[] = {-0.5f, 0, -0.5f, 1, 1, 1, 1};
    pBindBuffer(GL_ARRAY_BUFFER, instance_buffer);
    pBufferData(GL_ARRAY_BUFFER, sizeof white, white, GL_STATIC_DRAW);
    const uint8_t pitched[] = {1,  2,  3, 4,  5,  6,  7,  8,  99, 99,
                               99, 99, 9, 10, 11, 12, 17, 34, 51, 68};
    const uint8_t rgba[] = {51, 34, 17, 68}, opaque[] = {51, 34, 17, 255};
    bool ok = texture_draw("A8R8G8B8 pitched", 21, 2, 2, 12, pitched, sizeof pitched, rgba);
    ok &= texture_draw("X8R8G8B8 pitched", 22, 2, 2, 12, pitched, sizeof pitched, opaque);

    const bool s3tc = SDL_GL_ExtensionSupported("GL_EXT_texture_compression_s3tc");
    const bool dxt1 = s3tc || SDL_GL_ExtensionSupported("GL_EXT_texture_compression_dxt1");
    const bool dxt3 = s3tc || SDL_GL_ExtensionSupported("GL_ANGLE_texture_compression_dxt3");
    const bool dxt5 = s3tc || SDL_GL_ExtensionSupported("GL_ANGLE_texture_compression_dxt5");
    LOG("native_s3tc dxt1=%d dxt3=%d dxt5=%d\n", dxt1, dxt3, dxt5);
    const uint8_t bc1[] = {0x00, 0xf8, 0, 0, 0, 0, 0, 0};
    const uint8_t bc2[] = {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88,
                           0xe0, 0x07, 0,    0,    0,    0,    0,    0};
    const uint8_t bc3[] = {128, 0, 0, 0, 0, 0, 0, 0, 0x1f, 0x00, 0, 0, 0, 0, 0, 0};
    const uint8_t red[] = {255, 0, 0, 255}, green[] = {0, 255, 0, 136}, blue[] = {0, 0, 255, 128};
    ok &= texture_draw("DXT1 CPU", 0x31545844, 4, 4, 8, bc1, sizeof bc1, red, true);
    ok &= texture_draw("DXT3 CPU", 0x33545844, 4, 4, 16, bc2, sizeof bc2, green, true);
    ok &= texture_draw("DXT5 CPU", 0x35545844, 4, 4, 16, bc3, sizeof bc3, blue, true);
    const uint8_t transparent[] = {0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    const uint8_t clear[] = {0, 0, 0, 0};
    ok &= texture_draw("DXT1 CPU transparent", 0x31545844, 4, 4, 8, transparent, sizeof transparent,
                       clear, true);
    if (dxt1)
        ok &= texture_draw("DXT1", 0x31545844, 4, 4, 8, bc1, sizeof bc1, red);
    else
        LOG("SKIP native DXT1 unsupported (CPU path tested separately)\n");
    if (dxt3)
        ok &= texture_draw("DXT3", 0x33545844, 4, 4, 16, bc2, sizeof bc2, green);
    else
        LOG("SKIP native DXT3 unsupported (CPU path tested separately)\n");
    if (dxt5)
        ok &= texture_draw("DXT5", 0x35545844, 4, 4, 16, bc3, sizeof bc3, blue);
    else
        LOG("SKIP native DXT5 unsupported (CPU path tested separately)\n");
    return ok;
}

static void memory_info(const char *stage) {
    u64 total = 0, used = 0;
    Result a = svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    Result b = svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    LOG("memory %s total=%llu used=%llu rc=%08x/%08x\n", stage, (unsigned long long)total,
        (unsigned long long)used, unsigned(a), unsigned(b));
}

// The adapter uses the same loaded entrypoints as the established probe.
struct StateGl {
    decltype(pEnable) Enable = pEnable;
    decltype(pDisable) Disable = pDisable;
    decltype(pDepthMask) DepthMask = pDepthMask;
    decltype(pDepthFunc) DepthFunc = pDepthFunc;
    decltype(pFrontFace) FrontFace = pFrontFace;
    decltype(pCullFace) CullFace = pCullFace;
    decltype(pBlendFuncSeparate) BlendFuncSeparate = pBlendFuncSeparate;
    decltype(pBlendEquationSeparate) BlendEquationSeparate = pBlendEquationSeparate;
    decltype(pBlendColor) BlendColor = pBlendColor;
    decltype(pStencilFuncSeparate) StencilFuncSeparate = pStencilFuncSeparate;
    decltype(pStencilOpSeparate) StencilOpSeparate = pStencilOpSeparate;
    decltype(pStencilMaskSeparate) StencilMaskSeparate = pStencilMaskSeparate;
    decltype(pColorMaski) ColorMaski = pColorMaski;
};

static bool exercise_render_states(GLuint instances_buffer) {
    using d3d9_gl::RenderState;
    StateGl gl;
    GLint max_buffers = 0;
    pGetIntegerv(GL_MAX_DRAW_BUFFERS, &max_buffers);
    if (max_buffers < 4)
        return false;
    bool ok = true;
    const auto apply = [&](const RenderState &state, bool guest_cw_is_gl_cw = false) {
        d3d9_gl::apply_draw_state(gl, state.plan(guest_cw_is_gl_cw));
        const GLenum error = pGetError();
        if (error != GL_NO_ERROR)
            LOG("FAIL state application gl_error=%x\n", unsigned(error));
        ok &= error == GL_NO_ERROR;
    };
    const auto set = [&](RenderState &state, uint32_t rs, uint32_t value) {
        if (!state.set(rs, value)) {
            LOG("FAIL render state %u=%u rejected\n", unsigned(rs), unsigned(value));
            ok = false;
        }
    };
    const auto draw = [&](float z, float r, float g, float b, float a) {
        const float instance[] = {-0.5f, 0, z, r, g, b, a};
        pBindBuffer(GL_ARRAY_BUFFER, instances_buffer);
        pBufferData(GL_ARRAY_BUFFER, sizeof instance, instance, GL_STATIC_DRAW);
        pDrawElementsInstanced(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 1);
    };
    const auto pixel = [&](const char *name, const uint8_t expected[4]) {
        const bool passed = pixel_is(16, 16, expected);
        const GLenum error = pGetError();
        LOG("%s render_state %s gl_error=%x\n", passed && error == GL_NO_ERROR ? "PASS" : "FAIL",
            name, unsigned(error));
        ok &= passed && error == GL_NO_ERROR;
    };
    const uint8_t white[] = {255, 255, 255, 255}, black[] = {0, 0, 0, 255};
    const uint8_t red[] = {255, 0, 0, 255}, green[] = {0, 255, 0, 255};
    const uint8_t half_red[] = {128, 0, 0, 128}, masked[] = {255, 0, 0, 255};
    pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
    pTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);

    RenderState baseline(false);
    set(baseline, 22, 1); // no cull
    const auto clear = [&]() {
        apply(baseline);
        pClearColor(0, 0, 0, 1);
        pClearStencil(0);
        pClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    };

    clear();
    RenderState state = baseline;
    set(state, 27, 1); // alpha blending
    set(state, 19, 5);
    set(state, 20, 6); // src alpha, inverse src alpha
    set(state, 206, 1);
    set(state, 207, 2);
    set(state, 208, 1); // alpha: source only
    apply(state);
    draw(0, 1, 0, 0, 0.5f);
    pixel("separate-alpha-blend", half_red);

    clear();
    state = baseline;
    set(state, 168, 1); // only red writable
    apply(state);
    draw(0, 1, 1, 1, 0);
    pixel("color-write-mask", masked);

    clear();
    state = baseline;
    set(state, 7, 1);
    set(state, 14, 0);
    set(state, 23, 2);
    apply(state);
    draw(-0.5f, 1, 0, 0, 1);
    set(state, 14, 1);
    apply(state);
    draw(0.5f, 0, 1, 0, 1); // first draw did not write depth
    pixel("depth-write-disabled", green);
    draw(0.75f, 1, 0, 0, 1);
    pixel("depth-test-after-write", green);

    clear();
    state = baseline;
    set(state, 22, 2); // cull guest CW; GL quad is CCW
    apply(state, false);
    draw(0, 1, 0, 0, 1);
    pixel("cull-guest-cw", black);
    apply(state, true);
    draw(0, 1, 0, 0, 1);
    pixel("cull-orientation-flip", red);

    clear();
    state = baseline;
    set(state, 52, 1);
    set(state, 57, 7);
    set(state, 55, 3); // replace stencil on pass
    set(state, 168, 0);
    apply(state);
    draw(0, 1, 0, 0, 1);
    pixel("stencil-write-no-color", black);
    set(state, 168, 15);
    set(state, 55, 1);
    set(state, 56, 3); // keep/equal
    set(state, 57, 8);
    apply(state);
    draw(0, 1, 0, 0, 1);
    pixel("stencil-reject", black);
    set(state, 57, 7);
    apply(state);
    draw(0, 0, 1, 0, 1);
    pixel("stencil-accept", green);
    // Flip which stencil face is selected for the same CCW quad.
    set(state, 185, 1);
    set(state, 189, 1); // CCW face NEVER
    apply(state, true);
    draw(0, 1, 0, 0, 1);
    pixel("two-sided-stencil-back-reject", green);
    apply(state, false);
    draw(0, 1, 0, 0, 1);
    pixel("two-sided-stencil-front-accept", red);

    clear();
    state = baseline;
    set(state, 174, 1);
    pScissor(32, 0, 32, 32);
    apply(state);
    draw(0, 1, 0, 0, 1);
    pixel("scissor-reject", black);
    apply(baseline);
    draw(0, 1, 0, 0, 1);
    pixel("scissor-disabled", red);

    // Restore the original depth/instancing fixture's draw state.
    set(baseline, 7, 1);
    set(baseline, 23, 2);
    apply(baseline);
    return ok;
}

#include "resource_fixture.h"

static bool exercise(SDL_Window *window) {
    if (!load_gl())
        return false;
    d3d9_gl::RenderTargetApi render_target_api{};
    std::string render_target_error;
    if (!d3d9_gl::load_render_target_api(resolve_render_target_proc, nullptr, render_target_api,
                                         render_target_error)) {
        LOG("FAIL GL render-target API load: %s\n", render_target_error.c_str());
        return false;
    }
    d3d9_gl::RenderTarget render_target(render_target_api);
    const auto str = [](GLenum name) {
        const auto *value = pGetString(name);
        return value ? reinterpret_cast<const char *>(value) : "(unavailable)";
    };
    LOG("vendor=%s renderer=%s version=%s GLSL=%s\n", str(GL_VENDOR), str(GL_RENDERER),
        str(GL_VERSION), str(GL_SHADING_LANGUAGE_VERSION));
    GLint major = 0, minor = 0;
    pGetIntegerv(GL_MAJOR_VERSION, &major);
    pGetIntegerv(GL_MINOR_VERSION, &minor);
    if (major < 3 || (major == 3 && minor < 3)) {
        LOG("FAIL OpenGL 3.3 core required\n");
        return false;
    }
    if (major < 4 || (major == 4 && minor < 3)) {
        LOG("FAIL OpenGL 4.3 core required for the D3D9 GLSL backend\n");
        return false;
    }
    if (!program_cache_tests() || pGetError() != GL_NO_ERROR) {
        LOG("FAIL GL program cache fixture left a GL error\n");
        return false;
    }
    if (!shader_uniform_buffer_tests() || pGetError() != GL_NO_ERROR) {
        LOG("FAIL D3D9 GL uniform block fixture left a GL error\n");
        return false;
    }
    for (GLenum cap : {GL_MAX_TEXTURE_SIZE, GL_MAX_VERTEX_ATTRIBS, GL_MAX_UNIFORM_BLOCK_SIZE,
                       GL_MAX_TEXTURE_IMAGE_UNITS, GL_MAX_DRAW_BUFFERS, GL_MAX_SAMPLES}) {
        GLint value = 0;
        pGetIntegerv(cap, &value);
        LOG("limit 0x%x=%d\n", unsigned(cap), value);
    }
    if (major > 4 || (major == 4 && minor >= 1) ||
        SDL_GL_ExtensionSupported("GL_ARB_get_program_binary")) {
        GLint formats = 0;
        pGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
        LOG("program_binary_formats=%d\n", formats);
    } else {
        LOG("program_binary_formats=unsupported\n");
    }
    const char *vertex = R"GLSL(#version 330 core
layout(location=0) in vec2 position;
layout(location=1) in vec3 offset;
layout(location=2) in vec4 color;
out vec4 tint;
void main() {
    gl_Position=vec4(position+offset.xy,offset.z,1.0);
    tint=color;
}
)GLSL";
    const char *fragment = R"GLSL(#version 330 core
in vec4 tint;
uniform sampler2D image;
out vec4 result;
void main() { result=tint*texture(image,vec2(0.75)); }
)GLSL";
    GLuint vs = compile_shader(GL_VERTEX_SHADER, vertex);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fragment);
    if (!vs || !fs)
        return false;
    GLuint program = pCreateProgram();
    pAttachShader(program, vs);
    pAttachShader(program, fs);
    uint64_t start = SDL_GetPerformanceCounter();
    pLinkProgram(program);
    GLint linked = 0;
    pGetProgramiv(program, GL_LINK_STATUS, &linked);
    char message[2048]{};
    pGetProgramInfoLog(program, sizeof message, nullptr, message);
    LOG("link ok=%d ms=%.3f log=%s\n", linked, elapsed_ms(start), message);
    if (!linked)
        return false;

    constexpr int width = 64, height = 32;
    GLuint image = 0;
    const auto target_result = render_target.create(width, height, 21, 75);
    LOG("d3d9_render_target_create=%u size=%dx%d\n", unsigned(target_result), width, height);
    if (target_result != d3d9_gl::RenderTargetStatus::ok ||
        render_target.bind() != d3d9_gl::RenderTargetStatus::ok)
        return false;
    if (render_target.set_viewport(0, 0, width, height, 0.f, 1.f) !=
            d3d9_gl::RenderTargetStatus::ok ||
        render_target.set_scissor(3, 4, 19, 21, true) != d3d9_gl::RenderTargetStatus::ok ||
        render_target.set_scissor(3, 4, 19, 21, false) != d3d9_gl::RenderTargetStatus::ok)
        return false;
    GLuint mrt_texture = 0;
    pGenTextures(1, &mrt_texture);
    pBindTexture(GL_TEXTURE_2D, mrt_texture);
    pTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    if (render_target.attach_color(1, mrt_texture, width, height, 21) !=
            d3d9_gl::RenderTargetStatus::ok ||
        render_target.clear(1, 0xff336699, 1.f, 0, 0xf, true, 0xff) !=
            d3d9_gl::RenderTargetStatus::ok)
        return false;
    pReadBuffer(GL_COLOR_ATTACHMENT1);
    const uint8_t mrt_expected[] = {0x33, 0x66, 0x99, 0xff};
    if (!pixel_is(0, 0, mrt_expected) ||
        render_target.attach_color(1, 0, width, height, 21) != d3d9_gl::RenderTargetStatus::ok ||
        render_target.bind() != d3d9_gl::RenderTargetStatus::ok)
        return false;
    pReadBuffer(GL_COLOR_ATTACHMENT0);
    pDeleteTextures(1, &mrt_texture);
    LOG("PASS D3D9 GL RenderTarget viewport/scissor/MRT color readback\n");

    pActiveTexture(GL_TEXTURE0);
    pGenTextures(1, &image);
    pBindTexture(GL_TEXTURE_2D, image);
    const uint8_t texel[4] = {128, 255, 255, 255};
    pTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const float vertices[] = {-0.35f, -0.6f, 0.35f, -0.6f, 0.35f, 0.6f, -0.35f, 0.6f};
    const uint16_t indices[] = {0, 1, 2, 0, 2, 3};
    // Left red, right green, then a blue instance behind red. Depth must hide blue.
    const float instances[][7] = {
        {-0.5f, 0, -0.5f, 1, 0, 0, 1}, {0.5f, 0, -0.5f, 0, 1, 0, 1}, {-0.5f, 0, 0.5f, 0, 0, 1, 1}};
    GLuint vao = 0, buffers[3]{};
    pGenVertexArrays(1, &vao);
    pBindVertexArray(vao);
    pGenBuffers(3, buffers);
    pBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    pBufferData(GL_ARRAY_BUFFER, sizeof vertices, vertices, GL_STATIC_DRAW);
    pEnableVertexAttribArray(0);
    pVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    pBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    pBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof indices, indices, GL_STATIC_DRAW);
    pBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
    pBufferData(GL_ARRAY_BUFFER, sizeof instances, instances, GL_STATIC_DRAW);
    pEnableVertexAttribArray(1);
    pVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 7 * sizeof(float), nullptr);
    pVertexAttribDivisor(1, 1);
    pEnableVertexAttribArray(2);
    pVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 7 * sizeof(float),
                         reinterpret_cast<const void *>(3 * sizeof(float)));
    pVertexAttribDivisor(2, 1);
    pUseProgram(program);
    GLint sampler = pGetUniformLocation(program, "image");
    if (sampler < 0)
        return false;
    pUniform1i(sampler, 0);
    if (render_target.set_viewport(0, 0, width, height, 0.f, 1.f) !=
        d3d9_gl::RenderTargetStatus::ok)
        return false;
    if (render_target.clear(7, 0xff000000, 1.f, 0, 0xf, true, 0xff) !=
        d3d9_gl::RenderTargetStatus::ok)
        return false;
    pEnable(GL_DEPTH_TEST);
    pDepthFunc(GL_LESS);
    start = SDL_GetPerformanceCounter();
    pDrawElementsInstanced(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 3);
    const uint8_t red[] = {128, 0, 0, 255}, green[] = {0, 255, 0, 255}, black[] = {0, 0, 0, 255};
    bool left = pixel_is(16, 16, red), right = pixel_is(48, 16, green),
         background = pixel_is(0, 0, black);
    LOG("draw+readback_ms=%.3f (smoke only)\n", elapsed_ms(start));
    GLenum error = pGetError();
    LOG("gl_error=0x%x\n", unsigned(error));
    if (!left || !right || !background || error != GL_NO_ERROR)
        return false;
    // Preserve the original instancing/depth smoke result, then run the
    // D3D9-specific upload path. Restore the original image before blitting.
    if (!exercise_d3d9_textures(buffers[2]) || !exercise_render_states(buffers[2]))
        return false;
    if (!exercise_resource_fixture())
        return false;
    if (!buffer_arena_tests())
        return false;
    if (pGetError() != GL_NO_ERROR) {
        LOG("FAIL resource fixture cleanup GL error\n");
        return false;
    }
    // Resource fixture owns its own VAO, buffers, shader and texture units.
    pActiveTexture(GL_TEXTURE0);
    pBindTexture(GL_TEXTURE_2D, image);
    pBindVertexArray(vao);
    pUseProgram(program);
    pEnable(GL_DEPTH_TEST);
    pDepthFunc(GL_LESS);
    pTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
    pTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    pBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
    pBufferData(GL_ARRAY_BUFFER, sizeof instances, instances, GL_STATIC_DRAW);
    if (render_target.bind() != d3d9_gl::RenderTargetStatus::ok ||
        render_target.clear(3, 0xff000000, 1.f, 0, 0xf, true, 0xff) !=
            d3d9_gl::RenderTargetStatus::ok)
        return false;
    pDrawElementsInstanced(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 3);
    if (pGetError() != GL_NO_ERROR)
        return false;
    memory_info("after-draw");
    int w = 0, h = 0;
    SDL_GL_GetDrawableSize(window, &w, &h);
    if (w <= 0 || h <= 0)
        return false;
    if (render_target.blit_to_default(static_cast<uint32_t>(w), static_cast<uint32_t>(h)) !=
        d3d9_gl::RenderTargetStatus::ok)
        return false;
    error = pGetError();
    LOG("blit_error=0x%x drawable=%dx%d\n", unsigned(error), w, h);
    if (error != GL_NO_ERROR)
        return false;
    SDL_GL_SwapWindow(window);
    LOG("PASS swap submitted (visual confirmation still required)\n");
    start = SDL_GetPerformanceCounter();
    while (appletMainLoop() && elapsed_ms(start) < 8000) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT)
                return true;
        }
        SDL_Delay(16);
    }
    return true;
}

int main() {
    constexpr const char *directory = "sdmc:/switch/recomp-probe";
    mkdir(directory, 0700);
    report = std::fopen("sdmc:/switch/recomp-probe/graphics-v19-latest.txt", "w");
    if (!report)
        return 1;
    AppletType mode = appletGetAppletType();
    LOG("recomp Switch OpenGL probe v19 applet_type=%d\n", int(mode));
    if (mode != AppletType_Application && mode != AppletType_SystemApplication) {
        LOG("SKIP application mode required\n");
        std::fclose(report);
        return 2;
    }
    const bool decode_ok = d3d9_gl::dxt_decode_selftest();
    LOG("%s CPU DXT decoder selftest\n", decode_ok ? "PASS" : "FAIL");
    const bool layout_ok = texture_layout_tests();
    if (!decode_ok || !layout_ok) {
        LOG("result=FAIL (CPU tests before SDL)\n");
        std::fclose(report);
        return 1;
    }
    memory_info("before-sdl");
    SDL_SetMainReady();
    SDL_Window *window = nullptr;
    SDL_GLContext context = nullptr;
    bool ok = false;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) == 0) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        window =
            SDL_CreateWindow("Recomp OpenGL probe", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             1280, 720, SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN);
        if (window)
            context = SDL_GL_CreateContext(window);
        if (context && SDL_GL_MakeCurrent(window, context) == 0) {
            memory_info("after-context");
            ok = exercise(window);
        } else {
            LOG("FAIL SDL window/context: %s\n", SDL_GetError());
        }
    } else {
        LOG("FAIL SDL_Init: %s\n", SDL_GetError());
    }
    if (context)
        SDL_GL_DeleteContext(context);
    if (window)
        SDL_DestroyWindow(window);
    SDL_Quit();
    memory_info("after-sdl-quit");
    LOG("result=%s\n", ok ? "PASS" : "FAIL");
    std::fclose(report);
    return ok ? 0 : 1;
}
