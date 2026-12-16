#pragma once

#include "guest_buffer_shadow.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace d3d9_gl {

enum class NativeGuestTextureStatus : std::uint8_t {
    ok,
    invalid_request,
    invalid_memory,
    stale_generation,
    out_of_memory,
    invalid_resource,
    unsupported_format,
    already_locked,
    not_locked,
};

// Rectangle/box in texels, D3DLOCKED_RECT/D3DBOX style: right/bottom/back are
// exclusive. A rect request uses front = 0 and back = 1.
struct NativeTextureBox {
    std::int32_t left = 0, top = 0, right = 0, bottom = 0, front = 0, back = 1;
};

struct NativeGuestTextureLock {
    NativeGuestTextureStatus status = NativeGuestTextureStatus::ok;
    std::uint32_t pointer = 0;
    std::uint32_t pitch = 0;
    std::uint32_t slice_pitch = 0;
    explicit operator bool() const {
        return status == NativeGuestTextureStatus::ok;
    }
};

class NativeGuestTextureBudget {
  private:
    friend class NativeGuestTexture;
    bool generation_valid_ = false;
    std::uint64_t generation_ = 0;
    std::uint64_t retained_bytes_ = 0;
};

// Guest-visible staging for one native CPU-shadow 2D, cube or volume texture
// or surface. One lock per face/level may be open at a time, matching D3D9.
// Staging holds the whole subresource so the returned pitches are the shadow's
// tight layout. Calls are serialized by the owning D3D9 COM resource.
class NativeGuestTexture {
  public:
    // LockRect writes D3DLOCKED_RECT {INT Pitch; void *pBits} (8 bytes) and
    // LockBox writes D3DLOCKED_BOX {RowPitch, SlicePitch, pBits} (12 bytes) to
    // the guest output pointer. A null rect/box locks the whole subresource.
    NativeGuestTextureLock lock_rect(CpuShadowResources &resources, std::uint32_t resource_id,
                                     NativeGuestTextureBudget &budget,
                                     const NativeGuestMemory &memory, std::uint32_t face,
                                     std::uint32_t level, const NativeTextureBox *rect,
                                     std::uint32_t flags, std::uint32_t guest_output_pointer);
    NativeGuestTextureLock lock_box(CpuShadowResources &resources, std::uint32_t resource_id,
                                    NativeGuestTextureBudget &budget,
                                    const NativeGuestMemory &memory, std::uint32_t level,
                                    const NativeTextureBox *box, std::uint32_t flags,
                                    std::uint32_t guest_output_pointer);
    // Copies every open writable lock into the CPU shadow without closing it.
    NativeGuestTextureStatus sync(CpuShadowResources &resources, std::uint32_t resource_id,
                                  const NativeGuestMemory &memory);
    NativeGuestTextureStatus unlock(CpuShadowResources &resources, std::uint32_t resource_id,
                                    NativeGuestTextureBudget &budget,
                                    const NativeGuestMemory &memory, std::uint32_t face,
                                    std::uint32_t level);
    NativeGuestTextureStatus release(NativeGuestTextureBudget &budget,
                                     const NativeGuestMemory &memory);

    // AddDirtyRect/AddDirtyBox act on mip level 0 of the given face. A null
    // rect/box marks the whole level.
    NativeGuestTextureStatus add_dirty_rect(const CpuShadowResources &resources,
                                            std::uint32_t resource_id, std::uint32_t face,
                                            const NativeTextureBox *rect);
    NativeGuestTextureStatus add_dirty_box(const CpuShadowResources &resources,
                                           std::uint32_t resource_id, const NativeTextureBox *box);
    bool dirty_box(std::uint32_t face, std::uint32_t level, NativeTextureBox &out) const;
    void clear_dirty(std::uint32_t face, std::uint32_t level);
    // Records a write made outside this object (UpdateSurface/UpdateTexture).
    void note_external_write(std::uint32_t face, std::uint32_t level, const NativeTextureBox &box);
    // Count of shadow modifications made through this object, per subresource.
    std::uint64_t generation(std::uint32_t face, std::uint32_t level) const;

    bool locked(std::uint32_t face, std::uint32_t level) const;
    bool any_locked() const;
    bool sync_pending() const;
    std::uint32_t staging_address(std::uint32_t face, std::uint32_t level) const;

  private:
    struct Level {
        std::uint32_t staging_address = 0, staging_size = 0;
        std::uint64_t memory_generation = 0;
        bool retain = false, synchronized = false, locked = false, writable = false;
        std::uint64_t shadow_stamp = 0;
        std::uint32_t offset = 0, size = 0;
        NativeTextureBox lock_box{};
        bool dirty_valid = false;
        NativeTextureBox dirty{};
        std::uint64_t generation = 0;
    };

    static std::uint64_t key(std::uint32_t face, std::uint32_t level) {
        return (std::uint64_t(face) << 32) | level;
    }
    NativeGuestTextureLock lock(CpuShadowResources &resources, std::uint32_t resource_id,
                                NativeGuestTextureBudget &budget, const NativeGuestMemory &memory,
                                std::uint32_t face, std::uint32_t level,
                                const NativeTextureBox *region, bool volume, std::uint32_t flags,
                                std::uint32_t guest_output_pointer);
    NativeGuestTextureStatus commit(CpuShadowResources &resources, std::uint32_t resource_id,
                                    std::uint32_t face, std::uint32_t level, Level &state,
                                    const NativeGuestMemory &memory);
    NativeGuestTextureStatus release_level(Level &state, NativeGuestTextureBudget &budget,
                                           const NativeGuestMemory &memory);
    void add_dirty(Level &state, const NativeTextureBox &box);

    std::map<std::uint64_t, Level> levels_;
    std::vector<std::uint8_t> scratch_;
};

// UpdateSurface: copies a source rect from a system-memory subresource into a
// default-pool subresource of the same format. A null rect copies the whole
// source level. `source_locks` and `destination_locks` may be null when the
// caller has no staging object for that resource.
NativeGuestTextureStatus
native_update_surface(CpuShadowResources &resources, std::uint32_t source_id,
                      const NativeGuestTexture *source_locks, std::uint32_t source_face,
                      std::uint32_t source_level, const NativeTextureBox *source_rect,
                      std::uint32_t destination_id, NativeGuestTexture *destination_locks,
                      std::uint32_t destination_face, std::uint32_t destination_level,
                      std::int32_t destination_x, std::int32_t destination_y);

// UpdateTexture: copies all matching mip levels of a system-memory texture to a
// default-pool texture of the same kind and format. Validation completes before
// the first destination write.
NativeGuestTextureStatus native_update_texture(CpuShadowResources &resources,
                                               std::uint32_t source_id,
                                               const NativeGuestTexture *source_locks,
                                               std::uint32_t destination_id,
                                               NativeGuestTexture *destination_locks);

} // namespace d3d9_gl
