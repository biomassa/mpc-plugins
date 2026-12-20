// common/instance_slot.h: the lowest free number is handed out and given back (review PS-14 / MPE-7)
#include "../instance_slot.h"
#include <cstdio>
#include <memory>

int main()
{
    int fail = 0;
    std::atomic<uint64_t> used{0};
    auto a = std::make_unique<islot::Slot>(); auto b = std::make_unique<islot::Slot>();
    const int na = a->take(used), nb = b->take(used);
    if (na != 0 || nb != 1) { std::printf("FAIL: first two numbers %d %d\n", na, nb); ++fail; }
    a.reset();   // the first instance is removed; the second keeps the library loaded
    islot::Slot c;
    const int nc = c.take(used);
    if (nc != 0) { std::printf("FAIL: the freed number is used again (got %d)\n", nc); ++fail; }
    islot::Slot d;
    if (d.take(used) != 2) { std::printf("FAIL: the next number\n"); ++fail; }
    std::printf(fail ? "instance_slot: %d FAILED\n" : "instance_slot: all tests passed\n", fail);
    return fail ? 1 : 0;
}
