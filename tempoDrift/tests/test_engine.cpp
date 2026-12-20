// tempoDrift engine tests (td_engine.h). Build and run: sh tests/run.sh
// Each check names the user decision it guards (notes/mpc-plugins/tempo-automation-research.md).
#include <cmath>
#include <cstdio>
#include <string>

#include "td_engine.h"

static int fails = 0, checks = 0;
static void check(bool c, const std::string& what)
{
    ++checks;
    if (!c) { ++fails; std::printf("FAIL %s\n", what.c_str()); }
}
static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) <= e; }

using namespace tde;

static Marks marks(std::initializer_list<Mark> l)
{
    Marks m;
    for (const Mark& x : l) m.m[m.n++] = x;
    return m;
}
static constexpr int B = kPosPerBeat;   // one quarter note in mark positions

static void testShapes()
{
    // 4/4, 1 bar loop = 4 beats; marks at beat 0 (100) and beat 2 (140)
    for (int sh = 0; sh < kMarkShapes; ++sh)
    {
        Marks m = marks({{0, 100.0f, kLin}, {2 * B, 140.0f, sh}});   // mark 2's SHAPE = the line arriving at it (round 12)
        float v = 0;
        check(marksAt(m, 0.0, 4.0, &v) && near(v, 100.0f), "mark value at the mark, shape " + std::to_string(sh));
        check(marksAt(m, 1.0, 4.0, &v), "a value in the middle, shape " + std::to_string(sh));
        const float want = sh == kJump ? 100.0f : sh == kLin ? 120.0f : sh == kExp ? 100.0f + 40.0f * 0.125f : 100.0f + 40.0f * (1.0f - 0.125f);
        check(near(v, want), "shape " + std::to_string(sh) + " at half way = " + std::to_string(want) + " (got " + std::to_string(v) + ")");
    }
    // JUMP holds until the next mark, then the next value
    Marks m = marks({{0, 100.0f, kLin}, {2 * B, 140.0f, kJump}});
    float v = 0;
    marksAt(m, 1.999, 4.0, &v); check(near(v, 100.0f), "JUMP (on mark 2) holds mark 1's tempo until mark 2");
    marksAt(m, 2.0, 4.0, &v); check(near(v, 140.0f), "JUMP: mark 2's tempo at its position");
    // the wrapped line into the first mark uses the FIRST mark's SHAPE
    Marks w = marks({{1 * B, 90.0f, kJump}, {3 * B, 130.0f, kLin}});
    marksAt(w, 0.5, 4.0, &v); check(near(v, 130.0f), "the line arriving at the first mark (wrapped) uses its SHAPE (JUMP: holds 130)");
}

static void testWrap()
{
    // marks at beat 1 (90, LIN) and beat 3 (130, LIN); 1-bar loop: from beat 3 to beat 1 of the next pass wraps
    Marks m = marks({{1 * B, 90.0f, kLin}, {3 * B, 130.0f, kLin}});
    float v = 0;
    marksAt(m, 0.0, 4.0, &v);
    check(near(v, 110.0f), "before the first mark: the wrapped segment from the last mark (130 -> 90, half way = 110)");
    marksAt(m, 3.5, 4.0, &v);
    check(near(v, 120.0f), "after the last mark: towards the first mark of the next pass (130 -> 90, a quarter = 120)");
    // a single mark: flat
    Marks one = marks({{2 * B, 77.0f, kLin}});
    marksAt(one, 0.5, 4.0, &v); check(near(v, 77.0f), "one mark: flat");
    // marks after the loop end are not played
    Marks out = marks({{5 * B, 150.0f, kLin}});
    check(!marksAt(out, 1.0, 4.0, &v), "a mark after the loop end (LENGTH shortened) is not played");
}

static void testNoMarks()
{
    Engine e;
    Settings s;
    s.mode = kMarks;
    TransportIn t; t.playing = true; t.ppqValid = true; t.ppq = 1.0;
    Marks none;
    e.tick(0.003, t, s, none, nullptr, 0);
    check(!e.haveOut, "no marks: nothing is sent (round 7)");
}

static void testCurve()
{
    float c[16];
    for (float& x : c) x = kCurveEmpty;   // all empty (0 is a value in RELATIVE)
    float v = 0;
    check(!curveAt(c, 16, 1.0, 4.0, &v), "an all-empty curve sends nothing (ERASE, round 7)");
    c[0] = 100.0f; c[8] = 140.0f;   // 1 bar of 4/4 = 16 points; drawn at 1/16 0 and 8
    check(curveAt(c, 16, 0.0, 4.0, &v) && near(v, 100.0f), "curve: a drawn point");
    curveAt(c, 16, 1.0, 4.0, &v);   // sixteenth 4: half way between point 0 and 8
    check(near(v, 120.0f), "curve: linear between drawn points across empty ones");
    curveAt(c, 16, 3.0, 4.0, &v);   // sixteenth 12: half way from point 8 (140) to point 0 of the next pass (100)
    check(near(v, 120.0f), "curve: wraps over the loop end");
    // long time signatures: at most 256 points, spread over the loop (round 9)
    check(curveCount(16 * 7.0) == 256 && curveCount(16 * 4.0) == 256 && curveCount(4.0) == 16, "curve points: one per 1/16, at most 256");
    static float w[256];
    for (float& x : w) x = kCurveEmpty;
    w[0] = 100.0f; w[128] = 200.0f;   // 16 bars of 7/4 = 112 beats: point 128 = beat 56
    check(curveAt(w, 256, 28.0, 112.0, &v) && near(v, 150.0f), "a 7/4 curve: points spread over the loop (beat 28 = half way to point 128)");
    // SMOOTH 0 % = exact; 100 % lags
    Engine e;
    Settings s; s.mode = kCurve; s.smooth = 0.0f; s.lengthBars = 1;   // 1 bar of 4/4 = the 16 points
    TransportIn t; t.playing = true; t.ppqValid = true; t.bpm = 120.0; t.ppq = 0.0;
    Marks none;
    float d[16]; for (float& x : d) x = 0.0f;
    d[0] = 100.0f; d[1] = 100.0f; d[2] = 200.0f; d[3] = 200.0f; d[4] = 200.0f; d[5] = 200.0f; d[6] = 200.0f; d[7] = 200.0f;
    d[8] = 100.0f; d[15] = 100.0f;
    e.tick(0.003, t, s, none, d, 16);
    t.ppq = 0.75; e.tick(0.003, t, s, none, d, 16);
    check(e.haveOut && near(e.out, 200.0f), "SMOOTH 0 %: the exact curve value");
    Engine f;
    s.smooth = 1.0f;
    t.ppq = 0.0; f.tick(0.003, t, s, none, d, 16);
    t.ppq = 0.75; f.tick(0.003, t, s, none, d, 16);
    check(f.haveOut && f.out < 110.0f, "SMOOTH 100 %: the played tempo lags behind a jump (got " + std::to_string(f.out) + ")");
}

// review TD-1: RESTART resets the phase at a loop wrap, not at a falling tempo step. The MPC's ppqPos is elapsed time x
// the current tempo (measured 2026-12-12), so a tempo step down moves it back a little.
static void testRestartWrap()
{
    Engine e;
    Settings s; s.mode = kDrift; s.centre = 120.0f; s.depth = 20.0f; s.shape = mshape::kSine; s.sync = false; s.rateHz = 0.25f;
    s.restart = true;
    TransportIn t; t.playing = false; t.ppqValid = true; t.bpm = 120.0;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    double T = 60.0;   // seconds since the song start (far from it: about beat 120)
    t.playing = true; t.ppq = T * t.bpm / 60.0;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    int resets = 0;
    for (int i = 0; i < 2000; ++i)   // 10 s: the tempo follows the drift (the falling half too)
    {
        const double before = e.core.ph, step = 0.005 * s.rateHz;
        T += 0.005; t.bpm = e.haveOut ? e.out : t.bpm; t.ppq = T * t.bpm / 60.0;
        e.tick(0.005, t, s, Marks(), nullptr, 0);
        if (before + step < 0.999 && e.core.ph < before + step - 1e-6) ++resets;
    }
    check(resets == 0, "TD-1: falling tempo steps do not reset the phase (" + std::to_string(resets) + " resets)");
    // a real loop wrap: the position goes back 16 beats at a steady tempo
    const double before = e.core.ph;
    T += 0.005; t.ppq = T * t.bpm / 60.0 - 16.0;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    check(e.core.ph < before && e.core.ph < 0.01, "TD-1: a loop wrap still resets the phase (ph " + std::to_string(e.core.ph) + ")");
}

// review TD-5: a loop jump in a block where the tempo also changed is seen (the beat counter takes the MPC position)
static void testJumpWithTempoChange()
{
    Engine e;
    Settings s; s.mode = kMarks;
    TransportIn t; t.playing = false; t.ppqValid = true; t.bpm = 120.0;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    double T = 30.0;   // 60 beats in
    t.playing = true; t.ppq = T * t.bpm / 60.0;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    for (int i = 0; i < 100; ++i) { T += 0.005; t.ppq = T * t.bpm / 60.0; e.tick(0.005, t, s, Marks(), nullptr, 0); }
    // the next block: the tempo changes (as during a tempoDrift ramp) AND the MPC jumps back 16 beats (its loop end)
    T += 0.005; t.bpm = 121.0; t.ppq = T * t.bpm / 60.0 - 16.0;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    check(std::fabs(e.beat - t.ppq) < 1e-6, "TD-5: a loop jump with a tempo change in the same block moves the beat counter (beat "
          + std::to_string(e.beat) + ", MPC " + std::to_string(t.ppq) + ")");
    // a tempo change alone is no jump: the counter keeps counting (the MPC position is rescaled)
    const double b0 = e.beat;
    T += 0.005; t.bpm = 122.0; t.ppq = T * t.bpm / 60.0 - 16.0 * 122.0 / 121.0;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    check(std::fabs(e.beat - (b0 + 0.005 * 121.0 / 60.0)) < 1e-6, "TD-5: a tempo change alone keeps counting");
}

static void testDrift()
{
    Engine e;
    Settings s; s.mode = kDrift; s.centre = 120.0f; s.depth = 8.0f; s.shape = mshape::kSine; s.sync = false; s.rateHz = 1.0f;
    TransportIn t; t.playing = true; t.ppqValid = true; t.bpm = 120.0;
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 400; ++i) { t.ppq = i * 0.01; e.tick(0.005, t, s, Marks(), nullptr, 0); lo = std::fmin(lo, e.out); hi = std::fmax(hi, e.out); }
    check(near(lo, 112.0f, 0.2f) && near(hi, 128.0f, 0.2f), "DRIFT: centre 120 +- depth 8 (got " + std::to_string(lo) + ".." + std::to_string(hi) + ")");
    // stopped: nothing
    t.playing = false;
    e.tick(0.005, t, s, Marks(), nullptr, 0);
    check(!e.haveOut, "DRIFT sends nothing while stopped (round 8)");
}

static void testMacro()
{
    Engine e;
    Settings s; s.mode = kMacro; s.low = 80.0f; s.high = 160.0f; s.macro = 0.5f; s.glide = 0.0f;
    TransportIn t; t.playing = false;   // MACRO also while stopped (round 8)
    e.tick(0.01, t, s, Marks(), nullptr, 0);
    check(e.haveOut && near(e.out, 120.0f), "MACRO 50 % between LOW 80 and HIGH 160 = 120, also while stopped");
    s.glide = 1.0f; s.macro = 1.0f;
    e.tick(0.25, t, s, Marks(), nullptr, 0);   // the target moved to 160: a quarter of the 1 s glide
    check(near(e.out, 130.0f, 0.05f), "GLIDE: a straight ramp, a quarter of the way after a quarter of the time (got " + std::to_string(e.out) + ")");
    e.tick(0.25, t, s, Marks(), nullptr, 0);
    check(near(e.out, 140.0f, 0.05f), "GLIDE: half way after half the time (got " + std::to_string(e.out) + ")");
    e.tick(0.5, t, s, Marks(), nullptr, 0);
    check(near(e.out, 160.0f), "GLIDE: at the target after GLIDE seconds");
}

static void testStopKeeps()
{
    Engine e;
    Settings s; s.mode = kMarks;
    Marks m = marks({{0, 100.0f, kLin}});
    TransportIn t; t.playing = true; t.ppqValid = true; t.ppq = 0.5;
    e.tick(0.003, t, s, m, nullptr, 0);
    check(e.haveOut, "MARKS while playing: a tempo");
    t.playing = false;
    e.tick(0.003, t, s, m, nullptr, 0);
    check(!e.haveOut, "stop keeps the last tempo: nothing is sent while stopped (round 2)");
}

static void testGate()
{
    SendGate g;
    check(g.want(100.0f, 0.0), "the first value is sent");
    g.sent(100.0f, 0.0);
    check(!g.want(100.005f, 1.0), "a change below 0.01 BPM is not sent");
    check(!g.want(101.0f, 0.010), "not again within 20 ms");
    check(g.want(101.0f, 0.020), "after 20 ms a change of >= 0.01 is sent");
    check(g.want(100.01f, 0.5), "a change of exactly 0.01 is sent");
}

static void testClamp()
{
    Engine e;
    Settings s; s.mode = kMarks;
    Marks m = marks({{0, 1500.0f, kLin}});
    TransportIn t; t.playing = true; t.ppqValid = true; t.ppq = 0.0;
    e.tick(0.003, t, s, m, nullptr, 0);
    check(near(e.out, 999.0f), "the output stays in the MPC range 20..999");
}


// The MPC's song position as measured (2026-12-12, /tmp/tempodrift.log): elapsed play time x the CURRENT tempo, so
// every tempo change rescales ppqPos by the tempo ratio. A model of that: ppq = elapsed * bpm / 60.
struct MpcModel
{
    double elapsed = 0.0, bpm = 120.0, offset = 0.0;   // offset: a locate / loop jump in beats
    double ppq() const { return offset + elapsed * bpm / 60.0; }
};

static void testBeatCounter()
{
    // (b) the measured case: two JUMP marks; with the MPC's rescaled position the old engine flipped every block
    Marks m = marks({{0, 108.259f, kJump}, {2 * B, 161.888f, kJump}});
    Engine e;
    Settings s; s.mode = kMarks; s.lengthBars = 1;
    MpcModel mpc; mpc.bpm = 108.259;
    TransportIn t; t.playing = true; t.ppqValid = true;
    const double dt = 128.0 / 44100.0;
    int changes = 0;
    for (int i = 0; i < (int)(3.0 / dt); ++i)
    {
        t.bpm = mpc.bpm; t.ppq = mpc.ppq();
        e.tick(dt, t, s, m, nullptr, 0);
        if (e.haveOut && std::fabs(e.out - mpc.bpm) > 1e-3) { mpc.elapsed = mpc.elapsed; mpc.bpm = e.out; ++changes; }   // the MPC takes the tempo at once
        mpc.elapsed += dt;
    }
    // about 6-7 beats in 3 s: one change per mark crossing, not one per block
    check(changes >= 2 && changes <= 8, "beat counter: no tempo fight with the MPC's rescaled position (" + std::to_string(changes) + " changes in 3 s)");
    // (a) a tempo change does not move the position
    {
        Engine f; Settings s2; s2.mode = kMacro; s2.lengthBars = 4;
        MpcModel q; q.bpm = 100.0;
        TransportIn u; u.playing = true; u.ppqValid = true;
        for (int i = 0; i < 100; ++i) { u.bpm = q.bpm; u.ppq = q.ppq(); f.tick(dt, u, s2, Marks(), nullptr, 0); q.elapsed += dt; }
        const double before = f.pos;
        q.bpm = 150.0;   // the MPC rescales its position by 1.5
        u.bpm = q.bpm; u.ppq = q.ppq(); f.tick(dt, u, s2, Marks(), nullptr, 0);
        check(std::fabs(f.pos - (before + dt * 100.0 / 60.0)) < 1e-3, "beat counter: a tempo change does not move the position (" + std::to_string(before) + " -> " + std::to_string(f.pos) + ")");
        // (c) a loop jump back at the same tempo is taken from the MPC
        q.elapsed += dt; u.ppq = 0.25; u.bpm = q.bpm; f.tick(dt, u, s2, Marks(), nullptr, 0);
        check(std::fabs(f.pos - 0.25) < 1e-6, "beat counter: a loop jump back is taken from the MPC");
        // (d) a moved playhead (forward) at the same tempo is taken from the MPC
        u.ppq = 9.0; f.tick(dt, u, s2, Marks(), nullptr, 0);
        check(std::fabs(f.pos - 9.0) < 1e-6, "beat counter: a moved playhead is taken from the MPC");
    }
}

// user 2026-12-12: RELATIVE values around the BASE of the current MPC sequence, the return to BASE on Stop
static void testRelative()
{
    Engine e;
    Settings s;
    s.mode = kMarks; s.rel = s.dataRel = true; s.lengthBars = 1; s.base = 100.0f;
    static float cv[kMaxCurve];
    for (float& x : cv) x = kCurveEmpty;
    const Marks m = marks({{0, 10.0f, kJump}});
    TransportIn t;
    t.ppqValid = true; t.barBeats = 4.0; t.bpm = 150.0;
    const double dt = 128.0 / 44100.0;
    e.tick(dt, t, s, m, cv, kMaxCurve);
    check(near(e.base, 100.0f), "BASE comes from the settings, not from the MPC tempo");
    t.playing = true; t.ppq = 0.0;
    e.tick(dt, t, s, m, cv, kMaxCurve);
    check(e.haveOut && near(e.out, 110.0f), "RELATIVE: a +10 % mark at BASE 100 = 110 BPM");
    t.bpm = 110.0; t.ppq = 0.01; e.tick(dt, t, s, m, cv, kMaxCurve);
    check(near(e.base, 100.0f), "BASE does not follow the MPC tempo while playing");
    s.base = 80.0f; t.ppq = 0.02; e.tick(dt, t, s, m, cv, kMaxCurve);
    check(e.haveOut && near(e.out, 88.0f), "another MPC sequence's BASE (80): +10 % = 88 BPM");
    t.playing = false; e.tick(dt, t, s, m, cv, kMaxCurve);
    check(e.haveOut && near(e.out, 80.0f), "Stop: the tempo goes back to BASE");
    // MACRO works while stopped: Stop does not force BASE
    Engine g;
    Settings q = s;
    q.base = 100.0f; q.mode = kMacro; q.low = 10.0f; q.high = 30.0f; q.macro = 0.5f; q.glide = 0.0f;
    t.bpm = 100.0; t.playing = true; t.ppq = 0.0;
    g.tick(dt, t, q, m, cv, kMaxCurve);
    t.playing = false; g.tick(dt, t, q, m, cv, kMaxCurve);
    check(g.haveOut && near(g.out, 120.0f), "MACRO: Stop keeps the MACRO tempo (+20 % at BASE 100)");
}

// user 2026-12-12: OFF sends nothing; in RELATIVE choosing OFF sets BASE once
static void testOff()
{
    static float cv[kMaxCurve];
    for (float& x : cv) x = kCurveEmpty;
    const Marks m = marks({{0, 10.0f, kJump}});
    const double dt = 128.0 / 44100.0;
    TransportIn t;
    t.ppqValid = true; t.barBeats = 4.0; t.bpm = 110.0; t.playing = true; t.ppq = 0.0;
    {
        Engine e; Settings s; s.rel = s.dataRel = true; s.base = 100.0f; s.lengthBars = 1; s.mode = kOff;
        e.tick(dt, t, s, m, cv, kMaxCurve);
        check(!e.haveOut, "a new tempoDrift in OFF sends nothing");
        s.mode = kMarks; t.ppq = 0.01; e.tick(dt, t, s, m, cv, kMaxCurve);
        check(e.haveOut && near(e.out, 110.0f), "MARKS plays (+10 % at BASE 100)");
        s.mode = kOff; t.ppq = 0.02; e.tick(dt, t, s, m, cv, kMaxCurve);
        check(e.haveOut && near(e.out, 100.0f), "RELATIVE: choosing OFF sets BASE once");
        t.ppq = 0.03; e.tick(dt, t, s, m, cv, kMaxCurve);
        check(!e.haveOut, "OFF: nothing after that");
        t.playing = false; e.tick(dt, t, s, m, cv, kMaxCurve);
        check(!e.haveOut, "OFF: nothing at Stop");
    }
    {
        Engine e; Settings s; s.rel = false; s.lengthBars = 1; s.mode = kMarks;
        const Marks a = marks({{0, 130.0f, kJump}});
        t.playing = true; t.ppq = 0.0;
        e.tick(dt, t, s, a, cv, kMaxCurve);
        check(e.haveOut && near(e.out, 130.0f), "ABSOLUTE MARKS plays 130");
        s.mode = kOff; t.ppq = 0.01; e.tick(dt, t, s, a, cv, kMaxCurve);
        check(!e.haveOut, "ABSOLUTE: choosing OFF sends nothing (the tempo stays)");
    }
}

int main()
{
    testBeatCounter();
    testShapes();
    testWrap();
    testNoMarks();
    testCurve();
    testDrift();
    testRestartWrap();
    testJumpWithTempoChange();
    testMacro();
    testStopKeeps();
    testGate();
    testClamp();
    testRelative();
    testOff();
    std::printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
