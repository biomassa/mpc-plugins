// dm_engine.h - driftMod's modulators: 4 gated LFOs, 4 drawn envelopes, 8 MSEGs, and the mix of their slots per target.
//
// SPDX-License-Identifier: MIT
//
// No threads, no host calls, no allocation. DriftMod.cpp runs Bank::tick() once per audio block (2.9 ms at 128 frames)
// on the audio thread and hands the 16 outputs to its control thread, which mixes them per target (mix()) and sends
// the values through paramBridge every 10 ms (only on change).
//
// Behaviour (user decisions 2026-12-09, notes/mpc-plugins/driftmod-decisions.md):
// - LFO GATE: PAD (held pad/note opens with ONSET, release closes with RELEASE), LATCH (a hit opens, the next closes),
//   ALWAYS (always open). The depth follows the gate level through an S-curve. RESTART On: the LFO starts again at PHASE when the gate opens (noise and chaos flow on). RESET On: it starts again
//   when the MPC starts playing and when the MPC's loop wraps (the phase only); with SYNC On it then follows the bar position.
// - ENV MODE: ONE-SHOT (a hit plays the shape once), SUSTAIN (runs to SUS POINT, holds while held, rest on release),
//   LOOP (repeats while held). A new hit restarts from the first point. At rest it adds: before the first hit its
//   first point, after a ONE-SHOT its last point, after a released LOOP its first point (as driftLoop).
// - VEL On: depth x velocity / 127, taken at the hit (envelopes) or when the gate opens (LFOs).
// - Stop (all notes off): held gates close, SUSTAIN and LOOP act as released; LATCH / ALWAYS / ONE-SHOT go on.
// - Output of a modulator: -1..1 (BIPOLAR) or 0..1 (UNIPOLAR). AMOUNT (DriftMod.cpp sendPass, user 2026-12-13):
//   100 % = the full range for a UNIPOLAR modulator, half the range each way for a BIPOLAR one.
// - The split (user 2026-12-13): an MSEG is an envelope whose shape is its marks (EnvSet.mseg, common/mseg.h).

#ifndef DRIFTMOD_ENGINE_H
#define DRIFTMOD_ENGINE_H

#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdint>

#include "../../common/mod_shapes.h"
#include "../../common/mseg.h"

namespace dme {

constexpr int kL = 4;          // LFOs
constexpr int kEnv = 12;       // envelope-style items: MSEG 1-8, then ENV 1-4 (dm_params.h)
constexpr int kMods = kEnv + kL;   // modulator m: 0-11 the envelope-style items, 12-15 the LFOs
constexpr int kSlots = 2;      // destination slots per modulator
constexpr int kMaxPts = 16;    // envelope points
enum Gate { kGatePad = 0, kGateLatch, kGateAlways };
enum Mode { kOneShot = 0, kSustain, kLoop };

struct LfoSet
{
    float rateHz = 1.0f;
    int div = mshape::kDivDefault;
    bool sync = false;
    int shape = mshape::kSine;
    float sp = 0.5f;          // SHAPE PARAM of the current shape, 0..1
    float phase = 0.0f;       // turns 0..1
    bool bipolar = true;
    int gate = kGatePad;
    bool restart = false, reset = false, vel = false;
    float onset = 0.10f, release = 0.50f;   // seconds
    bool runPlay = false;     // RUN PLAY (user 2026-12-12): runs only while the MPC plays; stopped: the value at PHASE
};

struct EnvSet
{
    int n = 3;
    float x[kMaxPts] = {0.0f, 0.5f, 1.0f};
    float y[kMaxPts] = {0.0f, 1.0f, 0.0f};    // user 2026-12-09: a new envelope rises and falls
    int mode = kOneShot;
    float timeSec = 2.0f;
    int div = mshape::kDivDefault;
    bool sync = false;
    int sus = 1;               // SUS POINT: point index 1..n-2
    bool bipolar = false, vel = false;
    // LOOP mode only (user 2026-12-12): GATE PAD / LATCH / ALWAYS (as the LFO's) and RUN PLAY (loops only while the MPC
    // plays; stopped: the first point)
    int gate = kGatePad;
    bool runPlay = false;
    // an MSEG (user 2026-12-13): the marks in place of the drawn points; all modes work the same (SUS POINT n = mark n)
    bool mseg = false;
    mseg::Marks mk;
};


// the drawn shape at phase 0..1 (points sorted by x)
inline float envAt(int n, const float* x, const float* y, float ph)
{
    if (n < 2) return n == 1 ? y[0] : 0.0f;
    if (ph <= x[0]) return y[0];
    for (int k = 1; k < n; ++k)
        if (ph <= x[k])
        {
            const float dx = x[k] - x[k - 1];
            return dx > 1e-6f ? y[k - 1] + (y[k] - y[k - 1]) * (ph - x[k - 1]) / dx : y[k];
        }
    return y[n - 1];
}

// the envelope's shape at phase 0..1 (drawn points or MSEG marks), y 0..1
inline float envShape(const EnvSet& s, int n, float ph)
{
    return s.mseg ? mseg::at(s.mk, ph) : envAt(n, s.x, s.y, ph);
}

struct Lfo
{
    mshape::Core core;
    float level = 0.0f;       // the gate level 0..1 (ONSET / RELEASE ramps)
    bool open = false;        // PAD: held; LATCH: toggled
    float velF = 1.0f;
    float out = 0.0f;         // the last output (-1..1 or 0..1, x level x velF)

    // returns true when the gate opens (Bank then draws a new seed for RESTART)
    bool noteOn(int velocity, const LfoSet& s)
    {
        bool opens = false;
        if (s.gate == kGatePad) { opens = !open; open = true; }
        else if (s.gate == kGateLatch) { open = !open; opens = open; }
        else return false;   // ALWAYS: pads do nothing
        if (opens) velF = s.vel ? (float)velocity / 127.0f : 1.0f;
        return opens;
    }
    void noteOff(const LfoSet& s) { if (s.gate == kGatePad) open = false; }
    void allNotesOff(const LfoSet& s) { if (s.gate == kGatePad) open = false; }
    bool gateOpen(const LfoSet& s) const { return s.gate == kGateAlways || open; }

    // periodic shapes have a PHASE (the others: random, noise, chaos)
    static bool periodic(int shape) { return shape <= mshape::kSquare || shape >= mshape::kExpRamp; }
    // the value now (before the gate and VEL): SHAPE -1..1 (BIPOLAR) or 0..1
    float value(const LfoSet& s) const
    {
        const float v = core.value(s.shape, s.phase, s.sp);
        return s.bipolar ? v : 0.5f + 0.5f * v;
    }
    static double frac(double x) { return x - std::floor(x); }
    // dt seconds; cps cycles per second; playing: the MPC plays (RUN PLAY)
    void tick(double dt, double cps, const LfoSet& s, bool playing = true)
    {
        const float target = gateOpen(s) ? 1.0f : 0.0f;
        if (s.gate == kGateAlways) velF = 1.0f;
        const float t = target > level ? s.onset : s.release;
        if (t <= 0.0f) level = target;
        else
        {
            const float step = (float)dt / t;
            level = target > level ? std::fmin(target, level + step) : std::fmax(target, level - step);
        }
        const float g = level * level * (3.0f - 2.0f * level);   // ONSET / RELEASE: smooth S-curve (user 2026-12-09)
        if (s.runPlay && !playing)
        {
            // RUN PLAY, the MPC stopped (user 2026-12-12): no advance, output 0 (no modulation; user 2026-12-14). Periodic
            // shapes wait at PHASE (they start there on Play); random, noise and chaos continue on Play.
            if (periodic(s.shape)) core.resetPhase();
            out = 0.0f;
            return;
        }
        core.advance(dt * cps, s.shape, s.sp);
        out = value(s) * g * velF;
    }
};

struct Env
{
    enum St { kIdle = 0, kRun, kHold, kEnded, kReleased };
    double ph = 0.0;
    int st = kIdle;
    bool held = false;
    float velF = 1.0f;
    float out = 0.0f;

    void noteOn(int velocity, const EnvSet& s)
    {
        if (s.mode == kLoop && s.gate == kGateAlways) return;   // ALWAYS: pads do nothing
        if (s.mode == kLoop && s.gate == kGateLatch && held && st == kRun) { held = false; st = kReleased; return; }   // LATCH: 2nd hit
        ph = 0.0; st = kRun; held = true;
        velF = s.vel ? (float)velocity / 127.0f : 1.0f;
    }
    void noteOff(const EnvSet& s)
    {
        if (s.mode == kLoop && s.gate != kGatePad) return;   // LATCH / ALWAYS: the pad's release does nothing
        held = false;
        if (s.mode == kLoop && st == kRun) st = kReleased;
        else if (st == kHold) st = kRun;   // SUSTAIN: the rest of the shape
    }
    void allNotesOff(const EnvSet& s) { noteOff(s); }
    bool running() const { return st == kRun || st == kHold; }

    // dt seconds; pps passes per second; playing: the MPC plays (RUN PLAY)
    void tick(double dt, double pps, const EnvSet& s, bool playing = true)
    {
        const int n = s.n < 2 ? 2 : (s.n > kMaxPts ? kMaxPts : s.n);
        const int sus = s.sus < 1 ? 1 : (s.sus > n - 2 ? n - 2 : s.sus);
        if (s.mode == kLoop && s.gate == kGateAlways && !(st == kRun && held)) { ph = 0.0; st = kRun; held = true; velF = 1.0f; }
        const float first = s.mseg ? mseg::at(s.mk, 0.0) : s.y[0];
        if (s.mode == kLoop && s.runPlay && !playing)
        {
            // RUN PLAY, the MPC stopped (user 2026-12-12): wait at the loop start; give 0, no modulation (user 2026-12-14)
            ph = 0.0;
            out = 0.0f;
            return;
        }
        // SUS POINT: drawn point sus, or MSEG mark sus (the knob's number = the mark's number)
        const int mn = s.mk.n < 1 ? 1 : (s.mk.n > mseg::kMax ? mseg::kMax : s.mk.n);
        const bool susOk = s.mseg ? true : n > 2;
        const double susX = s.mseg ? s.mk.m[std::min(mn - 1, std::max(0, s.sus))].x : s.x[sus];
        if (st == kRun)
        {
            const double before = ph;
            ph += dt * pps;
            if (s.mode == kSustain && held && susOk && before <= susX && ph >= susX) { ph = susX; st = kHold; }
            else if (ph >= 1.0)
            {
                if (s.mode == kLoop && held) ph -= std::floor(ph);
                else { ph = 1.0; st = kEnded; }
            }
        }
        else if (st == kHold && !(s.mode == kSustain && held)) st = kRun;   // mode changed or released
        float y;
        switch (st)
        {
            case kRun: case kHold: y = envShape(s, n, (float)ph); break;
            case kEnded: y = s.mseg ? mseg::at(s.mk, 1.0) : s.y[n - 1]; break;
            default: y = first; break;   // never hit, or a released LOOP
        }
        out = (s.bipolar ? 2.0f * y - 1.0f : y) * velF;
    }
};

// cycles per second of an LFO; passes per second of an envelope
inline double lfoCps(const LfoSet& s, double bpm, double barBeats)
{
    if (!s.sync) return s.rateHz;
    const double beats = mshape::divBeats(s.div, barBeats);
    return beats > 0.0 ? bpm / 60.0 / beats : 1.0;
}
inline double envPps(const EnvSet& s, double bpm, double barBeats)
{
    if (!s.sync) return s.timeSec > 0.0f ? 1.0 / s.timeSec : 100.0;
    const double beats = mshape::divBeats(s.div, barBeats);
    return beats > 0.0 ? bpm / 60.0 / beats : 1.0;
}

struct TransportIn { bool playing = false, ppqValid = false; double bpm = 120.0, ppq = 0.0, barBeats = 4.0; };

struct Bank
{
    Lfo lfo[kL];
    Env env[kEnv];
    // Random seeds (user 2026-12-10): new for each LFO at every load (constructor, reseed()). RESTART and RESET set the
    // phase only: the noise and chaos flow on and never repeat. rs: the bank's own xorshift (real-time safe).
    uint32_t rs = 0x9E3779B9u;
    explicit Bank(uint32_t entropy = 0) { rs ^= entropy ? entropy : clockEntropy(); if (!rs) rs = 1; reseed(); }
    static uint32_t clockEntropy()
    {
        static std::atomic<uint32_t> n{0};
        const uint64_t t = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
        return (uint32_t)(t ^ (t >> 32)) * 2654435761u + n.fetch_add(0x632BE5ABu);
    }
    uint32_t nextSeed() { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
    void reseed() { for (int i = 0; i < kL; ++i) lfo[i].core.setSeed(nextSeed()); }
    bool wasPlaying = false;
    double lastPpq = 0.0;

    // notes[m]: env i = notes[i] (i < kEnv), lfo i = notes[kEnv + i]
    void note(int noteNum, int velocity, bool on, const int* notes, const LfoSet* ls, const EnvSet* es)
    {
        for (int i = 0; i < kEnv; ++i)
            if (notes[i] == noteNum) { if (on) env[i].noteOn(velocity, es[i]); else env[i].noteOff(es[i]); }
        for (int i = 0; i < kL; ++i)
            if (notes[kEnv + i] == noteNum)
            {
                if (!on) lfo[i].noteOff(ls[i]);
                else if (lfo[i].noteOn(velocity, ls[i]) && ls[i].restart) lfo[i].core.resetPhase();   // RESTART: the phase only (user 2026-12-10)
            }
    }
    void allNotesOff(const LfoSet* ls, const EnvSet* es)
    {
        for (int i = 0; i < kL; ++i) lfo[i].allNotesOff(ls[i]);
        for (int i = 0; i < kEnv; ++i) env[i].allNotesOff(es[i]);
    }
    void tick(double dt, const TransportIn& t, const LfoSet* ls, const EnvSet* es)
    {
        const double bpm = t.bpm > 1.0 ? t.bpm : 120.0;
        const bool start = t.playing && !wasPlaying;
        const bool wrap = t.playing && wasPlaying && t.ppqValid && t.ppq < lastPpq - 1e-6;   // the MPC's loop went back
        for (int i = 0; i < kL; ++i)
        {
            const LfoSet& s = ls[i];
            if (s.reset && (start || wrap)) lfo[i].core.resetPhase();   // RESET: the phase only; noise / chaos flow on
            lfo[i].tick(dt, lfoCps(s, bpm, t.barBeats), s, t.playing);
            // SYNC + RESET while playing: periodic shapes follow the bar position
            if (s.sync && s.reset && t.playing && t.ppqValid && (s.shape <= mshape::kSmoothRnd || s.shape >= mshape::kExpRamp))
            {
                const double beats = mshape::divBeats(s.div, t.barBeats);
                if (beats > 0.0) { const double p = t.ppq / beats; lfo[i].core.ph = p - std::floor(p); }
            }
        }
        for (int i = 0; i < kEnv; ++i) env[i].tick(dt, envPps(es[i], bpm, t.barBeats), es[i], t.playing);
        wasPlaying = t.playing;
        lastPpq = t.ppq;
    }
};

// ---- the mix per target ------------------------------------------------------------------------------------------
struct Target
{
    int track = 0, inst = 0, id = 0;   // track 0 = no target
    bool on() const { return track > 0; }
    bool same(const Target& o) const { return track == o.track && inst == o.inst && id == o.id; }
};

// slots[m * kSlots + k]: modulator m = the 12 envelope-style items, then the 4 LFOs; out[m]; amt[m * kSlots + k] in -1..1;
// centre[m * kSlots + k] 0..1 (the slots of one target keep the same centre). Writes one value per distinct target
// into vals (first slot of the target = its index, the other slots -1). Returns nothing; vals[j] < 0: not a lead slot.
constexpr int kAllSlots = kMods * kSlots;
inline void mix(const Target* slots, const float* out, const float* amt, const float* centre, float* vals)
{
    for (int j = 0; j < kAllSlots; ++j) vals[j] = -1.0f;
    for (int j = 0; j < kAllSlots; ++j)
    {
        if (!slots[j].on()) continue;
        bool lead = true;
        for (int k = 0; k < j; ++k) if (slots[k].on() && slots[k].same(slots[j])) { lead = false; break; }
        if (!lead) continue;
        float v = centre[j];
        for (int k = j; k < kAllSlots; ++k)
            if (slots[k].on() && slots[k].same(slots[j])) v += amt[k] * out[k / kSlots];
        vals[j] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }
}

} // namespace dme

#endif
