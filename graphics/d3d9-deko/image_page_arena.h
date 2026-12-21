#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace d3d9_deko {
// Released ranges may be reused only after the GPU has finished using them.
class ImagePageArena {
  public:
    explicit ImagePageArena(std::uint32_t capacity) : capacity_(capacity) {}

    bool allocate(std::uint32_t size, std::uint32_t alignment, std::uint32_t &offset,
                  bool *reused = nullptr) {
        if (!size || !alignment || (alignment & (alignment - 1)))
            return false;
        for (auto it = free_.begin(); it != free_.end(); ++it) {
            const auto start = align(it->offset, alignment);
            const auto end = std::uint64_t(it->offset) + it->size;
            if (start > end)
                continue;
            const auto allocation_end = start + size;
            if (allocation_end > end && (end != used_ || allocation_end > capacity_))
                continue;
            const auto old = *it;
            const auto index = std::size_t(it - free_.begin());
            free_.erase(it);
            if (start > old.offset)
                free_.insert(free_.begin() + index, {old.offset, std::uint32_t(start - old.offset)});
            if (allocation_end < end)
                free_.insert(free_.begin() + index + (start > old.offset),
                             {std::uint32_t(allocation_end), std::uint32_t(end - allocation_end)});
            else if (allocation_end > used_)
                used_ = std::uint32_t(allocation_end);
            offset = std::uint32_t(start);
            if (reused)
                *reused = true;
            return true;
        }
        const auto start = align(used_, alignment);
        if (start > capacity_ || size > capacity_ - start)
            return false;
        offset = std::uint32_t(start);
        if (start > used_)
            free_.push_back({used_, std::uint32_t(start - used_)});
        used_ = offset + size;
        if (reused)
            *reused = false;
        return true;
    }

    // Reject invalid or overlapping releases. The caller owns the allocation.
    bool release(std::uint32_t offset, std::uint32_t size) {
        const auto end = std::uint64_t(offset) + size;
        if (!size || end > used_)
            return false;
        auto it = std::lower_bound(free_.begin(), free_.end(), offset,
                                   [](const Range &range, std::uint32_t value) {
                                       return range.offset < value;
                                   });
        if (it != free_.end() && end > it->offset)
            return false;
        if (it != free_.begin() && std::uint64_t((it - 1)->offset) + (it - 1)->size > offset)
            return false;
        std::uint32_t start = offset;
        std::uint64_t stop = end;
        if (it != free_.begin() && std::uint64_t((it - 1)->offset) + (it - 1)->size == offset) {
            --it;
            start = it->offset;
            it = free_.erase(it);
        }
        if (it != free_.end() && stop == it->offset) {
            stop += it->size;
            it = free_.erase(it);
        }
        free_.insert(it, {start, std::uint32_t(stop - start)});
        return true;
    }

  private:
    struct Range {
        std::uint32_t offset, size;
    };
    static std::uint64_t align(std::uint32_t value, std::uint32_t alignment) {
        return (std::uint64_t(value) + alignment - 1) & ~(std::uint64_t(alignment) - 1);
    }
    std::uint32_t capacity_, used_ = 0;
    std::vector<Range> free_;
};
} // namespace d3d9_deko
