#include "d3d_bridge_native.h"
#include "guest_memory.h"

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

constexpr uint32_t kFmtUnknown = 0u;
constexpr uint32_t kFmtR8G8B8 = 20u;
constexpr uint32_t kFmtA8R8G8B8 = 21u;
constexpr uint32_t kFmtX8R8G8B8 = 22u;
constexpr uint32_t kFmtR5G6B5 = 23u;
constexpr uint32_t kFmtA1R5G5B5 = 25u;
constexpr uint32_t kFmtA4R4G4B4 = 26u;
constexpr uint32_t kFmtA8 = 28u;
constexpr uint32_t kFmtA8B8G8R8 = 32u;
constexpr uint32_t kFmtX8B8G8R8 = 33u;
constexpr uint32_t kFmtG16R16 = 34u;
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

Status ok_status() {
    return {StatusCode::Ok, {}, StateBlockError::None};
}

Status err_status(StatusCode code, const char *msg, StateBlockError sbe = StateBlockError::None) {
    return {code, rust::String(msg ? msg : ""), sbe};
}

Status err_status(StatusCode code, const std::string &msg,
                  StateBlockError sbe = StateBlockError::None) {
    return {code, rust::String(msg), sbe};
}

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
    case kFmtA1R5G5B5:
    case kFmtA4R4G4B4:
    case kFmtA8L8:
    case kFmtL16:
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
    case kFmtD24S8:
    case kFmtD24X8:
    case kFmtD32:
    case kFmtG16R16F:
    case kFmtR32F:
        bpp = 4;
        break;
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
struct D3dxSurfaceData {};
struct D3dxConstantTable {};
struct D3dxEffect {};
struct D3dxEffectPool {};

struct D3d9Resource {
    uint32_t resource_type =
        0; // 1=surface, 2=volume, 3=texture, 4=volume_tex, 5=cube_tex, 6=vb, 7=ib
    D3d9BufferDescriptor buffer_desc{};
    D3d9TextureDescriptor texture_desc{};
    D3d9SurfaceDescriptor surface_desc{};
    std::vector<uint8_t> buffer_bytes;

    struct SubLevel {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depth = 1;
        uint32_t pitch = 0;
        uint32_t slice_pitch = 0;
        uint64_t generation = 1;
        bool locked = false;
        std::vector<uint8_t> bytes;
    };
    std::map<uint64_t, SubLevel> levels;
    uint32_t priority = 0;
    uint32_t lod = 0;
    uint32_t autogen_filter = 2;
    std::map<std::pair<uint32_t, std::string>, std::vector<uint8_t>> private_data;

    static uint64_t level_key(uint32_t face, uint32_t level) {
        return (uint64_t(face) << 32) | level;
    }

    SubLevel *find_level(uint32_t face, uint32_t level) {
        auto it = levels.find(level_key(face, level));
        return it == levels.end() ? nullptr : &it->second;
    }
    const SubLevel *find_level(uint32_t face, uint32_t level) const {
        auto it = levels.find(level_key(face, level));
        return it == levels.end() ? nullptr : &it->second;
    }
};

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

struct GuestTexture {
    d3d9_gl::NativeGuestTexture native;
    d3d9_gl::NativeGuestTextureBudget budget;
    d3d9_gl::CpuShadowResources shadow;
    uint32_t shadow_id = 1;
    bool shadow_registered = false;

    void ensure_shadow(const D3d9Resource &res) {
        if (shadow_registered)
            return;
        if (res.resource_type == 1u) {
            const auto desc = d3d9_gl::make_native_surface_descriptor(
                res.surface_desc.width, res.surface_desc.height, res.surface_desc.format,
                res.surface_desc.usage, res.surface_desc.pool, res.surface_desc.multisample_type);
            shadow.create(shadow_id, desc);
        } else {
            const auto kind = res.resource_type == 5u   ? d3d9_gl::NativeResourceKind::cube
                              : res.resource_type == 4u ? d3d9_gl::NativeResourceKind::volume
                                                        : d3d9_gl::NativeResourceKind::texture_2d;
            const auto desc = d3d9_gl::make_native_texture_descriptor(
                kind, res.texture_desc.width, res.texture_desc.height, res.texture_desc.depth,
                res.texture_desc.levels, res.texture_desc.format, res.texture_desc.usage,
                res.texture_desc.pool);
            shadow.create(shadow_id, desc);
        }
        for (const auto &kv : res.levels) {
            d3d9_gl::NativeSubresourceDescriptor sd{};
            sd.face = uint32_t(kv.first >> 32);
            sd.level = uint32_t(kv.first & 0xffffffffu);
            sd.width = kv.second.width;
            sd.height = kv.second.height;
            sd.depth = kv.second.depth;
            sd.row_pitch = kv.second.pitch;
            sd.slice_pitch = kv.second.slice_pitch;
            shadow.write_subresource(shadow_id, sd, kv.second.bytes.data(), kv.second.bytes.size());
        }
        shadow_registered = true;
    }
};

struct D3d9Device {
    d3d9_gl::NativeD3d9Device native;
    bool created = false;
    bool in_scene = false;
    uint32_t adapter = 0;
    uint32_t device_type = 1;
    uint32_t focus_window = 0;
    uint32_t behavior_flags = 0;
    D3d9PresentParams present_params{};
    D3d9SurfaceDescriptor backbuffer_desc{};
    D3d9SurfaceDescriptor depthbuffer_desc{};
    uint32_t implicit_backbuffer_id = 0;
    uint32_t implicit_depth_id = 0;
    std::array<uint32_t, 4> render_targets{};
    uint32_t depth_stencil = 0;

    uint32_t next_vs_handle = 1;
    uint32_t next_ps_handle = 1;
    std::unordered_map<uint32_t, std::vector<uint32_t>> vs_code;
    std::unordered_map<uint32_t, std::vector<uint32_t>> ps_code;

    uint32_t next_state_block = 1;
    std::unordered_map<uint32_t, d3d9_gl::NativeStateBlock> state_blocks;

    struct Query {
        uint32_t kind = 0;
        bool issued = false;
    };
    uint32_t next_query_handle = 1;
    std::unordered_map<uint32_t, Query> queries;

    std::unordered_map<uint32_t, const D3d9Resource *> registered_resources;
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
template <>
void box_delete<recomp::d3d::D3dxConstantTable>(recomp::d3d::D3dxConstantTable *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::D3dxEffect>(recomp::d3d::D3dxEffect *p) noexcept {
    delete p;
}
template <> void box_delete<recomp::d3d::D3dxEffectPool>(recomp::d3d::D3dxEffectPool *p) noexcept {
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

    device.created = true;
    device.in_scene = false;
    device.adapter = request.adapter;
    device.device_type = request.device_type;
    device.focus_window = 0;
    device.behavior_flags = request.behavior_flags;
    device.present_params = pp;
    device.state_blocks.clear();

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
    uint32_t handle = 0;
    std::vector<d3d9_gl::NativeVertexElement> elems;
    uint32_t offset = 0;
    const uint32_t pos = fvf & 0x00eu;
    if (pos == 0x002u) {
        elems.push_back({0, offset, 2, 0, 0, 0});
        offset += 12;
    } else if (pos == 0x004u) {
        elems.push_back({0, offset, 3, 0, 9, 0});
        offset += 16;
    }
    if (fvf & 0x010u) {
        elems.push_back({0, offset, 2, 0, 3, 0});
        offset += 12;
    }
    if (fvf & 0x040u) {
        elems.push_back({0, offset, 4, 0, 10, 0});
        offset += 4;
    }
    if (fvf & 0x080u) {
        elems.push_back({0, offset, 4, 0, 10, 1});
        offset += 4;
    }
    const uint32_t tex_count = (fvf >> 8) & 0xfu;
    for (uint32_t t = 0; t < tex_count && t < 8u; ++t) {
        elems.push_back({0, offset, 1, 0, 5, t});
        offset += 8;
    }
    if (elems.empty() ||
        !device.native.state().create_vertex_declaration(elems.data(), elems.size(), handle))
        return {err_status(StatusCode::InvalidArgument, "invalid FVF"), 0};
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
    return device.native.state().set_declaration(handle)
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
    size_t used_words = code.size();
    for (size_t i = 1; i < code.size();) {
        const uint32_t tok = code[i++];
        const uint32_t op = tok & 0xffffu;
        if (op == 0xffffu) {
            used_words = i;
            break;
        }
        if (op == 0xfffeu)
            i += (tok >> 16) & 0x7fffu;
        else
            i += (tok >> 24) & 0x0fu;
    }
    const uint32_t handle = pixel ? device.next_ps_handle++ : device.next_vs_handle++;
    std::vector<uint32_t> words(code.begin(), code.begin() + used_words);
    if (pixel)
        device.ps_code[handle] = words;
    else
        device.vs_code[handle] = words;
    const uint32_t prev = device.native.state().get_shader(pixel);
    device.native.state().set_shader(pixel, handle, words.data(), words.size());
    device.native.state().bind_shader(pixel, prev);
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
    auto it = device.state_blocks.find(handle);
    if (it == device.state_blocks.end())
        return err_status(StatusCode::InvalidArgument, "unknown state block handle",
                          StateBlockError::InvalidStateBlock);
    return device.native.state().capture_state_block(it->second)
               ? ok_status()
               : err_status(StatusCode::InvalidArgument, "capture state block failed");
}

Status d3d9_apply_state_block(D3d9Device &device, uint32_t handle) {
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

D3d9BlockBindingsResult d3d9_state_block_bindings(const D3d9Device &, uint32_t) {
    D3d9BlockBindingsResult out{};
    out.status = ok_status();
    return out;
}

D3d9BindingSnapshot d3d9_current_bindings(const D3d9Device &device) {
    D3d9BindingSnapshot snap{};
    snap.live.indices = device.native.state().get_indices();
    snap.live.declaration = device.native.state().get_declaration();
    snap.live.vertex_shader = device.native.state().get_shader(false);
    snap.live.pixel_shader = device.native.state().get_shader(true);
    for (uint32_t i = 0; i < 16; ++i) {
        d3d9_gl::NativeStreamBinding binding{};
        if (device.native.state().get_stream_source(i, binding))
            snap.live.streams[i] = binding.resource;
    }
    for (uint32_t s = 0; s < 16; ++s) {
        uint32_t tid = 0;
        if (device.native.state().get_texture(s, tid))
            snap.live.textures[s] = tid;
    }
    snap.recording_active = device.native.state().recording_state_block();
    snap.render_target = device.render_targets[0];
    snap.depth_stencil = device.depth_stencil;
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
    res.request.usage = usage;
    res.request.pool = offscreen ? pool_or_multisample : 0u;
    res.request.multisample_type = offscreen ? 0u : pool_or_multisample;
    res.request.multisample_quality = offscreen ? 0u : quality;
    res.request.lockable = offscreen ? true : lockable_or_discard;
    res.request.discard = !offscreen && lockable_or_discard;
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
    state.ensure_shadow(resource);
    d3d9_gl::NativeTextureBox box{};
    const d3d9_gl::NativeTextureBox *box_ptr = nullptr;
    if (!request.full_region) {
        box = {request.left, request.top, request.right, request.bottom, 0, 1};
        box_ptr = &box;
    }
    const auto lock =
        state.native.lock_rect(state.shadow, state.shadow_id, state.budget, to_native_memory(cb),
                               0u, request.level, box_ptr, request.flags, out);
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
    const auto s = state.native.unlock(state.shadow, state.shadow_id, state.budget,
                                       to_native_memory(cb), 0u, level);
    if (s != d3d9_gl::NativeGuestTextureStatus::ok)
        return texture_status_to_bridge(s);
    if (auto *lvl = resource.find_level(0u, level)) {
        const auto snap = state.shadow.texture_snapshot(state.shadow_id, 0u, level);
        if (snap && snap.bytes && !snap.bytes->empty()) {
            lvl->bytes = *snap.bytes;
            ++lvl->generation;
        }
    }
    return ok_status();
}

Status guest_texture_release(GuestTexture &state, std::size_t callbacks) {
    const auto *cb = as_callbacks(callbacks);
    if (!cb)
        return ok_status();
    return texture_status_to_bridge(state.native.release(state.budget, to_native_memory(cb)));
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
    words[0] = vertex ? 0u : resource.buffer_desc.format;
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
    const uint32_t depth = request.kind == D3d9TextureKind::Volume ? request.depth : 1u;
    const uint32_t faces = request.kind == D3d9TextureKind::Cube ? 6u : 1u;
    const uint32_t levels =
        compute_mip_levels(request.width, request.height, depth, request.levels);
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
            if (!format_layout(request.format, w, h, pitch, slice_pitch)) {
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
    uint32_t pitch = 0, slice_pitch = 0;
    if (!format_layout(request.format, request.width, request.height, pitch, slice_pitch))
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
constexpr uint32_t kD3dxIffTga = 2u;
constexpr uint32_t kD3dxIffPng = 3u;
constexpr uint32_t kD3dxIffDds = 4u;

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
    const uint32_t levels = std::max(1u, read_le32(data + 28));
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
            const uint32_t lw = std::max(1u, width >> l);
            const uint32_t lh = std::max(1u, height >> l);
            const uint32_t ld = std::max(1u, depth >> l);
            uint32_t p = 0, sp = 0;
            if (!format_layout(fmt, lw, lh, p, sp)) {
                err = "unsupported DDS level layout";
                return false;
            }
            const size_t bytes_needed = size_t(sp) * size_t(ld);
            if (offset + bytes_needed > size) {
                err = "truncated DDS payload";
                return false;
            }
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
    uint8_t bit_depth = 0, color_type = 0;
    std::vector<uint8_t> idat;
    std::vector<uint8_t> plte;
    std::vector<uint8_t> trns;
    size_t pos = 8u;
    while (pos + 12u <= size) {
        const uint32_t len = read_be32(data + pos);
        const uint8_t *type = data + pos + 4u;
        pos += 8u;
        if (pos + len + 4u > size) {
            err = "truncated PNG chunk";
            return false;
        }
        if (std::memcmp(type, "IHDR", 4) == 0 && len >= 13u) {
            w = read_be32(data + pos);
            h = read_be32(data + pos + 4u);
            bit_depth = data[pos + 8u];
            color_type = data[pos + 9u];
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
    if (!w || !h || bit_depth != 8u || idat.empty()) {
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
    const uint32_t h = uint32_t(raw_h < 0 ? -raw_h : raw_h);
    const bool top_down = raw_h < 0;
    const size_t row_bytes = ((size_t(w) * bpp + 31u) / 32u) * 4u;
    if (data_off + row_bytes * h > size) {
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

    const bool is_dds = img.info.image_file_format == kD3dxIffDds;
    const uint32_t skip =
        (is_dds && request.mip_filter != kD3dxDefault) ? ((request.mip_filter >> 26) & 0x1fu) : 0u;
    if (skip >= img.info.mip_levels && img.info.mip_levels > 0u)
        return {err_status(StatusCode::InvalidArgument, "D3DX skip exceeds mip chain"), {}};

    const uint32_t top_w = std::max(1u, img.info.width >> skip);
    const uint32_t top_h = std::max(1u, img.info.height >> skip);
    const uint32_t top_d = std::max(1u, img.info.depth >> skip);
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

    const uint32_t avail_levels = std::max(1u, img.info.mip_levels - skip);
    uint32_t max_levels = 1u;
    for (uint32_t w = base_w, h = base_h, d = base_d; w > 1u || h > 1u || d > 1u;
         w = std::max(1u, w >> 1u), h = std::max(1u, h >> 1u), d = std::max(1u, d >> 1u)) {
        ++max_levels;
    }
    uint32_t levels = request.levels;
    if (levels == 0u || levels == kD3dxDefault)
        levels = max_levels;
    else if (levels == kD3dxFromFile)
        levels = avail_levels;
    levels = std::min(levels, max_levels);
    if (is_dxt_format(target_fmt))
        levels = std::min(levels, avail_levels);

    resource.resource_type = request.kind == D3d9TextureKind::Cube
                                 ? 5u
                                 : (request.kind == D3d9TextureKind::Volume ? 4u : 3u);
    resource.texture_desc = {
        target_fmt, resource.resource_type, request.usage, request.pool, base_w, base_h, base_d,
        levels};
    resource.levels.clear();

    const uint32_t faces = request.kind == D3d9TextureKind::Cube ? 6u : 1u;
    for (uint32_t f = 0; f < faces; ++f) {
        const auto &src_face = img.faces[std::min<size_t>(f, img.faces.size() - 1u)];
        if (target_fmt == img.info.format && base_w == top_w && base_h == top_h &&
            base_d == top_d) {
            for (uint32_t l = 0; l < std::min(levels, avail_levels); ++l) {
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
            continue;
        }
        if ((target_fmt == kFmtA8R8G8B8 || target_fmt == kFmtX8R8G8B8) &&
            (img.info.format == kFmtA8R8G8B8 || img.info.format == kFmtX8R8G8B8)) {
            std::vector<uint8_t> cur =
                scale_argb_bilinear(src_face[skip], top_w, top_h, base_w, base_h);
            for (uint32_t l = 0; l < levels; ++l) {
                const uint32_t lw = std::max(1u, base_w >> l);
                const uint32_t lh = std::max(1u, base_h >> l);
                if (l > 0u) {
                    const uint32_t pw = std::max(1u, base_w >> (l - 1u));
                    const uint32_t ph = std::max(1u, base_h >> (l - 1u));
                    cur = downsample_argb_box(cur, pw, ph, lw, lh);
                }
                D3d9Resource::SubLevel sl{};
                sl.width = lw;
                sl.height = lh;
                sl.depth = 1u;
                sl.pitch = lw * 4u;
                sl.slice_pitch = lw * lh * 4u;
                sl.bytes = cur;
                resource.levels[D3d9Resource::level_key(f, l)] = std::move(sl);
            }
            continue;
        }
        return {err_status(StatusCode::Unsupported,
                           "D3DX texture conversion unsupported in native-only build"),
                {}};
    }

    D3dxImageInfo out_info = img.info;
    out_info.width = base_w;
    out_info.height = base_h;
    out_info.depth = base_d;
    out_info.mip_levels = levels;
    out_info.format = target_fmt;
    return {ok_status(), out_info};
}
D3dxSurfaceReadResult d3d9_d3dx_surface_read(D3d9Device &, D3d9Resource &, uint32_t, uint32_t,
                                             const D3d9Rect &, bool, uint32_t) {
    return {
        err_status(StatusCode::Unsupported, "D3DX surface read unsupported in native-only build"),
        rust::Box<D3dxSurfaceData>(new D3dxSurfaceData())};
}
Status d3d9_d3dx_surface_store(D3d9Device &, D3d9Resource &, uint32_t, uint32_t, const D3d9Rect &,
                               bool, const D3dxSurfaceData &, uint32_t) {
    return err_status(StatusCode::Unsupported,
                      "D3DX surface store unsupported in native-only build");
}
D3dxBytesResult d3d9_d3dx_save_surface(D3d9Device &, D3d9Resource &, uint32_t, uint32_t,
                                       const D3d9Rect &, bool, uint32_t) {
    return {
        err_status(StatusCode::Unsupported, "D3DX save surface unsupported in native-only build"),
        {}};
}
D3dxBytesResult d3d9_d3dx_save_texture(D3d9Device &, D3d9Resource &, uint32_t) {
    return {
        err_status(StatusCode::Unsupported, "D3DX save texture unsupported in native-only build"),
        {}};
}

rust::Box<D3dxConstantTable> new_d3dx_constant_table() {
    return rust::Box<D3dxConstantTable>(new D3dxConstantTable());
}
D3dxConstantTableDesc d3dx_constant_table_info(const D3dxConstantTable &) {
    return {};
}
D3dxConstantTableResult d3dx_constant_table_create(D3dxConstantTable &,
                                                   rust::Slice<const uint32_t>) {
    return {
        err_status(StatusCode::Unsupported, "D3DX constant table unsupported in native-only build"),
        {}};
}
D3dxConstantDescResult d3dx_constant_table_desc(const D3dxConstantTable &, uint32_t) {
    return {
        err_status(StatusCode::Unsupported, "D3DX constant table unsupported in native-only build"),
        {}};
}
int32_t d3dx_constant_table_find(const D3dxConstantTable &, uint32_t, rust::Slice<const uint8_t>) {
    return -1;
}
int32_t d3dx_constant_table_constant(const D3dxConstantTable &, uint32_t, uint32_t) {
    return -1;
}
int32_t d3dx_constant_table_element(const D3dxConstantTable &, uint32_t, uint32_t) {
    return -1;
}
uint32_t d3dx_constant_table_sampler(const D3dxConstantTable &, uint32_t) {
    return 0xffffffffu;
}
Status d3dx_constant_table_apply(D3d9Device &, const D3dxConstantTable &, uint32_t, uint32_t,
                                 rust::Slice<const uint8_t>) {
    return err_status(StatusCode::Unsupported,
                      "D3DX constant table unsupported in native-only build");
}
Status d3dx_constant_table_defaults(D3d9Device &, const D3dxConstantTable &) {
    return err_status(StatusCode::Unsupported,
                      "D3DX constant table unsupported in native-only build");
}
uint64_t d3dx_constant_table_input_size(const D3dxConstantTable &, uint32_t, uint32_t, uint64_t) {
    return 0;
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
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r)
            if (std::fabs(m[r][col]) > std::fabs(m[pivot][col]))
                pivot = r;
        if (std::fabs(m[pivot][col]) < 1e-12) {
            out.status = ok_status();
            out.valid = false;
            out.determinant = 0.f;
            return out;
        }
        if (pivot != col) {
            for (int c = 0; c < 8; ++c)
                std::swap(m[col][c], m[pivot][c]);
            det = -det;
        }
        const double diag = m[col][col];
        det *= diag;
        for (int c = 0; c < 8; ++c)
            m[col][c] /= diag;
        for (int r = 0; r < 4; ++r) {
            if (r == col)
                continue;
            const double factor = m[r][col];
            for (int c = 0; c < 8; ++c)
                m[r][c] -= factor * m[col][c];
        }
    }
    out.status = ok_status();
    out.valid = true;
    out.determinant = float(det);
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out.values[size_t(r * 4 + c)] = float(m[r][4 + c]);
    return out;
}

rust::Box<D3dxEffect> new_d3dx_effect() {
    return rust::Box<D3dxEffect>(new D3dxEffect());
}
rust::Box<D3dxEffectPool> new_d3dx_effect_pool() {
    return rust::Box<D3dxEffectPool>(new D3dxEffectPool());
}
uint32_t d3dx_effect_pool_id(const D3dxEffectPool &) {
    return 0;
}
D3dxEffectCreateResult d3dx_effect_create(D3dxEffect &, D3d9Device &, rust::Slice<const uint8_t>,
                                          uint32_t) {
    return {
        err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"), 0, {}};
}
Status d3dx_effect_join_pool(D3dxEffect &, const D3dxEffectPool &, uint32_t) {
    return err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build");
}
D3dxEffectDescResult d3dx_effect_desc(const D3dxEffect &) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
D3dxEffectParamDescResult d3dx_effect_param_desc(const D3dxEffect &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
D3dxBytesResult d3dx_effect_param_name(const D3dxEffect &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
D3dxBytesResult d3dx_effect_param_semantic(const D3dxEffect &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
D3dxEffectTechniqueDescResult d3dx_effect_technique_desc(const D3dxEffect &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
D3dxEffectPassDescResult d3dx_effect_pass_desc(const D3dxEffect &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
D3dxBytesResult d3dx_effect_pass_shader(const D3dxEffect &, uint32_t, bool) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
uint32_t d3dx_effect_find(const D3dxEffect &, uint32_t, rust::Slice<const uint8_t>, uint32_t) {
    return 0;
}
uint32_t d3dx_effect_enum(const D3dxEffect &, uint32_t, uint32_t, uint32_t) {
    return 0;
}
Status d3dx_effect_set(D3dxEffect &, uint32_t, uint32_t, rust::Slice<const uint8_t>) {
    return err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build");
}
Status d3dx_effect_set_raw(D3dxEffect &, uint32_t, uint32_t, rust::Slice<const uint8_t>) {
    return err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build");
}
D3dxBytesResult d3dx_effect_get(const D3dxEffect &, uint32_t, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {}};
}
D3dxEffectTextureSetResult d3dx_effect_set_texture(D3dxEffect &, uint32_t, uint32_t) {
    D3dxEffectTextureSetResult out{};
    out.status =
        err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build");
    return out;
}
ValueResult d3dx_effect_texture(const D3dxEffect &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"), 0};
}
D3dxTextureRefCounts d3dx_effect_texture_ref_counts(const D3dxEffect &, uint32_t, uint32_t) {
    return {};
}
D3dxTextureRefCounts d3dx_effect_pool_texture_ref_counts(const D3dxEffectPool &, uint32_t,
                                                         uint32_t) {
    return {};
}
Status d3dx_effect_set_technique(D3dxEffect &, uint32_t) {
    return err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build");
}
uint32_t d3dx_effect_current_technique(const D3dxEffect &) {
    return 0;
}
Status d3dx_effect_validate_technique(const D3dxEffect &, uint32_t) {
    return err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build");
}
uint32_t d3dx_effect_find_next_valid(const D3dxEffect &, uint32_t) {
    return 0;
}
bool d3dx_effect_is_parameter_used(const D3dxEffect &, uint32_t, uint32_t) {
    return false;
}
uint32_t d3dx_effect_flags(const D3dxEffect &, uint32_t) {
    return 0;
}
uint32_t d3dx_effect_pool_id_of(const D3dxEffect &) {
    return 0;
}
D3dxEffectShadersResult d3dx_effect_prepare_shaders(D3dxEffect &, D3d9Device &) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {},
            {}};
}
ValueResult d3dx_effect_begin(D3dxEffect &, D3d9Device &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"), 0};
}
D3dxEffectRunResult d3dx_effect_begin_pass(D3dxEffect &, D3d9Device &, uint32_t) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {},
            {},
            false,
            false};
}
D3dxEffectRunResult d3dx_effect_commit(D3dxEffect &, D3d9Device &) {
    return {err_status(StatusCode::Unsupported, "D3DX effect unsupported in native-only build"),
            {},
            {},
            false,
            false};
}
Status d3dx_effect_batch_finish(D3dxEffect &, bool) {
    return ok_status();
}
void d3dx_effect_recycle(D3dxEffect &, rust::Vec<D3dxEffectCommand>, rust::Vec<float>) {}
bool d3dx_effect_batch_active(const D3dxEffect &) {
    return false;
}
Status d3dx_effect_set_state_manager(D3dxEffect &, bool) {
    return ok_status();
}
Status d3dx_effect_end_pass(D3dxEffect &) {
    return ok_status();
}
Status d3dx_effect_end(D3dxEffect &, D3d9Device &) {
    return ok_status();
}
Status d3dx_effect_on_lost(D3dxEffect &, D3d9Device &) {
    return ok_status();
}
Status d3dx_effect_on_reset(D3dxEffect &, D3d9Device &) {
    return ok_status();
}
void d3dx_effect_release(D3dxEffect &) {}
rust::Vec<uint32_t> d3dx_effect_texture_refs(const D3dxEffect &) {
    return {};
}
rust::Vec<uint32_t> d3dx_effect_pool_texture_refs(const D3dxEffectPool &) {
    return {};
}
D3d9BindingsResult d3dx_effect_saved_bindings(const D3dxEffect &) {
    return {ok_status(), {}};
}
void d3dx_effect_shutdown(D3dxEffect &, D3d9Device &) {}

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

D3d9LevelLockResult d3d9_level_lock_prepare(D3d9Resource &resource,
                                            const D3d9LevelLockRequest &request) {
    D3d9LevelLockResult out{};
    const auto *lvl = resource.find_level(request.face, request.level);
    if (!lvl) {
        out.status = err_status(StatusCode::InvalidArgument, "invalid subresource");
        return out;
    }
    if (lvl->locked) {
        out.status = err_status(StatusCode::InvalidArgument, "subresource already locked");
        return out;
    }
    out.status = ok_status();
    out.pitch = lvl->pitch;
    out.slice_pitch = lvl->slice_pitch;
    out.offset = 0;
    out.size = uint32_t(lvl->bytes.size());
    out.total = uint32_t(lvl->bytes.size());
    return out;
}

D3d9LevelLockResult d3d9_level_lock_commit(D3d9Resource &resource,
                                           const D3d9LevelLockRequest &request) {
    auto out = d3d9_level_lock_prepare(resource, request);
    if (out.status.code == StatusCode::Ok) {
        if (auto *lvl = resource.find_level(request.face, request.level))
            lvl->locked = true;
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

D3d9CpuTextureLevelResult d3d9_cpu_texture_snapshot_face_level(const D3d9Resource &resource,
                                                               uint32_t face, uint32_t level) {
    const auto *lvl = resource.find_level(face, level);
    if (!lvl)
        return {err_status(StatusCode::InvalidArgument, "invalid subresource"), 0, 0, 0};
    if (lvl->locked)
        return {err_status(StatusCode::InvalidArgument, "subresource is locked"), 0, 0, 0};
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
    lvl->locked = false;
    if (!bytes.empty() && bytes.size() <= lvl->bytes.size()) {
        std::memcpy(lvl->bytes.data(), bytes.data(), bytes.size());
        ++lvl->generation;
    }
    return {ok_status(), false};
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
    device.registered_resources[id] = &resource;
    return ok_status();
}

Status d3d9_register_implicit_targets(D3d9Device &device, uint32_t backbuffer, uint32_t depth) {
    device.implicit_backbuffer_id = backbuffer;
    device.implicit_depth_id = depth;
    device.render_targets[0] = backbuffer;
    device.depth_stencil = depth;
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

Status d3d9_set_render_target(D3d9Device &device, uint32_t index, uint32_t id, uint32_t, uint32_t,
                              bool, bool) {
    if (index >= device.render_targets.size())
        return err_status(StatusCode::InvalidArgument, "render target index out of range");
    device.render_targets[index] = id;
    return ok_status();
}

Status d3d9_set_depth_stencil(D3d9Device &device, uint32_t id, uint32_t, uint32_t, bool) {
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
                           uint32_t src_level, rust::Slice<const D3d9Rect>,
                           D3d9Resource &destination, uint32_t dst_face, uint32_t dst_level,
                           int32_t, int32_t) {
    const auto *src = source.find_level(src_face, src_level);
    auto *dst = destination.find_level(dst_face, dst_level);
    if (!src || !dst || src->bytes.size() != dst->bytes.size())
        return err_status(StatusCode::InvalidArgument, "incompatible UpdateSurface subresources");
    dst->bytes = src->bytes;
    ++dst->generation;
    return ok_status();
}

Status d3d9_update_texture(D3d9Device &, D3d9Resource &source, D3d9Resource &destination) {
    for (auto &kv : destination.levels) {
        auto it = source.levels.find(kv.first);
        if (it != source.levels.end() && it->second.bytes.size() == kv.second.bytes.size()) {
            kv.second.bytes = it->second.bytes;
            ++kv.second.generation;
        }
    }
    return ok_status();
}

Status d3d9_get_render_target_data(D3d9Device &, uint32_t, D3d9Resource &, uint32_t, uint32_t) {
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
    D3d9DeviceRequest dr{};
    dr.adapter = device.adapter;
    dr.device_type = device.device_type;
    dr.behavior_flags = device.behavior_flags;
    dr.present = request.present;
    dr.display_mode = request.display_mode;
    auto created = d3d9_create_device(device, dr);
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
    words[0] = 1u;
    words[1] = 0u;
    words[3] = 0x00020000u;
    words[5] = 0x80000001u;
    words[7] = 0x0019bef0u;
    words[13] = 8192u;
    words[14] = 8192u;
    words[15] = 2048u;
    words[22] = 16u;
    words[28] = 8u;
    words[29] = 8u;
    words[31] = 8u;
    words[32] = 6u;
    words[33] = 4u;
    words[36] = 0x00ffffffu;
    words[37] = 0x00ffffffu;
    words[38] = 16u;
    words[39] = 65535u;
    words[40] = 0xfffe0300u;
    words[41] = 256u;
    words[42] = 0xffff0300u;
    words[45] = 4u;
    words[49] = 0x0000001fu;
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

Status d3d9_check_device_type(const D3d9CheckDeviceTypeRequest &req) {
    if (req.adapter != 0 || req.device_type != 1u)
        return err_status(StatusCode::NotAvailable, "unsupported device type");
    return ok_status();
}

Status d3d9_check_device_format(const D3d9CheckDeviceFormatRequest &req) {
    if (req.adapter != 0)
        return err_status(StatusCode::InvalidArgument, "invalid adapter");
    uint32_t p = 0, s = 0;
    if (!format_layout(req.check_format, 4u, 4u, p, s))
        return err_status(StatusCode::NotAvailable, "unsupported format");
    return ok_status();
}

ValueResult d3d9_check_device_multisample_type(const D3d9CheckMultiSampleRequest &req) {
    if (req.adapter != 0)
        return {err_status(StatusCode::InvalidArgument, "invalid adapter"), 0};
    if (req.multisample_type > 1u)
        return {err_status(StatusCode::NotAvailable, "multisampling unavailable"), 0};
    return {ok_status(), 1u};
}

Status d3d9_check_depth_stencil_match(const D3d9CheckDepthStencilRequest &req) {
    if (req.adapter != 0 || !is_depth_format(req.depth_stencil_format))
        return err_status(StatusCode::NotAvailable, "unsupported depth stencil format");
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

} // namespace recomp::d3d
