#pragma once

#include "buffer_ring.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <new>

namespace d3d9_gl {

using GlSync = void *;

#if defined(_WIN32)
#define D3D9_GL_CALL __stdcall
#else
#define D3D9_GL_CALL
#endif

struct BufferArenaApi {
    void(D3D9_GL_CALL *gen_buffers)(int32_t, uint32_t *) = nullptr;
    void(D3D9_GL_CALL *delete_buffers)(int32_t, const uint32_t *) = nullptr;
    void(D3D9_GL_CALL *bind_buffer)(uint32_t, uint32_t) = nullptr;
    void(D3D9_GL_CALL *buffer_data)(uint32_t, ptrdiff_t, const void *, uint32_t) = nullptr;
    void(D3D9_GL_CALL *buffer_sub_data)(uint32_t, ptrdiff_t, ptrdiff_t, const void *) = nullptr;
    GlSync(D3D9_GL_CALL *fence_sync)(uint32_t, uint32_t) = nullptr;
    uint32_t(D3D9_GL_CALL *client_wait_sync)(GlSync, uint32_t, uint64_t) = nullptr;
    void(D3D9_GL_CALL *delete_sync)(GlSync) = nullptr;
    uint32_t(D3D9_GL_CALL *get_error)() = nullptr;
};

#undef D3D9_GL_CALL

enum class BufferArenaStatus {
    ok,
    invalid_request,
    already_initialized,
    missing_entrypoint,
    object_creation_failed,
    storage_allocation_failed,
    upload_failed,
    wait_failed,
    pending_gpu_use,
    retained_capacity,
    allocation_failure,
    invalid_slice,
    serial_exhausted,
    driver_error,
};

struct BufferArenaResult {
    BufferArenaStatus status = BufferArenaStatus::ok;
    uint32_t gl_error = 0;
};

// Owns one fixed-size GL buffer object and uploads into non-overlapping ring
// slices. The GL context must be current for initialize(), upload(), waits,
// and shutdown(). Reserve the draw serial with record_draw() before issuing GL
// commands that read slices; no upload/retire may intervene before the draw.
// A conservatively recorded but skipped draw is safe. Retire only afterward.
class GlBufferArena {
  public:
    GlBufferArena(BufferArenaApi api, size_t capacity, size_t alignment)
        : api_(api), capacity_(capacity), ring_(capacity, alignment) {}

    GlBufferArena(const GlBufferArena &) = delete;
    GlBufferArena &operator=(const GlBufferArena &) = delete;

    BufferArenaResult initialize() {
        if (initialized_once_)
            return {BufferArenaStatus::already_initialized, 0};
        if (!ring_.valid_configuration() ||
            capacity_ > size_t(std::numeric_limits<ptrdiff_t>::max()))
            return {BufferArenaStatus::invalid_request, 0};
        if (!api_.gen_buffers || !api_.delete_buffers || !api_.bind_buffer || !api_.buffer_data ||
            !api_.buffer_sub_data || !api_.fence_sync || !api_.client_wait_sync ||
            !api_.delete_sync || !api_.get_error)
            return {BufferArenaStatus::missing_entrypoint, 0};

        if (const uint32_t error = api_.get_error())
            return {BufferArenaStatus::driver_error, error};
        api_.gen_buffers(1, &buffer_);
        if (const uint32_t error = api_.get_error()) {
            destroy_buffer();
            return {BufferArenaStatus::driver_error, error};
        }
        if (!buffer_)
            return {BufferArenaStatus::object_creation_failed, 0};

        api_.bind_buffer(gl_array_buffer, buffer_);
        if (const uint32_t error = api_.get_error()) {
            destroy_buffer();
            return {BufferArenaStatus::driver_error, error};
        }
        api_.buffer_data(gl_array_buffer, ptrdiff_t(capacity_), nullptr, gl_stream_draw);
        if (const uint32_t error = api_.get_error()) {
            destroy_buffer();
            return {BufferArenaStatus::storage_allocation_failed, error};
        }
        initialized_once_ = true;
        return {};
    }

    // At most one bounded client wait per call. pending_gpu_use means the
    // caller may retry with the same snapshot at a later scheduling point.
    BufferArenaResult upload(const uint8_t *bytes, size_t size, BufferSlice &out) {
        out = {};
        if (!buffer_ || !bytes || !size || size > capacity_ ||
            size > size_t(std::numeric_limits<ptrdiff_t>::max()))
            return {BufferArenaStatus::invalid_request, 0};

        BufferSlice slice;
        bool waited_once = false;
        for (;;) {
            uint64_t wait_for = 0;
            switch (ring_.allocate(size, slice, wait_for)) {
            case BufferRingStatus::ok:
                break;
            case BufferRingStatus::invalid_request:
                return {BufferArenaStatus::invalid_request, 0};
            case BufferRingStatus::allocation_failure:
                return {BufferArenaStatus::allocation_failure, 0};
            case BufferRingStatus::retained_capacity:
                return {BufferArenaStatus::retained_capacity, 0};
            case BufferRingStatus::pending_gpu_use: {
                if (waited_once)
                    return {BufferArenaStatus::pending_gpu_use, 0};
                waited_once = true;
                const BufferArenaResult waited = wait_for_serial(wait_for);
                if (waited.status != BufferArenaStatus::ok)
                    return waited;
                continue;
            }
            }
            break;
        }

        if (const uint32_t error = api_.get_error()) {
            ring_.cancel_latest(slice.allocation);
            return {BufferArenaStatus::driver_error, error};
        }
        api_.bind_buffer(gl_array_buffer, buffer_);
        if (const uint32_t error = api_.get_error()) {
            ring_.cancel_latest(slice.allocation);
            return {BufferArenaStatus::driver_error, error};
        }
        api_.buffer_sub_data(gl_array_buffer, ptrdiff_t(slice.offset), ptrdiff_t(size), bytes);
        if (const uint32_t error = api_.get_error()) {
            ring_.cancel_latest(slice.allocation);
            return {BufferArenaStatus::upload_failed, error};
        }
        out = slice;
        return {};
    }

    // True only for an exact live generation in this arena.
    bool is_current(const BufferSlice &slice) const {
        return buffer_ && ring_.is_current(slice);
    }

    BufferArenaResult record_draw(const BufferSlice *slices, size_t count, uint64_t &serial) {
        serial = 0;
        if (!buffer_ || (count && !slices))
            return {BufferArenaStatus::invalid_request, 0};
        if (last_submitted_serial_ == std::numeric_limits<uint64_t>::max())
            return {BufferArenaStatus::serial_exhausted, 0};
        for (size_t i = 0; i < count; ++i)
            if (!is_current(slices[i]))
                return {BufferArenaStatus::invalid_slice, 0};

        serial = ++last_submitted_serial_;
        for (size_t i = 0; i < count; ++i)
            ring_.mark_used(slices[i].allocation, serial);
        return {};
    }

    BufferArenaResult retire(const BufferSlice &slice) {
        if (!buffer_ || !ring_.owns(slice) || !ring_.retire(slice.allocation))
            return {BufferArenaStatus::invalid_slice, 0};
        return {};
    }

    BufferArenaResult shutdown() {
        uint32_t first_error = 0;
        for (const Fence &fence : fences_) {
            api_.delete_sync(fence.sync);
            const uint32_t error = api_.get_error();
            if (!first_error)
                first_error = error;
        }
        fences_.clear();
        if (buffer_)
            destroy_buffer(&first_error);
        return first_error ? BufferArenaResult{BufferArenaStatus::driver_error, first_error}
                           : BufferArenaResult{};
    }

    uint32_t buffer() const {
        return buffer_;
    }

    size_t capacity() const {
        return capacity_;
    }

  private:
    static constexpr uint32_t gl_array_buffer = 0x8892;
    static constexpr uint32_t gl_stream_draw = 0x88e0;
    static constexpr uint32_t gl_sync_gpu_commands_complete = 0x9117;
    static constexpr uint32_t gl_sync_flush_commands_bit = 0x00000001;
    static constexpr uint32_t gl_already_signaled = 0x911a;
    static constexpr uint32_t gl_timeout_expired = 0x911b;
    static constexpr uint32_t gl_condition_satisfied = 0x911c;
    static constexpr uint64_t wait_interval_ns = 5000000ULL; // 5 ms, not a frame deadline

    struct Fence {
        uint64_t covered_serial;
        GlSync sync;
    };

    BufferArenaApi api_;
    size_t capacity_;
    BufferRing ring_;
    uint32_t buffer_ = 0;
    uint64_t last_submitted_serial_ = 0;
    bool initialized_once_ = false;
    std::deque<Fence> fences_;

    BufferArenaResult wait_for_serial(uint64_t serial) {
        if (!serial || serial > last_submitted_serial_)
            return {BufferArenaStatus::wait_failed, 0};
        auto fence = fences_.end();
        for (auto current = fences_.begin(); current != fences_.end(); ++current) {
            if (current->covered_serial >= serial) {
                fence = current;
                break;
            }
        }
        if (fence == fences_.end()) {
            if (const uint32_t error = api_.get_error())
                return {BufferArenaStatus::driver_error, error};
            GlSync sync = api_.fence_sync(gl_sync_gpu_commands_complete, 0);
            if (const uint32_t error = api_.get_error()) {
                if (sync)
                    api_.delete_sync(sync);
                return {BufferArenaStatus::driver_error, error};
            }
            if (!sync)
                return {BufferArenaStatus::wait_failed, 0};
            try {
                fences_.push_back({last_submitted_serial_, sync});
            } catch (const std::bad_alloc &) {
                api_.delete_sync(sync);
                return {BufferArenaStatus::allocation_failure, 0};
            }
            fence = std::prev(fences_.end());
        }

        const uint32_t result =
            api_.client_wait_sync(fence->sync, gl_sync_flush_commands_bit, wait_interval_ns);
        // Never advance the completed serial on an errored or timed-out wait.
        // Keep the fence for a later retry; no new storage is allocated.
        if (const uint32_t error = api_.get_error())
            return {BufferArenaStatus::driver_error, error};
        if (result == gl_timeout_expired)
            return {BufferArenaStatus::pending_gpu_use, 0};
        if (result != gl_already_signaled && result != gl_condition_satisfied)
            return {BufferArenaStatus::wait_failed, 0};

        const uint64_t completed = fence->covered_serial;
        ring_.complete(completed);
        uint32_t first_error = 0;
        while (!fences_.empty() && fences_.front().covered_serial <= completed) {
            api_.delete_sync(fences_.front().sync);
            fences_.pop_front();
            const uint32_t error = api_.get_error();
            if (!first_error)
                first_error = error;
        }
        return first_error ? BufferArenaResult{BufferArenaStatus::driver_error, first_error}
                           : BufferArenaResult{};
    }

    void destroy_buffer(uint32_t *first_error = nullptr) {
        if (!buffer_)
            return;
        api_.delete_buffers(1, &buffer_);
        buffer_ = 0;
        const uint32_t error = api_.get_error();
        if (first_error && !*first_error)
            *first_error = error;
    }
};

} // namespace d3d9_gl
