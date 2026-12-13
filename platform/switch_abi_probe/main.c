#include <switch.h>

#include "x86.h"
#include "fixture_layout.h"
#include "platform/os.h"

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

static void os_arena_contract(void) {
    check("zero-size arena rejected", os_vm_reserve(0) == NULL);
    check("overflow-size arena rejected", os_vm_reserve(SIZE_MAX) == NULL);
    check("newlib single-request limit rejected", os_vm_reserve((size_t)0x80000000u) == NULL);
    void *p = os_vm_reserve(4097);
    check("small arena allocated", p != NULL);
    if (!p)
        return;
    uint8_t *b = p;
    check("small arena alignment and zeroing",
          ((uintptr_t)p & 4095u) == 0 && b[0] == 0 && b[4096] == 0);
    b[0] = 0x37;
    b[4096] = 0x91;
    void *fixed = os_vm_reserve_at(p, 4096);
    check("fixed request fails without changing existing region",
          fixed == NULL && b[0] == 0x37 && b[4096] == 0x91);
    os_vm_release(p, 4097);
    p = os_vm_reserve(4097);
    check("arena reallocation", p != NULL);
    if (p) {
        b = p;
        check("reallocated arena zero-filled", b[0] == 0 && b[4096] == 0);
        os_vm_release(p, 4097);
    }
    os_vm_release(NULL, 0);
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
    g_mem = os_vm_reserve(arena_bytes);
    check("OS flat fixture arena allocation", g_mem != NULL);
    if (!g_mem) {
        free(guard);
        return;
    }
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
        check("all pages sampled zero after OS reserve", zero);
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
    os_vm_release(g_mem, arena_bytes);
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
    report = fopen(GUEST_SIZE == 0x50000000u ? "sdmc:/switch/recomp-probe/abi-flat1280-latest.txt"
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
        _Static_assert(GUEST_SIZE == 0x10000000u || GUEST_SIZE == 0x50000000u,
                       "only validated fixture layouts are supported");
        os_arena_contract();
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
