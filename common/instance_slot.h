// The lowest free instance number, for names that must stay stable (review PS-14 / MPE-7): "percSeq", "percSeq 2", ...
// A number is given back when the instance is destroyed (a member: after the destructor body has closed the client).
// Before, the number only counted up while the library stayed loaded (another instance kept it loaded).
#pragma once
#include <atomic>
#include <cstdint>

namespace islot {

struct Slot
{
    std::atomic<uint64_t>* used = nullptr;
    int n = -1;
    // takes the lowest free number (0 = the first instance); more than 64 instances share number 63
    int take(std::atomic<uint64_t>& u)
    {
        uint64_t v = u.load();
        for (;;)
        {
            const int k = v == ~0ull ? 63 : __builtin_ctzll(~v);
            if (u.compare_exchange_weak(v, v | (1ull << k))) { used = &u; n = k; return k; }
        }
    }
    ~Slot() { if (used && n >= 0 && n < 63) used->fetch_and(~(1ull << n)); }
};

} // namespace islot
