#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

#include "../gl_program_cache.h"
#include "../gl_shader_diagnostics.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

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

    int result = 0;
    {
        d3d9_gl::ProgramCache cache(api, 2);
        const std::string translated_vertex_sm2 = read_source("d3d9_vs2_passthrough.glsl");
        const std::string translated_vertex_sm3 = read_source("d3d9_vs3_passthrough.glsl");
        const std::string translated_pixel_sm2 = read_source("d3d9_ps2_mov_constant.glsl");
        const std::string translated_pixel_sm3 = read_source("d3d9_ps3_mov_constant.glsl");
        if (translated_vertex_sm2.empty() || translated_vertex_sm3.empty() ||
            translated_pixel_sm2.empty() || translated_pixel_sm3.empty()) {
            std::fprintf(stderr, "D3D9 GLSL translation fixtures could not be read\n");
            result = 6;
        } else {
            const auto translated_sm2 =
                cache.get_or_create(translated_vertex_sm2, translated_pixel_sm2);
            const auto translated_sm3 =
                cache.get_or_create(translated_vertex_sm3, translated_pixel_sm3);
            if (!translated_sm2 || !translated_sm3) {
                const auto &error = translated_sm2 ? translated_sm3.error : translated_sm2.error;
                std::fprintf(stderr, "D3D9 SM2/SM3-translated GLSL failed to compile: %s\n",
                             error.c_str());
                result = 6;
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
