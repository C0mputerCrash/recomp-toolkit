#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <vector>

// Entries refer to immutable slices of the current upload arena. Map nodes
// remain stable until clear(), which must precede reuse of that arena.
template <std::size_t Slots = 512> class WindowUploadCache {
    static_assert(Slots && !(Slots & (Slots - 1)));
    using Bytes = std::shared_ptr<const std::vector<std::uint8_t>>;
    using Key = std::tuple<std::uint32_t, std::uint64_t, std::size_t, std::size_t>;
    struct Entry {
        std::weak_ptr<const std::vector<std::uint8_t>> bytes;
        const std::vector<std::uint8_t> *identity;
        std::uint32_t offset;

        bool matches(const Bytes &other) const {
            // Compare both the stored pointer and ownership without acquiring
            // another strong reference on every draw.
            return other && identity == other.get() && !bytes.owner_before(other) &&
                   !other.owner_before(bytes);
        }
    };
    struct Slot {
        const Key *key = nullptr;
        const Entry *entry = nullptr;
    };
    std::map<Key, Entry> entries_;
    std::array<Slot, Slots> slots_{};

    Slot &slot(const Key &key) {
        const auto [id, generation, offset, size] = key;
        auto h = std::uint64_t(id) * 0x9e3779b185ebca87ull;
        h ^= generation + (h >> 23);
        h ^= std::uint64_t(offset) * 0xc2b2ae3d27d4eb4full;
        h ^= std::uint64_t(size) * 0x165667b19e3779f9ull;
        return slots_[(h ^ (h >> 32)) & (Slots - 1)];
    }

  public:
    WindowUploadCache() = default;
    WindowUploadCache(const WindowUploadCache &) = delete;
    WindowUploadCache &operator=(const WindowUploadCache &) = delete;

    std::optional<std::uint32_t> find(std::uint32_t id, std::uint64_t generation,
                                      std::size_t offset, std::size_t size, const Bytes &bytes) {
        const Key key{id, generation, offset, size};
        auto &cached = slot(key);
        if (cached.key && *cached.key == key && cached.entry->matches(bytes))
            return cached.entry->offset;
        const auto found = entries_.find(key);
        if (found == entries_.end() || !bytes || !found->second.matches(bytes))
            return std::nullopt;
        cached = {&found->first, &found->second};
        return found->second.offset;
    }

    void insert(std::uint32_t id, std::uint64_t generation, std::size_t offset,
                std::size_t size, const Bytes &bytes, std::uint32_t upload_offset) {
        const Key key{id, generation, offset, size};
        auto result = entries_.insert_or_assign(key, Entry{bytes, bytes.get(), upload_offset});
        slot(key) = {&result.first->first, &result.first->second};
    }

    void clear() {
        slots_ = {};
        entries_.clear();
    }
};
