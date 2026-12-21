// Process-local, bounded effect compiler result cache. Exact preprocessed
// source equality, flags and backend determine identity; no disk artifacts.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <string>
#include <string_view>
#include <vector>

struct EffectCompileKey {
    std::string_view source;
    uint32_t flags;
    bool native;
};
struct EffectCompileResult {
    std::vector<uint8_t> bytes;
    std::string diagnostics;
};
class EffectCompileCache {
    struct Entry {
        std::string source;
        uint32_t flags;
        bool native;
        size_t source_hash;
        EffectCompileResult result;
        size_t payload;
    };
    std::list<Entry> entries_;
    size_t bytes_ = 0;
    size_t max_bytes_, max_entries_;

  public:
    explicit EffectCompileCache(size_t max_bytes = 16u << 20, size_t max_entries = 128)
        : max_bytes_(max_bytes), max_entries_(max_entries) {}

    const EffectCompileResult *find(const EffectCompileKey &key) {
        const auto hash = std::hash<std::string_view>{}(key.source);
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->source_hash == hash && it->flags == key.flags && it->native == key.native &&
                it->source == key.source) {
                entries_.splice(entries_.begin(), entries_, it);
                return &entries_.front().result;
            }
        }
        return nullptr;
    }
    bool insert(const EffectCompileKey &key, const void *bytes, size_t size,
                const char *diagnostics) {
        if (!max_entries_ || !bytes || !size || size > max_bytes_ ||
            key.source.size() > max_bytes_ - size)
            return false;
        const std::string messages = diagnostics ? diagnostics : "";
        size_t payload = size + key.source.size();
        if (messages.size() > max_bytes_ - payload)
            return false;
        payload += messages.size();
        if (find(key))
            return true;
        while (!entries_.empty() &&
               (entries_.size() >= max_entries_ || bytes_ > max_bytes_ - payload)) {
            bytes_ -= entries_.back().payload;
            entries_.pop_back();
        }
        const auto *data = static_cast<const uint8_t *>(bytes);
        entries_.push_front({std::string(key.source),
                             key.flags,
                             key.native,
                             std::hash<std::string_view>{}(key.source),
                             {{data, data + size}, messages},
                             payload});
        bytes_ += payload;
        return true;
    }
    size_t bytes() const {
        return bytes_;
    }
    size_t size() const {
        return entries_.size();
    }
};
