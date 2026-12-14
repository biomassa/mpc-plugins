// Unit tests of dm_engine.h and common/mod_shapes.h (no host, no threads).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "dm_engine.h"

static int fails = 0, checks = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)
static bool near(double a, double b, double e = 1e-3) { return std::fabs(a - b) <= e; }

using namespace dme;

static void run(Bank& b, double seconds, const LfoSet* ls, const EnvSet* es, TransportIn t = {})
{
    const double dt = 128.0 / 44100.0;
    for (double s = 0; s < seconds; s += dt) b.tick(dt, t, ls, es);
}

static void testShapesRange()
{
    // every shape stays in -1..1 and is finite for any SHAPE PARAM, also with big steps
    for (int sh = 0; sh < mshape::kShapes; ++sh)
        for (float p : {0.0f, 0.3f, 0.53f, 1.0f})
        {
            mshape::Core c;
            bool ok = true;
            float lo = 9, hi = -9;
            for (int k = 0; k < 20000; ++k)
            {
                c.advance(k % 97 == 0 ? 3.7 : 0.013, sh, p);
                const float v = c.value(sh, 0.25f, p);
                if (!(v >= -1.0f && v <= 1.0f)) ok = false;
                lo = std::fmin(lo, v); hi = std::fmax(hi, v);
            }
            char m[96];
            std::snprintf(m, sizeof m, "shape %s p %.2f in -1..1", mshape::shapeName(sh), p);
            CHECK(ok, m);
            // the shapes move (not stuck), except Square at extreme PW is still two values
            std::snprintf(m, sizeof m, "shape %s p %.2f moves (lo %.3f hi %.3f)", mshape::shapeName(sh), p, lo, hi);
            const bool settles = sh == mshape::kLogistic && p == 0.0f;   // r 2.9: a fixed point by design
            CHECK(settles || hi - lo > 0.2f, m);
        }
}

static void testRescaled()
{
    // user 2026-12-09: Lorenz (chaotic part), Roessler, Henon, Fractal use about +-1 at every SHAPE PARAM value
    const int sh[4] = {mshape::kLorenz, mshape::kRoessler, mshape::kHenon, mshape::kFractal};
    for (int s : sh)
        for (float p : {0.0f, 0.35f, 0.53f, 0.8f, 1.0f})
        {
            if (s == mshape::kLorenz && p < 0.33f) continue;   // r < 24.7 settles: no full swing by nature
            mshape::Core c;
            float lo = 9, hi = -9;
            for (int k = 0; k < 300000; ++k) { c.advance(0.01, s, p); if (k < 5000) continue; const float v = c.value(s, 0, p); lo = std::fmin(lo, v); hi = std::fmax(hi, v); }
            char m[96];
            std::snprintf(m, sizeof m, "%s p %.2f rescaled to about +-1 (lo %.2f hi %.2f)", mshape::shapeName(s), p, lo, hi);
            CHECK(lo < -0.85f && hi > 0.85f, m);
        }
}

static void testSeeds()
{
    // user 2026-12-10: random seeds per LFO: new at every load (each Bank / reseed()), new at each RESTART / RESET
    LfoSet ls[kL];
    EnvSet es[kEnv];
    for (int sh : {(int)mshape::kPerlin, (int)mshape::kDrift, (int)mshape::kLorenz, (int)mshape::kStepRnd, (int)mshape::kTuring})
    {
        Bank c, d;
        for (int i = 0; i < kL; ++i) { ls[i] = LfoSet(); ls[i].shape = sh; ls[i].gate = kGateAlways; ls[i].onset = 0; ls[i].rateHz = 3.0f; ls[i].sp = 0.6f; }
        // compare the whole 2 s movement (a stepped shape can match at one moment by chance)
        int diff12 = 0, diffLoad = 0;
        const double dt = 128.0 / 44100.0;
        for (double t = 0; t < 2.0; t += dt)
        {
            c.tick(dt, TransportIn{}, ls, es);
            d.tick(dt, TransportIn{}, ls, es);
            if (std::fabs(c.lfo[0].out - c.lfo[1].out) > 1e-4f) ++diff12;
            if (std::fabs(c.lfo[3].out - d.lfo[3].out) > 1e-4f) ++diffLoad;
        }
        char m[96];
        std::snprintf(m, sizeof m, "%s: LFO 1 and LFO 2 differ (%d blocks)", mshape::shapeName(sh), diff12);
        CHECK(diff12 > 100, m);
        std::snprintf(m, sizeof m, "%s: another load (new Bank) moves differently (%d blocks)", mshape::shapeName(sh), diffLoad);
        CHECK(diffLoad > 100, m);
        const uint32_t s0 = c.lfo[2].core.seed;
        c.reseed();
        std::snprintf(m, sizeof m, "%s: reseed() (a project load) draws new seeds", mshape::shapeName(sh));
        CHECK(c.lfo[2].core.seed != s0, m);
    }
    // user 2026-12-10: RESET / RESTART set the phase only: the noise / chaos state and the seed do not change
    Bank r;
    int notes[16];
    for (int i = 0; i < 16; ++i) notes[i] = 72 + i;
    for (int i = 0; i < kL; ++i) { ls[i] = LfoSet(); ls[i].shape = mshape::kLorenz; ls[i].restart = true; ls[i].onset = 0; ls[i].gate = kGatePad; }
    ls[1].shape = mshape::kSaw; ls[1].reset = true; ls[1].gate = kGateAlways; ls[1].rateHz = 1.0f;
    ls[2].reset = true; ls[2].gate = kGateAlways;
    run(r, 0.4, ls, es);
    const uint32_t a1 = r.lfo[0].core.seed;
    const double lx0 = r.lfo[0].core.lx;
    r.note(84, 100, true, notes, ls, es);   // LFO 1 = pad 13 (user 2026-12-13)
    CHECK(r.lfo[0].core.seed == a1 && r.lfo[0].core.lx == lx0, "RESTART: the chaos state and the seed stay (no jump)");
    const uint32_t b2 = r.lfo[2].core.seed;
    const double lx2 = r.lfo[2].core.lx;
    TransportIn t; t.playing = true;
    r.tick(0.0001, t, ls, es);
    CHECK(r.lfo[2].core.seed == b2 && std::fabs(r.lfo[2].core.lx - lx2) < 0.05, "RESET: the chaos flows on (no jump)");
    CHECK(r.lfo[1].core.ph < 0.01, "RESET: a repeating shape (Saw) goes back to PHASE");
}

static void testShapeValues()
{
    mshape::Core c;
    CHECK(near(c.value(mshape::kSine, 0.25f, 0), 1.0), "sine at 1/4 = 1");
    CHECK(near(c.value(mshape::kSquare, 0.0f, (50 - 5) / 90.0f), 1.0), "square starts high");
    CHECK(near(c.value(mshape::kSquare, 0.6f, (50 - 5) / 90.0f), -1.0), "square low after PW 50 %");
    CHECK(near(c.value(mshape::kSaw, 0.5f, 0), 0.0), "saw centre");
    CHECK(near(c.value(mshape::kSquare, 0.3f, 0.0f), -1.0), "square PW 5 %: low at 0.3");
    CHECK(near(c.value(mshape::kSquare, 0.9f, 1.0f), 1.0), "square PW 95 %: high at 0.9");
    // stepped: 2 steps -> only -1 or 1
    for (float x = 0; x < 1; x += 0.01f) { const float v = c.value(mshape::kStepped, x, 0.0f); CHECK(near(std::fabs(v), 1.0), "stepped 2 levels"); }
    // exp ramp: +100 % curve is below the straight ramp in the middle, -100 % above
    CHECK(c.value(mshape::kExpRamp, 0.5f, 1.0f) < -0.5f, "exp ramp + slow start");
    CHECK(c.value(mshape::kExpRamp, 0.5f, 0.0f) > 0.5f, "exp ramp - fast start");
    // shark: 0 at start, top at the middle
    CHECK(near(c.value(mshape::kShark, 0.0f, 0.5f), -1.0), "shark start");
    CHECK(near(c.value(mshape::kShark, 0.4999f, 0.5f), 1.0, 2e-3), "shark top");
    // perlin: 0 at lattice points (gradient noise)
    CHECK(near(c.value(mshape::kPerlin, 0.0f, 0), 0.0), "perlin 0 at integers");
    // turing at CHANGE 0: the 8-step loop repeats exactly
    mshape::Core t;
    float a[16];
    for (int k = 0; k < 16; ++k) { t.advance(1.0, mshape::kTuring, 0.0f); a[k] = t.value(mshape::kTuring, 0, 0.0f); }
    bool loop = true;
    for (int k = 0; k < 8; ++k) if (a[k] != a[k + 8]) loop = false;
    CHECK(loop, "turing CHANGE 0 loops in 8 steps");
    // logistic at CHAOS 0 (r 2.9): settles to the fixed point 1 - 1/r
    mshape::Core l;
    for (int k = 0; k < 200; ++k) l.advance(1.0, mshape::kLogistic, 0.0f);
    CHECK(near(l.value(mshape::kLogistic, 0, 0.0f), 2.0 * (1.0 - 1.0 / 2.9) - 1.0, 1e-3), "logistic r 2.9 fixed point");
    // lorenz below r 24.7 (CHAOS 0 = r 20) settles to one side: no more sign changes late
    mshape::Core z;
    for (int k = 0; k < 4000; ++k) z.advance(0.05, mshape::kLorenz, 0.0f);
    int flips = 0; float prev = z.value(mshape::kLorenz, 0, 0.0f);
    for (int k = 0; k < 2000; ++k) { z.advance(0.05, mshape::kLorenz, 0.0f); const float v = z.value(mshape::kLorenz, 0, 0.0f); if ((v > 0) != (prev > 0)) ++flips; prev = v; }
    CHECK(flips == 0, "lorenz r 20 settles");
    mshape::Core z2;
    flips = 0; prev = 0;
    for (int k = 0; k < 6000; ++k) { z2.advance(0.05, mshape::kLorenz, 0.53f); const float v = z2.value(mshape::kLorenz, 0, 0.53f); if (k > 100 && (v > 0) != (prev > 0)) ++flips; prev = v; }
    CHECK(flips > 5, "lorenz r 28 flips between lobes");
    // restart makes the chaos repeatable
    mshape::Core r1, r2;
    for (int k = 0; k < 500; ++k) r1.advance(0.03, mshape::kRoessler, 0.7f);
    r1.restart();
    for (int k = 0; k < 300; ++k) { r1.advance(0.03, mshape::kRoessler, 0.7f); r2.advance(0.03, mshape::kRoessler, 0.7f); }
    CHECK(near(r1.value(mshape::kRoessler, 0, 0.7f), r2.value(mshape::kRoessler, 0, 0.7f), 1e-6), "restart repeats roessler");
}

static void testLfoGate()
{
    Bank b;
    LfoSet ls[kL];
    EnvSet es[kEnv];
    int notes[16];
    for (int i = 0; i < 16; ++i) notes[i] = 72 + i;
    ls[0].shape = mshape::kSquare; ls[0].sp = (50 - 5) / 90.0f; ls[0].rateHz = 0.01f;   // +1 for a long time
    ls[0].onset = 0.1f; ls[0].release = 0.5f;
    run(b, 0.2, ls, es);
    CHECK(near(b.lfo[0].out, 0.0), "PAD gate closed: no output");
    b.note(84, 100, true, notes, ls, es);   // LFO 1-4 = notes 84-87 (pads 13-16, user 2026-12-13)
    run(b, 0.05, ls, es);
    CHECK(b.lfo[0].out > 0.3f && b.lfo[0].out < 0.7f, "ONSET half way after 50 ms of 100 ms");
    run(b, 0.005, ls, es);
    {
        const float a = b.lfo[0].out;   // S-curve: steeper in the middle than at the start
        run(b, 0.01, ls, es);
        CHECK(b.lfo[0].out - a > 0.12f, "ONSET S-curve: about 1.5x the linear slope in the middle");
    }
    run(b, 0.1, ls, es);
    CHECK(near(b.lfo[0].out, 1.0), "full after ONSET");
    b.note(84, 0, false, notes, ls, es);
    run(b, 0.25, ls, es);
    CHECK(b.lfo[0].out > 0.4f && b.lfo[0].out < 0.6f, "RELEASE half way after 250 ms of 500 ms");
    run(b, 0.3, ls, es);
    CHECK(near(b.lfo[0].out, 0.0), "closed after RELEASE");
    // LATCH
    for (int i = 1; i < kL; ++i) b.lfo[i].core.restart();   // the test LFOs start at phase 0 (square high)
    ls[1] = ls[0]; ls[1].gate = kGateLatch; ls[1].onset = 0; ls[1].release = 0;
    b.note(85, 100, true, notes, ls, es); b.note(85, 0, false, notes, ls, es);
    run(b, 0.01, ls, es);
    CHECK(near(b.lfo[1].out, 1.0), "LATCH: open after tap");
    b.allNotesOff(ls, es);
    run(b, 0.01, ls, es);
    CHECK(near(b.lfo[1].out, 1.0), "LATCH stays open on Stop");
    b.note(85, 100, true, notes, ls, es);
    run(b, 0.01, ls, es);
    CHECK(near(b.lfo[1].out, 0.0), "LATCH: second tap closes");
    // ALWAYS
    ls[2] = ls[1]; ls[2].gate = kGateAlways;
    run(b, 0.01, ls, es);
    CHECK(near(b.lfo[2].out, 1.0), "ALWAYS open without pads");
    // PAD + Stop closes
    ls[3] = ls[1]; ls[3].gate = kGatePad;
    b.note(87, 100, true, notes, ls, es);
    run(b, 0.01, ls, es);
    CHECK(near(b.lfo[3].out, 1.0), "PAD open while held");
    b.allNotesOff(ls, es);
    run(b, 0.01, ls, es);
    CHECK(near(b.lfo[3].out, 0.0), "PAD closes on Stop");
    // VEL, UNIPOLAR, RESTART: a second bank (4 LFOs since the split, user 2026-12-13)
    Bank b2;
    LfoSet l2[kL];
    for (int i = 0; i < kL; ++i) { b2.lfo[i].core.restart(); l2[i] = ls[3]; }
    l2[0].vel = true;
    b2.note(84, 64, true, notes, l2, es);
    run(b2, 0.01, l2, es);
    CHECK(near(b2.lfo[0].out, 64.0 / 127.0), "VEL scales the depth");
    // UNIPOLAR square low = 0
    l2[1].bipolar = false; l2[1].phase = 0.75f;
    b2.note(85, 100, true, notes, l2, es);
    run(b2, 0.01, l2, es);
    CHECK(near(b2.lfo[1].out, 0.0), "UNIPOLAR low = 0");
    // RESTART: the phase starts again at the gate opening
    l2[2].shape = mshape::kSaw; l2[2].rateHz = 1.0f; l2[2].restart = true;
    run(b2, 0.6, l2, es);
    b2.note(86, 100, true, notes, l2, es);
    run(b2, 0.01, l2, es);
    CHECK(b2.lfo[2].core.ph < 0.02, "RESTART: phase 0 at gate open");
}

static void testLfoSync()
{
    Bank b;
    LfoSet ls[kL];
    EnvSet es[kEnv];
    ls[0].sync = true; ls[0].div = 13; ls[0].gate = kGateAlways;   // 1/4 = one beat
    CHECK(near(lfoCps(ls[0], 120, 4), 2.0), "1/4 at 120 bpm = 2 Hz");
    ls[0].div = 19;
    CHECK(near(lfoCps(ls[0], 120, 4), 0.5), "1 bar at 120 bpm = 0.5 Hz");
    ls[0].div = 12;
    CHECK(near(lfoCps(ls[0], 120, 4), 3.0), "1/4T = 3 Hz");
    // SYNC + RESET: phase follows the bar position while playing
    ls[0].div = 13; ls[0].reset = true;
    TransportIn t; t.playing = true; t.ppqValid = true; t.bpm = 120; t.ppq = 10.25;
    b.tick(0.001, t, ls, es);
    CHECK(near(b.lfo[0].core.ph, 0.25), "SYNC+RESET locks to ppq");
    // RESET on play start (free running)
    ls[1].reset = true; ls[1].rateHz = 1.0f; ls[1].gate = kGateAlways;
    TransportIn s;
    for (int k = 0; k < 100; ++k) b.tick(0.003, s, ls, es);
    CHECK(b.lfo[1].core.ph > 0.2, "free LFO runs");
    s.playing = true;
    b.tick(0.003, s, ls, es);
    CHECK(b.lfo[1].core.ph < 0.01, "RESET on play start");
}

static void testEnv()
{
    Bank b;
    LfoSet ls[kL];
    EnvSet es[kEnv];
    int notes[16];
    for (int i = 0; i < 16; ++i) notes[i] = 72 + i;
    // default: rise and fall, ONE-SHOT, 2 s
    run(b, 0.1, ls, es);
    CHECK(near(b.env[0].out, 0.0), "rest before the first hit = first point");
    b.note(72, 100, true, notes, ls, es);
    run(b, 1.0, ls, es);
    CHECK(near(b.env[0].out, 1.0, 0.01), "top at the middle");
    b.note(72, 0, false, notes, ls, es);
    run(b, 0.5, ls, es);
    CHECK(b.env[0].running(), "ONE-SHOT goes on after release");
    run(b, 1.0, ls, es);
    CHECK(!b.env[0].running() && near(b.env[0].out, 0.0), "ended: last point");
    // ONE-SHOT ending high keeps the last point
    es[1].n = 2; es[1].x[0] = 0; es[1].x[1] = 1; es[1].y[0] = 0.2f; es[1].y[1] = 0.9f; es[1].timeSec = 0.1f;
    b.note(73, 100, true, notes, ls, es);
    run(b, 0.3, ls, es);
    CHECK(near(b.env[1].out, 0.9), "ONE-SHOT holds its last point");
    // retrigger restarts from the first point
    b.note(73, 100, true, notes, ls, es);
    run(b, 0.001, ls, es);
    CHECK(b.env[1].out < 0.25f, "retrigger: back to the first point");
    // SUSTAIN: holds at the sus point while held
    es[2].n = 4; float x[4] = {0, 0.2f, 0.6f, 1}, y[4] = {0, 1, 0.5f, 0};
    std::memcpy(es[2].x, x, sizeof x); std::memcpy(es[2].y, y, sizeof y);
    es[2].mode = kSustain; es[2].sus = 2; es[2].timeSec = 1.0f;
    b.note(74, 100, true, notes, ls, es);
    run(b, 3.0, ls, es);
    CHECK(b.env[2].st == Env::kHold && near(b.env[2].out, 0.5), "SUSTAIN holds at point 3");
    b.note(74, 0, false, notes, ls, es);
    run(b, 0.2, ls, es);
    CHECK(b.env[2].out < 0.5f && b.env[2].running(), "SUSTAIN: rest after release");
    run(b, 0.5, ls, es);
    CHECK(near(b.env[2].out, 0.0), "SUSTAIN ended");
    // SUSTAIN released before the sus point: runs to the end without stopping
    b.note(74, 100, true, notes, ls, es);
    run(b, 0.1, ls, es);
    b.note(74, 0, false, notes, ls, es);
    run(b, 1.2, ls, es);
    CHECK(!b.env[2].running(), "SUSTAIN released early: runs through");
    // LOOP: repeats while held, released -> first point
    es[3] = es[0]; es[3].mode = kLoop; es[3].timeSec = 0.5f;
    b.note(75, 100, true, notes, ls, es);
    run(b, 1.6, ls, es);
    CHECK(b.env[3].running(), "LOOP still running while held");
    b.note(75, 0, false, notes, ls, es);
    run(b, 0.01, ls, es);
    CHECK(b.env[3].st == Env::kReleased && near(b.env[3].out, 0.0), "LOOP released: first point");
    // LOOP + Stop acts as released
    b.note(75, 100, true, notes, ls, es);
    run(b, 0.1, ls, es);
    b.allNotesOff(ls, es);
    run(b, 0.01, ls, es);
    CHECK(!b.env[3].running(), "LOOP stops on Stop");
    // BIPOLAR + VEL
    es[4] = es[1]; es[4].bipolar = true; es[4].vel = true;
    b.note(76, 127, true, notes, ls, es);
    run(b, 0.3, ls, es);
    CHECK(near(b.env[4].out, 0.8), "BIPOLAR 0.9 -> +0.8");
    // SYNC time: 1 bar at 120 bpm = 2 s
    es[5].sync = true; es[5].div = 19;
    CHECK(near(envPps(es[5], 120, 4), 0.5), "env 1 bar = 0.5 passes/s");
}

static void testMix()
{
    Target s[kAllSlots];
    float out[kMods] = {}, amt[kAllSlots] = {}, centre[kAllSlots] = {}, vals[kAllSlots];
    mix(s, out, amt, centre, vals);
    bool none = true;
    for (float v : vals) if (v >= 0) none = false;
    CHECK(none, "no targets, no values");
    // env 0 slot 0 and lfo 0 slot 1 on the same target: summed around one centre
    s[0] = {1, 256, 4100}; centre[0] = 0.5f; amt[0] = 1.0f; out[0] = 0.4f;
    const int j = (kEnv + 0) * kSlots + 1;   // LFO 1 (modulator 12) slot 2
    s[j] = {1, 256, 4100}; centre[j] = 0.5f; amt[j] = -0.25f; out[kEnv] = 0.8f;
    mix(s, out, amt, centre, vals);
    CHECK(near(vals[0], 0.5 + 0.4 - 0.25 * 0.8), "two slots summed (100 % = the full range, user 2026-12-10)");
    CHECK(vals[j] < 0, "second slot is not a lead");
    // clipping
    amt[0] = 1.0f; out[0] = 1.0f; amt[j] = 1.0f; out[kEnv] = 1.0f;
    mix(s, out, amt, centre, vals);
    CHECK(near(vals[0], 1.0), "clipped at 1");
    // another target on its own
    s[3] = {2, 257, 1100}; centre[3] = 0.2f; amt[3] = 1.0f; out[1] = -1.0f;
    mix(s, out, amt, centre, vals);
    CHECK(near(vals[3], 0.0), "own target, clipped at 0");
    // a UNIPOLAR modulator at 100 % takes a closed target (centre 0) to the top
    Target u[kAllSlots];
    float o2[kMods] = {}, a2[kAllSlots] = {}, c2[kAllSlots] = {}, v2[kAllSlots];
    u[0] = {1, 256, 4200}; a2[0] = 1.0f; o2[0] = 1.0f; c2[0] = 0.0f;
    mix(u, o2, a2, c2, v2);
    CHECK(near(v2[0], 1.0), "UNIPOLAR 100 % from 0 reaches 1");
    o2[0] = 0.5f;
    mix(u, o2, a2, c2, v2);
    CHECK(near(v2[0], 0.5), "half way of the envelope = half the range");
}

// user 2026-12-12: RUN FREE / PLAY (LFO, LOOP envelope) and the envelope GATE (LOOP mode)
static void testRunGate()
{
    LfoSet ls[kL];
    EnvSet es[kEnv];
    TransportIn stop, play;
    play.playing = true;
    // (1) LFO: a periodic shape waits at PHASE while stopped, starts there on Play; a noise shape gives 0 and continues
    {
        Bank b;
        for (int i = 0; i < kL; ++i) { ls[i] = LfoSet(); ls[i].gate = kGateAlways; ls[i].onset = 0; ls[i].rateHz = 1.0f; }
        ls[0].shape = mshape::kSine; ls[0].phase = 0.25f; ls[0].runPlay = true;
        ls[1].shape = mshape::kPerlin; ls[1].runPlay = true;
        ls[2].shape = mshape::kSine; ls[2].phase = 0.25f;   // FREE
        run(b, 0.3, ls, es, stop);
        CHECK(near(b.lfo[0].out, 0.0) && b.lfo[0].core.ph < 1e-9, "RUN PLAY stopped: sine waits at PHASE 1/4 and gives 0 (user 2026-12-14)");
        CHECK(b.lfo[1].out == 0.0f, "RUN PLAY stopped: a noise shape gives 0 (the centre)");
        const double c1 = b.lfo[1].core.cycles;
        CHECK(b.lfo[2].core.ph > 0.25, "RUN FREE: the LFO runs while stopped");
        run(b, 0.1, ls, es, play);
        CHECK(b.lfo[0].core.ph > 0.05 && b.lfo[0].core.ph < 0.15, "RUN PLAY on Play: the sine starts at PHASE");
        CHECK(b.lfo[1].core.cycles > c1, "RUN PLAY on Play: the noise continues");
    }
    // (2) LOOP envelope, RUN PLAY: the first point while stopped, loops again on Play
    {
        Bank b;
        for (int i = 0; i < kEnv; ++i) es[i] = EnvSet();
        es[0].mode = kLoop; es[0].gate = kGateAlways; es[0].runPlay = true; es[0].timeSec = 1.0f;
        es[0].y[0] = 0.2f;
        run(b, 0.3, ls, es, stop);
        CHECK(near(b.env[0].out, 0.0) && b.env[0].ph == 0.0, "LOOP RUN PLAY stopped: 0 (no modulation), at the loop start (user 2026-12-14)");
        run(b, 0.25, ls, es, play);
        CHECK(b.env[0].ph > 0.2 && b.env[0].running(), "LOOP RUN PLAY on Play: the envelope loops");
        run(b, 1.0, ls, es, play);
        CHECK(b.env[0].running(), "LOOP RUN PLAY: still looping after a full pass");
    }
    // (3) GATE: LATCH starts / stops on hits, ALWAYS loops without a pad, PAD as before, other modes ignore GATE
    {
        Bank b;
        int notes[16];
        for (int i = 0; i < 16; ++i) notes[i] = 72 + i;
        for (int i = 0; i < kEnv; ++i) { es[i] = EnvSet(); es[i].mode = kLoop; es[i].timeSec = 1.0f; }
        es[0].gate = kGateLatch;
        es[1].gate = kGateAlways;
        es[2].gate = kGatePad;
        es[3].gate = kGateLatch; es[3].mode = kOneShot;
        b.note(72, 100, true, notes, ls, es); b.note(72, 0, false, notes, ls, es);
        b.note(74, 100, true, notes, ls, es); b.note(74, 0, false, notes, ls, es);
        b.note(75, 100, true, notes, ls, es); b.note(75, 0, false, notes, ls, es);
        run(b, 1.5, ls, es, play);
        CHECK(b.env[0].running(), "LATCH: a hit starts the loop, the release does not stop it");
        CHECK(b.env[1].running(), "ALWAYS: loops without a pad");
        CHECK(!b.env[2].running(), "PAD: the release stops the loop (as before)");
        CHECK(!b.env[3].running(), "1-SHOT ignores GATE: one pass, then it ends");
        b.note(72, 100, true, notes, ls, es); b.note(72, 0, false, notes, ls, es);
        run(b, 0.1, ls, es, play);
        CHECK(!b.env[0].running(), "LATCH: the next hit stops the loop");
        b.note(73, 100, true, notes, ls, es);
        run(b, 0.1, ls, es, play);
        CHECK(b.env[1].running(), "ALWAYS: a hit changes nothing");
    }
}

int main()
{
    testShapesRange();
    testShapeValues();
    testSeeds();
    testRescaled();
    testLfoGate();
    testLfoSync();
    testEnv();
    testMix();
    testRunGate();
    std::printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
