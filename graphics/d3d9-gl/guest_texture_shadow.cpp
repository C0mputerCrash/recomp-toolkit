#include "guest_texture_shadow.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <new>

namespace d3d9_gl {
namespace {

using Status = NativeGuestTextureStatus;

constexpr std::uint32_t lock_readonly = 0x00000010;
constexpr std::uint32_t lock_nosyslock = 0x00000800;
constexpr std::uint32_t lock_nooverwrite = 0x00001000;
constexpr std::uint32_t lock_discard = 0x00002000;
constexpr std::uint32_t lock_donotwait = 0x00004000;
constexpr std::uint32_t lock_no_dirty_update = 0x00008000;
constexpr std::uint32_t lock_known = lock_readonly | lock_nosyslock | lock_nooverwrite |
                                     lock_discard | lock_donotwait | lock_no_dirty_update;
constexpr std::uint32_t usage_depth_stencil = 0x00000002;
constexpr std::uint32_t usage_dynamic = 0x00000200;
constexpr std::uint32_t usage_autogen_mipmaps = 0x00000400;
constexpr std::uint32_t pool_default = 0;
constexpr std::uint32_t pool_system_memory = 2;
constexpr std::uint64_t retained_limit = 64ull * 1024ull * 1024ull;

struct FormatInfo {
    bool block = false;
    std::uint32_t unit = 0;
};

bool format_info(std::uint32_t format, FormatInfo &out) {
    switch (format) {
    case 0x31545844: // DXT1
        out = {true, 8};
        return true;
    case 0x33545844: // DXT3
    case 0x35545844: // DXT5
        out = {true, 16};
        return true;
    case 27: // R3G3B2
    case 28: // A8
    case 50: // L8
        out = {false, 1};
        return true;
    case 23:  // R5G6B5
    case 24:  // X1R5G5B5
    case 25:  // A1R5G5B5
    case 26:  // A4R4G4B4
    case 30:  // X4R4G4B4
    case 51:  // A8L8
    case 60:  // V8U8
    case 61:  // L6V5U5
    case 81:  // L16
    case 111: // R16F
        out = {false, 2};
        return true;
    case 20: // R8G8B8
        out = {false, 3};
        return true;
    case 21:  // A8R8G8B8
    case 22:  // X8R8G8B8
    case 32:  // A8B8G8R8
    case 33:  // X8B8G8R8
    case 34:  // G16R16
    case 35:  // A2R10G10B10
    case 62:  // X8L8V8U8
    case 63:  // Q8W8V8U8
    case 112: // G16R16F
    case 114: // R32F
        out = {false, 4};
        return true;
    case 36:  // A16B16G16R16
    case 113: // A16B16G16R16F
    case 115: // G32R32F
        out = {false, 8};
        return true;
    case 116: // A32B32G32R32F
        out = {false, 16};
        return true;
    default:
        return false;
    }
}

std::uint32_t mip_dimension(std::uint32_t value, std::uint32_t level) {
    return std::max(1u, level >= 32 ? 0u : (value >> level));
}

struct Layout {
    std::uint32_t width = 0, height = 0, depth = 1;
    std::uint64_t row = 0, slice = 0, total = 0;
    FormatInfo format;
};

bool texture_kind(NativeResourceKind kind) {
    return kind == NativeResourceKind::texture_2d || kind == NativeResourceKind::cube ||
           kind == NativeResourceKind::volume || kind == NativeResourceKind::surface;
}

std::uint32_t face_count(NativeResourceKind kind) {
    return kind == NativeResourceKind::cube ? 6u : 1u;
}

Status make_layout(const NativeResourceDescriptor &descriptor, std::uint32_t face,
                   std::uint32_t level, Layout &out) {
    if (!texture_kind(descriptor.kind))
        return Status::invalid_resource;
    if (face >= face_count(descriptor.kind) || level >= descriptor.levels)
        return Status::invalid_request;
    Layout layout;
    if (!format_info(descriptor.format, layout.format))
        return Status::unsupported_format;
    layout.width = mip_dimension(descriptor.width, level);
    layout.height = mip_dimension(descriptor.height, level);
    layout.depth =
        descriptor.kind == NativeResourceKind::volume ? mip_dimension(descriptor.depth, level) : 1u;
    const auto max_i32 = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max());
    if (!layout.width || !layout.height || !layout.depth || layout.width > max_i32 ||
        layout.height > max_i32 || layout.depth > max_i32)
        return Status::invalid_resource;
    std::uint64_t columns = layout.width, rows = layout.height;
    if (layout.format.block) {
        columns = (columns + 3) / 4;
        rows = (rows + 3) / 4;
    }
    const auto max_u32 = std::uint64_t(std::numeric_limits<std::uint32_t>::max());
    if (!layout.format.unit || columns > max_u32 / layout.format.unit)
        return Status::invalid_resource;
    layout.row = columns * layout.format.unit;
    if (!layout.row || rows > max_u32 / layout.row)
        return Status::invalid_resource;
    layout.slice = layout.row * rows;
    if (!layout.slice || layout.depth > max_u32 / layout.slice)
        return Status::invalid_resource;
    layout.total = layout.slice * layout.depth;
    if (!layout.total || layout.total > max_u32)
        return Status::invalid_resource;
    out = layout;
    return Status::ok;
}

NativeSubresourceDescriptor subresource_of(const Layout &layout, std::uint32_t face,
                                           std::uint32_t level) {
    NativeSubresourceDescriptor sub;
    sub.face = face;
    sub.level = level;
    sub.width = layout.width;
    sub.height = layout.height;
    sub.depth = layout.depth;
    sub.row_pitch = static_cast<std::size_t>(layout.row);
    sub.slice_pitch = static_cast<std::size_t>(layout.slice);
    return sub;
}

NativeTextureBox full_box(const Layout &layout) {
    return {0,
            0,
            static_cast<std::int32_t>(layout.width),
            static_cast<std::int32_t>(layout.height),
            0,
            static_cast<std::int32_t>(layout.depth)};
}

struct Region {
    std::uint32_t offset = 0, size = 0;
    NativeTextureBox box;
};

// Validates a texel region the way the reference LockRect/LockBox does and
// maps it to a byte range of the tightly packed subresource.
Status resolve_region(const Layout &layout, const NativeTextureBox *request, bool volume,
                      std::uint32_t flags, Region &out) {
    Region region;
    region.box = full_box(layout);
    region.size = static_cast<std::uint32_t>(layout.total);
    if (!request) {
        out = region;
        return Status::ok;
    }
    const std::int64_t front = volume ? request->front : 0;
    const std::int64_t back = volume ? request->back : 1;
    if (request->left < 0 || request->top < 0 || request->right <= request->left ||
        request->bottom <= request->top || front < 0 || back <= front)
        return Status::invalid_request;
    const auto left = static_cast<std::uint32_t>(request->left);
    const auto top = static_cast<std::uint32_t>(request->top);
    const auto right = static_cast<std::uint32_t>(request->right);
    const auto bottom = static_cast<std::uint32_t>(request->bottom);
    if (right > layout.width || bottom > layout.height || back > layout.depth)
        return Status::invalid_request;
    if (layout.format.block) {
        if (left % 4 || top % 4 || (right % 4 && right != layout.width) ||
            (bottom % 4 && bottom != layout.height))
            return Status::invalid_request;
    }
    if (flags & lock_discard) {
        out = region;
        return Status::ok;
    }
    std::uint64_t column_bytes, left_bytes, row_units, row_index;
    if (layout.format.block) {
        column_bytes = std::uint64_t((right + 3) / 4 - left / 4) * layout.format.unit;
        left_bytes = std::uint64_t(left / 4) * layout.format.unit;
        row_units = (bottom + 3) / 4 - top / 4;
        row_index = top / 4;
    } else {
        column_bytes = std::uint64_t(right - left) * layout.format.unit;
        left_bytes = std::uint64_t(left) * layout.format.unit;
        row_units = bottom - top;
        row_index = top;
    }
    const auto offset = std::uint64_t(front) * layout.slice + row_index * layout.row + left_bytes;
    const auto size = std::uint64_t(back - front - 1) * layout.slice +
                      (row_units - 1) * layout.row + column_bytes;
    if (offset + size > layout.total)
        return Status::invalid_request;
    region.offset = static_cast<std::uint32_t>(offset);
    region.size = static_cast<std::uint32_t>(size);
    region.box = {request->left,
                  request->top,
                  request->right,
                  request->bottom,
                  static_cast<std::int32_t>(front),
                  static_cast<std::int32_t>(back)};
    out = region;
    return Status::ok;
}

bool callbacks_valid(const NativeGuestMemory &memory) {
    return memory.validate && memory.read && memory.write && memory.allocate && memory.free &&
           memory.generation;
}

bool guest_valid(const NativeGuestMemory &memory, std::uint32_t address, std::uint32_t size) {
    return address != 0 && memory.validate(memory.context, address, size) != 0;
}

bool write_u32s(const NativeGuestMemory &memory, std::uint32_t address, const std::uint32_t *values,
                std::size_t count) {
    std::array<std::uint8_t, 12> bytes{};
    for (std::size_t index = 0; index < count; ++index)
        for (std::size_t byte = 0; byte < 4; ++byte)
            bytes[index * 4 + byte] = static_cast<std::uint8_t>(values[index] >> (byte * 8));
    return memory.write(memory.context, address, bytes.data(), std::uint32_t(count * 4)) != 0;
}

Status flags_valid(const NativeResourceDescriptor &descriptor, std::uint32_t flags) {
    if (flags & ~lock_known)
        return Status::invalid_request;
    if ((flags & lock_donotwait) && descriptor.kind != NativeResourceKind::surface)
        return Status::invalid_request;
    if (flags & lock_nooverwrite)
        return Status::invalid_request;
    if ((flags & lock_readonly) && (flags & lock_discard))
        return Status::invalid_request;
    if ((flags & lock_discard) && !(descriptor.usage & usage_dynamic))
        return Status::invalid_request;
    return Status::ok;
}

bool lockable(const NativeResourceDescriptor &descriptor) {
    if (descriptor.kind == NativeResourceKind::surface)
        return !(descriptor.usage & usage_depth_stencil) && descriptor.multisample_type == 0;
    return descriptor.pool != pool_default || (descriptor.usage & usage_dynamic);
}

Status read_staging(const NativeGuestMemory &memory, std::uint32_t address, std::uint32_t size,
                    std::vector<std::uint8_t> &scratch) {
    if (!guest_valid(memory, address, size))
        return Status::invalid_memory;
    try {
        scratch.resize(size);
    } catch (const std::bad_alloc &) {
        return Status::out_of_memory;
    }
    return memory.read(memory.context, address, scratch.data(), size) ? Status::ok
                                                                      : Status::invalid_memory;
}

void merge_box(NativeTextureBox &into, const NativeTextureBox &box) {
    into.left = std::min(into.left, box.left);
    into.top = std::min(into.top, box.top);
    into.right = std::max(into.right, box.right);
    into.bottom = std::max(into.bottom, box.bottom);
    into.front = std::min(into.front, box.front);
    into.back = std::max(into.back, box.back);
}

} // namespace

void NativeGuestTexture::add_dirty(Level &state, const NativeTextureBox &box) {
    if (state.dirty_valid) {
        merge_box(state.dirty, box);
    } else {
        state.dirty = box;
        state.dirty_valid = true;
    }
}

NativeGuestTextureLock
NativeGuestTexture::lock_rect(CpuShadowResources &resources, std::uint32_t resource_id,
                              NativeGuestTextureBudget &budget, const NativeGuestMemory &memory,
                              std::uint32_t face, std::uint32_t level, const NativeTextureBox *rect,
                              std::uint32_t flags, std::uint32_t guest_output_pointer) {
    return lock(resources, resource_id, budget, memory, face, level, rect, false, flags,
                guest_output_pointer);
}

NativeGuestTextureLock
NativeGuestTexture::lock_box(CpuShadowResources &resources, std::uint32_t resource_id,
                             NativeGuestTextureBudget &budget, const NativeGuestMemory &memory,
                             std::uint32_t level, const NativeTextureBox *box, std::uint32_t flags,
                             std::uint32_t guest_output_pointer) {
    return lock(resources, resource_id, budget, memory, 0, level, box, true, flags,
                guest_output_pointer);
}

NativeGuestTextureLock
NativeGuestTexture::lock(CpuShadowResources &resources, std::uint32_t resource_id,
                         NativeGuestTextureBudget &budget, const NativeGuestMemory &memory,
                         std::uint32_t face, std::uint32_t level, const NativeTextureBox *request,
                         bool volume, std::uint32_t flags, std::uint32_t guest_output_pointer) {
    const std::uint32_t output_bytes = volume ? 12 : 8;
    if (!callbacks_valid(memory) || !guest_valid(memory, guest_output_pointer, output_bytes))
        return {Status::invalid_memory};

    NativeResourceDescriptor descriptor;
    if (!resources.descriptor(resource_id, descriptor) || !texture_kind(descriptor.kind) ||
        (descriptor.kind == NativeResourceKind::volume) != volume)
        return {Status::invalid_resource};
    if (const auto status = flags_valid(descriptor, flags); status != Status::ok)
        return {status};
    if (!lockable(descriptor))
        return {Status::invalid_request};
    Layout layout;
    if (const auto status = make_layout(descriptor, face, level, layout); status != Status::ok)
        return {status};
    Region region;
    if (const auto status = resolve_region(layout, request, volume, flags, region);
        status != Status::ok)
        return {status};

    const auto generation = memory.generation(memory.context);
    if (budget.generation_valid_ && budget.generation_ != generation) {
        budget.generation_ = generation;
        budget.retained_bytes_ = 0;
    } else if (!budget.generation_valid_) {
        budget.generation_ = generation;
        budget.generation_valid_ = true;
    }

    const auto id = key(face, level);
    auto found = levels_.find(id);
    if (found != levels_.end() && found->second.locked)
        return {Status::already_locked};
    Level *state = found == levels_.end() ? nullptr : &found->second;
    if (state && state->staging_address && state->memory_generation != generation)
        release_level(*state, budget, memory);
    if (state && state->staging_address && state->staging_size != layout.total)
        return {Status::invalid_resource};
    if (!state) {
        try {
            state = &levels_[id];
        } catch (const std::bad_alloc &) {
            return {Status::out_of_memory};
        }
    }

    const auto total = static_cast<std::uint32_t>(layout.total);
    bool fresh = false;
    if (!state->staging_address) {
        const auto remaining =
            budget.retained_bytes_ <= retained_limit ? retained_limit - budget.retained_bytes_ : 0;
        const auto address = memory.allocate(memory.context, total, 16);
        if (!address)
            return {Status::out_of_memory};
        state->staging_address = address;
        state->staging_size = total;
        state->memory_generation = generation;
        state->retain = total <= remaining;
        if (state->retain)
            budget.retained_bytes_ += total;
        state->synchronized = false;
        fresh = true;
    }
    const auto fail = [&](Status status) -> NativeGuestTextureLock {
        if (fresh)
            release_level(*state, budget, memory);
        return {status};
    };

    const auto snapshot = resources.texture_snapshot(resource_id, face, level);
    const std::uint64_t stamp = snapshot ? snapshot.generation : 0;
    if (snapshot && (!snapshot.bytes || snapshot.bytes->size() != total))
        return fail(Status::invalid_resource);
    if (!(state->retain && state->synchronized && state->shadow_stamp == stamp)) {
        if (snapshot) {
            if (!memory.write(memory.context, state->staging_address, snapshot.bytes->data(),
                              total))
                return fail(Status::invalid_memory);
        } else {
            try {
                scratch_.assign(total, 0);
            } catch (const std::bad_alloc &) {
                return fail(Status::out_of_memory);
            }
            if (!memory.write(memory.context, state->staging_address, scratch_.data(), total))
                return fail(Status::invalid_memory);
        }
        state->shadow_stamp = stamp;
    }

    if (region.offset > std::numeric_limits<std::uint32_t>::max() - state->staging_address)
        return fail(Status::invalid_request);
    const auto pointer = state->staging_address + region.offset;
    const auto row = static_cast<std::uint32_t>(layout.row);
    const auto slice = static_cast<std::uint32_t>(layout.slice);
    const std::uint32_t rect_out[2] = {row, pointer};
    const std::uint32_t box_out[3] = {row, slice, pointer};
    if (!(volume ? write_u32s(memory, guest_output_pointer, box_out, 3)
                 : write_u32s(memory, guest_output_pointer, rect_out, 2)))
        return fail(Status::invalid_memory);

    state->locked = true;
    state->writable = !(flags & lock_readonly);
    state->offset = region.offset;
    state->size = region.size;
    state->lock_box = region.box;
    if (state->writable && !(flags & lock_no_dirty_update))
        add_dirty(*state, region.box);
    return {Status::ok, pointer, row, volume ? slice : 0};
}

NativeGuestTextureStatus NativeGuestTexture::commit(CpuShadowResources &resources,
                                                    std::uint32_t resource_id, std::uint32_t face,
                                                    std::uint32_t level, Level &state,
                                                    const NativeGuestMemory &memory) {
    if (!state.locked || !state.writable)
        return Status::ok;
    if (memory.generation(memory.context) != state.memory_generation)
        return Status::stale_generation;
    NativeResourceDescriptor descriptor;
    Layout layout;
    if (!resources.descriptor(resource_id, descriptor))
        return Status::invalid_resource;
    if (const auto status = make_layout(descriptor, face, level, layout); status != Status::ok)
        return status;
    if (state.offset > layout.total || state.size > layout.total - state.offset ||
        state.offset > std::numeric_limits<std::uint32_t>::max() - state.staging_address)
        return Status::invalid_resource;
    if (const auto status =
            read_staging(memory, state.staging_address + state.offset, state.size, scratch_);
        status != Status::ok)
        return status;

    const auto snapshot = resources.texture_snapshot(resource_id, face, level);
    if (snapshot && (!snapshot.bytes || snapshot.bytes->size() != layout.total))
        return Status::invalid_resource;

    const bool whole = state.offset == 0 && state.size == layout.total;
    if (whole) {
        if (snapshot && std::memcmp(snapshot.bytes->data(), scratch_.data(), state.size) == 0) {
            state.shadow_stamp = snapshot.generation;
            return Status::ok;
        }
        if (!resources.write_subresource(resource_id, subresource_of(layout, face, level),
                                         scratch_.data(), scratch_.size()))
            return Status::invalid_resource;
        ++state.generation;
        const auto written = resources.texture_snapshot(resource_id, face, level);
        state.shadow_stamp = written ? written.generation : 0;
        return Status::ok;
    }

    std::uint64_t row_bytes = 0, row_units = 0, left_bytes = 0, row_index = 0;
    const auto left = static_cast<std::uint64_t>(state.lock_box.left);
    const auto top = static_cast<std::uint64_t>(state.lock_box.top);
    const auto right = static_cast<std::uint64_t>(state.lock_box.right);
    const auto bottom = static_cast<std::uint64_t>(state.lock_box.bottom);
    const auto front = static_cast<std::uint64_t>(state.lock_box.front);
    const auto back = static_cast<std::uint64_t>(state.lock_box.back);
    if (layout.format.block) {
        row_bytes = ((right + 3) / 4 - left / 4) * layout.format.unit;
        left_bytes = (left / 4) * layout.format.unit;
        row_units = (bottom + 3) / 4 - top / 4;
        row_index = top / 4;
    } else {
        row_bytes = (right - left) * layout.format.unit;
        left_bytes = left * layout.format.unit;
        row_units = bottom - top;
        row_index = top;
    }
    if (snapshot) {
        bool changed = false;
        for (std::uint64_t z = front; z < back && !changed; ++z) {
            for (std::uint64_t r = 0; r < row_units; ++r) {
                const std::uint64_t dst_off =
                    z * layout.slice + (row_index + r) * layout.row + left_bytes;
                const std::uint64_t src_off = dst_off - state.offset;
                if (std::memcmp(snapshot.bytes->data() + dst_off, scratch_.data() + src_off,
                                static_cast<std::size_t>(row_bytes)) != 0) {
                    changed = true;
                    break;
                }
            }
        }
        if (!changed) {
            state.shadow_stamp = snapshot.generation;
            return Status::ok;
        }
    }
    std::vector<std::uint8_t> merged;
    try {
        if (snapshot)
            merged = *snapshot.bytes;
        else
            merged.assign(static_cast<std::size_t>(layout.total), 0);
    } catch (const std::bad_alloc &) {
        return Status::out_of_memory;
    }
    for (std::uint64_t z = front; z < back; ++z) {
        for (std::uint64_t r = 0; r < row_units; ++r) {
            const std::uint64_t dst_off =
                z * layout.slice + (row_index + r) * layout.row + left_bytes;
            const std::uint64_t src_off = dst_off - state.offset;
            std::memcpy(merged.data() + dst_off, scratch_.data() + src_off,
                        static_cast<std::size_t>(row_bytes));
        }
    }
    if (!resources.write_subresource(resource_id, subresource_of(layout, face, level),
                                     merged.data(), merged.size()))
        return Status::invalid_resource;
    ++state.generation;
    const auto written = resources.texture_snapshot(resource_id, face, level);
    state.shadow_stamp = written ? written.generation : 0;
    return Status::ok;
}

NativeGuestTextureStatus NativeGuestTexture::sync(CpuShadowResources &resources,
                                                  std::uint32_t resource_id,
                                                  const NativeGuestMemory &memory) {
    if (!sync_pending())
        return Status::ok;
    if (!callbacks_valid(memory))
        return Status::invalid_memory;
    for (auto &[id, state] : levels_) {
        if (!state.locked || !state.writable)
            continue;
        const auto result = commit(resources, resource_id, static_cast<std::uint32_t>(id >> 32),
                                   static_cast<std::uint32_t>(id), state, memory);
        if (result != Status::ok)
            return result;
    }
    return Status::ok;
}

NativeGuestTextureStatus NativeGuestTexture::unlock(CpuShadowResources &resources,
                                                    std::uint32_t resource_id,
                                                    NativeGuestTextureBudget &budget,
                                                    const NativeGuestMemory &memory,
                                                    std::uint32_t face, std::uint32_t level) {
    const auto found = levels_.find(key(face, level));
    if (found == levels_.end() || !found->second.locked)
        return Status::not_locked;
    if (!callbacks_valid(memory))
        return Status::invalid_memory;
    auto &state = found->second;
    if (memory.generation(memory.context) != state.memory_generation)
        return Status::stale_generation;
    const bool wrote = state.writable;
    const bool whole = state.offset == 0 && state.size == state.staging_size;
    Status result = commit(resources, resource_id, face, level, state, memory);
    state.locked = false;
    state.writable = false;
    // A partial writable lock leaves bytes outside the region unverified, so
    // the next lock must refill the whole staging block.
    state.synchronized = result == Status::ok && (!wrote || whole);
    if (!state.retain || result != Status::ok) {
        const auto cleanup = release_level(state, budget, memory);
        if (result == Status::ok)
            result = cleanup;
    }
    if (!any_locked())
        std::vector<std::uint8_t>().swap(scratch_);
    return result;
}

NativeGuestTextureStatus NativeGuestTexture::release_level(Level &state,
                                                           NativeGuestTextureBudget &budget,
                                                           const NativeGuestMemory &memory) {
    Status result = Status::ok;
    if (state.staging_address && callbacks_valid(memory) &&
        memory.generation(memory.context) == state.memory_generation) {
        if (state.retain) {
            if (budget.generation_valid_ && budget.generation_ == state.memory_generation &&
                budget.retained_bytes_ >= state.staging_size)
                budget.retained_bytes_ -= state.staging_size;
            else
                result = Status::invalid_request;
        }
        if (!memory.free(memory.context, state.staging_address, state.memory_generation))
            result = Status::invalid_memory;
    }
    state.staging_address = 0;
    state.staging_size = 0;
    state.memory_generation = 0;
    state.retain = false;
    state.synchronized = false;
    state.locked = false;
    state.writable = false;
    state.offset = 0;
    state.size = 0;
    state.shadow_stamp = 0;
    return result;
}

NativeGuestTextureStatus NativeGuestTexture::release(NativeGuestTextureBudget &budget,
                                                     const NativeGuestMemory &memory) {
    bool staged = false;
    for (const auto &entry : levels_)
        staged = staged || entry.second.staging_address != 0;
    if (staged && !callbacks_valid(memory))
        return Status::invalid_memory;
    Status result = Status::ok;
    for (auto &entry : levels_) {
        const auto status = release_level(entry.second, budget, memory);
        if (result == Status::ok)
            result = status;
    }
    levels_.clear();
    std::vector<std::uint8_t>().swap(scratch_);
    return result;
}

NativeGuestTextureStatus NativeGuestTexture::add_dirty_rect(const CpuShadowResources &resources,
                                                            std::uint32_t resource_id,
                                                            std::uint32_t face,
                                                            const NativeTextureBox *rect) {
    NativeResourceDescriptor descriptor;
    Layout layout;
    if (!resources.descriptor(resource_id, descriptor) ||
        descriptor.kind == NativeResourceKind::volume)
        return Status::invalid_resource;
    if (const auto status = make_layout(descriptor, face, 0, layout); status != Status::ok)
        return status;
    NativeTextureBox box = full_box(layout);
    if (rect) {
        if (rect->left < 0 || rect->top < 0 || rect->right <= rect->left ||
            rect->bottom <= rect->top || std::uint32_t(rect->right) > layout.width ||
            std::uint32_t(rect->bottom) > layout.height)
            return Status::invalid_request;
        box = {rect->left, rect->top, rect->right, rect->bottom, 0, 1};
    }
    try {
        add_dirty(levels_[key(face, 0)], box);
    } catch (const std::bad_alloc &) {
        return Status::out_of_memory;
    }
    return Status::ok;
}

NativeGuestTextureStatus NativeGuestTexture::add_dirty_box(const CpuShadowResources &resources,
                                                           std::uint32_t resource_id,
                                                           const NativeTextureBox *box) {
    NativeResourceDescriptor descriptor;
    Layout layout;
    if (!resources.descriptor(resource_id, descriptor) ||
        descriptor.kind != NativeResourceKind::volume)
        return Status::invalid_resource;
    if (const auto status = make_layout(descriptor, 0, 0, layout); status != Status::ok)
        return status;
    NativeTextureBox value = full_box(layout);
    if (box) {
        if (box->left < 0 || box->top < 0 || box->front < 0 || box->right <= box->left ||
            box->bottom <= box->top || box->back <= box->front ||
            std::uint32_t(box->right) > layout.width ||
            std::uint32_t(box->bottom) > layout.height || std::uint32_t(box->back) > layout.depth)
            return Status::invalid_request;
        value = *box;
    }
    try {
        add_dirty(levels_[key(0, 0)], value);
    } catch (const std::bad_alloc &) {
        return Status::out_of_memory;
    }
    return Status::ok;
}

bool NativeGuestTexture::dirty_box(std::uint32_t face, std::uint32_t level,
                                   NativeTextureBox &out) const {
    const auto found = levels_.find(key(face, level));
    if (found == levels_.end() || !found->second.dirty_valid)
        return false;
    out = found->second.dirty;
    return true;
}

void NativeGuestTexture::clear_dirty(std::uint32_t face, std::uint32_t level) {
    const auto found = levels_.find(key(face, level));
    if (found != levels_.end())
        found->second.dirty_valid = false;
}

void NativeGuestTexture::note_external_write(std::uint32_t face, std::uint32_t level,
                                             const NativeTextureBox &box) {
    try {
        auto &state = levels_[key(face, level)];
        ++state.generation;
        add_dirty(state, box);
    } catch (const std::bad_alloc &) {
    }
}

std::uint64_t NativeGuestTexture::generation(std::uint32_t face, std::uint32_t level) const {
    const auto found = levels_.find(key(face, level));
    return found == levels_.end() ? 0 : found->second.generation;
}

bool NativeGuestTexture::locked(std::uint32_t face, std::uint32_t level) const {
    const auto found = levels_.find(key(face, level));
    return found != levels_.end() && found->second.locked;
}

bool NativeGuestTexture::any_locked() const {
    for (const auto &entry : levels_)
        if (entry.second.locked)
            return true;
    return false;
}

bool NativeGuestTexture::sync_pending() const {
    for (const auto &entry : levels_)
        if (entry.second.locked && entry.second.writable)
            return true;
    return false;
}

std::uint32_t NativeGuestTexture::staging_address(std::uint32_t face, std::uint32_t level) const {
    const auto found = levels_.find(key(face, level));
    return found == levels_.end() ? 0 : found->second.staging_address;
}

namespace {

bool block_aligned(const Layout &layout, std::uint32_t left, std::uint32_t top, std::uint32_t right,
                   std::uint32_t bottom) {
    if (!layout.format.block)
        return true;
    return left % 4 == 0 && top % 4 == 0 && (right % 4 == 0 || right == layout.width) &&
           (bottom % 4 == 0 || bottom == layout.height);
}

// Source bytes for a subresource: the shadow copy, or zeros before the first
// write. `zeros` owns the temporary when no shadow exists.
Status source_bytes(const CpuShadowResources &resources, std::uint32_t id, std::uint32_t face,
                    std::uint32_t level, const Layout &layout, std::vector<std::uint8_t> &zeros,
                    const std::vector<std::uint8_t> *&out) {
    const auto snapshot = resources.texture_snapshot(id, face, level);
    if (snapshot) {
        if (!snapshot.bytes || snapshot.bytes->size() != layout.total)
            return Status::invalid_resource;
        out = snapshot.bytes.get();
        return Status::ok;
    }
    try {
        zeros.assign(static_cast<std::size_t>(layout.total), 0);
    } catch (const std::bad_alloc &) {
        return Status::out_of_memory;
    }
    out = &zeros;
    return Status::ok;
}

Status transfer_descriptor_valid(const NativeResourceDescriptor &source,
                                 const NativeResourceDescriptor &destination) {
    if (source.pool != pool_system_memory || destination.pool != pool_default ||
        source.format != destination.format || (source.usage & usage_depth_stencil) ||
        (destination.usage & usage_depth_stencil) || source.multisample_type != 0 ||
        destination.multisample_type != 0)
        return Status::invalid_request;
    return Status::ok;
}

} // namespace

NativeGuestTextureStatus
native_update_surface(CpuShadowResources &resources, std::uint32_t source_id,
                      const NativeGuestTexture *source_locks, std::uint32_t source_face,
                      std::uint32_t source_level, const NativeTextureBox *source_rect,
                      std::uint32_t destination_id, NativeGuestTexture *destination_locks,
                      std::uint32_t destination_face, std::uint32_t destination_level,
                      std::int32_t destination_x, std::int32_t destination_y) {
    NativeResourceDescriptor source, destination;
    if (!resources.descriptor(source_id, source) ||
        !resources.descriptor(destination_id, destination) || !texture_kind(source.kind) ||
        !texture_kind(destination.kind) || source.kind == NativeResourceKind::volume ||
        destination.kind == NativeResourceKind::volume)
        return Status::invalid_resource;
    if (const auto status = transfer_descriptor_valid(source, destination); status != Status::ok)
        return status;
    if ((source_locks && source_locks->locked(source_face, source_level)) ||
        (destination_locks && destination_locks->locked(destination_face, destination_level)))
        return Status::already_locked;
    Layout from, to;
    if (const auto status = make_layout(source, source_face, source_level, from);
        status != Status::ok)
        return status;
    if (const auto status = make_layout(destination, destination_face, destination_level, to);
        status != Status::ok)
        return status;

    std::int64_t left = 0, top = 0, right = from.width, bottom = from.height;
    if (source_rect) {
        left = source_rect->left;
        top = source_rect->top;
        right = source_rect->right;
        bottom = source_rect->bottom;
    }
    if (left < 0 || top < 0 || right <= left || bottom <= top || right > from.width ||
        bottom > from.height || destination_x < 0 || destination_y < 0)
        return Status::invalid_request;
    const auto width = static_cast<std::uint32_t>(right - left);
    const auto height = static_cast<std::uint32_t>(bottom - top);
    const auto dx = static_cast<std::uint32_t>(destination_x);
    const auto dy = static_cast<std::uint32_t>(destination_y);
    if (std::uint64_t(dx) + width > to.width || std::uint64_t(dy) + height > to.height)
        return Status::invalid_request;
    if (!block_aligned(from, std::uint32_t(left), std::uint32_t(top), std::uint32_t(right),
                       std::uint32_t(bottom)) ||
        !block_aligned(to, dx, dy, dx + width, dy + height))
        return Status::invalid_request;

    std::vector<std::uint8_t> zeros, merged;
    const std::vector<std::uint8_t> *input = nullptr;
    if (const auto status =
            source_bytes(resources, source_id, source_face, source_level, from, zeros, input);
        status != Status::ok)
        return status;
    const auto current =
        resources.texture_snapshot(destination_id, destination_face, destination_level);
    if (current && (!current.bytes || current.bytes->size() != to.total))
        return Status::invalid_resource;
    try {
        if (current)
            merged = *current.bytes;
        else
            merged.assign(static_cast<std::size_t>(to.total), 0);
    } catch (const std::bad_alloc &) {
        return Status::out_of_memory;
    }
    const auto unit = from.format.unit;
    std::uint64_t rows, row_bytes, source_start, destination_start;
    if (from.format.block) {
        rows = (std::uint64_t(bottom) + 3) / 4 - std::uint64_t(top) / 4;
        row_bytes = ((std::uint64_t(right) + 3) / 4 - std::uint64_t(left) / 4) * unit;
        source_start = std::uint64_t(top / 4) * from.row + std::uint64_t(left / 4) * unit;
        destination_start = std::uint64_t(dy / 4) * to.row + std::uint64_t(dx / 4) * unit;
    } else {
        rows = height;
        row_bytes = std::uint64_t(width) * unit;
        source_start = std::uint64_t(top) * from.row + std::uint64_t(left) * unit;
        destination_start = std::uint64_t(dy) * to.row + std::uint64_t(dx) * unit;
    }
    const auto last_source = source_start + (rows - 1) * from.row + row_bytes;
    const auto last_destination = destination_start + (rows - 1) * to.row + row_bytes;
    if (last_source > from.total || last_destination > to.total)
        return Status::invalid_request;
    for (std::uint64_t row = 0; row < rows; ++row)
        std::memcpy(merged.data() + destination_start + row * to.row,
                    input->data() + source_start + row * from.row,
                    static_cast<std::size_t>(row_bytes));
    if (!resources.write_subresource(destination_id,
                                     subresource_of(to, destination_face, destination_level),
                                     merged.data(), merged.size()))
        return Status::invalid_resource;
    if (destination_locks)
        destination_locks->note_external_write(destination_face, destination_level,
                                               {destination_x, destination_y,
                                                std::int32_t(dx + width), std::int32_t(dy + height),
                                                0, 1});
    return Status::ok;
}

NativeGuestTextureStatus native_update_texture(CpuShadowResources &resources,
                                               std::uint32_t source_id,
                                               const NativeGuestTexture *source_locks,
                                               std::uint32_t destination_id,
                                               NativeGuestTexture *destination_locks) {
    NativeResourceDescriptor source, destination;
    if (!resources.descriptor(source_id, source) ||
        !resources.descriptor(destination_id, destination) ||
        source.kind == NativeResourceKind::surface ||
        destination.kind == NativeResourceKind::surface || !texture_kind(source.kind) ||
        !texture_kind(destination.kind))
        return Status::invalid_resource;
    if (source.kind != destination.kind)
        return Status::invalid_request;
    if (const auto status = transfer_descriptor_valid(source, destination); status != Status::ok)
        return status;
    const bool source_autogen = (source.usage & usage_autogen_mipmaps) != 0;
    const bool destination_autogen = (destination.usage & usage_autogen_mipmaps) != 0;
    if (destination.levels > source.levels || (source_autogen && !destination_autogen))
        return Status::invalid_request;

    Layout target;
    if (const auto status = make_layout(destination, 0, 0, target); status != Status::ok)
        return status;
    std::uint32_t level_offset = 0;
    bool matched = false;
    for (std::uint32_t level = 0; level < source.levels && !matched; ++level) {
        Layout candidate;
        if (make_layout(source, 0, level, candidate) == Status::ok &&
            candidate.width == target.width && candidate.height == target.height &&
            candidate.depth == target.depth) {
            level_offset = level;
            matched = true;
        }
    }
    const std::uint32_t copied = destination_autogen ? 1u : destination.levels;
    if (!matched || level_offset + copied > source.levels)
        return Status::invalid_request;
    const std::uint32_t faces = face_count(source.kind);

    for (std::uint32_t face = 0; face < faces; ++face) {
        for (std::uint32_t level = 0; level < copied; ++level) {
            Layout from, to;
            if (const auto status = make_layout(source, face, level + level_offset, from);
                status != Status::ok)
                return status;
            if (const auto status = make_layout(destination, face, level, to); status != Status::ok)
                return status;
            if (from.width != to.width || from.height != to.height || from.depth != to.depth ||
                from.total != to.total)
                return Status::invalid_request;
            if ((source_locks && source_locks->locked(face, level + level_offset)) ||
                (destination_locks && destination_locks->locked(face, level)))
                return Status::already_locked;
            const auto current = resources.texture_snapshot(destination_id, face, level);
            if (current && (!current.bytes || current.bytes->size() != to.total))
                return Status::invalid_resource;
        }
    }

    for (std::uint32_t face = 0; face < faces; ++face) {
        for (std::uint32_t level = 0; level < copied; ++level) {
            Layout from, to;
            make_layout(source, face, level + level_offset, from);
            make_layout(destination, face, level, to);
            std::vector<std::uint8_t> zeros;
            const std::vector<std::uint8_t> *input = nullptr;
            if (const auto status = source_bytes(resources, source_id, face, level + level_offset,
                                                 from, zeros, input);
                status != Status::ok)
                return status;
            if (!resources.write_subresource(destination_id, subresource_of(to, face, level),
                                             input->data(), input->size()))
                return Status::invalid_resource;
            if (destination_locks)
                destination_locks->note_external_write(face, level, full_box(to));
        }
    }
    return Status::ok;
}

} // namespace d3d9_gl
