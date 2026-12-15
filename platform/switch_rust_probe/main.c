#include <switch.h>

#include <inttypes.h>
#include <stdio.h>
#include <sys/stat.h>

uint32_t recomp_rust_probe_run(char *out, size_t cap);

static char text[8192];

int main(void) {
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/recomp-probe", 0777);
    FILE *report = fopen("sdmc:/switch/recomp-probe/rust-v1-latest.txt", "w");

    const uint64_t start = armGetSystemTick();
    const uint32_t failures = recomp_rust_probe_run(text, sizeof text);
    const uint64_t ns = armTicksToNs(armGetSystemTick() - start);

    printf("%s", text);
    printf("rust_probe elapsed_ns=%" PRIu64 " applet_type=%d\n", ns, (int)appletGetAppletType());
    printf("%s\nPress PLUS to exit.\n", failures ? "RESULT FAIL" : "RESULT PASS");
    if (report) {
        fprintf(report, "%s", text);
        fprintf(report, "rust_probe elapsed_ns=%" PRIu64 " applet_type=%d\n", ns,
                (int)appletGetAppletType());
        fprintf(report, "%s\n", failures ? "RESULT FAIL" : "RESULT PASS");
        fclose(report);
    }
    consoleUpdate(NULL);

    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return 0;
}
