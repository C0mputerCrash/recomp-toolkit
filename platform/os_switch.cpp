#include "os.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace {
constexpr size_t page = 4096;
constexpr size_t overhead = page - 1 + sizeof(void *);
// devkitA64 newlib's allocator rounds request + 0x17 down to a 16-byte
// boundary and rejects internal sizes above INT32_MAX. Keep a margin.
constexpr size_t max_request = 0x7fffffffu - 0x40;
} // namespace

extern "C" {

void *os_vm_reserve(size_t bytes) {
    if (!bytes || bytes > max_request - overhead) {
        errno = bytes ? ENOMEM : EINVAL;
        return nullptr;
    }
    void *raw = malloc(bytes + overhead);
    if (!raw)
        return nullptr;
    auto *base = reinterpret_cast<unsigned char *>((reinterpret_cast<uintptr_t>(raw) + overhead) &
                                                   ~uintptr_t(page - 1));
    memcpy(base - sizeof raw, &raw, sizeof raw);
    memset(base, 0, bytes);
    return base;
}

void *os_vm_reserve_at(void *, size_t) {
    errno = ENOTSUP;
    return nullptr;
}

void os_vm_release(void *p, size_t) {
    if (!p)
        return;
    void *raw;
    memcpy(&raw, static_cast<unsigned char *>(p) - sizeof raw, sizeof raw);
    free(raw);
}

const char *os_platform_name(void) {
    return "switch";
}
}
