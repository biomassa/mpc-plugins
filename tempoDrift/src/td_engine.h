// td_engine.h - tempoDrift's tempo maths: what tempo the MPC should have now, in each mode, and when to send it.
//
// SPDX-License-Identifier: MIT
//
// No allocation, no threads, no host calls. The plugin calls Engine::tick() once per audio block (audio thread);
// the control thread reads the result and sends it through paramBridge (tempo_set, the no-undo path).
// User decisions: ~/Dropbox/MPC/notes/mpc-plugins/tempo-automation-research.md (rounds 1-8).
//
// Time base: the song position (transport ppq, quarter notes). The timeline loops every LENGTH bars; a bar is
// barBeats quarter notes (from the MPC time signature). MARKS, CURVE and DRIFT act only while playing; MACRO also
// while stopped. Stop keeps the last tempo (nothing is sent).

#ifndef TEMPODRIFT_ENGINE_H
#define TEMPODRIFT_ENGINE_H

#include <cmath>
#include <cstdint>

#include "../../common/mod_shapes.h"

namespace tde {

constexpr int kMaxMarks = 32;
constexpr int kPosPerBeat = 24;               // mark positions: 1/96 note = 1/24 quarter note (40 MPC ticks)
constexpr int kMaxCurve = 256;                // curve points: one per 1/16, at most 256 (longer timelines: coarser)
constexpr float kMinBpm = 20.0f, kMaxBpm = 999.0f;
constexpr float kSendStep = 0.01f;            // send only when the tempo moved by at least 0.01 BPM
constexpr double kSendGapSec = 0.020;         // and at most every 20 ms

enum Mode { kOff = 0, kMarks, kCurve, kDrift, kMacro, kModes };   // OFF first (user 2026-12-12)
enum MarkShape { kJump = 0, kLin, kExp, kLog, kMarkShapes };

inline float clampBpm(float v) { return v < kMinBpm ? kMinBpm : (v > kMaxBpm ? kMaxBpm : v); }

// RELATIVE (user 2026-12-12): the values (marks, curve, CENTRE, DEPTH, LOW, HIGH, FILL, VIEW) are percent of BASE,
// -50..+100 (DEPTH 0..50). ABSOLUTE: BPM. The engine works in the active unit and turns the result into BPM at the end.
constexpr float kRelLo = -50.0f, kRelHi = 50.0f, kRelDepthHi = 50.0f;   // equal both sides (user 2026-12-12)
inline float clampRel(float v) { return v < kRelLo ? kRelLo : (v > kRelHi ? kRelHi : v); }
inline float clampUnit(bool rel, float v) { return rel ? clampRel(v) : clampBpm(v); }
inline float toBpm(bool rel, float base, float v) { return clampBpm(rel ? base * (1.0f + v / 100.0f) : v); }
// an empty curve point (the values can be 0 or negative in RELATIVE)
constexpr float kCurveEmpty = -1000.0f;
inline bool drawn(float v) { return v > -999.0f; }

struct Mark { int pos = 0; float bpm = 120.0f; int shape = kLin; };   // pos in 1/96 notes; bpm: the value (BPM or %); shape: how the tempo arrives here

// The marks, sorted by pos (the control thread keeps them sorted).
struct Marks
{
    int n = 0;
    Mark m[kMaxMarks];
};

// The shaped value from a to b at f 0..1 (JUMP: a until b's mark, then b).
inline float shaped(float a, float b, float f, int shape)
{
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    switch (shape)
    {
        case kJump: return a;
        case kExp: return a + (b - a) * f * f * f;
        case kLog: { const float g = 1.0f - f; return a + (b - a) * (1.0f - g * g * g); }
        default: return a + (b - a) * f;
    }
}

// The marks' tempo at beat t (0 <= t < loopBeats). Marks at or after the loop end are not played.
// Returns false when no mark is inside the loop (nothing is sent).
inline bool marksAt(const Marks& mk, double t, double loopBeats, float* out)
{
    const double loopPos = loopBeats * kPosPerBeat;
    int idx[kMaxMarks], n = 0;
    for (int i = 0; i < mk.n && i < kMaxMarks; ++i)
        if (mk.m[i].pos >= 0 && mk.m[i].pos < loopPos) idx[n++] = i;
    if (n == 0) return false;
    const double p = t * kPosPerBeat;
    // the last mark at or before p (or the last mark of the loop, wrapped)
    int k = n - 1;
    for (int j = 0; j < n; ++j)
        if (mk.m[idx[j]].pos <= p) k = j;
        else break;
    const Mark& a = mk.m[idx[k]];
    const Mark& b = mk.m[idx[(k + 1) % n]];
    double from = a.pos, to = b.pos;
    double at = p;
    if (to <= from) to += loopPos;          // the segment wraps over the loop end
    if (at < from) at += loopPos;           // p is before the first mark: inside the wrapped segment
    const float f = to > from ? (float)((at - from) / (to - from)) : 0.0f;
    *out = shaped(a.bpm, b.bpm, f, b.shape);   // a mark's SHAPE is the line ARRIVING at it (user round 12)
    return true;
}

// The number of curve points for a loop: one per 1/16, at most kMaxCurve (user round 9: max 256 points).
inline int curveCount(double loopBeats)
{
    const int n = (int)std::lround(loopBeats * 4.0);
    return n < 1 ? 1 : (n > kMaxCurve ? kMaxCurve : n);
}

// The curve's tempo at beat t of a loop of loopBeats: count points spread evenly over the loop (kCurveEmpty = empty),
// linear between the drawn points, wrapping over the loop end. Returns false when every point is empty.
inline bool curveAt(const float* pts, int count, double t, double loopBeats, float* out)
{
    if (count <= 0 || !(loopBeats > 0.0)) return false;
    if (count > kMaxCurve) count = kMaxCurve;
    const double s = t / loopBeats * count;         // in points
    int i0 = (int)std::floor(s);
    if (i0 < 0) i0 = 0;
    if (i0 >= count) i0 = count - 1;
    // the drawn point at or before s, and the next drawn point after it (both may wrap)
    int a = -1, da = 0;
    for (int k = 0; k < count; ++k) { const int i = ((i0 - k) % count + count) % count; if (drawn(pts[i])) { a = i; da = k; break; } }
    if (a < 0) return false;
    int b = -1, db = 0;
    for (int k = 1; k <= count; ++k) { const int i = (i0 + k) % count; if (drawn(pts[i])) { b = i; db = k; break; } }
    if (b < 0 || (b == a && db == count)) { *out = pts[a]; return true; }   // one drawn point: flat
    const double from = i0 - da, to = i0 + db;      // positions in sixteenths (may be outside 0..count)
    const float f = (float)((s - from) / (to - from));
    *out = pts[a] + (pts[b] - pts[a]) * (f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f));
    return true;
}

// Everything the engine reads, once per block (the audio thread copies it from the parameters).
struct Settings
{
    int mode = kMarks;
    int lengthBars = 4;
    // DRIFT
    float centre = 120.0f, depth = 8.0f;
    int shape = mshape::kSine;
    float sp = 0.0f;              // SHAPE PARAM 0..1
    bool sync = true;
    int div = 25;                 // mshape division index (25 = 4 bars)
    float rateHz = 0.1f;
    float phase = 0.0f;           // 0..1
    bool restart = false;
    // MACRO
    float macro = 0.5f, low = 80.0f, high = 160.0f, glide = 0.5f;
    // CURVE
    float smooth = 0.0f;          // 0..1
    // RELATIVE (user 2026-12-12): the values above (centre, depth, low, high) and the marks / curve are percent of BASE.
    // base: the BASE of the current MPC sequence (kept by the control thread: taken once per sequence, LEARN TEMPO).
    bool rel = false;
    bool dataRel = false;   // review TD-8: the unit of the published marks / curve (handed over with them)
    float base = 120.0f;
};

struct TransportIn { bool playing = false, ppqValid = false; double bpm = 120.0, ppq = 0.0, barBeats = 4.0; };

// The tempo source of the active mode, smoothed where the mode says so.
struct Engine
{
    mshape::Core core;
    bool wasPlaying = false;
    double lastPpq = 0.0;
    bool haveOut = false;         // the last tick produced a tempo
    float out = 120.0f;           // the tempo to send (before the send gate)
    // CURVE SMOOTH / MACRO GLIDE state
    bool smoothValid = false;
    float smoothV = 120.0f;
    bool glideValid = false;
    float glideV = 120.0f, glideFrom = 120.0f, glideTo = 120.0f;
    double glideT = 0.0, glideLen = 0.0;
    int lastMode = -1;
    double pos = 0.0;             // the timeline position used this block (beats in the loop)
    float base = 120.0f;          // the BASE of this block (Settings::base); on Stop the tempo goes back to it (not MACRO)
    // Own beat counter (user round 13). Measured on the MPC (2026-12-12): its ppqPos is elapsed time x the CURRENT
    // tempo, so each tempo change rescales it by the tempo ratio; following it made a mark flip the tempo back and
    // forth. tempoDrift adds up the beats itself and takes the MPC position only at play start and when the MPC
    // position jumps while the tempo did not change (loop jump, moved playhead).
    double beat = 0.0;            // beats since the song start, counted by tempoDrift
    bool beatValid = false;
    double prevPpq = 0.0, prevBpm = 120.0, prevDt = 0.0;
    static constexpr double kJumpBeats = 0.05;   // an MPC position step this far off the expected advance = a jump

    // dt: seconds of this block. marks / curve: the published data (control thread).
    void tick(double dt, const TransportIn& t, const Settings& s, const Marks& marks, const float* curve, int curvePts)
    {
        // OFF (user 2026-12-12): RELATIVE sets BASE once when OFF is chosen, then nothing is sent
        const bool toOff = s.mode == kOff && lastMode >= 0 && lastMode != kOff;
        if (s.mode != lastMode) { smoothValid = false; glideValid = false; lastMode = s.mode; }
        const double barBeats = t.barBeats > 0.0 ? t.barBeats : 4.0;
        const int bars = s.lengthBars < 1 ? 1 : (s.lengthBars > 16 ? 16 : s.lengthBars);
        const double loopBeats = bars * barBeats;
        const bool playing = t.playing && t.ppqValid;
        const bool start = t.playing && !wasPlaying;
        const bool stopNow = !t.playing && wasPlaying;
        bool wrap = false;   // the MPC's loop went back (set below; review TD-1)
        wasPlaying = t.playing;
        lastPpq = t.ppq;
        haveOut = false;
        const double bpmNow = t.bpm > 1.0 ? t.bpm : 120.0;
        base = s.base > 0.0f ? s.base : 120.0f;
        if (!playing) beatValid = false;
        else if (!beatValid || start) { beat = t.ppq; beatValid = true; }
        else
        {
            const double adv = prevDt * prevBpm / 60.0;          // the beats of the block that just played
            const bool tempoChanged = std::fabs(bpmNow - prevBpm) > 1e-6;
            // review TD-1: a wrap is the MPC position clearly behind where elapsed time x the current tempo puts it (a
            // tempo step down rescales the position back a little; it is no wrap)
            const double expect = (prevPpq * 60.0 / prevBpm + prevDt) * bpmNow / 60.0;
            wrap = t.ppq < expect - kJumpBeats;
            // review TD-5: the jump test compares with the rescaled expectation, so a loop jump in a block with a tempo change
            // is seen too (before, a tempo change skipped the test: about one block in seven during a ramp)
            (void)tempoChanged;
            if (std::fabs(t.ppq - expect) > kJumpBeats) beat = t.ppq;   // a loop jump / a moved playhead
            else beat += adv;                                    // counting (a tempo change: the MPC position is rescaled)
        }
        prevPpq = t.ppq; prevBpm = bpmNow; prevDt = dt;
        pos = 0.0;
        if (playing) { pos = std::fmod(beat, loopBeats); if (pos < 0.0) pos += loopBeats; }
        float v = 0.0f;
        switch (s.mode)
        {
            case kMarks:
                if (playing && marksAt(marks, pos, loopBeats, &v)) { out = toBpm(s.dataRel, base, v); haveOut = true; }
                break;
            case kCurve:
                if (playing && curveAt(curve, curvePts < curveCount(loopBeats) ? curvePts : curveCount(loopBeats), pos, loopBeats, &v))
                {
                    // SMOOTH: a glide on the played tempo, 0 % = exact, 100 % = about one beat of lag (user round 7)
                    const double beatSec = 60.0 / (t.bpm > 1.0 ? t.bpm : 120.0);
                    const double tau = s.smooth * beatSec;
                    if (!smoothValid || tau <= 1e-6) { smoothV = v; smoothValid = true; }
                    else smoothV += (float)((v - smoothV) * (1.0 - std::exp(-dt / tau)));
                    out = toBpm(s.dataRel, base, smoothV);
                    haveOut = true;
                }
                break;
            case kDrift:
            {
                if (!playing) break;
                if (s.restart && (start || wrap)) core.resetPhase();
                const double cps = s.sync ? (t.bpm > 1.0 ? t.bpm : 120.0) / 60.0 / mshape::divBeats(s.div, barBeats) : s.rateHz;
                core.advance(dt * cps, s.shape, s.sp);
                // SYNC: periodic shapes follow the song position (as driftMod's SYNC + RESET)
                if (s.sync && (s.shape <= mshape::kSmoothRnd || s.shape >= mshape::kExpRamp))
                {
                    const double beats = mshape::divBeats(s.div, barBeats);
                    if (beats > 0.0) { const double p = beat / beats; core.ph = p - std::floor(p); }
                }
                out = toBpm(s.rel, base, s.centre + s.depth * core.value(s.shape, s.phase, s.sp));
                haveOut = true;
                break;
            }
            case kMacro:
            {
                // MACRO: also while stopped (user round 8). GLIDE: a straight ramp that arrives after GLIDE seconds.
                const float target = s.low + (s.high - s.low) * (s.macro < 0.0f ? 0.0f : (s.macro > 1.0f ? 1.0f : s.macro));
                if (!glideValid) { glideV = glideFrom = glideTo = target; glideT = glideLen = 0.0; glideValid = true; }
                if (target != glideTo)
                {
                    glideFrom = glideV; glideTo = target; glideT = 0.0; glideLen = s.glide > 0.0f ? s.glide : 0.0;
                }
                glideT += dt;
                glideV = glideLen <= 0.0 || glideT >= glideLen ? glideTo : glideFrom + (glideTo - glideFrom) * (float)(glideT / glideLen);
                out = toBpm(s.rel, base, glideV);
                haveOut = true;
                break;
            }
            default: break;
        }
        // RELATIVE: on Stop the tempo goes back to BASE (MACRO works while stopped and keeps sending)
        if (s.rel && stopNow && s.mode != kMacro && s.mode != kOff) { out = clampBpm(base); haveOut = true; }
        if (s.rel && toOff) { out = clampBpm(base); haveOut = true; }
    }
};

// The send gate (control thread): a tempo goes out only when it moved by >= 0.01 BPM and 20 ms have passed since the
// last send (user round 4). A value that is not sent now is sent later, when the gap is over.
struct SendGate
{
    bool any = false;
    float last = 0.0f;
    double lastT = -1e9;
    bool want(float v, double nowSec) const
    {
        if (any && std::fabs(v - last) < kSendStep - 1e-5f) return false;
        return nowSec - lastT >= kSendGapSec - 1e-9;
    }
    void sent(float v, double nowSec) { any = true; last = v; lastT = nowSec; }
};

} // namespace tde

#endif
