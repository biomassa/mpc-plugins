// driftLoop MOD sources: LFO shapes, drawn envelopes, tempo divisions, and the destination list.
// Pure functions and small state structs; DriftLoop.cpp runs them once per audio block for each voice whose sources are On.
#pragma once

#include <cmath>
#include <cstdint>

namespace dmod {

constexpr int kSources = 4;   // LFO 1, LFO 2, ENV 1, ENV 2
constexpr int kSlots = 4;     // destinations per source

// ---- tempo divisions (Sync On): 1/64 .. 8 bars, each triplet / straight / dotted ----
constexpr int kDivs = 30;
constexpr int kDivDefault = 19;   // 1 bar
// length in quarter notes; a bar = barBeats quarter notes (from the time signature)
inline double divBeats(int i, double barBeats)
{
    static const double base[10] = {1.0 / 16, 1.0 / 8, 1.0 / 4, 1.0 / 2, 1.0, 2.0, 0.0, 0.0, 0.0, 0.0};   // 1/64 .. 1/2 in quarters
    static const double bars[10] = {0, 0, 0, 0, 0, 0, 1, 2, 4, 8};
    if (i < 0) i = 0;
    if (i >= kDivs) i = kDivs - 1;
    const int b = i / 3, k = i % 3;
    const double len = b < 6 ? base[b] : bars[b] * barBeats;
    return len * (k == 0 ? 2.0 / 3.0 : k == 1 ? 1.0 : 1.5);
}
inline const char* divName(int i)
{
    static const char* n[kDivs] = {"1/64T", "1/64", "1/64.", "1/32T", "1/32", "1/32.", "1/16T", "1/16", "1/16.", "1/8T", "1/8", "1/8.",
                                   "1/4T", "1/4", "1/4.", "1/2T", "1/2", "1/2.", "1 bar T", "1 bar", "1 bar .", "2 bars T", "2 bars",
                                   "2 bars .", "4 bars T", "4 bars", "4 bars .", "8 bars T", "8 bars", "8 bars ."};
    if (i < 0) i = 0;
    if (i >= kDivs) i = kDivs - 1;
    return n[i];
}

// ---- LFO ----
enum Shape { kSine = 0, kTri, kSaw, kInvSaw, kSquare, kStepRnd, kSmoothRnd, kShapes };
struct Lfo
{
    double ph = 0.0;              // 0..1, phase of the running cycle (without the Phase offset)
    double cycles = 0.0;          // cycles run since the start (display: the position in the LFO picture)
    float r0 = 0.0f, r1 = 0.0f;   // random values: the held one (Step) / from -> to (Smooth)
    uint32_t rng = 0x12345u;
    float rnd()   // -1..1
    {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        return (float)(rng & 0xFFFFFF) / 8388608.0f - 1.0f;
    }
    // advance by dt cycles (a new random value at each cycle start)
    void advance(double dt)
    {
        cycles += dt;
        ph += dt;
        if (ph >= 1.0)
        {
            const double w = std::floor(ph);
            ph -= w;
            const int steps = w > 2.0 ? 2 : (int)w;   // only the last two values matter
            for (int k = 0; k < steps; ++k) { r0 = r1; r1 = rnd(); }
        }
    }
    void reset() { ph = 0.0; }
    // value -1..1; phaseOff in turns (0..1), pw 0.05..0.95 (Square)
    float value(int shape, float phaseOff, float pw) const
    {
        double p = ph + phaseOff;
        p -= std::floor(p);
        const float x = (float)p;
        switch (shape)
        {
            case kSine: return std::sin(6.2831853f * x);
            case kTri: return x < 0.25f ? 4.0f * x : x < 0.75f ? 2.0f - 4.0f * x : 4.0f * x - 4.0f;
            case kSaw: return 2.0f * x - 1.0f;
            case kInvSaw: return 1.0f - 2.0f * x;
            case kSquare: return x < pw ? 1.0f : -1.0f;
            case kStepRnd: return r1;
            case kSmoothRnd: { const float t = 0.5f - 0.5f * std::cos(3.14159265f * (float)ph); return r0 + (r1 - r0) * t; }
            default: return 0.0f;
        }
    }
};

// value -1..1 of the shapes without randomness (Sine .. Square) at x in turns
inline float shapeValue(int shape, float x, float pw)
{
    x -= std::floor(x);
    switch (shape)
    {
        case kSine: return std::sin(6.2831853f * x);
        case kTri: return x < 0.25f ? 4.0f * x : x < 0.75f ? 2.0f - 4.0f * x : 4.0f * x - 4.0f;
        case kSaw: return 2.0f * x - 1.0f;
        case kInvSaw: return 1.0f - 2.0f * x;
        case kSquare: return x < pw ? 1.0f : -1.0f;
        default: return 0.0f;
    }
}

// ---- drawn envelope (points x ascending 0..1, y 0..1) ----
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
struct Env
{
    double ph = 0.0;          // 0..1
    bool running = false;     // ONCE: between a trigger and the end
    void trigger() { ph = 0.0; running = true; }
    // advance by dt passes; loop = LOOP mode (wraps), else ONCE (holds the end)
    void advance(double dt, bool loop)
    {
        if (loop) { ph += dt; ph -= std::floor(ph); return; }
        if (!running) return;
        ph += dt;
        if (ph >= 1.0) { ph = 1.0; running = false; }
    }
};

// ---- destinations (a stable list: the index is saved in projects; append only) ----
enum Group { gNone = 0, gPlayback, gReso, gDirt, gBeads, gDelay, gMod, kGroups };
constexpr int kDests = 71;
struct Dest { const char* name; int group; };
inline const Dest& dest(int i)
{
    static const Dest d[kDests] = {
        {"-", gNone},
        {"Start", gPlayback}, {"Length", gPlayback}, {"Speed", gPlayback}, {"Pitch", gPlayback}, {"Time", gPlayback},
        {"Rand Pos", gPlayback}, {"Level", gPlayback}, {"Pan", gPlayback},
        {"Reso Pitch", gReso}, {"Structure", gReso}, {"Brightness", gReso}, {"Damping", gReso}, {"Position", gReso},
        {"Reso Width", gReso}, {"Reso Mix", gReso},
        {"Morph", gDirt}, {"Cutoff", gDirt}, {"Resonance", gDirt}, {"Filt Drive", gDirt}, {"Drive", gDirt}, {"Drive Tone", gDirt},
        {"Dirt Mix", gDirt}, {"Crush", gDirt}, {"Dither", gDirt}, {"SRR", gDirt}, {"SRR Jitter", gDirt}, {"AM Depth", gDirt},
        {"AM Rate", gDirt},
        {"Grain Time", gBeads}, {"Time Rnd", gBeads}, {"Grain Size", gBeads}, {"Size Rnd", gBeads}, {"Grain Shape", gBeads},
        {"Shape Rnd", gBeads}, {"Grain Pitch", gBeads}, {"Pitch Rnd", gBeads}, {"Density", gBeads}, {"Feedback", gBeads},
        {"Beads Mix", gBeads}, {"Reverb", gBeads},
        {"Dly Time", gDelay}, {"Dly Feedback", gDelay}, {"Dly Tone", gDelay}, {"Dly Mix", gDelay}, {"Wow", gDelay},
        {"Flutter", gDelay}, {"Saturation", gDelay}, {"Dly Width", gDelay},
        {"L1 Rate", gMod}, {"L2 Rate", gMod}, {"L1 PW", gMod}, {"L2 PW", gMod}, {"ME1 Time", gMod}, {"ME2 Time", gMod},
        {"L1 Amt 1", gMod}, {"L1 Amt 2", gMod}, {"L1 Amt 3", gMod}, {"L1 Amt 4", gMod},
        {"L2 Amt 1", gMod}, {"L2 Amt 2", gMod}, {"L2 Amt 3", gMod}, {"L2 Amt 4", gMod},
        {"ME1 Amt 1", gMod}, {"ME1 Amt 2", gMod}, {"ME1 Amt 3", gMod}, {"ME1 Amt 4", gMod},
        {"ME2 Amt 1", gMod}, {"ME2 Amt 2", gMod}, {"ME2 Amt 3", gMod}, {"ME2 Amt 4", gMod},
    };
    return d[i < 0 || i >= kDests ? 0 : i];
}
inline const char* groupName(int g)
{
    static const char* n[kGroups] = {"-", "Playback", "Resonator", "Filter / Dirt", "Beads", "Delay", "Modulation"};
    return n[g < 0 || g >= kGroups ? 0 : g];
}
constexpr int kDestRate0 = 49, kDestPW0 = 51, kDestTime0 = 53, kDestAmt0 = 55;   // + source / LFO / ENV index
// the destination of slot j of source s's Amount
inline int amtDest(int s, int j) { return kDestAmt0 + s * kSlots + j; }
// may source s target destination d? (not its own slots' Amounts)
inline bool allowed(int s, int d)
{
    if (d < kDestAmt0 || d >= kDests) return d >= 0 && d < kDests;
    return (d - kDestAmt0) / kSlots != s;
}

} // namespace dmod
