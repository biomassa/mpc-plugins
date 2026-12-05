// cv_wake.h: a wake-up counter for scalaCV's sender thread (from metaMPC's src/cv_direct.cc, same author).
//
// MIT licence, see LICENSE in the repository root.
//
// post() from any thread, the audio thread included (it never blocks or allocates); one waiting thread.
// wait_until() takes all posts at once. Linux: a futex, woken only when the count was 0. macOS (host tests): a
// dispatch semaphore.
#pragma once

#include <atomic>
#include <chrono>
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#else
#include <climits>
#include <ctime>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace scv {

class Wake {
public:
#ifdef __APPLE__
    Wake() : sem_(dispatch_semaphore_create(0)) {}
    ~Wake() { dispatch_release(sem_); }
    void post() { dispatch_semaphore_signal(sem_); }
    // true: woken by post(); false: the time came first
    bool wait_until(std::chrono::steady_clock::time_point t)
    {
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t - std::chrono::steady_clock::now()).count();
        if (dispatch_semaphore_wait(sem_, dispatch_time(DISPATCH_TIME_NOW, ns > 0 ? ns : 0)) != 0) return false;
        while (dispatch_semaphore_wait(sem_, DISPATCH_TIME_NOW) == 0) {}   // take the other posts too
        return true;
    }
#else
    Wake() {}
    ~Wake() {}
    void post()
    {
        if (n_.fetch_add(1, std::memory_order_release) == 0)
            syscall(SYS_futex, reinterpret_cast<int*>(&n_), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    }
    bool wait_until(std::chrono::steady_clock::time_point t)
    {
        for (;;) {
            if (n_.exchange(0, std::memory_order_acquire) > 0) return true;
            auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t - std::chrono::steady_clock::now()).count();
            if (ns <= 0) return false;
            timespec ts{(time_t)(ns / 1000000000), (long)(ns % 1000000000)};
            // sleeps only while the count is still 0; the timeout is relative (CLOCK_MONOTONIC)
            syscall(SYS_futex, reinterpret_cast<int*>(&n_), FUTEX_WAIT_PRIVATE, 0, &ts, nullptr, 0);
        }
    }
#endif
    Wake(const Wake&) = delete;
    Wake& operator=(const Wake&) = delete;

private:
#ifdef __APPLE__
    dispatch_semaphore_t sem_;
#else
    std::atomic<int> n_{0};
#endif
};

} // namespace scv
