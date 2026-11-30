// driftLoop live recording helpers: the live input reader (the shared memory ring of the 'driftLoop In' effect), the
// fade where a play head crosses the write head, and the WAV writer for the takes (32-bit float).
#pragma once

#include "../../common/live_in.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include <sys/stat.h>

namespace drec {

// Reads the live input a fixed number of frames behind the effect's write position. Measured on the MPC One G2: per
// driftLoop block (128 frames) the effect advanced 0, 128 or 256 frames (no fixed order between the two plugins), so
// a lag of 256 frames always has a whole block written. Outside the band (the effect was removed, started again, or the
// segment is new) the reader starts again at the lag; frames the effect has not written are silence.
struct Reader
{
    static constexpr int64_t kLag = 256;
    uint64_t rd = 0;
    bool synced = false;
    // audio thread: n frames into l / r (n <= 4096)
    void read(const livein::Segment* s, float* l, float* r, int n)
    {
        if (!s) { for (int i = 0; i < n; ++i) l[i] = r[i] = 0.0f; synced = false; return; }
        const uint64_t w = s->h.writePos.load(std::memory_order_acquire);
        const int64_t lag = (int64_t)(w - rd);
        if (!synced || lag < n || lag > kLag + 4096)
        {
            rd = w > (uint64_t)kLag ? w - (uint64_t)kLag : 0;
            synced = true;
        }
        for (int i = 0; i < n; ++i)
        {
            const uint64_t k = rd + (uint64_t)i;
            if (k < w)
            {
                const uint32_t j = (uint32_t)(k % livein::kCapacity);
                l[i] = s->l[j]; r[i] = s->r[j];
            }
            else l[i] = r[i] = 0.0f;
        }
        rd += (uint64_t)n;
    }
};

// The gain of a play head near the write head. d = read position - write position (frames, in the buffer), vel = the
// read head's speed in buffer frames per output frame (the write head moves 1). The dip follows the time to (or since)
// the crossing, so it lasts 2 x fade frames whatever the speeds; a head that moves with the write head never crosses it
// and gets no dip.
inline float crossGain(double d, double vel, double fadeFrames)
{
    const double rel = std::fabs(vel - 1.0);
    if (rel < 1e-9 || fadeFrames < 1.0) return 1.0f;
    const double t = std::fabs(d) / rel;
    return t >= fadeFrames ? 1.0f : (float)(t / fadeFrames);
}

// d wrapped into [-len / 2, len / 2) (the buffer is a ring for the write head)
inline double ringDist(double d, double len)
{
    if (len <= 0.0) return d;
    if (d >= 0.5 * len) d -= len;
    else if (d < -0.5 * len) d += len;
    return d;
}

inline void put32(std::FILE* f, uint32_t v) { const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; std::fwrite(b, 1, 4, f); }
inline void put16(std::FILE* f, uint16_t v) { const uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; std::fwrite(b, 1, 2, f); }

// a 32-bit float WAV (mono: r = nullptr); written to "<path>.tmp", then renamed (an old file is replaced only when the
// new one is complete). False on any error.
inline bool writeWav(const std::string& path, const float* l, const float* r, uint32_t frames, uint32_t rate)
{
    const std::string tmp = path + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const uint16_t ch = r ? 2 : 1;
    const uint32_t data = frames * ch * 4u;
    std::fwrite("RIFF", 1, 4, f); put32(f, 4 + (8 + 18) + (8 + 4) + (8 + data)); std::fwrite("WAVE", 1, 4, f);
    std::fwrite("fmt ", 1, 4, f); put32(f, 18);
    put16(f, 3); put16(f, ch); put32(f, rate); put32(f, rate * ch * 4u); put16(f, (uint16_t)(ch * 4)); put16(f, 32); put16(f, 0);
    std::fwrite("fact", 1, 4, f); put32(f, 4); put32(f, frames);
    std::fwrite("data", 1, 4, f); put32(f, data);
    bool ok = true;
    float buf[2048];
    for (uint32_t i = 0; i < frames && ok;)
    {
        const uint32_t m = std::min<uint32_t>(1024, frames - i);
        for (uint32_t k = 0; k < m; ++k)
        {
            if (r) { buf[2 * k] = l[i + k]; buf[2 * k + 1] = r[i + k]; }
            else buf[k] = l[i + k];
        }
        ok = std::fwrite(buf, 4, m * ch, f) == m * ch;
        i += m;
    }
    ok = std::fclose(f) == 0 && ok;
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) { std::remove(tmp.c_str()); return false; }
    return true;
}

} // namespace drec
