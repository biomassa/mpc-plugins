// Live input shared between the 'driftLoop In' effect (writer) and driftLoop (reader): a POSIX shared memory segment
// with a 30 s stereo float ring and a small header. Both plugins run inside the MPC app; /dev/shm is a tmpfs on the G2.
//   Writer (effect): Segment* s = livein::openWriter(0);  ... livein::append(s, l, r, n, nowNs);
//   Reader (driftLoop): const Segment* s = livein::openReader(0);  (nullptr until the effect has created it)
//   driftLoop stores the time of each audio block in readerNs; the effect mutes its own output while that is recent
// open*/close: constructor or worker thread only (system calls). append / reads: audio thread (no allocation, no locks).
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <ctime>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace livein {

constexpr uint32_t kMagic = 0x444C494Eu;   // 'DLIN'
constexpr uint32_t kVersion = 2;   // 2: readerNs
constexpr uint32_t kRate = 44100;
constexpr uint32_t kCapacity = 30u * kRate;   // frames in the ring

struct Header
{
    uint32_t magic, version, rate, capacity;
    std::atomic<uint64_t> writePos;       // frames written since the segment was made (ring index = writePos % capacity)
    std::atomic<uint64_t> blocks;         // process calls
    std::atomic<int64_t> lastProcessNs;   // CLOCK_MONOTONIC at the start of the last process call
    std::atomic<int32_t> lastFrames;      // frames of the last process call
    std::atomic<uint32_t> writers;        // effect instances that have the segment open (diagnostics)
    mutable std::atomic<int64_t> readerNs; // CLOCK_MONOTONIC of driftLoop's last audio block (the effect mutes its output while it is recent)
};

struct Segment
{
    Header h;
    float l[kCapacity];
    float r[kCapacity];
};

inline int64_t nowNs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

inline const char* segName(int id) { static const char* n[2] = {"/driftloop-in-A", "/driftloop-in-B"}; return n[id & 1]; }

// effect side: create (or reuse) the segment; nullptr on failure
inline Segment* openWriter(int id)
{
    const int fd = shm_open(segName(id), O_CREAT | O_RDWR, 0666);
    if (fd < 0) return nullptr;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(Segment))
    {
        if (ftruncate(fd, (off_t)sizeof(Segment)) != 0) { close(fd); return nullptr; }
    }
    void* p = mmap(nullptr, sizeof(Segment), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return nullptr;
    Segment* s = static_cast<Segment*>(p);
    if (s->h.magic != kMagic || s->h.version != kVersion || s->h.capacity != kCapacity)
    {
        s->h.rate = kRate; s->h.capacity = kCapacity;
        s->h.writePos.store(0); s->h.blocks.store(0); s->h.lastProcessNs.store(0); s->h.lastFrames.store(0); s->h.writers.store(0);
        s->h.readerNs.store(0);
        s->h.version = kVersion;
        std::atomic_thread_fence(std::memory_order_release);
        s->h.magic = kMagic;
    }
    s->h.writers.fetch_add(1);
    return s;
}

// driftLoop side: map an existing segment (the audio is read only; driftLoop writes readerNs); nullptr if the effect has not
// made it (yet)
inline const Segment* openReader(int id)
{
    const int fd = shm_open(segName(id), O_RDWR, 0);
    if (fd < 0) return nullptr;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(Segment)) { close(fd); return nullptr; }
    void* p = mmap(nullptr, sizeof(Segment), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return nullptr;
    const Segment* s = static_cast<const Segment*>(p);
    if (s->h.magic != kMagic || s->h.version != kVersion) { munmap(p, sizeof(Segment)); return nullptr; }
    return s;
}

// review C-8 (user 2026-12-19): the last writer removes the name, so the 10.6 MB segment goes away once nothing maps it
// (driftLoop lets go of a segment with no writer and maps the next one; see its recPass)
inline void closeSegment(const Segment* s, bool writer, int id = 0)
{
    if (!s) return;
    if (writer && const_cast<Segment*>(s)->h.writers.fetch_sub(1) == 1) shm_unlink(segName(id));
    munmap(const_cast<Segment*>(s), sizeof(Segment));
}

// audio thread (effect): append n frames
inline void append(Segment* s, const float* l, const float* r, int n, int64_t startNs)
{
    s->h.lastProcessNs.store(startNs, std::memory_order_relaxed);
    uint64_t w = s->h.writePos.load(std::memory_order_relaxed);
    for (int i = 0; i < n; ++i)
    {
        const uint32_t k = (uint32_t)((w + (uint64_t)i) % kCapacity);
        s->l[k] = l[i];
        s->r[k] = r ? r[i] : l[i];
    }
    s->h.lastFrames.store(n, std::memory_order_relaxed);
    s->h.blocks.fetch_add(1, std::memory_order_relaxed);
    s->h.writePos.store(w + (uint64_t)n, std::memory_order_release);
}

} // namespace livein
