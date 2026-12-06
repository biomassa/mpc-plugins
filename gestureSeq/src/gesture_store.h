// gesture_store.h - gestureSeq's recorded data: the sequences, the take buffer the audio thread writes while
// recording, and the merge of a closed take segment into a sequence. No plugin or ALSA code (the control thread and
// the tests use it).
//
// SPDX-License-Identifier: MIT
//
// Times are in steps (tape-like: a Rate change plays the whole take faster or slower). A note keeps its expression
// (pitch bend, channel pressure, CC 74) as events relative to its start, so a note moves with its gesture.
// Fader moves (CC 1-8 on channel 1) are lanes per sequence, at times in the loop.

#ifndef GESTURESEQ_STORE_H
#define GESTURESEQ_STORE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace gs {

constexpr int kSeqs = 32;
constexpr int kMaxSteps = 1024;            // user 2026-12-06
constexpr int kDefSteps = 64;
constexpr uint32_t kPool = 262144;         // D6: shared by all sequences (notes + their events + fader moves)
constexpr int kFaders = 8;
constexpr uint32_t kTakeNotes = 16384;     // take buffer (one buffer, preallocated)
constexpr uint32_t kTakeEvs = kPool;
constexpr uint32_t kTakeFads = 65536;

// One expression event of a note. st: 0xE0 bend (d1 LSB, d2 MSB), 0xD0 channel pressure (d1), 0xB0 CC 74 (d2 value).
struct Ev { float dt = 0; uint8_t st = 0, d1 = 0, d2 = 0, pad = 0; };

struct Note
{
    float start = 0, len = 0;          // steps from the loop start; length in steps
    uint32_t ev0 = 0, evN = 0;         // events in Seq::evs
    uint32_t gen = 0;                  // the merge that added it (0 = loaded)
    uint32_t id = 0;                   // SEQ page: names the note for the selection (not saved; 0 = not given yet)
    uint8_t ch = 1, key = 60, vel = 100, lift = 0;
    uint8_t prob = 100, cc74 = 64, at = 0, pad = 0;
    int16_t bend = 0;                  // the channel's bend at the note-on (-8192..8191): the LinnStrument sends it first
};

struct FaderEv { float t = 0; uint8_t f = 0, val = 0, pad0 = 0, pad1 = 0; };

struct Seq
{
    int steps = kDefSteps;
    uint64_t uid = 0;                  // set by the control thread for each new version (the audio thread compares it)
    uint32_t gen = 0;                  // the newest note gen
    uint32_t take = 0;                 // the last take merged into it
    std::vector<Note> notes;           // sorted by start
    std::vector<Ev> evs;
    std::vector<FaderEv> fad;          // sorted by t
    bool empty() const { return notes.empty() && fad.empty(); }
    uint32_t used() const { return (uint32_t)(notes.size() + evs.size() + fad.size()); }
};
using SeqPtr = std::shared_ptr<const Seq>;

// ---- the take buffer (written by the audio thread only; a closed segment is read by the control thread) ----------
struct TNote
{
    float start = 0, end = 0;          // positions (REC: steps since the REC start; DUB: loop position)
    uint8_t ch = 0, key = 0, vel = 0, lift = 0;
    uint8_t cc74 = 64, at = 0, snap = 0, open = 0;
    int16_t bend = 0;
};
struct TEv { float t = 0; uint32_t note = 0; uint8_t st = 0, d1 = 0, d2 = 0, pad = 0; };
struct TFad { float t = 0; uint8_t f = 0, val = 0, pad0 = 0, pad1 = 0; };

enum : int { kRec = 1, kDub = 2 };
struct Segment
{
    int kind = 0, seq = 0;
    uint32_t take = 0;
    float len = 0;                     // REC final: the take length in steps; DUB: the sequence length
    float end = 0;                     // DUB: the position where the segment closed
    uint32_t n0 = 0, nN = 0, e0 = 0, eN = 0, f0 = 0, fN = 0;
    uint8_t latch = 0;                 // DUB: faders moved in this DUB (bit f)
    float latchFrom[kFaders] = {};     // DUB: where each latched fader's replacement starts in this segment
    bool final = false;                // the take ends with this segment (punch-out)
    bool discard = false;              // the take is thrown away (UNDO while recording)
};

// Snap (user 2026-12-06): the note start goes to the nearest step; the nearest step = the loop end wraps to step 1.
inline float snapStart(float s, float len)
{
    float r = std::round(s);
    if (len > 0 && r >= len) r = 0;
    return r < 0 ? 0 : r;
}

// Adds the notes, their events and the fader moves of segment g (arrays of the take buffer) to q. gen: the new
// notes' generation. Fader lanes: REC adds all moves; DUB replaces a latched fader's old moves from latchFrom to the
// segment end (user 2026-12-06: "replace from touch").
inline void addSegment(Seq& q, const Segment& g, const TNote* tn, const TEv* te, const TFad* tf, uint32_t gen)
{
    const float len = (float)q.steps;
    // events per note (the events are in time order over all notes)
    std::vector<uint32_t> cnt(g.nN, 0);
    for (uint32_t i = g.e0; i < g.e0 + g.eN; ++i) if (te[i].note >= g.n0 && te[i].note < g.n0 + g.nN) ++cnt[te[i].note - g.n0];
    std::vector<uint32_t> base(g.nN, 0);
    uint32_t at = (uint32_t)q.evs.size();
    for (uint32_t k = 0; k < g.nN; ++k) { base[k] = at; at += cnt[k]; }
    q.evs.resize(at);
    std::vector<uint32_t> fill(g.nN, 0);
    for (uint32_t i = g.e0; i < g.e0 + g.eN; ++i)
    {
        const TEv& e = te[i];
        if (e.note < g.n0 || e.note >= g.n0 + g.nN) continue;
        const uint32_t k = e.note - g.n0;
        Ev& o = q.evs[base[k] + fill[k]++];
        o.dt = std::max(0.0f, e.t - tn[e.note].start);
        o.st = e.st; o.d1 = e.d1; o.d2 = e.d2;
    }
    for (uint32_t k = 0; k < g.nN; ++k)
    {
        const TNote& t = tn[g.n0 + k];
        Note n;
        n.len = std::max(0.0f, t.end - t.start);
        n.start = t.snap ? snapStart(t.start, len) : t.start;
        if (n.start >= len) continue;            // outside the loop (cannot happen; keeps the store valid)
        n.ev0 = base[k]; n.evN = cnt[k]; n.gen = gen;
        n.ch = t.ch; n.key = t.key; n.vel = t.vel; n.lift = t.lift;
        n.cc74 = t.cc74; n.at = t.at; n.bend = t.bend;
        q.notes.push_back(n);
    }
    std::stable_sort(q.notes.begin(), q.notes.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
    if (g.kind == kDub && g.latch)
    {
        q.fad.erase(std::remove_if(q.fad.begin(), q.fad.end(), [&](const FaderEv& e) {
            return ((g.latch >> e.f) & 1) && e.t >= g.latchFrom[e.f] && e.t < g.end; }), q.fad.end());
    }
    for (uint32_t i = g.f0; i < g.f0 + g.fN; ++i)
    {
        FaderEv e; e.t = tf[i].t; e.f = tf[i].f; e.val = tf[i].val;
        if (e.t >= 0 && e.t < len) q.fad.push_back(e);
    }
    std::stable_sort(q.fad.begin(), q.fad.end(), [](const FaderEv& a, const FaderEv& b) { return a.t < b.t; });
    q.gen = std::max(q.gen, gen);
    q.take = g.take;
}

// sorts the notes by start (stable: equal starts keep their order)
inline void sortNotes(Seq& q)
{
    std::stable_sort(q.notes.begin(), q.notes.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
}

// a copy of notes (with their events) from src, for a clipboard or a paste: the events go to dst.evs
struct NoteClip { std::vector<Note> notes; std::vector<Ev> evs; };
inline void clipNote(NoteClip& c, const Seq& src, const Note& n)
{
    Note x = n;
    x.ev0 = (uint32_t)c.evs.size();
    c.evs.insert(c.evs.end(), src.evs.begin() + n.ev0, src.evs.begin() + n.ev0 + n.evN);
    c.notes.push_back(x);
}
// adds the clip's notes moved by dSt (their events appended to q.evs); returns how many fit (start in [0, steps))
inline int pasteClip(Seq& q, const NoteClip& c, float dSt, std::vector<uint32_t>* added, uint32_t& nextId)
{
    int n = 0;
    for (const Note& h : c.notes)
    {
        const float st = h.start + dSt;
        if (st < 0 || st >= (float)q.steps) continue;
        Note x = h;
        x.start = st;
        x.ev0 = (uint32_t)q.evs.size();
        q.evs.insert(q.evs.end(), c.evs.begin() + h.ev0, c.evs.begin() + h.ev0 + h.evN);
        x.id = ++nextId;
        if (added) added->push_back(x.id);
        q.notes.push_back(x);
        ++n;
    }
    sortNotes(q);
    return n;
}
// removes the notes for which del(note) is true and their events (the event store is packed again)
template <class F> inline void removeNotes(Seq& q, F del)
{
    std::vector<Note> keep;
    std::vector<Ev> evs;
    keep.reserve(q.notes.size());
    for (const Note& n : q.notes)
    {
        if (del(n)) continue;
        Note x = n;
        x.ev0 = (uint32_t)evs.size();
        evs.insert(evs.end(), q.evs.begin() + n.ev0, q.evs.begin() + n.ev0 + n.evN);
        keep.push_back(x);
    }
    q.notes.swap(keep);
    q.evs.swap(evs);
}

// ---- state (little-endian, field by field) ------------------------------------------------------------------------
inline void put32(std::vector<uint8_t>& o, uint32_t n) { for (int b = 0; b < 4; ++b) o.push_back((uint8_t)(n >> (8 * b))); }
inline void putF(std::vector<uint8_t>& o, float f) { uint32_t n; std::memcpy(&n, &f, 4); put32(o, n); }
inline bool get32(const uint8_t* d, size_t n, size_t& p, uint32_t& v)
{
    if (p + 4 > n) return false;
    v = 0;
    for (int b = 0; b < 4; ++b) v |= (uint32_t)d[p + (size_t)b] << (8 * b);
    p += 4;
    return true;
}
inline bool getF(const uint8_t* d, size_t n, size_t& p, float& f)
{
    uint32_t v; if (!get32(d, n, p, v)) return false;
    std::memcpy(&f, &v, 4);
    return std::isfinite(f);
}

inline void saveSeq(std::vector<uint8_t>& o, const Seq& q)
{
    put32(o, (uint32_t)q.steps);
    put32(o, (uint32_t)q.notes.size()); put32(o, (uint32_t)q.evs.size()); put32(o, (uint32_t)q.fad.size());
    for (const Note& n : q.notes)
    {
        putF(o, n.start); putF(o, n.len); put32(o, n.ev0); put32(o, n.evN);
        o.insert(o.end(), {n.ch, n.key, n.vel, n.lift, n.prob, n.cc74, n.at, 0});
        put32(o, (uint32_t)(uint16_t)n.bend);
    }
    for (const Ev& e : q.evs) { putF(o, e.dt); o.insert(o.end(), {e.st, e.d1, e.d2, 0}); }
    for (const FaderEv& e : q.fad) { putF(o, e.t); o.insert(o.end(), {e.f, e.val, 0, 0}); }
}

// false: the data is broken (the caller keeps what it had). Checks every index and range.
inline bool loadSeq(const uint8_t* d, size_t n, size_t& p, Seq& q)
{
    uint32_t steps, nn, ne, nf;
    if (!get32(d, n, p, steps) || !get32(d, n, p, nn) || !get32(d, n, p, ne) || !get32(d, n, p, nf)) return false;
    if (steps < 1 || steps > (uint32_t)kMaxSteps || nn > kPool || ne > kPool || nf > kPool || nn + ne + nf > kPool) return false;
    q = Seq();
    q.steps = (int)steps;
    q.notes.resize(nn); q.evs.resize(ne); q.fad.resize(nf);
    for (Note& x : q.notes)
    {
        uint32_t b;
        if (!getF(d, n, p, x.start) || !getF(d, n, p, x.len) || !get32(d, n, p, x.ev0) || !get32(d, n, p, x.evN)) return false;
        if (p + 8 > n) return false;
        x.ch = d[p] & 15; x.key = d[p + 1] & 127; x.vel = d[p + 2] & 127; x.lift = d[p + 3] & 127;
        x.prob = std::min<uint8_t>(100, d[p + 4]); x.cc74 = d[p + 5] & 127; x.at = d[p + 6] & 127;
        p += 8;
        if (!get32(d, n, p, b)) return false;
        x.bend = (int16_t)(uint16_t)b;
        if (x.start < 0 || x.start >= (float)kMaxSteps || x.len < 0 || x.ev0 > ne || x.evN > ne - x.ev0) return false;
    }
    for (Ev& e : q.evs)
    {
        if (!getF(d, n, p, e.dt) || p + 4 > n) return false;
        e.st = d[p]; e.d1 = d[p + 1] & 127; e.d2 = d[p + 2] & 127; p += 4;
        if (e.st != 0xE0 && e.st != 0xD0 && e.st != 0xB0) return false;
    }
    for (FaderEv& e : q.fad)
    {
        if (!getF(d, n, p, e.t) || p + 4 > n) return false;
        e.f = d[p]; e.val = d[p + 1] & 127; p += 4;
        if (e.f >= kFaders || e.t < 0 || e.t >= (float)kMaxSteps) return false;   // a shorter Steps keeps what lies beyond
    }
    std::stable_sort(q.notes.begin(), q.notes.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
    std::stable_sort(q.fad.begin(), q.fad.end(), [](const FaderEv& a, const FaderEv& b) { return a.t < b.t; });
    return true;
}

} // namespace gs

#endif
