// common/seq_bus.h: a bus left locked by a dead writer works again after open() (review C-7)
#define SEQBUS_NAME "/blackdingus-seqbus-test-c7"
#include "../seq_bus.h"
#include <cstdio>

int main()
{
    int fail = 0;
    shm_unlink(SEQBUS_NAME);
    seqbus::Bus* a = seqbus::open();
    if (!a) { std::printf("FAIL: open\n"); return 1; }
    seqbus::Cmd c{};
    if (!seqbus::post(a, c)) { std::printf("FAIL: first post\n"); ++fail; }
    a->lock.fetch_add(1);   // a writer dies between its two stores
    if (seqbus::post(a, c)) { std::printf("FAIL: post with the lock held\n"); ++fail; }
    seqbus::unmap(a);       // the app ends; the segment stays
    seqbus::Bus* b = seqbus::open();   // the app starts again
    uint32_t serial = 0;
    if (!b || !seqbus::post(b, c, &serial)) { std::printf("FAIL: C-7: post after a restart (lock %u)\n", b ? b->lock.load() : 0u); ++fail; }
    seqbus::Cmd r{};
    if (b && !seqbus::readCmd(b, r, serial)) { std::printf("FAIL: C-7: read after a restart\n"); ++fail; }
    seqbus::unmap(b);
    shm_unlink(SEQBUS_NAME);
    std::printf(fail ? "seq_bus: %d FAILED\n" : "seq_bus: all tests passed\n", fail);
    return fail ? 1 : 0;
}
