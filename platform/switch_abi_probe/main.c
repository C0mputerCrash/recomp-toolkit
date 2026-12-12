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

// The desktop randomized harness's 4 GiB mapping is not used by this probe.
void *os_vm_reserve(size_t bytes) {
    LOG("FAIL unexpected harness reserve of %zu bytes\n", bytes);
    return NULL;
}

static void fixture(bool ordinary) {
    const uint32_t out = GUEST_HEAP_BASE + 0x1000;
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
    LOG("fixture mode=%s\n", ordinary ? "ordinary" : "specialized");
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

int main(void) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    mkdir("sdmc:/switch/recomp-probe", 0700);
    report = fopen("sdmc:/switch/recomp-probe/abi-latest.txt", "w");
    LOG("recomp AOT ABI probe v1 applet_type=%d pointer_bits=%zu\n", (int)appletGetAppletType(),
        sizeof(void *) * 8);
    check("report opened", report != NULL);
    bool skipped = false;
    if (appletGetAppletType() != AppletType_Application &&
        appletGetAppletType() != AppletType_SystemApplication) {
        LOG("SKIP application mode required\n");
        skipped = true;
    } else {
        _Static_assert(sizeof(void *) == 8, "ARM64 host required");
        _Static_assert(GUEST_SIZE == 0x10000000u, "fixture uses the default 256 MiB arena");
        // This is a bounded test allocation, not the full game arena.
        g_mem = calloc(1, GUEST_SIZE);
        check("256MiB fixture arena", g_mem != NULL);
        if (g_mem) {
            uint32_t n = harness_header_selftest();
            LOG("header checks=%u failures=%u\n", harness_header_check_count(), n);
            for (uint32_t i = 0; i < n; ++i)
                LOG("header failure index=%u\n", harness_header_failure(i));
            check("existing x86 helper selftests", n == 0);
            fixture(false);
            fixture(true);
            free(g_mem);
            g_mem = NULL;
        }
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
