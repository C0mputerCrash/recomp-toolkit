#pragma once

#include "buffer_arena.h"

#include <cstddef>
#include <cstdint>
#include <new>
#include <unordered_map>

namespace d3d9_gl {

enum class BufferSnapshotKind { vertex, index };

// Cache is per device/arena. Resource IDs must be stable for their lifetimes;
// call release before reusing an ID. Only this cache may retire its slices.
// Borrowed slices are valid until eviction, generation replacement or release.
// Resolve every input before submission; no eviction between resolve and draw.
// Call clear before arena shutdown (or destroy both after context loss).
class BufferGenerationCache {
  public:
    explicit BufferGenerationCache(GlBufferArena &arena, size_t max_entries)
        : arena_(arena), max_entries_(max_entries) {}

    BufferGenerationCache(const BufferGenerationCache &) = delete;
    BufferGenerationCache &operator=(const BufferGenerationCache &) = delete;

    BufferArenaResult resolve(uint32_t id, BufferSnapshotKind kind, uint64_t generation,
                              const uint8_t *bytes, size_t size, BufferSlice &out) {
        out = {};
        if (!arena_.buffer() || !id || !bytes || !size || size > arena_.capacity() ||
            (kind != BufferSnapshotKind::vertex && kind != BufferSnapshotKind::index))
            return {BufferArenaStatus::invalid_request, 0};

        auto it = entries_.find(id);
        if (it == entries_.end()) {
            if (entries_.size() >= max_entries_)
                return {BufferArenaStatus::retained_capacity, 0};
            try {
                it = entries_.emplace(id, Entry{kind, generation, size, {}}).first;
            } catch (const std::bad_alloc &) {
                return {BufferArenaStatus::allocation_failure, 0};
            }
        }
        Entry &entry = it->second;
        if (entry.kind != kind || entry.size != size || generation < entry.generation)
            return {BufferArenaStatus::invalid_request, 0};

        if (generation != entry.generation) {
            // The old bytes are no longer a valid representation of this
            // resource. Retire before allocation, including when a full-sized
            // resource needs the entire ring. Never fall back to stale data.
            const auto retired = retire(entry);
            if (retired.status != BufferArenaStatus::ok)
                return retired;
            entry.generation = generation;
        }
        if (entry.slice.allocation) {
            out = entry.slice;
            return {};
        }

        // Failed uploads leave no drawable slice, but retain the high-water
        // generation so retrying an older snapshot cannot resurrect it.
        const auto uploaded = arena_.upload(bytes, size, entry.slice);
        if (uploaded.status == BufferArenaStatus::ok)
            out = entry.slice;
        return uploaded;
    }

    // Adapter for D3d9HostResource's existing CXX snapshot accessors.
    // Read descriptors and bytes synchronously on the owning device thread;
    // no guest mutation may intervene. Never retain the Rust slice pointer.
    template <class Resource>
    BufferArenaResult resolve_resource(uint32_t id, BufferSnapshotKind expected,
                                       const Resource &resource, BufferSlice &out) {
        out = {};
        const auto result = resource.buffer_descriptor();
        if (result.status.code != decltype(result.status.code)::Ok)
            return {BufferArenaStatus::invalid_request, 0};
        const auto &desc = result.descriptor;
        using Kind = decltype(desc.kind);
        if ((expected != BufferSnapshotKind::vertex || desc.kind != Kind::Vertex) &&
            (expected != BufferSnapshotKind::index || desc.kind != Kind::Index))
            return {BufferArenaStatus::invalid_request, 0};
        const auto &bytes = resource.buffer_bytes();
        if (bytes.size() != desc.size)
            return {BufferArenaStatus::invalid_request, 0};
        return resolve(id, expected, desc.generation, bytes.data(), bytes.size(), out);
    }

    // Explicit eviction under retained_capacity pressure: keep metadata and
    // generation history, but release GPU storage when its fence completes.
    // Caller decides which IDs are not needed by the upcoming draw.
    BufferArenaResult evict(uint32_t id) {
        const auto it = entries_.find(id);
        if (it == entries_.end())
            return {BufferArenaStatus::invalid_request, 0};
        return retire(it->second);
    }

    BufferArenaResult release(uint32_t id) {
        const auto it = entries_.find(id);
        if (it == entries_.end())
            return {BufferArenaStatus::invalid_request, 0};
        const auto retired = retire(it->second);
        if (retired.status == BufferArenaStatus::ok)
            entries_.erase(it);
        return retired;
    }

    BufferArenaResult clear() {
        while (!entries_.empty()) {
            const auto result = release(entries_.begin()->first);
            if (result.status != BufferArenaStatus::ok)
                return result;
        }
        return {};
    }

    bool contains(uint32_t id) const {
        return entries_.find(id) != entries_.end();
    }

    size_t size() const {
        return entries_.size();
    }

  private:
    struct Entry {
        BufferSnapshotKind kind;
        uint64_t generation;
        size_t size;
        BufferSlice slice;
    };

    GlBufferArena &arena_;
    size_t max_entries_;
    std::unordered_map<uint32_t, Entry> entries_;

    BufferArenaResult retire(Entry &entry) {
        if (!entry.slice.allocation)
            return {};
        const auto result = arena_.retire(entry.slice);
        if (result.status == BufferArenaStatus::ok)
            entry.slice = {};
        return result;
    }
};

} // namespace d3d9_gl
