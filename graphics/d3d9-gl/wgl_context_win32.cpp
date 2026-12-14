#include "wgl_context.h"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

#include <cassert>
#include <cstdint>
#include <memory>

namespace d3d9_gl {
namespace {

using CreateContextAttribs = HGLRC(WINAPI *)(HDC, HGLRC, const int *);
using GetInteger = void(APIENTRY *)(GLenum, GLint *);

constexpr int wgl_context_major_version = 0x2091;
constexpr int wgl_context_minor_version = 0x2092;
constexpr int wgl_context_profile_mask = 0x9126;
constexpr int wgl_context_core_profile_bit = 0x00000001;
constexpr GLenum gl_major_version = 0x821b;
constexpr GLenum gl_minor_version = 0x821c;

LRESULT CALLBACK context_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcW(window, message, wparam, lparam);
}

PROC load_proc(const char *name) {
    PROC proc = wglGetProcAddress(name);
    if (!proc || proc == reinterpret_cast<PROC>(1) || proc == reinterpret_cast<PROC>(2) ||
        proc == reinterpret_cast<PROC>(3) || proc == reinterpret_cast<PROC>(-1)) {
        const HMODULE module = GetModuleHandleW(L"opengl32.dll");
        proc = module ? GetProcAddress(module, name) : nullptr;
    }
    return proc;
}

std::string win32_error(const char *operation) {
    return std::string(operation) + " failed (Win32 error " + std::to_string(GetLastError()) + ")";
}

} // namespace

std::unique_ptr<GlContext> create_platform_gl_context() {
    return std::make_unique<WglContext>();
}

WglContext::~WglContext() {
    std::string error;
    const bool destroyed = destroy(error);
    assert(destroyed && "WGL context must be destroyed on its owner thread");
    (void)destroyed;
}

bool WglContext::initialize(uint32_t width, uint32_t height, std::string &error) {
    (void)width;
    (void)height;
    if (rendering_context_) {
        error = "WGL context is already initialized";
        return false;
    }

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW window_class{};
    window_class.style = CS_OWNDC;
    window_class.lpfnWndProc = context_window_proc;
    window_class.hInstance = instance;
    window_class.lpszClassName = L"RecompD3d9GlContext";
    if (!RegisterClassW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = win32_error("RegisterClassW");
        return false;
    }

    HWND window = CreateWindowExW(0, window_class.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr,
                                  nullptr, instance, nullptr);
    if (!window) {
        error = win32_error("CreateWindowExW");
        return false;
    }
    HDC dc = GetDC(window);
    if (!dc) {
        error = win32_error("GetDC");
        DestroyWindow(window);
        return false;
    }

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
    if (!format || !SetPixelFormat(dc, format, &descriptor)) {
        error = win32_error("SetPixelFormat");
        ReleaseDC(window, dc);
        DestroyWindow(window);
        return false;
    }

    HGLRC bootstrap = wglCreateContext(dc);
    if (!bootstrap || !wglMakeCurrent(dc, bootstrap)) {
        error = win32_error("wglCreateContext/wglMakeCurrent");
        if (bootstrap)
            wglDeleteContext(bootstrap);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        return false;
    }
    const auto create_context =
        reinterpret_cast<CreateContextAttribs>(load_proc("wglCreateContextAttribsARB"));
    if (!create_context) {
        error = "WGL_ARB_create_context is unavailable";
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(bootstrap);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        return false;
    }

    constexpr int attributes[] = {
        wgl_context_major_version,    4, wgl_context_minor_version, 3, wgl_context_profile_mask,
        wgl_context_core_profile_bit, 0};
    HGLRC context = create_context(dc, nullptr, attributes);
    if (!context || !wglMakeCurrent(dc, context)) {
        error = win32_error("OpenGL 4.3 core context creation");
        if (context)
            wglDeleteContext(context);
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(bootstrap);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        return false;
    }
    wglDeleteContext(bootstrap);

    GLint major = 0, minor = 0;
    const auto get_integer = reinterpret_cast<GetInteger>(load_proc("glGetIntegerv"));
    if (!get_integer) {
        error = "glGetIntegerv is unavailable";
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(context);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        return false;
    }
    get_integer(gl_major_version, &major);
    get_integer(gl_minor_version, &minor);
    if (major < 4 || (major == 4 && minor < 3)) {
        error = "OpenGL 4.3 core is required; the driver created " + std::to_string(major) + "." +
                std::to_string(minor);
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(context);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        return false;
    }

    window_ = window;
    device_context_ = dc;
    rendering_context_ = context;
    owner_thread_ = std::this_thread::get_id();
    return true;
}

bool WglContext::make_current(std::string &error) {
    if (!rendering_context_) {
        error = "WGL context is not initialized";
        return false;
    }
    if (owner_thread_ != std::thread::id{} && owner_thread_ != std::this_thread::get_id()) {
        error = "WGL context is current on another thread";
        return false;
    }
    if (wglGetCurrentContext() == static_cast<HGLRC>(rendering_context_))
        return true;
    if (!wglMakeCurrent(static_cast<HDC>(device_context_),
                        static_cast<HGLRC>(rendering_context_))) {
        error = win32_error("wglMakeCurrent");
        return false;
    }
    owner_thread_ = std::this_thread::get_id();
    return true;
}

bool WglContext::release_current(std::string &error) {
    if (!rendering_context_ || owner_thread_ == std::thread::id{})
        return true;
    if (owner_thread_ != std::this_thread::get_id()) {
        error = "WGL context can only be released by its current thread";
        return false;
    }
    if (wglGetCurrentContext() == static_cast<HGLRC>(rendering_context_) &&
        !wglMakeCurrent(nullptr, nullptr)) {
        error = win32_error("wglMakeCurrent(nullptr)");
        return false;
    }
    owner_thread_ = {};
    return true;
}

bool WglContext::version(int &major, int &minor, std::string &error) const {
    if (!current()) {
        error = "OpenGL version can only be queried while the context is current";
        return false;
    }
    const auto get_integer = reinterpret_cast<GetInteger>(load_proc("glGetIntegerv"));
    if (!get_integer) {
        error = "glGetIntegerv is unavailable";
        return false;
    }
    get_integer(gl_major_version, &major);
    get_integer(gl_minor_version, &minor);
    return true;
}

void *WglContext::proc_address(const char *name) const {
    if (!current() || !name)
        return nullptr;
    return reinterpret_cast<void *>(load_proc(name));
}

bool WglContext::current() const {
    return rendering_context_ && owner_thread_ == std::this_thread::get_id() &&
           wglGetCurrentContext() == static_cast<HGLRC>(rendering_context_);
}

bool WglContext::destroy(std::string &error) {
    if (owner_thread_ != std::thread::id{} && owner_thread_ != std::this_thread::get_id()) {
        error = "WGL context can only be destroyed by its current thread";
        return false;
    }
    if (rendering_context_) {
        if (wglGetCurrentContext() == static_cast<HGLRC>(rendering_context_) &&
            !wglMakeCurrent(nullptr, nullptr)) {
            error = win32_error("wglMakeCurrent(nullptr)");
            return false;
        }
        wglDeleteContext(static_cast<HGLRC>(rendering_context_));
        rendering_context_ = nullptr;
    }
    owner_thread_ = {};
    if (device_context_) {
        ReleaseDC(static_cast<HWND>(window_), static_cast<HDC>(device_context_));
        device_context_ = nullptr;
    }
    if (window_) {
        DestroyWindow(static_cast<HWND>(window_));
        window_ = nullptr;
    }
    return true;
}

} // namespace d3d9_gl

#endif
