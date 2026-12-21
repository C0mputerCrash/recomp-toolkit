#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>

// Entries refer to immutable slices of the current upload arena. Reset before
// the arena is reused. Hash matches are always verified against the slice.
template <std::size_t Sets = 8192> class ArenaConstantCache {
    static_assert(Sets && !(Sets & (Sets - 1)));
    struct Entry {
        std::uint64_t hash = 0;
        std::uint32_t size = 0, offset = 0;
    };
    struct Set {
        Entry ways[2]{};
        unsigned char victim = 0;
    };
    std::array<Set, Sets> sets_{};

  public:
    std::optional<std::uint32_t> find(std::uint64_t hash, const void *source, std::size_t size,
                                      const std::uint8_t *arena, std::size_t used) {
        if (!source || !arena || !size || size > std::numeric_limits<std::uint32_t>::max())
            return std::nullopt;
        auto &set = sets_[hash & (Sets - 1)];
        for (unsigned n = 0; n < 2; ++n) {
            const auto &entry = set.ways[n];
            if (entry.size == size && entry.hash == hash && entry.offset <= used &&
                size <= used - entry.offset && !std::memcmp(arena + entry.offset, source, size)) {
                set.victim = static_cast<unsigned char>(n ^ 1u);
                return entry.offset;
            }
        }
        return std::nullopt;
    }

    void insert(std::uint64_t hash, std::size_t size, std::uint32_t offset) {
        if (!size || size > std::numeric_limits<std::uint32_t>::max())
            return;
        auto &set = sets_[hash & (Sets - 1)];
        const unsigned n = !set.ways[0].size ? 0u : !set.ways[1].size ? 1u : set.victim;
        set.ways[n] = {hash, static_cast<std::uint32_t>(size), offset};
        set.victim = static_cast<unsigned char>(n ^ 1u);
    }

    void reset() {
        for (auto &set : sets_) {
            set.ways[0].size = set.ways[1].size = 0;
            set.victim = 0;
        }
    }
};
