// mod_shapes.h - LFO shapes of the blackdingus plugins (driftMod; driftLoop later).
//
// SPDX-License-Identifier: MIT
//
// One LFO core: a phase in cycles plus the state of the noise and chaotic shapes. advance(dt) moves it on by dt
// cycles; value(shape, phaseOff, param) gives -1..1. No allocation, no threads, no host calls: call it from any one
// thread (driftMod: the audio thread, once per block).
//
// Shapes 0-6 are driftLoop's (same order). 7-18 were added 2026-12-09 (driftMod decisions, round 9/11). The list is
// append-only: the index is saved in projects.
//
// Periodic shapes use the phase. The noise and chaotic shapes have no period: one "cycle" is their time unit
// (one new gradient for Perlin, about one lobe for Lorenz, one map step for Logistic / Henon / Turing).
// References (standard results): Perlin 2002 (quintic fade), Lorenz 1963, Roessler 1976, May 1976 (logistic map),
// Henon 1976, Ornstein-Uhlenbeck (drift), Music Thing Turing Machine (idea only, no code).

#ifndef BLACKDINGUS_MOD_SHAPES_H
#define BLACKDINGUS_MOD_SHAPES_H

#include <cmath>
#include <cstdint>

namespace mshape {

enum Shape {
    kSine = 0, kTri, kSaw, kInvSaw, kSquare, kStepRnd, kSmoothRnd,          // driftLoop's 7
    kPerlin, kFractal, kDrift, kLorenz, kRoessler, kLogistic, kTuring, kHenon,
    kExpRamp, kShark, kBounce, kStepped,
    kShapes
};

// The shape's own control (the PW knob reused as SHAPE PARAM). kind: 0 none, 1 percent 0-100, 2 percent -100..+100,
// 3 integer steps. Values are stored as 0..1 (one per shape and LFO) and mapped here.
struct ParamSpec { const char* name; int kind; float def; };   // def in 0..1 of the stored value
inline const char* shapeName(int s)
{
    static const char* n[kShapes] = {"Sine", "Triangle", "Saw", "Inv Saw", "Square", "Step Rnd", "Smooth Rnd",
                                     "Perlin", "Fractal", "Drift", "Lorenz", "Roessler", "Logistic", "Turing", "Henon",
                                     "Exp Ramp", "Shark", "Bounce", "Stepped"};
    return (s >= 0 && s < kShapes) ? n[s] : n[0];
}
inline ParamSpec paramSpec(int s)
{
    switch (s)
    {
        case kSquare:   return {"PW", 1, (50.0f - 5.0f) / 90.0f};   // 5-95 %, default 50 %
        case kFractal:  return {"ROUGH", 1, 0.50f};
        case kDrift:    return {"PULL", 1, 0.30f};
        case kLorenz:   return {"CHAOS", 1, 0.53f};                 // r 20-35, 53 % = r 28 (user 2026-12-09)
        case kRoessler: return {"CHAOS", 1, 0.70f};
        case kLogistic: return {"CHAOS", 1, 0.80f};
        case kTuring:   return {"CHANGE", 1, 0.10f};
        case kHenon:    return {"CHAOS", 1, 1.00f};
        case kExpRamp:  return {"CURVE", 2, 0.75f};                 // -100..+100 %, default +50 %
        case kShark:    return {"CURVE", 1, 0.50f};
        case kBounce:   return {"DECAY", 1, 0.50f};
        case kStepped:  return {"STEPS", 3, 6.0f / 14.0f};          // 2-16, default 8
        default:        return {"-", 0, 0.0f};
    }
}
// The value text of a stored 0..1 SHAPE PARAM value.
inline int paramShown(int s, float v)   // percent, signed percent or steps, as an integer
{
    const ParamSpec p = paramSpec(s);
    if (p.kind == 1) return s == kSquare ? (int)std::lround(5.0f + 90.0f * v) : (int)std::lround(100.0f * v);
    if (p.kind == 2) return (int)std::lround(-100.0f + 200.0f * v);
    if (p.kind == 3) return 2 + (int)std::lround(14.0f * v);
    return 0;
}

// ---- tempo divisions (SYNC On): 1/64 .. 8 bars, each triplet / straight / dotted (as driftLoop's DriftMod.h) ----
constexpr int kDivs = 30;
constexpr int kDivDefault = 19;   // 1 bar
inline double divBeats(int i, double barBeats)   // length in quarter notes; a bar = barBeats quarter notes
{
    static const double base[10] = {1.0 / 16, 1.0 / 8, 1.0 / 4, 1.0 / 2, 1.0, 2.0, 0.0, 0.0, 0.0, 0.0};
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

inline float clamp1(float x) { return x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x); }

// integer hash -> -1..1 (Perlin gradients; same lattice point = same gradient)
inline float hashGrad(uint32_t seed, int64_t i)
{
    uint32_t h = seed ^ (uint32_t)i ^ (uint32_t)((uint64_t)i >> 32) * 0x9E3779B9u;
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return (float)(h & 0xFFFFFF) / 8388608.0f - 1.0f;
}
// 1D gradient noise at position x (Perlin 2002 fade). Range about -0.5..0.5; scaled by 2 by the caller.
inline float perlin1(uint32_t seed, double x)
{
    const double fl = std::floor(x);
    const int64_t i = (int64_t)fl;
    const float t = (float)(x - fl);
    const float g0 = hashGrad(seed, i), g1 = hashGrad(seed, i + 1);
    const float f = t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
    const float a = g0 * t, b = g1 * (t - 1.0f);
    return a + (b - a) * f;
}

// Output scaling (user 2026-12-09: rescale to about +-1). Measured offline (1,000,000 steps of 0.01 cycle from the
// restart point, after 5,000 steps) at SHAPE PARAM 0, 0.1 .. 1: the low and high of the raw output. Lorenz is scaled
// symmetrically; below 0.2 it settles on one side (r < 24.7), so those points use the 0.2 scale.
inline float tabAt(const float* t, float p)
{
    const float f = (p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p)) * 10.0f;
    const int i = f >= 10.0f ? 9 : (int)f;
    return t[i] + (t[i + 1] - t[i]) * (f - (float)i);
}
inline float scaled(float v, const float* lo, const float* hi, float p)
{
    const float l = tabAt(lo, p), h = tabAt(hi, p);
    return clamp1(h > l ? (2.0f * v - (l + h)) / (h - l) : 0.0f);
}
static const float kLorS[11] = {16.5173f, 16.5173f, 16.5173f, 17.7358f, 18.4152f, 19.1886f, 19.8574f, 20.5593f, 21.0607f, 22.1566f, 22.5644f};
static const float kRosLo[11] = {-3.0867f, -3.8275f, -5.0975f, -5.9889f, -7.0365f, -7.9950f, -8.9475f, -9.8943f, -10.8359f, -11.7728f, -12.6976f};
static const float kRosHi[11] = {3.9032f, 4.8946f, 6.4735f, 7.6130f, 8.9027f, 10.0826f, 11.2419f, 12.3816f, 13.5040f, 14.6100f, 15.6941f};
static const float kHenLo[11] = {-0.6564f, -0.7092f, -0.8717f, -0.9232f, -0.9819f, -1.0326f, -1.0793f, -1.1338f, -1.1842f, -1.2345f, -1.2846f};
static const float kHenHi[11] = {1.2750f, 1.2655f, 1.3081f, 1.3027f, 1.3001f, 1.2950f, 1.2889f, 1.2856f, 1.2812f, 1.2770f, 1.2730f};
static const float kFraLo[11] = {-0.9938f, -0.8971f, -0.8201f, -0.7798f, -0.7452f, -0.7111f, -0.6775f, -0.6453f, -0.6146f, -0.5923f, -0.6016f};
static const float kFraHi[11] = {0.9808f, 0.8836f, 0.7936f, 0.7378f, 0.6981f, 0.6726f, 0.6512f, 0.6360f, 0.6443f, 0.6521f, 0.6590f};

struct Core
{
    double ph = 0.0;          // 0..1, phase of the running cycle (without the PHASE offset)
    double cycles = 0.0;      // cycles since the last restart (noise position; display)
    float r0 = 0.0f, r1 = 0.0f;
    uint32_t rng = 0x12345u, seed = 0x2545F491u;
    // noise / chaos state
    float drift = 0.0f;
    double lx = 1.0, ly = 1.0, lz = 20.0;          // Lorenz
    double rx = 1.0, ry = 0.0, rz = 0.0;           // Roessler
    float logi = 0.4f, hx = 0.0f, hy = 0.0f;       // Logistic, Henon
    uint8_t reg = 0x5Au;                           // Turing
    float held = 0.0f;                             // the stepped value of the map shapes (Logistic, Henon, Turing)
    float startOff = 0.0f;                         // setSeed(): shifts the chaotic start point (0 = the default point)
    uint32_t rng0 = 0x12345u;                      // the random state that restart() goes back to

    // Give this LFO its own fixed seed (driftMod: one per LFO, user 2026-12-10). Without a call the defaults stay.
    // The same seed always gives the same movement; restart() goes back to this seed's start.
    void setSeed(uint32_t s)
    {
        uint32_t h = s * 0x9E3779B9u + 0x7F4A7C15u;
        h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13;
        seed = h | 1u;
        rng0 = (h * 2654435761u) | 1u;
        startOff = (float)((h >> 8) & 0xFFFF) / 65535.0f;   // 0..1
        rng = rng0;
        restart();
    }

    float rnd()   // -1..1 (xorshift32)
    {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        return (float)(rng & 0xFFFFFF) / 8388608.0f - 1.0f;
    }
    float gauss() { return (rnd() + rnd() + rnd()) * 0.577f; }   // about unit variance (sum of 3 uniforms)

    // Only the phase back to 0: the noise and chaos keep flowing (driftMod RESET / RESTART, user 2026-12-10).
    void resetPhase() { ph = 0.0; }

    // Start again from a fixed point: repeatable for the chaotic shapes.
    void restart()
    {
        ph = 0.0; cycles = 0.0;
        drift = 0.0f;
        lx = 1.0 + 2.0 * startOff; ly = 1.0 - startOff; lz = 20.0;
        rx = 1.0 + startOff; ry = startOff; rz = 0.0;
        logi = 0.4f + 0.2f * startOff; hx = 0.1f * startOff; hy = 0.0f; reg = (uint8_t)(0x5Au ^ (uint8_t)(startOff * 255.0f)); held = 0.0f;
        if (startOff != 0.0f) rng = rng0;   // a seeded LFO repeats its own random values too
    }

    // One step of a map shape (at each cycle start).
    void mapStep(int shape, float p)
    {
        switch (shape)
        {
            case kLogistic:
            {
                const float r = 2.9f + 1.1f * p;
                logi = r * logi * (1.0f - logi);
                if (!(logi > 1e-6f && logi < 1.0f - 1e-6f)) logi = 0.3f + 0.4f * (0.5f + 0.5f * rnd());   // fell on a fixed point
                held = 2.0f * logi - 1.0f;
                break;
            }
            case kHenon:
            {
                const float a = 1.0f + 0.4f * p, b = 0.3f;
                const float nx = 1.0f - a * hx * hx + hy, ny = b * hx;
                hx = nx; hy = ny;
                if (!(std::fabs(hx) < 10.0f)) { hx = 0.0f; hy = 0.0f; }   // escaped (or NaN): start again
                held = scaled(hx, kHenLo, kHenHi, p);
                break;
            }
            case kTuring:
            {
                int bit = (reg >> 7) & 1;
                if (0.5f + 0.5f * rnd() < p) bit ^= 1;   // CHANGE = flip probability: 0 % locked loop, 50 % random
                reg = (uint8_t)((reg << 1) | bit);
                held = reg / 127.5f - 1.0f;
                break;
            }
            default: break;
        }
    }

    // advance by dt cycles. shape/p: the chaotic shapes integrate; p = SHAPE PARAM 0..1.
    void advance(double dt, int shape, float p)
    {
        if (!(dt > 0.0)) return;
        if (dt > 64.0) dt = 64.0;   // a huge step (stall): keep the work bounded
        cycles += dt;
        ph += dt;
        int wraps = 0;
        if (ph >= 1.0)
        {
            const double w = std::floor(ph);
            ph -= w;
            wraps = w > 8.0 ? 8 : (int)w;
            const int steps = wraps > 2 ? 2 : wraps;
            for (int k = 0; k < steps; ++k) { r0 = r1; r1 = rnd(); }
            for (int k = 0; k < wraps; ++k) mapStep(shape, p);
        }
        switch (shape)
        {
            case kDrift:
            {
                // Ornstein-Uhlenbeck in cycles: PULL 0..1 -> theta 0.2..10 per cycle; stationary std about 0.4
                const float theta = 0.2f + 9.8f * p * p;
                const float sigma = 0.4f * std::sqrt(2.0f * theta);
                const int n = dt > 0.05 ? (int)std::ceil(dt / 0.05) : 1;
                const float h = (float)(dt / n);
                for (int k = 0; k < n && k < 64; ++k) drift += -theta * drift * h + sigma * std::sqrt(h) * gauss();
                drift = clamp1(drift);
                break;
            }
            case kLorenz:
            {
                const double s = 10.0, r = 20.0 + 15.0 * p, b = 8.0 / 3.0;
                double T = dt * 1.0;   // time units per cycle
                int n = (int)std::ceil(T / 0.01);
                if (n > 64) n = 64;
                const double h = T / n;
                for (int k = 0; k < n; ++k)
                {
                    auto f = [&](double x, double y, double z, double& dx, double& dy, double& dz) { dx = s * (y - x); dy = x * (r - z) - y; dz = x * y - b * z; };
                    double k1x, k1y, k1z, k2x, k2y, k2z, k3x, k3y, k3z, k4x, k4y, k4z;
                    f(lx, ly, lz, k1x, k1y, k1z);
                    f(lx + 0.5 * h * k1x, ly + 0.5 * h * k1y, lz + 0.5 * h * k1z, k2x, k2y, k2z);
                    f(lx + 0.5 * h * k2x, ly + 0.5 * h * k2y, lz + 0.5 * h * k2z, k3x, k3y, k3z);
                    f(lx + h * k3x, ly + h * k3y, lz + h * k3z, k4x, k4y, k4z);
                    lx += h / 6.0 * (k1x + 2 * k2x + 2 * k3x + k4x);
                    ly += h / 6.0 * (k1y + 2 * k2y + 2 * k3y + k4y);
                    lz += h / 6.0 * (k1z + 2 * k2z + 2 * k3z + k4z);
                }
                if (!(std::fabs(lx) < 1e3 && std::fabs(ly) < 1e3 && std::fabs(lz) < 1e3)) { lx = 1.0; ly = 1.0; lz = 20.0; }
                break;
            }
            case kRoessler:
            {
                const double a = 0.2, bb = 0.2, c = 2.0 + 6.0 * p;
                double T = dt * 6.0;   // about one turn per cycle
                int n = (int)std::ceil(T / 0.05);
                if (n > 64) n = 64;
                const double h = T / n;
                for (int k = 0; k < n; ++k)
                {
                    auto f = [&](double x, double y, double z, double& dx, double& dy, double& dz) { dx = -y - z; dy = x + a * y; dz = bb + z * (x - c); };
                    double k1x, k1y, k1z, k2x, k2y, k2z, k3x, k3y, k3z, k4x, k4y, k4z;
                    f(rx, ry, rz, k1x, k1y, k1z);
                    f(rx + 0.5 * h * k1x, ry + 0.5 * h * k1y, rz + 0.5 * h * k1z, k2x, k2y, k2z);
                    f(rx + 0.5 * h * k2x, ry + 0.5 * h * k2y, rz + 0.5 * h * k2z, k3x, k3y, k3z);
                    f(rx + h * k3x, ry + h * k3y, rz + h * k3z, k4x, k4y, k4z);
                    rx += h / 6.0 * (k1x + 2 * k2x + 2 * k3x + k4x);
                    ry += h / 6.0 * (k1y + 2 * k2y + 2 * k3y + k4y);
                    rz += h / 6.0 * (k1z + 2 * k2z + 2 * k3z + k4z);
                }
                if (!(std::fabs(rx) < 1e3 && std::fabs(ry) < 1e3 && std::fabs(rz) < 1e3)) { rx = 1.0; ry = 0.0; rz = 0.0; }
                break;
            }
            default: break;
        }
    }

    // value -1..1. phaseOff in turns (0..1); p = SHAPE PARAM 0..1 (Square: PW 5-95 %).
    float value(int shape, float phaseOff, float p) const
    {
        double pp = ph + phaseOff;
        pp -= std::floor(pp);
        const float x = (float)pp;
        switch (shape)
        {
            case kSine: return std::sin(6.2831853f * x);
            case kTri: return x < 0.25f ? 4.0f * x : x < 0.75f ? 2.0f - 4.0f * x : 4.0f * x - 4.0f;
            case kSaw: return 2.0f * x - 1.0f;
            case kInvSaw: return 1.0f - 2.0f * x;
            case kSquare: return x < (0.05f + 0.9f * p) ? 1.0f : -1.0f;
            case kStepRnd: return r1;
            case kSmoothRnd: { const float t = 0.5f - 0.5f * std::cos(3.14159265f * (float)ph); return r0 + (r1 - r0) * t; }
            case kPerlin: return clamp1(2.0f * perlin1(seed, cycles + phaseOff));
            case kFractal:
            {
                float sum = 0.0f, w = 1.0f, norm = 0.0f;
                for (int o = 0; o < 4; ++o)
                {
                    sum += w * perlin1(seed + 0x1000193u * (uint32_t)o, (cycles + phaseOff) * (double)(1 << o));
                    norm += w;
                    w *= p;
                }
                return scaled(2.0f * sum / norm, kFraLo, kFraHi, p);
            }
            case kDrift: return drift;
            case kLorenz: return clamp1((float)lx / tabAt(kLorS, p));
            case kRoessler: return scaled((float)rx, kRosLo, kRosHi, p);
            case kLogistic: case kHenon: case kTuring: return held;
            case kExpRamp:
            {
                const float c = 2.0f * p - 1.0f;   // -1..1
                const float e = 1.0f + 3.0f * std::fabs(c);
                const float y = c >= 0.0f ? std::pow(x, e) : 1.0f - std::pow(1.0f - x, e);
                return 2.0f * y - 1.0f;
            }
            case kShark:
            {
                const float k = 0.5f + 8.0f * p;
                const float d = 1.0f - std::exp(-k);
                const float y = x < 0.5f ? (1.0f - std::exp(-k * 2.0f * x)) / d : 1.0f - (1.0f - std::exp(-k * (2.0f * x - 1.0f))) / d;
                return 2.0f * y - 1.0f;
            }
            case kBounce:
            {
                // a ball dropped at the cycle start: bounce heights e^(2k), durations e^k, 12 bounces fill the cycle
                const float e = 0.85f - 0.7f * p;   // DECAY 0 % = lively, 100 % = dies fast
                float total = 0.0f, d = 1.0f;
                for (int k = 0; k < 12; ++k) { total += d; d *= e; }
                float t = x * total, dk = 1.0f, hk = 1.0f;
                for (int k = 0; k < 12; ++k)
                {
                    if (t < dk) { const float u = t / dk; return 2.0f * hk * 4.0f * u * (1.0f - u) - 1.0f; }
                    t -= dk; dk *= e; hk *= e * e;
                }
                return -1.0f;
            }
            case kStepped:
            {
                const int n = 2 + (int)std::lround(14.0f * p);
                const float s = 0.5f + 0.5f * std::sin(6.2831853f * x);
                return 2.0f * std::round(s * (float)(n - 1)) / (float)(n - 1) - 1.0f;
            }
            default: return 0.0f;
        }
    }
};

} // namespace mshape

#endif
