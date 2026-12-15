#include "native_device.h"

#include "shader_ir.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

namespace d3d9_gl {
namespace {

bool is_buffer(NativeResourceKind kind) {
    return kind == NativeResourceKind::vertex_buffer || kind == NativeResourceKind::index_buffer;
}

std::uint32_t mip_dimension(std::uint32_t value, std::uint32_t level) {
    return std::max(1u, level >= 32 ? 0u : (value >> level));
}

std::uint64_t subresource_key(std::uint32_t face, std::uint32_t level, std::uint32_t levels) {
    return std::uint64_t(face) * levels + level;
}

bool texture_shape_valid(const NativeResourceDescriptor &descriptor,
                         const NativeSubresourceDescriptor &subresource) {
    if (subresource.level >= descriptor.levels || !subresource.width || !subresource.height ||
        !subresource.depth || !subresource.row_pitch || !subresource.slice_pitch)
        return false;
    const std::uint32_t faces = descriptor.kind == NativeResourceKind::cube ? 6u : 1u;
    if (subresource.face >= faces)
        return false;
    const bool volume = descriptor.kind == NativeResourceKind::volume;
    const std::uint32_t depth = volume ? mip_dimension(descriptor.depth, subresource.level) : 1u;
    if (subresource.row_pitch > std::numeric_limits<std::size_t>::max() / subresource.height)
        return false;
    const std::size_t minimum_slice_pitch = subresource.row_pitch * subresource.height;
    return subresource.width == mip_dimension(descriptor.width, subresource.level) &&
           subresource.height == mip_dimension(descriptor.height, subresource.level) &&
           subresource.depth == depth && subresource.slice_pitch >= minimum_slice_pitch &&
           subresource.slice_pitch <= std::numeric_limits<std::size_t>::max() / depth;
}

} // namespace

bool CpuShadowResources::create(std::uint32_t id, const NativeResourceDescriptor &descriptor) {
    if (!id || resources_.find(id) != resources_.end())
        return false;
    const bool known_kind = descriptor.kind == NativeResourceKind::vertex_buffer ||
                            descriptor.kind == NativeResourceKind::index_buffer ||
                            descriptor.kind == NativeResourceKind::texture_2d ||
                            descriptor.kind == NativeResourceKind::cube ||
                            descriptor.kind == NativeResourceKind::volume ||
                            descriptor.kind == NativeResourceKind::surface;
    if (!known_kind)
        return false;
    if (is_buffer(descriptor.kind)) {
        if (!descriptor.byte_size || descriptor.width || descriptor.height ||
            descriptor.depth != 1 || descriptor.levels != 1)
            return false;
    } else if (!descriptor.width || !descriptor.height || !descriptor.depth || !descriptor.levels ||
               (descriptor.kind == NativeResourceKind::cube &&
                (descriptor.width != descriptor.height || descriptor.depth != 1)) ||
               (descriptor.kind == NativeResourceKind::texture_2d && descriptor.depth != 1) ||
               (descriptor.kind == NativeResourceKind::surface &&
                (descriptor.depth != 1 || descriptor.levels != 1)) ||
               descriptor.byte_size != 0) {
        return false;
    }
    try {
        Resource resource;
        resource.descriptor = descriptor;
        if (is_buffer(descriptor.kind))
            resource.bytes =
                std::make_shared<const std::vector<std::uint8_t>>(descriptor.byte_size);
        resources_.emplace(id, std::move(resource));
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool CpuShadowResources::erase(std::uint32_t id) {
    return resources_.erase(id) != 0;
}

bool CpuShadowResources::contains(std::uint32_t id) const {
    return resources_.find(id) != resources_.end();
}

bool CpuShadowResources::descriptor(std::uint32_t id, NativeResourceDescriptor &out) const {
    const auto it = resources_.find(id);
    if (it == resources_.end())
        return false;
    out = it->second.descriptor;
    return true;
}

bool CpuShadowResources::update_buffer(std::uint32_t id, std::size_t offset,
                                       const std::uint8_t *bytes, std::size_t size) {
    auto it = resources_.find(id);
    if (it == resources_.end() || !is_buffer(it->second.descriptor.kind) ||
        offset > it->second.descriptor.byte_size ||
        size > it->second.descriptor.byte_size - offset || (size && !bytes))
        return false;
    if (!size)
        return true;
    try {
        auto updated = std::make_shared<std::vector<std::uint8_t>>(*it->second.bytes);
        std::memcpy(updated->data() + offset, bytes, size);
        it->second.bytes = std::move(updated);
        ++it->second.generation;
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool CpuShadowResources::write_subresource(std::uint32_t id,
                                           const NativeSubresourceDescriptor &subresource,
                                           const std::uint8_t *bytes, std::size_t size) {
    auto it = resources_.find(id);
    if (it == resources_.end() || is_buffer(it->second.descriptor.kind) ||
        !texture_shape_valid(it->second.descriptor, subresource) || !bytes)
        return false;
    const std::size_t expected = subresource.slice_pitch * subresource.depth;
    if (size != expected)
        return false;
    try {
        auto snapshot = std::make_shared<const std::vector<std::uint8_t>>(bytes, bytes + size);
        it->second.subresources[subresource_key(subresource.face, subresource.level,
                                                it->second.descriptor.levels)] = {
            subresource, std::move(snapshot)};
        ++it->second.generation;
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

NativeResourceSnapshot CpuShadowResources::buffer_snapshot(std::uint32_t id) const {
    const auto it = resources_.find(id);
    if (it == resources_.end() || !is_buffer(it->second.descriptor.kind) || !it->second.bytes)
        return {};
    NativeResourceSnapshot snapshot;
    snapshot.resource = it->second.descriptor;
    snapshot.subresource.width = std::uint32_t(std::min<std::size_t>(
        it->second.descriptor.byte_size, std::numeric_limits<std::uint32_t>::max()));
    snapshot.subresource.row_pitch = it->second.descriptor.byte_size;
    snapshot.subresource.slice_pitch = it->second.descriptor.byte_size;
    snapshot.generation = it->second.generation;
    snapshot.bytes = it->second.bytes;
    return snapshot;
}

NativeResourceSnapshot CpuShadowResources::texture_snapshot(std::uint32_t id, std::uint32_t face,
                                                            std::uint32_t level) const {
    const auto it = resources_.find(id);
    if (it == resources_.end() || is_buffer(it->second.descriptor.kind) ||
        level >= it->second.descriptor.levels)
        return {};
    const auto sub =
        it->second.subresources.find(subresource_key(face, level, it->second.descriptor.levels));
    if (sub == it->second.subresources.end())
        return {};
    NativeResourceSnapshot snapshot;
    snapshot.resource = it->second.descriptor;
    snapshot.subresource = sub->second.descriptor;
    snapshot.generation = it->second.generation;
    snapshot.bytes = sub->second.bytes;
    return snapshot;
}

bool NativeDeviceState::set_render_state(std::uint32_t state, std::uint32_t value) {
    if (state >= state_.render_states.size())
        return false;
    if (!state_.render_state_valid.test(state) || state_.render_states[state] != value) {
        state_.render_states[state] = value;
        state_.render_state_valid.set(state);
        changed();
    }
    return true;
}

bool NativeDeviceState::get_render_state(std::uint32_t state, std::uint32_t &value) const {
    if (state >= state_.render_states.size() || !state_.render_state_valid.test(state))
        return false;
    value = state_.render_states[state];
    return true;
}

bool NativeDeviceState::set_sampler_state(std::uint32_t stage, std::uint32_t state,
                                          std::uint32_t value) {
    if (stage >= state_.sampler_states.size() || state >= state_.sampler_states[stage].size())
        return false;
    if (!state_.sampler_state_valid[stage].test(state) ||
        state_.sampler_states[stage][state] != value) {
        state_.sampler_states[stage][state] = value;
        state_.sampler_state_valid[stage].set(state);
        changed();
    }
    return true;
}

bool NativeDeviceState::get_sampler_state(std::uint32_t stage, std::uint32_t state,
                                          std::uint32_t &value) const {
    if (stage >= state_.sampler_states.size() || state >= state_.sampler_states[stage].size() ||
        !state_.sampler_state_valid[stage].test(state))
        return false;
    value = state_.sampler_states[stage][state];
    return true;
}

bool NativeDeviceState::set_texture_stage_state(std::uint32_t stage, std::uint32_t state,
                                                std::uint32_t value) {
    if (stage >= state_.texture_stage_states.size() ||
        state >= state_.texture_stage_states[stage].size())
        return false;
    if (!state_.texture_stage_state_valid[stage].test(state) ||
        state_.texture_stage_states[stage][state] != value) {
        state_.texture_stage_states[stage][state] = value;
        state_.texture_stage_state_valid[stage].set(state);
        changed();
    }
    return true;
}

bool NativeDeviceState::get_texture_stage_state(std::uint32_t stage, std::uint32_t state,
                                                std::uint32_t &value) const {
    if (stage >= state_.texture_stage_states.size() ||
        state >= state_.texture_stage_states[stage].size() ||
        !state_.texture_stage_state_valid[stage].test(state))
        return false;
    value = state_.texture_stage_states[stage][state];
    return true;
}

bool NativeDeviceState::set_texture(std::uint32_t stage, std::uint32_t resource) {
    if (stage >= state_.textures.size())
        return false;
    if (state_.textures[stage] != resource) {
        state_.textures[stage] = resource;
        changed();
    }
    return true;
}

bool NativeDeviceState::get_texture(std::uint32_t stage, std::uint32_t &resource) const {
    if (stage >= state_.textures.size())
        return false;
    resource = state_.textures[stage];
    return true;
}

bool NativeDeviceState::set_render_target(std::uint32_t slot, const NativeTargetBinding &target) {
    if (slot >= state_.render_targets.size())
        return false;
    const auto &current = state_.render_targets[slot];
    if (current.view != target.view || current.resource != target.resource ||
        current.face != target.face || current.level != target.level ||
        current.volume != target.volume) {
        state_.render_targets[slot] = target;
        changed();
    }
    return true;
}

bool NativeDeviceState::get_render_target(std::uint32_t slot, NativeTargetBinding &target) const {
    if (slot >= state_.render_targets.size())
        return false;
    target = state_.render_targets[slot];
    return true;
}

bool NativeDeviceState::set_depth_stencil(const NativeTargetBinding &target) {
    const auto &current = state_.depth_stencil;
    if (current.view != target.view || current.resource != target.resource ||
        current.face != target.face || current.level != target.level ||
        current.volume != target.volume) {
        state_.depth_stencil = target;
        changed();
    }
    return true;
}

NativeTargetBinding NativeDeviceState::get_depth_stencil() const {
    return state_.depth_stencil;
}

bool NativeDeviceState::set_viewport(const NativeViewport &viewport) {
    if (!viewport.width || !viewport.height || !std::isfinite(viewport.min_z) ||
        !std::isfinite(viewport.max_z) || viewport.min_z > viewport.max_z)
        return false;
    const auto &current = state_.viewport;
    if (current.x != viewport.x || current.y != viewport.y || current.width != viewport.width ||
        current.height != viewport.height || current.min_z != viewport.min_z ||
        current.max_z != viewport.max_z) {
        state_.viewport = viewport;
        changed();
    }
    return true;
}

NativeViewport NativeDeviceState::get_viewport() const {
    return state_.viewport;
}

bool NativeDeviceState::set_scissor(const NativeScissor &scissor) {
    if (scissor.right < scissor.left || scissor.bottom < scissor.top)
        return false;
    const auto &current = state_.scissor;
    if (current.left != scissor.left || current.top != scissor.top ||
        current.right != scissor.right || current.bottom != scissor.bottom) {
        state_.scissor = scissor;
        changed();
    }
    return true;
}

NativeScissor NativeDeviceState::get_scissor() const {
    return state_.scissor;
}

bool NativeDeviceState::set_transform(std::uint32_t state, const float *matrix, std::size_t count) {
    if (!matrix || count != 16)
        return false;
    std::array<float, 16> value{};
    std::copy(matrix, matrix + count, value.begin());
    const auto it = state_.transforms.find(state);
    if (it == state_.transforms.end() || it->second != value) {
        state_.transforms[state] = value;
        changed();
    }
    return true;
}

bool NativeDeviceState::get_transform(std::uint32_t state, std::array<float, 16> &matrix) const {
    const auto it = state_.transforms.find(state);
    if (it == state_.transforms.end())
        return false;
    matrix = it->second;
    return true;
}

bool NativeDeviceState::set_material(const float *values, std::size_t count) {
    if (!values || count != state_.material.size())
        return false;
    std::array<float, 17> material{};
    std::copy(values, values + count, material.begin());
    if (state_.material != material) {
        state_.material = material;
        changed();
    }
    return true;
}

bool NativeDeviceState::set_light(std::uint32_t index, std::uint32_t type, const float *values,
                                  std::size_t count) {
    if (!values || count != 25 || (type != 1 && type != 2 && type != 3) ||
        ((type == 1 || type == 2) &&
         (!(values[20] >= 0.0f) || !(values[21] >= 0.0f) || !(values[22] >= 0.0f))))
        return false;
    NativeLight light;
    light.type = type;
    std::copy(values, values + count, light.values.begin());
    const auto it = state_.lights.find(index);
    const bool differs = it == state_.lights.end() || it->second.type != light.type ||
                         it->second.values != light.values;
    try {
        state_.lights[index] = light;
        state_.light_enabled.try_emplace(index, false);
    } catch (const std::bad_alloc &) {
        return false;
    }
    if (differs)
        changed();
    return true;
}

bool NativeDeviceState::get_light(std::uint32_t index, NativeLight &light) const {
    const auto it = state_.lights.find(index);
    if (it == state_.lights.end())
        return false;
    light = it->second;
    return true;
}

bool NativeDeviceState::set_light_enable(std::uint32_t index, bool enabled) {
    const auto current = state_.light_enabled.find(index);
    const bool previous = current != state_.light_enabled.end() && current->second;
    if (previous == enabled && current != state_.light_enabled.end())
        return true;
    if (enabled && !previous) {
        const auto active = std::count_if(state_.light_enabled.begin(), state_.light_enabled.end(),
                                          [](const auto &entry) { return entry.second; });
        if (active >= 8)
            return false;
    }
    try {
        state_.light_enabled[index] = enabled;
        auto [light, inserted] = state_.lights.try_emplace(index);
        if (inserted) {
            light->second.type = 3;
            light->second.values[0] = 1.0f;
            light->second.values[1] = 1.0f;
            light->second.values[2] = 1.0f;
            light->second.values[17] = 1.0f;
        }
    } catch (const std::bad_alloc &) {
        return false;
    }
    changed();
    return true;
}

bool NativeDeviceState::get_light_enable(std::uint32_t index, bool &enabled) const {
    if (state_.lights.find(index) == state_.lights.end() &&
        state_.light_enabled.find(index) == state_.light_enabled.end())
        return false;
    const auto it = state_.light_enabled.find(index);
    enabled = it != state_.light_enabled.end() && it->second;
    return true;
}

bool NativeDeviceState::set_clip_plane(std::uint32_t index, const float *values,
                                       std::size_t count) {
    if (index >= 6 || !values || count != 4)
        return false;
    std::array<float, 4> plane{};
    std::copy(values, values + count, plane.begin());
    const auto it = state_.clip_planes.find(index);
    if (it == state_.clip_planes.end() || it->second != plane) {
        try {
            state_.clip_planes[index] = plane;
        } catch (const std::bad_alloc &) {
            return false;
        }
        changed();
    }
    return true;
}

bool NativeDeviceState::get_clip_plane(std::uint32_t index, std::array<float, 4> &values) const {
    if (index >= 6)
        return false;
    const auto it = state_.clip_planes.find(index);
    values = it == state_.clip_planes.end() ? std::array<float, 4>{} : it->second;
    return true;
}

bool NativeDeviceState::set_stream_source(std::uint32_t stream,
                                          const NativeStreamBinding &binding) {
    if (stream >= state_.streams.size())
        return false;
    const auto &current = state_.streams[stream];
    if (current.resource != binding.resource || current.offset != binding.offset ||
        current.stride != binding.stride || current.frequency != binding.frequency) {
        state_.streams[stream] = binding;
        changed();
    }
    return true;
}

bool NativeDeviceState::get_stream_source(std::uint32_t stream,
                                          NativeStreamBinding &binding) const {
    if (stream >= state_.streams.size())
        return false;
    binding = state_.streams[stream];
    return true;
}

bool NativeDeviceState::set_indices(std::uint32_t resource) {
    if (state_.indices != resource) {
        state_.indices = resource;
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_indices() const {
    return state_.indices;
}

bool NativeDeviceState::set_declaration(std::uint32_t declaration) {
    if (state_.declaration != declaration) {
        state_.declaration = declaration;
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_declaration() const {
    return state_.declaration;
}

bool NativeDeviceState::create_vertex_declaration(const NativeVertexElement *elements,
                                                  std::size_t count, std::uint32_t &handle) {
    if (!elements || count == 0 || count > 64 || next_declaration_ == 0)
        return false;
    try {
        std::vector<NativeVertexElement> declaration(elements, elements + count);
        const auto id = next_declaration_++;
        declarations_.emplace(id, std::move(declaration));
        handle = id;
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::destroy_vertex_declaration(std::uint32_t handle) {
    if (handle == 0 || declarations_.erase(handle) == 0)
        return false;
    if (state_.declaration == handle) {
        state_.declaration = 0;
        state_.fvf = 0;
        changed();
    }
    return true;
}

bool NativeDeviceState::vertex_declaration(std::uint32_t handle,
                                           std::vector<NativeVertexElement> &elements) const {
    const auto it = declarations_.find(handle);
    if (it == declarations_.end())
        return false;
    elements = it->second;
    return true;
}

bool NativeDeviceState::set_fvf_declaration(std::uint32_t handle, std::uint32_t fvf) {
    if (handle != 0 && declarations_.find(handle) == declarations_.end())
        return false;
    if (state_.declaration != handle || state_.fvf != fvf) {
        state_.declaration = handle;
        state_.fvf = fvf;
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_fvf() const {
    return state_.fvf;
}

bool NativeDeviceState::set_shader(bool pixel, std::uint32_t handle, const std::uint32_t *bytecode,
                                   std::size_t word_count) {
    if (!handle || !bytecode || !word_count)
        return false;
    shader_ir::Program program;
    std::string error;
    if (!shader_ir::decode(bytecode, word_count, pixel, &program, &error))
        return false;
    try {
        auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
        std::vector<std::uint32_t> code(bytecode, bytecode + word_count);
        const auto existing = shaders.find(handle);
        const bool changed_code = existing == shaders.end() || existing->second != code;
        shaders[handle] = std::move(code);
        const std::uint32_t active = pixel ? state_.pixel_shader : state_.vertex_shader;
        if (changed_code && active == handle)
            changed();
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::destroy_shader(bool pixel, std::uint32_t handle) {
    auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
    if (!handle || shaders.erase(handle) == 0)
        return false;
    auto &active = pixel ? state_.pixel_shader : state_.vertex_shader;
    if (active == handle) {
        active = 0;
        changed();
    }
    return true;
}

bool NativeDeviceState::bind_shader(bool pixel, std::uint32_t handle) {
    if (handle) {
        const auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
        if (shaders.find(handle) == shaders.end())
            return false;
    }
    auto &active = pixel ? state_.pixel_shader : state_.vertex_shader;
    if (active != handle) {
        active = handle;
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_shader(bool pixel) const {
    return pixel ? state_.pixel_shader : state_.vertex_shader;
}

bool NativeDeviceState::shader_bytecode(bool pixel, std::vector<std::uint32_t> &out) const {
    const std::uint32_t active = pixel ? state_.pixel_shader : state_.vertex_shader;
    const auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
    const auto it = shaders.find(active);
    if (!active || it == shaders.end()) {
        out.clear();
        return false;
    }
    try {
        out = it->second;
        return true;
    } catch (const std::bad_alloc &) {
        out.clear();
        return false;
    }
}

bool NativeDeviceState::set_float_constants(bool pixel, std::uint32_t start, const float *values,
                                            std::size_t register_count) {
    auto update = [this, start, values, register_count](auto &constants) {
        if ((register_count && !values) || start > constants.size() / 4 ||
            register_count > constants.size() / 4 - start)
            return false;
        if (register_count) {
            std::copy(values, values + register_count * 4, constants.begin() + start * 4);
            changed();
        }
        return true;
    };
    return pixel ? update(state_.pixel_float_constants) : update(state_.vertex_float_constants);
}

bool NativeDeviceState::set_int_constants(bool pixel, std::uint32_t start,
                                          const std::int32_t *values, std::size_t register_count) {
    auto &constants = pixel ? state_.pixel_int_constants : state_.vertex_int_constants;
    if ((register_count && !values) || start > constants.size() / 4 ||
        register_count > constants.size() / 4 - start)
        return false;
    if (register_count) {
        std::copy(values, values + register_count * 4, constants.begin() + start * 4);
        changed();
    }
    return true;
}

bool NativeDeviceState::set_bool_constants(bool pixel, std::uint32_t start,
                                           const std::uint32_t *values, std::size_t count) {
    auto &constants = pixel ? state_.pixel_bool_constants : state_.vertex_bool_constants;
    if ((count && !values) || start > constants.size() || count > constants.size() - start)
        return false;
    if (count) {
        std::copy(values, values + count, constants.begin() + start);
        changed();
    }
    return true;
}

bool NativeDeviceState::get_float_constants(bool pixel, std::uint32_t start, float *values,
                                            std::size_t register_count) const {
    const auto copy = [start, values, register_count](const auto &constants) {
        if ((register_count && !values) || start > constants.size() / 4 ||
            register_count > constants.size() / 4 - start)
            return false;
        if (register_count)
            std::copy_n(constants.begin() + start * 4, register_count * 4, values);
        return true;
    };
    return pixel ? copy(state_.pixel_float_constants) : copy(state_.vertex_float_constants);
}

bool NativeDeviceState::get_int_constants(bool pixel, std::uint32_t start, std::int32_t *values,
                                          std::size_t register_count) const {
    const auto copy = [start, values, register_count](const auto &constants) {
        if ((register_count && !values) || start > constants.size() / 4 ||
            register_count > constants.size() / 4 - start)
            return false;
        if (register_count)
            std::copy_n(constants.begin() + start * 4, register_count * 4, values);
        return true;
    };
    return pixel ? copy(state_.pixel_int_constants) : copy(state_.vertex_int_constants);
}

bool NativeDeviceState::get_bool_constants(bool pixel, std::uint32_t start, std::uint32_t *values,
                                           std::size_t count) const {
    const auto copy = [start, values, count](const auto &constants) {
        if ((count && !values) || start > constants.size() || count > constants.size() - start)
            return false;
        if (count)
            std::copy_n(constants.begin() + start, count, values);
        return true;
    };
    return pixel ? copy(state_.pixel_bool_constants) : copy(state_.vertex_bool_constants);
}

void NativeDeviceState::restore_snapshot(const NativeDeviceSnapshot &snapshot) {
    const std::uint64_t next_revision = state_.revision + 1;
    state_ = snapshot;
    state_.revision = next_revision;
}

bool NativeD3d9Device::create_state_block(std::uint32_t handle) {
    if (!handle || state_blocks_.find(handle) != state_blocks_.end())
        return false;
    try {
        state_blocks_.emplace(handle, state_.snapshot());
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeD3d9Device::capture_state_block(std::uint32_t handle) {
    auto it = state_blocks_.find(handle);
    if (it == state_blocks_.end())
        return false;
    try {
        it->second = state_.snapshot();
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeD3d9Device::apply_state_block(std::uint32_t handle) {
    const auto it = state_blocks_.find(handle);
    if (it == state_blocks_.end())
        return false;
    state_.restore_snapshot(it->second);
    return true;
}

bool NativeD3d9Device::destroy_state_block(std::uint32_t handle) {
    return state_blocks_.erase(handle) != 0;
}

} // namespace d3d9_gl
