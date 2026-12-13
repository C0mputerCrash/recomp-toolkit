#include "frame_device.h"

#include <algorithm>
#include <limits>
#include <new>

namespace d3d9_gl {
namespace {

constexpr uint32_t gl_color_attachment0 = 0x8ce0;
constexpr uint32_t gl_rgba = 0x1908;
constexpr uint32_t gl_unsigned_byte = 0x1401;
constexpr uint32_t gl_pack_alignment = 0x0d05;
constexpr uint32_t gl_no_error = 0;

bool load_readback_api(FrameProcResolver resolver, void *context, FrameReadbackApi &api) {
    if (!resolver)
        return false;
#define D9_LOAD(field, symbol)                                                                     \
    api.field = reinterpret_cast<decltype(api.field)>(resolver(context, "gl" symbol));             \
    if (!api.field)                                                                                \
    return false
    D9_LOAD(read_buffer, "ReadBuffer");
    D9_LOAD(read_pixels, "ReadPixels");
    D9_LOAD(get_integer_v, "GetIntegerv");
    D9_LOAD(pixel_store_i, "PixelStorei");
    D9_LOAD(get_error, "GetError");
#undef D9_LOAD
    return true;
}

bool rgba_byte_count(uint32_t width, uint32_t height, size_t &bytes) {
    if (!width || !height || size_t(width) > std::numeric_limits<size_t>::max() / 4u)
        return false;
    const size_t row = size_t(width) * 4u;
    if (size_t(height) > std::numeric_limits<size_t>::max() / row)
        return false;
    bytes = row * size_t(height);
    return true;
}

} // namespace

FrameDevice::FrameDevice(FrameProcResolver resolver, FrameContextCurrent current, void *context)
    : resolver_(resolver), current_(current), context_(context) {}

FrameDevice::~FrameDevice() {
    if (!target_)
        return;
    if (is_current())
        shutdown();
    else
        abandon_context();
}

bool FrameDevice::is_current() const {
    return current_ && current_(context_);
}

FrameDeviceResult FrameDevice::initialize(uint32_t width, uint32_t height, uint32_t color_format,
                                          uint32_t depth_format) {
    if (!width || !height || target_)
        return {FrameDeviceStatus::invalid_request};
    if (!is_current())
        return {FrameDeviceStatus::wrong_context};

    RenderTargetApi target_api{};
    std::string error;
    if (!load_render_target_api(resolver_, context_, target_api, error) ||
        !load_readback_api(resolver_, context_, readback_api_))
        return {FrameDeviceStatus::missing_entrypoint};
    const uint32_t initial_error = readback_api_.get_error();
    if (initial_error != gl_no_error)
        return {FrameDeviceStatus::target_failed, initial_error};

    try {
        target_ = std::make_unique<RenderTarget>(target_api);
    } catch (const std::bad_alloc &) {
        return {FrameDeviceStatus::out_of_memory};
    }
    const RenderTargetStatus created = target_->create(width, height, color_format, depth_format);
    if (created != RenderTargetStatus::ok || target_->bind() != RenderTargetStatus::ok) {
        const uint32_t error_code = readback_api_.get_error();
        target_->release();
        target_.reset();
        return {FrameDeviceStatus::target_failed, error_code};
    }
    return {};
}

FrameDeviceResult FrameDevice::clear(uint32_t flags, uint32_t argb, float depth, uint32_t stencil,
                                     const ClearViewport &viewport, const ClearRect *rects,
                                     size_t count) {
    if (!target_ || !target_->framebuffer() || (count && !rects))
        return {FrameDeviceStatus::invalid_request};
    if (!is_current())
        return {FrameDeviceStatus::wrong_context};
    const auto bound = target_->bind();
    if (bound != RenderTargetStatus::ok)
        return {FrameDeviceStatus::target_failed, readback_api_.get_error()};
    const auto status = target_->clear_d3d9(flags, argb, depth, stencil, viewport, rects, count);
    if (status != RenderTargetStatus::ok)
        return {FrameDeviceStatus::target_failed, readback_api_.get_error()};
    const uint32_t error = readback_api_.get_error();
    return error == gl_no_error ? FrameDeviceResult{}
                                : FrameDeviceResult{FrameDeviceStatus::target_failed, error};
}

FrameDeviceResult FrameDevice::readback(std::vector<uint8_t> &rgba) {
    if (!target_ || !target_->framebuffer())
        return {FrameDeviceStatus::invalid_request};
    if (!is_current())
        return {FrameDeviceStatus::wrong_context};
    size_t bytes = 0;
    if (!rgba_byte_count(target_->width(), target_->height(), bytes))
        return {FrameDeviceStatus::invalid_request};
    const uint32_t initial_error = readback_api_.get_error();
    if (initial_error != gl_no_error)
        return {FrameDeviceStatus::readback_failed, initial_error};
    if (target_->bind() != RenderTargetStatus::ok) {
        const uint32_t error = readback_api_.get_error();
        return {FrameDeviceStatus::readback_failed, error};
    }

    int32_t old_pack_alignment = 4;
    readback_api_.get_integer_v(gl_pack_alignment, &old_pack_alignment);
    const uint32_t state_error = readback_api_.get_error();
    if (state_error != gl_no_error)
        return {FrameDeviceStatus::readback_failed, state_error};

    std::vector<uint8_t> pixels;
    try {
        pixels.resize(bytes);
    } catch (const std::bad_alloc &) {
        return {FrameDeviceStatus::out_of_memory};
    }
    readback_api_.pixel_store_i(gl_pack_alignment, 1);
    const uint32_t alignment_error = readback_api_.get_error();
    if (alignment_error != gl_no_error) {
        readback_api_.pixel_store_i(gl_pack_alignment, old_pack_alignment);
        return {FrameDeviceStatus::readback_failed, alignment_error};
    }
    readback_api_.read_buffer(gl_color_attachment0);
    readback_api_.read_pixels(0, 0, static_cast<int32_t>(target_->width()),
                              static_cast<int32_t>(target_->height()), gl_rgba, gl_unsigned_byte,
                              pixels.data());
    const uint32_t read_error = readback_api_.get_error();
    readback_api_.pixel_store_i(gl_pack_alignment, old_pack_alignment);
    const uint32_t restore_error = readback_api_.get_error();
    if (read_error != gl_no_error || restore_error != gl_no_error)
        return {FrameDeviceStatus::readback_failed,
                read_error != gl_no_error ? read_error : restore_error};

    const size_t row_bytes = size_t(target_->width()) * 4u;
    for (uint32_t y = 0; y < target_->height() / 2; ++y) {
        auto top = pixels.begin() + size_t(y) * row_bytes;
        auto bottom = pixels.begin() + size_t(target_->height() - y - 1) * row_bytes;
        std::swap_ranges(top, top + row_bytes, bottom);
    }
    rgba.swap(pixels);
    return {};
}

FrameDeviceResult FrameDevice::shutdown() {
    if (!target_)
        return {};
    if (!is_current())
        return {FrameDeviceStatus::wrong_context};
    target_->release();
    target_.reset();
    const uint32_t error = readback_api_.get_error();
    readback_api_ = {};
    return error == gl_no_error ? FrameDeviceResult{}
                                : FrameDeviceResult{FrameDeviceStatus::target_failed, error};
}

void FrameDevice::abandon_context() noexcept {
    if (target_)
        target_->abandon_context();
    target_.reset();
    readback_api_ = {};
}

} // namespace d3d9_gl
