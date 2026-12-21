#pragma once

#ifdef __SWITCH__
#include <switch.h>
#include "scheduler_wake_epoch.h"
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
    SchedulerWakeEpoch wake_epoch_;
    UEvent poll_event_;
    bool poll_waiting_ = false;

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
        ueventCreate(&poll_event_, true);
    }
    SwitchSchedulerCondition(const SwitchSchedulerCondition &) = delete;
    SwitchSchedulerCondition &operator=(const SwitchSchedulerCondition &) = delete;

    void notify_all() {
        wake_epoch_.notify();
        mutexLock(&mutex_);
        if (waiters_)
            condvarWakeAll(&condition_);
        if (poll_waiting_)
            ueventSignal(&poll_event_);
        mutexUnlock(&mutex_);
    }

    template <class Rep, class Period>
    bool wait_event_for(std::mutex &scheduler, std::chrono::duration<Rep, Period> duration) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
        if (ns <= 0)
            return true;
        mutexLock(&mutex_);
        ueventClear(&poll_event_);
        poll_waiting_ = true;
        mutexUnlock(&mutex_);
        scheduler.unlock();
        const Result result = waitSingle(waiterForUEvent(&poll_event_), static_cast<u64>(ns));
        scheduler.lock();
        mutexLock(&mutex_);
        poll_waiting_ = false;
        mutexUnlock(&mutex_);
        return R_SUCCEEDED(result) || result == MAKERESULT(Module_Libnx, LibnxError_Timeout) ||
               result == KERNELRESULT(TimedOut);
    }

    // The main guest thread can avoid the kernel condition-variable wait.
    // The epoch preserves notifications arriving between unlock and sleep.
    template <class Rep, class Period>
    void wait_poll_for(std::mutex &scheduler, std::chrono::duration<Rep, Period> duration) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
        if (ns <= 0)
            return;
        wake_epoch_.wait(
            scheduler, static_cast<std::uint64_t>(ns),
            [] {
                return static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
            },
            [](std::uint64_t delay) { svcSleepThread(static_cast<s64>(delay)); });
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
