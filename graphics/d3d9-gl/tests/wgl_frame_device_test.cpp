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

    const auto stopped = device.shutdown();
    if (stopped.status != d3d9_gl::FrameDeviceStatus::ok) {
        std::fprintf(stderr, "D3D9 GL frame-device shutdown failed (%u, GL 0x%x)\n",
                     unsigned(stopped.status), stopped.gl_error);
        return 6;
    }
    std::puts("PASS WGL D3D9 GL clear and top-left readback");
    return 0;
}
