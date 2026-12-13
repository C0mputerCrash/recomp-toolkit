#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <list>
#include <new>
#include <unordered_map>

namespace d3d9_gl {

struct BufferSlice {
    uint64_t allocation = 0;
    size_t offset = 0;
    size_t size = 0;
};

enum class BufferRingStatus {
    ok,
    invalid_request,
    pending_gpu_use,
    retained_capacity,
    allocation_failure,
};

// Plans non-overlapping ranges in one fixed-size GL buffer object. The owner
// inserts GL fences and calls complete() only after those fences signal.
// Storage is never reallocated or orphaned by this allocator.
class BufferRing {
  public:
    BufferRing(size_t capacity, size_t alignment) : capacity_(capacity), alignment_(alignment) {}

    BufferRing(const BufferRing &) = delete;
    BufferRing &operator=(const BufferRing &) = delete;

    bool valid_configuration() const {
        return capacity_ && alignment_ && !(alignment_ & (alignment_ - 1)) &&
               capacity_ % alignment_ == 0;
    }

    BufferRingStatus allocate(size_t size, BufferSlice &out, uint64_t &wait_for_serial) {
        out = {};
        wait_for_serial = 0;
        if (!valid_configuration() || !size || size > capacity_ || next_id_ == 0)
            return BufferRingStatus::invalid_request;

        reclaim();
        if (ranges_.empty())
            head_ = 0;

        uint64_t start = 0;
        if (!align_up(head_, start))
            return BufferRingStatus::invalid_request;
        const uint64_t remainder = start % capacity_;
        if (remainder > capacity_ - size) {
            const uint64_t cycle = start - remainder;
            if (cycle > std::numeric_limits<uint64_t>::max() - capacity_)
                return BufferRingStatus::invalid_request;
            start = cycle + capacity_;
        }
        if (start > std::numeric_limits<uint64_t>::max() - size)
            return BufferRingStatus::invalid_request;
        const uint64_t end = start + size;

        while (!ranges_.empty() && end - ranges_.front().start > capacity_) {
            const Range &oldest = ranges_.front();
            if (oldest.current)
                return BufferRingStatus::retained_capacity;
            if (oldest.last_use_serial > completed_serial_) {
                wait_for_serial = oldest.last_use_serial;
                return BufferRingStatus::pending_gpu_use;
            }
            erase_front();
        }

        const uint64_t id = next_id_++;
        if (!id || !next_id_)
            return BufferRingStatus::invalid_request;
        try {
            ranges_.push_back(Range{id, start, size, 0, true});
            try {
                by_id_.emplace(id, std::prev(ranges_.end()));
            } catch (...) {
                ranges_.pop_back();
                throw;
            }
        } catch (const std::bad_alloc &) {
            return BufferRingStatus::allocation_failure;
        }
        head_ = end;
        out = {id, static_cast<size_t>(start % capacity_), size};
        return BufferRingStatus::ok;
    }

    bool retire(uint64_t allocation) {
        auto found = by_id_.find(allocation);
        if (found == by_id_.end() || !found->second->current)
            return false;
        found->second->current = false;
        reclaim();
        return true;
    }

    bool mark_used(uint64_t allocation, uint64_t serial) {
        auto found = by_id_.find(allocation);
        if (found == by_id_.end() || !serial)
            return false;
        if (serial > found->second->last_use_serial)
            found->second->last_use_serial = serial;
        return true;
    }

    bool owns(const BufferSlice &slice) const {
        const auto found = by_id_.find(slice.allocation);
        return found != by_id_.end() && found->second->size == slice.size &&
               size_t(found->second->start % capacity_) == slice.offset;
    }

    bool is_current(const BufferSlice &slice) const {
        return owns(slice) && by_id_.find(slice.allocation)->second->current;
    }

    bool cancel_latest(uint64_t allocation) {
        auto found = by_id_.find(allocation);
        if (found == by_id_.end() || found->second != std::prev(ranges_.end()) ||
            !found->second->current || found->second->last_use_serial)
            return false;
        head_ = found->second->start;
        by_id_.erase(found);
        ranges_.pop_back();
        if (ranges_.empty())
            head_ = 0;
        return true;
    }

    void complete(uint64_t serial) {
        if (serial > completed_serial_)
            completed_serial_ = serial;
        reclaim();
    }

    uint64_t completed_serial() const {
        return completed_serial_;
    }

    size_t live_allocations() const {
        return ranges_.size();
    }

  private:
    struct Range {
        uint64_t id;
        uint64_t start;
        size_t size;
        uint64_t last_use_serial;
        bool current;
    };

    size_t capacity_;
    size_t alignment_;
    uint64_t head_ = 0;
    uint64_t next_id_ = 1;
    uint64_t completed_serial_ = 0;
    std::list<Range> ranges_;
    std::unordered_map<uint64_t, std::list<Range>::iterator> by_id_;

    bool align_up(uint64_t value, uint64_t &out) const {
        const uint64_t mask = alignment_ - 1;
        if (value > std::numeric_limits<uint64_t>::max() - mask)
            return false;
        out = (value + mask) & ~mask;
        return true;
    }

    void erase_front() {
        by_id_.erase(ranges_.front().id);
        ranges_.pop_front();
    }

    void reclaim() {
        while (!ranges_.empty()) {
            const Range &oldest = ranges_.front();
            if (oldest.current || oldest.last_use_serial > completed_serial_)
                break;
            erase_front();
        }
        // Retiring a newest allocation can leave reclaimable space behind an
        // older live range. Roll the head back over such a suffix so the next
        // allocation can reuse it without waiting for unrelated older slices.
        while (!ranges_.empty()) {
            const Range &newest = ranges_.back();
            if (newest.current || newest.last_use_serial > completed_serial_)
                break;
            head_ = newest.start;
            by_id_.erase(newest.id);
            ranges_.pop_back();
        }
        if (ranges_.empty())
            head_ = 0;
    }
};

} // namespace d3d9_gl
