#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace switch_host_probe {

constexpr size_t page_bytes = 4096;

enum class PageOp { zero, stamp, verify };

// Every complete page receives distinct first/last words. This tests sampled
// page independence, not all bytes or all possible guest addresses.
inline bool pages(void *memory, size_t bytes, uint32_t seed, PageOp op) {
    if (!memory || !bytes || bytes % page_bytes || bytes / page_bytes > UINT32_MAX)
        return false;
    auto *p = static_cast<uint8_t *>(memory);
    bool ok = true;
    for (size_t offset = 0; offset < bytes; offset += page_bytes) {
        uint32_t first = seed ^ uint32_t(offset / page_bytes), last = ~first;
        if (op == PageOp::stamp) {
            memcpy(p + offset, &first, sizeof first);
            memcpy(p + offset + page_bytes - sizeof last, &last, sizeof last);
        } else {
            uint32_t a, b;
            memcpy(&a, p + offset, sizeof a);
            memcpy(&b, p + offset + page_bytes - sizeof b, sizeof b);
            if (op == PageOp::zero)
                first = last = 0;
            ok &= a == first && b == last;
        }
    }
    return ok;
}

inline bool page_selftest() {
    uint8_t fixture[2 * page_bytes + 2]{};
    auto *p = fixture + 1;
    fixture[0] = 0x37;
    fixture[sizeof fixture - 1] = 0x91;
    constexpr uint32_t seed = 0xa6100000;
    if (!pages(p, 2 * page_bytes, seed, PageOp::zero) ||
        !pages(p, 2 * page_bytes, seed, PageOp::stamp) ||
        !pages(p, 2 * page_bytes, seed, PageOp::verify) ||
        pages(p, 2 * page_bytes, seed + 1, PageOp::verify))
        return false;
    p[2 * page_bytes - 1] ^= 1;
    if (pages(p, 2 * page_bytes, seed, PageOp::verify))
        return false;
    return !pages(p, page_bytes - 1, seed, PageOp::stamp) &&
           !pages(nullptr, page_bytes, seed, PageOp::stamp) &&
           fixture[0] == 0x37 && fixture[sizeof fixture - 1] == 0x91;
}

} // namespace switch_host_probe
