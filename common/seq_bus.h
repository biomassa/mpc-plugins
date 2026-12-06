// seq_bus.h: the sequence bus between seqSwitch (writer) and our sequencers (followers: scalaSeq, percSeq, ...).
//
// MIT licence, see LICENSE in the repository root.
//
// All plugins run inside the MPC app. The bus is a small POSIX shared memory segment (/dev/shm is a tmpfs on the
// G2; common/live_in.h uses the same mechanism between driftLoop In and driftLoop). Not part of the SDK host contract.
//
// Commands (written by seqSwitch, the last one wins):
//   NOW    switch to sequence `seq` at once (the follower's next audio block)
//   AT     switch to `seq` when the song position reaches `ppq` (quarter notes); at once if the MPC is stopped
//   CANCEL drop a waiting AT command
// A command is published with a sequence lock: `lock` is odd while a writer fills the fields, and every published
// command has its own even `lock` value (its serial number). Readers never block: a torn read is retried next block.
//
// Followers: each follower instance takes a slot and writes a time stamp into it on every audio block; seqSwitch
// counts the slots with a recent time stamp.
//
// Threads: open / unmap / join / leave: constructor or a worker thread (system calls). post / readCmd / alive /
// Follow::block / count: any thread, the audio thread included (no allocation, no locks, no system calls).
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <ctime>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace seqbus {

constexpr uint32_t kMagic = 0x53515357u;   // 'SQSW'
constexpr uint32_t kVersion = 1;
constexpr int kSlots = 64;
constexpr int kSeqs = 32;
enum Kind : int32_t { kNone = 0, kNow = 1, kAt = 2, kCancel = 3 };

struct Bus
{
    std::atomic<uint32_t> magic, version;
    std::atomic<uint32_t> lock;        // even = stable; the even value is the serial number of the last command
    std::atomic<int32_t> kind, seq;    // seq 0..31
    std::atomic<double> ppq;           // kAt: the song position of the switch
    std::atomic<uint32_t> writer;      // id of the seqSwitch instance that wrote it
    std::atomic<uint32_t> slotTaken[kSlots];
    std::atomic<int64_t> aliveNs[kSlots];
};

struct Cmd
{
    int32_t kind = kNone, seq = 0;
    double ppq = 0;
    uint32_t writer = 0;
};

#ifndef SEQBUS_NAME
#define SEQBUS_NAME "/blackdingus-seqbus"
#endif

inline int64_t nowNs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

// Creates or maps the segment; nullptr on failure. The first instance (O_EXCL) fills it in; the others wait for it.
inline Bus* open()
{
    bool made = true;
    int fd = shm_open(SEQBUS_NAME, O_CREAT | O_EXCL | O_RDWR, 0666);
    if (fd < 0) { made = false; fd = shm_open(SEQBUS_NAME, O_RDWR, 0); }
    if (fd < 0) return nullptr;
    if (made && ftruncate(fd, (off_t)sizeof(Bus)) != 0) { ::close(fd); return nullptr; }
    struct stat st;
    for (int i = 0; !made && i < 200; ++i)   // another instance is making it: wait for the size (up to 1 s)
    {
        if (fstat(fd, &st) == 0 && (size_t)st.st_size >= sizeof(Bus)) break;
        usleep(5000);
    }
    if (!made && (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(Bus))) { ::close(fd); return nullptr; }
    void* p = mmap(nullptr, sizeof(Bus), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (p == MAP_FAILED) return nullptr;
    Bus* b = static_cast<Bus*>(p);   // a new segment is all zeros
    if (made)
    {
        b->version.store(kVersion);
        b->magic.store(kMagic, std::memory_order_release);
    }
    else
    {
        for (int i = 0; i < 200 && b->magic.load(std::memory_order_acquire) != kMagic; ++i) usleep(5000);
        if (b->magic.load(std::memory_order_acquire) != kMagic || b->version.load() != kVersion)
        {
            munmap(p, sizeof(Bus));
            return nullptr;
        }
    }
    return b;
}

inline void unmap(Bus* b)
{
    if (b) munmap(b, sizeof(Bus));
}

// Publishes a command; *serial = its serial number. false: another writer holds the lock (try again next block).
inline bool post(Bus* b, const Cmd& c, uint32_t* serial = nullptr)
{
    uint32_t s = b->lock.load(std::memory_order_relaxed);
    if ((s & 1) || !b->lock.compare_exchange_strong(s, s + 1, std::memory_order_acquire)) return false;
    b->kind.store(c.kind, std::memory_order_relaxed);
    b->seq.store(c.seq, std::memory_order_relaxed);
    b->ppq.store(c.ppq, std::memory_order_relaxed);
    b->writer.store(c.writer, std::memory_order_relaxed);
    b->lock.store(s + 2, std::memory_order_release);
    if (serial) *serial = s + 2;
    return true;
}

// Reads the last command and its serial number. false: a writer is busy (try again in the next block).
inline bool readCmd(const Bus* b, Cmd& c, uint32_t& serial)
{
    const uint32_t s1 = b->lock.load(std::memory_order_acquire);
    if (s1 & 1) return false;
    c.kind = b->kind.load(std::memory_order_relaxed);
    c.seq = b->seq.load(std::memory_order_relaxed);
    c.ppq = b->ppq.load(std::memory_order_relaxed);
    c.writer = b->writer.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (b->lock.load(std::memory_order_relaxed) != s1) return false;
    serial = s1;
    return true;
}

// Takes a follower slot (-1: none free). A slot whose time stamp is older than 5 s is taken over (its plugin is gone).
inline int join(Bus* b)
{
    const int64_t now = nowNs();
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < kSlots; ++i)
        {
            uint32_t z = 0;
            if (pass == 0 ? b->slotTaken[i].compare_exchange_strong(z, 1)
                          : now - b->aliveNs[i].load() > 5000000000LL)
            {
                b->aliveNs[i].store(now);
                b->slotTaken[i].store(1);
                return i;
            }
        }
    return -1;
}

inline void leave(Bus* b, int slot)
{
    if (!b || slot < 0) return;
    b->aliveNs[slot].store(0);
    b->slotTaken[slot].store(0);
}

inline void alive(Bus* b, int slot, int64_t ns)
{
    if (b && slot >= 0) b->aliveNs[slot].store(ns, std::memory_order_relaxed);
}

// Followers with a time stamp in the last windowNs.
inline int count(const Bus* b, int64_t ns, int64_t windowNs)
{
    int n = 0;
    for (int i = 0; i < kSlots; ++i)
    {
        if (!b->slotTaken[i].load(std::memory_order_relaxed)) continue;
        const int64_t a = b->aliveNs[i].load(std::memory_order_relaxed);
        n += a > 0 && ns - a <= windowNs;
    }
    return n;
}

// The follower side of a command, once per audio block. start() after open: commands from before do not count
// (a seq keeps its own sequence until the next command).
struct Follow
{
    uint32_t seen = 0;
    bool waiting = false;
    int seq = 0;
    double atPpq = 0;   // -inf for NOW

    void start(const Bus* b)
    {
        Cmd c;
        uint32_t s;
        for (int i = 0; i < 100 && !readCmd(b, c, s); ++i) {}
        seen = b->lock.load(std::memory_order_acquire) & ~1u;
        waiting = false;
    }

    // playing: the MPC plays; ppq0: song position of the block's first sample; qps: quarter notes per sample.
    // Returns the sample (0..frames-1) at which the sequence `seqOut` (0..31) starts, or -1 for no switch in this block.
    int block(const Bus* b, bool playing, double ppq0, double qps, int frames, int& seqOut)
    {
        Cmd c;
        uint32_t s;
        if (readCmd(b, c, s) && s != seen)
        {
            seen = s;
            if (c.kind == kCancel) waiting = false;
            else if ((c.kind == kNow || c.kind == kAt) && c.seq >= 0 && c.seq < kSeqs)
            {
                waiting = true;
                seq = c.seq;
                atPpq = c.kind == kNow ? -INFINITY : c.ppq;
            }
        }
        if (!waiting) return -1;
        int at = 0;
        if (playing && atPpq > ppq0)
        {
            if (!(qps > 0)) return -1;
            const double d = std::ceil((atPpq - ppq0) / qps - 1e-6);
            if (d >= frames) return -1;
            at = d < 0 ? 0 : (int)d;
        }
        waiting = false;
        seqOut = seq;
        return at;
    }
};

// One follower instance (a seq): the bus, its slot and its Follow state. A seq uses it like this:
//   worker thread, at least every 0.5 s:  client.tick()   (opens the bus, takes a slot, writes the time stamp)
//   audio thread, once per block:         at = client.block(playing, ppq0, qps, frames, seq)
//                                          at >= 0: start sequence `seq` at sample `at`, as a sequence note does
//   destructor, after the threads stop:   client.close()
// The audio thread makes no system call: it counts its blocks, and the worker writes the time stamp only while
// that count moves (so a seq whose audio stops is no longer counted by seqSwitch).
struct Client
{
    std::atomic<Bus*> bus{nullptr};
    std::atomic<uint32_t> blocks{0};
    int slot = -1;
    uint32_t lastBlocks = 0;
    int64_t nextOpenNs = 0;
    Follow follow;

    // worker thread
    void tick()
    {
        const int64_t now = nowNs();
        Bus* b = bus.load(std::memory_order_acquire);
        if (!b)
        {
            if (now < nextOpenNs) return;
            b = open();
            if (!b) { nextOpenNs = now + 1000000000LL; return; }
            follow.start(b);   // commands from before do not count
            slot = join(b);
            bus.store(b, std::memory_order_release);
        }
        if (slot < 0) slot = join(b);
        const uint32_t n = blocks.load(std::memory_order_relaxed);
        if (n != lastBlocks) { lastBlocks = n; alive(b, slot, now); }
    }

    // after the audio and worker threads have stopped
    void close()
    {
        Bus* b = bus.exchange(nullptr);
        if (!b) return;
        leave(b, slot);
        slot = -1;
        unmap(b);
    }

    // audio thread: the sample (0..frames-1) at which sequence `seqOut` starts, or -1
    int block(bool playing, double ppq0, double qps, int frames, int& seqOut)
    {
        blocks.fetch_add(1, std::memory_order_relaxed);
        const Bus* b = bus.load(std::memory_order_acquire);
        if (!b) return -1;
        return follow.block(b, playing, ppq0, qps, frames, seqOut);
    }
};

} // namespace seqbus
