#pragma once

#include "d3d_bridge_native.h"

#include "../graphics/d3d9-gl/guest_texture_shadow.h"
#include "../graphics/d3d9-gl/native_device.h"
#include "../graphics/d3d9-gl/shared_bytes.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace recomp::d3d {

inline Status ok_status() {
    return {StatusCode::Ok, {}, StateBlockError::None};
}

inline Status err_status(StatusCode code, const char *msg,
                         StateBlockError sbe = StateBlockError::None) {
    return {code, rust::String(msg ? msg : ""), sbe};
}

inline Status err_status(StatusCode code, const std::string &msg,
                         StateBlockError sbe = StateBlockError::None) {
    return {code, rust::String(msg), sbe};
}

struct D3d9Resource {
    uint32_t resource_type = 0;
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
        bool lock_readonly = false;
        bool lock_full = true;
        uint32_t lock_offset = 0;
        uint32_t lock_size = 0;
        d3d9_gl::NativeTextureBox lock_box{};
        d3d9_gl::SharedBytes bytes;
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

struct D3d9Device {
    d3d9_gl::NativeD3d9Device native;
    mutable const d3d9_gl::NativeD3d9Device *synced_destination = nullptr;
    mutable uint64_t synced_source_revision = 0, synced_destination_revision = 0;
    mutable uint64_t synced_shader_revision = 0, synced_destination_shader_revision = 0;
    mutable std::optional<d3d9_gl::NativeSyncRevisions> synced_categories, synced_own_categories;
    // Shaders the destination holds, as long as neither side's table changes.
    mutable std::array<std::unordered_set<uint32_t>, 2> synced_shaders;
    // What the destination had bound after the last sync.
    mutable std::array<uint32_t, 2> synced_bound_shaders{};
    mutable uint32_t synced_declaration = 0, synced_fvf = 0;
    mutable uint64_t synced_declarations = 0, synced_destination_declarations = 0;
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

    uint32_t next_shader_handle = 1;
    std::unordered_map<uint32_t, std::vector<uint32_t>> vs_code;
    std::unordered_map<uint32_t, std::vector<uint32_t>> ps_code;
    std::unordered_map<uint32_t, uint32_t> fvf_cache;

    uint32_t next_state_block = 1;
    std::unordered_map<uint32_t, d3d9_gl::NativeStateBlock> state_blocks;

    struct Query {
        uint32_t kind = 0;
        bool issued = false;
    };
    uint32_t next_query_handle = 1;
    std::unordered_map<uint32_t, Query> queries;

    std::unordered_map<uint32_t, const D3d9Resource *> registered_resources;
    std::unordered_map<uint32_t, const D3d9Resource *> registered_views;
};

inline D3d9Bindings bindings_from_state_block(const d3d9_gl::NativeStateBlock &block) {
    D3d9Bindings out{};
    for (uint32_t s = 0; s < 16; ++s)
        if (block.textures.test(s))
            out.textures[s] = block.values.textures[s];
    for (uint32_t v = 0; v < out.vertex_textures.size(); ++v) {
        uint32_t slot = 0;
        if (d3d9_gl::native_sampler_slot(d3d9_gl::native_vertex_sampler_stage + v, slot) &&
            block.textures.test(slot))
            out.vertex_textures[v] = block.values.textures[slot];
    }
    for (uint32_t i = 0; i < 16; ++i)
        if (block.streams.test(i))
            out.streams[i] = block.values.streams[i].resource;
    if (block.indices)
        out.indices = block.values.indices;
    if (block.declaration)
        out.declaration = block.values.declaration;
    if (block.vertex_shader)
        out.vertex_shader = block.values.vertex_shader;
    if (block.pixel_shader)
        out.pixel_shader = block.values.pixel_shader;
    return out;
}

inline std::optional<uint32_t> device_resource_pool(const D3d9Device &device, uint32_t id) {
    const D3d9Resource *res = nullptr;
    if (const auto it = device.registered_resources.find(id);
        it != device.registered_resources.end()) {
        res = it->second;
    } else if (const auto vit = device.registered_views.find(id);
               vit != device.registered_views.end()) {
        res = vit->second;
    }
    if (!res)
        return std::nullopt;
    switch (res->resource_type) {
    case 1u:
        return res->surface_desc.pool;
    case 3u:
    case 4u:
    case 5u:
        return res->texture_desc.pool;
    case 6u:
    case 7u:
        return res->buffer_desc.pool;
    default:
        return std::nullopt;
    }
}

struct CtabConstInfo {
    std::vector<uint8_t> name;
    uint32_t register_set = 0;
    uint32_t register_index = 0;
    uint32_t register_count = 0;
    uint32_t class_ = 0;
    uint32_t rows = 0;
    uint32_t columns = 0;
    uint32_t elements = 0;
};

bool ctab_constants(const uint8_t *code, size_t size, std::vector<CtabConstInfo> &out,
                    StatusCode &err_code, std::string &err);

} // namespace recomp::d3d
