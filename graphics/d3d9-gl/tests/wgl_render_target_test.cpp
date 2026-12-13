#include "../render_target.h"
#include "../wgl_context.h"

#include <cstdio>
#include <string>

namespace {

void *resolve(void *context, const char *name) {
    return static_cast<d3d9_gl::WglContext *>(context)->proc_address(name);
}

using ReadPixels = void(__stdcall *)(int, int, int, int, unsigned int, unsigned int, void *);
using GetError = unsigned int(__stdcall *)(void);

constexpr unsigned int gl_rgba = 0x1908;
constexpr unsigned int gl_unsigned_byte = 0x1401;
constexpr unsigned int gl_no_error = 0;

} // namespace

int main() {
    d3d9_gl::WglContext context;
    std::string error;
    if (!context.initialize(error)) {
        std::fprintf(stderr, "WGL setup failed: %s\n", error.c_str());
        return 77;
    }
    d3d9_gl::RenderTargetApi api{};
    if (!d3d9_gl::load_render_target_api(resolve, &context, api, error)) {
        std::fprintf(stderr, "OpenGL entrypoint loading failed: %s\n", error.c_str());
        return 1;
    }
    const auto read_pixels = reinterpret_cast<ReadPixels>(context.proc_address("glReadPixels"));
    const auto get_error = reinterpret_cast<GetError>(context.proc_address("glGetError"));
    if (!read_pixels || !get_error) {
        std::fprintf(stderr, "OpenGL readback entrypoints are unavailable\n");
        return 1;
    }

    d3d9_gl::RenderTarget target(api);
    if (target.create(16, 8, 21, 75) != d3d9_gl::RenderTargetStatus::ok ||
        target.bind() != d3d9_gl::RenderTargetStatus::ok ||
        target.clear(7, 0xff336699, 0.5f, 3, 0xf, true, 0xff) != d3d9_gl::RenderTargetStatus::ok) {
        std::fprintf(stderr, "OpenGL target creation or clear failed\n");
        return 2;
    }
    unsigned char pixel[4]{};
    read_pixels(0, 0, 1, 1, gl_rgba, gl_unsigned_byte, pixel);
    if (pixel[0] != 0x33 || pixel[1] != 0x66 || pixel[2] != 0x99 || pixel[3] != 0xff ||
        get_error() != gl_no_error) {
        std::fprintf(stderr, "OpenGL framebuffer clear/readback mismatch: %u,%u,%u,%u\n", pixel[0],
                     pixel[1], pixel[2], pixel[3]);
        return 3;
    }
    if (target.blit_to_default(16, 8) != d3d9_gl::RenderTargetStatus::ok ||
        get_error() != gl_no_error) {
        std::fprintf(stderr, "OpenGL framebuffer blit failed\n");
        return 4;
    }
    target.release();
    std::printf("PASS WGL D3D9 color/depth target clear, readback and blit\n");
    return 0;
}
