#pragma once
#include <cstdint>

struct ProfileTimingInterval {
    uint64_t elapsed_ns;
    uint64_t interval_ns;
    uint64_t samples;
    uint64_t attributed;
    uint64_t idle;
    uint64_t filtered;
};

struct ProfileTiming {
    uint64_t started_ns = 0;
    uint64_t previous_ns = 0;
    uint64_t previous_attributed = 0;
    uint64_t previous_idle = 0;
    uint64_t previous_filtered = 0;

    void start(uint64_t now_ns) {
        started_ns = previous_ns = now_ns;
        previous_attributed = previous_idle = previous_filtered = 0;
    }

    ProfileTimingInterval snapshot(uint64_t now_ns, uint64_t attributed, uint64_t idle,
                                   uint64_t filtered) {
        ProfileTimingInterval result{
            now_ns - started_ns,  now_ns - previous_ns,        0, attributed - previous_attributed,
            idle - previous_idle, filtered - previous_filtered};
        result.samples = result.attributed + result.idle + result.filtered;
        previous_ns = now_ns;
        previous_attributed = attributed;
        previous_idle = idle;
        previous_filtered = filtered;
        return result;
    }
};
