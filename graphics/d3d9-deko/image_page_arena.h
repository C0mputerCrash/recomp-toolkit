#pragma once

#include <cstdint>

namespace d3d9_deko {
// Monotonic allocation preserves the zero-initialized contents of unused
// image storage. A page is destroyed only after its last image retires.
class ImagePageArena {
  public:
    explicit ImagePageArena(std::uint32_t capacity) : capacity_(capacity) {}

    bool allocate(std::uint32_t size, std::uint32_t alignment, std::uint32_t &offset) {
        if (!size || !alignment || (alignment & (alignment - 1)))
            return false;
        const auto start = (std::uint64_t(used_) + alignment - 1) & ~(std::uint64_t(alignment) - 1);
        if (start > capacity_ || size > capacity_ - start)
            return false;
        offset = std::uint32_t(start);
        used_ = offset + size;
        return true;
    }

  private:
    std::uint32_t capacity_, used_ = 0;
};
} // namespace d3d9_deko
