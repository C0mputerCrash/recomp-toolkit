#pragma once

#include "native_device.h"
#include "render_target_cache.h"

#include <algorithm>

namespace d3d9_gl {

inline std::uint32_t native_target_mip_extent(std::uint32_t extent, std::uint32_t level) {
    while (level-- && extent > 1)
        extent >>= 1;
    return std::max(1u, extent);
}

// Convert a native D3D9 target binding and CPU-owned descriptor into the
// renderer's backend-neutral view. GPU writes do not require a CPU snapshot.
inline bool native_color_target_view(const CpuShadowResources &resources,
                                     const NativeTargetBinding &binding, D3d9ColorView &out) {
    NativeResourceDescriptor descriptor;
    if (!binding.view || !binding.resource || !resources.descriptor(binding.resource, descriptor) ||
        descriptor.kind == NativeResourceKind::vertex_buffer ||
        descriptor.kind == NativeResourceKind::index_buffer ||
        descriptor.kind == NativeResourceKind::volume || !descriptor.width || !descriptor.height ||
        !descriptor.levels || binding.level >= descriptor.levels)
        return false;
    if (descriptor.kind == NativeResourceKind::cube) {
        if (binding.face >= 6 || binding.volume)
            return false;
    } else if (binding.face != 0 || binding.volume) {
        return false;
    }
    std::uint32_t resource_type = 0;
    switch (descriptor.kind) {
    case NativeResourceKind::surface:
        resource_type = 1;
        if (binding.level != 0 || descriptor.levels != 1)
            return false;
        break;
    case NativeResourceKind::texture_2d:
        resource_type = 3;
        break;
    case NativeResourceKind::cube:
        resource_type = 5;
        break;
    default:
        return false;
    }
    out = {binding.view,
           binding.resource,
           resource_type,
           binding.face,
           binding.level,
           descriptor.format,
           descriptor.width,
           descriptor.height,
           descriptor.usage,
           descriptor.levels,
           descriptor.multisample_type,
           false};
    return true;
}

inline bool native_depth_target_view(const CpuShadowResources &resources,
                                     const NativeTargetBinding &binding, D3d9DepthView &out) {
    if (!binding.view) {
        if (binding.resource)
            return false;
        out = {};
        return true;
    }
    NativeResourceDescriptor descriptor;
    if (!binding.resource || !resources.descriptor(binding.resource, descriptor) ||
        descriptor.kind == NativeResourceKind::vertex_buffer ||
        descriptor.kind == NativeResourceKind::index_buffer ||
        descriptor.kind == NativeResourceKind::cube ||
        descriptor.kind == NativeResourceKind::volume || binding.face || binding.level ||
        binding.volume || !descriptor.width || !descriptor.height ||
        !(descriptor.usage & native_usage_depth_stencil) || descriptor.multisample_type != 0)
        return false;
    out = {binding.view,
           binding.resource,
           descriptor.format,
           descriptor.width,
           descriptor.height,
           0,
           descriptor.kind == NativeResourceKind::texture_2d};
    return true;
}

inline bool native_implicit_depth_target_view(const CpuShadowResources &resources,
                                              RtUInt renderbuffer, D3d9DepthView &out) {
    constexpr auto id = native_implicit_depth_descriptor_id;
    D3d9DepthView view;
    if (!renderbuffer ||
        !native_depth_target_view(resources, {id, id, 0, 0, false}, view) || view.texture_backed)
        return false;
    view.external_renderbuffer = renderbuffer;
    out = view;
    return true;
}

} // namespace d3d9_gl
