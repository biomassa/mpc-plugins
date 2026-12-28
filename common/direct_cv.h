// direct_cv.h - Direct CV (user 2026-12-28): a CV Out target gets a new value after every audio block, not every 10 ms.
//
// SPDX-License-Identifier: MIT
//
// The MPC updates its CV jacks once per audio block (measured on the MPC One G2: every 2.9 ms at 128 samples), and takes
// CV values finer than 1/1000. Pacer lets the thread that sends the modulation sleep until its next 10 ms tick or, while a
// CV Out target is in use (on), until the next audio block.
#pragma once
#include <atomic>
#include <chrono>
#include <cmath>
#include "rt_util.h"

namespace dcv {

constexpr float kStep = 0.0002f;   // 1 mV at the jack (0..1 = 0..5 V)
// too small a change to send (last < 0: nothing sent yet); 0 and 1 always go out
inline bool tooSmall(float v, float last) { return last >= 0.0f && std::fabs(v - last) < kStep && v != 0.0f && v != 1.0f; }

class Pacer
{
public:
    std::atomic<bool> on{false};   // a CV Out target is in use (set by the sending thread)
    // the end of process() (audio thread: no lock, no allocation; at most one post is open)
    void block() { if (on.load(std::memory_order_acquire) && !posted_.exchange(true, std::memory_order_acq_rel)) wake_.post(); }
    void post() { wake_.post(); }   // any thread: wake the sending thread now
    void sleepMs(int ms) { wake_.waitMs(ms); posted_.store(false, std::memory_order_release); }
    // the sending thread: sleeps until the next tick (true) or an earlier wake (false)
    bool waitTick(int tickMs)
    {
        using clock = std::chrono::steady_clock;
        if (next_ == clock::time_point()) next_ = clock::now() + std::chrono::milliseconds(tickMs);
        const auto left = std::chrono::duration_cast<std::chrono::microseconds>(next_ - clock::now()).count();
        if (left > 0) sleepMs((int)((left + 999) / 1000));
        if (clock::now() < next_) return false;
        next_ = clock::now() + std::chrono::milliseconds(tickMs);
        return true;
    }
    bool posted() const { return posted_.load(); }   // tests

private:
    rt::Wakeup wake_;
    std::atomic<bool> posted_{false};
    std::chrono::steady_clock::time_point next_{};
};
struct BlockEnd { Pacer& p; ~BlockEnd() { p.block(); } };   // at the top of process(): block() at every way out

}  // namespace dcv
