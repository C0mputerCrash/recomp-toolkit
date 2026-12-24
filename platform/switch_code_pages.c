#include "switch_code_pages.h"

#include <stdlib.h>
#include <string.h>
#include <switch.h>

enum {
    page_bytes = 4096,
    block_bytes = 2 * 1024 * 1024,
    read_pages = 4096,
    read_rounds = 8,
    svc_set_permission = 0x73,
    svc_map_code = 0x77,
    svc_unmap_code = 0x78
};

// Copies `size` bytes at `address` to `to` and maps them there instead of `from`.
// It runs on a page of its own, which stays where it is, and uses no memory but
// the stack while the program is unmapped.
uint32_t recomp_switch_swap_pages(uint64_t address, uint64_t size, uint64_t from, uint64_t to,
                                  uint32_t process, uint32_t permission);
__asm__(".pushsection .text.recomp_switch_swap_pages,\"ax\",%progbits\n"
        ".balign 4096\n"
        ".global recomp_switch_swap_pages\n"
        ".type recomp_switch_swap_pages,%function\n"
        "recomp_switch_swap_pages:\n"
        "  stp x29, x30, [sp, #-80]!\n"
        "  mov x29, sp\n"
        "  stp x19, x20, [sp, #16]\n"
        "  stp x21, x22, [sp, #32]\n"
        "  stp x23, x24, [sp, #48]\n"
        "  str x25, [sp, #64]\n"
        "  mov x19, x0\n"
        "  mov x20, x1\n"
        "  mov x21, x2\n"
        "  mov x22, x3\n"
        "  mov w23, w4\n"
        "  mov w24, w5\n"
        "  mov x9, x19\n"
        "  mov x10, x22\n"
        "  add x11, x19, x20\n"
        "1:\n"
        "  ldp q0, q1, [x9], #32\n"
        "  stp q0, q1, [x10], #32\n"
        "  cmp x9, x11\n"
        "  b.lo 1b\n"
        // Take the program's pages away. Refused, nothing has changed.
        "  mov w0, w23\n"
        "  mov x1, x19\n"
        "  mov x2, x21\n"
        "  mov x3, x20\n"
        "  svc #0x78\n"
        "  mov w25, w0\n"
        "  cbnz w0, 4f\n"
        // Map the copy.
        "  mov w0, w23\n"
        "  mov x1, x19\n"
        "  mov x2, x22\n"
        "  mov x3, x20\n"
        "  svc #0x77\n"
        "  mov w25, w0\n"
        "  cbnz w0, 3f\n"
        "  mov w0, w23\n"
        "  mov x1, x19\n"
        "  mov x2, x20\n"
        "  mov w3, w24\n"
        "  svc #0x73\n"
        "  mov w25, w0\n"
        "  cbz w0, 4f\n"
        "  mov w0, w23\n"
        "  mov x1, x19\n"
        "  mov x2, x22\n"
        "  mov x3, x20\n"
        "  svc #0x78\n"
        "  cbnz w0, 5f\n"
        // Put the former pages back.
        "3:\n"
        "  mov w0, w23\n"
        "  mov x1, x19\n"
        "  mov x2, x21\n"
        "  mov x3, x20\n"
        "  svc #0x77\n"
        "  cbnz w0, 5f\n"
        "  mov w0, w23\n"
        "  mov x1, x19\n"
        "  mov x2, x20\n"
        "  mov w3, w24\n"
        "  svc #0x73\n"
        "  cbnz w0, 5f\n"
        "4:\n"
        "  mov w0, w25\n"
        "  ldp x19, x20, [sp, #16]\n"
        "  ldp x21, x22, [sp, #32]\n"
        "  ldp x23, x24, [sp, #48]\n"
        "  ldr x25, [sp, #64]\n"
        "  ldp x29, x30, [sp], #80\n"
        "  ret\n"
        "5:\n"
        "  brk #0x73\n"
        "  .size recomp_switch_swap_pages, .-recomp_switch_swap_pages\n"
        ".balign 4096\n"
        ".popsection\n");

typedef struct Range {
    uint64_t offset, size;
    uint32_t permission;
    bool moved;
} Range;

extern const uint8_t _start[];
static Range g_ranges[4];
static uint64_t g_loaded, g_copy;

static uint32_t read_time(size_t text_bytes) {
    static volatile uint32_t zero;
    if (text_bytes < (size_t)read_pages * page_bytes)
        return 0;
    const volatile uint8_t *text = _start;
    const uint32_t none = zero;
    uint64_t begun = 0;
    uint32_t at = 0;
    for (uint32_t round = 0; round <= read_rounds; ++round) {
        if (round == 1)
            begun = armGetSystemTick();
        for (uint32_t n = 0; n < read_pages; ++n) {
            const uint32_t value = text[at * page_bytes + (at * 64 & (page_bytes - 1))];
            at = (at * 5 + 1 + (value & none)) & (read_pages - 1);
        }
    }
    const uint64_t spent = armTicksToNs(armGetSystemTick() - begun);
    return (uint32_t)(spent * 10 / (read_pages * read_rounds));
}

int switch_code_pages_enlarge(SwitchCodePages *report) {
    memset(report, 0, sizeof *report);
    const NroHeader *header = (const NroHeader *)(_start + sizeof(NroStart));
    const Handle process = envGetOwnProcessHandle();
    const uint64_t base = (uint64_t)_start;
    if (g_copy || header->magic != NROHEADER_MAGIC || process == INVALID_HANDLE ||
        !envIsSyscallHinted(svc_set_permission) || !envIsSyscallHinted(svc_map_code) ||
        !envIsSyscallHinted(svc_unmap_code))
        return 0;
    // The loader reads a program to the start of the heap and maps it from there.
    MemoryInfo memory;
    u32 unused;
    if (R_FAILED(report->result =
                     svcGetInfo(&g_loaded, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(report->result = svcQueryMemory(&memory, &unused, g_loaded)) ||
        memory.type != MemType_Heap || !(memory.attr & MemAttr_IsBorrowed))
        return 0;

    const NroSegment *segments = header->segments;
    const uint64_t own = (uint64_t)recomp_switch_swap_pages - base;
    const uint64_t data_bytes = ((uint64_t)segments[2].size + header->bss_size + page_bytes - 1) &
                                ~(uint64_t)(page_bytes - 1);
    if (segments[0].file_off || own % page_bytes || own + page_bytes >= segments[0].size)
        return 0;
    g_ranges[0] = (Range){0, own, Perm_Rx, false};
    g_ranges[1] = (Range){own + page_bytes, segments[0].size - own - page_bytes, Perm_Rx, false};
    g_ranges[2] = (Range){segments[1].file_off, segments[1].size, Perm_R, false};
    g_ranges[3] = (Range){segments[2].file_off, data_bytes, Perm_Rw, false};
    const uint64_t bytes = segments[2].file_off + data_bytes;

    report->read_before = read_time(segments[0].size);
    void *memory_block = malloc(bytes + block_bytes + 2 * page_bytes);
    if (!memory_block)
        return 0;
    const uint64_t first = (uint64_t)memory_block + page_bytes;
    g_copy = first + ((base - first) & (block_bytes - 1));
    const uint64_t begun = armGetSystemTick();
    for (size_t n = 0; n < sizeof g_ranges / sizeof *g_ranges; ++n) {
        const Range range = g_ranges[n];
        if (!range.size)
            continue;
        report->result =
            recomp_switch_swap_pages(base + range.offset, range.size, g_loaded + range.offset,
                                     g_copy + range.offset, process, range.permission);
        if (R_FAILED(report->result))
            break;
        g_ranges[n].moved = true;
        report->moved_bytes += range.size;
    }
    report->micros = (uint32_t)(armTicksToNs(armGetSystemTick() - begun) / 1000);
    if (!report->moved_bytes) {
        free(memory_block);
        g_copy = 0;
        return 0;
    }
    report->read_after = read_time(segments[0].size);
    return 1;
}

// The loader unmaps the program from where it had put it, and gives up otherwise.
void userAppExit(void) {
    for (size_t n = 0; g_copy && n < sizeof g_ranges / sizeof *g_ranges; ++n) {
        const Range range = g_ranges[n];
        if (range.moved)
            recomp_switch_swap_pages((uint64_t)_start + range.offset, range.size,
                                     g_copy + range.offset, g_loaded + range.offset,
                                     envGetOwnProcessHandle(), range.permission);
    }
}
