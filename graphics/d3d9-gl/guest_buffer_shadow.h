#pragma once

#include "native_device.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace d3d9_gl {

// Small callback table shared with the guest-memory layer. This deliberately
// mirrors only memory operations; it has no Rust/CXX or runtime-header types.
struct NativeGuestMemory {
    void *context = nullptr;
    std::uint32_t (*validate)(void *, std::uint32_t, std::uint32_t) = nullptr;
    std::uint32_t (*read)(void *, std::uint32_t, std::uint8_t *, std::uint32_t) = nullptr;
    std::uint32_t (*write)(void *, std::uint32_t, const std::uint8_t *, std::uint32_t) = nullptr;
    std::uint32_t (*allocate)(void *, std::uint32_t, std::uint32_t) = nullptr;
    std::uint32_t (*free)(void *, std::uint32_t, std::uint64_t) = nullptr;
    std::uint64_t (*generation)(void *) = nullptr;
};

enum class NativeGuestBufferStatus : std::uint8_t {
    ok,
    invalid_request,
    invalid_memory,
    stale_generation,
    out_of_memory,
    invalid_resource,
};

struct NativeGuestBufferResult {
    NativeGuestBufferStatus status = NativeGuestBufferStatus::ok;
    std::uint32_t pointer = 0;
    explicit operator bool() const {
        return status == NativeGuestBufferStatus::ok;
    }
};

class NativeGuestBufferBudget {
  private:
    friend class NativeGuestBuffer;
    bool generation_valid_ = false;
    std::uint64_t generation_ = 0;
    std::uint64_t retained_bytes_ = 0;
};

// Guest-visible staging for one native CPU-shadow vertex or index buffer.
// Calls are serialized by the owning D3D9 COM resource.
class NativeGuestBuffer {
  public:
    NativeGuestBufferResult lock(CpuShadowResources &resources, std::uint32_t resource_id,
                                 NativeGuestBufferBudget &budget, const NativeGuestMemory &memory,
                                 std::uint32_t offset, std::uint32_t size, std::uint32_t flags,
                                 std::uint32_t guest_output_pointer);
    NativeGuestBufferStatus sync(CpuShadowResources &resources, std::uint32_t resource_id,
                                 const NativeGuestMemory &memory);
    NativeGuestBufferStatus unlock(CpuShadowResources &resources, std::uint32_t resource_id,
                                   NativeGuestBufferBudget &budget,
                                   const NativeGuestMemory &memory);
    NativeGuestBufferStatus release(NativeGuestBufferBudget &budget,
                                    const NativeGuestMemory &memory);

    bool locked() const {
        return lock_count_ != 0;
    }
    bool sync_pending() const {
        return active_ && writable_;
    }
    std::uint32_t staging_address() const {
        return staging_address_;
    }

  private:
    NativeGuestBufferStatus release_staging(NativeGuestBufferBudget &budget,
                                            const NativeGuestMemory &memory);
    NativeGuestBufferStatus copy_staging_to_shadow(CpuShadowResources &resources,
                                                   std::uint32_t resource_id,
                                                   const NativeGuestMemory &memory);

    std::uint32_t staging_address_ = 0;
    // The staging memory holds size_ bytes of the buffer, starting at base_.
    std::uint32_t base_ = 0;
    std::uint32_t size_ = 0;
    std::uint64_t generation_ = 0;
    std::uint64_t shadow_stamp_ = 0;
    std::uint32_t lock_count_ = 0;
    bool retain_ = false;
    bool active_ = false;
    bool synchronized_ = false;
    bool writable_ = false;
    // Set once the whole buffer did not fit into guest memory.
    bool ranged_ = false;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> writable_ranges_;
    std::vector<std::uint8_t> scratch_;
};

} // namespace d3d9_gl
