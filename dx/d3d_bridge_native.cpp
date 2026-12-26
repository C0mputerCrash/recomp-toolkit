#include "d3d_bridge_native_internal.h"
#include "guest_memory.h"
#include "image_codec.h"
#include "../platform/os.h"

#include "../graphics/d3d9-gl/color_target_format.h"
#include "../graphics/d3d9-gl/glsl_translator.h"
#include "../graphics/d3d9-gl/guest_buffer_shadow.h"
#include "../graphics/d3d9-gl/guest_texture_shadow.h"
#include "../graphics/d3d9-gl/mip_chain.h"
#include "../graphics/d3d9-gl/native_device.h"
#include "../graphics/d3d9-gl/shader_ir.h"
#include "../graphics/d3d9-gl/texture_upload.h"
#include "../third_party/miniz/miniz.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace recomp::d3d {

namespace {

constexpr uint32_t kD3dErrInvalidCall = 0x8876086cu;
constexpr uint32_t kD3dErrNotAvailable = 0x8876086au;
constexpr uint32_t kD3dErrDeviceLost = 0x88760868u;
constexpr uint32_t kD3dErrDeviceNotReset = 0x88760869u;
constexpr uint32_t kEOutOfMemory = 0x8007000eu;
constexpr uint32_t kEFail = 0x80004005u;

constexpr uint32_t kPoolScratch = 3u;
constexpr uint32_t kFmtUnknown = 0u;
constexpr uint32_t kFmtR8G8B8 = 20u;
constexpr uint32_t kFmtA8R8G8B8 = 21u;
constexpr uint32_t kFmtX8R8G8B8 = 22u;
constexpr uint32_t kFmtR5G6B5 = 23u;
constexpr uint32_t kFmtX1R5G5B5 = 24u;
constexpr uint32_t kFmtA1R5G5B5 = 25u;
constexpr uint32_t kFmtA4R4G4B4 = 26u;
constexpr uint32_t kFmtA8 = 28u;
constexpr uint32_t kFmtX4R4G4B4 = 30u;
constexpr uint32_t kFmtA8B8G8R8 = 32u;
constexpr uint32_t kFmtX8B8G8R8 = 33u;
constexpr uint32_t kFmtG16R16 = 34u;
constexpr uint32_t kFmtA2R10G10B10 = 35u;
constexpr uint32_t kFmtA16B16G16R16 = 36u;
constexpr uint32_t kFmtL8 = 50u;
constexpr uint32_t kFmtA8L8 = 51u;
constexpr uint32_t kFmtL16 = 81u;
constexpr uint32_t kFmtD16 = 80u;
constexpr uint32_t kFmtD24S8 = 75u;
constexpr uint32_t kFmtD24X8 = 77u;
constexpr uint32_t kFmtD32 = 71u;
constexpr uint32_t kFmtR16F = 111u;
constexpr uint32_t kFmtG16R16F = 112u;
constexpr uint32_t kFmtA16B16G16R16F = 113u;
constexpr uint32_t kFmtR32F = 114u;
constexpr uint32_t kFmtG32R32F = 115u;
constexpr uint32_t kFmtA32B32G32R32F = 116u;
constexpr uint32_t kFmtDxt1 = 0x31545844u;
constexpr uint32_t kFmtDxt2 = 0x32545844u;
constexpr uint32_t kFmtDxt3 = 0x33545844u;
constexpr uint32_t kFmtDxt4 = 0x34545844u;
constexpr uint32_t kFmtDxt5 = 0x35545844u;
constexpr uint32_t kFmtIndex16 = 101u;
constexpr uint32_t kFmtIndex32 = 102u;

bool is_depth_format(uint32_t fmt) {
    return fmt == kFmtD16 || fmt == kFmtD24S8 || fmt == kFmtD24X8 || fmt == kFmtD32;
}

bool is_dxt_format(uint32_t fmt) {
    return fmt == kFmtDxt1 || fmt == kFmtDxt2 || fmt == kFmtDxt3 || fmt == kFmtDxt4 ||
           fmt == kFmtDxt5;
}

bool format_layout(uint32_t fmt, uint32_t width, uint32_t height, uint32_t &pitch,
                   uint32_t &slice_pitch) {
    if (!width || !height)
        return false;
    if (is_dxt_format(fmt)) {
        const uint32_t bw = (width + 3u) / 4u;
        const uint32_t bh = (height + 3u) / 4u;
        const uint32_t block_bytes = fmt == kFmtDxt1 ? 8u : 16u;
        const uint64_t p = uint64_t(bw) * block_bytes;
        const uint64_t s = p * bh;
        if (p > UINT32_MAX || s > UINT32_MAX)
            return false;
        pitch = uint32_t(p);
        slice_pitch = uint32_t(s);
        return true;
    }
    uint32_t bpp = 0;
    switch (fmt) {
    case kFmtA8:
    case kFmtL8:
        bpp = 1;
        break;
    case kFmtR5G6B5:
    case kFmtX1R5G5B5:
    case kFmtA1R5G5B5:
    case kFmtA4R4G4B4:
    case kFmtX4R4G4B4:
    case kFmtA8L8:
    case kFmtL16:
    case 60u:
    case 61u:
    case kFmtD16:
    case kFmtR16F:
        bpp = 2;
        break;
    case kFmtR8G8B8:
        bpp = 3;
        break;
    case kFmtA8R8G8B8:
    case kFmtX8R8G8B8:
    case kFmtA8B8G8R8:
    case kFmtX8B8G8R8:
    case kFmtG16R16:
    case kFmtA2R10G10B10:
    case 62u:
    case 63u:
    case kFmtD24S8:
    case kFmtD24X8:
    case kFmtD32:
    case kFmtG16R16F:
    case kFmtR32F:
        bpp = 4;
        break;
    case kFmtA16B16G16R16:
    case kFmtA16B16G16R16F:
    case kFmtG32R32F:
        bpp = 8;
        break;
    case kFmtA32B32G32R32F:
        bpp = 16;
        break;
    default:
        return false;
    }
    const uint64_t p = uint64_t(width) * bpp;
    const uint64_t s = p * height;
    if (p > UINT32_MAX || s > UINT32_MAX)
        return false;
    pitch = uint32_t(p);
    slice_pitch = uint32_t(s);
    return true;
}

uint32_t compute_mip_levels(uint32_t width, uint32_t height, uint32_t depth, uint32_t requested) {
    uint32_t max_dim = std::max({width, height, depth, 1u});
    uint32_t full = 1;
    while (max_dim > 1u) {
        max_dim >>= 1u;
        ++full;
    }
    if (requested == 0)
        return full;
    return std::min(requested, full);
}

const GuestMemoryCallbacks *as_callbacks(std::size_t raw) {
    return reinterpret_cast<const GuestMemoryCallbacks *>(raw);
}

d3d9_gl::NativeGuestMemory to_native_memory(const GuestMemoryCallbacks *cb) {
    d3d9_gl::NativeGuestMemory m{};
    if (cb) {
        m.context = cb->context;
        m.validate = cb->validate;
        m.read = cb->read;
        m.write = cb->write;
        m.allocate = cb->allocate;
        m.free = cb->free;
        m.generation = cb->generation;
    }
    return m;
}

Status buffer_status_to_bridge(d3d9_gl::NativeGuestBufferStatus s) {
    using S = d3d9_gl::NativeGuestBufferStatus;
    switch (s) {
    case S::ok:
        return ok_status();
    case S::out_of_memory:
        return err_status(StatusCode::OutOfMemory, "guest buffer staging out of memory");
    default:
        return err_status(StatusCode::InvalidArgument, "invalid guest buffer request");
    }
}

Status texture_status_to_bridge(d3d9_gl::NativeGuestTextureStatus s) {
    using S = d3d9_gl::NativeGuestTextureStatus;
    switch (s) {
    case S::ok:
        return ok_status();
    case S::out_of_memory:
        return err_status(StatusCode::OutOfMemory, "guest texture staging out of memory");
    case S::unsupported_format:
        return err_status(StatusCode::Unsupported, "unsupported guest texture format");
    default:
        return err_status(StatusCode::InvalidArgument, "invalid guest texture request");
    }
}

} // namespace

struct Device {};
struct Storage {};
struct Device7State {};
struct Resource {};
struct GuestBufferBudget {
    d3d9_gl::NativeGuestBufferBudget native;
};

struct GuestBuffer {
    d3d9_gl::NativeGuestBuffer native;
    d3d9_gl::CpuShadowResources shadow;
    uint32_t shadow_id = 1;
    bool shadow_registered = false;

    void ensure_shadow(const D3d9Resource &res) {
        if (shadow_registered)
            return;
        const auto kind = res.buffer_desc.kind == D3d9BufferKind::Index
                              ? d3d9_gl::NativeResourceKind::index_buffer
                              : d3d9_gl::NativeResourceKind::vertex_buffer;
        const auto desc = d3d9_gl::make_native_buffer_descriptor(
            kind, res.buffer_desc.size, res.buffer_desc.format, res.buffer_desc.usage,
            res.buffer_desc.pool);
        shadow.create(shadow_id, desc);
        if (!res.buffer_bytes.empty())
            shadow.update_buffer(shadow_id, 0, res.buffer_bytes.data(), res.buffer_bytes.size());
        shadow_registered = true;
    }
};

namespace {

d3d9_gl::NativeGuestTextureBudget &shared_texture_budget() {
    static d3d9_gl::NativeGuestTextureBudget budget;
    return budget;
}

} // namespace

struct GuestTexture {
    d3d9_gl::NativeGuestTexture native;
    d3d9_gl::CpuShadowResources shadow;
    uint32_t shadow_id = 1;
    bool shadow_registered = false;
    std::map<uint64_t, uint64_t> shadow_generations;

    void ensure_shadow(const D3d9Resource &res) {
        if (!shadow_registered) {
            if (res.resource_type == 1u) {
                const auto desc = d3d9_gl::make_native_surface_descriptor(
                    res.surface_desc.width, res.surface_desc.height, res.surface_desc.format,
                    res.surface_desc.usage, res.surface_desc.pool,
                    res.surface_desc.multisample_type);
                shadow.create(shadow_id, desc);
            } else {
                const auto kind = res.resource_type == 5u ? d3d9_gl::NativeResourceKind::cube
                                  : res.resource_type == 4u
                                      ? d3d9_gl::NativeResourceKind::volume
                                      : d3d9_gl::NativeResourceKind::texture_2d;
                const auto desc = d3d9_gl::make_native_texture_descriptor(
                    kind, res.texture_desc.width, res.texture_desc.height, res.texture_desc.depth,
                    res.texture_desc.levels, res.texture_desc.format, res.texture_desc.usage,
                    res.texture_desc.pool);
                shadow.create(shadow_id, desc);
            }
            shadow_registered = true;
        }
        for (const auto &kv : res.levels) {
            auto prev = shadow_generations.find(kv.first);
            if (prev != shadow_generations.end() && prev->second == kv.second.generation)
                continue;
            if (kv.second.bytes.empty())
                continue;
            d3d9_gl::NativeSubresourceDescriptor sd{};
            sd.face = uint32_t(kv.first >> 32);
            sd.level = uint32_t(kv.first & 0xffffffffu);
            sd.width = kv.second.width;
            sd.height = kv.second.height;
            sd.depth = kv.second.depth;
            sd.row_pitch = kv.second.pitch;
            sd.slice_pitch = kv.second.slice_pitch;
            if (shadow.write_subresource(shadow_id, sd, kv.second.bytes.share()))
                shadow_generations[kv.first] = kv.second.generation;
        }
    }
};

} // namespace recomp::d3d

namespace rust {
template <> void box_delete<recomp::d3d::D3d9Device>(recomp::d3d::D3d9Device *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::D3d9Resource>(recomp::d3d::D3d9Resource *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::GuestBuffer>(recomp::d3d::GuestBuffer *p) noexcept {
    delete p;
}
template <>
void box_delete<recomp::d3d::GuestBufferBudget>(recomp::d3d::GuestBufferBudget *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::GuestTexture>(recomp::d3d::GuestTexture *p) noexcept {
    delete p;
}
template <>
void box_delete<recomp::d3d::D3dxSurfaceData>(recomp::d3d::D3dxSurfaceData *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::Device>(recomp::d3d::Device *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::Storage>(recomp::d3d::Storage *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::Device7State>(recomp::d3d::Device7State *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::Resource>(recomp::d3d::Resource *p) noexcept {
    delete p;
}
} // namespace rust

namespace recomp::d3d {

rust::Box<D3d9Device> new_d3d9_device() {
    return rust::Box<D3d9Device>(new D3d9Device());
}

ValueResult d3d9_available_texture_mem(const D3d9Device &) {
    return {ok_status(), 512u * 1024u * 1024u};
}

D3d9CreateResult d3d9_create_device(D3d9Device &device, const D3d9DeviceRequest &request) {
    D3d9CreateResult out{};
    if (request.adapter != 0) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid D3D9 adapter");
        return out;
    }
    D3d9PresentParams pp = request.present;
    if (pp.width == 0)
        pp.width = request.display_mode.width ? request.display_mode.width : 1280u;
    if (pp.height == 0)
        pp.height = request.display_mode.height ? request.display_mode.height : 720u;
    if (pp.format == kFmtUnknown)
        pp.format = kFmtX8R8G8B8;
    if (pp.count == 0)
        pp.count = 1;
    if (pp.enable_auto_depth_stencil && pp.auto_depth_stencil_format == kFmtUnknown)
        pp.auto_depth_stencil_format = kFmtD24S8;

    device.synced_destination = nullptr;
    device.created = true;
    device.in_scene = false;
    device.adapter = request.adapter;
    device.device_type = request.device_type;
    device.focus_window = 0;
    device.behavior_flags = request.behavior_flags;
    device.present_params = pp;
    device.state_blocks.clear();
    device.implicit_backbuffer_id = 0;
    device.implicit_depth_id = 0;
    device.render_targets.fill(0u);
    device.depth_stencil = pp.enable_auto_depth_stencil ? 0xffffffffu : 0u;

    device.backbuffer_desc = {
        pp.format, 1u, 1u, 0u, pp.multisample_type, pp.multisample_quality, pp.width, pp.height};
    device.depthbuffer_desc = {pp.enable_auto_depth_stencil ? pp.auto_depth_stencil_format : 0u,
                               1u,
                               2u,
                               0u,
                               pp.multisample_type,
                               pp.multisample_quality,
                               pp.width,
                               pp.height};

    device.native.state() = d3d9_gl::NativeDeviceState();
    device.native.state().set_target_size(pp.width, pp.height);
    device.native.state().set_render_state(7u, pp.enable_auto_depth_stencil ? 1u : 0u);
    out.status = ok_status();
    out.present = pp;
    return out;
}

D3d9CreationParametersResult d3d9_creation_parameters(const D3d9Device &device) {
    D3d9CreationParametersResult out{};
    if (!device.created) {
        out.status = err_status(StatusCode::InvalidArgument, "device not created");
        return out;
    }
    out.status = ok_status();
    out.parameters = {device.adapter, device.device_type, device.behavior_flags};
    return out;
}

Status d3d9_set_render_state(D3d9Device &device, uint32_t state, uint32_t value) {
    return device.native.state().set_render_state(state, value)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid render state");
}

ValueResult d3d9_get_render_state(const D3d9Device &device, uint32_t state) {
    uint32_t v = 0;
    if (!device.native.state().get_render_state(state, v))
        return {err_status(StatusCode::InvalidArgument, "invalid render state"), 0};
    return {ok_status(), v};
}

Status d3d9_set_texture_stage_state(D3d9Device &device, uint32_t stage, uint32_t state,
                                    uint32_t value) {
    return device.native.state().set_texture_stage_state(stage, state, value)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid texture stage state");
}

ValueResult d3d9_get_texture_stage_state(const D3d9Device &device, uint32_t stage, uint32_t state) {
    uint32_t v = 0;
    if (!device.native.state().get_texture_stage_state(stage, state, v))
        return {err_status(StatusCode::InvalidArgument, "invalid texture stage state"), 0};
    return {ok_status(), v};
}

Status d3d9_set_sampler_state(D3d9Device &device, uint32_t sampler, uint32_t state,
                              uint32_t value) {
    return device.native.state().set_sampler_state(sampler, state, value)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid sampler state");
}

ValueResult d3d9_get_sampler_state(const D3d9Device &device, uint32_t sampler, uint32_t state) {
    uint32_t v = 0;
    if (!device.native.state().get_sampler_state(sampler, state, v))
        return {err_status(StatusCode::InvalidArgument, "invalid sampler state"), 0};
    return {ok_status(), v};
}

Status d3d9_set_transform(D3d9Device &device, uint32_t state, rust::Slice<const float> values) {
    if (values.size() != 16)
        return err_status(StatusCode::InvalidArgument, "transform requires 16 floats");
    return device.native.state().set_transform(state, values.data(), values.size())
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid transform state");
}

FloatValuesResult d3d9_get_transform(const D3d9Device &device, uint32_t state) {
    FloatValuesResult out{};
    std::array<float, 16> m{};
    if (!device.native.state().get_transform(state, m)) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid transform state");
        return out;
    }
    out.status = ok_status();
    out.values.assign(m.begin(), m.end());
    return out;
}

Status d3d9_multiply_transform(D3d9Device &device, uint32_t state,
                               rust::Slice<const float> values) {
    if (values.size() != 16)
        return err_status(StatusCode::InvalidArgument, "transform requires 16 floats");
    std::array<float, 16> cur{};
    if (!device.native.state().get_transform(state, cur)) {
        cur = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    }
    const auto prod = d3dx_matrix_multiply(rust::Slice<const float>(values.data(), 16),
                                           rust::Slice<const float>(cur.data(), 16));
    if (prod.status.code != StatusCode::Ok)
        return prod.status;
    return device.native.state().set_transform(state, prod.values.data(), 16)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid transform state");
}

Status d3d9_set_viewport(D3d9Device &device, const Viewport &vp) {
    d3d9_gl::NativeViewport nvp{int32_t(vp.x), int32_t(vp.y), vp.width,
                                vp.height,     vp.min_z,      vp.max_z};
    return device.native.state().set_viewport(nvp)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid viewport");
}

ViewportResult d3d9_get_viewport(const D3d9Device &device) {
    const auto vp = device.native.state().get_viewport();
    return {ok_status(), {uint32_t(vp.x), uint32_t(vp.y), vp.width, vp.height, vp.min_z, vp.max_z}};
}

Status d3d9_set_scissor(D3d9Device &device, int32_t left, int32_t top, int32_t right,
                        int32_t bottom) {
    return device.native.state().set_scissor({left, top, right, bottom})
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid scissor rect");
}

D3d9ScissorResult d3d9_get_scissor(const D3d9Device &device) {
    const auto sc = device.native.state().get_scissor();
    return {ok_status(), sc.left, sc.top, sc.right, sc.bottom};
}

Status d3d9_set_material(D3d9Device &device, rust::Slice<const float> values) {
    if (values.size() != 17)
        return err_status(StatusCode::InvalidArgument, "material requires 17 floats");
    return device.native.state().set_material(values.data(), values.size())
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid material");
}

FloatValuesResult d3d9_get_material(const D3d9Device &device) {
    FloatValuesResult out{};
    const auto &vals = device.native.state().get_material();
    out.status = ok_status();
    out.values.assign(vals.begin(), vals.end());
    return out;
}

Status d3d9_set_light(D3d9Device &device, uint32_t index, uint32_t light_type,
                      rust::Slice<const float> values) {
    if (values.size() != 25)
        return err_status(StatusCode::InvalidArgument, "light requires 25 floats");
    return device.native.state().set_light(index, light_type, values.data(), values.size())
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid light");
}

D3d9LightResult d3d9_get_light(const D3d9Device &device, uint32_t index) {
    D3d9LightResult out{};
    d3d9_gl::NativeLight light{};
    if (!device.native.state().get_light(index, light)) {
        out.status = err_status(StatusCode::InvalidArgument, "light not set");
        return out;
    }
    out.status = ok_status();
    out.light_type = light.type;
    out.values.assign(light.values.begin(), light.values.end());
    return out;
}

Status d3d9_set_light_enable(D3d9Device &device, uint32_t index, bool enable) {
    return device.native.state().set_light_enable(index, enable)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid light index");
}

ValueResult d3d9_get_light_enable(const D3d9Device &device, uint32_t index) {
    bool enabled = false;
    if (!device.native.state().get_light_enable(index, enabled))
        return {err_status(StatusCode::InvalidArgument, "light not set"), 0};
    return {ok_status(), enabled ? 1u : 0u};
}

Status d3d9_set_clip_plane(D3d9Device &device, uint32_t index, rust::Slice<const float> values) {
    if (values.size() != 4)
        return err_status(StatusCode::InvalidArgument, "clip plane requires 4 floats");
    return device.native.state().set_clip_plane(index, values.data(), values.size())
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid clip plane");
}

FloatValuesResult d3d9_get_clip_plane(const D3d9Device &device, uint32_t index) {
    FloatValuesResult out{};
    std::array<float, 4> plane{};
    if (!device.native.state().get_clip_plane(index, plane)) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid clip plane");
        return out;
    }
    out.status = ok_status();
    out.values.assign(plane.begin(), plane.end());
    return out;
}

Status d3d9_set_texture(D3d9Device &device, uint32_t stage, uint32_t id) {
    const auto resource = device.registered_resources.find(id);
    if (resource != device.registered_resources.end() &&
        resource->second->texture_desc.format == d3d9_gl::null_render_target_format)
        return err_status(StatusCode::InvalidArgument, "NULL render targets are not sampleable");
    return device.native.state().set_texture(stage, id)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid texture stage");
}

ValueResult d3d9_get_texture(const D3d9Device &device, uint32_t stage) {
    uint32_t id = 0;
    if (!device.native.state().get_texture(stage, id))
        return {err_status(StatusCode::InvalidArgument, "invalid texture stage"), 0};
    return {ok_status(), id};
}

Status d3d9_set_stream_source(D3d9Device &device, uint32_t stream, uint32_t buffer, uint32_t offset,
                              uint32_t stride) {
    d3d9_gl::NativeStreamBinding existing{};
    device.native.state().get_stream_source(stream, existing);
    existing.resource = buffer;
    existing.offset = offset;
    existing.stride = stride;
    return device.native.state().set_stream_source(stream, existing)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid stream source");
}

D3d9StreamResult d3d9_get_stream_source(const D3d9Device &device, uint32_t stream) {
    D3d9StreamResult out{};
    d3d9_gl::NativeStreamBinding binding{};
    if (!device.native.state().get_stream_source(stream, binding)) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid stream index");
        return out;
    }
    return {ok_status(), binding.resource, binding.offset, binding.stride};
}

Status d3d9_set_stream_freq(D3d9Device &device, uint32_t stream, uint32_t divider) {
    return device.native.state().set_stream_frequency(stream, divider)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid stream freq");
}

ValueResult d3d9_get_stream_freq(const D3d9Device &device, uint32_t stream) {
    d3d9_gl::NativeStreamBinding binding{};
    if (!device.native.state().get_stream_source(stream, binding))
        return {err_status(StatusCode::InvalidArgument, "invalid stream index"), 0};
    return {ok_status(), binding.frequency};
}

Status d3d9_set_indices(D3d9Device &device, uint32_t id) {
    device.native.state().set_indices(id);
    return ok_status();
}

ValueResult d3d9_get_indices(const D3d9Device &device) {
    return {ok_status(), device.native.state().get_indices()};
}

ValueResult d3d9_create_fvf_declaration(D3d9Device &device, uint32_t fvf) {
    if (!fvf)
        return {ok_status(), 0u};
    if (const auto it = device.fvf_cache.find(fvf); it != device.fvf_cache.end()) {
        std::vector<d3d9_gl::NativeVertexElement> check;
        if (device.native.state().vertex_declaration(it->second, check))
            return {ok_status(), it->second};
        device.fvf_cache.erase(it);
    }
    std::vector<d3d9_gl::NativeVertexElement> elems;
    uint32_t offset = 0;
    const uint32_t pos = fvf & 0x400eu;
    switch (pos) {
    case 0x002u: // D3DFVF_XYZ
        elems.push_back({0, offset, 2, 0, 0, 0});
        offset += 12;
        break;
    case 0x004u: // D3DFVF_XYZRHW
        elems.push_back({0, offset, 3, 0, 9, 0});
        offset += 16;
        break;
    case 0x4002u: // D3DFVF_XYZW
        elems.push_back({0, offset, 3, 0, 0, 0});
        offset += 16;
        break;
    case 0x006u:   // D3DFVF_XYZB1
    case 0x008u:   // D3DFVF_XYZB2
    case 0x00au:   // D3DFVF_XYZB3
    case 0x00cu:   // D3DFVF_XYZB4
    case 0x00eu: { // D3DFVF_XYZB5
        elems.push_back({0, offset, 2, 0, 0, 0});
        offset += 12;
        const uint32_t betas = ((pos - 0x004u) / 2u);
        const bool last_ubyte4 = (fvf & 0x1000u) != 0;
        const bool last_color = (fvf & 0x8000u) != 0;
        const uint32_t float_betas = (last_ubyte4 || last_color) ? (betas - 1u) : betas;
        if (float_betas > 0u && float_betas <= 4u) {
            elems.push_back({0, offset, float_betas - 1u, 0, 1, 0}); // BLENDWEIGHT
            offset += float_betas * 4u;
        }
        if (last_ubyte4 || last_color) {
            elems.push_back({0, offset, last_ubyte4 ? 5u : 4u, 0, 2, 0}); // BLENDINDICES
            offset += 4u;
        }
        break;
    }
    default:
        break;
    }
    if (fvf & 0x010u) { // D3DFVF_NORMAL
        elems.push_back({0, offset, 2, 0, 3, 0});
        offset += 12;
    }
    if (fvf & 0x020u) { // D3DFVF_PSIZE
        elems.push_back({0, offset, 0, 0, 4, 0});
        offset += 4;
    }
    if (fvf & 0x040u) { // D3DFVF_DIFFUSE
        elems.push_back({0, offset, 4, 0, 10, 0});
        offset += 4;
    }
    if (fvf & 0x080u) { // D3DFVF_SPECULAR
        elems.push_back({0, offset, 4, 0, 10, 1});
        offset += 4;
    }
    const uint32_t tex_count = (fvf >> 8) & 0xfu;
    if (tex_count > 8u)
        return {err_status(StatusCode::InvalidArgument, "invalid FVF texcoord count"), 0};
    for (uint32_t t = 0; t < tex_count; ++t) {
        const uint32_t size_bits = (fvf >> (16u + t * 2u)) & 3u;
        uint32_t elem_type = 1u; // FLOAT2 (0)
        uint32_t elem_bytes = 8u;
        if (size_bits == 1u) { // TEXCOORDSIZE3
            elem_type = 2u;
            elem_bytes = 12u;
        } else if (size_bits == 2u) { // TEXCOORDSIZE4
            elem_type = 3u;
            elem_bytes = 16u;
        } else if (size_bits == 3u) { // TEXCOORDSIZE1
            elem_type = 0u;
            elem_bytes = 4u;
        }
        elems.push_back({0, offset, elem_type, 0, 5, t});
        offset += elem_bytes;
    }
    uint32_t handle = 0;
    if (elems.empty() ||
        !device.native.state().create_vertex_declaration(elems.data(), elems.size(), handle))
        return {err_status(StatusCode::InvalidArgument, "invalid FVF"), 0};
    device.fvf_cache[fvf] = handle;
    return {ok_status(), handle};
}

Status d3d9_set_fvf_binding(D3d9Device &device, uint32_t handle, uint32_t fvf) {
    return device.native.state().set_fvf_declaration(handle, fvf)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid FVF binding");
}

ValueResult d3d9_get_fvf(const D3d9Device &device) {
    return {ok_status(), device.native.state().get_fvf()};
}

ValueResult d3d9_create_vertex_declaration(D3d9Device &device,
                                           rust::Slice<const D3d9VertexElement> elements) {
    std::vector<d3d9_gl::NativeVertexElement> native_elems;
    native_elems.reserve(elements.size());
    for (const auto &e : elements)
        native_elems.push_back(
            {e.stream, e.offset, e.element_type, e.method, e.usage, e.usage_index});
    uint32_t handle = 0;
    if (!device.native.state().create_vertex_declaration(native_elems.data(), native_elems.size(),
                                                         handle))
        return {err_status(StatusCode::InvalidArgument, "invalid vertex declaration"), 0};
    return {ok_status(), handle};
}

Status d3d9_destroy_declaration(D3d9Device &device, uint32_t handle) {
    for (auto it = device.fvf_cache.begin(); it != device.fvf_cache.end();) {
        if (it->second == handle)
            it = device.fvf_cache.erase(it);
        else
            ++it;
    }
    return device.native.state().destroy_vertex_declaration(handle)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "unknown declaration handle");
}

D3d9DeclarationResult d3d9_declaration_elements(const D3d9Device &device, uint32_t handle) {
    D3d9DeclarationResult out{};
    std::vector<d3d9_gl::NativeVertexElement> elems;
    if (!device.native.state().vertex_declaration(handle, elems)) {
        out.status = err_status(StatusCode::InvalidArgument, "unknown declaration handle");
        return out;
    }
    out.status = ok_status();
    for (const auto &e : elems)
        out.elements.push_back({uint16_t(e.stream), uint16_t(e.offset), uint8_t(e.type),
                                uint8_t(e.method), uint8_t(e.usage), uint8_t(e.usage_index)});
    return out;
}

Status d3d9_set_vertex_declaration(D3d9Device &device, uint32_t handle) {
    return device.native.state().set_fvf_declaration(handle, 0u)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "invalid vertex declaration handle");
}

ValueResult d3d9_get_vertex_declaration(const D3d9Device &device) {
    return {ok_status(), device.native.state().get_declaration()};
}

ValueResult d3d9_create_shader(D3d9Device &device, bool pixel, rust::Slice<const uint32_t> code) {
    if (code.empty())
        return {err_status(StatusCode::InvalidArgument, "empty shader bytecode"), 0};
    d3d9_gl::shader_ir::Program decoded;
    std::string err;
    if (!d3d9_gl::shader_ir::decode(code.data(), code.size(), pixel, &decoded, &err))
        return {err_status(StatusCode::InvalidData, err), 0};
    const size_t used_words = decoded.word_count > 0 && decoded.word_count <= code.size()
                                  ? decoded.word_count
                                  : code.size();
    const uint32_t handle = device.next_shader_handle++;
    std::vector<uint32_t> words(code.begin(), code.begin() + used_words);
    if (!device.native.state().set_shader(pixel, handle, words.data(), words.size()))
        return {err_status(StatusCode::OutOfMemory, "failed to register shader"), 0};
    if (pixel)
        device.ps_code[handle] = std::move(words);
    else
        device.vs_code[handle] = std::move(words);
    return {ok_status(), handle};
}

D3d9GlslSourceResult d3d9_translate_glsl_source(bool pixel, rust::Slice<const uint32_t> code,
                                                D3d9GlslVariant variant) {
    D3d9GlslSourceResult out{};
    d3d9_gl::shader_ir::GlslShaderVariant nv{};
    nv.unbound = variant.unbound;
    nv.cube = variant.cube;
    nv.volume = variant.volume;
    nv.projected = variant.projected;
    nv.depth = variant.depth;
    nv.alpha = variant.alpha;
    nv.raw_inputs = variant.raw_inputs;
    nv.dynamic_int = variant.dynamic_int;
    nv.dynamic_bool = variant.dynamic_bool;
    d3d9_gl::shader_ir::GlslShaderSource src{};
    std::string err;
    if (!d3d9_gl::shader_ir::translate_glsl_430(code.data(), code.size(), pixel, nv, &src, &err)) {
        out.status = err_status(StatusCode::InvalidData, err);
        return out;
    }
    out.status = ok_status();
    out.uses_vpos = src.uses_vpos;
    out.uses_viewport_size = src.uses_viewport_size;
    out.sampled_stages = src.sampled_stages;
    out.bound_stages = src.bound_stages;
    out.cube_stages = src.cube_stages;
    out.volume_stages = src.volume_stages;
    out.depth_stages = src.depth_stages;
    for (const auto &in : src.inputs)
        out.inputs.push_back({in.usage, in.usage_index, in.register_index});
    out.source = rust::String(src.source);
    return out;
}

Status d3d9_destroy_shader(D3d9Device &device, bool pixel, uint32_t handle) {
    auto &map = pixel ? device.ps_code : device.vs_code;
    if (map.erase(handle) == 0)
        return err_status(StatusCode::InvalidArgument, "unknown shader handle");
    device.native.state().destroy_shader(pixel, handle);
    return ok_status();
}

Status d3d9_set_shader(D3d9Device &device, bool pixel, uint32_t handle) {
    if (handle != 0) {
        const auto &map = pixel ? device.ps_code : device.vs_code;
        if (map.find(handle) == map.end())
            return err_status(StatusCode::InvalidArgument, "unknown shader handle");
    }
    device.native.state().bind_shader(pixel, handle);
    return ok_status();
}

ValueResult d3d9_get_shader(const D3d9Device &device, bool pixel) {
    return {ok_status(), device.native.state().get_shader(pixel)};
}

ValuesResult d3d9_shader_function(const D3d9Device &device, bool pixel, uint32_t handle) {
    ValuesResult out{};
    const auto &map = pixel ? device.ps_code : device.vs_code;
    const auto it = map.find(handle);
    if (it == map.end()) {
        out.status = err_status(StatusCode::InvalidArgument, "unknown shader handle");
        return out;
    }
    out.status = ok_status();
    out.values = it->second;
    return out;
}

ValueResult d3d9_shader_size(const D3d9Device &device, bool pixel, uint32_t handle) {
    const auto &map = pixel ? device.ps_code : device.vs_code;
    const auto it = map.find(handle);
    if (it == map.end())
        return {err_status(StatusCode::InvalidArgument, "unknown shader handle"), 0};
    return {ok_status(), uint32_t(it->second.size() * 4u)};
}

Status d3d9_set_shader_constants_f(D3d9Device &device, bool pixel, uint32_t start,
                                   rust::Slice<const float> values) {
    if (values.size() % 4 != 0)
        return err_status(StatusCode::InvalidArgument, "float constants must be vec4-aligned");
    return device.native.state().set_float_constants(pixel, start, values.data(), values.size() / 4)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "shader float constant out of range");
}

FloatValuesResult d3d9_get_shader_constants_f(const D3d9Device &device, bool pixel, uint32_t start,
                                              uint32_t count) {
    FloatValuesResult out{};
    const uint32_t limit = pixel ? 224u : 512u;
    if (start > limit || count > limit - start) {
        out.status = err_status(StatusCode::InvalidArgument, "shader float constant out of range");
        return out;
    }
    out.values.resize(size_t(count) * 4u);
    if (!device.native.state().get_float_constants(pixel, start, out.values.data(), count)) {
        out.values.clear();
        out.status = err_status(StatusCode::InvalidArgument, "shader float constant out of range");
        return out;
    }
    out.status = ok_status();
    return out;
}

Status d3d9_set_shader_constants_i(D3d9Device &device, bool pixel, uint32_t start,
                                   rust::Slice<const int32_t> values) {
    if (values.size() % 4 != 0)
        return err_status(StatusCode::InvalidArgument, "int constants must be ivec4-aligned");
    return device.native.state().set_int_constants(pixel, start, values.data(), values.size() / 4)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "shader int constant out of range");
}

ValuesResult d3d9_get_shader_constants_i(const D3d9Device &device, bool pixel, uint32_t start,
                                         uint32_t count) {
    ValuesResult out{};
    if (start > 16u || count > 16u - start) {
        out.status = err_status(StatusCode::InvalidArgument, "shader int constant out of range");
        return out;
    }
    std::vector<int32_t> tmp(size_t(count) * 4u);
    if (!device.native.state().get_int_constants(pixel, start, tmp.data(), count)) {
        out.status = err_status(StatusCode::InvalidArgument, "shader int constant out of range");
        return out;
    }
    out.status = ok_status();
    out.values.resize(tmp.size());
    for (size_t i = 0; i < tmp.size(); ++i)
        out.values[i] = uint32_t(tmp[i]);
    return out;
}

Status d3d9_set_shader_constants_b(D3d9Device &device, bool pixel, uint32_t start,
                                   rust::Slice<const uint32_t> values) {
    return device.native.state().set_bool_constants(pixel, start, values.data(), values.size())
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "shader bool constant out of range");
}

ValuesResult d3d9_get_shader_constants_b(const D3d9Device &device, bool pixel, uint32_t start,
                                         uint32_t count) {
    ValuesResult out{};
    if (start > 16u || count > 16u - start) {
        out.status = err_status(StatusCode::InvalidArgument, "shader bool constant out of range");
        return out;
    }
    out.values.resize(count);
    if (!device.native.state().get_bool_constants(pixel, start, out.values.data(), count)) {
        out.values.clear();
        out.status = err_status(StatusCode::InvalidArgument, "shader bool constant out of range");
        return out;
    }
    out.status = ok_status();
    return out;
}

ValueResult d3d9_create_state_block(D3d9Device &device, uint32_t block_type) {
    d3d9_gl::NativeStateBlock block{};
    if (!device.native.state().create_state_block(block_type, block))
        return {err_status(StatusCode::InvalidArgument, "invalid state block type",
                           StateBlockError::InvalidStateBlock),
                0};
    const uint32_t handle = device.next_state_block++;
    device.state_blocks.emplace(handle, std::move(block));
    return {ok_status(), handle};
}

Status d3d9_begin_state_block(D3d9Device &device) {
    return device.native.state().begin_state_block()
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "already recording state block",
                            StateBlockError::InBeginStateBlock);
}

ValueResult d3d9_end_state_block(D3d9Device &device) {
    d3d9_gl::NativeStateBlock block{};
    if (!device.native.state().end_state_block(block))
        return {err_status(StatusCode::InvalidArgument, "not recording state block",
                           StateBlockError::NotInBeginStateBlock),
                0};
    const uint32_t handle = device.next_state_block++;
    device.state_blocks.emplace(handle, std::move(block));
    return {ok_status(), handle};
}

Status d3d9_capture_state_block(D3d9Device &device, uint32_t handle) {
    if (device.native.state().recording_state_block())
        return err_status(StatusCode::InvalidArgument, "cannot capture while recording state block",
                          StateBlockError::InBeginStateBlock);
    auto it = device.state_blocks.find(handle);
    if (it == device.state_blocks.end())
        return err_status(StatusCode::InvalidArgument, "unknown state block handle",
                          StateBlockError::InvalidStateBlock);
    return device.native.state().capture_state_block(it->second)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "capture state block failed");
}

Status d3d9_apply_state_block(D3d9Device &device, uint32_t handle) {
    if (device.native.state().recording_state_block())
        return err_status(StatusCode::InvalidArgument, "cannot apply while recording state block",
                          StateBlockError::InBeginStateBlock);
    auto it = device.state_blocks.find(handle);
    if (it == device.state_blocks.end())
        return err_status(StatusCode::InvalidArgument, "unknown state block handle",
                          StateBlockError::InvalidStateBlock);
    return device.native.state().apply_state_block(it->second)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "apply state block failed");
}

Status d3d9_destroy_state_block(D3d9Device &device, uint32_t handle) {
    return device.state_blocks.erase(handle)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "unknown state block handle",
                            StateBlockError::InvalidStateBlock);
}

D3d9BlockBindingsResult d3d9_state_block_bindings(const D3d9Device &device, uint32_t handle) {
    D3d9BlockBindingsResult out{};
    const auto it = device.state_blocks.find(handle);
    if (it == device.state_blocks.end()) {
        out.status = err_status(StatusCode::InvalidArgument, "unknown state block handle",
                                StateBlockError::InvalidStateBlock);
        return out;
    }
    out.status = ok_status();
    out.bindings = bindings_from_state_block(it->second);
    return out;
}

D3d9BindingSnapshot d3d9_current_bindings(const D3d9Device &device) {
    D3d9BindingSnapshot snap{};
    const auto &state = device.native.state().snapshot();
    snap.live.indices = state.indices;
    snap.live.declaration = state.declaration;
    snap.live.vertex_shader = state.vertex_shader;
    snap.live.pixel_shader = state.pixel_shader;
    for (size_t i = 0; i < snap.live.streams.size(); ++i)
        snap.live.streams[i] = state.streams[i].resource;
    std::copy_n(state.textures.begin(), snap.live.textures.size(), snap.live.textures.begin());
    std::copy_n(state.textures.begin() + 17, snap.live.vertex_textures.size(),
                snap.live.vertex_textures.begin());
    if (const auto *rec = device.native.state().recording_block()) {
        snap.recording_active = true;
        snap.recording = bindings_from_state_block(*rec);
    }
    const uint32_t rt0 = device.render_targets[0];
    snap.render_target = (rt0 == device.implicit_backbuffer_id) ? 0u : rt0;
    const uint32_t ds = device.depth_stencil;
    snap.depth_stencil = (ds != 0u && ds == device.implicit_depth_id) ? 0xffffffffu : ds;
    return snap;
}

void d3d9_note_binding_refresh(bool, bool) {}
void d3d9_note_gl_present(D3d9Device &) {}
void d3d9_record_gl_draw(const D3d9Device &, const D3d9GlDrawTrace &) {}
bool d3d9_gl_draw_readback_requested(const D3d9Device &) {
    return false;
}
bool d3d9_gl_force_flat_fragment_requested(const D3d9Device &) {
    return false;
}

uint32_t guest_status_hresult(const Status &status) {
    switch (status.code) {
    case StatusCode::Ok:
        return 0u;
    case StatusCode::InvalidArgument:
    case StatusCode::InvalidData:
        return kD3dErrInvalidCall;
    case StatusCode::OutOfMemory:
        return kEOutOfMemory;
    case StatusCode::Unsupported:
    case StatusCode::NotAvailable:
        return kD3dErrNotAvailable;
    case StatusCode::DeviceLost:
        return kD3dErrDeviceLost;
    case StatusCode::DeviceNotReset:
        return kD3dErrDeviceNotReset;
    default:
        return kEFail;
    }
}

rust::Box<GuestTexture> new_guest_texture() {
    return rust::Box<GuestTexture>(new GuestTexture());
}

D3d9GuestTextureCreateResult guest_texture_prepare_create(std::size_t callbacks, uint32_t out,
                                                          uint32_t width, uint32_t height,
                                                          uint32_t levels, uint32_t usage,
                                                          uint32_t format, uint32_t pool,
                                                          bool shared_handle) {
    D3d9GuestTextureCreateResult res{};
    const auto *cb = as_callbacks(callbacks);
    if (!cb || !out || !cb->validate(cb->context, out, 4) || shared_handle || !width || !height) {
        res.status = err_status(StatusCode::InvalidArgument, "invalid texture create arguments");
        return res;
    }
    const uint32_t zero = 0;
    cb->write_words(cb->context, out, &zero, 1);
    res.status = ok_status();
    res.request = {D3d9TextureKind::Texture2D, width, height, 1u, levels, usage, format, pool};
    return res;
}

D3d9GuestSurfaceCreateResult
guest_surface_prepare_create(std::size_t callbacks, uint32_t out, uint32_t width, uint32_t height,
                             uint32_t format, bool offscreen, uint32_t pool_or_multisample,
                             uint32_t quality, bool lockable_or_discard, uint32_t usage,
                             bool shared_handle) {
    D3d9GuestSurfaceCreateResult res{};
    const auto *cb = as_callbacks(callbacks);
    if (!cb || !out || !cb->validate(cb->context, out, 4) || shared_handle || !width || !height) {
        res.status = err_status(StatusCode::InvalidArgument, "invalid surface create arguments");
        return res;
    }
    const uint32_t zero = 0;
    cb->write_words(cb->context, out, &zero, 1);
    res.status = ok_status();
    res.request.width = width;
    res.request.height = height;
    res.request.format = format;
    res.request.usage = offscreen ? 0u : usage;
    res.request.pool = offscreen ? pool_or_multisample : 0u;
    res.request.multisample_type = offscreen ? 0u : pool_or_multisample;
    res.request.multisample_quality = offscreen ? 0u : quality;
    res.request.lockable = offscreen ? true : (usage == 2u ? false : lockable_or_discard);
    res.request.discard = !offscreen && usage == 2u && lockable_or_discard;
    return res;
}

D3d9GuestRectRequestResult guest_rect_prepare(std::size_t callbacks, uint32_t out, uint32_t rect,
                                              uint32_t level, uint32_t flags) {
    D3d9GuestRectRequestResult res{};
    const auto *cb = as_callbacks(callbacks);
    if (!cb || !out || !cb->validate(cb->context, out, 8)) {
        res.status = err_status(StatusCode::InvalidArgument, "invalid LockRect output pointer");
        return res;
    }
    res.request.level = level;
    res.request.flags = flags;
    res.request.full_region = (rect == 0);
    if (rect != 0) {
        if (!cb->validate(cb->context, rect, 16)) {
            res.status = err_status(StatusCode::InvalidArgument, "invalid LockRect rect pointer");
            return res;
        }
        uint8_t raw[16]{};
        cb->read(cb->context, rect, raw, 16);
        std::memcpy(&res.request.left, raw + 0, 4);
        std::memcpy(&res.request.top, raw + 4, 4);
        std::memcpy(&res.request.right, raw + 8, 4);
        std::memcpy(&res.request.bottom, raw + 12, 4);
    }
    res.status = ok_status();
    return res;
}

Status guest_rect_lock(GuestTexture &state, D3d9Resource &resource, std::size_t callbacks,
                       const D3d9GuestRectRequest &request, uint32_t out) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return err_status(StatusCode::InvalidArgument, "missing guest memory callbacks");
    if ((resource.resource_type == 1u
             ? resource.surface_desc.format
             : resource.texture_desc.format) == d3d9_gl::null_render_target_format)
        return err_status(StatusCode::InvalidArgument, "NULL render targets are not lockable");
    state.ensure_shadow(resource);
    d3d9_gl::NativeTextureBox box{};
    const d3d9_gl::NativeTextureBox *box_ptr = nullptr;
    if (!request.full_region) {
        box = {request.left, request.top, request.right, request.bottom, 0, 1};
        box_ptr = &box;
    }
    const auto lock = state.native.lock_rect(state.shadow, state.shadow_id, shared_texture_budget(),
                                             to_native_memory(cb), 0u, request.level, box_ptr,
                                             request.flags, out);
    return texture_status_to_bridge(lock.status);
}

Status guest_rect_prepare_unlock(const GuestTexture &state, std::size_t, uint32_t level) {
    return state.native.locked(0u, level)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "texture level not locked");
}

Status guest_rect_unlock(GuestTexture &state, D3d9Resource &resource, std::size_t callbacks,
                         uint32_t level) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return err_status(StatusCode::InvalidArgument, "missing guest memory callbacks");
    const uint64_t before_gen = state.shadow.generation(state.shadow_id);
    const auto s = state.native.unlock(state.shadow, state.shadow_id, shared_texture_budget(),
                                       to_native_memory(cb), 0u, level);
    if (s != d3d9_gl::NativeGuestTextureStatus::ok)
        return texture_status_to_bridge(s);
    const uint64_t after_gen = state.shadow.generation(state.shadow_id);
    if (auto *lvl = resource.find_level(0u, level)) {
        if (after_gen != before_gen || lvl->bytes.empty()) {
            const auto snap = state.shadow.texture_snapshot(state.shadow_id, 0u, level);
            if (snap && snap.bytes && !snap.bytes->empty()) {
                lvl->bytes = snap.bytes;
                ++lvl->generation;
                state.shadow_generations[D3d9Resource::level_key(0u, level)] = lvl->generation;
            }
        }
    }
    return ok_status();
}

Status guest_texture_release(GuestTexture &state, std::size_t callbacks) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return ok_status();
    return texture_status_to_bridge(
        state.native.release(shared_texture_budget(), to_native_memory(cb)));
}

Status guest_surface_desc(const D3d9Resource &resource, std::size_t callbacks, uint32_t out,
                          uint32_t level, bool texture_view) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb || !out || !cb->validate(cb->context, out, 32))
        return err_status(StatusCode::InvalidArgument, "invalid D3DSURFACE_DESC pointer");
    uint32_t words[8]{};
    if (texture_view || resource.resource_type != 1u) {
        const auto *lvl = resource.find_level(0u, level);
        if (!lvl)
            return err_status(StatusCode::InvalidArgument, "invalid texture level");
        words[0] = resource.texture_desc.format;
        words[1] = 1u;
        words[2] = resource.texture_desc.usage;
        words[3] = resource.texture_desc.pool;
        words[4] = 0u;
        words[5] = 0u;
        words[6] = lvl->width;
        words[7] = lvl->height;
    } else {
        words[0] = resource.surface_desc.format;
        words[1] = 1u;
        words[2] = resource.surface_desc.usage;
        words[3] = resource.surface_desc.pool;
        words[4] = resource.surface_desc.multisample_type;
        words[5] = resource.surface_desc.multisample_quality;
        words[6] = resource.surface_desc.width;
        words[7] = resource.surface_desc.height;
    }
    return cb->write_words(cb->context, out, words, 8)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "failed to write D3DSURFACE_DESC");
}

rust::Box<GuestBuffer> new_guest_buffer() {
    return rust::Box<GuestBuffer>(new GuestBuffer());
}

rust::Box<GuestBufferBudget> new_guest_buffer_budget() {
    return rust::Box<GuestBufferBudget>(new GuestBufferBudget());
}

D3d9GuestBufferCreateResult guest_buffer_prepare_create(std::size_t callbacks, uint32_t out,
                                                        bool vertex, uint32_t length,
                                                        uint32_t usage, uint32_t format_or_fvf,
                                                        uint32_t pool, bool shared_handle) {
    D3d9GuestBufferCreateResult res{};
    const auto *cb = as_callbacks(callbacks);
    if (!cb || !out || !cb->validate(cb->context, out, 4) || shared_handle || !length) {
        res.status = err_status(StatusCode::InvalidArgument, "invalid buffer create arguments");
        return res;
    }
    const uint32_t zero = 0;
    cb->write_words(cb->context, out, &zero, 1);
    res.status = ok_status();
    res.request.kind = vertex ? D3d9BufferKind::Vertex : D3d9BufferKind::Index;
    res.request.size = length;
    res.request.usage = usage;
    res.request.pool = pool;
    res.request.fvf = vertex ? format_or_fvf : 0u;
    res.request.format = vertex ? 0u : format_or_fvf;
    return res;
}

Status guest_publish_interface(std::size_t callbacks, uint32_t out, uint32_t view) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb || !out || !cb->validate(cb->context, out, 4))
        return err_status(StatusCode::InvalidArgument, "invalid guest interface output pointer");
    return cb->write_words(cb->context, out, &view, 1)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "failed to write guest interface pointer");
}

Status guest_buffer_lock(GuestBuffer &buffer, GuestBufferBudget &budget, D3d9Resource &resource,
                         std::size_t callbacks, uint32_t offset, uint32_t size, uint32_t out,
                         uint32_t flags) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return err_status(StatusCode::InvalidArgument, "missing guest memory callbacks");
    buffer.ensure_shadow(resource);
    const auto r = buffer.native.lock(buffer.shadow, buffer.shadow_id, budget.native,
                                      to_native_memory(cb), offset, size, flags, out);
    return buffer_status_to_bridge(r.status);
}

Status guest_buffer_unlock(GuestBuffer &buffer, GuestBufferBudget &budget, D3d9Resource &resource,
                           std::size_t callbacks) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return err_status(StatusCode::InvalidArgument, "missing guest memory callbacks");
    const auto s =
        buffer.native.unlock(buffer.shadow, buffer.shadow_id, budget.native, to_native_memory(cb));
    if (s != d3d9_gl::NativeGuestBufferStatus::ok)
        return buffer_status_to_bridge(s);
    const auto snap = buffer.shadow.buffer_snapshot(buffer.shadow_id);
    if (snap && snap.bytes && !snap.bytes->empty())
        resource.buffer_bytes = *snap.bytes;
    return ok_status();
}

Status guest_buffer_sync(GuestBuffer &buffer, D3d9Resource &resource, std::size_t callbacks) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return err_status(StatusCode::InvalidArgument, "missing guest memory callbacks");
    const auto s = buffer.native.sync(buffer.shadow, buffer.shadow_id, to_native_memory(cb));
    if (s != d3d9_gl::NativeGuestBufferStatus::ok)
        return buffer_status_to_bridge(s);
    const auto snap = buffer.shadow.buffer_snapshot(buffer.shadow_id);
    if (snap && snap.bytes && !snap.bytes->empty())
        resource.buffer_bytes = *snap.bytes;
    return ok_status();
}

Status guest_buffer_release(GuestBuffer &buffer, GuestBufferBudget &budget, std::size_t callbacks) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return ok_status();
    return buffer_status_to_bridge(buffer.native.release(budget.native, to_native_memory(cb)));
}

Status guest_buffer_descriptor(const D3d9Resource &resource, std::size_t callbacks, uint32_t out,
                               bool vertex) {
    const auto *cb = as_callbacks(callbacks);
    const uint32_t byte_size = vertex ? 24u : 20u;
    if (!cb || !out || !cb->validate(cb->context, out, byte_size))
        return err_status(StatusCode::InvalidArgument, "invalid buffer desc output pointer");
    uint32_t words[6]{};
    words[0] = vertex ? 100u : resource.buffer_desc.format;
    words[1] = resource.resource_type;
    words[2] = resource.buffer_desc.usage;
    words[3] = resource.buffer_desc.pool;
    words[4] = resource.buffer_desc.size;
    words[5] = resource.buffer_desc.format;
    return cb->write_words(cb->context, out, words, vertex ? 6u : 5u)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "failed to write buffer descriptor");
}

rust::Box<D3d9Resource> new_d3d9_resource() {
    return rust::Box<D3d9Resource>(new D3d9Resource());
}

Status d3d9_create_buffer(const D3d9Device &, D3d9Resource &resource,
                          const D3d9BufferRequest &request) {
    if (!request.size)
        return err_status(StatusCode::InvalidArgument, "buffer length must be non-zero");
    if (request.kind == D3d9BufferKind::Index && request.format != kFmtIndex16 &&
        request.format != kFmtIndex32)
        return err_status(StatusCode::InvalidArgument, "unsupported index buffer format");
    resource.resource_type = request.kind == D3d9BufferKind::Vertex ? 6u : 7u;
    resource.buffer_desc.kind = request.kind;
    resource.buffer_desc.format =
        request.kind == D3d9BufferKind::Vertex ? request.fvf : request.format;
    resource.buffer_desc.usage = request.usage;
    resource.buffer_desc.pool = request.pool;
    resource.buffer_desc.size = request.size;
    resource.buffer_desc.generation = 1;
    resource.buffer_bytes.assign(request.size, 0u);
    return ok_status();
}

D3d9TextureCreateResult d3d9_create_texture(const D3d9Device &, D3d9Resource &resource,
                                            const D3d9TextureRequest &request) {
    D3d9TextureCreateResult out{};
    if (!request.width || !request.height ||
        (request.kind == D3d9TextureKind::Volume && !request.depth)) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid texture dimensions");
        return out;
    }
    const bool null_rt = request.format == d3d9_gl::null_render_target_format;
    if (null_rt && (request.kind != D3d9TextureKind::Texture2D || request.usage != 1u ||
                    request.pool != 0u || request.levels != 1u || request.shared_handle)) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid NULL render-target texture");
        return out;
    }
    const uint32_t depth = request.kind == D3d9TextureKind::Volume ? request.depth : 1u;
    const uint32_t faces = request.kind == D3d9TextureKind::Cube ? 6u : 1u;
    const bool single_mip_usage = (request.usage & (0x00000002u | 0x00000400u)) != 0u;
    const uint32_t levels =
        single_mip_usage ? 1u
                         : compute_mip_levels(request.width, request.height, depth, request.levels);
    const uint32_t rtype = request.kind == D3d9TextureKind::Cube     ? 5u
                           : request.kind == D3d9TextureKind::Volume ? 4u
                                                                     : 3u;
    resource.resource_type = rtype;
    resource.texture_desc = {request.format, rtype,          request.usage, request.pool,
                             request.width,  request.height, depth,         levels};
    resource.levels.clear();
    for (uint32_t face = 0; face < faces; ++face) {
        uint32_t w = request.width, h = request.height, d = depth;
        for (uint32_t lvl = 0; lvl < levels; ++lvl) {
            uint32_t pitch = 0, slice_pitch = 0;
            if (!null_rt && !format_layout(request.format, w, h, pitch, slice_pitch)) {
                out.status = err_status(StatusCode::Unsupported, "unsupported texture format");
                return out;
            }
            const uint64_t total = uint64_t(slice_pitch) * d;
            if (total > 256ull * 1024ull * 1024ull) {
                out.status = err_status(StatusCode::OutOfMemory, "texture allocation too large");
                return out;
            }
            D3d9Resource::SubLevel sl{};
            sl.width = w;
            sl.height = h;
            sl.depth = d;
            sl.pitch = pitch;
            sl.slice_pitch = slice_pitch;
            sl.bytes.assign(size_t(total), 0u);
            resource.levels[D3d9Resource::level_key(face, lvl)] = std::move(sl);
            w = std::max(1u, w / 2u);
            h = std::max(1u, h / 2u);
            d = std::max(1u, d / 2u);
        }
    }
    out.status = ok_status();
    out.no_autogen = false;
    return out;
}

Status d3d9_create_surface(const D3d9Device &, D3d9Resource &resource,
                           const D3d9SurfaceRequest &request) {
    const bool null_rt = request.format == d3d9_gl::null_render_target_format;
    if (null_rt && (!request.width || !request.height || request.usage != 1u ||
                    request.pool != 0u || request.multisample_type || request.multisample_quality ||
                    request.lockable || request.shared_handle))
        return err_status(StatusCode::InvalidArgument, "invalid NULL render-target surface");
    uint32_t pitch = 0, slice_pitch = 0;
    if (!null_rt &&
        !format_layout(request.format, request.width, request.height, pitch, slice_pitch))
        return err_status(StatusCode::Unsupported, "unsupported surface format");
    resource.resource_type = 1u;
    resource.surface_desc = {request.format,
                             1u,
                             request.usage,
                             request.pool,
                             request.multisample_type,
                             request.multisample_quality,
                             request.width,
                             request.height};
    resource.levels.clear();
    D3d9Resource::SubLevel sl{};
    sl.width = request.width;
    sl.height = request.height;
    sl.depth = 1u;
    sl.pitch = pitch;
    sl.slice_pitch = slice_pitch;
    sl.bytes.assign(slice_pitch, 0u);
    resource.levels[D3d9Resource::level_key(0u, 0u)] = std::move(sl);
    return ok_status();
}

namespace {

constexpr uint32_t kD3dxDefault = 0xffffffffu;
constexpr uint32_t kD3dxDefaultNonPow2 = 0xfffffffeu;
constexpr uint32_t kD3dxFromFile = 0xfffffffdu;
constexpr uint32_t kD3dxIffBmp = 0u;
constexpr uint32_t kD3dxIffJpg = 1u;
constexpr uint32_t kD3dxIffTga = 2u;
constexpr uint32_t kD3dxIffPng = 3u;
constexpr uint32_t kD3dxIffDds = 4u;
constexpr uint32_t kD3dxIffDib = 6u;
constexpr int kD3dxJpegQuality = 90;

uint32_t read_le32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint16_t read_le16(const uint8_t *p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}
uint32_t read_be32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
uint32_t next_pow2(uint32_t v) {
    if (v <= 1u)
        return 1u;
    uint32_t p = 1u;
    while (p < v && p <= (1u << 30))
        p <<= 1u;
    return p;
}

uint32_t classify_dds_fmt(uint32_t flags, uint32_t fourcc, uint32_t bpp, uint32_t r, uint32_t g,
                          uint32_t b, uint32_t a) {
    if (flags & 0x4u) {
        switch (fourcc) {
        case 0x31545844u:
            return kFmtDxt1;
        case 0x32545844u:
            return 0x32545844u;
        case 0x33545844u:
            return kFmtDxt3;
        case 0x34545844u:
            return 0x34545844u;
        case 0x35545844u:
            return kFmtDxt5;
        case 111u:
        case 112u:
        case 113u:
        case 114u:
        case 115u:
        case 116u:
            return fourcc;
        default:
            return 0u;
        }
    }
    if (flags & 0x20000u) {
        if (bpp == 8u && r == 0xffu && a == 0u)
            return kFmtL8;
        if (bpp == 16u && r == 0xffu && a == 0xff00u)
            return kFmtA8L8;
        return 0u;
    }
    if (flags & 0x40u) {
        if (bpp == 32u && r == 0x00ff0000u && g == 0x0000ff00u && b == 0x000000ffu)
            return a == 0xff000000u ? kFmtA8R8G8B8 : kFmtX8R8G8B8;
        if (bpp == 32u && r == 0x000000ffu && g == 0x0000ff00u && b == 0x00ff0000u)
            return a == 0xff000000u ? kFmtA8B8G8R8 : kFmtX8B8G8R8;
        if (bpp == 24u && r == 0x00ff0000u && g == 0x0000ff00u && b == 0x000000ffu)
            return kFmtR8G8B8;
        if (bpp == 16u && r == 0xf800u && g == 0x07e0u && b == 0x001fu)
            return kFmtR5G6B5;
        if (bpp == 16u && r == 0x7c00u && g == 0x03e0u && b == 0x001fu)
            return a == 0x8000u ? kFmtA1R5G5B5 : 24u;
        if (bpp == 16u && r == 0x0f00u && g == 0x00f0u && b == 0x000fu && a == 0xf000u)
            return kFmtA4R4G4B4;
    }
    if (bpp == 8u && a == 0xffu)
        return kFmtA8;
    return 0u;
}

struct DecodedImage {
    D3dxImageInfo info{};
    D3d9TextureKind kind = D3d9TextureKind::Texture2D;
    // faces[face][level]
    std::vector<std::vector<std::vector<uint8_t>>> faces;
};

bool decode_dds_image(const uint8_t *data, size_t size, DecodedImage &out, std::string &err) {
    if (size < 128u || read_le32(data) != 0x20534444u) {
        err = "invalid DDS header";
        return false;
    }
    if (read_le32(data + 4) != 124u || read_le32(data + 76) != 32u) {
        err = "invalid DDS header sizes";
        return false;
    }
    const uint32_t dds_flags = read_le32(data + 8);
    const uint32_t height = read_le32(data + 12);
    const uint32_t width = read_le32(data + 16);
    const uint32_t caps2 = read_le32(data + 112);
    const bool is_cube = (caps2 & 0x200u) != 0;
    const bool is_volume = (caps2 & 0x200000u) != 0;
    if (!width || !height || (is_cube && is_volume)) {
        err = "invalid DDS dimensions";
        return false;
    }
    const uint32_t depth = is_volume ? std::max(1u, read_le32(data + 24)) : 1u;
    const uint32_t raw_levels = (dds_flags & 0x20000u) ? read_le32(data + 28) : 1u;
    const uint32_t max_levels = compute_mip_levels(width, height, depth, 0u);
    const uint32_t levels = std::clamp(raw_levels ? raw_levels : 1u, 1u, max_levels);
    const uint32_t pf_flags = read_le32(data + 80);
    const uint32_t fourcc = read_le32(data + 84);
    const uint32_t bpp = read_le32(data + 88);
    const uint32_t fmt =
        classify_dds_fmt(pf_flags, fourcc, bpp, read_le32(data + 92), read_le32(data + 96),
                         read_le32(data + 100), read_le32(data + 104));
    if (!fmt) {
        err = "unsupported DDS pixel format";
        return false;
    }
    out.kind = is_cube ? D3d9TextureKind::Cube
                       : (is_volume ? D3d9TextureKind::Volume : D3d9TextureKind::Texture2D);
    out.info.width = width;
    out.info.height = height;
    out.info.depth = depth;
    out.info.mip_levels = levels;
    out.info.format = fmt;
    out.info.resource_type = is_cube ? 5u : (is_volume ? 4u : 3u);
    out.info.image_file_format = kD3dxIffDds;

    size_t offset = 128u;
    const uint32_t face_count = is_cube ? 6u : 1u;
    out.faces.resize(face_count);
    for (uint32_t f = 0; f < face_count; ++f) {
        out.faces[f].resize(levels);
        for (uint32_t l = 0; l < levels; ++l) {
            const uint32_t lw = l < 32u ? std::max(1u, width >> l) : 1u;
            const uint32_t lh = l < 32u ? std::max(1u, height >> l) : 1u;
            const uint32_t ld = l < 32u ? std::max(1u, depth >> l) : 1u;
            uint32_t p = 0, sp = 0;
            if (!format_layout(fmt, lw, lh, p, sp)) {
                err = "unsupported DDS level layout";
                return false;
            }
            const uint64_t bytes64 = uint64_t(sp) * uint64_t(ld);
            if (bytes64 > size - offset) {
                err = "truncated DDS payload";
                return false;
            }
            const size_t bytes_needed = size_t(bytes64);
            out.faces[f][l].assign(data + offset, data + offset + bytes_needed);
            offset += bytes_needed;
        }
    }
    return true;
}

bool decode_png_image(const uint8_t *data, size_t size, DecodedImage &out, std::string &err) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (size < 33u || std::memcmp(data, sig, 8u) != 0) {
        err = "not a PNG";
        return false;
    }
    uint32_t w = 0, h = 0;
    uint8_t bit_depth = 0, color_type = 0, interlace = 0;
    std::vector<uint8_t> idat;
    std::vector<uint8_t> plte;
    std::vector<uint8_t> trns;
    size_t pos = 8u;
    while (pos + 12u <= size) {
        const uint32_t len = read_be32(data + pos);
        const uint8_t *type = data + pos + 4u;
        pos += 8u;
        if (uint64_t(len) + 4u > size - pos) {
            err = "truncated PNG chunk";
            return false;
        }
        if (std::memcmp(type, "IHDR", 4) == 0 && len >= 13u) {
            w = read_be32(data + pos);
            h = read_be32(data + pos + 4u);
            bit_depth = data[pos + 8u];
            color_type = data[pos + 9u];
            interlace = data[pos + 12u];
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            plte.assign(data + pos, data + pos + len);
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            trns.assign(data + pos, data + pos + len);
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), data + pos, data + pos + len);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        pos += len + 4u;
    }
    if (!w || !h || w > 16384u || h > 16384u || bit_depth != 8u || interlace != 0u ||
        idat.empty()) {
        err = "unsupported PNG parameters";
        return false;
    }
    uint32_t bpp = 0;
    if (color_type == 0u || color_type == 3u)
        bpp = 1u;
    else if (color_type == 2u)
        bpp = 3u;
    else if (color_type == 4u)
        bpp = 2u;
    else if (color_type == 6u)
        bpp = 4u;
    else {
        err = "unsupported PNG color type";
        return false;
    }
    size_t raw_len = 0;
    void *raw_ptr = tinfl_decompress_mem_to_heap(idat.data(), idat.size(), &raw_len,
                                                 TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (!raw_ptr) {
        err = "PNG zlib decompression failed";
        return false;
    }
    const size_t stride = size_t(w) * bpp;
    if (raw_len < (stride + 1u) * size_t(h)) {
        mz_free(raw_ptr);
        err = "PNG decompressed size mismatch";
        return false;
    }
    const auto *src = static_cast<const uint8_t *>(raw_ptr);
    std::vector<uint8_t> recon(stride * size_t(h), 0u);
    auto paeth = [](int a, int b, int c) -> uint8_t {
        const int p = a + b - c;
        const int pa = std::abs(p - a);
        const int pb = std::abs(p - b);
        const int pc = std::abs(p - c);
        return uint8_t((pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c));
    };
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t filter = src[y * (stride + 1u)];
        const uint8_t *row_in = src + y * (stride + 1u) + 1u;
        uint8_t *row_out = recon.data() + y * stride;
        const uint8_t *prev = y ? (recon.data() + (y - 1u) * stride) : nullptr;
        for (size_t x = 0; x < stride; ++x) {
            const int a = x >= bpp ? row_out[x - bpp] : 0;
            const int b = prev ? prev[x] : 0;
            const int c = (prev && x >= bpp) ? prev[x - bpp] : 0;
            uint8_t v = row_in[x];
            if (filter == 1u)
                v = uint8_t(v + a);
            else if (filter == 2u)
                v = uint8_t(v + b);
            else if (filter == 3u)
                v = uint8_t(v + ((a + b) >> 1));
            else if (filter == 4u)
                v = uint8_t(v + paeth(a, b, c));
            row_out[x] = v;
        }
    }
    mz_free(raw_ptr);

    std::vector<uint8_t> argb(size_t(w) * size_t(h) * 4u);
    for (size_t i = 0; i < size_t(w) * size_t(h); ++i) {
        uint8_t r = 0, g = 0, b = 0, a = 255u;
        if (color_type == 0u) {
            r = g = b = recon[i];
        } else if (color_type == 2u) {
            r = recon[i * 3u];
            g = recon[i * 3u + 1u];
            b = recon[i * 3u + 2u];
        } else if (color_type == 3u) {
            const size_t idx = recon[i];
            if (idx * 3u + 2u < plte.size()) {
                r = plte[idx * 3u];
                g = plte[idx * 3u + 1u];
                b = plte[idx * 3u + 2u];
            }
            if (idx < trns.size())
                a = trns[idx];
        } else if (color_type == 4u) {
            r = g = b = recon[i * 2u];
            a = recon[i * 2u + 1u];
        } else if (color_type == 6u) {
            r = recon[i * 4u];
            g = recon[i * 4u + 1u];
            b = recon[i * 4u + 2u];
            a = recon[i * 4u + 3u];
        }
        argb[i * 4u + 0u] = b;
        argb[i * 4u + 1u] = g;
        argb[i * 4u + 2u] = r;
        argb[i * 4u + 3u] = a;
    }
    out.kind = D3d9TextureKind::Texture2D;
    out.info = {w, h, 1u, 1u, kFmtA8R8G8B8, 3u, kD3dxIffPng};
    out.faces = {{std::move(argb)}};
    return true;
}

bool decode_bmp_image(const uint8_t *data, size_t size, DecodedImage &out, std::string &err) {
    if (size < 54u || data[0] != 'B' || data[1] != 'M') {
        err = "not a BMP";
        return false;
    }
    const uint32_t data_off = read_le32(data + 10u);
    const int32_t w = int32_t(read_le32(data + 18u));
    const int32_t raw_h = int32_t(read_le32(data + 22u));
    const uint16_t bpp = read_le16(data + 28u);
    const uint32_t comp = read_le32(data + 30u);
    if (w <= 0 || raw_h == 0 || (bpp != 24u && bpp != 32u) || (comp != 0u && comp != 3u)) {
        err = "unsupported BMP format";
        return false;
    }
    const uint64_t h64 = raw_h < 0 ? uint64_t(-int64_t(raw_h)) : uint64_t(raw_h);
    if (uint64_t(w) > 16384u || h64 > 16384u) {
        err = "BMP dimensions too large";
        return false;
    }
    const uint32_t h = uint32_t(h64);
    const bool top_down = raw_h < 0;
    const size_t row_bytes = ((size_t(w) * bpp + 31u) / 32u) * 4u;
    if (data_off > size || uint64_t(row_bytes) * h > size - data_off) {
        err = "truncated BMP";
        return false;
    }
    std::vector<uint8_t> argb(size_t(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t sy = top_down ? y : (h - 1u - y);
        const uint8_t *src = data + data_off + size_t(sy) * row_bytes;
        uint8_t *dst = argb.data() + size_t(y) * size_t(w) * 4u;
        for (uint32_t x = 0; x < uint32_t(w); ++x) {
            dst[x * 4u + 0u] = src[x * (bpp / 8u) + 0u];
            dst[x * 4u + 1u] = src[x * (bpp / 8u) + 1u];
            dst[x * 4u + 2u] = src[x * (bpp / 8u) + 2u];
            dst[x * 4u + 3u] = bpp == 32u ? src[x * 4u + 3u] : 255u;
        }
    }
    out.kind = D3d9TextureKind::Texture2D;
    out.info = {uint32_t(w), h, 1u, 1u, kFmtA8R8G8B8, 3u, kD3dxIffBmp};
    out.faces = {{std::move(argb)}};
    return true;
}

bool decode_tga_image(const uint8_t *data, size_t size, DecodedImage &out, std::string &err) {
    if (size < 18u) {
        err = "truncated TGA";
        return false;
    }
    const uint8_t id_len = data[0];
    const uint8_t cmap_type = data[1];
    const uint8_t img_type = data[2];
    const uint16_t w = read_le16(data + 12u);
    const uint16_t h = read_le16(data + 14u);
    const uint8_t bpp = data[16];
    const uint8_t desc = data[17];
    if (cmap_type != 0u || (img_type != 2u && img_type != 10u) || !w || !h ||
        (bpp != 24u && bpp != 32u)) {
        err = "unsupported TGA format";
        return false;
    }
    const bool top_down = (desc & 0x20u) != 0;
    size_t pos = 18u + id_len;
    const size_t px_bytes = bpp / 8u;
    const size_t total = size_t(w) * size_t(h);
    std::vector<uint8_t> argb(total * 4u);
    size_t i = 0;
    auto write_px = [&](size_t idx, const uint8_t *p) {
        const size_t x = idx % w;
        const size_t y_raw = idx / w;
        const size_t y = top_down ? y_raw : (h - 1u - y_raw);
        uint8_t *dst = argb.data() + (y * w + x) * 4u;
        dst[0] = p[0];
        dst[1] = p[1];
        dst[2] = p[2];
        dst[3] = bpp == 32u ? p[3] : 255u;
    };
    if (img_type == 2u) {
        if (pos + total * px_bytes > size) {
            err = "truncated TGA data";
            return false;
        }
        for (; i < total; ++i, pos += px_bytes)
            write_px(i, data + pos);
    } else {
        while (i < total && pos < size) {
            const uint8_t hdr = data[pos++];
            const size_t cnt = (hdr & 0x7fu) + 1u;
            if (hdr & 0x80u) {
                if (pos + px_bytes > size)
                    break;
                for (size_t k = 0; k < cnt && i < total; ++k, ++i)
                    write_px(i, data + pos);
                pos += px_bytes;
            } else {
                if (pos + cnt * px_bytes > size)
                    break;
                for (size_t k = 0; k < cnt && i < total; ++k, ++i, pos += px_bytes)
                    write_px(i, data + pos);
            }
        }
        if (i != total) {
            err = "truncated RLE TGA";
            return false;
        }
    }
    out.kind = D3d9TextureKind::Texture2D;
    out.info = {w, h, 1u, 1u, kFmtA8R8G8B8, 3u, kD3dxIffTga};
    out.faces = {{std::move(argb)}};
    return true;
}

bool decode_any_image(rust::Slice<const uint8_t> bytes, DecodedImage &out, std::string &err) {
    if (bytes.empty()) {
        err = "empty image buffer";
        return false;
    }
    const uint8_t *d = bytes.data();
    const size_t n = bytes.size();
    if (n >= 4u && read_le32(d) == 0x20534444u)
        return decode_dds_image(d, n, out, err);
    if (n >= 8u && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G')
        return decode_png_image(d, n, out, err);
    if (n >= 2u && d[0] == 'B' && d[1] == 'M')
        return decode_bmp_image(d, n, out, err);
    if (n >= 3u && d[0] == 0xff && d[1] == 0xd8 && d[2] == 0xff) {
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> bgra;
        if (!image_codec::decode_jpeg(d, n, w, h, bgra)) {
            err = "invalid JPEG";
            return false;
        }
        out.kind = D3d9TextureKind::Texture2D;
        out.info = {w, h, 1u, 1u, kFmtX8R8G8B8, 3u, kD3dxIffJpg};
        out.faces = {{std::move(bgra)}};
        return true;
    }
    return decode_tga_image(d, n, out, err);
}

std::vector<uint8_t> scale_argb_bilinear(const std::vector<uint8_t> &src, uint32_t sw, uint32_t sh,
                                         uint32_t dw, uint32_t dh) {
    if (sw == dw && sh == dh)
        return src;
    std::vector<uint8_t> dst(size_t(dw) * size_t(dh) * 4u);
    for (uint32_t y = 0; y < dh; ++y) {
        const double fy = (double(y) + 0.5) * double(sh) / double(dh) - 0.5;
        const uint32_t y0 = uint32_t(std::clamp(int(std::floor(fy)), 0, int(sh) - 1));
        const uint32_t y1 = std::min(sh - 1u, y0 + 1u);
        const double ty = std::clamp(fy - double(y0), 0.0, 1.0);
        for (uint32_t x = 0; x < dw; ++x) {
            const double fx = (double(x) + 0.5) * double(sw) / double(dw) - 0.5;
            const uint32_t x0 = uint32_t(std::clamp(int(std::floor(fx)), 0, int(sw) - 1));
            const uint32_t x1 = std::min(sw - 1u, x0 + 1u);
            const double tx = std::clamp(fx - double(x0), 0.0, 1.0);
            const uint8_t *p00 = src.data() + (size_t(y0) * sw + x0) * 4u;
            const uint8_t *p10 = src.data() + (size_t(y0) * sw + x1) * 4u;
            const uint8_t *p01 = src.data() + (size_t(y1) * sw + x0) * 4u;
            const uint8_t *p11 = src.data() + (size_t(y1) * sw + x1) * 4u;
            uint8_t *o = dst.data() + (size_t(y) * dw + x) * 4u;
            for (int c = 0; c < 4; ++c) {
                const double v0 = p00[c] * (1.0 - tx) + p10[c] * tx;
                const double v1 = p01[c] * (1.0 - tx) + p11[c] * tx;
                o[c] = uint8_t(std::clamp(std::lround(v0 * (1.0 - ty) + v1 * ty), 0L, 255L));
            }
        }
    }
    return dst;
}

std::vector<uint8_t> downsample_argb_box(const std::vector<uint8_t> &src, uint32_t sw, uint32_t sh,
                                         uint32_t dw, uint32_t dh) {
    std::vector<uint8_t> dst(size_t(dw) * size_t(dh) * 4u);
    for (uint32_t y = 0; y < dh; ++y) {
        const uint32_t y0 = std::min(sh - 1u, y * 2u);
        const uint32_t y1 = std::min(sh - 1u, y0 + 1u);
        for (uint32_t x = 0; x < dw; ++x) {
            const uint32_t x0 = std::min(sw - 1u, x * 2u);
            const uint32_t x1 = std::min(sw - 1u, x0 + 1u);
            const uint8_t *p00 = src.data() + (size_t(y0) * sw + x0) * 4u;
            const uint8_t *p10 = src.data() + (size_t(y0) * sw + x1) * 4u;
            const uint8_t *p01 = src.data() + (size_t(y1) * sw + x0) * 4u;
            const uint8_t *p11 = src.data() + (size_t(y1) * sw + x1) * 4u;
            uint8_t *o = dst.data() + (size_t(y) * dw + x) * 4u;
            for (int c = 0; c < 4; ++c)
                o[c] = uint8_t((uint32_t(p00[c]) + p10[c] + p01[c] + p11[c] + 2u) / 4u);
        }
    }
    return dst;
}

void unpack_rgb565(uint16_t c, uint8_t &r, uint8_t &g, uint8_t &b) {
    const uint8_t r5 = uint8_t((c >> 11) & 0x1fu);
    const uint8_t g6 = uint8_t((c >> 5) & 0x3fu);
    const uint8_t b5 = uint8_t(c & 0x1fu);
    r = uint8_t((r5 << 3) | (r5 >> 2));
    g = uint8_t((g6 << 2) | (g6 >> 4));
    b = uint8_t((b5 << 3) | (b5 >> 2));
}

uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return uint16_t(((uint16_t(r >> 3) & 0x1fu) << 11) | ((uint16_t(g >> 2) & 0x3fu) << 5) |
                    (uint16_t(b >> 3) & 0x1fu));
}

bool decode_to_argb(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *src, size_t src_bytes,
                    std::vector<uint8_t> &argb) {
    uint32_t pitch = 0, slice_pitch = 0;
    if (!format_layout(fmt, w, h, pitch, slice_pitch) || src_bytes < slice_pitch)
        return false;
    const size_t pixels = size_t(w) * size_t(h);
    argb.assign(pixels * 4u, 0u);
    if (fmt == kFmtA8R8G8B8) {
        std::memcpy(argb.data(), src, pixels * 4u);
        return true;
    }
    if (fmt == kFmtX8R8G8B8) {
        std::memcpy(argb.data(), src, pixels * 4u);
        for (size_t i = 0; i < pixels; ++i)
            argb[i * 4u + 3u] = 255u;
        return true;
    }
    if (fmt == kFmtA8B8G8R8 || fmt == kFmtX8B8G8R8) {
        for (size_t i = 0; i < pixels; ++i) {
            argb[i * 4u + 0u] = src[i * 4u + 2u];
            argb[i * 4u + 1u] = src[i * 4u + 1u];
            argb[i * 4u + 2u] = src[i * 4u + 0u];
            argb[i * 4u + 3u] = fmt == kFmtA8B8G8R8 ? src[i * 4u + 3u] : 255u;
        }
        return true;
    }
    if (fmt == kFmtR8G8B8) {
        for (size_t i = 0; i < pixels; ++i) {
            argb[i * 4u + 0u] = src[i * 3u + 0u];
            argb[i * 4u + 1u] = src[i * 3u + 1u];
            argb[i * 4u + 2u] = src[i * 3u + 2u];
            argb[i * 4u + 3u] = 255u;
        }
        return true;
    }
    if (fmt == kFmtR5G6B5) {
        for (size_t i = 0; i < pixels; ++i) {
            uint8_t r, g, b;
            unpack_rgb565(read_le16(src + i * 2u), r, g, b);
            argb[i * 4u + 0u] = b;
            argb[i * 4u + 1u] = g;
            argb[i * 4u + 2u] = r;
            argb[i * 4u + 3u] = 255u;
        }
        return true;
    }
    if (fmt == kFmtA1R5G5B5 || fmt == kFmtX1R5G5B5) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint16_t v = read_le16(src + i * 2u);
            const uint8_t r5 = uint8_t((v >> 10) & 0x1fu);
            const uint8_t g5 = uint8_t((v >> 5) & 0x1fu);
            const uint8_t b5 = uint8_t(v & 0x1fu);
            argb[i * 4u + 0u] = uint8_t((b5 << 3) | (b5 >> 2));
            argb[i * 4u + 1u] = uint8_t((g5 << 3) | (g5 >> 2));
            argb[i * 4u + 2u] = uint8_t((r5 << 3) | (r5 >> 2));
            argb[i * 4u + 3u] = (fmt == kFmtX1R5G5B5 || (v & 0x8000u)) ? 255u : 0u;
        }
        return true;
    }
    if (fmt == kFmtA4R4G4B4 || fmt == kFmtX4R4G4B4) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint16_t v = read_le16(src + i * 2u);
            argb[i * 4u + 0u] = uint8_t((v & 0xfu) * 17u);
            argb[i * 4u + 1u] = uint8_t(((v >> 4) & 0xfu) * 17u);
            argb[i * 4u + 2u] = uint8_t(((v >> 8) & 0xfu) * 17u);
            argb[i * 4u + 3u] = fmt == kFmtX4R4G4B4 ? 255u : uint8_t(((v >> 12) & 0xfu) * 17u);
        }
        return true;
    }
    if (fmt == kFmtA8) {
        for (size_t i = 0; i < pixels; ++i)
            argb[i * 4u + 3u] = src[i];
        return true;
    }
    if (fmt == kFmtL8) {
        for (size_t i = 0; i < pixels; ++i) {
            argb[i * 4u + 0u] = src[i];
            argb[i * 4u + 1u] = src[i];
            argb[i * 4u + 2u] = src[i];
            argb[i * 4u + 3u] = 255u;
        }
        return true;
    }
    if (fmt == kFmtA8L8) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint8_t l = src[i * 2u];
            argb[i * 4u + 0u] = l;
            argb[i * 4u + 1u] = l;
            argb[i * 4u + 2u] = l;
            argb[i * 4u + 3u] = src[i * 2u + 1u];
        }
        return true;
    }
    if (fmt == kFmtL16) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint8_t l = uint8_t(read_le16(src + i * 2u) >> 8);
            argb[i * 4u + 0u] = l;
            argb[i * 4u + 1u] = l;
            argb[i * 4u + 2u] = l;
            argb[i * 4u + 3u] = 255u;
        }
        return true;
    }
    if (is_dxt_format(fmt)) {
        const uint32_t bw = (w + 3u) / 4u;
        const uint32_t bh = (h + 3u) / 4u;
        const uint32_t block_bytes = fmt == kFmtDxt1 ? 8u : 16u;
        for (uint32_t by = 0; by < bh; ++by) {
            for (uint32_t bx = 0; bx < bw; ++bx) {
                const uint8_t *blk = src + (size_t(by) * bw + bx) * block_bytes;
                const uint8_t *cblk = fmt == kFmtDxt1 ? blk : (blk + 8u);
                const uint16_t c0 = read_le16(cblk + 0u);
                const uint16_t c1 = read_le16(cblk + 2u);
                const uint32_t idx = read_le32(cblk + 4u);
                uint8_t pal[4][4]{};
                unpack_rgb565(c0, pal[0][2], pal[0][1], pal[0][0]);
                pal[0][3] = 255u;
                unpack_rgb565(c1, pal[1][2], pal[1][1], pal[1][0]);
                pal[1][3] = 255u;
                if (fmt != kFmtDxt1 || c0 > c1) {
                    for (int ch = 0; ch < 3; ++ch) {
                        pal[2][ch] = uint8_t((2u * pal[0][ch] + pal[1][ch] + 1u) / 3u);
                        pal[3][ch] = uint8_t((pal[0][ch] + 2u * pal[1][ch] + 1u) / 3u);
                    }
                    pal[2][3] = pal[3][3] = 255u;
                } else {
                    for (int ch = 0; ch < 3; ++ch)
                        pal[2][ch] = uint8_t((uint32_t(pal[0][ch]) + pal[1][ch]) / 2u);
                    pal[2][3] = 255u;
                    pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0u;
                }
                uint8_t a_lut[8]{};
                uint64_t a_bits = 0;
                if (fmt == kFmtDxt4 || fmt == kFmtDxt5) {
                    a_lut[0] = blk[0];
                    a_lut[1] = blk[1];
                    if (a_lut[0] > a_lut[1]) {
                        for (int k = 1; k <= 6; ++k)
                            a_lut[k + 1] = uint8_t(
                                ((7 - k) * uint32_t(a_lut[0]) + k * uint32_t(a_lut[1]) + 3u) / 7u);
                    } else {
                        for (int k = 1; k <= 4; ++k)
                            a_lut[k + 1] = uint8_t(
                                ((5 - k) * uint32_t(a_lut[0]) + k * uint32_t(a_lut[1]) + 2u) / 5u);
                        a_lut[6] = 0u;
                        a_lut[7] = 255u;
                    }
                    for (int k = 0; k < 6; ++k)
                        a_bits |= uint64_t(blk[2 + k]) << (k * 8);
                }
                for (uint32_t py = 0; py < 4u; ++py) {
                    const uint32_t y = by * 4u + py;
                    if (y >= h)
                        continue;
                    for (uint32_t px = 0; px < 4u; ++px) {
                        const uint32_t x = bx * 4u + px;
                        if (x >= w)
                            continue;
                        const uint32_t bit_i = py * 4u + px;
                        const uint32_t ci = (idx >> (bit_i * 2u)) & 3u;
                        uint8_t b = pal[ci][0], g = pal[ci][1], r = pal[ci][2], a = pal[ci][3];
                        if (fmt == kFmtDxt2 || fmt == kFmtDxt3) {
                            const uint8_t a4 =
                                uint8_t((blk[bit_i / 2u] >> ((bit_i & 1u) * 4u)) & 0xfu);
                            a = uint8_t(a4 * 17u);
                        } else if (fmt == kFmtDxt4 || fmt == kFmtDxt5) {
                            a = a_lut[(a_bits >> (bit_i * 3u)) & 7u];
                        }
                        if ((fmt == kFmtDxt2 || fmt == kFmtDxt4) && a > 0u && a < 255u) {
                            r = uint8_t(std::min(255u, (uint32_t(r) * 255u + a / 2u) / a));
                            g = uint8_t(std::min(255u, (uint32_t(g) * 255u + a / 2u) / a));
                            b = uint8_t(std::min(255u, (uint32_t(b) * 255u + a / 2u) / a));
                        }
                        uint8_t *o = argb.data() + (size_t(y) * w + x) * 4u;
                        o[0] = b;
                        o[1] = g;
                        o[2] = r;
                        o[3] = a;
                    }
                }
            }
        }
        return true;
    }
    return false;
}

void encode_dxt_color_block(const uint8_t block_bgra[16][4], bool punchthrough_alpha,
                            uint8_t out[8]) {
    uint8_t min_r = 255, min_g = 255, min_b = 255;
    uint8_t max_r = 0, max_g = 0, max_b = 0;
    bool has_transparent = false;
    bool has_opaque = false;
    for (int i = 0; i < 16; ++i) {
        if (punchthrough_alpha && block_bgra[i][3] < 128u) {
            has_transparent = true;
            continue;
        }
        has_opaque = true;
        min_b = std::min(min_b, block_bgra[i][0]);
        min_g = std::min(min_g, block_bgra[i][1]);
        min_r = std::min(min_r, block_bgra[i][2]);
        max_b = std::max(max_b, block_bgra[i][0]);
        max_g = std::max(max_g, block_bgra[i][1]);
        max_r = std::max(max_r, block_bgra[i][2]);
    }
    if (!has_opaque) {
        std::memset(out, 0, 8u);
        if (punchthrough_alpha) {
            out[4] = out[5] = out[6] = out[7] = 0xffu;
        }
        return;
    }
    uint16_t c0 = pack_rgb565(max_r, max_g, max_b);
    uint16_t c1 = pack_rgb565(min_r, min_g, min_b);
    if (punchthrough_alpha && has_transparent) {
        if (c0 > c1)
            std::swap(c0, c1);
    } else if (c0 < c1) {
        std::swap(c0, c1);
    }
    uint8_t pal[4][3]{};
    unpack_rgb565(c0, pal[0][2], pal[0][1], pal[0][0]);
    unpack_rgb565(c1, pal[1][2], pal[1][1], pal[1][0]);
    const int ncolors = (punchthrough_alpha && has_transparent) ? 3 : 4;
    if (ncolors == 4) {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = uint8_t((2u * pal[0][ch] + pal[1][ch] + 1u) / 3u);
            pal[3][ch] = uint8_t((pal[0][ch] + 2u * pal[1][ch] + 1u) / 3u);
        }
    } else {
        for (int ch = 0; ch < 3; ++ch)
            pal[2][ch] = uint8_t((uint32_t(pal[0][ch]) + pal[1][ch]) / 2u);
    }
    uint32_t indices = 0;
    for (int i = 0; i < 16; ++i) {
        uint32_t best = 0;
        if (punchthrough_alpha && has_transparent && block_bgra[i][3] < 128u) {
            best = 3u;
        } else {
            int best_err = INT32_MAX;
            for (int k = 0; k < ncolors; ++k) {
                const int db = int(block_bgra[i][0]) - int(pal[k][0]);
                const int dg = int(block_bgra[i][1]) - int(pal[k][1]);
                const int dr = int(block_bgra[i][2]) - int(pal[k][2]);
                const int err = dr * dr + dg * dg + db * db;
                if (err < best_err) {
                    best_err = err;
                    best = uint32_t(k);
                }
            }
        }
        indices |= (best << (i * 2));
    }
    out[0] = uint8_t(c0 & 0xffu);
    out[1] = uint8_t(c0 >> 8);
    out[2] = uint8_t(c1 & 0xffu);
    out[3] = uint8_t(c1 >> 8);
    out[4] = uint8_t(indices & 0xffu);
    out[5] = uint8_t((indices >> 8) & 0xffu);
    out[6] = uint8_t((indices >> 16) & 0xffu);
    out[7] = uint8_t((indices >> 24) & 0xffu);
}

bool encode_from_argb(uint32_t fmt, uint32_t w, uint32_t h, const std::vector<uint8_t> &argb,
                      std::vector<uint8_t> &out) {
    uint32_t pitch = 0, slice_pitch = 0;
    if (!format_layout(fmt, w, h, pitch, slice_pitch) || argb.size() < size_t(w) * size_t(h) * 4u)
        return false;
    const size_t pixels = size_t(w) * size_t(h);
    out.assign(slice_pitch, 0u);
    if (fmt == kFmtA8R8G8B8) {
        std::memcpy(out.data(), argb.data(), pixels * 4u);
        return true;
    }
    if (fmt == kFmtX8R8G8B8) {
        std::memcpy(out.data(), argb.data(), pixels * 4u);
        for (size_t i = 0; i < pixels; ++i)
            out[i * 4u + 3u] = 255u;
        return true;
    }
    if (fmt == kFmtA8B8G8R8 || fmt == kFmtX8B8G8R8) {
        for (size_t i = 0; i < pixels; ++i) {
            out[i * 4u + 0u] = argb[i * 4u + 2u];
            out[i * 4u + 1u] = argb[i * 4u + 1u];
            out[i * 4u + 2u] = argb[i * 4u + 0u];
            out[i * 4u + 3u] = fmt == kFmtA8B8G8R8 ? argb[i * 4u + 3u] : 255u;
        }
        return true;
    }
    if (fmt == kFmtR8G8B8) {
        for (size_t i = 0; i < pixels; ++i) {
            out[i * 3u + 0u] = argb[i * 4u + 0u];
            out[i * 3u + 1u] = argb[i * 4u + 1u];
            out[i * 3u + 2u] = argb[i * 4u + 2u];
        }
        return true;
    }
    if (fmt == kFmtR5G6B5) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint16_t v = pack_rgb565(argb[i * 4u + 2u], argb[i * 4u + 1u], argb[i * 4u + 0u]);
            out[i * 2u + 0u] = uint8_t(v & 0xffu);
            out[i * 2u + 1u] = uint8_t(v >> 8);
        }
        return true;
    }
    if (fmt == kFmtA1R5G5B5 || fmt == kFmtX1R5G5B5) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint16_t a = (fmt == kFmtX1R5G5B5 || argb[i * 4u + 3u] >= 128u) ? 0x8000u : 0u;
            const uint16_t v = uint16_t(a | ((uint16_t(argb[i * 4u + 2u] >> 3) & 0x1fu) << 10) |
                                        ((uint16_t(argb[i * 4u + 1u] >> 3) & 0x1fu) << 5) |
                                        (uint16_t(argb[i * 4u + 0u] >> 3) & 0x1fu));
            out[i * 2u + 0u] = uint8_t(v & 0xffu);
            out[i * 2u + 1u] = uint8_t(v >> 8);
        }
        return true;
    }
    if (fmt == kFmtA4R4G4B4 || fmt == kFmtX4R4G4B4) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint16_t a = fmt == kFmtX4R4G4B4 ? 0xfu : uint16_t(argb[i * 4u + 3u] >> 4);
            const uint16_t v = uint16_t((a << 12) | (uint16_t(argb[i * 4u + 2u] >> 4) << 8) |
                                        (uint16_t(argb[i * 4u + 1u] >> 4) << 4) |
                                        uint16_t(argb[i * 4u + 0u] >> 4));
            out[i * 2u + 0u] = uint8_t(v & 0xffu);
            out[i * 2u + 1u] = uint8_t(v >> 8);
        }
        return true;
    }
    if (fmt == kFmtA8) {
        for (size_t i = 0; i < pixels; ++i)
            out[i] = argb[i * 4u + 3u];
        return true;
    }
    if (fmt == kFmtL8) {
        for (size_t i = 0; i < pixels; ++i)
            out[i] =
                uint8_t((uint32_t(argb[i * 4u + 2u]) * 77u + uint32_t(argb[i * 4u + 1u]) * 150u +
                         uint32_t(argb[i * 4u + 0u]) * 29u) >>
                        8);
        return true;
    }
    if (fmt == kFmtA8L8) {
        for (size_t i = 0; i < pixels; ++i) {
            out[i * 2u + 0u] =
                uint8_t((uint32_t(argb[i * 4u + 2u]) * 77u + uint32_t(argb[i * 4u + 1u]) * 150u +
                         uint32_t(argb[i * 4u + 0u]) * 29u) >>
                        8);
            out[i * 2u + 1u] = argb[i * 4u + 3u];
        }
        return true;
    }
    if (fmt == kFmtL16) {
        for (size_t i = 0; i < pixels; ++i) {
            const uint8_t l =
                uint8_t((uint32_t(argb[i * 4u + 2u]) * 77u + uint32_t(argb[i * 4u + 1u]) * 150u +
                         uint32_t(argb[i * 4u + 0u]) * 29u) >>
                        8);
            out[i * 2u + 0u] = l;
            out[i * 2u + 1u] = l;
        }
        return true;
    }
    if (is_dxt_format(fmt)) {
        const uint32_t bw = (w + 3u) / 4u;
        const uint32_t bh = (h + 3u) / 4u;
        const uint32_t block_bytes = fmt == kFmtDxt1 ? 8u : 16u;
        for (uint32_t by = 0; by < bh; ++by) {
            for (uint32_t bx = 0; bx < bw; ++bx) {
                uint8_t px[16][4]{};
                for (uint32_t py = 0; py < 4u; ++py) {
                    const uint32_t y = std::min(h - 1u, by * 4u + py);
                    for (uint32_t qx = 0; qx < 4u; ++qx) {
                        const uint32_t x = std::min(w - 1u, bx * 4u + qx);
                        std::memcpy(px[py * 4u + qx], argb.data() + (size_t(y) * w + x) * 4u, 4u);
                    }
                }
                uint8_t *dst = out.data() + (size_t(by) * bw + bx) * block_bytes;
                if (fmt == kFmtDxt1) {
                    encode_dxt_color_block(px, true, dst);
                } else if (fmt == kFmtDxt2 || fmt == kFmtDxt3) {
                    for (int i = 0; i < 16; ++i) {
                        const uint8_t a4 = uint8_t((px[i][3] + 8u) / 17u);
                        if (i & 1)
                            dst[i / 2] |= uint8_t(a4 << 4);
                        else
                            dst[i / 2] = a4;
                    }
                    encode_dxt_color_block(px, false, dst + 8u);
                } else {
                    uint8_t min_a = 255u, max_a = 0u;
                    for (int i = 0; i < 16; ++i) {
                        min_a = std::min(min_a, px[i][3]);
                        max_a = std::max(max_a, px[i][3]);
                    }
                    dst[0] = max_a;
                    dst[1] = min_a;
                    uint8_t lut[8]{max_a, min_a};
                    for (int k = 1; k <= 6; ++k)
                        lut[k + 1] =
                            uint8_t(((7 - k) * uint32_t(max_a) + k * uint32_t(min_a) + 3u) / 7u);
                    uint64_t abits = 0;
                    for (int i = 0; i < 16; ++i) {
                        uint32_t best = 0;
                        int best_err = INT32_MAX;
                        for (int k = 0; k < 8; ++k) {
                            const int e = std::abs(int(px[i][3]) - int(lut[k]));
                            if (e < best_err) {
                                best_err = e;
                                best = uint32_t(k);
                            }
                        }
                        abits |= uint64_t(best) << (i * 3);
                    }
                    for (int k = 0; k < 6; ++k)
                        dst[2 + k] = uint8_t((abits >> (k * 8)) & 0xffu);
                    encode_dxt_color_block(px, false, dst + 8u);
                }
            }
        }
        return true;
    }
    return false;
}

void apply_color_key_argb(std::vector<uint8_t> &argb, uint32_t color_key) {
    if (!color_key)
        return;
    const uint8_t kb = uint8_t(color_key & 0xffu);
    const uint8_t kg = uint8_t((color_key >> 8) & 0xffu);
    const uint8_t kr = uint8_t((color_key >> 16) & 0xffu);
    for (size_t i = 0; i + 3u < argb.size(); i += 4u) {
        if (argb[i] == kb && argb[i + 1u] == kg && argb[i + 2u] == kr)
            argb[i] = argb[i + 1u] = argb[i + 2u] = argb[i + 3u] = 0u;
    }
}

} // namespace

D3dxImageInfoResult d3d9_d3dx_image_info(rust::Slice<const uint8_t> bytes) {
    DecodedImage img;
    std::string err;
    if (!decode_any_image(bytes, img, err))
        return {err_status(StatusCode::InvalidArgument, err), {}};
    return {ok_status(), img.info};
}
D3dxCreateResult d3d9_d3dx_create_texture(const D3d9Device &, D3d9Resource &resource,
                                          const D3dxCreateRequest &request,
                                          rust::Slice<const uint8_t> bytes) {
    DecodedImage img;
    std::string err;
    if (!decode_any_image(bytes, img, err))
        return {err_status(StatusCode::InvalidArgument, err), {}};

    if (request.kind == D3d9TextureKind::Cube && img.faces.size() != 6u)
        return {err_status(StatusCode::InvalidArgument, "cube texture requires 6 faces"), {}};
    if (request.kind == D3d9TextureKind::Volume && img.kind != D3d9TextureKind::Volume)
        return {err_status(StatusCode::InvalidArgument, "volume texture requires volume image"),
                {}};

    const bool is_dds = img.info.image_file_format == kD3dxIffDds;
    const uint32_t skip =
        (is_dds && request.mip_filter != kD3dxDefault) ? ((request.mip_filter >> 26) & 0x1fu) : 0u;
    if (skip >= img.info.mip_levels && img.info.mip_levels > 0u)
        return {err_status(StatusCode::InvalidArgument, "D3DX skip exceeds mip chain"), {}};

    const uint32_t top_w = skip < 32u ? std::max(1u, img.info.width >> skip) : 1u;
    const uint32_t top_h = skip < 32u ? std::max(1u, img.info.height >> skip) : 1u;
    const uint32_t top_d = skip < 32u ? std::max(1u, img.info.depth >> skip) : 1u;
    auto resolve_dim = [](uint32_t req, uint32_t src) {
        if (req == 0u || req == kD3dxDefault)
            return next_pow2(src);
        if (req == kD3dxDefaultNonPow2 || req == kD3dxFromFile)
            return src;
        return req;
    };
    const uint32_t base_w = resolve_dim(request.width, top_w);
    const uint32_t base_h =
        request.kind == D3d9TextureKind::Cube ? base_w : resolve_dim(request.height, top_h);
    const uint32_t base_d =
        request.kind == D3d9TextureKind::Volume ? resolve_dim(request.depth, top_d) : 1u;

    uint32_t target_fmt = request.format;
    if (target_fmt == 0u || target_fmt == kD3dxDefault || target_fmt == kD3dxFromFile)
        target_fmt = is_dds ? img.info.format : kFmtA8R8G8B8;
    // No device samples 24 bit textures. D3DX picks the closest format that it can.
    if (target_fmt == kFmtR8G8B8 && request.pool != kPoolScratch)
        target_fmt = kFmtX8R8G8B8;

    const uint32_t avail_levels = std::max(1u, img.info.mip_levels - skip);
    const uint32_t max_levels = compute_mip_levels(base_w, base_h, base_d, 0u);
    const bool single_mip_usage = (request.usage & (0x00000002u | 0x00000400u)) != 0u;
    uint32_t levels = request.levels;
    if (single_mip_usage)
        levels = 1u;
    else if (levels == 0u || levels == kD3dxDefault)
        levels = max_levels;
    else if (levels == kD3dxFromFile)
        levels = avail_levels;
    levels = std::clamp(levels, 1u, max_levels);

    resource.resource_type = request.kind == D3d9TextureKind::Cube
                                 ? 5u
                                 : (request.kind == D3d9TextureKind::Volume ? 4u : 3u);
    resource.texture_desc = {
        target_fmt, resource.resource_type, request.usage, request.pool, base_w, base_h, base_d,
        levels};
    resource.levels.clear();

    const uint32_t faces = request.kind == D3d9TextureKind::Cube ? 6u : 1u;
    const bool identity_top = (target_fmt == img.info.format && base_w == top_w &&
                               base_h == top_h && base_d == top_d && request.color_key == 0u);
    for (uint32_t f = 0; f < faces; ++f) {
        const auto &src_face = img.faces[f];
        uint32_t copied = 0u;
        if (identity_top) {
            copied = std::min(levels, avail_levels);
            for (uint32_t l = 0; l < copied; ++l) {
                const uint32_t lw = std::max(1u, base_w >> l);
                const uint32_t lh = std::max(1u, base_h >> l);
                const uint32_t ld = std::max(1u, base_d >> l);
                uint32_t p = 0, sp = 0;
                if (!format_layout(target_fmt, lw, lh, p, sp))
                    return {err_status(StatusCode::Unsupported, "unsupported target format"), {}};
                D3d9Resource::SubLevel sl{};
                sl.width = lw;
                sl.height = lh;
                sl.depth = ld;
                sl.pitch = p;
                sl.slice_pitch = sp;
                sl.bytes = src_face[skip + l];
                resource.levels[D3d9Resource::level_key(f, l)] = std::move(sl);
            }
            if (copied == levels)
                continue;
        }

        if (base_d > 1u) {
            for (uint32_t l = copied; l < levels; ++l) {
                const uint32_t lw = std::max(1u, base_w >> l);
                const uint32_t lh = std::max(1u, base_h >> l);
                const uint32_t ld = std::max(1u, base_d >> l);
                uint32_t p = 0, sp = 0;
                if (!format_layout(target_fmt, lw, lh, p, sp))
                    return {err_status(StatusCode::Unsupported, "unsupported target format"), {}};
                const uint32_t src_l = std::min(l, avail_levels - 1u);
                const uint32_t sw = std::max(1u, top_w >> src_l);
                const uint32_t sh = std::max(1u, top_h >> src_l);
                const uint32_t sd = std::max(1u, top_d >> src_l);
                uint32_t sp_in = 0, ss_in = 0;
                if (!format_layout(img.info.format, sw, sh, sp_in, ss_in))
                    return {err_status(StatusCode::Unsupported, "unsupported source format"), {}};
                D3d9Resource::SubLevel sl{};
                sl.width = lw;
                sl.height = lh;
                sl.depth = ld;
                sl.pitch = p;
                sl.slice_pitch = sp;
                sl.bytes.assign(size_t(sp) * size_t(ld), 0u);
                auto *const volume_bytes = sl.bytes.writable();
                for (uint32_t z = 0; z < ld; ++z) {
                    const uint32_t sz = std::min(sd - 1u, z * sd / ld);
                    std::vector<uint8_t> argb;
                    if (!decode_to_argb(img.info.format, sw, sh,
                                        src_face[skip + src_l].data() + size_t(sz) * ss_in, ss_in,
                                        argb))
                        return {
                            err_status(StatusCode::Unsupported, "D3DX volume decode unsupported"),
                            {}};
                    apply_color_key_argb(argb, request.color_key);
                    argb = scale_argb_bilinear(argb, sw, sh, lw, lh);
                    std::vector<uint8_t> enc;
                    if (!encode_from_argb(target_fmt, lw, lh, argb, enc))
                        return {
                            err_status(StatusCode::Unsupported, "D3DX volume encode unsupported"),
                            {}};
                    std::memcpy(volume_bytes + size_t(z) * sp, enc.data(), sp);
                }
                resource.levels[D3d9Resource::level_key(f, l)] = std::move(sl);
            }
            continue;
        }

        std::vector<uint8_t> cur;
        uint32_t cur_w = 0, cur_h = 0;
        if (copied > 0u) {
            const auto &prev_sl = resource.levels.at(D3d9Resource::level_key(f, copied - 1u));
            cur_w = prev_sl.width;
            cur_h = prev_sl.height;
            if (!decode_to_argb(target_fmt, cur_w, cur_h, prev_sl.bytes.data(),
                                prev_sl.bytes.size(), cur))
                return {
                    err_status(StatusCode::Unsupported, "D3DX mip generation decode unsupported"),
                    {}};
        } else {
            if (!decode_to_argb(img.info.format, top_w, top_h, src_face[skip].data(),
                                src_face[skip].size(), cur))
                return {err_status(StatusCode::Unsupported,
                                   "D3DX texture conversion unsupported in native-only build"),
                        {}};
            apply_color_key_argb(cur, request.color_key);
            cur = scale_argb_bilinear(cur, top_w, top_h, base_w, base_h);
            cur_w = base_w;
            cur_h = base_h;
        }

        for (uint32_t l = copied; l < levels; ++l) {
            const uint32_t lw = std::max(1u, base_w >> l);
            const uint32_t lh = std::max(1u, base_h >> l);
            if (l > 0u && (cur_w != lw || cur_h != lh)) {
                cur = downsample_argb_box(cur, cur_w, cur_h, lw, lh);
                cur_w = lw;
                cur_h = lh;
            }
            uint32_t p = 0, sp = 0;
            if (!format_layout(target_fmt, lw, lh, p, sp))
                return {err_status(StatusCode::Unsupported, "unsupported target format"), {}};
            std::vector<uint8_t> encoded;
            if (!encode_from_argb(target_fmt, lw, lh, cur, encoded))
                return {err_status(StatusCode::Unsupported,
                                   "D3DX texture conversion unsupported in native-only build"),
                        {}};
            D3d9Resource::SubLevel sl{};
            sl.width = lw;
            sl.height = lh;
            sl.depth = 1u;
            sl.pitch = p;
            sl.slice_pitch = sp;
            sl.bytes = std::move(encoded);
            resource.levels[D3d9Resource::level_key(f, l)] = std::move(sl);
        }
    }

    return {ok_status(), img.info};
}
D3dxSurfaceReadResult d3d9_d3dx_surface_read(D3d9Device &, D3d9Resource &resource, uint32_t face,
                                             uint32_t level, const D3d9Rect &rect, bool has_rect,
                                             uint32_t color_key) {
    auto out_data = rust::Box<D3dxSurfaceData>(new D3dxSurfaceData());
    const auto *lvl = resource.find_level(face, level);
    if (!lvl)
        return {err_status(StatusCode::InvalidArgument, "invalid source surface"),
                std::move(out_data)};
    const uint32_t fmt =
        resource.resource_type == 1u ? resource.surface_desc.format : resource.texture_desc.format;
    std::vector<uint8_t> full;
    if (!decode_to_argb(fmt, lvl->width, lvl->height, lvl->bytes.data(), lvl->bytes.size(), full))
        return {err_status(StatusCode::Unsupported, "D3DX surface read format unsupported"),
                std::move(out_data)};
    apply_color_key_argb(full, color_key);
    int32_t left = 0, top = 0, right = int32_t(lvl->width), bottom = int32_t(lvl->height);
    if (has_rect) {
        left = rect.left;
        top = rect.top;
        right = rect.right;
        bottom = rect.bottom;
    }
    if (left < 0 || top < 0 || right <= left || bottom <= top || uint32_t(right) > lvl->width ||
        uint32_t(bottom) > lvl->height)
        return {err_status(StatusCode::InvalidArgument, "invalid source surface rect"),
                std::move(out_data)};
    const uint32_t rw = uint32_t(right - left);
    const uint32_t rh = uint32_t(bottom - top);
    out_data->width = rw;
    out_data->height = rh;
    out_data->format = fmt;
    out_data->argb.resize(size_t(rw) * size_t(rh) * 4u);
    for (uint32_t y = 0; y < rh; ++y)
        std::memcpy(out_data->argb.data() + size_t(y) * rw * 4u,
                    full.data() + (size_t(top + y) * lvl->width + size_t(left)) * 4u,
                    size_t(rw) * 4u);
    return {ok_status(), std::move(out_data)};
}
bool d3d9_d3dx_surface_share(D3d9Resource &target, uint32_t face, uint32_t level,
                             const D3d9Resource &source, uint32_t source_face,
                             uint32_t source_level) {
    const auto format = [](const D3d9Resource &resource) {
        return resource.resource_type == 1u ? resource.surface_desc.format
                                            : resource.texture_desc.format;
    };
    auto *to = target.find_level(face, level);
    const auto *from = source.find_level(source_face, source_level);
    if (!to || !from || to == from || format(target) != format(source) ||
        to->width != from->width || to->height != from->height || to->pitch != from->pitch ||
        from->bytes.empty() || to->bytes.size() != from->bytes.size())
        return false;
    to->bytes = from->bytes;
    ++to->generation;
    return true;
}
Status d3d9_d3dx_surface_store(D3d9Device &, D3d9Resource &resource, uint32_t face, uint32_t level,
                               const D3d9Rect &rect, bool has_rect, const D3dxSurfaceData &data,
                               uint32_t) {
    auto *lvl = resource.find_level(face, level);
    if (!lvl || !data.width || !data.height ||
        data.argb.size() < size_t(data.width) * data.height * 4u)
        return err_status(StatusCode::InvalidArgument, "invalid destination surface or data");
    const uint32_t fmt =
        resource.resource_type == 1u ? resource.surface_desc.format : resource.texture_desc.format;
    int32_t left = 0, top = 0, right = int32_t(lvl->width), bottom = int32_t(lvl->height);
    if (has_rect) {
        left = rect.left;
        top = rect.top;
        right = rect.right;
        bottom = rect.bottom;
    }
    if (left < 0 || top < 0 || right <= left || bottom <= top || uint32_t(right) > lvl->width ||
        uint32_t(bottom) > lvl->height)
        return err_status(StatusCode::InvalidArgument, "invalid destination surface rect");
    const uint32_t rw = uint32_t(right - left);
    const uint32_t rh = uint32_t(bottom - top);
    std::vector<uint8_t> scaled = scale_argb_bilinear(data.argb, data.width, data.height, rw, rh);
    if (left == 0 && top == 0 && rw == lvl->width && rh == lvl->height) {
        std::vector<uint8_t> enc;
        if (!encode_from_argb(fmt, lvl->width, lvl->height, scaled, enc))
            return err_status(StatusCode::Unsupported, "D3DX surface store format unsupported");
        lvl->bytes = std::move(enc);
        ++lvl->generation;
        return ok_status();
    }
    std::vector<uint8_t> dst_argb;
    if (!decode_to_argb(fmt, lvl->width, lvl->height, lvl->bytes.data(), lvl->bytes.size(),
                        dst_argb))
        return err_status(StatusCode::Unsupported, "D3DX surface store format unsupported");
    for (uint32_t y = 0; y < rh; ++y)
        std::memcpy(dst_argb.data() + (size_t(top + y) * lvl->width + size_t(left)) * 4u,
                    scaled.data() + size_t(y) * rw * 4u, size_t(rw) * 4u);
    std::vector<uint8_t> enc;
    if (!encode_from_argb(fmt, lvl->width, lvl->height, dst_argb, enc))
        return err_status(StatusCode::Unsupported, "D3DX surface store format unsupported");
    lvl->bytes = std::move(enc);
    ++lvl->generation;
    return ok_status();
}

Status d3d9_store_render_target_data(D3d9Resource &resource, uint32_t face, uint32_t level,
                                     uint32_t width, uint32_t height, uint32_t format,
                                     const std::vector<uint8_t> &bytes) {
    auto *dst = resource.find_level(face, level);
    const auto dst_format =
        resource.resource_type == 1u ? resource.surface_desc.format : resource.texture_desc.format;
    uint32_t pitch = 0, slice_pitch = 0;
    if (!dst || dst_format != format || dst->width != width || dst->height != height ||
        dst->depth != 1 || !format_layout(format, width, height, pitch, slice_pitch) ||
        dst->pitch != pitch || dst->slice_pitch != slice_pitch || bytes.size() != slice_pitch)
        return err_status(StatusCode::InvalidArgument, "incompatible render target readback");
    dst->bytes = bytes;
    ++dst->generation;
    return ok_status();
}
static D3dxBytesResult encode_surface(uint32_t surface_format, uint32_t width, uint32_t height,
                                      const uint8_t *bytes, size_t size, const D3d9Rect &rect,
                                      bool has_rect, uint32_t file_format) {
    if (file_format != kD3dxIffBmp && file_format != kD3dxIffJpg && file_format != kD3dxIffPng &&
        file_format != kD3dxIffDib)
        return {err_status(StatusCode::InvalidArgument,
                           "D3DX save format " + std::to_string(file_format) + " unavailable"),
                {}};
    std::vector<uint8_t> pixels;
    if (!decode_to_argb(surface_format, width, height, bytes, size, pixels))
        return {err_status(StatusCode::Backend, "D3DX save cannot read surface format " +
                                                    std::to_string(surface_format)),
                {}};
    if (has_rect) {
        if (rect.left < 0 || rect.top < 0 || rect.right <= rect.left || rect.bottom <= rect.top ||
            uint32_t(rect.right) > width || uint32_t(rect.bottom) > height)
            return {err_status(StatusCode::InvalidArgument, "invalid source surface rect"), {}};
        const uint32_t w = uint32_t(rect.right - rect.left);
        const uint32_t h = uint32_t(rect.bottom - rect.top);
        std::vector<uint8_t> part(size_t(w) * h * 4u);
        for (uint32_t y = 0; y < h; ++y)
            std::memcpy(part.data() + size_t(y) * w * 4u,
                        pixels.data() +
                            (size_t(uint32_t(rect.top) + y) * width + uint32_t(rect.left)) * 4u,
                        size_t(w) * 4u);
        pixels = std::move(part);
        width = w;
        height = h;
    }
    const bool alpha = surface_format == kFmtA8R8G8B8 || surface_format == kFmtA8B8G8R8 ||
                       surface_format == kFmtA1R5G5B5 || surface_format == kFmtA4R4G4B4;
    std::vector<uint8_t> file;
    const bool encoded =
        file_format == kD3dxIffJpg
            ? image_codec::encode_jpeg(pixels, width, height, kD3dxJpegQuality, file)
        : file_format == kD3dxIffPng ? image_codec::encode_png(pixels, width, height, alpha, file)
                                     : image_codec::encode_bmp(pixels, width, height, alpha,
                                                               file_format == kD3dxIffBmp, file);
    if (!encoded)
        return {err_status(StatusCode::Backend, "D3DX save encoding failed"), {}};
    D3dxBytesResult result{ok_status(), {}};
    result.bytes.reserve(file.size());
    for (const uint8_t byte : file)
        result.bytes.push_back(byte);
    return result;
}

D3dxBytesResult d3d9_d3dx_save_surface(D3d9Device &, D3d9Resource &resource, uint32_t face,
                                       uint32_t level, const D3d9Rect &rect, bool has_rect,
                                       uint32_t format) {
    const auto *lvl = resource.find_level(face, level);
    if (!lvl)
        return {err_status(StatusCode::InvalidArgument, "invalid source surface"), {}};
    const uint32_t surface_format =
        resource.resource_type == 1u ? resource.surface_desc.format : resource.texture_desc.format;
    return encode_surface(surface_format, lvl->width, lvl->height, lvl->bytes.data(),
                          lvl->bytes.size(), rect, has_rect, format);
}

D3dxBytesResult d3d9_d3dx_save_pixels(const D3dxSurfaceData &pixels, const D3d9Rect &rect,
                                      bool has_rect, uint32_t format) {
    return encode_surface(pixels.format, pixels.width, pixels.height, pixels.argb.data(),
                          pixels.argb.size(), rect, has_rect, format);
}
D3dxBytesResult d3d9_d3dx_save_texture(D3d9Device &, D3d9Resource &, uint32_t) {
    return {
        err_status(StatusCode::Unsupported, "D3DX save texture unsupported in native-only build"),
        {}};
}

uint32_t d3dx_shader_version(rust::Slice<const uint32_t> code) {
    return code.empty() ? 0u : code[0];
}

D3dxSemanticsResult d3dx_shader_input_semantics(rust::Slice<const uint32_t> code) {
    D3dxSemanticsResult out{};
    if (code.empty()) {
        out.status = err_status(StatusCode::InvalidArgument, "empty shader");
        return out;
    }
    const bool pixel = (code[0] >> 16) == 0xffffu;
    d3d9_gl::shader_ir::Program prog;
    std::string err;
    if (!d3d9_gl::shader_ir::decode(code.data(), code.size(), pixel, &prog, &err)) {
        out.status = err_status(StatusCode::InvalidData, err);
        return out;
    }
    out.status = ok_status();
    for (const auto &in : prog.inputs)
        if (in.type == 1u)
            out.semantics.push_back({in.usage, in.usage_index});
    return out;
}

D3dxProfilesResult d3dx_shader_profiles(const D3d9Device &) {
    return {ok_status(), rust::String("vs_3_0"), rust::String("ps_3_0")};
}

D3dxMatrixResult d3dx_matrix_multiply(rust::Slice<const float> a, rust::Slice<const float> b) {
    D3dxMatrixResult out{};
    if (a.size() != 16 || b.size() != 16) {
        out.status = err_status(StatusCode::InvalidArgument, "matrix multiply requires 16 floats");
        return out;
    }
    out.status = ok_status();
    for (size_t r = 0; r < 4; ++r)
        for (size_t c = 0; c < 4; ++c) {
            float sum = 0.f;
            for (size_t k = 0; k < 4; ++k)
                sum += a[r * 4 + k] * b[k * 4 + c];
            out.values[r * 4 + c] = sum;
        }
    return out;
}

D3dxMatrixResult d3dx_matrix_transpose(rust::Slice<const float> a) {
    D3dxMatrixResult out{};
    if (a.size() != 16) {
        out.status = err_status(StatusCode::InvalidArgument, "matrix transpose requires 16 floats");
        return out;
    }
    out.status = ok_status();
    for (size_t r = 0; r < 4; ++r)
        for (size_t c = 0; c < 4; ++c)
            out.values[c * 4 + r] = a[r * 4 + c];
    return out;
}

template <int Col> static bool eliminate_column(double (&m)[4][8], double &det) {
    int pivot = Col;
    for (int r = Col + 1; r < 4; ++r)
        if (std::fabs(m[r][Col]) > std::fabs(m[pivot][Col]))
            pivot = r;
    const double diag = m[pivot][Col];
    if (std::fabs(diag) < 1e-12)
        return false;
    if (pivot != Col) {
        for (int c = Col; c < 8; ++c)
            std::swap(m[Col][c], m[pivot][c]);
        det = -det;
    }
    det *= diag;
    for (int c = Col + 1; c < 8; ++c)
        m[Col][c] /= diag;
    for (int r = 0; r < 4; ++r) {
        if (r == Col)
            continue;
        const double factor = m[r][Col];
        for (int c = Col + 1; c < 8; ++c)
            m[r][c] -= factor * m[Col][c];
    }
    return true;
}

D3dxMatrixInverseResult d3dx_matrix_inverse(rust::Slice<const float> a) {
    D3dxMatrixInverseResult out{};
    if (a.size() != 16) {
        out.status = err_status(StatusCode::InvalidArgument, "matrix inverse requires 16 floats");
        return out;
    }
    double m[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c)
            m[r][c] = double(a[size_t(r * 4 + c)]);
        m[r][4 + r] = 1.0;
    }
    double det = 1.0;
    if (!eliminate_column<0>(m, det) || !eliminate_column<1>(m, det) ||
        !eliminate_column<2>(m, det) || !eliminate_column<3>(m, det)) {
        out.status = ok_status();
        out.valid = false;
        out.determinant = 0.f;
        return out;
    }
    out.status = ok_status();
    out.valid = true;
    out.determinant = float(det);
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out.values[size_t(r * 4 + c)] = float(m[r][4 + c]);
    return out;
}

ValueResult d3d9_resource_type(const D3d9Resource &resource) {
    if (!resource.resource_type)
        return {err_status(StatusCode::InvalidArgument, "uninitialized resource"), 0};
    return {ok_status(), resource.resource_type};
}

D3d9BufferDescriptorResult d3d9_buffer_descriptor(const D3d9Resource &resource) {
    if (resource.resource_type != 6u && resource.resource_type != 7u)
        return {err_status(StatusCode::InvalidArgument, "resource is not a buffer"), {}};
    return {ok_status(), resource.buffer_desc};
}

rust::Slice<const uint8_t> d3d9_buffer_bytes(const D3d9Resource &resource) {
    return {resource.buffer_bytes.data(), resource.buffer_bytes.size()};
}

D3d9TextureDescriptorResult d3d9_texture_descriptor(const D3d9Resource &resource) {
    if (resource.resource_type != 3u && resource.resource_type != 4u &&
        resource.resource_type != 5u)
        return {err_status(StatusCode::InvalidArgument, "resource is not a texture"), {}};
    return {ok_status(), resource.texture_desc};
}

D3d9SurfaceDescriptorResult d3d9_surface_descriptor(const D3d9Resource &resource) {
    if (resource.resource_type != 1u)
        return {err_status(StatusCode::InvalidArgument, "resource is not a surface"), {}};
    return {ok_status(), resource.surface_desc};
}

D3d9LevelDescriptorResult d3d9_texture_level_descriptor(const D3d9Resource &resource, uint32_t face,
                                                        uint32_t level) {
    const auto *lvl = resource.find_level(face, level);
    if (!lvl)
        return {err_status(StatusCode::InvalidArgument, "invalid texture level"), {}};
    const uint32_t fmt =
        resource.resource_type == 1u ? resource.surface_desc.format : resource.texture_desc.format;
    const uint32_t lvls = resource.resource_type == 1u ? 1u : resource.texture_desc.levels;
    return {ok_status(), {fmt, lvl->width, lvl->height, lvl->depth, lvls}};
}

D3d9LevelDescriptorResult d3d9_texture_volume_descriptor(const D3d9Resource &resource,
                                                         uint32_t level) {
    return d3d9_texture_level_descriptor(resource, 0u, level);
}

namespace {

bool resolve_level_lock_box(const D3d9Resource &resource, const D3d9Resource::SubLevel &lvl,
                            const D3d9LevelLockRequest &request, uint32_t &out_offset,
                            uint32_t &out_size, d3d9_gl::NativeTextureBox &out_box,
                            bool &out_full) {
    out_offset = 0;
    out_size = uint32_t(lvl.bytes.size());
    out_box = {0, 0, int32_t(lvl.width), int32_t(lvl.height), 0, int32_t(lvl.depth)};
    out_full = true;
    const uint32_t fmt =
        resource.resource_type == 1u ? resource.surface_desc.format : resource.texture_desc.format;
    if (request.full_region || (request.flags & 0x2000u))
        return true;
    int64_t left = 0, top = 0, right = 0, bottom = 0, front = 0, back = 1;
    if (request.volume) {
        left = request.volume_box.left;
        top = request.volume_box.top;
        right = request.volume_box.right;
        bottom = request.volume_box.bottom;
        front = request.volume_box.front;
        back = request.volume_box.back;
    } else {
        left = request.rect.left;
        top = request.rect.top;
        right = request.rect.right;
        bottom = request.rect.bottom;
    }
    if (left < 0 || top < 0 || right <= left || bottom <= top || front < 0 || back <= front ||
        right > lvl.width || bottom > lvl.height || back > lvl.depth)
        return false;
    uint32_t unit_bytes = 0;
    if (is_dxt_format(fmt)) {
        if ((left % 4) || (top % 4) || ((right % 4) && right != lvl.width) ||
            ((bottom % 4) && bottom != lvl.height))
            return false;
        unit_bytes = fmt == kFmtDxt1 ? 8u : 16u;
        const uint64_t left_bytes = uint64_t(left / 4) * unit_bytes;
        const uint64_t col_bytes = uint64_t((right + 3) / 4 - left / 4) * unit_bytes;
        const uint64_t row_idx = uint64_t(top / 4);
        const uint64_t row_units = uint64_t((bottom + 3) / 4 - top / 4);
        const uint64_t off = uint64_t(front) * lvl.slice_pitch + row_idx * lvl.pitch + left_bytes;
        const uint64_t sz =
            uint64_t(back - front - 1) * lvl.slice_pitch + (row_units - 1) * lvl.pitch + col_bytes;
        if (off + sz > lvl.bytes.size())
            return false;
        out_offset = uint32_t(off);
        out_size = uint32_t(sz);
    } else {
        uint32_t p1 = 0, s1 = 0;
        if (!format_layout(fmt, 1u, 1u, p1, s1))
            return false;
        unit_bytes = p1;
        const uint64_t left_bytes = uint64_t(left) * unit_bytes;
        const uint64_t col_bytes = uint64_t(right - left) * unit_bytes;
        const uint64_t off =
            uint64_t(front) * lvl.slice_pitch + uint64_t(top) * lvl.pitch + left_bytes;
        const uint64_t sz = uint64_t(back - front - 1) * lvl.slice_pitch +
                            uint64_t(bottom - top - 1) * lvl.pitch + col_bytes;
        if (off + sz > lvl.bytes.size())
            return false;
        out_offset = uint32_t(off);
        out_size = uint32_t(sz);
    }
    out_box = {int32_t(left),   int32_t(top),   int32_t(right),
               int32_t(bottom), int32_t(front), int32_t(back)};
    out_full = (out_offset == 0 && out_size == lvl.bytes.size());
    return true;
}

} // namespace

D3d9LevelLockResult d3d9_level_lock_prepare(D3d9Resource &resource,
                                            const D3d9LevelLockRequest &request) {
    D3d9LevelLockResult out{};
    if ((resource.resource_type == 1u
             ? resource.surface_desc.format
             : resource.texture_desc.format) == d3d9_gl::null_render_target_format) {
        out.status =
            err_status(StatusCode::InvalidArgument, "NULL render targets are not lockable");
        return out;
    }
    const auto *lvl = resource.find_level(request.face, request.level);
    if (!lvl) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid subresource");
        return out;
    }
    if (lvl->locked) {
        out.status = err_status(StatusCode::InvalidArgument, "subresource already locked");
        return out;
    }
    uint32_t offset = 0, size = 0;
    d3d9_gl::NativeTextureBox box{};
    bool full = true;
    if (!resolve_level_lock_box(resource, *lvl, request, offset, size, box, full)) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid lock rect/box");
        return out;
    }
    out.status = ok_status();
    out.pitch = lvl->pitch;
    out.slice_pitch = lvl->slice_pitch;
    out.offset = offset;
    out.size = size;
    out.total = uint32_t(lvl->bytes.size());
    return out;
}

D3d9LevelLockResult d3d9_level_lock_commit(D3d9Resource &resource,
                                           const D3d9LevelLockRequest &request) {
    auto out = d3d9_level_lock_prepare(resource, request);
    if (out.status.code == StatusCode::Ok) {
        if (auto *lvl = resource.find_level(request.face, request.level)) {
            uint32_t offset = 0, size = 0;
            d3d9_gl::NativeTextureBox box{};
            bool full = true;
            resolve_level_lock_box(resource, *lvl, request, offset, size, box, full);
            lvl->locked = true;
            lvl->lock_readonly = (request.flags & 0x10u) != 0;
            lvl->lock_full = full;
            lvl->lock_offset = offset;
            lvl->lock_size = size;
            lvl->lock_box = box;
        }
    }
    return out;
}

rust::Slice<const uint8_t> d3d9_level_bytes(const D3d9Resource &resource, uint32_t face,
                                            uint32_t level) {
    const auto *lvl = resource.find_level(face, level);
    if (!lvl)
        return {};
    return {lvl->bytes.data(), lvl->bytes.size()};
}

std::shared_ptr<const std::vector<std::uint8_t>>
d3d9_level_shared_bytes(const D3d9Resource &resource, uint32_t face, uint32_t level) {
    const auto *lvl = resource.find_level(face, level);
    return lvl && !lvl->bytes.empty() ? lvl->bytes.share() : nullptr;
}

D3d9CpuTextureLevelResult d3d9_cpu_texture_snapshot_face_level(const D3d9Resource &resource,
                                                               uint32_t face, uint32_t level) {
    const auto *lvl = resource.find_level(face, level);
    if (!lvl)
        return {err_status(StatusCode::InvalidArgument, "invalid subresource"), 0, 0, 0};
    if (lvl->locked || !lvl->pitch || lvl->bytes.empty())
        return {err_status(StatusCode::InvalidArgument, "subresource is locked or has no storage"),
                0, 0, 0};
    return {ok_status(), lvl->pitch, uint32_t(lvl->bytes.size()), lvl->generation};
}

D3d9CpuTextureLevelResult d3d9_cpu_texture_snapshot_level(const D3d9Resource &resource,
                                                          uint32_t level) {
    return d3d9_cpu_texture_snapshot_face_level(resource, 0u, level);
}

D3d9BufferUnlockResult d3d9_level_unlock(D3d9Resource &resource, uint32_t face, uint32_t level,
                                         rust::Slice<const uint8_t> bytes) {
    auto *lvl = resource.find_level(face, level);
    if (!lvl || !lvl->locked)
        return {err_status(StatusCode::InvalidArgument, "subresource not locked"), false};
    const bool readonly = lvl->lock_readonly;
    const bool full = lvl->lock_full;
    const uint32_t lock_off = lvl->lock_offset;
    const auto box = lvl->lock_box;
    lvl->locked = false;
    lvl->lock_readonly = false;
    if (!readonly && !bytes.empty()) {
        if (full && bytes.size() <= lvl->bytes.size()) {
            std::memcpy(lvl->bytes.writable(), bytes.data(), bytes.size());
            ++lvl->generation;
        } else if (!full && bytes.size() >= lvl->lock_size) {
            const uint32_t fmt = resource.resource_type == 1u ? resource.surface_desc.format
                                                              : resource.texture_desc.format;
            uint64_t row_bytes = 0, row_units = 0, left_bytes = 0, row_idx = 0;
            if (is_dxt_format(fmt)) {
                const uint32_t unit = fmt == kFmtDxt1 ? 8u : 16u;
                row_bytes = uint64_t((box.right + 3) / 4 - box.left / 4) * unit;
                left_bytes = uint64_t(box.left / 4) * unit;
                row_units = uint64_t((box.bottom + 3) / 4 - box.top / 4);
                row_idx = uint64_t(box.top / 4);
            } else {
                uint32_t p1 = 0, s1 = 0;
                if (format_layout(fmt, 1u, 1u, p1, s1)) {
                    row_bytes = uint64_t(box.right - box.left) * p1;
                    left_bytes = uint64_t(box.left) * p1;
                    row_units = uint64_t(box.bottom - box.top);
                    row_idx = uint64_t(box.top);
                }
            }
            if (row_bytes > 0) {
                auto *const target = lvl->bytes.writable();
                for (int32_t z = box.front; z < box.back; ++z) {
                    for (uint64_t r = 0; r < row_units; ++r) {
                        const uint64_t dst_off = uint64_t(z) * lvl->slice_pitch +
                                                 (row_idx + r) * lvl->pitch + left_bytes;
                        const uint64_t src_off = dst_off - lock_off;
                        if (src_off + row_bytes <= bytes.size() &&
                            dst_off + row_bytes <= lvl->bytes.size())
                            std::memcpy(target + dst_off, bytes.data() + src_off,
                                        size_t(row_bytes));
                    }
                }
                ++lvl->generation;
            }
        }
    }
    return {ok_status(), true};
}

ValueResult d3d9_set_priority(D3d9Resource &resource, uint32_t priority) {
    const uint32_t prev = resource.priority;
    resource.priority = priority;
    return {ok_status(), prev};
}
ValueResult d3d9_priority(const D3d9Resource &resource) {
    return {ok_status(), resource.priority};
}
ValueResult d3d9_set_lod(D3d9Resource &resource, uint32_t lod) {
    const uint32_t prev = resource.lod;
    resource.lod = lod;
    return {ok_status(), prev};
}
ValueResult d3d9_lod(const D3d9Resource &resource) {
    return {ok_status(), resource.lod};
}

Status d3d9_set_private_data(D3d9Resource &resource, uint32_t view, rust::Slice<const uint8_t> guid,
                             rust::Slice<const uint8_t> data, uint32_t) {
    std::string key(reinterpret_cast<const char *>(guid.data()), guid.size());
    resource.private_data[{view, key}].assign(data.begin(), data.end());
    return ok_status();
}
D3d9PrivateDataResult d3d9_get_private_data(const D3d9Resource &resource, uint32_t view,
                                            rust::Slice<const uint8_t> guid) {
    std::string key(reinterpret_cast<const char *>(guid.data()), guid.size());
    auto it = resource.private_data.find({view, key});
    if (it == resource.private_data.end())
        return {ok_status(), false, {}};
    return {ok_status(), true, it->second};
}
Status d3d9_free_private_data(D3d9Resource &resource, uint32_t view,
                              rust::Slice<const uint8_t> guid) {
    std::string key(reinterpret_cast<const char *>(guid.data()), guid.size());
    if (resource.private_data.erase({view, key}) == 0)
        return err_status(StatusCode::InvalidArgument, "private data not found");
    return ok_status();
}

Status d3d9_add_dirty_rect(D3d9Resource &, uint32_t, uint32_t, bool, const D3d9LockRect &) {
    return ok_status();
}
Status d3d9_add_dirty_box(D3d9Resource &, uint32_t, bool, const D3d9LockBox &) {
    return ok_status();
}
Status d3d9_preload(D3d9Resource &) {
    return ok_status();
}
Status d3d9_set_autogen_filter(D3d9Resource &resource, uint32_t filter) {
    resource.autogen_filter = filter;
    return ok_status();
}
ValueResult d3d9_get_autogen_filter(const D3d9Resource &resource) {
    return {ok_status(), resource.autogen_filter};
}
Status d3d9_generate_mips(D3d9Resource &) {
    return ok_status();
}
ValueResult d3d9_autogen_capable(const D3d9Resource &) {
    return {ok_status(), 1u};
}
ValueResult d3d9_format_autogen_capable(uint32_t fmt) {
    return {ok_status(), (fmt == kFmtA8R8G8B8 || fmt == kFmtX8R8G8B8) ? 1u : 0u};
}
Status d3d9_upload_buffer(D3d9Resource &) {
    return ok_status();
}
Status d3d9_upload_level(D3d9Resource &, uint32_t, uint32_t) {
    return ok_status();
}
Status d3d9_readback_level(D3d9Resource &, uint32_t, uint32_t) {
    return ok_status();
}
Status d3d9_readback_level_if_stale(D3d9Resource &, uint32_t, uint32_t) {
    return ok_status();
}

Status d3d9_register_resource_view(D3d9Device &device, uint32_t id, const D3d9Resource &resource,
                                   uint32_t, uint32_t, bool) {
    device.registered_views[id] = &resource;
    return ok_status();
}

Status d3d9_register_implicit_targets(D3d9Device &device, uint32_t backbuffer, uint32_t depth) {
    if (backbuffer)
        device.implicit_backbuffer_id = backbuffer;
    if (depth)
        device.implicit_depth_id = depth;
    return ok_status();
}

Status d3d9_begin_scene(D3d9Device &device) {
    if (device.in_scene)
        return err_status(StatusCode::InvalidArgument, "already in scene");
    device.in_scene = true;
    return ok_status();
}

Status d3d9_end_scene(D3d9Device &device) {
    if (!device.in_scene)
        return err_status(StatusCode::InvalidArgument, "not in scene");
    device.in_scene = false;
    return ok_status();
}

bool d3d9_in_scene(const D3d9Device &device) {
    return device.in_scene;
}
Status d3d9_flush(D3d9Device &) {
    return ok_status();
}

Status d3d9_set_render_target(D3d9Device &device, uint32_t index, uint32_t id, uint32_t face,
                              uint32_t level, bool volume, bool multiple_render_targets) {
    if (index >= device.render_targets.size() || volume ||
        (index && id && (!multiple_render_targets || id == device.implicit_backbuffer_id)))
        return err_status(StatusCode::InvalidArgument, "invalid render target binding");
    const bool is_implicit = index == 0u && (!id || id == device.implicit_backbuffer_id);
    device.render_targets[index] = is_implicit ? 0u : id;
    if (index == 0u) {
        uint32_t w = device.backbuffer_desc.width ? device.backbuffer_desc.width : 1280u;
        uint32_t h = device.backbuffer_desc.height ? device.backbuffer_desc.height : 720u;
        if (!is_implicit) {
            const D3d9Resource *res = nullptr;
            if (auto it = device.registered_views.find(id); it != device.registered_views.end())
                res = it->second;
            else if (auto it2 = device.registered_resources.find(id);
                     it2 != device.registered_resources.end())
                res = it2->second;
            if (res) {
                if (const auto *lvl = res->find_level(face, level)) {
                    w = lvl->width;
                    h = lvl->height;
                } else if (res->resource_type == 1u) {
                    w = res->surface_desc.width;
                    h = res->surface_desc.height;
                } else {
                    w = std::max(1u, res->texture_desc.width >> level);
                    h = std::max(1u, res->texture_desc.height >> level);
                }
            }
        }
        device.native.state().set_target_size(w, h);
        device.native.state().set_viewport({0, 0, w, h, 0.0f, 1.0f});
    }
    return ok_status();
}

Status d3d9_set_depth_stencil(D3d9Device &device, uint32_t id, uint32_t, uint32_t, bool volume) {
    if (volume)
        return err_status(StatusCode::InvalidArgument, "volume cannot be a depth stencil");
    if (id == 0xffffffffu || (id != 0u && id == device.implicit_depth_id))
        device.depth_stencil = 0xffffffffu;
    else
        device.depth_stencil = id;
    return ok_status();
}

ValueResult d3d9_get_render_target(const D3d9Device &device, uint32_t index) {
    if (index >= device.render_targets.size())
        return {err_status(StatusCode::InvalidArgument, "render target index out of range"), 0};
    return {ok_status(), device.render_targets[index]};
}

ValueResult d3d9_get_depth_stencil(const D3d9Device &device) {
    return {ok_status(), device.depth_stencil};
}

Status d3d9_clear(D3d9Device &, uint32_t, uint32_t, float, uint32_t, rust::Slice<const D3d9Rect>) {
    return ok_status();
}
Status d3d9_draw_primitive(D3d9Device &, uint32_t, uint32_t, uint32_t) {
    return ok_status();
}
Status d3d9_draw_indexed_primitive(D3d9Device &, uint32_t, int32_t, uint32_t, uint32_t, uint32_t,
                                   uint32_t) {
    return ok_status();
}
Status d3d9_draw_primitive_up(D3d9Device &, uint32_t, uint32_t, rust::Slice<const uint8_t>,
                              uint32_t) {
    return ok_status();
}
Status d3d9_draw_indexed_primitive_up(D3d9Device &, uint32_t, uint32_t, uint32_t, uint32_t,
                                      rust::Slice<const uint8_t>, uint32_t,
                                      rust::Slice<const uint8_t>, uint32_t) {
    return ok_status();
}
Status d3d9_stretch_rect(D3d9Device &, uint32_t, rust::Slice<const D3d9Rect>, uint32_t,
                         rust::Slice<const D3d9Rect>, uint32_t) {
    return ok_status();
}

Status d3d9_update_surface(D3d9Device &, D3d9Resource &source, uint32_t src_face,
                           uint32_t src_level, rust::Slice<const D3d9Rect> src_rects,
                           D3d9Resource &destination, uint32_t dst_face, uint32_t dst_level,
                           int32_t dst_x, int32_t dst_y) {
    const auto *src = source.find_level(src_face, src_level);
    auto *dst = destination.find_level(dst_face, dst_level);
    if (!src || !dst)
        return err_status(StatusCode::InvalidArgument, "incompatible UpdateSurface subresources");
    const uint32_t sfmt =
        source.resource_type == 1u ? source.surface_desc.format : source.texture_desc.format;
    const uint32_t dfmt = destination.resource_type == 1u ? destination.surface_desc.format
                                                          : destination.texture_desc.format;
    if (sfmt == d3d9_gl::null_render_target_format || dfmt == d3d9_gl::null_render_target_format ||
        sfmt != dfmt)
        return err_status(StatusCode::InvalidArgument, "UpdateSurface incompatible formats");
    int32_t left = 0, top = 0, right = int32_t(src->width), bottom = int32_t(src->height);
    if (!src_rects.empty()) {
        left = src_rects[0].left;
        top = src_rects[0].top;
        right = src_rects[0].right;
        bottom = src_rects[0].bottom;
    }
    if (left < 0 || top < 0 || right <= left || bottom <= top || uint32_t(right) > src->width ||
        uint32_t(bottom) > src->height || dst_x < 0 || dst_y < 0)
        return err_status(StatusCode::InvalidArgument, "invalid UpdateSurface rect");
    const uint32_t rw = uint32_t(right - left);
    const uint32_t rh = uint32_t(bottom - top);
    if (uint64_t(dst_x) + rw > dst->width || uint64_t(dst_y) + rh > dst->height)
        return err_status(StatusCode::InvalidArgument, "UpdateSurface destination out of bounds");
    uint64_t rows = 0, row_bytes = 0, src_start = 0, dst_start = 0;
    if (is_dxt_format(sfmt)) {
        if ((left % 4) || (top % 4) || (dst_x % 4) || (dst_y % 4))
            return err_status(StatusCode::InvalidArgument, "unaligned DXT UpdateSurface");
        const uint32_t unit = sfmt == kFmtDxt1 ? 8u : 16u;
        rows = (uint64_t(bottom) + 3u) / 4u - uint64_t(top) / 4u;
        row_bytes = ((uint64_t(right) + 3u) / 4u - uint64_t(left) / 4u) * unit;
        src_start = uint64_t(top / 4) * src->pitch + uint64_t(left / 4) * unit;
        dst_start = uint64_t(dst_y / 4) * dst->pitch + uint64_t(dst_x / 4) * unit;
    } else {
        uint32_t p1 = 0, s1 = 0;
        if (!format_layout(sfmt, 1u, 1u, p1, s1))
            return err_status(StatusCode::Unsupported, "unsupported UpdateSurface format");
        rows = rh;
        row_bytes = uint64_t(rw) * p1;
        src_start = uint64_t(top) * src->pitch + uint64_t(left) * p1;
        dst_start = uint64_t(dst_y) * dst->pitch + uint64_t(dst_x) * p1;
    }
    if (src_start + (rows - 1u) * src->pitch + row_bytes > src->bytes.size() ||
        dst_start + (rows - 1u) * dst->pitch + row_bytes > dst->bytes.size())
        return err_status(StatusCode::InvalidArgument, "UpdateSurface out of range");
    auto *const target = dst->bytes.writable();
    for (uint64_t r = 0; r < rows; ++r)
        std::memcpy(target + dst_start + r * dst->pitch,
                    src->bytes.data() + src_start + r * src->pitch, size_t(row_bytes));
    ++dst->generation;
    return ok_status();
}

Status d3d9_update_texture(D3d9Device &, D3d9Resource &source, D3d9Resource &destination) {
    if (source.texture_desc.format == d3d9_gl::null_render_target_format ||
        destination.texture_desc.format == d3d9_gl::null_render_target_format ||
        source.resource_type != destination.resource_type ||
        source.texture_desc.format != destination.texture_desc.format ||
        destination.texture_desc.levels > source.texture_desc.levels)
        return err_status(StatusCode::InvalidArgument, "incompatible UpdateTexture resources");
    const auto *dst0 = destination.find_level(0u, 0u);
    if (!dst0)
        return err_status(StatusCode::InvalidArgument, "missing destination mip 0");
    uint32_t level_offset = 0;
    bool matched = false;
    for (uint32_t l = 0; l < source.texture_desc.levels; ++l) {
        const auto *cand = source.find_level(0u, l);
        if (cand && cand->width == dst0->width && cand->height == dst0->height &&
            cand->depth == dst0->depth) {
            level_offset = l;
            matched = true;
            break;
        }
    }
    const bool dst_autogen = (destination.texture_desc.usage & 0x00000400u) != 0;
    const uint32_t copied = dst_autogen ? 1u : destination.texture_desc.levels;
    if (!matched || level_offset + copied > source.texture_desc.levels)
        return err_status(StatusCode::InvalidArgument, "UpdateTexture mip chain mismatch");
    const uint32_t faces = destination.resource_type == 5u ? 6u : 1u;
    for (uint32_t f = 0; f < faces; ++f) {
        for (uint32_t l = 0; l < copied; ++l) {
            const auto *s = source.find_level(f, l + level_offset);
            auto *d = destination.find_level(f, l);
            if (!s || !d || s->bytes.size() != d->bytes.size())
                return err_status(StatusCode::InvalidArgument,
                                  "UpdateTexture subresource mismatch");
            d->bytes = s->bytes;
            ++d->generation;
        }
    }
    return ok_status();
}

Status d3d9_get_render_target_data(D3d9Device &device, uint32_t id, D3d9Resource &destination,
                                   uint32_t, uint32_t) {
    const auto is_null = [](const D3d9Resource &resource) {
        return (resource.resource_type == 1u
                    ? resource.surface_desc.format
                    : resource.texture_desc.format) == d3d9_gl::null_render_target_format;
    };
    const auto view = device.registered_views.find(id);
    const auto resource = device.registered_resources.find(id);
    if (is_null(destination) || (view != device.registered_views.end() && is_null(*view->second)) ||
        (resource != device.registered_resources.end() && is_null(*resource->second)))
        return err_status(StatusCode::InvalidArgument, "NULL render targets have no readback data");
    return ok_status();
}
Status d3d9_color_fill(D3d9Device &, uint32_t, rust::Slice<const D3d9Rect>, uint32_t) {
    return ok_status();
}

ValueResult d3d9_create_query(D3d9Device &device, uint32_t kind) {
    if (kind != 8u && kind != 9u && kind != 10u && kind != 11u && kind != 12u)
        return {err_status(StatusCode::Unsupported, "unsupported D3D9 query type"), 0};
    const uint32_t handle = device.next_query_handle++;
    device.queries[handle] = {kind, false};
    return {ok_status(), handle};
}

Status d3d9_destroy_query(D3d9Device &device, uint32_t handle) {
    return device.queries.erase(handle) ? ok_status()
                                        : err_status(StatusCode::InvalidArgument, "unknown query");
}

ValueResult d3d9_query_type(const D3d9Device &device, uint32_t handle) {
    auto it = device.queries.find(handle);
    if (it == device.queries.end())
        return {err_status(StatusCode::InvalidArgument, "unknown query"), 0};
    return {ok_status(), it->second.kind};
}

ValueResult d3d9_query_data_size(uint32_t kind) {
    switch (kind) {
    case 8u:
    case 9u:
    case 11u:
        return {ok_status(), 4u};
    case 10u:
    case 12u:
        return {ok_status(), 8u};
    default:
        return {err_status(StatusCode::Unsupported, "unsupported query type"), 0};
    }
}

Status d3d9_query_issue(D3d9Device &device, uint32_t handle, uint32_t) {
    auto it = device.queries.find(handle);
    if (it == device.queries.end())
        return err_status(StatusCode::InvalidArgument, "unknown query");
    it->second.issued = true;
    return ok_status();
}

ValueResult d3d9_query_get_data(D3d9Device &device, uint32_t handle, rust::Slice<uint8_t> data,
                                uint32_t size, uint32_t) {
    auto it = device.queries.find(handle);
    if (it == device.queries.end())
        return {err_status(StatusCode::InvalidArgument, "unknown query"), 0};
    if (size > 0 && data.size() >= size) {
        std::memset(data.data(), 0, size);
        if (it->second.kind == 8u && size >= 4u) {
            const uint32_t one = 1u;
            std::memcpy(data.data(), &one, 4u);
        }
    }
    return {ok_status(), 0u};
}

Status d3d9_register_resource(D3d9Device &device, uint32_t id, const D3d9Resource &resource) {
    device.registered_resources[id] = &resource;
    return ok_status();
}

Status d3d9_unregister_resource(D3d9Device &device, uint32_t id) {
    device.registered_resources.erase(id);
    device.registered_views.erase(id);
    return ok_status();
}

ValuesResult d3d9_registered_resource_ids(const D3d9Device &device) {
    ValuesResult out{};
    out.status = ok_status();
    for (const auto &kv : device.registered_resources)
        out.values.push_back(kv.first);
    return out;
}

D3d9ResetResult d3d9_reset(D3d9Device &device, const D3d9ResetRequest &request) {
    const auto surviving_decls = device.native.state().declarations();
    D3d9DeviceRequest dr{};
    dr.adapter = device.adapter;
    dr.device_type = device.device_type;
    dr.behavior_flags = device.behavior_flags;
    dr.present = request.present;
    dr.display_mode = request.display_mode;
    auto created = d3d9_create_device(device, dr);
    if (created.status.code == StatusCode::Ok) {
        for (const auto &[handle, elems] : surviving_decls)
            device.native.state().register_vertex_declaration(handle, elems.data(), elems.size());
        for (const auto &[handle, code] : device.vs_code)
            device.native.state().set_shader(false, handle, code.data(), code.size());
        for (const auto &[handle, code] : device.ps_code)
            device.native.state().set_shader(true, handle, code.data(), code.size());
    }
    return {created.status, created.present};
}

ValueResult d3d9_test_cooperative_level(D3d9Device &) {
    return {ok_status(), 0u};
}
Status d3d9_prepare_resource_reset(D3d9Device &, uint32_t, const D3d9Resource &) {
    return ok_status();
}
Status d3d9_reset_ready(D3d9Device &) {
    return ok_status();
}
void d3d9_commit_resource_reset(D3d9Device &, uint32_t, D3d9Resource &) {}
D3d9ResetResult d3d9_finish_reset(D3d9Device &device) {
    return {ok_status(), device.present_params};
}
Status d3d9_abort_reset(D3d9Device &) {
    return ok_status();
}

D3d9FrameResult d3d9_present(D3d9Device &device, rust::Slice<const D3d9Rect>,
                             rust::Slice<const D3d9Rect>) {
    return {ok_status(), device.present_params.width, device.present_params.height, {}};
}
D3d9FrameResult d3d9_present_deferred(D3d9Device &device, rust::Slice<const D3d9Rect> s,
                                      rust::Slice<const D3d9Rect> d) {
    return d3d9_present(device, s, d);
}
D3d9FrameResult d3d9_present_readback(const D3d9Device &device) {
    return {ok_status(), device.present_params.width, device.present_params.height, {}};
}
FrameHandoffResult d3d9_present_handoff(D3d9Device &, rust::Slice<const D3d9Rect>,
                                        rust::Slice<const D3d9Rect>) {
    return {err_status(StatusCode::Unsupported,
                       "WGPU present handoff unsupported in native-only build"),
            {}};
}
uint32_t present_lease_ready(std::size_t) {
    return 1u;
}
void release_present_lease(std::size_t) {}
void d3d9_commit_present(D3d9Device &) {}

D3d9SurfaceDescriptorResult d3d9_backbuffer_descriptor(const D3d9Device &device) {
    if (!device.created)
        return {err_status(StatusCode::InvalidArgument, "device not created"), {}};
    return {ok_status(), device.backbuffer_desc};
}

D3d9SurfaceDescriptorResult d3d9_depthbuffer_descriptor(const D3d9Device &device) {
    if (!device.created || !device.depthbuffer_desc.format)
        return {err_status(StatusCode::InvalidArgument, "no auto depth stencil"), {}};
    return {ok_status(), device.depthbuffer_desc};
}

ValueResult d3d9_number_of_swap_chains(const D3d9Device &) {
    return {ok_status(), 1u};
}

D3d9DisplayModeResult d3d9_display_mode(const D3d9Device &device, const D3d9DisplayModeRequest &) {
    return {ok_status(), device.present_params.width ? device.present_params.width : 1280u,
            device.present_params.height ? device.present_params.height : 720u, 60u, kFmtX8R8G8B8};
}

D3d9PresentParams d3d9_effective_present(const D3d9Device &device) {
    return device.present_params;
}

D3d9CapsResult d3d9_adapter_caps(uint32_t adapter) {
    D3d9CapsResult out{};
    if (adapter != 0) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid adapter");
        return out;
    }
    out.status = ok_status();
    std::array<uint32_t, 76> words{};
    // Layout matches D3DCAPS9 (304 bytes = 76 DWORDs) and d3d8-wgpu/src/d3d9.rs::caps_image.
    words[0] = 1u;                        // DeviceType = HAL
    words[1] = 0u;                        // AdapterOrdinal
    words[3] = 0x40000000u;               // Caps2 = CANAUTOGENMIPMAP
    words[5] = 0x8000000fu;               // PresentationIntervals
    words[7] = 0x00010000u | 0x00080000u; // DevCaps = HWTL | PUREDEVICE
    words[8] = 0x00020cf2u;               // PrimitiveMiscCaps
    words[9] = 0x02020190u;               // RasterCaps
    words[10] = 0x000000ffu;              // ZCmpCaps
    words[11] = 0x000033ffu;              // SrcBlendCaps
    words[12] = 0x000023ffu;              // DestBlendCaps
    words[13] = 0x000000ffu;              // AlphaCmpCaps
    words[14] = 0x00000208u;              // ShadeCaps
    words[15] = 0x0001ec05u;              // TextureCaps
    words[16] = 0x07030700u;              // TextureFilterCaps
    words[17] = 0x07030700u;              // CubeTextureFilterCaps
    words[18] = 0x07030700u;              // VolumeTextureFilterCaps
    words[19] = 0x0000001fu;              // TextureAddressCaps
    words[20] = 0x0000001fu;              // VolumeTextureAddressCaps
    words[22] = 8192u;                    // MaxTextureWidth
    words[23] = 8192u;                    // MaxTextureHeight
    words[24] = 2048u;                    // MaxVolumeExtent
    words[25] = 8192u;                    // MaxTextureRepeat
    words[26] = 8192u;                    // MaxTextureAspectRatio
    words[27] = 16u;                      // MaxAnisotropy
    words[34] = 0x000001ffu;              // StencilCaps
    words[35] = 8u;                       // FVFCaps
    words[36] = 0x0380ffffu;              // TextureOpCaps
    words[37] = 8u;                       // MaxTextureBlendStages
    words[38] = 8u;                       // MaxSimultaneousTextures
    words[39] = 0x0000003bu;              // VertexProcessingCaps
    words[40] = 8u;                       // MaxActiveLights
    words[41] = 6u;                       // MaxUserClipPlanes
    words[42] = 4u;                       // MaxVertexBlendMatrices
    words[45] = 0x000fffffu;              // MaxPrimitiveCount
    words[46] = 0x000fffffu;              // MaxVertexIndex
    words[47] = 16u;                      // MaxStreams
    words[48] = 0x0000ffffu;              // MaxStreamStride
    words[49] = 0xfffe0300u;              // VertexShaderVersion (vs_3_0)
    words[50] = 256u;                     // MaxVertexShaderConst
    words[51] = 0xffff0300u;              // PixelShaderVersion (ps_3_0)
    words[53] = 0x00000001u;              // DevCaps2 = STREAMOFFSET
    words[58] = 1u;                       // MasterAdapterOrdinal / AdapterOrdinalInGroup
    words[59] = 0x0001ffffu;              // DeclTypes
    words[60] = 4u;                       // NumSimultaneousRTs
    words[61] = 0x00000300u;              // StretchRectFilterCaps
    words[64] = 32u;                      // VS20Caps.NumTemps
    words[66] = 0x00000019u;              // PS20Caps.Caps
    words[68] = 32u;                      // PS20Caps.NumTemps
    words[70] = 512u;                     // PS20Caps.NumInstructionSlots
    words[74] = 512u;                     // MaxVertexShader30InstructionSlots
    words[75] = 512u;                     // MaxPixelShader30InstructionSlots
    const char *backend = os_getenv("RECOMP_D3D9_BACKEND");
    if (backend && std::strcmp(backend, "deko3d") == 0)
        words[44] = 0x42800000u;
    out.caps.resize(sizeof(words));
    std::memcpy(out.caps.data(), words.data(), sizeof(words));
    return out;
}

D3d9CapsResult d3d9_device_caps(const D3d9Device &device) {
    return d3d9_adapter_caps(device.adapter);
}

D3d9AdapterIdentifierResult d3d9_adapter_identifier(uint32_t adapter) {
    D3d9AdapterIdentifierResult out{};
    if (adapter != 0) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid adapter");
        return out;
    }
    out.status = ok_status();
    out.description = rust::String("Recomp Native OpenGL 4.3 Adapter");
    out.vendor_id = 0x10deu;
    out.device_id = 0x0001u;
    return out;
}

namespace {

bool adapter_display_format_ok(uint32_t fmt) {
    return fmt == kFmtX8R8G8B8 || fmt == kFmtA8R8G8B8 || fmt == kFmtR5G6B5;
}

bool gl_texture_format_ok(uint32_t fmt) {
    return fmt == kFmtA8R8G8B8 || fmt == kFmtX8R8G8B8 || fmt == kFmtR5G6B5 || fmt == kFmtA8 ||
           fmt == kFmtDxt1 || fmt == kFmtDxt3 || fmt == kFmtDxt5 ||
           bool(d3d9_gl::float_color_format(fmt));
}

bool texture_format_ok(uint32_t fmt) {
    const char *backend = os_getenv("RECOMP_D3D9_BACKEND");
    if (!backend || std::strcmp(backend, "deko3d") != 0)
        return gl_texture_format_ok(fmt);
    switch (fmt) {
    case kFmtR8G8B8:
    case kFmtX1R5G5B5:
    case kFmtA1R5G5B5:
    case kFmtA4R4G4B4:
    case kFmtX4R4G4B4:
    case kFmtA8B8G8R8:
    case kFmtX8B8G8R8:
    case kFmtG16R16:
    case kFmtA2R10G10B10:
    case kFmtA16B16G16R16:
    case kFmtL8:
    case kFmtA8L8:
    case 60u:
    case 61u:
    case 62u:
    case 63u:
    case kFmtL16:
        return true;
    default:
        return gl_texture_format_ok(fmt);
    }
}

bool gl_render_target_format_ok(uint32_t fmt) {
    return fmt == d3d9_gl::null_render_target_format || bool(d3d9_gl::color_target_format(fmt));
}

} // namespace

Status d3d9_check_device_type(const D3d9CheckDeviceTypeRequest &req) {
    if (req.adapter != 0 || req.device_type != 1u)
        return err_status(StatusCode::NotAvailable, "unsupported device type");
    if (!adapter_display_format_ok(req.adapter_format))
        return err_status(StatusCode::NotAvailable, "unsupported adapter format");
    if (!req.windowed) {
        if (req.adapter_format != kFmtX8R8G8B8 ||
            (req.backbuffer_format != kFmtX8R8G8B8 && req.backbuffer_format != kFmtA8R8G8B8))
            return err_status(StatusCode::NotAvailable,
                              "incompatible fullscreen backbuffer format");
        return ok_status();
    }
    if (req.backbuffer_format != 0u && !adapter_display_format_ok(req.backbuffer_format))
        return err_status(StatusCode::NotAvailable, "unsupported windowed backbuffer format");
    return ok_status();
}

Status d3d9_check_device_format(const D3d9CheckDeviceFormatRequest &req) {
    if (req.adapter != 0)
        return err_status(StatusCode::InvalidArgument, "invalid adapter");
    if (req.device_type != 1u || !adapter_display_format_ok(req.adapter_format))
        return err_status(StatusCode::NotAvailable, "unsupported device or adapter format");
    // D3DUSAGE_QUERY_LEGACYBUMPMAP and D3DUSAGE_QUERY_VERTEXTEXTURE. The caps
    // report neither, so a game that asks must get the same answer here.
    if (req.usage & (0x00008000u | 0x00100000u))
        return err_status(StatusCode::NotAvailable, "usage query is not supported");
    const uint32_t fmt = req.check_format;
    if (fmt == d3d9_gl::null_render_target_format) {
        return req.usage == 1u && (req.resource_type == 1u || req.resource_type == 3u)
                   ? ok_status()
                   : err_status(StatusCode::NotAvailable,
                                "NULL requires a render-target surface or texture");
    }
    if (req.resource_type == 6u) { // D3DRTYPE_VERTEXBUFFER
        return fmt == 100u ? ok_status()
                           : err_status(StatusCode::NotAvailable, "invalid vertex buffer format");
    }
    if (req.resource_type == 7u) { // D3DRTYPE_INDEXBUFFER
        return (fmt == kFmtIndex16 || fmt == kFmtIndex32)
                   ? ok_status()
                   : err_status(StatusCode::NotAvailable, "invalid index buffer format");
    }
    const bool depth = is_depth_format(fmt);
    const bool want_rt = (req.usage & 0x00000001u) != 0;
    const bool want_ds = (req.usage & 0x00000002u) != 0;
    const bool want_autogen = (req.usage & 0x00000400u) != 0;
    if (want_rt && want_ds)
        return err_status(StatusCode::NotAvailable, "cannot be both RT and DS");
    if (req.resource_type == 1u) { // D3DRTYPE_SURFACE
        if (depth)
            return want_ds
                       ? ok_status()
                       : err_status(StatusCode::NotAvailable, "depth surface requires DS usage");
        if (want_ds)
            return err_status(StatusCode::NotAvailable, "color format cannot be DS");
        if (want_rt)
            return gl_render_target_format_ok(fmt)
                       ? ok_status()
                       : err_status(StatusCode::NotAvailable, "unsupported RT surface format");
        return texture_format_ok(fmt)
                   ? ok_status()
                   : err_status(StatusCode::NotAvailable, "unsupported surface format");
    }
    if (req.resource_type == 3u || req.resource_type == 5u) { // TEXTURE / CUBETEXTURE
        if (req.resource_type == 5u && depth)
            return err_status(StatusCode::NotAvailable, "cube texture cannot be depth");
        if (depth)
            return (!want_rt && want_ds)
                       ? ok_status()
                       : err_status(StatusCode::NotAvailable, "invalid depth texture usage");
        if (want_ds)
            return err_status(StatusCode::NotAvailable, "color format cannot be DS");
        if (want_rt && !gl_render_target_format_ok(fmt))
            return err_status(StatusCode::NotAvailable,
                              "unsupported RT texture format " + std::to_string(fmt) +
                                  " (usage=" + std::to_string(req.usage) +
                                  ", resource type=" + std::to_string(req.resource_type) + ")");
        if (!want_rt && !texture_format_ok(fmt))
            return err_status(StatusCode::NotAvailable, "unsupported texture format");
        if (want_autogen && (fmt != kFmtA8R8G8B8 && fmt != kFmtX8R8G8B8))
            return err_status(StatusCode::NoAutogen, "format does not support autogen mipmaps");
        return ok_status();
    }
    if (req.resource_type == 2u || req.resource_type == 4u) { // VOLUME / VOLUMETEXTURE
        if (depth || want_rt || want_ds)
            return err_status(StatusCode::NotAvailable, "invalid volume usage");
        return texture_format_ok(fmt)
                   ? ok_status()
                   : err_status(StatusCode::NotAvailable, "unsupported volume format");
    }
    return err_status(StatusCode::NotAvailable, "unknown resource type");
}

ValueResult d3d9_check_device_multisample_type(const D3d9CheckMultiSampleRequest &req) {
    if (req.adapter != 0)
        return {err_status(StatusCode::InvalidArgument, "invalid adapter"), 0};
    if (req.device_type != 1u || req.multisample_type != 0u)
        return {err_status(StatusCode::NotAvailable, "multisampling unavailable"), 0};
    if (!gl_render_target_format_ok(req.surface_format) && !is_depth_format(req.surface_format))
        return {err_status(StatusCode::NotAvailable, "unsupported surface format"), 0};
    return {ok_status(), 1u};
}

Status d3d9_check_depth_stencil_match(const D3d9CheckDepthStencilRequest &req) {
    if (req.adapter != 0 || req.device_type != 1u ||
        !adapter_display_format_ok(req.adapter_format) ||
        !gl_render_target_format_ok(req.render_target_format) ||
        !is_depth_format(req.depth_stencil_format))
        return err_status(StatusCode::NotAvailable, "unsupported depth stencil match");
    return ok_status();
}

Status d3d9_check_device_format_conversion(const D3d9CheckFormatConversionRequest &req) {
    if (req.adapter != 0)
        return err_status(StatusCode::InvalidArgument, "invalid adapter");
    return ok_status();
}

AdapterInfoResult adapter_info() {
    return {ok_status(), {rust::String("Native OpenGL 4.3"), 0x10deu, 1u, 8192u, 16u, 16u, 16u}};
}

const d3d9_gl::NativeDeviceState &d3d9_native_state(const D3d9Device &device) {
    return device.native.state();
}

void d3d9_native_sync_state(const D3d9Device &src, d3d9_gl::NativeD3d9Device &dst) {
    const auto &snapshot = src.native.state().snapshot();
    const auto source_revision = snapshot.revision;
    const bool same_destination =
        src.synced_destination == &dst &&
        src.synced_destination_revision <= dst.state().snapshot().revision;
    if (same_destination && src.synced_source_revision == source_revision &&
        src.synced_destination_revision == dst.state().snapshot().revision)
        return;
    const auto shader_revision = src.native.state().shader_revision();
    const bool same_shaders =
        same_destination && src.synced_shader_revision == shader_revision &&
        src.synced_destination_shader_revision == dst.state().shader_revision();
    if (!same_shaders)
        for (auto &known : src.synced_shaders)
            known.clear();
    dst.state().sync_snapshot(
        snapshot, same_destination && src.synced_categories ? &*src.synced_categories : nullptr,
        same_destination && src.synced_own_categories ? &*src.synced_own_categories : nullptr);
    bool synced = true;
    for (const bool pixel : {false, true}) {
        const uint32_t handle = src.native.state().get_shader(pixel);
        if (same_shaders && src.synced_bound_shaders[pixel] == handle)
            continue;
        auto &known = src.synced_shaders[pixel];
        if (handle != 0 && known.find(handle) == known.end()) {
            const auto &map = pixel ? src.ps_code : src.vs_code;
            const auto it = map.find(handle);
            const bool copied =
                it != map.end() &&
                dst.state().set_shader(pixel, handle, it->second.data(), it->second.size());
            if (copied)
                known.insert(handle);
            synced = copied && synced;
        }
        synced = dst.state().bind_shader(pixel, handle) && synced;
        src.synced_bound_shaders[pixel] = handle;
    }
    const uint32_t decl = src.native.state().get_declaration();
    const uint32_t fvf = src.native.state().get_fvf();
    const bool same_declaration =
        same_destination && src.synced_declaration == decl && src.synced_fvf == fvf &&
        src.synced_declarations == src.native.state().declaration_revision() &&
        src.synced_destination_declarations == dst.state().declaration_revision();
    if (decl != 0 && !same_declaration) {
        const auto &declarations = src.native.state().declarations();
        const auto it = declarations.find(decl);
        synced =
            it != declarations.end() && !it->second.empty() &&
            dst.state().register_vertex_declaration(decl, it->second.data(), it->second.size()) &&
            synced;
    }
    if (!same_declaration)
        synced = dst.state().set_fvf_declaration(decl, fvf) && synced;
    src.synced_declaration = decl;
    src.synced_fvf = fvf;
    src.synced_declarations = src.native.state().declaration_revision();
    src.synced_destination_declarations = dst.state().declaration_revision();
    src.synced_destination = synced ? &dst : nullptr;
    src.synced_source_revision = source_revision;
    src.synced_destination_revision = dst.state().snapshot().revision;
    src.synced_shader_revision = shader_revision;
    src.synced_destination_shader_revision = dst.state().shader_revision();
    src.synced_categories.emplace(snapshot);
    src.synced_own_categories.emplace(dst.state().snapshot());
}

} // namespace recomp::d3d
