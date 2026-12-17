# Switch runtime diagnostics

Place empty flag files next to the executable's gamefiles directory in the
resolved application directory (normally `sdmc:/switch/AD1404/`).
The startup log identifies the directory and effective settings.

- `cpu-profile.flag` enables frame timings and guest function sampling.
  The default frame interval is 120, configurable with
  `RECOMP_CPU_PROFILE_FRAMES`. Sampling uses a 5 ms period and reports
  the top 25 functions per frame interval. Function names encode guest entry
  addresses when symbols are available. Samples include time spent in host
  calls made by that function. Thread wall times can overlap, so the category
  totals need not equal the frame duration. Profile overhead must be measured
  on hardware.
- `force-docked.flag` requests the docked output size and clock policy even
  in handheld mode. SDL and the display driver determine the actual drawable
  size, which is logged on mode changes.
- `no-oc.flag` disables the sys-clk overrides and the fallback CPU boost.

For clock overrides, install the sys-clk Atmosphère sysmodule according to
its [installation instructions](https://github.com/retronx-team/sys-clk).
The optional Tesla overlay is useful for observing clocks. The host requests
1785 MHz CPU and 768 MHz docked or 460.8 MHz handheld GPU, with memory
unchanged. Without a compatible service it requests the system's FastLoad
CPU boost until frame 1200, an estimate of the first menu frame from the
recorded hardware run, or 300 seconds, whichever comes first. The requested clock is not a guarantee of
the measured clock. The log records both where available.

Simulating docked clocks in handheld mode can increase temperature and battery
use. An original V1 console may discharge even when connected to power.
Overrides are cleared on normal and watchdog exits. A crash or power loss can
leave sys-clk overrides active until a title change or restart.

For hardware validation, run to the menu, wait 60 seconds with profiling
enabled, then select Quit Game. Return the log and note whether hbmenu
appeared within five seconds. Repeat with the dock and clock flags as needed.
