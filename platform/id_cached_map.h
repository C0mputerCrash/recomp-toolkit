#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>

// Small lookup cache for stable-address map entries. All erasures go through
// this class so cached pointers cannot outlive their entries.
template <class T, std::size_t Slots = 256> class IdCachedMap {
    static_assert(Slots && !(Slots & (Slots - 1)), "cache size must be a power of two");
    struct Slot {
        std::uint32_t id = 0;
        T *value = nullptr;
    };
    std::map<std::uint32_t, T> values_;
    std::array<Slot, Slots> slots_{};

    Slot &slot(std::uint32_t id) {
        return slots_[(id ^ (id >> 8)) & (Slots - 1)];
    }

  public:
    IdCachedMap() = default;
    IdCachedMap(const IdCachedMap &) = delete;
    IdCachedMap &operator=(const IdCachedMap &) = delete;

    T *find(std::uint32_t id) {
        auto &cached = slot(id);
        if (cached.value && cached.id == id)
            return cached.value;
        const auto found = values_.find(id);
        if (found == values_.end())
            return nullptr;
        cached = {id, &found->second};
        return cached.value;
    }
    T *insert(std::uint32_t id, T value) {
        auto result = values_.try_emplace(id, std::move(value));
        slot(id) = {id, &result.first->second};
        return &result.first->second;
    }
    void erase(std::uint32_t id) {
        auto &cached = slot(id);
        if (cached.value && cached.id == id)
            cached = {};
        values_.erase(id);
    }
    void clear() {
        slots_ = {};
        values_.clear();
    }
    std::size_t size() const { return values_.size(); }
};
