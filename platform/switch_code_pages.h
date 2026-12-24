#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SwitchCodePages {
    size_t moved_bytes;
    uint32_t result; // of the first refused system call
    uint32_t micros;
    // One byte read from each of 4096 pages of code in turn, in 0.1 ns.
    uint32_t read_before, read_after;
} SwitchCodePages;

/* The homebrew loader maps a program at a random 4 KiB address, so the kernel
 * can only use 4 KiB pages for it. This gives the same addresses a copy whose
 * position in memory suits 2 MiB blocks. No other thread may run program code
 * meanwhile. Returns whether anything moved; on failure all stays as it was. */
int switch_code_pages_enlarge(SwitchCodePages *report);

#ifdef __cplusplus
}
#endif
