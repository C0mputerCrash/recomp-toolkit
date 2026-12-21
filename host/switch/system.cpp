#include "system.h"

#include <switch.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include "../../platform/os.h"
#include "../audio.h"

namespace {
// IPC layout from retronx-team/sys-clk, common/include/sysclk/ipc.h.
// The Beer-Ware License notice from that project is in docs/sys-clk-ipc-license.txt.
constexpr u32 kApiVersion = 4;
constexpr u32 kGetApi = 0, kSetOverride = 8;
constexpr u32 kCpu = 0, kGpu = 1;
struct Override {
    u32 module, hz;
};
Service service{};
bool connected = false, force_docked = false, no_oc = false, profiling = false;
std::atomic<bool> effective_docked{false};
std::atomic<u32> measured_cpu{0}, measured_gpu{0}, measured_mem{0};
std::atomic<unsigned> presents{0};
std::atomic<bool> boost{false};
uint64_t boost_started = 0;
uint64_t clock_check_due = 0;
std::atomic<bool> dirty{true}, stopping{false};
std::atomic<bool> exit_requested{false}, exit_locked{false};
std::atomic<unsigned> changed{0};
AppletHookCookie hook{};
void (*log_line)(const char *, ...) = nullptr;

bool flag(const char *dir, const char *name) {
    char path[512];
    if (std::snprintf(path, sizeof path, "%s/%s", dir, name) >= int(sizeof path))
        return false;
    struct stat st{};
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}
bool setting_enabled(const char *name, const char *dir, const char *flag_name) {
    if (const char *value = os_getenv(name))
        return value[0] == '1' && value[1] == '\0';
    return flag(dir, flag_name);
}
void mode_hook(AppletHookType type, void *) {
    if (type == AppletHookType_OnExitRequest)
        exit_requested.store(true, std::memory_order_release);
    if (type == AppletHookType_OnOperationMode || type == AppletHookType_OnPerformanceMode)
        dirty.store(true, std::memory_order_release);
}
Result set_override(Service *s, u32 module, u32 hz) {
    const Override value{module, hz};
    return serviceDispatchIn(s, kSetOverride, value);
}
void clock_rates() {
    if (!log_line)
        return;
    u32 cpu = 0, gpu = 0, mem = 0;
    Result a = MAKERESULT(Module_Libnx, LibnxError_NotInitialized), b = a, c = a;
    if (hosversionAtLeast(8, 0, 0)) {
        if (R_SUCCEEDED(clkrstInitialize())) {
            const PcvModuleId ids[] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
            u32 *values[] = {&cpu, &gpu, &mem};
            Result *results[] = {&a, &b, &c};
            for (unsigned i = 0; i < 3; ++i) {
                ClkrstSession session{};
                *results[i] = clkrstOpenSession(&session, ids[i], 3);
                if (R_SUCCEEDED(*results[i])) {
                    *results[i] = clkrstGetClockRate(&session, values[i]);
                    clkrstCloseSession(&session);
                }
            }
            clkrstExit();
        }
    } else if (R_SUCCEEDED(pcvInitialize())) {
        a = pcvGetClockRate(PcvModule_CpuBus, &cpu);
        b = pcvGetClockRate(PcvModule_GPU, &gpu);
        c = pcvGetClockRate(PcvModule_EMC, &mem);
        pcvExit();
    }
    measured_cpu.store(cpu);
    measured_gpu.store(gpu);
    measured_mem.store(mem);
    log_line("[switch] clocks measured cpu=%u gpu=%u mem=%u Hz rc=%08x/%08x/%08x", cpu, gpu, mem,
             unsigned(a), unsigned(b), unsigned(c));
}
void apply_mode() {
    if (stopping.load(std::memory_order_acquire))
        return;
    bool real = appletGetOperationMode() == AppletOperationMode_Console;
    effective_docked = real || force_docked;
    log_line("[switch] operation mode: real=%s effective=%s%s", real ? "docked" : "handheld",
             effective_docked ? "docked" : "handheld", force_docked ? " (force-docked.flag)" : "");
    if (no_oc) {
        log_line("[switch] clocks: disabled by no-oc.flag");
    } else if (connected) {
        const u32 rates[] = {1785000000u, effective_docked ? 768000000u : 460800000u, 1600000000u};
        for (u32 module = 0; module < 3; ++module) {
            Result rc = set_override(&service, module, rates[module]);
            if (R_SUCCEEDED(rc)) {
                changed.fetch_or(1u << module, std::memory_order_release);
                if (stopping.load(std::memory_order_acquire)) {
                    set_override(&service, module, 0);
                    return;
                }
            } else {
                log_line("[switch] sys-clk override module=%u failed rc=%08x", module,
                         unsigned(rc));
            }
        }
        log_line("[switch] clocks: sys-clk cpu=1785MHz gpu=%u Hz mem=1600MHz applied_mask=%u",
                 effective_docked ? 768000000u : 460800000u, changed.load());
    } else {
        log_line("[switch] clocks: sys-clk unavailable, fallback=%s",
                 boost ? "cpu-boost-on-load" : "standard");
    }
    clock_rates();
    // sys-clk applies overrides asynchronously. Read the rates again after
    // its next polling cycle so the log also shows the effective clocks.
    clock_check_due = connected && changed.load(std::memory_order_acquire)
                          ? os_monotonic_ns() + 2000000000ull
                          : 0;
}
} // namespace

void switch_system_init(const char *dir, void (*log)(const char *, ...)) {
    log_line = log;
    force_docked = setting_enabled("RECOMP_FORCE_DOCKED", dir, "force-docked.flag");
    no_oc = setting_enabled("RECOMP_NO_OC", dir, "no-oc.flag");
    profiling = setting_enabled("RECOMP_CPU_PROFILE", dir, "cpu-profile.flag");
    if (!no_oc) {
        Result rc = smGetService(&service, "sys:clk");
        if (R_SUCCEEDED(rc)) {
            u32 version = 0;
            rc = serviceDispatchOut(&service, kGetApi, version);
            connected = R_SUCCEEDED(rc) && version == kApiVersion;
            log_line("[switch] sys-clk api=%u rc=%08x supported=%d", version, unsigned(rc),
                     connected);
            if (!connected)
                serviceClose(&service);
        }
        if (!connected) {
            boost = R_SUCCEEDED(appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad));
            boost_started = os_monotonic_ns();
        }
    }
    log_line("[switch] cpu-profile=%d force-docked=%d no-oc=%d", profiling, force_docked, no_oc);
    appletHook(&hook, mode_hook, nullptr);
    exit_locked.store(R_SUCCEEDED(appletLockExit()), std::memory_order_release);
    switch_system_poll();
}
void switch_system_poll() {
    if (dirty.exchange(false, std::memory_order_acq_rel))
        apply_mode();
    if (clock_check_due && os_monotonic_ns() >= clock_check_due) {
        clock_check_due = 0;
        clock_rates();
    }
    if (boost.load(std::memory_order_acquire) && boost_started &&
        os_monotonic_ns() - boost_started >= 300000000000ull &&
        boost.exchange(false, std::memory_order_acq_rel)) {
        Result rc = appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
        log_line("[switch] load boost ended at 300s timeout rc=%08x", unsigned(rc));
    }
}
bool switch_system_docked() {
    return effective_docked;
}
bool switch_system_profile_enabled() {
    return profiling;
}
bool switch_system_exit_requested() {
    return exit_requested.load(std::memory_order_acquire);
}
void switch_system_profile_status() {
    // sys-clk applies overrides asynchronously; the rate read at apply time can predate them.
    clock_rates();
    log_line("[cpu-profile] docked=%d forced=%d override_mask=%u measured_hz=%u/%u/%u",
             int(effective_docked.load()), int(force_docked), changed.load(), measured_cpu.load(),
             measured_gpu.load(), measured_mem.load());
}
void switch_system_first_present() {
    // On the recorded run the menu first appeared at approximately frame 1200.
    // This bounded fallback is an estimate until a reliable menu signal exists.
    if (presents.fetch_add(1, std::memory_order_relaxed) + 1 != 1200)
        return;
    if (boost.exchange(false, std::memory_order_acq_rel)) {
        Result rc = appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
        log_line("[switch] load boost ended at frame 1200 estimate rc=%08x", unsigned(rc));
    }
}
void switch_system_shutdown() {
    if (stopping.exchange(true, std::memory_order_acq_rel))
        return;
    host_audio_request_stop();
    unsigned mask = changed.exchange(0, std::memory_order_acq_rel);
    if (connected && mask) {
        // Use an independent session so the watchdog does not wait on the main thread.
        Service cleanup{};
        Result rc = smGetService(&cleanup, "sys:clk");
        if (R_SUCCEEDED(rc)) {
            for (u32 module = 0; module < 3; ++module) {
                if (mask & (1u << module)) {
                    Result reset = set_override(&cleanup, module, 0);
                    log_line("[switch] reset clock module=%u rc=%08x", module, unsigned(reset));
                }
            }
            serviceClose(&cleanup);
        } else {
            log_line("[switch] clock reset connection failed rc=%08x", unsigned(rc));
        }
    }
    if (boost.exchange(false, std::memory_order_acq_rel))
        appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    if (exit_locked.exchange(false, std::memory_order_acq_rel))
        appletUnlockExit();
    log_line("[switch] shutdown: clock cleanup complete");
}
