#include <switch.h>

#include "x86.h"
#include "fixture_layout.h"
#include "platform/os.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    uint32_t r[8];
    uint32_t eflags;
    uint16_t fpu_cw, fpu_sw, fpu_tag;
    uint32_t fpu_top;
    double st0;
    uint32_t escape_addr;
} DiffState;

const char *diff_run(uint32_t addr, DiffState *s, uint32_t fs_base);
void diff_set_hooks_ever(uint8_t value);
uint32_t harness_header_selftest(void);
uint32_t harness_header_failure(uint32_t i);
uint32_t harness_header_check_count(void);

static FILE *report;
static unsigned failures;

#define LOG(...)                                                                                   \
    do {                                                                                           \
        printf(__VA_ARGS__);                                                                       \
        if (report) {                                                                              \
            fprintf(report, __VA_ARGS__);                                                          \
            fflush(report);                                                                        \
        }                                                                                          \
        consoleUpdate(NULL);                                                                       \
    } while (0)

static void check(const char *label, bool pass) {
    LOG("%s %s\n", pass ? "PASS" : "FAIL", label);
    failures += !pass;
}

// The desktop randomized harness's 4 GiB mapping is not used by this probe.
void *os_vm_reserve(size_t bytes) {
    LOG("FAIL unexpected harness reserve of %zu bytes\n", bytes);
    return NULL;
}

static void fixture(bool ordinary, uint32_t out) {
    const uint32_t esp = GUEST_STACK_TOP - 0x1000;
    const uint32_t a[] = {0x3fc00000, 0x40000000, 0xc0800000, 0x00000000};
    const uint32_t b[] = {0x40200000, 0x40800000, 0x3f800000, 0xbf800000};
    const uint32_t expected[] = {0x40800000, 0x40c00000, 0xc0400000, 0xbf800000};
    memset(g_mem + out, 0xa5, 80);
    memset(g_mem + esp - 256, 0, 512);
    memcpy(g_mem + out + 16, a, sizeof a);
    memcpy(g_mem + out + 32, b, sizeof b);
    wr32(out + 8, FIXTURE_HELPER);
    wr32(esp, 0x0deac000u);
    wr32(esp + 4, out);
    DiffState cpu = {0};
    cpu.r[R_ESP] = esp;
    cpu.r[R_EBP] = 0x13572468u;
    cpu.r[R_EBX] = 0x24681357u;
    cpu.r[R_ESI] = 0xfedcba98u;
    cpu.r[R_EDI] = 0x87654321u;
    cpu.eflags = 2;
    cpu.fpu_cw = 0x037f;
    diff_set_hooks_ever(ordinary);
    LOG("fixture mode=%s out=%08x\n", ordinary ? "ordinary" : "specialized", out);
    const char *escape = diff_run(FIXTURE_ENTRY, &cpu, GUEST_TEB_BASE);
    if (escape) {
        LOG("FAIL guest escape=%s addr=%08x\n", escape, cpu.escape_addr);
        ++failures;
        return;
    }
    LOG("eax=%08x esp=%08x eflags=%08x x87=%08x\n", cpu.r[R_EAX], cpu.r[R_ESP], cpu.eflags,
        rd32(out + 64));
    check("direct and indirect CALL / EAX", cpu.r[R_EAX] == 19);
    check("stdcall RET 4 / ESP", cpu.r[R_ESP] == esp + 8);
    check("callee-saved registers", cpu.r[R_EBP] == 0x13572468u && cpu.r[R_EBX] == 0x24681357u &&
                                        cpu.r[R_ESI] == 0xfedcba98u && cpu.r[R_EDI] == 0x87654321u);
    check("unaligned guest store and neighbor bytes",
          rd32(out + 1) == 19 && rd8(out) == 0xa5 && rd8(out + 5) == 0xa5);
    check("SSE packed arithmetic", memcmp(g_mem + out + 48, expected, sizeof expected) == 0);
    check("x87 arithmetic and stack",
          rd32(out + 64) == expected[0] && cpu.fpu_tag == 0xffff && cpu.fpu_top == 0);
    check("guest ZF", (cpu.eflags & 0x40u) != 0);
    check("return sentinel unchanged", rd32(esp) == 0x0deac000u);
}

static void memory_sample(const char *stage) {
    u64 total = 0, used = 0;
    Result a = svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    Result b = svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    LOG("memory %s total=%" PRIu64 " used=%" PRIu64 " rc=%08x/%08x\n", stage, (uint64_t)total,
        (uint64_t)used, (unsigned)a, (unsigned)b);
}

// Diagnostic only: a successful allocation is not a successful guest ABI run.
static const size_t DIAG_PAGE = 4096;
static const size_t DIAG_MIB = 1024 * 1024;

static bool diagnostic_words(uint8_t *p, size_t bytes, uint32_t seed, bool write) {
    bool ok = true;
    for (size_t off = 0; off < bytes; off += DIAG_PAGE) {
        volatile uint32_t *first = (volatile uint32_t *)(p + off);
        volatile uint32_t *last = (volatile uint32_t *)(p + off + DIAG_PAGE - 4);
        const uint32_t marker = seed ^ (uint32_t)(off / DIAG_PAGE);
        if (write) {
            *first = marker;
            *last = ~marker;
        } else {
            ok &= *first == marker && *last == ~marker;
        }
    }
    return ok;
}

static bool diagnostic_selftest(void) {
    uint32_t fixture[2 * 4096 / 4 + 2] = {0};
    uint8_t *p = (uint8_t *)(fixture + 1);
    fixture[0] = 0x12345678;
    fixture[sizeof fixture / sizeof fixture[0] - 1] = 0x87654321;
    diagnostic_words(p, 2 * DIAG_PAGE, 0x12300000, true);
    bool ok = diagnostic_words(p, 2 * DIAG_PAGE, 0x12300000, false);
    fixture[2 * DIAG_PAGE / 4] ^= 1;
    return ok && !diagnostic_words(p, 2 * DIAG_PAGE, 0x12300000, false) &&
           fixture[0] == 0x12345678 &&
           fixture[sizeof fixture / sizeof fixture[0] - 1] == 0x87654321;
}

static void diagnostic_single(const char *label, size_t bytes, bool zeroed) {
    LOG("diag attempt=%s request_bytes=%zu allocator=%s\n", label, bytes,
        zeroed ? "calloc" : "malloc");
    errno = 0;
    uint8_t *p = zeroed ? calloc(1, bytes) : malloc(bytes);
    const int error = errno;
    if (!p) {
        LOG("diag result=%s allocated=0 errno=%d\n", label, error);
        return;
    }
    const size_t sampled = bytes & ~(DIAG_PAGE - 1);
    diagnostic_words(p, sampled, 0xa6100000, true);
    const bool ok = diagnostic_words(p, sampled, 0xa6100000, false);
    LOG("diag result=%s allocated=1 page_readback=%d pages=%zu errno=%d\n", label,
        ok, sampled / DIAG_PAGE, error);
    check("diagnostic page readback", ok);
    free(p);
}

static void diagnostic_split(void) {
    const size_t bytes = 1024 * DIAG_MIB;
    LOG("diag attempt=guard-split request_bytes=%zu blocks=2 allocator=malloc\n", bytes);
    errno = 0;
    uint8_t *a = malloc(bytes);
    const int error_a = errno;
    errno = 0;
    uint8_t *b = a ? malloc(bytes) : NULL;
    const int error_b = errno;
    if (a && b) {
        diagnostic_words(a, bytes, 0xa7100000, true);
        diagnostic_words(b, bytes, 0xb7100000, true);
        const bool ok = diagnostic_words(a, bytes, 0xa7100000, false) &&
                        diagnostic_words(b, bytes, 0xb7100000, false);
        LOG("diag result=guard-split allocated=2 page_readback=%d pages=%zu\n", ok,
            2 * bytes / DIAG_PAGE);
        check("diagnostic split blocks independent", ok);
    } else {
        LOG("diag result=guard-split allocated=%d errno=%d/%d\n", a != NULL, error_a, error_b);
    }
    free(b);
    free(a);
}

static void diagnose_flat_failure(uint8_t *guard, size_t guard_bytes) {
    const size_t two_gib = 2048 * DIAG_MIB;
    LOG("diagnostic begin (original allocation failure retained)\n");
    const bool selftest = diagnostic_selftest();
    check("diagnostic marker selftest", selftest);
    if (!selftest) {
        free(guard);
        return;
    }
    if (guard) {
        diagnostic_single("guard-1536m", 1536 * DIAG_MIB, false);
        diagnostic_single("guard-below-2g", two_gib - 65536, false);
        diagnostic_single("guard-exact-2g", two_gib, false);
        diagnostic_single("guard-padded-2g", two_gib + DIAG_PAGE - 1, false);
        diagnostic_split();
        volatile uint8_t *sample = guard;
        check("diagnostic headroom witness survived",
              sample[0] == 0x37 && sample[guard_bytes - 1] == 0x91);
    }
    free(guard);
    memory_sample("diagnostic-witness-released");
    diagnostic_single("alone-padded-2g-malloc", two_gib + DIAG_PAGE - 1, false);
    diagnostic_single("alone-padded-2g-calloc", two_gib + DIAG_PAGE - 1, true);
    memory_sample("diagnostic-released");
    LOG("diagnostic end; no reduced or split arena used for guest code\n");
}

static void exercise_flat_arena(void) {
    enum { PAGE = 4096 };
    const size_t arena_bytes = GUEST_SIZE;
    const size_t guard_bytes = GUEST_SIZE > 0x10000000u ? 512ull * 1024 * 1024 : 0;
    uint8_t *guard = NULL;
    memory_sample("before-allocations");
    if (guard_bytes) {
        LOG("allocating independent headroom witness bytes=%zu\n", guard_bytes);
        guard = malloc(guard_bytes);
        check("512MiB simultaneous allocator headroom witness", guard != NULL);
        if (!guard)
            return;
        volatile uint8_t *sample = guard;
        sample[0] = 0x37;
        sample[guard_bytes - 1] = 0x91;
        memory_sample("headroom-witness");
    }
    LOG("allocating flat zeroed arena bytes=%zu alignment=%d\n", arena_bytes, PAGE);
    errno = 0;
    uint8_t *raw = calloc(1, arena_bytes + PAGE - 1);
    const int allocation_error = errno;
    check("flat fixture arena allocation", raw != NULL);
    if (!raw) {
        LOG("flat allocation errno=%d request_bytes=%zu\n", allocation_error,
            arena_bytes + PAGE - 1);
        if (guard_bytes)
            diagnose_flat_failure(guard, guard_bytes);
        else
            free(guard);
        return;
    }
    g_mem = (uint8_t *)(((uintptr_t)raw + PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    check("page-aligned arena", ((uintptr_t)g_mem & (PAGE - 1)) == 0);
    memory_sample("arena-allocated");
    if (guard_bytes) {
        LOG("checking first and last word of every arena page\n");
        bool zero = true, readback = true;
        for (size_t off = 0; off < arena_bytes; off += PAGE) {
            volatile uint32_t *first = (volatile uint32_t *)(g_mem + off);
            volatile uint32_t *last = (volatile uint32_t *)(g_mem + off + PAGE - 4);
            uint32_t marker = UINT32_C(0xa5010000) ^ (uint32_t)(off / PAGE);
            zero &= *first == 0 && *last == 0;
            *first = marker;
            *last = ~marker;
        }
        for (size_t off = 0; off < arena_bytes; off += PAGE) {
            volatile uint32_t *first = (volatile uint32_t *)(g_mem + off);
            volatile uint32_t *last = (volatile uint32_t *)(g_mem + off + PAGE - 4);
            uint32_t marker = UINT32_C(0xa5010000) ^ (uint32_t)(off / PAGE);
            readback &= *first == marker && *last == ~marker;
            *first = 0;
            *last = 0;
        }
        check("all pages sampled zero after calloc", zero);
        check("all pages sampled independent writable", readback);
        LOG("pages_sampled=%zu\n", arena_bytes / PAGE);
    }
    uint32_t n = harness_header_selftest();
    LOG("header checks=%u failures=%u\n", harness_header_check_count(), n);
    for (uint32_t i = 0; i < n; ++i)
        LOG("header failure index=%u\n", harness_header_failure(i));
    check("existing x86 helper selftests", n == 0);
    fixture(false, GUEST_HEAP_BASE + 0x1000u);
    fixture(true, GUEST_HEAP_BASE + 0x1000u);
    if (guard_bytes) {
        fixture(false, GUEST_SIZE - PAGE);
        fixture(true, GUEST_SIZE - PAGE);
        fixture(false, GUEST_SIZE - PAGE - 2);
        fixture(true, GUEST_SIZE - PAGE - 2);
        volatile uint8_t *sample = guard;
        check("independent headroom witness survived arena use",
              sample[0] == 0x37 && sample[guard_bytes - 1] == 0x91);
    }
    free(raw);
    g_mem = NULL;
    free(guard);
    LOG("arena and headroom witness released\n");
    memory_sample("released");
}

int main(void) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    mkdir("sdmc:/switch/recomp-probe", 0700);
    report = fopen(GUEST_SIZE == 0x80000000u ? "sdmc:/switch/recomp-probe/abi-flat2g-v3-latest.txt"
                                             : "sdmc:/switch/recomp-probe/abi-latest.txt",
                   "w");
    LOG("recomp AOT ABI probe v3 applet_type=%d pointer_bits=%zu guest_bytes=%" PRIu64
        " heap_base=%08x heap_end=%08x hos_version=%08x loader_override=%d override_bytes=%" PRIu64
        "\n",
        (int)appletGetAppletType(), sizeof(void *) * 8, (uint64_t)GUEST_SIZE,
        (unsigned)GUEST_HEAP_BASE, (unsigned)GUEST_HEAP_END, (unsigned)hosversionGet(),
        envHasHeapOverride(),
        envHasHeapOverride() ? (uint64_t)envGetHeapOverrideSize() : UINT64_C(0));
    check("report opened", report != NULL);
    bool skipped = false;
    if (appletGetAppletType() != AppletType_Application &&
        appletGetAppletType() != AppletType_SystemApplication) {
        LOG("SKIP application mode required\n");
        skipped = true;
    } else {
        _Static_assert(sizeof(void *) == 8, "ARM64 host required");
        _Static_assert(GUEST_SIZE == 0x10000000u || GUEST_SIZE == 0x80000000u,
                       "only validated fixture layouts are supported");
        exercise_flat_arena();
    }
    LOG("result=%s failures=%u\n", skipped ? "SKIP" : failures ? "FAIL" : "PASS", failures);
    if (report) {
        fclose(report);
        report = NULL;
    }
    LOG("Press PLUS to exit.\n");
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return skipped ? 2 : failures ? 1 : 0;
}
