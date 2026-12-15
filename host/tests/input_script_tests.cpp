#include "../input_script.h"
#include <cstdio>

int main() {
    HostInputScript script;
    std::string error;
    int presses = 0, releases = 0, keys = 0;
    auto deliver = [&](const HostScriptStep &s) {
        if (s.op == HOST_SCRIPT_CLICK) {
            if (s.down)
                ++presses;
            else
                ++releases;
        } else if (s.op == HOST_SCRIPT_KEY)
            ++keys;
    };
    auto require = [](bool ok, const char *message) {
        if (!ok)
            fprintf(stderr, "%s\n", message);
        return ok;
    };
    if (!require(script.parse("wait 100\nclick left 20 30\nwait 200\nkey ESCAPE down\n", error),
                 "parse"))
        return 1;
    script.tick(1000, 0, 50, deliver);
    script.tick(1100, 1, 50, deliver);
    // A pinned clock's stall breaker can advance without any present.
    script.tick(5000, 1, 50, deliver);
    if (!require(presses == 1 && releases == 0 && keys == 0,
                 "clock polls must not release a click"))
        return 1;
    script.tick(5100, 5, 50, deliver);
    script.tick(5299, 6, 50, deliver);
    if (!require(releases == 1 && keys == 0, "wait after delayed release must be retained"))
        return 1;
    script.tick(5300, 7, 50, deliver);
    if (!require(keys == 1 && script.finished(), "complete after wait"))
        return 1;
    if (!require(!script.parse("expect textures>0\n", error), "reject unsupported operations"))
        return 1;
    if (!require(!script.parse("key NONEXISTENT down\n", error), "reject malformed input"))
        return 1;
    // Unsigned clocks and present counters may wrap.
    if (!script.parse("click left 1 2\n", error))
        return 1;
    script.tick(0xfffffff0u, 0xfffffffeu, 50, deliver);
    script.tick(100, 1, 50, deliver);
    if (!require(!script.finished(), "four presents across wrap"))
        return 1;
    script.tick(101, 2, 50, deliver);
    if (!require(script.finished(), "release across wrap"))
        return 1;
    // Windows-generated scripts must parse like LF scripts.
    presses = releases = keys = 0;
    if (!require(script.parse("wait 100\r\n# comment\r\n\r\nkey F5 down\r\nkey F5 up\r\n", error),
                 "CRLF input script"))
        return 1;
    script.tick(1000, 0, 50, deliver);
    script.tick(1099, 1, 50, deliver);
    if (!require(keys == 0, "CRLF wait retained"))
        return 1;
    script.tick(1100, 2, 50, deliver);
    script.tick(1101, 3, 50, deliver);
    if (!require(keys == 2 && script.finished(), "CRLF key steps delivered"))
        return 1;
    if (!require(!script.parse("wait 999999999999999999999999\nkey F5 down\n", error),
                 "reject overflowing decimal duration"))
        return 1;
    if (!require(
            !script.parse("wait 2000000000\nwait 2000000000\nwait 300000000\nkey F5 down\n", error),
            "reject cumulative clock overflow"))
        return 1;
    const char *visual = "probe 0 0 17 34 51 3\nprobe 1 0 68 85 102 3\n"
                         "probe 2 0 119 136 153 3\nclick left 20 30\nwait 100\nkey F5 down\n";
    if (!require(!script.parse(visual, error), "window host rejects visual gates") ||
        !require(!script.parse("probe 0 0 1 2 3\n", error, true), "reject weak gate") ||
        !require(script.parse(visual, error, true), "parse visual gate"))
        return 1;
    presses = releases = keys = 0;
    uint32_t match[3] = {0xff112233, 0xff445566, 0xff778899};
    uint32_t wrong[3] = {0xff112233, 0xff445566, 0xff000000};
    script.tick(1000, 0, 50, deliver, 100);
    script.observe(match, 3, 1, 12);
    script.tick(2000, 1, 50, deliver, 200);
    script.observe(wrong, 3, 1, 12);
    script.observe(match, 3, 1, 12);
    script.tick(3000, 3, 50, deliver, 300);
    if (!require(presses == 0 && script.awaiting_pixels(), "mismatch resets confirmation"))
        return 1;
    script.observe(match, 3, 1, 12);
    script.tick(4000, 4, 50, deliver, 400);
    script.tick(4001, 5, 50, deliver, 401);
    if (!require(presses == 1 && !script.awaiting_pixels(), "two fresh matches unlock click"))
        return 1;
    script.tick(4002, 9, 50, deliver, 402);
    script.tick(4100, 10, 50, deliver, 500);
    if (!require(releases == 1 && keys == 0, "relative wait after visual gate retained"))
        return 1;
    script.tick(4101, 11, 50, deliver, 501);
    if (!require(keys == 1 && script.finished(), "visual script completes"))
        return 1;
    // An invalid observation between two matching captures cannot satisfy
    // the two-consecutive-valid-frames rule.
    for (int bad_pitch : {-1, 0, 8, 12}) {
        if (!script.parse(visual, error, true))
            return 1;
        presses = 0;
        script.tick(1000, 0, 50, deliver, 10);
        script.observe(match, 3, 1, 12);
        script.observe(bad_pitch == 12 ? nullptr : match, 3, 1, bad_pitch);
        script.observe(match, 3, 1, 12);
        script.tick(1100, 2, 50, deliver, 110);
        if (!require(script.awaiting_pixels() && presses == 0,
                     "invalid observation resets consecutive confirmation"))
            return 1;
        script.observe(match, 3, 1, 12);
        script.tick(1150, 3, 50, deliver, 160);
        script.tick(1151, 4, 50, deliver, 161);
        if (!require(!script.awaiting_pixels() && presses == 1, "fresh valid pair unlocks gate"))
            return 1;
    }
    if (!script.parse(visual, error, true))
        return 1;
    presses = 0;
    script.tick(0, 0, 50, deliver, 10);
    script.tick(0, 0, 50, deliver, 300010);
    if (!require(script.failed() && presses == 0, "wall timeout with pinned clock and no frames"))
        return 1;
    if (!require(!script.completed_visual_gate(), "timeout never completes a gate"))
        return 1;
    const std::string bounded = std::string("gatetimeout 5000\n") + visual;
    if (!script.parse(bounded.c_str(), error, true))
        return 1;
    script.tick(0, 0, 50, deliver, 10);
    script.tick(0, 0, 50, deliver, 5009);
    if (!require(!script.failed(), "gatetimeout not yet reached"))
        return 1;
    script.tick(0, 0, 50, deliver, 5010);
    if (!require(script.failed(), "gatetimeout bounds the following gate"))
        return 1;
    if (!require(!script.parse("gatetimeout -1\n", error) &&
                     !script.parse("gatetimeout 3600001\n", error),
                 "reject out-of-range gatetimeout"))
        return 1;
    const char *terminal = "probe 0 0 17 34 51 3\nprobe 1 0 68 85 102 3\n"
                           "probe 2 0 119 136 153 3\n";
    if (!require(script.parse(terminal, error, true) && script.ends_with_visual_gate(),
                 "terminal visual gate parses") ||
        !require(!script.completed_visual_gate(), "unobserved gate not complete"))
        return 1;
    script.tick(0, 0, 50, deliver, 10);
    script.observe(match, 3, 1, 12);
    script.tick(0, 1, 50, deliver, 20);
    if (!require(!script.completed_visual_gate(), "single observation not complete"))
        return 1;
    script.observe(match, 3, 1, 12);
    script.tick(0, 2, 50, deliver, 30);
    if (!require(script.completed_visual_gate(), "terminal gate completes after two observations"))
        return 1;
    std::string early_quit = std::string("quit\n") + terminal;
    if (!require(script.parse(early_quit.c_str(), error, true), "early quit fixture parses"))
        return 1;
    script.tick(0, 0, 50, deliver, 10);
    if (!require(!script.completed_visual_gate(), "early quit cannot certify terminal gate"))
        return 1;
    if (!require(script.parse("key F5 down\n", error) && !script.ends_with_visual_gate(),
                 "ordinary script is not terminal gate"))
        return 1;
    puts("input script tests passed");
}
