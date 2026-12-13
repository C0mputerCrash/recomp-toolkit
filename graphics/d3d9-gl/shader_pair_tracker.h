#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace d3d9_gl {

enum class PairObservation { skip, first, limit_reached };

// Shader handles are immutable and monotonically allocated within the
// D3d9Objects lifetime. One tracker belongs to one device/diagnostic epoch.
// Bound the expensive default-variant compile/link attempts and log once
// when coverage is capped. Fixed-function draws are outside this scope.
template <size_t Capacity = 1024> class ShaderPairTracker {
    static_assert(Capacity > 0, "positive pair budget");
    std::array<uint64_t, Capacity> keys_{};
    size_t count_ = 0;
    uint64_t last_ = 0;
    bool limit_reported_ = false;

  public:
    PairObservation observe(uint32_t vertex, uint32_t pixel) {
        if (!vertex || !pixel)
            return PairObservation::skip;
        const uint64_t key = (uint64_t(vertex) << 32) | pixel;
        if (key == last_)
            return PairObservation::skip;
        last_ = key;
        for (size_t i = 0; i < count_; ++i)
            if (keys_[i] == key)
                return PairObservation::skip;
        if (count_ == Capacity) {
            if (limit_reported_)
                return PairObservation::skip;
            limit_reported_ = true;
            return PairObservation::limit_reached;
        }
        keys_[count_++] = key;
        return PairObservation::first;
    }

    size_t size() const {
        return count_;
    }

    void reset() {
        count_ = 0;
        last_ = 0;
        limit_reported_ = false;
    }
};

} // namespace d3d9_gl
