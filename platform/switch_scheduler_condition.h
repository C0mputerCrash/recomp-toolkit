#pragma once

#ifdef __SWITCH__
#include <switch.h>
#include <chrono>
#include <cstdint>
#include <mutex>

// Use the Switch process-wide key directly. The scheduler mutex remains
// a standard mutex. The native mutex closes the gap between releasing the
// scheduler mutex and entering the native wait.
class SwitchSchedulerCondition {
    Mutex mutex_;
    CondVar condition_;
    unsigned waiters_ = 0;

    void wait_ns(std::mutex &scheduler, uint64_t timeout) {
        mutexLock(&mutex_);
        ++waiters_;
        scheduler.unlock();
        condvarWaitTimeout(&condition_, &mutex_, timeout);
        --waiters_;
        mutexUnlock(&mutex_);
        scheduler.lock();
    }

  public:
    SwitchSchedulerCondition() {
        mutexInit(&mutex_);
        condvarInit(&condition_);
    }
    SwitchSchedulerCondition(const SwitchSchedulerCondition &) = delete;
    SwitchSchedulerCondition &operator=(const SwitchSchedulerCondition &) = delete;

    void notify_all() {
        mutexLock(&mutex_);
        if (waiters_)
            condvarWakeAll(&condition_);
        mutexUnlock(&mutex_);
    }

    void wait(std::mutex &scheduler) {
        wait_ns(scheduler, UINT64_MAX);
    }

    template <class Rep, class Period>
    void wait_for(std::mutex &scheduler, std::chrono::duration<Rep, Period> duration) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
        if (ns > 0)
            wait_ns(scheduler, static_cast<uint64_t>(ns));
    }
};
#endif
