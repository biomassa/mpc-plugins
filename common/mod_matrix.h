// mod_matrix.h - the MATRIX rows of our plugins (driftMod first): the maths of one row, as measured on the MPC's own Mod Matrix
// (MPC One G2, MPC 3.11, 2026-12-17; notes/mpc-plugins/mockups/modmatrix/maths-spec.md and measure/*.csv).
//
// SPDX-License-Identifier: MIT
//
// A row, in order (every step measured, the order confirmed by combined runs):
//   x  source value 0..1
//   s  = x + sa * (f(x) - x)                  shaper f, SHAPER AMT sa 0..1
//   u  = s (unipolar) or 2 s - 1 (bipolar)    DIR
//   r  = mn + (mx - mn) * u                   MIN, MAX 0..1 (MIN > MAX turns the row upside down)
//   g  = 1 - va + va * v                      VIA value v 0..1, VIA AMT va 0..1 (no VIA: g = 1)
//   o  = a * g * r                            AMT a -1..1; o in units of the target's whole range
// The rows on one target add to its base (CENTRE; 0 for a seq's direct lane / lock) and the sum is clamped to 0..1.
// No allocation, no state: closed forms only (cheap at 32 rows x 100 Hz).

#ifndef BLACKDINGUS_MOD_MATRIX_H
#define BLACKDINGUS_MOD_MATRIX_H

#include <cmath>
#include <cstdint>

namespace mmx {

constexpr int kRows = 32, kPages = 8, kRowsShown = 4;
// SOURCE / VIA SOURCE: 0 None, then the plugin's own sources (uint8_t: at most 255)
// SHAPER (user 2026-12-17: the MPC's list without Quantize 75100)
enum Shaper { kLinear = 0, kSquare, kCubic, kInvSquare, kInvCubic, kSqrt, kCbrt, kSine, kDoubleSine,
              kQ0025, kQ0050, kQ0075, kQ2550, kQ5075, kShapers };

struct RowCfg
{
    uint8_t src = 0, via = 0, shp = kLinear;
    bool bip = false;                 // DIR: false = unipolar (arrow), true = bipolar (+/-)
    float amt = 1.0f;                 // AMT -1..1 (the MPC's default 100)
    float mn = 0.0f, mx = 1.0f;       // MIN, MAX 0..1 (defaults 0, 100)
    float vamt = 1.0f, samt = 1.0f;   // VIA AMT, SHAPER AMT 0..1 (defaults 100)
};

inline const char* shaperName(int v)
{
    static const char* n[kShapers] = {"Linear", "Square", "Cubic", "Inv Square", "Inv Cubic", "Square Root", "Cube Root", "Sine",
                                      "Double Sine", "Quantize 0025", "Quantize 0050", "Quantize 0075", "Quantize 2550", "Quantize 5075"};
    return n[v < 0 ? 0 : (v >= kShapers ? kShapers - 1 : v)];
}

inline float smooth(float x) { return x * x * (3.0f - 2.0f * x); }   // the MPC's "Sine" (measured: smoothstep)

inline float shape(int k, float x)
{
    switch (k)
    {
        case kSquare: return x * x;
        case kCubic: return x * x * x;
        case kInvSquare: { const float y = 1.0f - x; return 1.0f - y * y; }
        case kInvCubic: { const float y = 1.0f - x; return 1.0f - y * y * y; }
        case kSqrt: return std::sqrt(x);
        case kCbrt: return std::cbrt(x);
        case kSine: return smooth(x);
        case kDoubleSine: return smooth(smooth(x));
        case kQ0025: return x < 0.25f ? 1.0f : 0.0f;
        case kQ0050: return x < 0.50f ? 1.0f : 0.0f;
        case kQ0075: return x < 0.75f ? 1.0f : 0.0f;
        case kQ2550: return x >= 0.25f && x < 0.50f ? 1.0f : 0.0f;
        case kQ5075: return x >= 0.50f && x < 0.75f ? 1.0f : 0.0f;
        default: return x;   // Linear
    }
}

// one row's output for source value x (0..1) and via value v (0..1; ignored without a VIA SOURCE)
inline float rowOut(const RowCfg& c, float x, float v)
{
    x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
    const float s = c.shp == kLinear ? x : x + c.samt * (shape(c.shp, x) - x);
    const float u = c.bip ? 2.0f * s - 1.0f : s;
    const float r = c.mn + (c.mx - c.mn) * u;
    const float g = c.via ? 1.0f - c.vamt + c.vamt * v : 1.0f;
    return c.amt * g * r;
}

// a modulator's output (-1..1 when BIPOLAR, 0..1 otherwise) as a row's source value 0..1 (user 2026-12-17: a BIPOLAR
// modulator enters as 0..1, the row's DIR decides)
inline float srcValue(float out, bool bipolar) { return bipolar ? 0.5f + 0.5f * out : out; }

} // namespace mmx

#endif
