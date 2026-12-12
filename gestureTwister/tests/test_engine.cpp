// Engine tests: decoding, recording, tap, FREE / QUANT playback, the seam, pause and wait, re-fit, restore.
#include <cstdio>
#include <cmath>
#include "../src/gt_engine.h"

using namespace gte;
static int fails = 0, checks = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)
static bool near(double a, double b, double e = 1e-3) { return std::fabs(a - b) <= e; }

static Msg turn(int knob, int v) { return decode(0xB0, (uint8_t)turnCC(knob), (uint8_t)v); }
static Msg press(int knob, bool down) { return decode(0xB0, (uint8_t)pressCC(knob), down ? 127 : 0); }

static void testDecode()
{
    Msg m = decode(0xB0, 1, 5);
    CHECK(m.kind == Kind::Turn && m.knob == 0 && m.value == 5, "CC 1 = bank 1 knob 1 turn");
    m = decode(0xB0, 17, 127);
    CHECK(m.kind == Kind::Press && m.knob == 0 && m.value == 127, "CC 17 = bank 1 knob 1 press");
    m = decode(0xB0, 16, 3);
    CHECK(m.kind == Kind::Turn && m.knob == 15, "CC 16 = bank 1 knob 16 turn");
    m = decode(0xB0, 33, 3);
    CHECK(m.kind == Kind::Turn && m.knob == 16, "CC 33 = bank 2 knob 1 turn");
    m = decode(0xB0, 81, 127);
    CHECK(m.kind == Kind::Press && m.knob == 32, "CC 81 = bank 3 knob 1 press");
    m = decode(0xB0, 96, 0);
    CHECK(m.kind == Kind::Press && m.knob == 47, "CC 96 = bank 3 knob 16 press");
    m = decode(0xB0, 113, 127);
    CHECK(m.kind == Kind::Press && m.knob == 48, "CC 113 = bank 4 knob 1 press");
    m = decode(0xB0, 112, 127);
    CHECK(m.kind == Kind::Turn && m.knob == kNoLooper, "CC 112 = knob 64 turn (its press is the same CC)");
    CHECK(pressCC(kNoLooper) == -1 && turnCC(kNoLooper) == 112 && pressCC(0) == 17 && turnCC(48) == 97, "CC numbers");
    m = decode(0xBF, 2, 127);
    CHECK(m.kind == Kind::Bank && m.knob == 2, "ch 16 CC 2 127 = bank 3");
    CHECK(decode(0xBF, 2, 0).kind == Kind::None, "bank 'old' message ignored");
    CHECK(decode(0xB1, 1, 5).kind == Kind::None, "other channel ignored");
    CHECK(decode(0x90, 1, 5).kind == Kind::None, "note ignored");
    CHECK(decode(0xB0, 0, 5).kind == Kind::None, "CC 0 ignored");
}

static void testRecordFree()
{
    Engine e;
    Transport tr;
    e.input(turn(0, 40), 0.0, tr);
    CHECK(e.k[0].value == 40 && e.k[0].state == kLive, "live turn sets the value");
    e.input(press(0, true), 1.0, tr);
    CHECK(e.k[0].state == kRec && e.k[0].n == 1 && e.k[0].ev[0].v == 40, "press: first event = value at press");
    e.input(turn(0, 41), 1.1, tr);
    e.input(turn(0, 41), 1.12, tr);   // repeat: dropped
    e.input(turn(0, 60), 1.5, tr);
    CHECK(e.k[0].n == 3, "repeats dropped while recording");
    CHECK(e.k[0].value == 60, "turns during recording still set the value");
    e.input(press(0, false), 3.0, tr);   // hold 2 s
    CHECK(e.k[0].state == kPlay && near(e.k[0].holdSec, 2.0), "release: plays, hold 2 s");
    bool ch[kKnobs];
    e.tick(3.0, tr, ch);
    CHECK(near(e.k[0].value, 40), "phase 0 at the release = first value");
    e.tick(3.3, tr, ch);   // 0.3 s: between 0.1 (41) and 0.5 (60): 41 + 19 * 0.5
    CHECK(near(e.k[0].value, 50.5, 0.01), "linear ramp between events");
    e.tick(4.9, tr, ch);   // after the last event (0.5 s): hold 60
    CHECK(near(e.k[0].value, 60), "seam: hold the last value");
    e.tick(5.0, tr, ch);   // loop restarts
    CHECK(near(e.k[0].value, 40), "seam: jump to the first value");
    e.input(turn(0, 100), 5.1, tr);
    CHECK(near(e.k[0].value, 40, 3.0) && e.k[0].state == kPlay, "turns ignored while playing");
}

static void testTap()
{
    Engine e;
    Transport tr;
    bool ch[kKnobs];
    e.input(turn(3, 10), 0.0, tr);
    e.input(press(3, true), 1.0, tr);
    e.input(turn(3, 20), 1.05, tr);
    e.input(press(3, false), 2.0, tr);
    CHECK(e.k[3].state == kPlay, "long press loops");
    e.tick(2.2, tr, ch);
    const float v = e.k[3].value;
    e.input(press(3, true), 2.3, tr);
    e.input(press(3, false), 2.45, tr);   // 150 ms: tap
    CHECK(e.k[3].state == kLive && e.k[3].n == 0, "tap < 200 ms erases");
    CHECK(near(e.k[3].value, v), "erase: the value stays");
    e.input(press(3, true), 3.0, tr);
    e.input(press(3, false), 3.21, tr);   // 210 ms
    CHECK(e.k[3].state == kPlay, "210 ms is not a tap");
}

static void testLimit()
{
    Engine e;
    Transport tr;
    bool ch[kKnobs];
    e.input(press(5, true), 0.0, tr);
    e.tick(59.9, tr, ch);
    CHECK(e.k[5].state == kRec, "still recording at 59.9 s");
    e.tick(60.05, tr, ch);
    CHECK(e.k[5].state == kPlay && near(e.k[5].holdSec, 60.0) && ch[5], "60 s: plays as if released");
}

static void testNoLooper()
{
    Engine e;
    Transport tr;
    CHECK(e.input(turn(kNoLooper, 9), 0.0, tr) == kNoLooper && e.k[kNoLooper].value == 9, "knob 64 turn works");
    // its press arrives as a turn on CC 112 (measured): it never records
    e.input(decode(0xB0, 112, 127), 0.1, tr);
    e.input(decode(0xB0, 112, 0), 0.5, tr);
    CHECK(e.k[kNoLooper].state == kLive, "knob 64 never records");
    Msg m; m.kind = Kind::Press; m.knob = kNoLooper; m.value = 127;   // a press message for knob 64, if one ever came
    CHECK(e.input(m, 1.0, tr) == -1 && e.k[kNoLooper].state == kLive, "knob 64 press is refused");
}

static void testQuant()
{
    Engine e;
    Transport tr;
    tr.playing = true; tr.ppqValid = true; tr.bpm = 120.0;   // 0.5 s per beat
    bool ch[kKnobs];
    Knob& x = e.k[1];
    x.mode = kQuant; x.div = 10;   // 1/4 = 1 beat
    // press at song position 4.9 beats (t = 2.45 s), hold 1.3 s = 2.6 beats -> 3 beats (nearest); origin = round(4.9) = 5
    tr.t = 0.0; tr.ppq = 0.0;
    e.input(turn(1, 10), 2.0, tr);
    e.input(press(1, true), 2.45, tr);
    e.input(turn(1, 90), 2.45 + 0.65, tr);   // half way through the hold
    e.input(press(1, false), 2.45 + 1.3, tr);
    CHECK(x.state == kPlay && near(x.lenBeats, 3.0) && near(x.originPpq, 5.0), "nearest whole divisions, press-point origin");
    CHECK(Engine::quantCount(x) == 3, "3 x 1/4");
    // song position 5.0 = loop start -> first value; 5.0 + 1.5 beats = phase 0.5 -> the 90 event (stretched: was at 0.5 of the hold)
    e.tick(2.5, tr, ch);   // ppq 5.0
    CHECK(near(x.value, 10), "loop start on the grid point");
    e.tick(2.5 + 0.75, tr, ch);   // ppq 6.5
    CHECK(near(x.value, 90), "stretched gesture: the middle event at the middle of the loop");
    e.tick(2.5 + 1.5, tr, ch);   // ppq 8.0 = next start
    CHECK(near(x.value, 10), "locked to song position: restarts every 3 beats");
    // round down and minimum 1
    Knob& y = e.k[2];
    y.mode = kQuant; y.div = 15;   // 1/1 = 4 beats
    e.input(press(2, true), 10.0, tr);
    e.input(press(2, false), 10.5, tr);   // 1 beat -> 0.25 bars -> min 1
    CHECK(near(y.lenBeats, 4.0), "minimum one division");
    Knob& z = e.k[4];
    z.mode = kQuant; z.div = 10;
    e.input(press(4, true), 20.0, tr);
    e.input(press(4, false), 20.0 + 1.2, tr);   // 2.4 beats -> 2
    CHECK(near(z.lenBeats, 2.0), "rounds down to nearest");
}

static void testPauseWait()
{
    Engine e;
    Transport tr;   // stopped
    tr.ppqValid = true; tr.ppq = 8.0; tr.bpm = 120.0;
    bool ch[kKnobs];
    Knob& x = e.k[6];
    x.mode = kQuant;
    e.input(turn(6, 30), 0.0, tr);
    e.input(press(6, true), 1.0, tr);
    e.input(turn(6, 70), 1.5, tr);
    e.input(press(6, false), 2.0, tr);
    e.tick(3.0, tr, ch);
    CHECK(x.state == kPlay && near(x.value, 30), "recorded while stopped: waits with its first value");
    CHECK(near(x.originPpq, 8.0), "origin = the stopped song position (rounded)");
    tr.playing = true; tr.t = 4.0; tr.ppq = 8.0 + 1.0;   // 1 beat into a 2-beat loop: phase 0.5 -> 70
    e.tick(4.0, tr, ch);
    CHECK(near(x.value, 70), "runs locked when play starts");
    tr.playing = false; tr.ppq = 10.0;   // the loop itself would give 30 here (phase 0)
    e.tick(6.0, tr, ch);
    CHECK(near(x.value, 70), "stopped again: holds its value");
    // FREE loops run on while stopped
    Knob& f = e.k[7];
    e.input(turn(7, 0), 0.0, tr);
    e.input(press(7, true), 0.0, tr);
    e.input(turn(7, 100), 0.5, tr);
    e.input(press(7, false), 1.0, tr);
    e.tick(1.6, tr, ch);
    CHECK(near(f.value, 100) && f.state == kPlay, "FREE runs while stopped");
}

static void testRefit()
{
    Engine e;
    Transport tr;
    tr.playing = true; tr.ppqValid = true; tr.bpm = 120.0;
    bool ch[kKnobs];
    Knob& x = e.k[8];
    e.input(turn(8, 0), 0.0, tr);
    e.input(press(8, true), 1.0, tr);   // ppq 2
    e.input(turn(8, 127), 1.6, tr);
    e.input(press(8, false), 2.3, tr);   // 1.3 s FREE
    CHECK(x.mode == kFree && near(x.holdSec, 1.3), "FREE loop");
    e.setMode(8, kQuant, 3.0, tr);
    CHECK(x.mode == kQuant && near(x.lenBeats, 3.0) && near(x.originPpq, 2.0), "re-fit to QUANT from the hold time");
    e.setDiv(8, 13, 3.0, tr);   // 1/2 = 2 beats: 2.6 beats -> 1 x 1/2... nearest(1.3) = 1 -> 2 beats
    CHECK(near(x.lenBeats, 2.0) && x.div == 13, "re-fit to a new division");
    CHECK(x.state == kPlay, "keeps playing");
    e.tick(3.1, tr, ch);
    const float before = x.value;
    e.setMode(8, kFree, 3.1, tr);
    e.tick(3.1, tr, ch);
    CHECK(near(x.value, before, 0.5), "back to FREE continues from the same place");
    // a knob without a loop just takes the setting
    e.setDiv(9, 4, 0.0, tr);
    CHECK(e.k[9].div == 4 && e.k[9].state == kLive, "setting without a loop");
}

static void testRestore()
{
    Engine e;
    Transport tr;
    bool ch[kKnobs];
    const Event ev[3] = {{0.0f, 5}, {0.5f, 50}, {0.9f, 90}};
    e.restore(10, ev, 3, 2.0, false, 0.0, 100.0, tr);
    CHECK(e.k[10].state == kPlay && e.k[10].n == 3, "restored loop plays");
    e.tick(101.0, tr, ch);   // phase 0.5
    CHECK(near(e.k[10].value, 50), "restored FREE loop starts at phase 0 at load");
    e.restore(kNoLooper, ev, 3, 2.0, false, 0.0, 100.0, tr);
    CHECK(e.k[kNoLooper].state == kLive, "knob 64 restores no loop");
    e.eraseAll();
    CHECK(e.k[10].state == kLive, "erase all");
}

int main()
{
    testDecode();
    testRecordFree();
    testTap();
    testLimit();
    testNoLooper();
    testQuant();
    testPauseWait();
    testRefit();
    testRestore();
    std::printf("engine: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
