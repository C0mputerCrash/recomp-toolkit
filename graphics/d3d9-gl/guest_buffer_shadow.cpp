#include "guest_buffer_shadow.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <new>

namespace d3d9_gl {
namespace {

constexpr std::uint32_t lock_readonly = 0x00000010;
constexpr std::uint32_t lock_nosyslock = 0x00000800;
constexpr std::uint32_t lock_nooverwrite = 0x00001000;
constexpr std::uint32_t lock_discard = 0x00002000;
constexpr std::uint32_t lock_donotwait = 0x00004000;
constexpr std::uint32_t lock_no_dirty_update = 0x00008000;
constexpr std::uint32_t lock_known = lock_readonly | lock_nosyslock | lock_nooverwrite |
                                     lock_discard | lock_donotwait | lock_no_dirty_update;
constexpr std::uint32_t usage_writeonly = 0x00000008;
constexpr std::uint64_t retained_limit = 64ull * 1024ull * 1024ull;

bool callbacks_valid(const NativeGuestMemory &memory) {
    return memory.validate && memory.read && memory.write && memory.allocate && memory.free &&
           memory.generation;
}

bool guest_valid(const NativeGuestMemory &memory, std::uint32_t address, std::uint32_t size) {
    return address != 0 && memory.validate(memory.context, address, size) != 0;
}

bool write_u32(const NativeGuestMemory &memory, std::uint32_t address, std::uint32_t value) {
    const std::array<std::uint8_t, 4> bytes{
        {static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
         static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)}};
    return memory.write(memory.context, address, bytes.data(), bytes.size()) != 0;
}

NativeGuestBufferStatus read_staging(const NativeGuestMemory &memory, std::uint32_t address,
                                     std::uint32_t size, std::vector<std::uint8_t> &scratch) {
    if (!guest_valid(memory, address, size))
        return NativeGuestBufferStatus::invalid_memory;
    try {
        if (scratch.size() < size)
            scratch.reserve(size);
        scratch.resize(size);
    } catch (const std::bad_alloc &) {
        return NativeGuestBufferStatus::out_of_memory;
    }
    return memory.read(memory.context, address, scratch.data(), size)
               ? NativeGuestBufferStatus::ok
               : NativeGuestBufferStatus::invalid_memory;
}

} // namespace

NativeGuestBufferResult
NativeGuestBuffer::lock(CpuShadowResources &resources, std::uint32_t resource_id,
                        NativeGuestBufferBudget &budget, const NativeGuestMemory &memory,
                        std::uint32_t offset, std::uint32_t size, std::uint32_t flags,
                        std::uint32_t guest_output_pointer) {
    if (!callbacks_valid(memory) || !guest_valid(memory, guest_output_pointer, 4))
        return {NativeGuestBufferStatus::invalid_memory};
    if ((flags & ~lock_known) || ((flags & lock_readonly) && (flags & lock_discard)))
        return {NativeGuestBufferStatus::invalid_request};

    NativeResourceDescriptor descriptor;
    if (!resources.descriptor(resource_id, descriptor) ||
        (descriptor.kind != NativeResourceKind::vertex_buffer &&
         descriptor.kind != NativeResourceKind::index_buffer) ||
        descriptor.byte_size == 0 || descriptor.byte_size > UINT32_MAX)
        return {NativeGuestBufferStatus::invalid_resource};
    if ((descriptor.usage & usage_writeonly) && (flags & lock_readonly))
        return {NativeGuestBufferStatus::invalid_request};

    const auto total = static_cast<std::uint32_t>(descriptor.byte_size);
    if (offset > total)
        return {NativeGuestBufferStatus::invalid_request};
    const auto range_size = size == 0 ? total - offset : size;
    if (range_size > total - offset)
        return {NativeGuestBufferStatus::invalid_request};
    const auto generation = memory.generation(memory.context);
    if (budget.generation_valid_ && budget.generation_ != generation) {
        budget.generation_ = generation;
        budget.retained_bytes_ = 0;
    } else if (!budget.generation_valid_) {
        budget.generation_ = generation;
        budget.generation_valid_ = true;
    }
    if (staging_address_ && generation_ != generation) {
        if (lock_count_ != 0)
            return {NativeGuestBufferStatus::stale_generation};
        release_staging(budget, memory);
    }

    bool fresh = false;
    if (!staging_address_) {
        const auto remaining =
            budget.retained_bytes_ <= retained_limit ? retained_limit - budget.retained_bytes_ : 0;
        std::uint32_t address = 0;
        if (!ranged_ || range_size == total)
            address = memory.allocate(memory.context, total, 16);
        base_ = 0;
        size_ = total;
        if (!address && range_size && range_size < total) {
            address = memory.allocate(memory.context, range_size, 16);
            ranged_ = true;
            base_ = offset;
            size_ = range_size;
        }
        if (!address)
            return {NativeGuestBufferStatus::out_of_memory};
        staging_address_ = address;
        generation_ = generation;
        retain_ = size_ == total && total <= remaining;
        if (retain_)
            budget.retained_bytes_ += total;
        fresh = true;
    } else if (offset < base_ || offset - base_ > size_ || range_size > size_ - (offset - base_)) {
        return {NativeGuestBufferStatus::out_of_memory};
    }

    const auto snapshot = resources.buffer_snapshot(resource_id);
    if (!snapshot || !snapshot.bytes || snapshot.bytes->size() != total) {
        if (fresh)
            release_staging(budget, memory);
        return {NativeGuestBufferStatus::invalid_resource};
    }
    const bool starting = !active_;
    // A discarding lock leaves the old contents undefined. Only memory that was never filled needs
    // them, so that a caller sees defined bytes.
    const bool discarded = !fresh && (flags & lock_discard);
    if (starting && !discarded &&
        !(retain_ && synchronized_ && shadow_stamp_ == snapshot.generation)) {
        if (!memory.write(memory.context, staging_address_, snapshot.bytes->data() + base_,
                          size_)) {
            if (fresh)
                release_staging(budget, memory);
            return {NativeGuestBufferStatus::invalid_memory};
        }
        shadow_stamp_ = snapshot.generation;
    }

    if (lock_count_ == UINT32_MAX || offset - base_ > UINT32_MAX - staging_address_) {
        if (fresh)
            release_staging(budget, memory);
        return {NativeGuestBufferStatus::invalid_request};
    }
    if (!(flags & lock_readonly)) {
        try {
            writable_ranges_.reserve(writable_ranges_.size() + 1);
        } catch (const std::bad_alloc &) {
            if (fresh)
                release_staging(budget, memory);
            return {NativeGuestBufferStatus::out_of_memory};
        }
    }
    const auto pointer = staging_address_ + (offset - base_);
    if (!write_u32(memory, guest_output_pointer, pointer)) {
        if (fresh)
            release_staging(budget, memory);
        return {NativeGuestBufferStatus::invalid_memory};
    }

    ++lock_count_;
    if (starting) {
        active_ = true;
        synchronized_ = false;
        writable_ = false;
    }
    if (!(flags & lock_readonly)) {
        std::uint32_t merged_start = offset;
        std::uint32_t merged_end = offset + range_size;
        for (std::size_t index = 0; index < writable_ranges_.size();) {
            const auto range = writable_ranges_[index];
            if (merged_end < range.first || merged_start > range.second) {
                ++index;
                continue;
            }
            merged_start = std::min(merged_start, range.first);
            merged_end = std::max(merged_end, range.second);
            writable_ranges_.erase(writable_ranges_.begin() + index);
        }
        writable_ranges_.emplace_back(merged_start, merged_end);
        writable_ = true;
    }
    return {NativeGuestBufferStatus::ok, pointer};
}

NativeGuestBufferStatus NativeGuestBuffer::copy_staging_to_shadow(CpuShadowResources &resources,
                                                                  std::uint32_t resource_id,
                                                                  const NativeGuestMemory &memory) {
    NativeResourceSnapshot snapshot = resources.buffer_snapshot(resource_id);
    if (!snapshot || !snapshot.bytes || snapshot.bytes->size() < std::size_t(base_) + size_)
        return NativeGuestBufferStatus::invalid_resource;
    if (writable_ranges_.empty())
        return NativeGuestBufferStatus::ok;
    const std::uint32_t limit = base_ + size_;
    std::uint32_t min_start = limit;
    std::uint32_t max_end = 0;
    for (const auto &[start, end] : writable_ranges_) {
        if (start < base_ || start > end || end > limit)
            return NativeGuestBufferStatus::invalid_resource;
        if (start < end) {
            min_start = std::min(min_start, start);
            max_end = std::max(max_end, end);
        }
    }
    if (min_start >= max_end)
        return NativeGuestBufferStatus::ok;
    const std::uint32_t span = max_end - min_start;
    if (min_start - base_ > UINT32_MAX - staging_address_)
        return NativeGuestBufferStatus::invalid_request;
    const auto read = read_staging(memory, staging_address_ + (min_start - base_), span, scratch_);
    if (read != NativeGuestBufferStatus::ok)
        return read;
    if (writable_ranges_.size() == 1) {
        if (std::memcmp(snapshot.bytes->data() + min_start, scratch_.data(), span) == 0) {
            shadow_stamp_ = snapshot.generation;
            return NativeGuestBufferStatus::ok;
        }
        snapshot = {};
        if (!resources.update_buffer(resource_id, min_start, scratch_.data(), span))
            return NativeGuestBufferStatus::invalid_resource;
    } else {
        bool any_changed = false;
        for (const auto &[start, end] : writable_ranges_) {
            if (start < end &&
                std::memcmp(snapshot.bytes->data() + start, scratch_.data() + (start - min_start),
                            end - start) != 0) {
                any_changed = true;
                break;
            }
        }
        if (!any_changed) {
            shadow_stamp_ = snapshot.generation;
            return NativeGuestBufferStatus::ok;
        }
        std::vector<std::uint8_t> merged;
        try {
            merged.assign(snapshot.bytes->data() + min_start, snapshot.bytes->data() + max_end);
        } catch (const std::bad_alloc &) {
            return NativeGuestBufferStatus::out_of_memory;
        }
        for (const auto &[start, end] : writable_ranges_) {
            if (start < end)
                std::memcpy(merged.data() + (start - min_start),
                            scratch_.data() + (start - min_start), end - start);
        }
        snapshot = {};
        if (!resources.update_buffer(resource_id, min_start, merged.data(), merged.size()))
            return NativeGuestBufferStatus::invalid_resource;
    }
    const auto updated = resources.buffer_snapshot(resource_id);
    shadow_stamp_ = updated ? updated.generation : 0;
    return NativeGuestBufferStatus::ok;
}

NativeGuestBufferStatus NativeGuestBuffer::sync(CpuShadowResources &resources,
                                                std::uint32_t resource_id,
                                                const NativeGuestMemory &memory) {
    if (!active_ || !writable_)
        return NativeGuestBufferStatus::ok;
    if (!callbacks_valid(memory))
        return NativeGuestBufferStatus::invalid_memory;
    if (memory.generation(memory.context) != generation_)
        return NativeGuestBufferStatus::stale_generation;
    return copy_staging_to_shadow(resources, resource_id, memory);
}

NativeGuestBufferStatus NativeGuestBuffer::unlock(CpuShadowResources &resources,
                                                  std::uint32_t resource_id,
                                                  NativeGuestBufferBudget &budget,
                                                  const NativeGuestMemory &memory) {
    if (!staging_address_ || !lock_count_)
        return NativeGuestBufferStatus::ok;
    if (!callbacks_valid(memory))
        return NativeGuestBufferStatus::invalid_memory;
    if (memory.generation(memory.context) != generation_)
        return NativeGuestBufferStatus::stale_generation;

    --lock_count_;
    if (lock_count_ != 0)
        return NativeGuestBufferStatus::ok;

    const bool was_writable = writable_;
    const bool whole = writable_ranges_.size() == 1 && writable_ranges_[0].first == 0 &&
                       writable_ranges_[0].second == size_;
    NativeGuestBufferStatus result = NativeGuestBufferStatus::ok;
    if (was_writable)
        result = copy_staging_to_shadow(resources, resource_id, memory);
    active_ = false;
    synchronized_ = result == NativeGuestBufferStatus::ok && (!was_writable || whole);
    writable_ = false;
    writable_ranges_.clear();
    std::vector<std::uint8_t>().swap(scratch_);
    if (!retain_ || result != NativeGuestBufferStatus::ok) {
        const auto cleanup = release_staging(budget, memory);
        if (result == NativeGuestBufferStatus::ok)
            result = cleanup;
    }
    return result;
}

NativeGuestBufferStatus NativeGuestBuffer::release_staging(NativeGuestBufferBudget &budget,
                                                           const NativeGuestMemory &memory) {
    NativeGuestBufferStatus result = NativeGuestBufferStatus::ok;
    if (staging_address_ && callbacks_valid(memory) &&
        memory.generation(memory.context) == generation_) {
        if (retain_) {
            if (budget.generation_valid_ && budget.generation_ == generation_ &&
                budget.retained_bytes_ >= size_) {
                budget.retained_bytes_ -= size_;
            } else {
                result = NativeGuestBufferStatus::invalid_request;
            }
        }
        if (!memory.free(memory.context, staging_address_, generation_))
            result = NativeGuestBufferStatus::invalid_memory;
    }
    staging_address_ = 0;
    base_ = 0;
    size_ = 0;
    generation_ = 0;
    shadow_stamp_ = 0;
    lock_count_ = 0;
    retain_ = false;
    active_ = false;
    synchronized_ = false;
    writable_ = false;
    writable_ranges_.clear();
    std::vector<std::uint8_t>().swap(scratch_);
    return result;
}

NativeGuestBufferStatus NativeGuestBuffer::release(NativeGuestBufferBudget &budget,
                                                   const NativeGuestMemory &memory) {
    if (!staging_address_)
        return NativeGuestBufferStatus::ok;
    if (!callbacks_valid(memory))
        return NativeGuestBufferStatus::invalid_memory;
    return release_staging(budget, memory);
}

} // namespace d3d9_gl
