#include "cursor_overlay.h"

#include "../../runtime/win32.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

// clang-format off
#define CURSOR_GL_FUNCTIONS(X) \
    X(glGetIntegerv) \
    X(glGetBooleanv) \
    X(glIsEnabled) \
    X(glEnable) \
    X(glDisable) \
    X(glViewport) \
    X(glColorMask) \
    X(glDrawArrays) \
    X(glGenTextures) \
    X(glBindTexture) \
    X(glTexParameteri) \
    X(glTexImage2D) \
    X(glPixelStorei) \
    X(glPolygonMode)
// clang-format on

struct CursorGl {
#define DECLARE(name)                                                                              \
    using name##Proc = decltype(&::name);                                                          \
    name##Proc name = nullptr;
    CURSOR_GL_FUNCTIONS(DECLARE)
#undef DECLARE
    PFNGLCREATESHADERPROC create_shader = nullptr;
    PFNGLSHADERSOURCEPROC shader_source = nullptr;
    PFNGLCOMPILESHADERPROC compile_shader = nullptr;
    PFNGLGETSHADERIVPROC get_shader_iv = nullptr;
    PFNGLDELETESHADERPROC delete_shader = nullptr;
    PFNGLCREATEPROGRAMPROC create_program = nullptr;
    PFNGLATTACHSHADERPROC attach_shader = nullptr;
    PFNGLLINKPROGRAMPROC link_program = nullptr;
    PFNGLGETPROGRAMIVPROC get_program_iv = nullptr;
    PFNGLUSEPROGRAMPROC use_program = nullptr;
    PFNGLGETUNIFORMLOCATIONPROC get_uniform_location = nullptr;
    PFNGLUNIFORM4FPROC uniform4f = nullptr;
    PFNGLUNIFORM1IPROC uniform1i = nullptr;
    PFNGLGENVERTEXARRAYSPROC gen_vertex_arrays = nullptr;
    PFNGLBINDVERTEXARRAYPROC bind_vertex_array = nullptr;
    PFNGLACTIVETEXTUREPROC active_texture = nullptr;
    PFNGLBINDFRAMEBUFFERPROC bind_framebuffer = nullptr;
    PFNGLBLENDFUNCSEPARATEPROC blend_func = nullptr;
    PFNGLBLENDEQUATIONSEPARATEPROC blend_equation = nullptr;
    PFNGLBINDBUFFERPROC bind_buffer = nullptr;
    PFNGLBINDSAMPLERPROC bind_sampler = nullptr;

    bool load() {
#define LOAD(name)                                                                                 \
    name = reinterpret_cast<decltype(name)>(SDL_GL_GetProcAddress(#name));                         \
    if (!name)                                                                                     \
        return false;
        CURSOR_GL_FUNCTIONS(LOAD)
#undef LOAD
#define LOAD_MEMBER(member, name)                                                                  \
    member = reinterpret_cast<decltype(member)>(SDL_GL_GetProcAddress(name));                      \
    if (!member)                                                                                   \
    return false
        LOAD_MEMBER(create_shader, "glCreateShader");
        LOAD_MEMBER(shader_source, "glShaderSource");
        LOAD_MEMBER(compile_shader, "glCompileShader");
        LOAD_MEMBER(get_shader_iv, "glGetShaderiv");
        LOAD_MEMBER(delete_shader, "glDeleteShader");
        LOAD_MEMBER(create_program, "glCreateProgram");
        LOAD_MEMBER(attach_shader, "glAttachShader");
        LOAD_MEMBER(link_program, "glLinkProgram");
        LOAD_MEMBER(get_program_iv, "glGetProgramiv");
        LOAD_MEMBER(use_program, "glUseProgram");
        LOAD_MEMBER(get_uniform_location, "glGetUniformLocation");
        LOAD_MEMBER(uniform4f, "glUniform4f");
        LOAD_MEMBER(uniform1i, "glUniform1i");
        LOAD_MEMBER(gen_vertex_arrays, "glGenVertexArrays");
        LOAD_MEMBER(bind_vertex_array, "glBindVertexArray");
        LOAD_MEMBER(active_texture, "glActiveTexture");
        LOAD_MEMBER(bind_framebuffer, "glBindFramebuffer");
        LOAD_MEMBER(blend_func, "glBlendFuncSeparate");
        LOAD_MEMBER(blend_equation, "glBlendEquationSeparate");
        LOAD_MEMBER(bind_buffer, "glBindBuffer");
        LOAD_MEMBER(bind_sampler, "glBindSampler");
#undef LOAD_MEMBER
        return true;
    }
};

CursorGl gl;
GLuint program = 0, vao = 0, texture = 0;
GLint rect_location = -1;
bool attempted = false;
HostCursor cursor;
uint64_t revision = 0;
uint32_t started = 0;
size_t uploaded_step = SIZE_MAX;
bool uploaded_fallback = false;

GLuint compile(GLenum type, const char *source) {
    GLuint shader = gl.create_shader(type);
    if (!shader)
        return 0;
    gl.shader_source(shader, 1, &source, nullptr);
    gl.compile_shader(shader);
    GLint ok = 0;
    gl.get_shader_iv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        gl.delete_shader(shader);
        return 0;
    }
    return shader;
}

bool initialize() {
    if (attempted)
        return program != 0;
    attempted = true;
    if (!gl.load()) {
        std::fprintf(stderr, "[switch-cursor] GL entry point unavailable\n");
        return false;
    }
    const char *vs = R"(#version 430 core
uniform vec4 rect;
out vec2 uv;
void main() {
    uv = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    gl_Position = vec4(mix(rect.xy, rect.zw, uv), 0.0, 1.0);
})";
    const char *fs = R"(#version 430 core
uniform sampler2D image;
in vec2 uv;
out vec4 color;
void main() { color = texture(image, uv); }
)";
    GLuint vert = compile(GL_VERTEX_SHADER, vs), frag = compile(GL_FRAGMENT_SHADER, fs);
    if (vert && frag) {
        GLuint candidate = gl.create_program();
        if (candidate) {
            gl.attach_shader(candidate, vert);
            gl.attach_shader(candidate, frag);
            gl.link_program(candidate);
            GLint ok = 0;
            gl.get_program_iv(candidate, GL_LINK_STATUS, &ok);
            if (ok) {
                program = candidate;
                rect_location = gl.get_uniform_location(program, "rect");
            } else {
                auto delete_program = reinterpret_cast<PFNGLDELETEPROGRAMPROC>(
                    SDL_GL_GetProcAddress("glDeleteProgram"));
                if (delete_program)
                    delete_program(candidate);
            }
        }
    }
    if (vert)
        gl.delete_shader(vert);
    if (frag)
        gl.delete_shader(frag);
    if (!program) {
        std::fprintf(stderr, "[switch-cursor] shader initialization failed\n");
        return false;
    }
    gl.gen_vertex_arrays(1, &vao);
    gl.glGenTextures(1, &texture);
    return vao && texture;
}

void fallback_pixels(std::vector<uint8_t> &pixels) {
    constexpr int w = 16, h = 22;
    pixels.assign(w * h * 4, 0);
    for (int y = 0; y < h; ++y) {
        const int right = y < 15 ? std::min(y / 2 + 1, 8) : 0;
        for (int x = 0; x < w; ++x) {
            bool arrow = y < 15 && x <= right;
            bool stem = y >= 11 && y < 21 && x >= 4 + (y - 11) / 3 && x <= 6 + (y - 11) / 3;
            if (!arrow && !stem)
                continue;
            bool border = x == 0 || y == 0 || (arrow && x == right) ||
                          (stem && (x == 4 + (y - 11) / 3 || x == 6 + (y - 11) / 3 || y == 20)) ||
                          y == 14;
            size_t i = size_t(y * w + x) * 4;
            pixels[i] = pixels[i + 1] = pixels[i + 2] = border ? 0 : 255;
            pixels[i + 3] = 255;
        }
    }
}

} // namespace

void switch_draw_cursor(void *window, double x, double y, int width, int height,
                        bool pointer_used) {
    if (!window || width <= 0 || height <= 0)
        return;
    if (host_cursor_snapshot(&revision, &cursor)) {
        started = SDL_GetTicks();
        uploaded_step = SIZE_MAX;
    }
    if (!cursor.visible && (cursor.handle || !pointer_used || !host_cursor_visible()))
        return;
    if (!cursor.handle && !pointer_used)
        return;
    if (!initialize() || !vao || !texture)
        return;

    int dw = 0, dh = 0;
    SDL_GL_GetDrawableSize(static_cast<SDL_Window *>(window), &dw, &dh);
    if (dw <= 0 || dh <= 0)
        return;
    size_t step = 0;
    const HostCursorFrame *frame = nullptr;
    if (cursor.visible && !cursor.frames.empty() && !cursor.sequence.empty() &&
        cursor.rates.size() == cursor.sequence.size()) {
        uint64_t total = 0;
        for (auto rate : cursor.rates)
            total += rate;
        if (total) {
            uint64_t tick = (uint64_t(SDL_GetTicks() - started) * 60 / 1000) % total;
            while (step + 1 < cursor.rates.size() && tick >= cursor.rates[step])
                tick -= cursor.rates[step++];
        }
        if (cursor.sequence[step] < cursor.frames.size())
            frame = &cursor.frames[cursor.sequence[step]];
    }
    const bool fallback = !frame;
    const int fw = frame ? frame->width : 16, fh = frame ? frame->height : 22;
    const int hx = frame ? frame->hot_x : 0, hy = frame ? frame->hot_y : 0;
    if (fw <= 0 || fh <= 0 || (frame && frame->pixels.size() != size_t(fw) * fh))
        return;

    GLint old_program, old_vao, old_active, old_texture, old_sampler, old_fbo, viewport[4];
    GLint src_rgb, dst_rgb, src_a, dst_a, eq_rgb, eq_a, unpack_buffer, unpack_alignment;
    GLint polygon[2];
    GLboolean mask[4];
    gl.glGetIntegerv(GL_CURRENT_PROGRAM, &old_program);
    gl.glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &old_vao);
    gl.glGetIntegerv(GL_ACTIVE_TEXTURE, &old_active);
    gl.active_texture(GL_TEXTURE0);
    gl.glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);
    gl.glGetIntegerv(GL_SAMPLER_BINDING, &old_sampler);
    gl.glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_fbo);
    gl.glGetIntegerv(GL_VIEWPORT, viewport);
    gl.glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
    gl.glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
    gl.glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_a);
    gl.glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_a);
    gl.glGetIntegerv(GL_BLEND_EQUATION_RGB, &eq_rgb);
    gl.glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eq_a);
    gl.glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer);
    gl.glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack_alignment);
    gl.glGetIntegerv(GL_POLYGON_MODE, polygon);
    gl.glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    const GLenum caps[] = {GL_BLEND,     GL_DEPTH_TEST,       GL_STENCIL_TEST,      GL_SCISSOR_TEST,
                           GL_CULL_FACE, GL_FRAMEBUFFER_SRGB, GL_RASTERIZER_DISCARD};
    GLboolean enabled[sizeof(caps) / sizeof(caps[0])];
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i) {
        enabled[i] = gl.glIsEnabled(caps[i]);
        gl.glDisable(caps[i]);
    }

    gl.bind_framebuffer(GL_DRAW_FRAMEBUFFER, 0);
    gl.glViewport(0, 0, dw, dh);
    gl.glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    gl.glEnable(GL_BLEND);
    gl.blend_equation(GL_FUNC_ADD, GL_FUNC_ADD);
    gl.blend_func(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl.use_program(program);
    gl.bind_vertex_array(vao);
    gl.bind_sampler(0, 0);
    gl.glBindTexture(GL_TEXTURE_2D, texture);
    if (uploaded_step != step || uploaded_fallback != fallback) {
        std::vector<uint8_t> pixels;
        if (fallback) {
            fallback_pixels(pixels);
        } else {
            pixels.reserve(frame->pixels.size() * 4);
            for (uint32_t p : frame->pixels) {
                pixels.push_back(uint8_t(p >> 16));
                pixels.push_back(uint8_t(p >> 8));
                pixels.push_back(uint8_t(p));
                pixels.push_back(uint8_t(p >> 24));
            }
        }
        gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, 0);
        gl.glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl.glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fw, fh, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                        pixels.data());
        uploaded_step = step;
        uploaded_fallback = fallback;
    }
    const float left = float((x - hx) * 2 / width - 1);
    const float top = float(1 - (y - hy) * 2 / height);
    gl.uniform4f(rect_location, left, top, left + float(2.0 * fw / width),
                 top - float(2.0 * fh / height));
    gl.uniform1i(gl.get_uniform_location(program, "image"), 0);
    gl.glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, unpack_buffer);
    gl.glPixelStorei(GL_UNPACK_ALIGNMENT, unpack_alignment);
    gl.glBindTexture(GL_TEXTURE_2D, old_texture);
    gl.bind_sampler(0, old_sampler);
    gl.active_texture(old_active);
    gl.bind_vertex_array(old_vao);
    gl.use_program(old_program);
    gl.bind_framebuffer(GL_DRAW_FRAMEBUFFER, old_fbo);
    gl.glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    gl.glColorMask(mask[0], mask[1], mask[2], mask[3]);
    gl.glPolygonMode(GL_FRONT_AND_BACK, polygon[0]);
    gl.blend_func(src_rgb, dst_rgb, src_a, dst_a);
    gl.blend_equation(eq_rgb, eq_a);
    for (size_t i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i)
        if (enabled[i])
            gl.glEnable(caps[i]);
}
