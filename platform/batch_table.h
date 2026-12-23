#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

// Lookup table for one GPU batch. clear() only advances a number, so entries
// need no allocation of their own and stale ones stay until they are replaced.
template <typename Key, typename Value, std::size_t Slots = 1024> class BatchTable {
    static_assert(Slots && !(Slots & (Slots - 1)));
    struct Entry {
        Key key{};
        Value value{};
        std::uint64_t batch = 0;
    };
    std::vector<Entry> entries_;
    std::size_t used_ = 0;
    std::uint64_t batch_ = 1;

    Entry &place(const Key &key) {
        const auto mask = entries_.size() - 1;
        auto at = std::size_t(key.hash()) & mask;
        while (entries_[at].batch == batch_ && !(entries_[at].key == key))
            at = (at + 1) & mask;
        return entries_[at];
    }

  public:
    BatchTable() : entries_(Slots) {}

    const Value *find(const Key &key) {
        const auto &entry = place(key);
        return entry.batch == batch_ ? &entry.value : nullptr;
    }

    void insert(const Key &key, Value value) {
        if ((used_ + 1) * 2 > entries_.size()) {
            auto old = std::exchange(entries_, std::vector<Entry>(entries_.size() * 2));
            for (auto &entry : old)
                if (entry.batch == batch_)
                    place(entry.key) = std::move(entry);
        }
        auto &entry = place(key);
        used_ += entry.batch != batch_;
        entry = {key, std::move(value), batch_};
    }

    void clear() {
        ++batch_;
        used_ = 0;
    }
};
