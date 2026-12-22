#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// A selected variant is valid for one frame. Clear the cache before evicting
// any GPU shader referenced by a value.
template <class Value, std::size_t Sets = 256> class ShaderVariantCache {
    static_assert(Sets && !(Sets & (Sets - 1)));

  public:
    struct Key {
        const void *pixel = nullptr;
        const void *vertex = nullptr;
        std::uint64_t frame = 0;
        bool texture_2d = false, simple = false;
        std::uint64_t state = 0;
        bool operator==(const Key &other) const {
            return pixel == other.pixel && vertex == other.vertex && frame == other.frame &&
                   texture_2d == other.texture_2d && simple == other.simple && state == other.state;
        }
    };

  private:
    struct Entry {
        Key key{};
        Value value{};
        bool valid = false;
    };
    struct Set {
        std::array<Entry, 2> entries{};
        unsigned victim = 0;
    };
    std::array<Set, Sets> sets_{};
    static std::size_t index(const Key &key) {
        const auto p = reinterpret_cast<std::uintptr_t>(key.pixel) >> 4;
        const auto v = reinterpret_cast<std::uintptr_t>(key.vertex) >> 4;
        return (p ^ (p >> 9) ^ (v * 0x9e3779b1u) ^ (unsigned(key.texture_2d) << 1) ^
                unsigned(key.simple) ^ std::size_t((key.state * 0x9e3779b97f4a7c15ull) >> 48)) &
               (Sets - 1);
    }

  public:
    std::optional<Value> find(const Key &key) {
        auto &set = sets_[index(key)];
        for (unsigned n = 0; n < 2; ++n) {
            auto &entry = set.entries[n];
            if (entry.valid && entry.key == key) {
                set.victim = n ^ 1u;
                return entry.value;
            }
        }
        return std::nullopt;
    }
    void insert(const Key &key, const Value &value) {
        auto &set = sets_[index(key)];
        unsigned n = 0;
        if (set.entries[0].valid && set.entries[0].key == key)
            n = 0;
        else if (set.entries[1].valid && set.entries[1].key == key)
            n = 1;
        else if (!set.entries[0].valid)
            n = 0;
        else if (!set.entries[1].valid)
            n = 1;
        else
            n = set.victim;
        set.entries[n] = {key, value, true};
        set.victim = n ^ 1u;
    }
    void reset() {
        for (auto &set : sets_) {
            for (auto &entry : set.entries)
                entry.valid = false;
            set.victim = 0;
        }
    }
};
