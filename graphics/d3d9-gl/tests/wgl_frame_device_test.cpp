#include "../frame_device.h"
#include "../wgl_context.h"

#include <cstdio>
#include <vector>

namespace {

void *resolve(void *context, const char *name) {
    return static_cast<d3d9_gl::WglContext *>(context)->proc_address(name);
}

bool current(void *context) {
    return static_cast<d3d9_gl::WglContext *>(context)->current();
}

bool pixel_is(const std::vector<uint8_t> &pixels, uint32_t width, uint32_t x, uint32_t y, uint8_t r,
              uint8_t g, uint8_t b, uint8_t a) {
    const size_t offset = (size_t(y) * width + x) * 4;
    return offset + 3 < pixels.size() && pixels[offset] == r && pixels[offset + 1] == g &&
           pixels[offset + 2] == b && pixels[offset + 3] == a;
}

} // namespace

int main() {
    d3d9_gl::WglContext context;
    std::string error;
    if (!context.initialize(error)) {
        std::fprintf(stderr, "WGL context initialization failed: %s\n", error.c_str());
        return 77;
    }
    if (!context.make_current(error)) {
        std::fprintf(stderr, "WGL make-current failed: %s\n", error.c_str());
        return 1;
    }

    d3d9_gl::FrameDevice device(resolve, current, &context);
    const auto initialized = device.initialize(8, 4, 22, 75);
    if (initialized.status != d3d9_gl::FrameDeviceStatus::ok) {
        std::fprintf(stderr, "D3D9 GL frame-device initialization failed (%u, GL 0x%x)\n",
                     unsigned(initialized.status), initialized.gl_error);
        return 2;
    }

    const d3d9_gl::ClearViewport viewport{0, 0, 8, 4};
    if (device.clear(7, 0x00123456, 0.25f, 0x7f, viewport, nullptr, 0).status !=
        d3d9_gl::FrameDeviceStatus::ok) {
        std::fprintf(stderr, "D3D9 GL full-target Clear failed\n");
        return 3;
    }
    std::vector<uint8_t> pixels;
    if (device.readback(pixels).status != d3d9_gl::FrameDeviceStatus::ok ||
        pixels.size() != 8u * 4u * 4u || !pixel_is(pixels, 8, 0, 0, 0x12, 0x34, 0x56, 0xff) ||
        !pixel_is(pixels, 8, 7, 3, 0x12, 0x34, 0x56, 0xff)) {
        std::fprintf(stderr, "D3D9 GL top-left RGBA readback or X8 alpha mismatch\n");
        return 4;
    }

    const d3d9_gl::ClearRect rect{2, 1, 6, 3};
    if (device.clear(1, 0xffaabbcc, 1.f, 0, viewport, &rect, 1).status !=
            d3d9_gl::FrameDeviceStatus::ok ||
        device.readback(pixels).status != d3d9_gl::FrameDeviceStatus::ok ||
        !pixel_is(pixels, 8, 2, 1, 0xaa, 0xbb, 0xcc, 0xff) ||
        !pixel_is(pixels, 8, 5, 2, 0xaa, 0xbb, 0xcc, 0xff) ||
        !pixel_is(pixels, 8, 1, 1, 0x12, 0x34, 0x56, 0xff) ||
        !pixel_is(pixels, 8, 6, 2, 0x12, 0x34, 0x56, 0xff)) {
        std::fprintf(stderr, "D3D9 GL rectangle clear clipping/readback mismatch\n");
        return 5;
    }

    // Backbuffer sampling must not change the current draw/read FBO or
    // target-specific read selection, and must ignore/restore pixel-pack state.
    d3d9_gl::RenderTargetApi api{};
    if (!d3d9_gl::load_render_target_api(resolve, &context, api, error))
        return 7;
    using BindBuffer = void(__stdcall *)(uint32_t, uint32_t);
    using BufferNames = void(__stdcall *)(int32_t, uint32_t *);
    using DeleteBuffers = void(__stdcall *)(int32_t, const uint32_t *);
    using PixelStore = void(__stdcall *)(uint32_t, int32_t);
    const auto bind_buffer = reinterpret_cast<BindBuffer>(resolve(&context, "glBindBuffer"));
    const auto gen_buffers = reinterpret_cast<BufferNames>(resolve(&context, "glGenBuffers"));
    const auto delete_buffers = reinterpret_cast<DeleteBuffers>(resolve(&context, "glDeleteBuffers"));
    const auto pixel_store = reinterpret_cast<PixelStore>(resolve(&context, "glPixelStorei"));
    if (!bind_buffer || !gen_buffers || !delete_buffers || !pixel_store)
        return 7;
    const auto baseline = pixels;
    if (device.render_target()->bind() != d3d9_gl::RenderTargetStatus::ok)
        return 8;
    api.read_buffer(0); // GL_NONE, must be restored on the backbuffer itself
    d3d9_gl::RenderTarget offscreen(api);
    if (offscreen.create(8, 4, 21, 0) != d3d9_gl::RenderTargetStatus::ok ||
        offscreen.bind() != d3d9_gl::RenderTargetStatus::ok)
        return 8;
    uint32_t pbo = 0;
    gen_buffers(1, &pbo);
    if (!pbo)
        return 8;
    bind_buffer(0x88eb, pbo); // GL_PIXEL_PACK_BUFFER, no storage needed
    pixel_store(0x0d05, 8);
    pixel_store(0x0d02, 12);
    pixel_store(0x0d03, 2);
    pixel_store(0x0d04, 1);
    const auto query = [&](uint32_t pname) {
        int32_t value = -1;
        api.get_integer_v(pname, &value);
        return value;
    };
    if (device.readback(pixels).status != d3d9_gl::FrameDeviceStatus::ok ||
        pixels != baseline ||
        uint32_t(query(0x8caa)) != offscreen.framebuffer() ||
        uint32_t(query(0x8ca6)) != offscreen.framebuffer() ||
        query(0x0c02) != 0x8ce0 || uint32_t(query(0x88ed)) != pbo ||
        query(0x0d05) != 8 || query(0x0d02) != 12 || query(0x0d03) != 2 ||
        query(0x0d04) != 1 || api.get_error())
        return 9;
    api.bind_framebuffer(0x8ca8, device.render_target()->framebuffer());
    if (query(0x0c02) != 0 || uint32_t(query(0x8ca6)) != offscreen.framebuffer())
        return 10;
    api.read_buffer(0x8ce0);
    bind_buffer(0x88eb, 0);
    delete_buffers(1, &pbo);
    pixel_store(0x0d05, 4);
    pixel_store(0x0d02, 0);
    pixel_store(0x0d03, 0);
    pixel_store(0x0d04, 0);
    // Offscreen writes cannot change the measured backbuffer.
    if (offscreen.color_fill(0xff00ff00, nullptr) != d3d9_gl::RenderTargetStatus::ok ||
        device.readback(pixels).status != d3d9_gl::FrameDeviceStatus::ok ||
        pixels != baseline)
        return 11;
    offscreen.release();

    const auto stopped = device.shutdown();
    if (stopped.status != d3d9_gl::FrameDeviceStatus::ok) {
        std::fprintf(stderr, "D3D9 GL frame-device shutdown failed (%u, GL 0x%x)\n",
                     unsigned(stopped.status), stopped.gl_error);
        return 6;
    }
    std::puts("PASS WGL D3D9 GL clear and top-left readback");
    return 0;
}
