// driftLoop MOD sources: LFO shapes, drawn envelopes, tempo divisions, and the destination list.
// Pure functions and small state structs; DriftLoop.cpp runs them once per audio block for each voice whose sources are On.
#pragma once

#include <cmath>
#include <cstdint>

#include "../../common/mod_shapes.h"

namespace dmod {

constexpr int kSources = 6;   // LFO 1, LFO 2, ENV 1, ENV 2, MSEG 1, MSEG 2 (MSEG: user 2026-12-13)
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

// ---- LFO: mshape::Core from common/mod_shapes.h (0.5.0; the 19 shapes of driftMod, shapes 0-6 as before) ----
// SHAPE PARAM slot of a shape: Square uses the PW parameter (-2 here), Fractal .. Stepped (8-18) slots 0-10, others none
constexpr int kSPs = 11;
inline int spSlot(int shape) { return shape == mshape::kSquare ? -2 : (shape >= mshape::kFractal && shape < mshape::kShapes ? shape - mshape::kFractal : -1); }
// periodic shapes (drawn static in the LFO picture); the others are drawn as they run
inline bool periodic(int shape) { return shape <= mshape::kSquare || shape >= mshape::kExpRamp; }
// A random start for one LFO, once when the plugin instance starts (user 2026-12-10: every random / chaotic LFO its own
// random seed, nothing repeats): the random numbers (Step / Smooth Rnd, Drift, Turing), the Perlin / Fractal seed and the
// chaos start point (Lorenz / Roessler x 1.0-1.8, Logistic 0.40-0.56, Henon x
// 0-0.08, Turing register rotated 0-7). r[0..3]: random 32-bit numbers (std::random_device in the constructor).
inline void randomStart(mshape::Core& c, const uint32_t* r)
{
    c.rng = r[0] | 1u;   // xorshift32 needs a non-zero state
    c.seed = r[1];
    c.restart();
    auto u = [&](int i) { return (float)((r[2 + i / 2] >> (16 * (i % 2))) & 0xFFFF) / 65535.0f; };   // 0..1
    c.lx = 1.0 + 0.8 * u(0);
    c.rx = 1.0 + 0.8 * u(1);
    c.logi = 0.40f + 0.16f * u(2);
    c.hx = 0.08f * u(3);
    const unsigned rot = r[0] >> 29;   // 0..7
    c.reg = (uint8_t)((c.reg << rot) | (c.reg >> ((8u - rot) & 7u)));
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
constexpr int kDests = 81;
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
        {"L1 Rate", gMod}, {"L2 Rate", gMod}, {"L1 Shape Prm", gMod}, {"L2 Shape Prm", gMod}, {"ME1 Time", gMod}, {"ME2 Time", gMod},
        {"L1 Amt 1", gMod}, {"L1 Amt 2", gMod}, {"L1 Amt 3", gMod}, {"L1 Amt 4", gMod},
        {"L2 Amt 1", gMod}, {"L2 Amt 2", gMod}, {"L2 Amt 3", gMod}, {"L2 Amt 4", gMod},
        {"ME1 Amt 1", gMod}, {"ME1 Amt 2", gMod}, {"ME1 Amt 3", gMod}, {"ME1 Amt 4", gMod},
        {"ME2 Amt 1", gMod}, {"ME2 Amt 2", gMod}, {"ME2 Amt 3", gMod}, {"ME2 Amt 4", gMod},
        // MSEG 1-2 (user 2026-12-13): their slots' Amounts follow the others (amtDest), then their Times
        {"MS1 Amt 1", gMod}, {"MS1 Amt 2", gMod}, {"MS1 Amt 3", gMod}, {"MS1 Amt 4", gMod},
        {"MS2 Amt 1", gMod}, {"MS2 Amt 2", gMod}, {"MS2 Amt 3", gMod}, {"MS2 Amt 4", gMod},
        {"MS1 Time", gMod}, {"MS2 Time", gMod},
    };
    return d[i < 0 || i >= kDests ? 0 : i];
}
inline const char* groupName(int g)
{
    static const char* n[kGroups] = {"-", "Playback", "Resonator", "Filter / Dirt", "Beads", "Delay", "Modulation"};
    return n[g < 0 || g >= kGroups ? 0 : g];
}
constexpr int kDestRate0 = 49, kDestPW0 = 51, kDestTime0 = 53, kDestAmt0 = 55;   // + source / LFO / ENV index
constexpr int kDestAmtEnd = kDestAmt0 + kSources * kSlots;   // 79: the Amount destinations end here
constexpr int kDestMsTime0 = kDestAmtEnd;                     // 79, 80: MS1 Time, MS2 Time
static_assert(kDestMsTime0 + 2 == kDests, "destination list");
// the destination of slot j of source s's Amount
inline int amtDest(int s, int j) { return kDestAmt0 + s * kSlots + j; }
// may source s target destination d? (not its own slots' Amounts)
inline bool allowed(int s, int d)
{
    if (d < kDestAmt0 || d >= kDestAmtEnd) return d >= 0 && d < kDests;
    return (d - kDestAmt0) / kSlots != s;
}

} // namespace dmod
