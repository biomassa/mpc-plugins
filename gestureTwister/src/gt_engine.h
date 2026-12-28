// gt_engine.h - gestureTwister's looper engine: 64 knob loopers fed by Midi Fighter Twister messages.
//
// SPDX-License-Identifier: MIT
//
// No threads, no host calls, no I/O: the plugin's control thread calls it with the time (steady clock, seconds) and a
// transport snapshot, and reads the results. A knob's event buffer is allocated at its first press (control thread,
// never the audio thread).
//
// Twister messages (measured on the user's unit, notes/mpc-plugins/gesturetwister-decisions.md):
//   ch 1, CC 32(b-1)+k       = bank b (1-4) knob k (1-16) turn, absolute 0-127
//   ch 1, CC 32(b-1)+16+k    = the same knob's press (127 down, 0 up); bank 4 knob 16 has none (it would be CC 128)
//   ch 16, CC b-1, value 127 = bank b is now shown
//
// Per knob (as the Max patch dingus.twisterLooper, but with events instead of an audio buffer):
//   LIVE  a turn sets the value.
//   REC   press: recording starts with the value at the press as the first event; turns are recorded (repeats dropped)
//         and still set the value. Release after < 0.2 s: the loop is erased (LIVE, the value stays). Release later, or
//         60 s after the press: PLAY.
//   PLAY  the loop sets the value; turns are ignored. FREE: length = hold time, from the release. QUANT: the hold time is
//         rounded to the nearest whole number of divisions (at least 1) at the tempo of the release, the gesture is
//         stretched to fit, and the loop is locked to the song position with its start on the press time rounded to
//         the division grid. Transport stopped: a QUANT loop holds its value (a loop that has not run yet holds its
//         first value).
// Between events the value ramps linearly; after the last event it holds until the loop restarts.

#ifndef GESTURETWISTER_ENGINE_H
#define GESTURETWISTER_ENGINE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gte {

constexpr int kBanks = 4, kPerBank = 16, kKnobs = kBanks * kPerBank;
constexpr int kNoLooper = kKnobs - 1;            // knob 64 (bank 4 knob 16): no press CC, no looper
constexpr double kTapSec = 0.2, kMaxSec = 60.0;
constexpr int kMaxEvents = 16384;                 // per knob; further events of a recording are dropped

// ---- the SDK's division list (framework/dsp/tempo.h), copied so the engine has no framework dependency ----
constexpr int kDivs = 17, kDivDefault = 10;       // 1/4
inline double divBeats(int i)
{
    static const double b[kDivs] = {0.0625, 1.0 / 12.0, 0.125, 1.0 / 6.0, 0.25, 1.0 / 3.0, 0.375, 0.5, 2.0 / 3.0, 0.75,
                                    1.0, 4.0 / 3.0, 1.5, 2.0, 3.0, 4.0, 8.0};
    return b[std::max(0, std::min(kDivs - 1, i))];
}
inline const char* divName(int i)
{
    static const char* n[kDivs] = {"1/64", "1/32T", "1/32", "1/16T", "1/16", "1/8T", "1/16D", "1/8", "1/4T", "1/8D",
                                   "1/4", "1/2T", "1/4D", "1/2", "1/2D", "1/1", "2/1"};
    return n[std::max(0, std::min(kDivs - 1, i))];
}

// ---- message decoding ----
enum class Kind { None, Turn, Press, Bank };
struct Msg { Kind kind = Kind::None; int knob = -1, value = 0; };   // knob 0..63 (bank * 16 + knob in bank); Bank: knob = bank
inline Msg decode(uint8_t status, uint8_t d1, uint8_t d2)
{
    Msg m;
    if ((status & 0xF0) != 0xB0) return m;
    const int ch = status & 0x0F;
    if (ch == 15) { if (d1 < kBanks && d2 == 127) { m.kind = Kind::Bank; m.knob = d1; } return m; }
    if (ch != 0 || d1 < 1) return m;
    const int b = (d1 - 1) / 32, r = (d1 - 1) % 32;
    if (b >= kBanks) return m;
    m.knob = b * kPerBank + (r % kPerBank);
    m.kind = r < kPerBank ? Kind::Turn : Kind::Press;
    m.value = d2 & 0x7F;
    return m;
}
inline int turnCC(int knob) { return (knob / kPerBank) * 32 + knob % kPerBank + 1; }
inline int pressCC(int knob) { return knob == kNoLooper ? -1 : turnCC(knob) + kPerBank; }

// ---- transport snapshot (the audio thread's last block) ----
struct Transport
{
    bool playing = false, ppqValid = false;
    double bpm = 120.0, ppq = 0.0;   // song position (quarter notes) at time t
    double t = 0.0;                  // steady-clock seconds of that block
    double ppqAt(double now) const { return playing ? ppq + (now - t) * bpm / 60.0 : ppq; }
    double safeBpm() const { return bpm > 1.0 && bpm < 999.0 ? bpm : 120.0; }
};

enum State : uint8_t { kLive = 0, kRec = 1, kPlay = 2 };
enum Mode : uint8_t { kFree = 0, kQuant = 1 };

struct Event { float pos; uint8_t v; };   // REC: seconds since the press; PLAY: phase 0..1

struct Knob
{
    State state = kLive;
    Mode mode = kFree;
    int div = kDivDefault;
    float value = 0.0f;            // the knob's value 0..127 (live or played)
    std::vector<Event> ev;         // kMaxEvents, allocated at the first press
    int n = 0;                     // events in use
    double pressT = 0, holdSec = 0;
    bool pressPpqValid = false;
    double pressPpq = 0;           // song position at the press
    // FREE playback
    double t0 = 0;                 // steady time of phase 0
    // QUANT playback
    double lenBeats = 0, originPpq = 0;
    bool ranOnce = false;          // a QUANT loop has run (else it holds its first value while stopped)
    bool hasLoop() const { return state == kPlay; }
    float valueAt(double phase) const
    {
        if (n <= 0) return value;
        if (phase <= ev[0].pos || n == 1) return ev[0].v;
        // the last event at or before phase (binary search), then a linear ramp to the next one
        int lo = 0, hi = n - 1;
        while (lo < hi) { const int mid = (lo + hi + 1) / 2; if (ev[(size_t)mid].pos <= phase) lo = mid; else hi = mid - 1; }
        if (lo >= n - 1) return ev[(size_t)(n - 1)].v;   // after the last event: hold
        const Event& a = ev[(size_t)lo];
        const Event& b = ev[(size_t)lo + 1];
        const float span = b.pos - a.pos;
        if (span <= 0.0f) return b.v;
        return a.v + (b.v - a.v) * (float)((phase - a.pos) / span);
    }
};

class Engine
{
public:
    Knob k[kKnobs];

    // A Twister message at time now. Returns the knob whose value or state changed (-1: none). LEARN mutes turns and
    // presses: the caller does not pass them on.
    int input(const Msg& m, double now, const Transport& tr)
    {
        if (m.kind == Kind::None || m.knob < 0 || m.knob >= kKnobs) return -1;
        Knob& x = k[m.knob];
        if (m.kind == Kind::Turn)
        {
            if (x.state == kPlay) return -1;   // the loop owns the knob (as Max)
            x.value = (float)m.value;
            if (x.state == kRec) record(x, now, (uint8_t)m.value);
            return m.knob;
        }
        if (m.kind == Kind::Press)
        {
            if (m.knob == kNoLooper) return -1;
            if (m.value > 0) { press(x, now, tr); return m.knob; }
            if (x.state == kRec) { release(x, now, tr); return m.knob; }
        }
        return -1;
    }

    // Advance the loops to time now: the 60 s limit, the played values. Returns true if any value or state changed.
    bool tick(double now, const Transport& tr, bool changed[kKnobs])
    {
        bool any = false;
        for (int i = 0; i < kKnobs; ++i)
        {
            Knob& x = k[i];
            changed[i] = false;
            if (x.state == kRec && now - x.pressT >= kMaxSec) { release(x, x.pressT + kMaxSec, tr); changed[i] = true; }
            if (x.state != kPlay) { any |= changed[i]; continue; }
            const float v = played(x, now, tr);
            if (v != x.value) { x.value = v; changed[i] = true; }
            any |= changed[i];
        }
        return any;
    }

    // one loop's value at time now, between two ticks (Direct CV, user 2026-12-28)
    void play(int i, double now, const Transport& tr) { Knob& x = k[i]; if (x.state == kPlay) x.value = played(x, now, tr); }

    // review GT-22: an erased loop gives its event memory back (131 kB per knob, reserved at the first press)
    void erase(int i) { Knob& x = k[i]; if (x.state != kLive) { x.state = kLive; x.n = 0; } std::vector<Event>().swap(x.ev); }
    void eraseAll() { for (int i = 0; i < kKnobs; ++i) erase(i); }

    // MODE / DIVISION changed: a loop is fitted again from its hold time (decision 2026-12-11), it keeps playing.
    void setMode(int i, Mode md, double now, const Transport& tr) { Knob& x = k[i]; if (x.mode == md) return; refitKeep(x, now, tr, md, x.div); }
    void setDiv(int i, int div, double now, const Transport& tr)
    {
        div = std::max(0, std::min(kDivs - 1, div));
        Knob& x = k[i];
        if (x.div == div) return;
        refitKeep(x, now, tr, x.mode, div);
    }

    // A loop restored from a saved project: events as phases, the hold time, the press song position. FREE loops start
    // at phase 0 now; QUANT loops follow the song position.
    // lenBeats: a QUANT loop's saved length (review GT-4: the tempo seen at load must not change it; 0 = fit again)
    void restore(int i, const Event* e, int n, double holdSec, bool ppqValid, double pressPpq, double now, const Transport& tr, double lenBeats = 0.0)
    {
        Knob& x = k[i];
        if (i == kNoLooper || n <= 0 || holdSec <= 0) { x.state = kLive; x.n = 0; return; }
        n = std::min(n, kMaxEvents);
        if ((int)x.ev.size() < n) x.ev.resize((size_t)n);
        for (int j = 0; j < n; ++j) x.ev[(size_t)j] = e[j];
        x.n = n;
        x.holdSec = holdSec;
        x.pressPpqValid = ppqValid;
        x.pressPpq = pressPpq;
        x.state = kPlay;
        x.ranOnce = false;
        x.t0 = now;
        fit(x, tr);
        if (x.mode == kQuant && lenBeats > 0.0) x.lenBeats = lenBeats;
        x.value = x.ev[0].v;
    }

    // The loop length text: FREE "3.2 s", QUANT "4 x 1/8".
    static int quantCount(const Knob& x) { return std::max(1, (int)std::lround(x.lenBeats / divBeats(x.div))); }

private:
    static void record(Knob& x, double now, uint8_t v)
    {
        if (x.n >= (int)x.ev.size()) return;
        if (x.n > 0 && x.ev[(size_t)(x.n - 1)].v == v) return;   // the Twister sends about two messages per step
        x.ev[(size_t)x.n++] = {(float)std::max(0.0, now - x.pressT), v};
    }
    void press(Knob& x, double now, const Transport& tr)
    {
        if ((int)x.ev.size() < kMaxEvents) x.ev.resize(kMaxEvents);
        x.state = kRec;
        x.pressT = now;
        x.pressPpqValid = tr.ppqValid;
        x.pressPpq = tr.ppqAt(now);
        x.n = 0;
        x.ev[0] = {0.0f, (uint8_t)std::lround(std::max(0.0f, std::min(127.0f, x.value)))};   // the value at the press
        x.n = 1;
    }
    void release(Knob& x, double now, const Transport& tr)
    {
        const double hold = now - x.pressT;
        if (hold < kTapSec) { x.state = kLive; x.n = 0; return; }   // a tap: erase, the value stays
        x.holdSec = std::min(hold, kMaxSec);
        for (int j = 0; j < x.n; ++j) x.ev[(size_t)j].pos = (float)std::min(1.0, x.ev[(size_t)j].pos / x.holdSec);   // -> phase
        x.state = kPlay;
        x.ranOnce = false;
        x.t0 = x.pressT + x.holdSec;   // FREE: phase 0 at the release
        fit(x, tr);
    }
    static void fit(Knob& x, const Transport& tr)
    {
        if (x.mode != kQuant) return;
        const double db = divBeats(x.div);
        const double holdBeats = x.holdSec * tr.safeBpm() / 60.0;
        x.lenBeats = std::max(1.0, std::round(holdBeats / db)) * db;
        x.originPpq = x.pressPpqValid ? std::round(x.pressPpq / db) * db : 0.0;
    }
    void refitKeep(Knob& x, double now, const Transport& tr, Mode md, int div)
    {
        const double ph = x.state == kPlay ? phaseOf(x, now, tr) : 0.0;
        x.mode = md;
        x.div = div;
        if (x.state != kPlay) return;
        fit(x, tr);
        if (md == kFree) x.t0 = now - ph * x.holdSec;   // FREE continues from the same place in the gesture
    }
    static double phaseOf(const Knob& x, double now, const Transport& tr)
    {
        if (x.mode == kQuant)
        {
            if (x.lenBeats <= 0) return 0.0;
            double p = std::fmod(tr.ppqAt(now) - x.originPpq, x.lenBeats);
            if (p < 0) p += x.lenBeats;
            return p / x.lenBeats;
        }
        if (x.holdSec <= 0) return 0.0;
        double p = std::fmod(now - x.t0, x.holdSec);
        if (p < 0) p += x.holdSec;
        return p / x.holdSec;
    }
    float played(Knob& x, double now, const Transport& tr)
    {
        if (x.mode == kQuant)
        {
            if (!tr.playing || !tr.ppqValid) return x.ranOnce ? x.value : (float)x.ev[0].v;   // paused / waiting
            x.ranOnce = true;
        }
        return x.valueAt(phaseOf(x, now, tr));
    }
};

} // namespace gte

#endif
