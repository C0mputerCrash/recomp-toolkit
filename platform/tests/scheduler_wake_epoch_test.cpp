#include "../scheduler_wake_epoch.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

int main() {
    SchedulerWakeEpoch epoch;
    std::mutex mutex;
    std::uint64_t time = 0;
    std::vector<std::uint64_t> delays;
    mutex.lock();
    epoch.wait(mutex, 1000000, [&] { return time; }, [&](std::uint64_t delay) {
        std::lock_guard<std::mutex> lock(mutex);
        delays.push_back(delay);
        time += delay;
    });
    mutex.unlock();
    assert(time == 1000000);
    assert((delays == std::vector<std::uint64_t>{50000, 100000, 200000, 400000, 250000}));

    time = 0;
    unsigned sleeps = 0;
    mutex.lock();
    epoch.wait(mutex, 5000000, [&] { return time; }, [&](std::uint64_t delay) {
        std::lock_guard<std::mutex> lock(mutex);
        time += delay;
        ++sleeps;
        epoch.notify();
    });
    mutex.unlock();
    assert(sleeps == 1 && time == 50000);

    // A notifier takes the same scheduler lock, as in the real scheduler.
    for (unsigned i = 0; i < 100; ++i) {
        bool notified = false;
        mutex.lock();
        std::thread notifier([&] {
            std::lock_guard<std::mutex> lock(mutex);
            notified = true;
            epoch.notify();
        });
        epoch.wait(mutex, 1000000000, [] {
            return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        }, [&](std::uint64_t) { std::this_thread::yield(); });
        assert(notified);
        mutex.unlock();
        notifier.join();
    }
}
