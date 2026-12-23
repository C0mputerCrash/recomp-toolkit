#pragma once

#include "batch_table.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// Entries refer to immutable slices of the current upload arena, so clear()
// must precede reuse of that arena.
template <std::size_t Slots = 512> class WindowUploadCache {
    using Bytes = std::shared_ptr<const std::vector<std::uint8_t>>;
    struct Key {
        std::uint32_t id = 0;
        std::uint64_t generation = 0;
        std::size_t offset = 0, size = 0;

        bool operator==(const Key &other) const {
            return id == other.id && generation == other.generation && offset == other.offset &&
                   size == other.size;
        }
        std::uint64_t hash() const {
            auto h = std::uint64_t(id) * 0x9e3779b185ebca87ull;
            h ^= generation + (h >> 23);
            h ^= std::uint64_t(offset) * 0xc2b2ae3d27d4eb4full;
            h ^= std::uint64_t(size) * 0x165667b19e3779f9ull;
            return h ^ (h >> 32);
        }
    };
    struct Entry {
        std::weak_ptr<const std::vector<std::uint8_t>> bytes;
        const std::vector<std::uint8_t> *identity = nullptr;
        std::uint32_t offset = 0;

        bool matches(const Bytes &other) const {
            // Compare both the stored pointer and ownership without acquiring
            // another strong reference on every draw.
            return other && identity == other.get() && !bytes.owner_before(other) &&
                   !other.owner_before(bytes);
        }
    };
    BatchTable<Key, Entry, Slots> entries_;

  public:
    WindowUploadCache() = default;
    WindowUploadCache(const WindowUploadCache &) = delete;
    WindowUploadCache &operator=(const WindowUploadCache &) = delete;

    std::optional<std::uint32_t> find(std::uint32_t id, std::uint64_t generation,
                                      std::size_t offset, std::size_t size, const Bytes &bytes) {
        const auto *found = entries_.find({id, generation, offset, size});
        if (!found || !found->matches(bytes))
            return std::nullopt;
        return found->offset;
    }

    void insert(std::uint32_t id, std::uint64_t generation, std::size_t offset, std::size_t size,
                const Bytes &bytes, std::uint32_t upload_offset) {
        entries_.insert({id, generation, offset, size}, Entry{bytes, bytes.get(), upload_offset});
    }

    void clear() {
        entries_.clear();
    }
};
