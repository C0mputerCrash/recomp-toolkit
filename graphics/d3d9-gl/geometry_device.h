#pragma once

#include "bound_geometry.h"
#include "up_draw_stager.h"

#include <memory>
#include <string>
#include <vector>

namespace d3d9_gl {

#if defined(_WIN32)
#define D9_GEOMETRY_CALL __stdcall
#else
#define D9_GEOMETRY_CALL
#endif
// Shared desktop/Switch loader. Names match the existing templated submitter.
struct GeometryApi {
    BufferArenaApi buffer;
    void(D9_GEOMETRY_CALL *GenVertexArrays)(int32_t, uint32_t *) = nullptr;
    void(D9_GEOMETRY_CALL *DeleteVertexArrays)(int32_t, const uint32_t *) = nullptr;
    void(D9_GEOMETRY_CALL *BindVertexArray)(uint32_t) = nullptr;
    void(D9_GEOMETRY_CALL *EnableVertexAttribArray)(uint32_t) = nullptr;
    void(D9_GEOMETRY_CALL *DisableVertexAttribArray)(uint32_t) = nullptr;
    void(D9_GEOMETRY_CALL *VertexAttribPointer)(uint32_t, int32_t, uint32_t, uint8_t, int32_t,
                                                const void *) = nullptr;
    void(D9_GEOMETRY_CALL *VertexAttribDivisor)(uint32_t, uint32_t) = nullptr;
    void(D9_GEOMETRY_CALL *DrawArrays)(uint32_t, int32_t, int32_t) = nullptr;
    void(D9_GEOMETRY_CALL *DrawElementsBaseVertex)(uint32_t, int32_t, uint32_t, const void *,
                                                   int32_t) = nullptr;
    void(D9_GEOMETRY_CALL *DrawElementsInstancedBaseVertex)(uint32_t, int32_t, uint32_t,
                                                            const void *, int32_t,
                                                            int32_t) = nullptr;

    void BindBuffer(uint32_t target, uint32_t id) {
        buffer.bind_buffer(target, id);
    }

    bool complete() const {
        return buffer.gen_buffers && buffer.delete_buffers && buffer.bind_buffer &&
               buffer.buffer_data && buffer.buffer_sub_data && buffer.fence_sync &&
               buffer.client_wait_sync && buffer.delete_sync && buffer.get_error &&
               GenVertexArrays && DeleteVertexArrays && BindVertexArray &&
               EnableVertexAttribArray && DisableVertexAttribArray && VertexAttribPointer &&
               VertexAttribDivisor && DrawArrays && DrawElementsBaseVertex &&
               DrawElementsInstancedBaseVertex;
    }
};
#undef D9_GEOMETRY_CALL

inline bool load_geometry_api(void *(*resolve)(void *, const char *), void *context,
                              GeometryApi &out, std::string &error) {
    GeometryApi api;
    if (!resolve) {
        error = "null GL geometry resolver";
        return false;
    }
#define D9_LOAD(field, symbol)                                                                     \
    api.field = reinterpret_cast<decltype(api.field)>(resolve(context, "gl" symbol));              \
    if (!api.field) {                                                                              \
        error = "missing gl" symbol;                                                               \
        return false;                                                                              \
    }
    D9_LOAD(buffer.gen_buffers, "GenBuffers")
    D9_LOAD(buffer.delete_buffers, "DeleteBuffers")
    D9_LOAD(buffer.bind_buffer, "BindBuffer")
    D9_LOAD(buffer.buffer_data, "BufferData")
    D9_LOAD(buffer.buffer_sub_data, "BufferSubData")
    D9_LOAD(buffer.fence_sync, "FenceSync")
    D9_LOAD(buffer.client_wait_sync, "ClientWaitSync")
    D9_LOAD(buffer.delete_sync, "DeleteSync")
    D9_LOAD(buffer.get_error, "GetError")
    D9_LOAD(GenVertexArrays, "GenVertexArrays")
    D9_LOAD(DeleteVertexArrays, "DeleteVertexArrays")
    D9_LOAD(BindVertexArray, "BindVertexArray")
    D9_LOAD(EnableVertexAttribArray, "EnableVertexAttribArray")
    D9_LOAD(DisableVertexAttribArray, "DisableVertexAttribArray")
    D9_LOAD(VertexAttribPointer, "VertexAttribPointer")
    D9_LOAD(VertexAttribDivisor, "VertexAttribDivisor")
    D9_LOAD(DrawArrays, "DrawArrays")
    D9_LOAD(DrawElementsBaseVertex, "DrawElementsBaseVertex")
    D9_LOAD(DrawElementsInstancedBaseVertex, "DrawElementsInstancedBaseVertex")
#undef D9_LOAD
    out = api;
    error.clear();
    return true;
}

enum class GeometryDeviceStatus {
    ok,
    wrong_context,
    not_ready,
    already_initialized,
    missing_entrypoint,
    allocation_failed,
    arena_failed,
    vao_failed,
    prepare_failed,
    submission_failed,
    driver_error,
    faulted,
};

struct GeometryDeviceResult {
    GeometryDeviceStatus status = GeometryDeviceStatus::ok;
    BoundGeometryResult preparation{};
    ArenaDrawResult draw{};
    uint32_t gl_error = 0;
};

// Per-context owner of VAO, arena and generation cache. No prepared slices
// escape draw(), so eviction/release/reset cannot invalidate an externally
// held plan. Caller installs program, uniforms, framebuffer and draw state,
// synchronizes guest buffers and provides an owner-checked resource lookup.
// All methods serialized on the owning device thread; current() must verify
// the exact context (and thread, where applicable). Never fall back to WGPU
// after a possible GL submission. Explicit shutdown before destroying context;
// abandon_context only AFTER irreversible context loss/destruction.
class GeometryDevice {
  public:
    using Current = bool (*)(void *);
    GeometryDevice(GeometryApi api, Current current, void *context)
        : api_(api), current_(current), context_(context) {}
    GeometryDevice(const GeometryDevice &) = delete;
    GeometryDevice &operator=(const GeometryDevice &) = delete;

    GeometryDeviceResult initialize(size_t bytes, size_t alignment, size_t max_entries) {
        using Status = GeometryDeviceStatus;
        if (!is_current())
            return {Status::wrong_context};
        if (arena_ || vao_)
            return {Status::already_initialized};
        if (!api_.complete())
            return {Status::missing_entrypoint};
        if (!max_entries)
            return {Status::allocation_failed};
        try {
            arena_ = std::make_unique<GlBufferArena>(api_.buffer, bytes, alignment);
            cache_ = std::make_unique<BufferGenerationCache>(*arena_, max_entries);
        } catch (const std::bad_alloc &) {
            abandon_context();
            return {Status::allocation_failed};
        }
        const auto result = arena_->initialize();
        if (result.status != BufferArenaStatus::ok) {
            abandon_context(); // arena initialization already rolls back its buffer
            return {Status::arena_failed, {}, {result}, result.gl_error};
        }
        api_.GenVertexArrays(1, &vao_);
        const auto e = api_.buffer.get_error();
        if (!vao_ || e) {
            shutdown();
            return {Status::vao_failed, {}, {}, e};
        }
        return {};
    }

    template <class Device, class Lookup, class Input>
    GeometryDeviceResult draw(const Device &device, Lookup lookup, const BoundDrawRequest &request,
                              const Input *inputs, size_t count) {
        using Status = GeometryDeviceStatus;
        if (!is_current())
            return {Status::wrong_context};
        if (!arena_ || !cache_ || !vao_)
            return {Status::not_ready};
        if (faulted_)
            return {Status::faulted};
        if (auto e = api_.buffer.get_error()) {
            faulted_ = true;
            return {Status::driver_error, {}, {}, e};
        }
        GeometryDeviceResult result;
        BoundGeometry plan;
        uint32_t capacity_retries = 0;
        for (;;) {
            result.preparation =
                prepare_bound_geometry(device, lookup, request, inputs, count, cache_.get(), plan);
            if (result.preparation.status == BoundGeometryStatus::ok)
                break;
            const auto arena_status = result.preparation.arena.status;
            const bool capacity_pressure =
                result.preparation.status == BoundGeometryStatus::upload_failed &&
                (arena_status == BufferArenaStatus::retained_capacity ||
                 arena_status == BufferArenaStatus::pending_gpu_use);
            if (!capacity_pressure || capacity_retries >= 4) {
                result.status = Status::prepare_failed;
                result.gl_error = result.preparation.arena.gl_error;
                // A GL error warrants an explicit reset rather than guessing state.
                faulted_ = result.gl_error != 0;
                return result;
            }
            // Preparation has not submitted a draw, so retiring the cache is
            // safe: retry the entire plan to avoid evicting an input already
            // resolved by this same draw. The arena preserves in-flight slices
            // behind its fences and waits again on the next attempt if needed.
            const auto cleared = cache_->clear();
            if (cleared.status != BufferArenaStatus::ok) {
                result.status = Status::arena_failed;
                result.draw.arena = cleared;
                result.gl_error = cleared.gl_error;
                faulted_ = result.gl_error != 0;
                return result;
            }
            ++capacity_retries;
        }
        result.draw = submit_bound_geometry(api_, *arena_, plan, vao_, draw_state_);
        result.gl_error = api_.buffer.get_error();
        if (result.gl_error) {
            faulted_ = true;
            result.status = Status::driver_error;
        } else if (result.draw.arena.status != BufferArenaStatus::ok ||
                   (result.draw.submission != DrawSubmissionResult::submitted &&
                    result.draw.submission != DrawSubmissionResult::empty)) {
            result.status = Status::submission_failed;
        }
        return result;
    }

    template <class Device, class Input>
    GeometryDeviceResult draw_inline(const Device &device, const InlineDrawRequest &request,
                                     const uint8_t *vertices, size_t vertex_bytes,
                                     const uint8_t *indices, size_t index_bytes,
                                     const Input *inputs, size_t count) {
        using Status = GeometryDeviceStatus;
        if (!is_current())
            return {Status::wrong_context};
        if (!arena_ || !cache_ || !vao_)
            return {Status::not_ready};
        if (faulted_)
            return {Status::faulted};
        if (auto e = api_.buffer.get_error()) {
            faulted_ = true;
            return {Status::driver_error, {}, {}, e};
        }

        GeometryDeviceResult result;
        BoundGeometry plan;
        result.preparation = prepare_inline_geometry(device, request, vertices, vertex_bytes,
                                                     indices, index_bytes, inputs, count, plan);
        if (result.preparation.status != BoundGeometryStatus::ok) {
            result.status = Status::prepare_failed;
            return result;
        }
        if (!plan.primitive.count)
            return result;

        const auto staged =
            request.indexed
                ? stage_draw_indexed_primitive_up(
                      *arena_, request.type, request.min_vertex, request.num_vertices,
                      request.primitive_count, indices, request.index_format, index_bytes, vertices,
                      request.stride, vertex_bytes, index_scratch_)
                : stage_draw_primitive_up(*arena_, request.type, request.primitive_count, vertices,
                                          request.stride, vertex_bytes);
        if (staged.status != UpDrawStatus::ok) {
            result.status = Status::prepare_failed;
            if (staged.status == UpDrawStatus::arena_error) {
                result.preparation = {BoundGeometryStatus::upload_failed,
                                      {staged.arena_status, staged.gl_error}};
                result.draw.arena = {staged.arena_status, staged.gl_error};
                result.gl_error = staged.gl_error;
            } else {
                result.preparation = {request.indexed ? BoundGeometryStatus::invalid_index
                                                      : BoundGeometryStatus::invalid_stream};
            }
            return result;
        }

        const bool uses_stream_zero = plan.shader.vertices.count != 0;
        if (uses_stream_zero) {
            plan.streams[0] = staged.vertex_slice;
        } else {
            result.draw.arena = arena_->retire(staged.vertex_slice);
            if (result.draw.arena.status != BufferArenaStatus::ok) {
                if (request.indexed)
                    arena_->retire(staged.index_slice);
                result.status = Status::prepare_failed;
                result.preparation = {BoundGeometryStatus::upload_failed, result.draw.arena};
                return result;
            }
        }
        if (request.indexed) {
            plan.index = staged.index_range;
            plan.index_slice = staged.index_slice;
        }
        plan.uploaded = true;
        result.draw = submit_bound_geometry(api_, *arena_, plan, vao_, draw_state_);
        if (request.indexed) {
            const auto retired = arena_->retire(plan.index_slice);
            if (result.draw.arena.status == BufferArenaStatus::ok &&
                retired.status != BufferArenaStatus::ok)
                result.draw.arena = retired;
        }
        if (uses_stream_zero) {
            const auto retired = arena_->retire(plan.streams[0]);
            if (result.draw.arena.status == BufferArenaStatus::ok &&
                retired.status != BufferArenaStatus::ok)
                result.draw.arena = retired;
        }
        result.gl_error = api_.buffer.get_error();
        if (result.gl_error) {
            faulted_ = true;
            result.status = Status::driver_error;
        } else if (result.draw.arena.status != BufferArenaStatus::ok ||
                   (result.draw.submission != DrawSubmissionResult::submitted &&
                    result.draw.submission != DrawSubmissionResult::empty)) {
            result.status = Status::submission_failed;
        }
        return result;
    }

    // Final COM release: an ID which never reached this cache is harmless.
    // Resource deletion while a previous draw is GPU-live retires its slice;
    // the arena fences it before reuse, not at every release.
    BufferArenaResult release_resource(uint32_t id) {
        if (!is_current() || !cache_ || !id)
            return {BufferArenaStatus::invalid_request};
        return cache_->contains(id) ? cache_->release(id) : BufferArenaResult{};
    }

    GeometryDeviceResult clear_resources() {
        using Status = GeometryDeviceStatus;
        if (!is_current())
            return {Status::wrong_context};
        if (!cache_)
            return {Status::not_ready};
        GeometryDeviceResult result;
        const auto cleared = cache_->clear();
        if (cleared.status != BufferArenaStatus::ok) {
            result.status = Status::arena_failed;
            result.draw.arena = cleared;
            result.gl_error = cleared.gl_error;
        }
        return result;
    }

    BufferArenaResult evict_resource(uint32_t id) {
        if (!is_current() || !cache_ || !id)
            return {BufferArenaStatus::invalid_request};
        return cache_->contains(id) ? cache_->evict(id) : BufferArenaResult{};
    }

    GeometryDeviceResult shutdown() {
        using Status = GeometryDeviceStatus;
        if (!is_current())
            return {Status::wrong_context};
        GeometryDeviceResult result;
        if (cache_) {
            const auto cleared = cache_->clear();
            if (cleared.status != BufferArenaStatus::ok) {
                result.status = Status::arena_failed;
                result.draw.arena = cleared;
            }
        }
        // Destroy VAO first, then storage. Even after an error, no stale
        // CPU-side cache or VAO state may be reused on reinitialization.
        if (vao_) {
            api_.DeleteVertexArrays(1, &vao_);
            result.gl_error = api_.buffer.get_error();
            if (result.gl_error)
                result.status = Status::driver_error;
        }
        if (arena_) {
            const auto stopped = arena_->shutdown();
            if (result.status == Status::ok && stopped.status != BufferArenaStatus::ok) {
                result.status = Status::arena_failed;
                result.draw.arena = stopped;
                result.gl_error = stopped.gl_error;
            }
        }
        abandon_context();
        return result;
    }

    // No GL entry points are called. Only safe when the context's objects
    // have already ceased to exist (or no objects were created).
    void abandon_context() {
        cache_.reset();
        arena_.reset();
        vao_ = 0;
        draw_state_ = {};
        faulted_ = false;
    }

    bool ready() const {
        return arena_ && cache_ && vao_ && !faulted_;
    }
    size_t cached_resources() const {
        return cache_ ? cache_->size() : 0;
    }

  private:
    bool is_current() const {
        return current_ && current_(context_);
    }
    GeometryApi api_;
    Current current_;
    void *context_;
    std::unique_ptr<GlBufferArena> arena_;
    std::unique_ptr<BufferGenerationCache> cache_;
    std::vector<uint8_t> index_scratch_;
    uint32_t vao_ = 0;
    DrawSubmissionState draw_state_{};
    bool faulted_ = false;
};

} // namespace d3d9_gl
