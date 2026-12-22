#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>

// A notification counter for waits that release the scheduler lock. The
// caller holds that lock on entry and again on return.
class SchedulerWakeEpoch {
    std::atomic<std::uint64_t> epoch_{0};

  public:
    void notify() {
        epoch_.fetch_add(1, std::memory_order_release);
    }

    template <class Lock, class Now, class Sleep>
    void wait(Lock &scheduler, std::uint64_t duration, Now now, Sleep sleep) {
        const auto observed = epoch_.load(std::memory_order_acquire);
        const auto start = now();
        scheduler.unlock();
        std::uint64_t delay = 50000;
        while (epoch_.load(std::memory_order_acquire) == observed) {
            const auto elapsed = now() - start;
            if (elapsed >= duration)
                break;
            sleep(std::min(delay, duration - elapsed));
            delay = std::min<std::uint64_t>(delay * 2, 500000);
        }
        scheduler.lock();
    }
};
