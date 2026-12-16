// driftLoop - a free-running (not tempo-synced) 4-voice looper instrument for the MPC, by blackdingus.
//
// Loosely based on the Max patch oual_qroccss (Philip Meyer, 2024, after an anonymous 2007 original).
// MVP = barebones player (no live input, no effects yet).
//
// Signal flow (audio thread, per voice):
//   sample (Content/Samples, loaded once at start) -> loop [start, start+length) with Rand Pos jitter per wrap
//   -> speed (cents, optional snap to the tuning's degrees) and direction (Fwd / Rev / Ping-pong)
//   -> 10 ms crossfade at the loop wrap -> gate (10 ms fade, pads 1-4: Latch or Hold) -> level, pan
//   -> sum -> master.
//
// Threads:
//   audio   process(): MIDI (pads), voices. Reads the per-voice parameters once per block.
//   host    parameterChanged(): touch values go into a ring (no work there).
//   worker  every 5 ms: touch gestures (field markers, waveform markers), the "focused voice" mirror
//           parameters <-> the voice parameters, and the display parameters (waveform columns, markers,
//           playhead, list rows), notified to the host at most every 30 ms.
//
// Parameters: the per-voice parameters (v1start ... v4entry) are saved and automatable. The "F ..." mirror
// parameters show the focused voice on the Q-Links and pages (the MPC fixes one parameter per Q-Link per page).
#include "mpc_plugin.h"
#include "dsp/math.h"
#include "dsp/wav.h"
#include "../../common/scala.h"
#include "../../common/scale_files.h"   // the shared tuning folder /storage/Scales (0.4.0)
#include "../../common/finger_list.h"   // the TUNING list on the SETUP page (0.4.0)

#include <bungee/Bungee.h>   // Bungee Basic (MPL-2.0), third_party/bungee: the Stretch mode
#include "DriftFx.h"          // per-voice effects
#include "DriftMod.h"         // MOD sources and destinations
#include "../../common/mseg.h"   // MSEG 1-2: marks, their curve, the editor (user 2026-12-13)
#include "../../common/seq_bus.h"   // seqSwitch: the bits follow its commands (user 2026-12-14)
#include "DriftRec.h"         // live recording: input reader (driftLoop In), crossing fade, WAV writer

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/ioctl.h>
#include <sound/asound.h>   // pad colours: find the MPC panel's raw MIDI output (see padPass)
#endif
#include <map>
#include <sys/stat.h>

namespace {

constexpr int kVoices = 4;
constexpr int kCols = 240;            // waveform columns (skin: 5 px each)
constexpr int kLevels = 40;           // heights per column film strip (per colour)
constexpr int kListRows = 10;         // rows of the sample list panel
constexpr int kTnRows = 9;            // rows of the TUNING list (SETUP page, 0.4.0)
constexpr float kMinLoopSec = 0.050f; // shortest loop 50 ms
constexpr float kGateSec = 0.010f;    // gate fade (no click on pad on/off)
constexpr int kEnvPts = 16;           // envelope with 2-16 breakpoints
constexpr int kEnvCols = 150;         // envelope page columns (skin: 8 px each)
constexpr int kEnvLevels = 80;        // heights per envelope column film strip
const float kEnvRates[7] = {0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};   // envelope cycles per loop

// per-voice field order (the same for the mirrors)
enum VField { fStart = 0, fLen, fSpeed, fLevel, fPan, fRand, fSnap, fDir, fSample, fMode, fEntry, kVF };
// per-voice effect fields; the same order for the mirrors
// resonator fields; Reso Width shows Width (Stereo) or Balance (Mono)
enum ResField { rOn = 0, rModel, rPitch, rStruct, rBright, rDamp, rPos, rWidth, rMix, rOut, rBal, kRF };
// Beads (granular) fields; the same order for the mirrors
enum BeadsField { bOn = 0, bTime, bTimeRnd, bSize, bSizeRnd, bShape, bShapeRnd, bPitch, bPitchRnd, bDensity, bFeedback, bMix,
                  bReverb, bMedia, bOut, bFreeze, bSeed, kBF };
// MOD (per voice): LFO 1-2 fields, ENV 1-2 fields (with the drawn shape); the same order for the mirrors
enum LfoField { lOn = 0, lRate, lDiv, lShape, lPW, lPhase, lSync, lReset, lDest0, lAmt0 = lDest0 + 4, kLF = lAmt0 + 4 };
enum MEnvField { qOn = 0, qTime, qDiv, qMode, qSync, qPad, qDest0, qAmt0 = qDest0 + 4, qCount = qAmt0 + 4, qX0, qY0 = qX0 + kEnvPts,
                 kQF = qY0 + kEnvPts };
constexpr int kModBlk = 2 * kLF + 2 * kQF;   // one voice: LFO 1, LFO 2, ENV 1, ENV 2
// MSEG 1-2 (user 2026-12-13, notes/mpc-plugins/mseg-decisions.md): two more sources per voice, as the MOD ENVs but with
// marks (common/mseg.h, saved in the extra state) in place of the drawn points
enum MsField { wOn = 0, wTime, wDiv, wMode, wSync, wPad, wDest0, wAmt0 = wDest0 + 4, wPol = wAmt0 + 4, kSF };
// the shared MSEG editor of the MSEG 1 / MSEG 2 pages (display): the line, the markers, the selection, the touch pad,
// the playhead, the mark controls (row 3 with EDIT on), DELETE, CLEAR, SNAP
constexpr int kMsCols = 150, kMsLevels = 64, kMsMax = 16;   // common/mseg.h kCols, kLevels, kMax
constexpr int kBits = 32;   // BITS (user 2026-12-14): as the seqs and driftMod, in step with seqSwitch
enum MsEField { zHi0 = 0, zLo0 = zHi0 + kMsCols, zX0 = zLo0 + kMsCols, zY0 = zX0 + kMsMax, zS0 = zY0 + kMsMax,
                zCount = zS0 + kMsMax, zSel, zSelX, zSelY, zTouchX, zTouchY, zHead, zValue, zShape, zPos, zMark, zDel, zClr,
                zCountText, zSnap, zEdit,
                zQ0, kZF = zQ0 + 4 };   // zQ0..+3: the row-3 Q-Links, routed by EDIT (user 2026-12-13)
constexpr int kQCanvas = 3 + kEnvCols;       // MOD ENV canvas mirror: head, touch x, touch y, columns
constexpr int kLfoCols = 62, kLfoLevels = 41;   // LFO picture: 4 px columns, levels -1..+1 (centre = 20)
enum FxField
{
    xFiltOn = 0, xMorph, xCutoff, xReso, xFDrive,
    xDriveOn, xDrive, xDType, xDTone, xDirtMix,
    xCrushOn, xCrush, xDither, xSrrOn, xSrr, xJitter,
    xAmOn, xAmDepth, xAmRate, xAmShape, xAmTrack,
    xDlyOn, xDTime, xDFb, xDlyTone, xDMix, xWow, xFlutter, xSat, xPing,
    xDWidth,
    kFXF
};

enum ParamIndex
{
    kMaster = 0,       // parameter 0: harmless (the host nudges it on load)
    kFocus,            // focused voice 1-4 (the last touched pad or marker)
    kTuning,           // the tuning: entry 1-64 of the list (built-in 12-EDO, then /storage/Scales), 0.4.0
    kLearn,            // LEARN: the next 4 notes become the notes of voices 1-4
    kMidiCh,           // Omni, 1-16
    kZoom,             // waveform zoom around the loop
    kMirror0,                              // F Start ... F Entry (focused voice)
    kVoice0 = kMirror0 + kVF,              // v1start ... v4entry
    kOn0 = kVoice0 + kVoices * kVF,        // display: voice 1-4 playing (markers bright / dim)
    kFTouchX = kOn0 + kVoices, kFTouchY,   // field touch surface (ResetOnGestureEnd)
    kWTouchX, kWTouchY,                    // waveform touch surface (ResetOnGestureEnd)
    kMkStart, kMkEnd, kPlayhead,           // display: start / end markers, playhead (0..1 in the view)
    kFocusOn,                              // display: the focused voice is playing (playhead shown)
    kListOpen,                             // the sample list panel is open
    kLTouchX, kLTouchY,                    // list touch surface (ResetOnGestureEnd)
    kListRow0,                             // display: list rows (text = file name)
    kListSel0 = kListRow0 + kListRows,     // display: row r is the voice's sample (amber)
    kListPos = kListSel0 + kListRows,      // display: list scroll position (bar)
    kWave0,                                // display: waveform columns (frame = colour * kLevels + height)
    kStopKills = kWave0 + kCols,           // SETUP: Stop (all notes off) switches the voices off (default Off)
    kNote0,                                // SETUP: the note of voice 1-4 (measured pads 1-4 on a plugin track: 72 74 76 77)
    kXfade = kNote0 + kVoices,             // crossfade at loop wraps and ping-pong turns, all voices (0-200 ms, 20)
    kEnv0,                                 // per voice: envelope block (see ef*)
    kEnvSync0 = kEnv0 + kVoices * (2 + 2 * kEnvPts + 3),   // per voice: Loop / Free
    kEnvTime0 = kEnvSync0 + kVoices,       // per voice: Free time per envelope pass, 0.05-30 s
    kListQ = kEnvTime0 + kVoices,          // Q-Link 10: opens the sample list / scrolls it
    kAtt0,                                 // per voice: pad attack 0-10 s (default 100 ms)
    kRel0 = kAtt0 + kVoices,               // per voice: pad release 0-10 s (default 500 ms)
    kPEnv0 = kRel0 + kVoices,              // per voice: PAN envelope block (= amp block + sync + time)
    kPStereo0 = kPEnv0 + kVoices * (2 + 2 * kEnvPts + 3 + 2),   // display: the voice's sample is stereo
    kRT0 = kPStereo0 + kVoices,            // per envelope and voice: RATE (Loop) / TIME (Free) on one knob (index e * 4 + v)
    kListTitle = kRT0 + 2 * kVoices,       // display: the list panel's folder (text)
    kGNote0,                               // SETUP: gesture pad note of voice 1-4 (measured pads 5-8: 79 81 83 84)
    kGState0 = kGNote0 + kVoices,          // display: gesture state of voice 1-4 (Off / Rec / Play)
    kClear0 = kGState0 + kVoices,          // ENV / PAN pages: CLEAR (a tap resets the shape), index e * 4 + v
    // Stretch mode (Bungee): appended, so the indices above stay the same
    kFStretch = kClear0 + 2 * kVoices,     // mirror: the focused voice's Stretch (VARI / STRETCH)
    kFTime,                                // mirror: the focused voice's Time
    kStr0,                                 // per voice: Stretch, Pitch, Time (index kStr0 + v * 3 + k)
    kHdrSpd = kStr0 + 3 * kVoices,         // display: PLAY header speed text (bumped when the text changes)
    // AMP ENV / PAN ENV pages (two pages for the focused voice instead of ENV1-4 / PAN1-4): a
    // mirror block per envelope (e = 0 amp, 1 pan), see mBase; then the focused voice's Pad Attack / Release
    kMEnv0,
    kMAtt = kMEnv0 + 2 * (2 + 2 * kEnvPts + 3 + kEnvCols + 5),
    kMRel,
    // effects: mirrors of the focused voice (not automatable), then voices 1-4
    kFx0,
    kFxV0 = kFx0 + kFXF,
    // PLAY header reset buttons: taps (1 = pressed) and "at 1x" displays of the focused voice
    kRstSpeed = kFxV0 + kVoices * kFXF, kRstPitch, kRstTime,
    kAt1Speed, kAt1Pitch, kAt1Time,
    // resonator (Rings): mirrors of the focused voice (not automatable), then voices 1-4
    kRes0,
    kResV0 = kRes0 + 11,
    // pad rows 3 and 4 (measured on the MPC One G2: 86 88 89 91 / 93 95 96 98): envelope triggers, Beads Freeze
    kENote0 = kResV0 + kVoices * 11,
    kFNote0 = kENote0 + kVoices,
    // Beads (granular, FX 4): mirrors of the focused voice (not automatable), then voices 1-4
    kBds0 = kFNote0 + kVoices,
    kBdsV0 = kBds0 + kBF,
    // MOD: mirrors of the focused voice (LFO 1, LFO 2, ENV 1, ENV 2; not automatable), the two ENV canvases, voices 1-4,
    // the PLAY field's modulation marks, and the DEST field taps (0 = none, 1-16 = source x 4 + slot + 1)
    kModM0 = kBdsV0 + kVoices * kBF,
    kModC0 = kModM0 + kModBlk,
    kModV0 = kModC0 + 2 * kQCanvas,
    kModMark0 = kModV0 + kVoices * kModBlk,
    kPickSlot = kModMark0 + kVoices,
    // MOD display: the PLAY field circles (pan, level with the modulation), the LFO pictures (columns, dot x / y)
    kFPan0 = kPickSlot + 1,
    kFLvl0 = kFPan0 + kVoices,
    kLfoCol0 = kFLvl0 + kVoices,                 // LFO k column c: kLfoCol0 + k * kLfoCols + c
    // LFO Polarity (Bipolar / Unipolar): mirrors of LFO 1-2 (focused voice), then voice v LFO k at kLfoPolV0 + v * 2 + k
    kLfoPolM0 = kLfoCol0 + 2 * 62,
    kLfoPolV0 = kLfoPolM0 + 2,
    // page probes (display only): one invisible Value label per page (14) + 2 TabLimited tests on LFO 1; used to find out
    // whether the MPC tells the plugin which page is shown (measurement build)
    kProbe0 = kLfoPolV0 + kVoices * 2,
    // live recording (REC page, input from the 'driftLoop In' effect): mirrors of the focused voice (not automatable),
    // then voices 1-4 (MODE ... FADE; REC itself is not saved), then the display
    kRecM0 = kProbe0 + 16,
    kRecV0 = kRecM0 + 7,
    kRecLamp = kRecV0 + kVoices * 7,   // display: the REC button lit (blinks while SYNC waits for the bar)
    kWHead,                            // display: write head position in the waveform view (0..1)
    kWShow,                            // display: the write head square shown (the focused voice records)
    kNoInput,                          // display: no live input (driftLoop In not running)
    kRecClr,                           // REC header CLEAR (a tap empties the focused voice)
    kRgA, kRgB, kRgWrap, kRgShow,      // display: ROLLING region bar under the waveform (start, end, wrapped, shown)
    // input monitor (REC page): mirrors of the focused voice (Monitor, Mon Level), then voice v at kMonV0 + v * 2
    kMonM0,
    kMonV0 = kMonM0 + 2,
    kReload = kMonV0 + 2 * kVoices,    // REC header RELOAD (a tap: the focused voice plays its original file again)
    kHasOrig,                          // display: the focused voice has an original file (RELOAD lit)
    kSeen,                             // display: heartbeat, a hidden label on every page (is a page of this instance on screen?)
    // MOD ENV polarity (Bipolar: like PAN ENV, centre = no change; Unipolar: 0..+1): mirrors of ENV 1-2, then voice v ENV k
    // at kQPolV0 + v * 2 + k; then the ENV 1 / 2 page CLEAR taps (the focused voice)
    kQPolM0,
    kQPolV0 = kQPolM0 + 2,
    kQClr0 = kQPolV0 + 2 * kVoices,
    // 0.4.0: the TUNING list (SETUP page): the name of the tuning in use, then the list rows (text), the picked row, the
    // touch pad (ResetOnGestureEnd) and the position bar pieces (common/finger_list.h)
    kTnName = kQClr0 + 2,
    kTnRow0,
    kTnSel0 = kTnRow0 + kTnRows,
    kTnTX = kTnSel0 + kTnRows, kTnTY,
    kTnBar0,
    // 0.5.0: the SHAPE PARAMs of the new LFO shapes (Fractal .. Stepped; Square keeps PW), voice v LFO k slot s at
    // kSP0 + (v * 2 + k) * dmod::kSPs + s; the name lines of the PW fader on LFO 1 / LFO 2 (text); the SHAPE pop-up open
    kSP0 = kTnBar0 + 2 * flist::kBarPieces,
    kSPName0 = kSP0 + kVoices * 2 * dmod::kSPs,
    kShapeList = kSPName0 + 2,
    // MSEG 1-2 (user 2026-12-13): mirrors of the focused voice (not automatable), then voice v MSEG k at
    // kMsV0 + (v * 2 + k) * kSF; the shared editor; the page probes of MSEG 1 / MSEG 2
    kMsM0,
    kMsV0 = kMsM0 + 2 * kSF,
    kMsE0 = kMsV0 + kVoices * 2 * kSF,
    kMsProbe0 = kMsE0 + kZF,
    // RUN FREE / PLAY (user 2026-12-13): mirrors of source 0-5 (L1, L2, ME1, ME2, MS1, MS2) of the focused voice, then
    // voice v source s at kRunV0 + v * 6 + s
    kRunM0 = kMsProbe0 + 2,
    kRunV0 = kRunM0 + 6,
    // BITS (user 2026-12-14, notes/mpc-plugins/driftloop-bits-decisions.md): the bit 1-32 (automatable; seqSwitch, the
    // knob and the buttons switch), then the BITS page's display: the playing bit 0..31, the waiting one (0 none,
    // 1..32), a button touch (0 none, 1..32), COPY (one touch), PASTE and CLEAR (modes: on while lit)
    kBitP = kRunV0 + kVoices * 6,
    kBitCur, kBitWait, kBitPick, kBitCopy, kBitPaste, kBitClear,
    // paste / clear feedback (user 2026-12-16): 0 none, 1-32 bit n got the copy (lime), 33-64 bit n - 32 cleared (red), 1 s
    kBitFlash,
    kNumParams = kBitFlash + 1
};
// REC fields: the mirror block and each voice block (the voice block's cRec is unused: REC is not saved)
enum RecField { cRec = 0, cMode, cSync, cFb, cIn, cBuf, cFade, kCF };
// mirror envelope block e: count, rate, x[16], y[16], head, touch x, touch y, columns[150] (frame = voice colour x
// kEnvLevels + level), sync, time, rate/time knob, clear, stereo
constexpr int kMBlock = 2 + 2 * kEnvPts + 3 + kEnvCols + 5;
inline int mBase(int e) { return kMEnv0 + e * kMBlock; }
inline int mCount(int e) { return mBase(e); }
inline int mRate(int e) { return mBase(e) + 1; }
inline int mX(int e, int k) { return mBase(e) + 2 + k; }
inline int mY(int e, int k) { return mBase(e) + 2 + kEnvPts + k; }
inline int mHead(int e) { return mBase(e) + 2 + 2 * kEnvPts; }
inline int mTX(int e) { return mHead(e) + 1; }
inline int mTY(int e) { return mHead(e) + 2; }
inline int mCol(int e, int c) { return mHead(e) + 3 + c; }
inline int mSync(int e) { return mHead(e) + 3 + kEnvCols; }
inline int mTime(int e) { return mSync(e) + 1; }
inline int mRT(int e) { return mSync(e) + 2; }
inline int mClear(int e) { return mSync(e) + 3; }
inline int mStereo(int e) { return mSync(e) + 4; }
inline int sStretch(int v) { return kStr0 + v * 3; }
inline int sPitch(int v) { return kStr0 + v * 3 + 1; }
inline int sTime(int v) { return kStr0 + v * 3 + 2; }
// Time knob: 0..1, centre = 1x; left half 0..1x linear (0 = Freeze), right half 1x..4x, equal
// travel per doubling
inline double timeOf(float p) { return p <= 0.5f ? 2.0 * std::max(0.0f, p) : std::pow(4.0, 2.0 * std::min(1.0f, p) - 1.0); }

// Speed (VARI): cents from -2400 (0.25x) to +2400 (4x) on 90 % of the knob; the leftmost 10 % slows from 0.25x to 0 (stop)
constexpr float kSpeedStop = -2400.0f - 4800.0f / 9.0f;   // the knob's left end (a plain value, not cents)
inline double stopZoneRatio(float c) { return 0.25 * std::max(0.0, (double)(c - kSpeedStop)) / (-2400.0 - kSpeedStop); }
inline int vp(int v, int f) { return kVoice0 + v * kVF + f; }
// envelope block of voice v: count, rate, x[16], y[16], playhead, touch x, touch y (its 150 picture columns are an
// internal array, vCol_: no page shows them, and the MPC ignores parameters past about 4000)
constexpr int kEnvBlock = 2 + 2 * kEnvPts + 3;
inline int ep(int v) { return kEnv0 + v * kEnvBlock; }
[[maybe_unused]] inline int eCount(int v) { return ep(v); }
[[maybe_unused]] inline int eRate(int v) { return ep(v) + 1; }
[[maybe_unused]] inline int eX(int v, int k) { return ep(v) + 2 + k; }
[[maybe_unused]] inline int eY(int v, int k) { return ep(v) + 2 + kEnvPts + k; }
inline int eHead(int v) { return ep(v) + 2 + 2 * kEnvPts; }
[[maybe_unused]] inline int eTX(int v) { return eHead(v) + 1; }
[[maybe_unused]] inline int eTY(int v) { return eHead(v) + 2; }
// MOD parameters
inline int lm(int k, int f) { return kModM0 + k * kLF + f; }                    // LFO k mirror
inline int qm(int k, int f) { return kModM0 + 2 * kLF + k * kQF + f; }         // ENV k mirror
inline int lv(int v, int k, int f) { return kModV0 + v * kModBlk + k * kLF + f; }
inline int qv(int v, int k, int f) { return kModV0 + v * kModBlk + 2 * kLF + k * kQF + f; }
inline int qcHead(int k) { return kModC0 + k * kQCanvas; }
inline int qcTX(int k) { return qcHead(k) + 1; }
inline int qcTY(int k) { return qcHead(k) + 2; }
inline int qcCol(int k, int c) { return qcHead(k) + 3 + c; }
// source s (0-1 LFO 1-2, 2-3 ENV 1-2) of voice v
inline int msm(int k, int f) { return kMsM0 + k * kSF + f; }                    // MSEG k mirror
inline int msv(int v, int k, int f) { return kMsV0 + (v * 2 + k) * kSF + f; }   // voice v MSEG k
inline int mse(int f) { return kMsE0 + f; }                                     // the MSEG editor
// source s (0-1 LFO 1-2, 2-3 ENV 1-2, 4-5 MSEG 1-2) of voice v
inline int srcOn(int v, int s) { return s < 2 ? lv(v, s, lOn) : s < 4 ? qv(v, s - 2, qOn) : msv(v, s - 4, wOn); }
inline int srcDest(int v, int s, int j) { return s < 2 ? lv(v, s, lDest0 + j) : s < 4 ? qv(v, s - 2, qDest0 + j) : msv(v, s - 4, wDest0 + j); }
// SHAPE PARAM of voice v LFO k: slot s (0.5.0), and the parameter the shape uses (PW for Square; -1 = none)
inline int spv(int v, int k, int s) { return kSP0 + (v * 2 + k) * dmod::kSPs + s; }
inline int spParamOf(int v, int k, int shape) { const int s = dmod::spSlot(shape); return s == -2 ? lv(v, k, lPW) : s >= 0 ? spv(v, k, s) : -1; }
// the value text of a SHAPE PARAM (stored 0..1): '53%', '+50%', '8'; '-' for a shape without one
inline std::string spText(int shape, float v)
{
    const mshape::ParamSpec ps = mshape::paramSpec(shape);
    if (ps.kind == 0) return "-";
    const int n = mshape::paramShown(shape, v);
    if (ps.kind == 3) return std::to_string(n);
    return (ps.kind == 2 && n > 0 ? "+" : "") + std::to_string(n) + "%";
}
inline int srcAmt(int v, int s, int j) { return s < 2 ? lv(v, s, lAmt0 + j) : s < 4 ? qv(v, s - 2, qAmt0 + j) : msv(v, s - 4, wAmt0 + j); }
// generic: envelope e (0 = amp, 1 = pan, 2-3 = MOD ENV 1-2: points only) of voice v
constexpr int kPEnvBlock = kEnvBlock + 2;
inline int eBase(int e, int v) { return e == 0 ? ep(v) : kPEnv0 + v * kPEnvBlock; }
inline int gCount(int e, int v) { return e >= 2 ? qv(v, e - 2, qCount) : eBase(e, v); }
inline int gRate(int e, int v) { return eBase(e, v) + 1; }
inline int gX(int e, int v, int k) { return e >= 2 ? qv(v, e - 2, qX0 + k) : eBase(e, v) + 2 + k; }
inline int gY(int e, int v, int k) { return e >= 2 ? qv(v, e - 2, qY0 + k) : eBase(e, v) + 2 + kEnvPts + k; }
inline int gHead(int e, int v) { return eBase(e, v) + 2 + 2 * kEnvPts; }
inline int gTX(int e, int v) { return gHead(e, v) + 1; }
inline int gTY(int e, int v) { return gHead(e, v) + 2; }
inline int gSync(int e, int v) { return e == 0 ? kEnvSync0 + v : eBase(e, v) + kEnvBlock; }
inline int gTime(int e, int v) { return e == 0 ? kEnvTime0 + v : eBase(e, v) + kEnvBlock + 1; }
inline int mp(int f) { return kMirror0 + f; }
inline int xm(int f) { return kFx0 + f; }                    // effect mirror
inline int xv(int v, int f) { return kFxV0 + v * kFXF + f; }   // effect parameter of voice v
inline int rm(int f) { return kRes0 + f; }                     // resonator mirror
inline int rv(int v, int f) { return kResV0 + v * kRF + f; }    // resonator parameter of voice v
inline int bm(int f) { return kBds0 + f; }                      // Beads mirror
inline int bv(int v, int f) { return kBdsV0 + v * kBF + f; }    // Beads parameter of voice v
inline int cm(int f) { return kRecM0 + f; }                     // REC mirror
inline int cv(int v, int f) { return kRecV0 + v * kCF + f; }    // REC parameter of voice v

const char* kBuiltin12 = "! built-in\n12-EDO\n12\n100.\n200.\n300.\n400.\n500.\n600.\n700.\n800.\n900.\n1000.\n1100.\n2/1\n";

double nowMs()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

struct FileEntry { std::string name, path; };

std::vector<FileEntry> listContent(const char* sub, const char* ext)
{
    std::vector<FileEntry> out;
    const std::string dir = mpc::contentPath(sub);
    if (DIR* d = opendir(dir.c_str()))
    {
        const size_t el = std::strlen(ext);
        while (dirent* e = readdir(d))
        {
            std::string n = e->d_name;
            if (n.empty() || n[0] == '.' || n.size() <= el) continue;
            std::string x = n.substr(n.size() - el);
            for (char& c : x) c = (char)std::tolower((unsigned char)c);
            if (x != ext) continue;
            out.push_back({n.substr(0, n.size() - el), dir + "/" + n});
        }
        closedir(d);
    }
    std::sort(out.begin(), out.end(), [](const FileEntry& a, const FileEntry& b) {
        std::string x = a.name, y = b.name;
        for (char& c : x) c = (char)std::tolower((unsigned char)c);
        for (char& c : y) c = (char)std::tolower((unsigned char)c);
        return x < y;
    });
    return out;
}

// One loaded sample (immutable after loading: the audio thread reads it without locks).
// A live (REC) buffer is a Sample too: the audio thread writes its data, length and stereo flag while the worker reads
// them for the display and the WAV file, so those go through relaxed atomic accesses (plain loads / stores on the G2).
inline float ldf(const float* p) { float r; __atomic_load(p, &r, __ATOMIC_RELAXED); return r; }
inline void stf(float* p, float v) { __atomic_store(p, &v, __ATOMIC_RELAXED); }
struct Sample
{
    std::string name;
    std::vector<float> l, r;     // r empty = mono (a live buffer has both; st says what it holds)
    double rate = 44100.0;
    int frames_ = 0;
    bool st_ = false;            // stereo
    bool live = false;           // a REC buffer (its data changes while it plays)
    std::vector<float> peak;     // max |x| per block of kPeakBlock frames (for the waveform)
    static constexpr int kPeakBlock = 256;
    int len() const { return __atomic_load_n(&frames_, __ATOMIC_RELAXED); }
    void setLen(int n) { __atomic_store_n(&frames_, n, __ATOMIC_RELAXED); }
    bool stereo() const { return __atomic_load_n(&st_, __ATOMIC_RELAXED); }
    void setStereo(bool b) { __atomic_store_n(&st_, b, __ATOMIC_RELAXED); }
    inline float at(const std::vector<float>& ch, double pos) const
    {
        if (pos < 0.0 || pos >= frames_ - 1) return 0.0f;
        const int i = (int)pos;
        const float f = (float)(pos - i);
        return ch[(size_t)i] + (ch[(size_t)i + 1] - ch[(size_t)i]) * f;
    }
};

// Snap table: every degree of the tuning (in cents) within +-2400, sorted. Swapped as a whole.
struct SnapTable { std::vector<float> cents; float period = 1200.0f; std::vector<float> degrees; };   // degrees: one period, from 0

} // namespace

class DriftLoop : public mpc::Plugin
{
public:
    DriftLoop() : mpc::Plugin(makeInfo())
    {
        // ---- content: samples load when a voice picks them (folder browser); tunings: the shared folder ----
        const std::vector<FileEntry> builtIn = listContent("Samples", ".wav");
        scales_ = scales::scaleList(rt::sharedScalesDir());

#ifdef DL_MEASURE
        mCt_[0] = nowMs();   // load timing: constructor start
#endif
        // ---- parameters (order = ParamIndex; ids never change) ----
        addParam(mpc::floatParam("master", "Master", -60, 6, 0, "dB", 1));
        addParam(mpc::choiceParam("focus", "Voice", {"1", "2", "3", "4"}, 0));
        addParam(mpc::intParam("tuning", "Tuning", 1, scales::kMaxEntries, 1));   // 1 = the built-in 12-EDO
        addParam(mpc::choiceParam("learn", "Learn", {"Off", "On"}, 0));
        std::vector<std::string> ch = {"Omni"};
        for (int c = 1; c <= 16; ++c) ch.push_back(std::to_string(c));
        addParam(mpc::choiceParam("midich", "MIDI Ch", ch, 0));
        addParam(mpc::logParam("zoom", "Zoom", 1, 64, 1, "x", 1));
        addVoiceParams("f", "", -1);   // mirrors: plain names (Start, Speed ...) on the pages
        for (int v = 0; v < kVoices; ++v) addVoiceParams(("v" + std::to_string(v + 1)).c_str(), ("V" + std::to_string(v + 1) + " ").c_str(), v);
        for (int v = 0; v < kVoices; ++v) addDisp(mpc::choiceParam(("on" + std::to_string(v + 1)).c_str(), ("On " + std::to_string(v + 1)).c_str(), {"Off", "On"}, 0));
        addDisp(mpc::floatParam("ftx", "Field X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("fty", "Field Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("wtx", "Wave X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("wty", "Wave Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mkstart", "Mark Start", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mkend", "Mark End", 0, 1, 1, "", 4));
        addDisp(mpc::floatParam("playhead", "Playhead", 0, 1, 0, "", 4));
        addDisp(mpc::choiceParam("focuson", "Focus On", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("listopen", "List Open", {"Off", "On"}, 0));
        addDisp(mpc::floatParam("ltx", "List X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("lty", "List Y", 0, 1, 0, "", 4));
        for (int r = 0; r < kListRows; ++r) addDisp(mpc::intParam(("lrow" + std::to_string(r + 1)).c_str(), ("Row " + std::to_string(r + 1)).c_str(), 0, 100000, 0));
        for (int r = 0; r < kListRows; ++r) addDisp(mpc::choiceParam(("lsel" + std::to_string(r + 1)).c_str(), ("Row Sel " + std::to_string(r + 1)).c_str(), {"Off", "On"}, 0));
        addDisp(mpc::floatParam("lpos", "List Pos", 0, 1, 0, "", 4));
        for (int c = 0; c < kCols; ++c) addDisp(mpc::intParam(("w" + std::to_string(c)).c_str(), ("W" + std::to_string(c)).c_str(), 0, kVoices * kLevels - 1, 0));
        addParam(mpc::choiceParam("stopkills", "Stop Kills", {"Off", "On"}, 0));
        const int defNotes[kVoices] = {72, 74, 76, 77};   // as measured on the plugin track's pads 1-4
        for (int v = 0; v < kVoices; ++v)
            addParam(mpc::intParam(("note" + std::to_string(v + 1)).c_str(), ("V" + std::to_string(v + 1) + " Note").c_str(), 0, 127, defNotes[v]));
        addParam(mpc::floatParam("xfade", "Crossfade", 0, 200, 20, "ms", 0));
        for (int v = 0; v < kVoices; ++v)
        {
            const std::string id = "e" + std::to_string(v + 1), nm = "E" + std::to_string(v + 1) + " ";
            addParam(mpc::intParam((id + "count").c_str(), (nm + "Points").c_str(), 2, kEnvPts, 2));
            addParam(mpc::choiceParam((id + "rate").c_str(), (nm + "Rate").c_str(), {"1/8", "1/4", "1/2", "1", "2", "4", "8"}, 3));
            // a new envelope is flat at 100 % (two points), as the patch's function editor
            for (int k = 0; k < kEnvPts; ++k) addDisp(mpc::floatParam((id + "x" + std::to_string(k)).c_str(), (nm + "X" + std::to_string(k)).c_str(), 0, 1, k == 0 ? 0.0f : 1.0f, "", 4));
            for (int k = 0; k < kEnvPts; ++k) addDisp(mpc::floatParam((id + "y" + std::to_string(k)).c_str(), (nm + "Y" + std::to_string(k)).c_str(), 0, 1, 1, "", 4));
            addDisp(mpc::floatParam((id + "head").c_str(), (nm + "Head").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "tx").c_str(), (nm + "Touch X").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "ty").c_str(), (nm + "Touch Y").c_str(), 0, 1, 0, "", 4));
        }
        for (int v = 0; v < kVoices; ++v)
            addParam(mpc::choiceParam(("e" + std::to_string(v + 1) + "sync").c_str(), ("E" + std::to_string(v + 1) + " Sync").c_str(), {"Loop", "Free"}, 0));
        for (int v = 0; v < kVoices; ++v)
            addParam(mpc::logParam(("e" + std::to_string(v + 1) + "time").c_str(), ("E" + std::to_string(v + 1) + " Time").c_str(), 0.05f, 30.0f, 2.0f, "s", 2));
        addParam(mpc::intParam("listq", "Sample List", 0, 4095, 0));
        for (int v = 0; v < kVoices; ++v)
            addParam(mpc::floatParam(("att" + std::to_string(v + 1)).c_str(), ("V" + std::to_string(v + 1) + " Pad Att").c_str(), 0, 10, 0.1f, "s", 2, 0.3f));
        for (int v = 0; v < kVoices; ++v)
            addParam(mpc::floatParam(("rel" + std::to_string(v + 1)).c_str(), ("V" + std::to_string(v + 1) + " Pad Rel").c_str(), 0, 10, 0.5f, "s", 2, 0.3f));
        for (int v = 0; v < kVoices; ++v)   // pan envelopes: bipolar around the centre (0.5 = no change), flat at the centre when new
        {
            const std::string id = "p" + std::to_string(v + 1), nm = "P" + std::to_string(v + 1) + " ";
            addParam(mpc::intParam((id + "count").c_str(), (nm + "Points").c_str(), 2, kEnvPts, 2));
            addParam(mpc::choiceParam((id + "rate").c_str(), (nm + "Rate").c_str(), {"1/8", "1/4", "1/2", "1", "2", "4", "8"}, 3));
            for (int k = 0; k < kEnvPts; ++k) addDisp(mpc::floatParam((id + "x" + std::to_string(k)).c_str(), (nm + "X" + std::to_string(k)).c_str(), 0, 1, k == 0 ? 0.0f : 1.0f, "", 4));
            for (int k = 0; k < kEnvPts; ++k) addDisp(mpc::floatParam((id + "y" + std::to_string(k)).c_str(), (nm + "Y" + std::to_string(k)).c_str(), 0, 1, 0.5f, "", 4));
            addDisp(mpc::floatParam((id + "head").c_str(), (nm + "Head").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "tx").c_str(), (nm + "Touch X").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "ty").c_str(), (nm + "Touch Y").c_str(), 0, 1, 0, "", 4));
            addParam(mpc::choiceParam((id + "sync").c_str(), (nm + "Sync").c_str(), {"Loop", "Free"}, 0));
            addParam(mpc::logParam((id + "time").c_str(), (nm + "Time").c_str(), 0.05f, 30.0f, 2.0f, "s", 2));
        }
        for (int v = 0; v < kVoices; ++v) addDisp(mpc::choiceParam(("pst" + std::to_string(v + 1)).c_str(), ("P" + std::to_string(v + 1) + " Stereo").c_str(), {"Off", "On"}, 0));
        for (int e = 0; e < 2; ++e)
            for (int v = 0; v < kVoices; ++v)
            {
                mpc::Param q = mpc::floatParam(((e ? "prt" : "ert") + std::to_string(v + 1)).c_str(), ((e ? "P" : "E") + std::to_string(v + 1) + " Rate/Time").c_str(), 0, 1, 0.5f, "", 3);
                q.automatable = false;   // a knob view of Rate or Time (both are saved and automatable themselves)
                addParam(q);
            }
        addDisp(mpc::intParam("ltitle", "List Title", 0, 100000, 0));
        const int defG[kVoices] = {79, 81, 83, 84};   // as measured on the second pad row
        for (int v = 0; v < kVoices; ++v)
            addParam(mpc::intParam(("gnote" + std::to_string(v + 1)).c_str(), ("G" + std::to_string(v + 1) + " Note").c_str(), 0, 127, defG[v]));
        for (int v = 0; v < kVoices; ++v)
            addDisp(mpc::choiceParam(("gst" + std::to_string(v + 1)).c_str(), ("G" + std::to_string(v + 1) + " State").c_str(), {"Off", "Rec", "Play"}, 0));
        for (int e = 0; e < 2; ++e)
            for (int v = 0; v < kVoices; ++v)
                addDisp(mpc::choiceParam(((e ? "pclr" : "eclr") + std::to_string(v + 1)).c_str(), ((e ? "P" : "E") + std::to_string(v + 1) + " Clear").c_str(), {"Off", "On"}, 0));
        // Stretch mode: per voice VARI / STRETCH; Pitch +-2400 c, Time 0..4x (1x = centre)
        {
            mpc::Param q = mpc::choiceParam("fstretch", "Stretch", {"VARI", "STRETCH"}, 0);
            q.automatable = false;
            addParam(q);
            mpc::Param t = mpc::floatParam("ftime", "Time", 0, 1, 0.5f, "", 4);
            t.automatable = false;
            addParam(t);
        }
        for (int v = 0; v < kVoices; ++v)
        {
            const std::string id = "v" + std::to_string(v + 1), nm = "V" + std::to_string(v + 1) + " ";
            addParam(mpc::choiceParam((id + "stretch").c_str(), (nm + "Stretch").c_str(), {"VARI", "STRETCH"}, 0));
            addParam(mpc::floatParam((id + "pitch").c_str(), (nm + "Pitch").c_str(), -2400, 2400, 0, "c", 1));
            addParam(mpc::floatParam((id + "time").c_str(), (nm + "Time").c_str(), 0, 1, 0.5f, "", 4));
        }
        addDisp(mpc::intParam("hdrspd", "Header Speed", 0, 100000, 0));
        for (int e = 0; e < 2; ++e)   // AMP ENV / PAN ENV mirrors of the focused voice (not automatable)
        {
            const std::string id = e ? "mp" : "ma", nm = e ? "PE " : "AE ";
            addDisp(mpc::intParam((id + "count").c_str(), (nm + "Points").c_str(), 2, kEnvPts, 2));
            addDisp(mpc::choiceParam((id + "rate").c_str(), (nm + "Rate").c_str(), {"1/8", "1/4", "1/2", "1", "2", "4", "8"}, 3));
            for (int k = 0; k < kEnvPts; ++k) addDisp(mpc::floatParam((id + "x" + std::to_string(k)).c_str(), (nm + "X" + std::to_string(k)).c_str(), 0, 1, k == 0 ? 0.0f : 1.0f, "", 4));
            for (int k = 0; k < kEnvPts; ++k) addDisp(mpc::floatParam((id + "y" + std::to_string(k)).c_str(), (nm + "Y" + std::to_string(k)).c_str(), 0, 1, e ? 0.5f : 1.0f, "", 4));
            addDisp(mpc::floatParam((id + "head").c_str(), (nm + "Head").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "tx").c_str(), (nm + "Touch X").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "ty").c_str(), (nm + "Touch Y").c_str(), 0, 1, 0, "", 4));
            for (int c = 0; c < kEnvCols; ++c) addDisp(mpc::intParam((id + "c" + std::to_string(c)).c_str(), (nm + "C" + std::to_string(c)).c_str(), 0, kVoices * kEnvLevels - 1, e ? kEnvLevels / 2 : kEnvLevels - 1));
            addDisp(mpc::choiceParam((id + "sync").c_str(), (nm + "Sync").c_str(), {"Loop", "Free"}, 0));
            addDisp(mpc::logParam((id + "time").c_str(), (nm + "Time").c_str(), 0.05f, 30.0f, 2.0f, "s", 2));
            addDisp(mpc::floatParam((id + "rt").c_str(), (nm + "Rate/Time").c_str(), 0, 1, 0.5f, "", 3));
            addDisp(mpc::choiceParam((id + "clr").c_str(), (nm + "Clear").c_str(), {"Off", "On"}, 0));
            addDisp(mpc::choiceParam((id + "st").c_str(), (nm + "Stereo").c_str(), {"Off", "On"}, 0));
        }
        addDisp(mpc::floatParam("matt", "Pad Att", 0, 10, 0.1f, "s", 2, 0.3f));
        addDisp(mpc::floatParam("mrel", "Pad Rel", 0, 10, 0.5f, "s", 2, 0.3f));
        addFxParams("x", "", -1);   // effect mirrors: plain names on the FX pages
        for (int v = 0; v < kVoices; ++v) addFxParams(("v" + std::to_string(v + 1)).c_str(), ("V" + std::to_string(v + 1) + " ").c_str(), v);
        // PLAY header reset buttons: a tap glides Speed / Pitch / Time of the focused voice back over 1 s
        addDisp(mpc::choiceParam("rstspd", "Reset Speed", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("rstpitch", "Reset Pitch", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("rsttime", "Reset Time", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("at1spd", "At 1x Speed", {"Off", "On"}, 1));
        addDisp(mpc::choiceParam("at1pitch", "At 1x Pitch", {"Off", "On"}, 1));
        addDisp(mpc::choiceParam("at1time", "At 1x Time", {"Off", "On"}, 1));
        static_assert(kRF == 11, "kRes0 block size");
        addResoParams("r", "", -1);   // resonator mirrors: plain names on FX 1
        for (int v = 0; v < kVoices; ++v) addResoParams(("v" + std::to_string(v + 1) + "r").c_str(), ("V" + std::to_string(v + 1) + " ").c_str(), v);
        {
            const int defE[kVoices] = {86, 88, 89, 91}, defF[kVoices] = {93, 95, 96, 98};   // measured rows 3 and 4
            for (int v = 0; v < kVoices; ++v)
                addParam(mpc::intParam(("enote" + std::to_string(v + 1)).c_str(), ("E" + std::to_string(v + 1) + " Note").c_str(), 0, 127, defE[v]));
            for (int v = 0; v < kVoices; ++v)
                addParam(mpc::intParam(("fnote" + std::to_string(v + 1)).c_str(), ("R" + std::to_string(v + 1) + " Note").c_str(), 0, 127, defF[v]));   // REC pads (id kept from the old Freeze pads)
        }
        static_assert(kBF == 17, "kBds0 block size");
        addBeadsParams("b", "", -1);   // Beads mirrors: plain names on FX 4
        for (int v = 0; v < kVoices; ++v) addBeadsParams(("v" + std::to_string(v + 1) + "b").c_str(), ("V" + std::to_string(v + 1) + " ").c_str(), v);
        static_assert(kLF == 16 && kQF == 47, "MOD block sizes");
        addModParams(-1);   // MOD mirrors: plain names (the pages show plain labels)
        for (int k = 0; k < 2; ++k)   // MOD ENV canvases of the focused voice
        {
            const std::string id = "mc" + std::to_string(k + 1), nm = "ME" + std::to_string(k + 1) + " ";
            addDisp(mpc::floatParam((id + "head").c_str(), (nm + "Head").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "tx").c_str(), (nm + "Touch X").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((id + "ty").c_str(), (nm + "Touch Y").c_str(), 0, 1, 0, "", 4));
            for (int c = 0; c < kEnvCols; ++c) addDisp(mpc::intParam((id + "c" + std::to_string(c)).c_str(), (nm + "C" + std::to_string(c)).c_str(), 0, 2 * kVoices * kEnvLevels - 1, 0));   // Bipolar frames after the Unipolar ones
        }
        for (int v = 0; v < kVoices; ++v) addModParams(v);
        for (int v = 0; v < kVoices; ++v) addDisp(mpc::choiceParam(("mmark" + std::to_string(v + 1)).c_str(), ("Mod Mark " + std::to_string(v + 1)).c_str(), {"Off", "On"}, 0));
        addDisp(mpc::intParam("pickslot", "Pick Slot", 0, 4 * dmod::kSources, 0));   // 1-24: source x 4 + slot + 1
        for (int v = 0; v < kVoices; ++v)   // field circles: same ranges as Pan / Level
        {
            mpc::Param q = param(vp(v, fPan)); q.id = "fpan" + std::to_string(v + 1); q.name = "Field Pan " + std::to_string(v + 1);
            addDisp(q);
        }
        for (int v = 0; v < kVoices; ++v)
        {
            mpc::Param q = param(vp(v, fLevel)); q.id = "flvl" + std::to_string(v + 1); q.name = "Field Level " + std::to_string(v + 1);
            addDisp(q);
        }
        for (int k = 0; k < 2; ++k)
            for (int c = 0; c < kLfoCols; ++c)
                addDisp(mpc::intParam(("lp" + std::to_string(k + 1) + "c" + std::to_string(c)).c_str(), ("L" + std::to_string(k + 1) + " P" + std::to_string(c)).c_str(), 0, 2 * kVoices * kLfoLevels - 1, kLfoLevels / 2));
        for (int k = 0; k < 2; ++k)   // LFO Polarity: Bipolar (-1..+1 around the knob) or Unipolar (0..+1)
            addDisp(mpc::choiceParam(("ml" + std::to_string(k + 1) + "pol").c_str(), ("L" + std::to_string(k + 1) + " Polarity").c_str(), {"Bipolar", "Unipolar"}, 0));
        for (int v = 0; v < kVoices; ++v)
            for (int k = 0; k < 2; ++k)
                addParam(mpc::choiceParam(("v" + std::to_string(v + 1) + "ml" + std::to_string(k + 1) + "pol").c_str(), ("V" + std::to_string(v + 1) + " L" + std::to_string(k + 1) + " Polarity").c_str(), {"Bipolar", "Unipolar"}, 0));
        for (int k = 0; k < 16; ++k) addDisp(mpc::intParam(("probe" + std::to_string(k + 1)).c_str(), ("Page Probe " + std::to_string(k + 1)).c_str(), 0, 1000, 0));
        static_assert(kCF == 7, "REC block size");
        addRecParams(-1);   // REC mirrors (focused voice)
        for (int v = 0; v < kVoices; ++v) addRecParams(v);
        addDisp(mpc::choiceParam("reclamp", "Rec Lamp", {"Off", "On"}, 0));
        addDisp(mpc::floatParam("whead", "Write Head", 0, 1, 0, "", 4));
        addDisp(mpc::choiceParam("wshow", "Write Shown", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("noinput", "No Input", {"Off", "On"}, 1));
        addDisp(mpc::choiceParam("recclr", "Rec Clear", {"Off", "On"}, 0));
        addDisp(mpc::floatParam("rga", "Region A", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("rgb", "Region B", 0, 1, 1, "", 4));
        addDisp(mpc::choiceParam("rgwrap", "Region Wrap", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("rgshow", "Region Shown", {"Off", "On"}, 0));
        // MONITOR: the voice plays its live INPUT through its effects, level and pan (also while the voice is off)
        addDisp(mpc::choiceParam("mon", "Monitor", {"Off", "On"}, 0));
        addDisp(mpc::floatParam("monlvl", "Mon Level", -60, 6, -12, "dB", 1));
        for (int v = 0; v < kVoices; ++v)
        {
            const std::string id = "v" + std::to_string(v + 1), nm = "V" + std::to_string(v + 1) + " ";
            addParam(mpc::choiceParam((id + "mon").c_str(), (nm + "Monitor").c_str(), {"Off", "On"}, 0));
            addParam(mpc::floatParam((id + "monlvl").c_str(), (nm + "Mon Level").c_str(), -60, 6, -12, "dB", 1));
        }
        addDisp(mpc::choiceParam("reload", "Reload", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("hasorig", "Has Original", {"Off", "On"}, 0));
        addDisp(mpc::intParam("seen", "Seen Probe", 0, 1000, 0));
        for (int k = 0; k < 2; ++k)
            addDisp(mpc::choiceParam(("mme" + std::to_string(k + 1) + "pol").c_str(), ("ME" + std::to_string(k + 1) + " Polarity").c_str(), {"Bipolar", "Unipolar"}, 1));
        for (int v = 0; v < kVoices; ++v)
            for (int k = 0; k < 2; ++k)
                addParam(mpc::choiceParam(("v" + std::to_string(v + 1) + "me" + std::to_string(k + 1) + "pol").c_str(),
                                          ("V" + std::to_string(v + 1) + " ME" + std::to_string(k + 1) + " Polarity").c_str(), {"Bipolar", "Unipolar"}, 1));
        for (int k = 0; k < 2; ++k)
            addDisp(mpc::choiceParam(("mme" + std::to_string(k + 1) + "clr").c_str(), ("ME" + std::to_string(k + 1) + " Clear").c_str(), {"Off", "On"}, 0));
        // 0.4.0: the TUNING list (texts: the value of a text parameter changes when its text changes, as the sample list)
        addDisp(mpc::intParam("tnname", "Tuning Name", 0, 100000, 0));
        for (int r = 0; r < kTnRows; ++r) addDisp(mpc::intParam(("tnrow" + std::to_string(r + 1)).c_str(), ("Tuning Row " + std::to_string(r + 1)).c_str(), 0, 100000, 0));
        for (int r = 0; r < kTnRows; ++r) addDisp(mpc::choiceParam(("tnsel" + std::to_string(r + 1)).c_str(), ("Tuning Sel " + std::to_string(r + 1)).c_str(), {"Off", "On"}, 0));
        addDisp(mpc::floatParam("tntx", "Tuning Touch X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("tnty", "Tuning Touch Y", 0, 1, 0, "", 4));
        for (int k = 0; k < flist::kBarPieces; ++k)
        {
            addDisp(mpc::floatParam(("tnbarx" + std::to_string(k)).c_str(), ("Tuning Bar X" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam(("tnbary" + std::to_string(k)).c_str(), ("Tuning Bar Y" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        }
        // 0.5.0: the SHAPE PARAMs of the new LFO shapes, one per shape (stored 0..1, defaults as driftMod), automatable
        {
            static const char* ids[dmod::kSPs] = {"rough", "pull", "lorenz", "roessler", "logistic", "change", "henon", "expcurve", "shark", "decay", "steps"};
            static const char* nms[dmod::kSPs] = {"Rough", "Pull", "Lorenz", "Roessler", "Logistic", "Change", "Henon", "Exp Curve", "Shark", "Decay", "Steps"};
            for (int v = 0; v < kVoices; ++v)
                for (int k = 0; k < 2; ++k)
                    for (int sl = 0; sl < dmod::kSPs; ++sl)
                        addParam(mpc::floatParam(("v" + std::to_string(v + 1) + "ml" + std::to_string(k + 1) + ids[sl]).c_str(),
                                                 ("V" + std::to_string(v + 1) + " L" + std::to_string(k + 1) + " " + nms[sl]).c_str(), 0, 1,
                                                 mshape::paramSpec(mshape::kFractal + sl).def, "", 3));
        }
        for (int k = 0; k < 2; ++k) addDisp(mpc::intParam(("l" + std::to_string(k + 1) + "spname").c_str(), ("L" + std::to_string(k + 1) + " SP Name").c_str(), 0, 100000, 0));
        addDisp(mpc::choiceParam("shapelist", "Shape List", {"Off", "On"}, 0));
        addMsParams(-1);
        for (int v = 0; v < kVoices; ++v) addMsParams(v);
        addMsEditor();
        {   // RUN FREE / PLAY per source (user 2026-12-13)
            static const char* const nm[6] = {"L1", "L2", "ME1", "ME2", "MS1", "MS2"};
            for (int s = 0; s < 6; ++s) addDisp(mpc::choiceParam(("mrun" + std::to_string(s + 1)).c_str(), (std::string(nm[s]) + " Run").c_str(), {"FREE", "PLAY"}, 0));
            for (int v = 0; v < kVoices; ++v)
                for (int s = 0; s < 6; ++s)
                    addParam(mpc::choiceParam(("v" + std::to_string(v + 1) + "run" + std::to_string(s + 1)).c_str(),
                                              ("V" + std::to_string(v + 1) + " " + nm[s] + " Run").c_str(), {"FREE", "PLAY"}, 0));
        }
        // BITS (user 2026-12-14)
        addParam(mpc::intParam("bit", "Bit", 1, kBits, 1));
        addDisp(mpc::intParam("bitcur", "Bit Cur", 0, kBits - 1, 0));
        addDisp(mpc::intParam("bitwait", "Bit Wait", 0, kBits, 0));
        addDisp(mpc::intParam("bitpick", "Bit Pick", 0, kBits, 0));
        addDisp(mpc::boolParam("bitcopy", "Bit Copy", false));
        addDisp(mpc::boolParam("bitpaste", "Bit Paste", false));
        addDisp(mpc::boolParam("bitclear", "Bit Clear", false));
        addDisp(mpc::intParam("bitflash", "Bit Flash", 0, 2 * kBits, 0));   // paste / clear feedback (user 2026-12-16)
        limitAutomation();
#ifdef DL_MEASURE
        mCt_[1] = nowMs();   // parameters added
#endif
        buildDests();
        {   // each LFO its own random numbers, Perlin seed and chaos start: new random ones for each instance (never repeats)
            std::random_device rd;
            const uint32_t t = (uint32_t)std::chrono::steady_clock::now().time_since_epoch().count();
            for (int v = 0; v < kVoices; ++v)
                for (int k = 0; k < 2; ++k)
                {
                    uint32_t r[4];
                    for (int i = 0; i < 4; ++i) r[i] = rd() ^ (t * 0x9E3779B9u + (uint32_t)(v * 8 + k * 4 + i) * 0x85EBCA6Bu);
                    dmod::randomStart(mod_[v].lfo[k], r);
                }
        }
        if (numParams() != kNumParams) std::abort();
        for (int v = 0; v < kVoices; ++v) for (int k = 0; k < 2; ++k) msStore_[v][k] = mseg::flat(false);   // Unipolar: 0
        msPublish();
        for (Bit& b : bits_) b = defaultBit();   // BITS: all 32 start at the default settings (bit 1 = the parameters)

        for (int i = 0; i < kNumParams; ++i) seen_[i] = getNormalised(i);
        // a new instance: voices 1-4 get the plugin's samples 1-4 (constructor: file I/O allowed here)
        for (int v = 0; v < kVoices && v < (int)builtIn.size(); ++v) assignVoice(v, "content:" + builtIn[(size_t)v].name + ".wav", false);
        browseTo(builtIn.empty() ? std::string() : mpc::contentPath("Samples"));
#ifdef DL_MEASURE
        mCt_[2] = nowMs();   // samples loaded
#endif
        tnL_.rows = kTnRows;
        tnL_.count = (int)scales_.size();
        loadTuning(0);   // the built-in 12-EDO (a project's state may replace it)
        lastScale_ = getInt(kTuning);
        allocStretch();
#ifdef DL_MEASURE
        mCt_[3] = nowMs();   // STRETCH engines
#endif
        for (dfx::Voice& fx : fx_) fx.alloc(44100.0);   // the delay lines (prepare re-allocates for another rate)
#ifdef DL_MEASURE
        mCt_[4] = nowMs();   // effects
#endif
        for (int v = 0; v < kVoices; ++v) { str_[v].mode = getInt(sStretch(v)); str_[v].mix = (float)str_[v].mode; }
        for (std::atomic<int>& r : lenReq_) r.store(-1);
        { std::lock_guard<std::mutex> g(regM()); reg().push_back(this); }
        saver_ = std::thread([this] { saverLoop(); });
        worker_ = std::thread([this] { workerLoop(); });
#ifdef DL_MEASURE
        mCt_[5] = nowMs();   // constructor end
#endif
    }

    ~DriftLoop() override
    {
        { std::lock_guard<std::mutex> g(regM()); reg().erase(std::remove(reg().begin(), reg().end(), this), reg().end()); }
        quit_.store(true);
        if (worker_.joinable()) worker_.join();
        seqBus_.close();   // after the worker (it ticks the bus)
        { std::lock_guard<std::mutex> l(saveM_); saveQuit_ = true; }
        saveCv_.notify_one();
        if (saver_.joinable()) saver_.join();   // a take's file is finished first
        livein::closeSegment(seg_.load(), false);
    }

    // ------------------------------------------------------------------------------------------------
    // audio
    // ------------------------------------------------------------------------------------------------
    void prepare(double sr, int) override
    {
#ifdef DL_MEASURE
        if (mPrep_.load() == 0) { mPrep_.store(nowMs()); mFmtAtPrep_.store(mFmtW_.load()); }
#endif
        sr_ = sr > 0 ? sr : 44100.0;
        gateStep_ = (float)(1.0 / (kGateSec * sr_));
        for (dfx::Voice& fx : fx_) fx.alloc(sr_);   // no-op at the same rate
    }

    void reset() override
    {
        for (Voice& vo : voices_) { vo.gate = false; vo.gain = 0.0f; vo.ramp = 0.0f; vo.init = false; }
        for (int v = 0; v < kVoices; ++v)
        {
            StrVoice& S = str_[v];
            S.active = false; S.sv.init = false; S.smp = nullptr;
            S.mode = getInt(sStretch(v)); S.mix = (float)S.mode;
            fx_[v].reset();
        }
    }

    void process(mpc::ProcessContext& ctx) override
    {
        float* outL = ctx.outputs[0];
        float* outR = ctx.numOutputs > 1 ? ctx.outputs[1] : nullptr;
        const int n = ctx.numFrames;
        for (int i = 0; i < n; ++i) { outL[i] = 0.0f; if (outR) outR[i] = 0.0f; }

        // pads (MIDI): voice gates; the block is short, so events act at the block start
        const int chSel = getInt(kMidiCh);
#ifdef DL_MEASURE
        const double mT0 = nowMs();
        if (mFirstBlock_.load() == 0) { mFirstBlock_.store(mT0); mFmtAtBlock_.store(mFmtW_.load()); }
        {
            const double last = mLastStart_.exchange(mT0);
            if (last > 0) { const double g = mT0 - last; if (g > mGapMax_.load()) mGapMax_.store(g); if (g > 2.5 * n / 44.1) mGaps_.fetch_add(1); }
            mFrames_.store(n);
        }
        struct ProcTimer { DriftLoop* p; double t0; ~ProcTimer() { const double d = nowMs() - t0; if (d > p->mProcMax_.load()) p->mProcMax_.store(d); } } mTimer{this, mT0};
        if (const livein::Segment* sg = mSeg_.load(std::memory_order_acquire))   // live input test: what driftLoop In wrote
        {
            const int64_t nowN = livein::nowNs();
            const uint64_t w = sg->h.writePos.load(std::memory_order_acquire);
            const double since = (double)(nowN - sg->h.lastProcessNs.load(std::memory_order_relaxed)) * 1e-6;
            if (mSegLastW_ > 0 || w > 0)
            {
                const int64_t adv = (int64_t)(w - mSegLastW_);
                mSegAdvMin_ = std::min(mSegAdvMin_, adv); mSegAdvMax_ = std::max(mSegAdvMax_, adv);
                mSegSinceMin_ = std::min(mSegSinceMin_, since); mSegSinceMax_ = std::max(mSegSinceMax_, since);
                const uint64_t from = w - (uint64_t)std::min<int64_t>(std::max<int64_t>(adv, 0), 4096);
                for (uint64_t k = from; k < w; ++k)
                {
                    const uint32_t i = (uint32_t)(k % livein::kCapacity);
                    mSegPeak_ = std::max(mSegPeak_, std::max(std::fabs(sg->l[i]), std::fabs(sg->r[i])));
                }
                ++mSegBlocks_;
            }
            mSegLastW_ = w;
        }
#endif
        const bool learning = getInt(kLearn) == 1;
        int vnote[kVoices];
        for (int v = 0; v < kVoices; ++v) vnote[v] = getInt(kNote0 + v);
#ifdef DL_MEASURE   // measurement build only (2026-11-30): pad notes and transport fields, logged by the worker
        {
            const mpc::Transport& tr = ctx.transport;
            mTr_[0].store(tr.valid); mTr_[1].store(tr.playing); mTr_[2].store(tr.cycling); mTr_[3].store(tr.tempoValid); mTr_[4].store(tr.ppqValid);
            mBpm_.store(tr.bpm); mPpq_.store(tr.ppqPos); mBar_.store(tr.barStartPpq); mCs_.store(tr.cycleStartPpq); mCe_.store(tr.cycleEndPpq);
            if (tr.ppqValid && mLastPpq_ >= 0 && tr.ppqPos < mLastPpq_ - 1e-6) { mJumpFrom_.store(mLastPpq_); mJumpTo_.store(tr.ppqPos); mJumps_.fetch_add(1); }
            mLastPpq_ = tr.ppqValid ? tr.ppqPos : -1;
            for (int e = 0; e < ctx.numMidiEvents; ++e)
            {
                const mpc::MidiEvent& ev = ctx.midi[e];
                const uint32_t w = mMidiW_.load(std::memory_order_relaxed);
                mMidi_[w & 255] = {ev.data[0], ev.data[1], ev.data[2]};
                mMidiW_.store(w + 1, std::memory_order_release);
            }
        }
#endif
        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            if (chSel > 0 && ev.channel() != chSel - 1) continue;
            if (ev.isAllNotesOff()) { if (getInt(kStopKills) == 1) for (Voice& vo : voices_) vo.gate = false; continue; }
            if (!ev.isNoteOn() && !ev.isNoteOff()) continue;
            {   // pad colours: which of driftLoop's 16 pads are held (the MPC flashes a hit pad; driftLoop paints over it)
                const int rows[4] = {kNote0, kGNote0, kENote0, kFNote0};
                for (int r = 0; r < 4; ++r)
                    for (int k = 0; k < kVoices; ++k)
                        if (getInt(rows[r] + k) == ev.note())
                        {
                            const uint32_t bit = 1u << (r * 4 + k);
                            if (ev.isNoteOn()) padHeld_.fetch_or(bit, std::memory_order_relaxed);
                            else { padHeld_.fetch_and(~bit, std::memory_order_relaxed); padTouched_.fetch_or(bit, std::memory_order_relaxed); }
                        }
            }
            if (learning)   // LEARN: the worker assigns the note to the next voice; pads do not play meanwhile
            {
                if (ev.isNoteOn()) learnNote_.store(ev.note() + 1);
                continue;
            }
            int v = -1;
            for (int k = 0; k < kVoices; ++k) if (vnote[k] == ev.note()) { v = k; break; }
            if (v < 0)
            {
                // gesture pads: press / release go to the worker (recording, playback, double tap)
                for (int k = 0; k < kVoices; ++k)
                    if (getInt(kGNote0 + k) == ev.note())
                    {
                        const uint32_t w = gestW_.load(std::memory_order_relaxed);
                        gestEv_[w & (kGestEv - 1)] = (int8_t)(ev.isNoteOn() ? k + 1 : -(k + 1));
                        gestW_.store(w + 1, std::memory_order_release);
                        break;
                    }
                // envelope trigger pads (row 3): a ONCE MOD envelope with Pad Trig On starts again
                if (ev.isNoteOn())
                    for (int k = 0; k < kVoices; ++k)
                        if (getInt(kENote0 + k) == ev.note())
                        {
                            for (int e = 0; e < 2; ++e) if (getInt(qv(k, e, qPad)) == 1) mod_[k].trig[e] = true;
                            for (int e = 0; e < 2; ++e) if (getInt(msv(k, e, wPad)) == 1) mod_[k].trig[2 + e] = true;   // MSEG 1-2
                        }
                // REC pads (row 4, pads 13-16): a press starts / stops recording on the voice
                if (ev.isNoteOn())
                    for (int k = 0; k < kVoices; ++k)
                        if (getInt(kFNote0 + k) == ev.note()) { recWant_[k].fetch_xor(1); break; }
                continue;
            }
            const bool hold = getInt(vp(v, fMode)) == 1;
            if (ev.isNoteOn())
            {
                padFocus_.store(v + 1);   // edit focus = last touched pad (worker applies it)
                const bool on = hold ? true : !voices_[v].gate;
                if (on && !voices_[v].gate) gateOn(v);
                voices_[v].gate = on;
            }
            else if (hold) voices_[v].gate = false;
        }

        // project load: voices that were playing start again (Latch only; a Hold pad is not held)
        if (const int rg = restoreGates_.exchange(0); rg & 0x100)
            for (int v = 0; v < kVoices; ++v)
                if ((rg >> v) & 1 && getInt(vp(v, fMode)) == 0 && !voices_[v].gate) { gateOn(v); voices_[v].gate = true; }
        // a bit switch (user 2026-12-14): LATCH voices of the new bit start as from a pad hit, voices not in it stop;
        // a HOLD voice never starts (it needs its held pad)
        if (const int bg = bitGates_.exchange(0); bg & 0x100)
            for (int v = 0; v < kVoices; ++v)
            {
                const bool on = (bg >> v) & 1;
                if (on && getInt(vp(v, fMode)) == 0 && !voices_[v].gate) { gateOn(v); voices_[v].gate = true; }
                else if (!on && voices_[v].gate) voices_[v].gate = false;
            }
        for (int v = 0; v < kVoices; ++v) gateNow_[v].store(voices_[v].gate, std::memory_order_relaxed);   // for the bits
        blocks_.fetch_add(1, std::memory_order_relaxed);
        const float master = get(kMaster) <= -59.9f ? 0.0f : mpc::dsp::dbToGain(get(kMaster));
        const SnapTable* snap = snap_.load(std::memory_order_acquire);
        startsLeft_ = 1;
        ++blockNo_;
        {   // MOD: transport (LFO Reset: the MPC starts playing or its loop wraps; jumps while stopped are ignored)
            const mpc::Transport& tr = ctx.transport;
            const bool playing = tr.valid && tr.playing;
            bool resetEvt = false;
            if (playing) resetEvt = !wasPlaying_ || (tr.ppqValid && lastPpq_ >= 0.0 && tr.ppqPos < lastPpq_ - 1e-6);
            wasPlaying_ = playing;
            lastPpq_ = tr.ppqValid ? tr.ppqPos : -1.0;
            const double bpm = tr.tempoValid && tr.bpm > 1.0 ? tr.bpm : 120.0;
            const double barBeats = tr.timeSigDenominator > 0 ? tr.timeSigNumerator * 4.0 / tr.timeSigDenominator : 4.0;
            bpm_.store(bpm, std::memory_order_relaxed); barBeats_.store(barBeats, std::memory_order_relaxed);
            {   // BITS (user 2026-12-14, as driftMod): a seqSwitch command at its time; the knob / buttons at the next bar
                // line, at once while stopped; the worker applies the switch
                const double qps = bpm / 60.0 / (sr_ > 0 ? sr_ : 44100.0);
                int q = -1;
                if (seqBus_.block(playing, tr.ppqPos, qps, n, q) >= 0 && q >= 0 && q < kBits)
                {
                    applyBit_.store(q, std::memory_order_release);
                    reqBit_.store(-1, std::memory_order_release);
                }
                bitBusWait_.store(seqBus_.follow.waiting ? seqBus_.follow.seq + 1 : 0, std::memory_order_release);
                int r = reqBit_.load(std::memory_order_acquire);
                if (r >= 0)
                {
                    bool now = !playing || !tr.ppqValid;
                    if (!now)
                    {
                        const double line = std::ceil(tr.ppqPos / barBeats - 1e-9) * barBeats;   // the next bar line (or this one)
                        now = line < tr.ppqPos + qps * n;
                    }
                    const int want = r;
                    if (now && reqBit_.compare_exchange_strong(r, -1)) applyBit_.store(want, std::memory_order_release);
                }
            }
            for (int v = 0; v < kVoices; ++v) computeMod(v, n, bpm, barBeats, resetEvt, playing);
        }
        {   // live recording: this block's input (read for all voices at once), then each voice's REC state
            const int ni = std::min(n, kInMax);
            const livein::Segment* sgr = seg_.load(std::memory_order_acquire);
            if (sgr) sgr->h.readerNs.store(livein::nowNs(), std::memory_order_relaxed);   // driftLoop In mutes its own output
            reader_.read(sgr, inL_, inR_, ni);
            for (int i = ni; i < n && i < kInMax; ++i) inL_[i] = inR_[i] = 0.0f;
            const mpc::Transport& tr = ctx.transport;
            const bool playing = tr.valid && tr.playing && tr.ppqValid;
            bool barNow = false;   // a bar started during the last block (SYNC acts in this block)
            if (playing && tr.tempoValid)
            {
                const double bb = tr.timeSigDenominator > 0 ? tr.timeSigNumerator * 4.0 / tr.timeSigDenominator : 4.0;
                const double into = std::fmod(std::max(0.0, tr.ppqPos - tr.barStartPpq), bb);
                barNow = into < n * tr.bpm / (60.0 * sr_) + 1e-9;
            }
            for (int v = 0; v < kVoices; ++v) recBlock(v, n, playing, barNow);
        }
        for (int off = 0; off < n; off += kMaxN)
        {
            const int m = std::min(kMaxN, n - off);
            chunkOff_ = off;
            for (int v = 0; v < kVoices; ++v) renderAll(v, outL + off, outR ? outR + off : nullptr, m, master, snap);
        }
    }

    // host thread: touch values into a ring (worker does the work)
    void parameterChanged(int index, float plain) override
    {
        // a burst of parameter writes from another thread = a state restore (the framework sets every parameter,
        // then calls loadExtraState): the worker holds still meanwhile (see workerLoop)
        if (std::this_thread::get_id() != workerId_) foreign_.fetch_add(1, std::memory_order_relaxed);
        bool envTouchParam = false;
        for (int e = 0; e < 2; ++e) for (int v = 0; v < kVoices; ++v) if (index == gTX(e, v) || index == gTY(e, v)) envTouchParam = true;
        for (int e = 0; e < 2; ++e) if (index == mTX(e) || index == mTY(e)) envTouchParam = true;   // AMP ENV / PAN ENV
        for (int k = 0; k < 2; ++k) if (index == qcTX(k) || index == qcTY(k)) envTouchParam = true;   // MOD ENV 1 / 2
#ifdef DL_MEASURE
        if (index >= kProbe0 && index < kProbe0 + 16)
        {
            const uint32_t w = mFmtW_.load(std::memory_order_relaxed);
            mFmt_[w & 4095] = {-1000 - index, plain};   // a write to a probe: index < 0, the value in place of the time
            mFmtW_.store(w + 1, std::memory_order_release);
        }
#endif
        if (!envTouchParam && index != kFTouchX && index != kFTouchY && index != kWTouchX && index != kWTouchY && index != kLTouchX && index != kLTouchY) return;
        const uint32_t w = ringW_.load(std::memory_order_relaxed);
        ring_[w & (kRing - 1)] = {index, plain};
        ringW_.store(w + 1, std::memory_order_release);
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        // the MPC asks for a page's probe text when it shows the page (measured on the G2): the page now shown
        if (index >= kProbe0 && index < kProbe0 + kPages) page_.store(index - kProbe0 + 1, std::memory_order_relaxed);
        // MSEG 1 / MSEG 2 (user 2026-12-13): their own probes; pages 16 and 17
        if (index >= kMsProbe0 && index < kMsProbe0 + 2) { page_.store(16 + index - kMsProbe0, std::memory_order_relaxed); out = " "; return true; }
        if (index >= mse(zQ0) && index < mse(zQ0) + 4)   // a row-3 Q-Link: the text of what it turns now
        {
            const int t = msQTarget(index - mse(zQ0));
            const float pl = param(t).toPlain(getNormalised(t));
            if (formatValue(t, pl, out)) return true;
            const mpc::Param& pr = param(t);
            if (!pr.choices.empty()) { const int c = std::max(0, std::min((int)pr.choices.size() - 1, (int)std::lround(pl))); out = pr.choices[(size_t)c]; return true; }
            char b[24]; std::snprintf(b, sizeof b, "%.2f", pl); out = b; return true;
        }
        if (index >= kMsE0 && index < kMsProbe0 && msEditor_.text(index, out)) return true;
        if (index >= kMsM0 && index < kMsE0)   // MSEG 1-2: mirrors and voices
        {
            const bool mirror = index < kMsV0;
            const int o = mirror ? index - kMsM0 : (index - kMsV0) % (2 * kSF);
            const int v = mirror ? focus() : (index - kMsV0) / (2 * kSF), k = o / kSF, fld = o % kSF;
            char b2[24];
            if (fld == wTime)
            {
                if (mirror && getInt(msv(v, k, wSync)) == 1) { out = dmod::divName((int)std::lround(param(index).toNormalised(plain) * (dmod::kDivs - 1))); return true; }
                std::snprintf(b2, sizeof b2, "%.2f s", plain); out = b2; return true;
            }
            if (fld >= wDest0 && fld < wDest0 + 4) { out = dmod::dest((int)std::lround(plain)).name; return true; }
            if (fld >= wAmt0 && fld < wAmt0 + 4) { const int r = (int)std::lround(plain); if (r == 0) out = "0%"; else { std::snprintf(b2, sizeof b2, "%+d%%", r); out = b2; } return true; }
            return false;
        }
        if (index == kSeen) seenAt_.store(nowMs(), std::memory_order_relaxed);   // a page of this instance is on screen
#ifdef DL_MEASURE   // which texts the MPC asks for, and when (page detection test)
        {
            const uint32_t w = mFmtW_.load(std::memory_order_relaxed);
            mFmt_[w & 4095] = {index, nowMs()};
            mFmtW_.store(w + 1, std::memory_order_release);
        }
#endif
        char b[96];
        int v = -1, f = -1;
        if (index >= kMirror0 && index < kVoice0) { f = index - kMirror0; v = focus(); }
        else if (index >= kVoice0 && index < kOn0) { v = (index - kVoice0) / kVF; f = (index - kVoice0) % kVF; }
        if (f >= 0)
        {
            const double secs = v >= 0 ? vsecs_[v].load() : 0.0;
            switch (f)
            {
                case fStart: case fLen:
                    std::snprintf(b, sizeof b, "%.3fs", plain * secs); out = b; return true;
                case fSpeed:
                {
                    // the mirror shows Pitch while the focused voice is in STRETCH (same +-2400 c range as Speed)
                    out = speedText(plain); return true;
                }
                case fLevel:   // height 0..1, gain = height^2: dB = 40 log10(height)
                    if (plain <= 0.001f) { out = "-inf dB"; return true; }
                    std::snprintf(b, sizeof b, "%.1f dB", 40.0f * std::log10(plain)); out = b; return true;
                case fPan:
                    if (std::fabs(plain) < 0.5f) out = "C";
                    else { std::snprintf(b, sizeof b, "%c%d", plain < 0 ? 'L' : 'R', (int)std::lround(std::fabs(plain))); out = b; }
                    return true;
                case fRand:
                    std::snprintf(b, sizeof b, "%d%%", (int)std::lround(plain)); out = b; return true;
                case fSample:
                {
                    std::lock_guard<std::mutex> l(browseM_);
                    out = vpath_[v].empty() ? std::string("-") : displayName(vpath_[v]);
                    if (missing_[v].load()) out = "(missing) " + out;
                    return true;
                }
                default: return false;
            }
        }
        if (index == kFTime || (index >= kStr0 && index < kStr0 + 3 * kVoices && (index - kStr0) % 3 == 2))
        {
            out = timeText(plain);
            return true;
        }
        if (index >= kStr0 && index < kStr0 + 3 * kVoices && (index - kStr0) % 3 == 1)
        {
            std::snprintf(b, sizeof b, "%+.1fc x%.3f", plain, std::pow(2.0, plain / 1200.0)); out = b; return true;
        }
        if (index >= kSP0 && index < kSPName0) { out = spText(mshape::kFractal + (index - kSP0) % dmod::kSPs, plain); return true; }   // SHAPE PARAMs
        if (index >= kSPName0 && index < kSPName0 + 2)   // the PW fader's name line: PW, ROUGH, CHAOS ... ('-': none)
        {
            const char* nm = mshape::paramSpec(getInt(lv(focus(), index - kSPName0, lShape))).name;
            out = nm;
            return true;
        }
        if ((index >= kModM0 && index < kModC0) || (index >= kModV0 && index < kModMark0))   // MOD
        {
            const bool mirror = index < kModC0;
            const int v = mirror ? focus() : (index - kModV0) / kModBlk;
            const int o = mirror ? index - kModM0 : (index - kModV0) % kModBlk;
            const bool lfo = o < 2 * kLF;
            const int k = lfo ? o / kLF : (o - 2 * kLF) / kQF, fld = lfo ? o % kLF : (o - 2 * kLF) % kQF;
            char b2[24];
            auto amtText = [&]() { const int r = (int)std::lround(plain); if (r == 0) out = "0%"; else { std::snprintf(b2, sizeof b2, "%+d%%", r); out = b2; } return true; };
            auto divText = [&]() { out = dmod::divName((int)std::lround(param(index).toNormalised(plain) * (dmod::kDivs - 1))); return true; };
            if (lfo)
            {
                if (fld == lRate)
                {
                    if (mirror && getInt(lv(v, k, lSync)) == 1) return divText();
                    std::snprintf(b2, sizeof b2, plain < 10.0f ? "%.2f Hz" : "%.1f Hz", plain); out = b2; return true;
                }
                if (fld == lPW && mirror) { out = spText(getInt(lv(v, k, lShape)), param(index).toNormalised(plain)); return true; }   // the shape's control
                if (fld == lPW) { std::snprintf(b2, sizeof b2, "%d%%", (int)std::lround(plain)); out = b2; return true; }
                if (fld == lPhase) { std::snprintf(b2, sizeof b2, "%d\xC2\xB0", (int)std::lround(plain)); out = b2; return true; }
                if (fld >= lDest0 && fld < lDest0 + 4) { out = dmod::dest((int)std::lround(plain)).name; return true; }
                if (fld >= lAmt0 && fld < lAmt0 + 4) return amtText();
                return false;
            }
            if (fld == qTime)
            {
                if (mirror && getInt(qv(v, k, qSync)) == 1) return divText();
                std::snprintf(b2, sizeof b2, "%.2f s", plain); out = b2; return true;
            }
            if (fld >= qDest0 && fld < qDest0 + 4) { out = dmod::dest((int)std::lround(plain)).name; return true; }
            if (fld >= qAmt0 && fld < qAmt0 + 4) return amtText();
            return false;
        }
        if (index >= kBds0 && index < kBdsV0 + kVoices * kBF)   // Beads
        {
            const int f = (index - kBds0) % kBF;
            const int v = index < kBdsV0 ? focus() : (index - kBdsV0) / kBF;
            char b2[24];
            switch (f)
            {
                case bTime: case bSize: case bShape: case bFeedback: case bMix: case bReverb:
                    std::snprintf(b2, sizeof b2, "%d%%", (int)std::lround(plain)); out = b2; return true;
                case bTimeRnd: case bSizeRnd: case bShapeRnd: case bPitchRnd:
                {
                    const int r = (int)std::lround(plain);
                    if (r == 0) out = "0%"; else { std::snprintf(b2, sizeof b2, "%+d%%", r); out = b2; }
                    return true;
                }
                case bPitch:
                {
                    const float st = beadsPitch(plain, getInt(vp(v, fSnap)) == 1, snap_.load(std::memory_order_acquire));
                    std::snprintf(b2, sizeof b2, "%+.1f st", st); out = b2; return true;
                }
                case bDensity:   // Beads: left of the centre = regular (clock), right = random; 48-52 % = no grains
                {
                    const float d = plain * 0.01f;
                    if (d < 0.48f) std::snprintf(b2, sizeof b2, "Clock %d%%", (int)std::lround((0.48f - d) / 0.48f * 100.0f));
                    else if (d > 0.52f) std::snprintf(b2, sizeof b2, "Random %d%%", (int)std::lround((d - 0.52f) / 0.48f * 100.0f));
                    else std::snprintf(b2, sizeof b2, "Off");
                    out = b2; return true;
                }
                default: return false;
            }
        }
        if (index >= kRes0 && index < kResV0 + kVoices * kRF)   // resonator
        {
            const int f = (index - kRes0) % kRF;
            const int v = index < kResV0 ? focus() : (index - kResV0) / kRF;
            if (f == rPitch) { out = noteText(plain); return true; }
            if (f == rBal || (f == rWidth && index < kResV0 && getInt(rv(v, rOut)) == 1)) { out = balText(plain); return true; }
            if (f == rStruct || f == rBright || f == rDamp || f == rPos || f == rWidth || f == rMix)
            {
                char b2[16]; std::snprintf(b2, sizeof b2, "%d%%", (int)std::lround(plain)); out = b2; return true;
            }
            return false;
        }
        if (index >= kFx0 && index < kFxV0 + kVoices * kFXF) return fxText((index - kFx0) % kFXF, plain, out);
        if (index == kHdrSpd) { out = headerText(focus()); return true; }
        if ((index == kMonM0 + 1 || (index >= kMonV0 && index < kMonV0 + 2 * kVoices && (index - kMonV0) % 2 == 1)) && plain <= -59.9f) { out = "-inf dB"; return true; }
        if (index == kMaster && plain <= -59.9f) { out = "-inf dB"; return true; }
        if (index == kZoom) { std::snprintf(b, sizeof b, "x%.1f", plain); out = b; return true; }
        if (index == mRT(0) || index == mRT(1))   // AMP ENV / PAN ENV: the focused voice's Rate (Loop) or Time (Free)
        {
            const int e = index == mRT(1) ? 1 : 0, v = focus();
            if (getInt(gSync(e, v)) == 0) { out = param(gRate(e, v)).display((float)rtRate(plain)); return true; }
            std::snprintf(b, sizeof b, "%.2f s", rtTime(plain)); out = b; return true;
        }
        if (index >= kRT0 && index < kRT0 + 2 * kVoices)
        {
            const int e = (index - kRT0) / kVoices, v = (index - kRT0) % kVoices;
            if (getInt(gSync(e, v)) == 0) { out = param(gRate(e, v)).display((float)rtRate(plain)); return true; }
            std::snprintf(b, sizeof b, "%.2f s", rtTime(plain)); out = b; return true;
        }
        if (index == kTuning || index == kTnName) { std::lock_guard<std::mutex> l(tnM_); out = tnName_; return true; }
        if (index >= kTnRow0 && index < kTnRow0 + kTnRows)
        {
            std::lock_guard<std::mutex> l(tnM_);
            const int e = tnL_.scroll + (index - kTnRow0);
            out = e >= 0 && e < (int)scales_.size() ? scales_[(size_t)e].name : std::string();
            return true;
        }
        if (index == kListQ)   // first shown row / files
        {
            int count;
            { std::lock_guard<std::mutex> l(browseM_); count = (int)entries_.size(); }
            std::snprintf(b, sizeof b, "%d / %d", std::min(count, (int)std::lround(plain) + 1), count);
            out = b; return true;
        }
        {   // the MPC does not append the unit (host-contract.md): float parameters with a unit show it here
            const mpc::Param& pr = param(index);
            if (pr.kind == mpc::Param::Kind::Float && !pr.unit.empty() && !(index >= kWave0 && index < kWave0 + kCols))
            {
                out = pr.display(plain) + (pr.unit == "x" ? "x" : " " + pr.unit);
                return true;
            }
        }
        if (index >= kListRow0 && index < kListRow0 + kListRows)
        {
            std::lock_guard<std::mutex> l(browseM_);
            const int i = listScroll_.load() + (index - kListRow0);
            if (i < 0 || i >= (int)entries_.size()) { out.clear(); return true; }
            const BEntry& e = entries_[(size_t)i];
            out = e.kind == 0 ? std::string("..") : (e.kind == 1 || e.kind == 4) ? e.name + "/" : e.kind == 3 ? e.name : displayName(e.path);
            return true;
        }
        if (index == kListTitle)
        {
            std::lock_guard<std::mutex> l(browseM_);
            out = statusUntil_ > nowMs() ? status_ : title_;
            return true;
        }
        return false;
    }

    // effect value texts: '1.20 kHz', '350 ms', '8.0 bit', '11.0 kHz', '25%', Morph 'LP 100%',
    // Drive Tone '+6.0 dB' / 'Flat', Dly Tone 'LP 4.20 kHz' / 'Flat' / 'HP 250 Hz', AM Rate '0.10 Hz' / '1.20 kHz'
    static bool fxText(int f, float plain, std::string& out)
    {
        char b[48];
        auto hz = [&](float h, const char* pre) {
            if (h >= 1000.0f) std::snprintf(b, sizeof b, "%s%.2f kHz", pre, h / 1000.0f);
            else std::snprintf(b, sizeof b, "%s%.0f Hz", pre, h);
            out = b; return true; };
        switch (f)
        {
            case xMorph:
            {
                const float m = std::max(0.0f, std::min(1.0f, plain));
                if (std::fabs(m - 0.5f) < 0.005f) out = "BP 100%";
                else if (m < 0.5f) { std::snprintf(b, sizeof b, "LP %d%%", (int)std::lround((1.0f - 2.0f * m) * 100.0f)); out = b; }
                else { std::snprintf(b, sizeof b, "HP %d%%", (int)std::lround((2.0f * m - 1.0f) * 100.0f)); out = b; }
                return true;
            }
            case xCutoff: return hz(plain, "");
            case xSrr:
                if (plain >= 1000.0f) std::snprintf(b, sizeof b, "%.1f kHz", plain / 1000.0f);
                else std::snprintf(b, sizeof b, "%.0f Hz", plain);
                out = b; return true;
            case xAmRate:
                if (plain >= 1000.0f) std::snprintf(b, sizeof b, "%.2f kHz", plain / 1000.0f);
                else if (plain >= 100.0f) std::snprintf(b, sizeof b, "%.0f Hz", plain);
                else std::snprintf(b, sizeof b, "%.2f Hz", plain);
                out = b; return true;
            case xCrush: std::snprintf(b, sizeof b, "%.1f bit", 16.0f - 15.0f * plain * 0.01f); out = b; return true;
            case xDTime: std::snprintf(b, sizeof b, "%.0f ms", plain); out = b; return true;
            case xDTone:
            {
                const float db = plain * 0.12f;
                if (std::fabs(db) < 0.05f) { out = "Flat"; return true; }
                std::snprintf(b, sizeof b, "%+.1f dB", db); out = b; return true;
            }
            case xDlyTone:
            {
                const float t = plain * 0.01f;
                if (std::fabs(t) < 0.001f + 1e-6f) { out = "Flat"; return true; }
                if (t < 0.0f) return hz(18000.0f * std::pow(1000.0f / 18000.0f, -t), "LP ");
                return hz(20.0f * std::pow(1000.0f / 20.0f, t), "HP ");
            }
            case xReso: case xFDrive: case xDrive: case xDirtMix: case xDither: case xJitter: case xAmDepth:
            case xDFb: case xDMix: case xWow: case xFlutter: case xSat: case xDWidth:
                std::snprintf(b, sizeof b, "%d%%", (int)std::lround(plain)); out = b; return true;
            default: return false;   // On switches, Drive Type, AM Shape, AM Track, Ping-pong: their choice names
        }
    }
    // Reso Pitch text: 'C3 +12c' (C4 = 60)
    static std::string noteText(float n)
    {
        static const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const int k = (int)std::lround(n);
        const int c = (int)std::lround((n - (float)k) * 100.0f);
        char b[24];
        if (c == 0) std::snprintf(b, sizeof b, "%s%d", names[((k % 12) + 12) % 12], k / 12 - 1);
        else std::snprintf(b, sizeof b, "%s%d %+dc", names[((k % 12) + 12) % 12], k / 12 - 1, c);
        return b;
    }
    // Reso Balance (Mono) text: 'Odd 70%' / 'Even 70%' / 'Equal'
    static std::string balText(float p)
    {
        const int q = (int)std::lround(p);
        if (q == 50) return "Equal";
        char b[24];
        if (q < 50) std::snprintf(b, sizeof b, "Odd %d%%", 100 - q);
        else std::snprintf(b, sizeof b, "Even %d%%", q);
        return b;
    }
    // the Speed knob is called Pitch while the focused voice is in STRETCH
    bool formatName(int index, std::string& out) override
    {
        if (index == mp(fSpeed) && getInt(sStretch(focus())) == 1) { out = "Pitch"; return true; }
        return false;
    }
    static std::string timeText(float p)   // "0.50x", "Freeze" at 0
    {
        const double t = timeOf(p);
        if (t <= 0.0) return "Freeze";
        char b[32]; std::snprintf(b, sizeof b, "%.2fx", t);
        return b;
    }
    // PLAY header: VARI as before ("+386.3c x1.250"); STRETCH "+386.3c  T 0.50x"
    std::string headerText(int v) const
    {
        char b[64];
        if (getInt(sStretch(v)) == 1)
        {
            std::snprintf(b, sizeof b, "%+.1fc  T %s", gd(sPitch(v)), timeText(gd(sTime(v))).c_str());
            return b;
        }
        return speedText(gd(vp(v, fSpeed)));
    }

    void saveExtraState(std::vector<uint8_t>& out) override
    {
        // version 7: version 6 + per voice the original file of RELOAD (u16 length + path) after the playing-voices byte
        // version 6: as version 5; a gesture's VARI Speed values use the Speed range with the stop zone (older: -2400..+2400 c)
        // version 5: version 4 + one byte at the end: bit v = voice v was playing (restored on load)
        // version 4: the sample path of each voice ("content:<file>" = the plugin's own Content/Samples), then the
        // gestures (playing ones; per voice: u16 count, u8 flags (1 = speed, 2 = time), then count x (u16 pan,
        // u16 level [, u16 speed] [, u16 time])). Version 3 = the same with flags 0 / 1 only.
        loadedAt_.store(nowMs());   // a save: the display stays still for a moment (the host may restore this state next)
        std::vector<Bit> bs;   // version 10: the bits, the playing one as it is now (taken before the other locks)
        int bcur;
        { std::lock_guard<std::mutex> lb(bitM_); bs = bits_; bcur = bitCur_; }
        bs[(size_t)bcur] = captureBit();
        out.push_back(10);
        {
            std::lock_guard<std::mutex> l(browseM_);
            for (int v = 0; v < kVoices; ++v)
            {
                const std::string& n = vpath_[v];
                const size_t len = std::min<size_t>(65535, n.size());
                out.push_back((uint8_t)(len & 0xFF)); out.push_back((uint8_t)(len >> 8));
                out.insert(out.end(), n.begin(), n.begin() + (long)len);
            }
        }
        std::lock_guard<std::mutex> l(gestM_);
        for (int v = 0; v < kVoices; ++v)
        {
            const Gesture& g = gest_[v];
            const size_t c = g.state == 2 ? std::min(g.x.size(), (size_t)kGestMax) : 0;
            const bool hs = g.hasSpeed && g.sp.size() == g.x.size();
            const bool ht = g.hasTime && g.tm.size() == g.x.size();
            out.push_back((uint8_t)(c & 0xFF)); out.push_back((uint8_t)(c >> 8));
            out.push_back((uint8_t)((hs ? 1 : 0) | (ht ? 2 : 0)));
            auto u16 = [&](float f) { const uint16_t a = (uint16_t)std::lround(std::max(0.0f, std::min(1.0f, f)) * 65535.0f); out.push_back((uint8_t)(a & 0xFF)); out.push_back((uint8_t)(a >> 8)); };
            for (size_t i = 0; i < c; ++i) { u16(g.x[i]); u16(g.y[i]); if (hs) u16(g.sp[i]); if (ht) u16(g.tm[i]); }
        }
        uint8_t on = 0;
        for (int v = 0; v < kVoices; ++v) if (playing_[v].load()) on |= (uint8_t)(1u << v);
        out.push_back(on);
        {
            std::lock_guard<std::mutex> lo(browseM_);
            for (int v = 0; v < kVoices; ++v)
            {
                const std::string& o = origPath_[v];
                const size_t len = std::min<size_t>(65535, o.size());
                out.push_back((uint8_t)(len & 0xFF)); out.push_back((uint8_t)(len >> 8));
                out.insert(out.end(), o.begin(), o.begin() + (long)len);
            }
        }
        // version 8: the tuning in use: u16 name length + name, u32 text length + Scala text
        std::lock_guard<std::mutex> lt(tnM_);
        const size_t nl = std::min<size_t>(65535, tnName_.size()), tl = tnText_.size();
        out.push_back((uint8_t)(nl & 0xFF)); out.push_back((uint8_t)(nl >> 8));
        out.insert(out.end(), tnName_.begin(), tnName_.begin() + (long)nl);
        for (int b = 0; b < 4; ++b) out.push_back((uint8_t)(tl >> (8 * b)));
        out.insert(out.end(), tnText_.begin(), tnText_.end());
        // version 9 (user 2026-12-13): the MSEG 1-2 marks of each voice: u8 count, then 16 x (f32 x, f32 y, u8 shape)
        std::lock_guard<std::mutex> lm(msM_);
        for (int v = 0; v < kVoices; ++v)
            for (int k = 0; k < 2; ++k)
            {
                const mseg::Marks& m = msStore_[v][k];
                out.push_back((uint8_t)m.n);
                for (int q = 0; q < mseg::kMax; ++q)
                {
                    for (float f : {m.m[q].x, m.m[q].y}) { uint32_t u; std::memcpy(&u, &f, 4); for (int b = 0; b < 4; ++b) out.push_back((uint8_t)(u >> (8 * b))); }
                    out.push_back((uint8_t)m.m[q].shape);
                }
            }
        // version 10 (user 2026-12-14): the bits: u8 count, u8 playing bit, u32 values per bit; then for each bit its
        // values (f32), its MSEG marks (as version 9), u8 playing voices, and per voice its gesture: u8 play, u8 flags
        // (1 speed, 2 time), u32 count, then count x (f32 pan, f32 level [, f32 speed] [, f32 time])
        auto put32 = [&](uint32_t u) { for (int b = 0; b < 4; ++b) out.push_back((uint8_t)(u >> (8 * b))); };
        auto putF = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); put32(u); };
        out.push_back((uint8_t)kBits);
        out.push_back((uint8_t)bcur);
        put32((uint32_t)bitIdx().size());
        for (const Bit& b : bs)
        {
            for (size_t k = 0; k < bitIdx().size(); ++k) putF(k < b.v.size() ? b.v[k] : 0.0f);
            for (int v = 0; v < kVoices; ++v)
                for (int k = 0; k < 2; ++k)
                {
                    const mseg::Marks& m = b.ms[v][k];
                    out.push_back((uint8_t)m.n);
                    for (int q = 0; q < mseg::kMax; ++q) { putF(m.m[q].x); putF(m.m[q].y); out.push_back((uint8_t)m.m[q].shape); }
                }
            out.push_back(b.on);
            for (int v = 0; v < kVoices; ++v)
            {
                const GestBit& g = b.g[v];
                const size_t c = std::min(g.x.size(), (size_t)kGestMax);
                const bool hs = g.hs && g.sp.size() == g.x.size(), ht = g.ht && g.tm.size() == g.x.size();
                out.push_back(g.play ? 1 : 0);
                out.push_back((uint8_t)((hs ? 1 : 0) | (ht ? 2 : 0)));
                put32((uint32_t)c);
                for (size_t i = 0; i < c; ++i) { putF(g.x[i]); putF(g.y[i]); if (hs) putF(g.sp[i]); if (ht) putF(g.tm[i]); }
            }
        }
    }

    void loadExtraState(const uint8_t* d, size_t n) override
    {
        if (n < 1 || d[0] < 1 || d[0] > 10) return;
        restoredAt_.store(nowMs()); loadedAt_.store(nowMs());   // hold the worker from the start of the load (not after the parse)
        setNormalised(kRecClr, 0.0f); setNormalised(cm(cRec), 0.0f); setNormalised(kReload, 0.0f);
        setNormalised(kQClr0, 0.0f); setNormalised(kQClr0 + 1, 0.0f);   // taps, not settings (REC never starts from a project)
        size_t p = 1;
        std::string staged[kVoices];
        for (int v = 0; v < kVoices; ++v)
        {
            size_t len;
            if (d[0] == 1) { if (p >= n) return; len = d[p++]; }
            else { if (p + 2 > n) return; len = d[p] | (d[p + 1] << 8); p += 2; }
            if (p + len > n) return;
            staged[v].assign((const char*)d + p, len);
            if (d[0] == 1 && !staged[v].empty()) staged[v] = "content:" + staged[v] + ".wav";   // 0.1.0 projects: names
            p += len;
        }
        if (d[0] >= 3)
        {
            std::lock_guard<std::mutex> l(gestM_);
            for (int v = 0; v < kVoices; ++v)
            {
                if (p + 3 > n) break;
                const size_t c = d[p] | (d[p + 1] << 8); p += 2;
                const uint8_t fl = d[p++];
                const bool hs = (fl & 1) != 0, ht = d[0] >= 4 && (fl & 2) != 0;   // (versions 4 and 5)
                const size_t per = 4 + (hs ? 2 : 0) + (ht ? 2 : 0);
                if (p + c * per > n) break;
                Gesture& g = gest_[v];
                g.x.resize(c); g.y.resize(c); g.sp.assign(hs ? c : 0, 0.0f); g.tm.assign(ht ? c : 0, 0.0f);
                auto rd = [&](size_t q) { return (d[q] | (d[q + 1] << 8)) / 65535.0f; };
                for (size_t i = 0; i < c; ++i, p += per)
                {
                    g.x[i] = rd(p); g.y[i] = rd(p + 2);
                    if (hs) g.sp[i] = rd(p + 4);
                    if (ht) g.tm[i] = rd(p + (hs ? 6 : 4));
                }
                if (hs && d[0] < 6 && getInt(sStretch(v)) == 0)   // VARI Speed saved on the old range (-2400..+2400 c): the same cents
                    for (float& x : g.sp) x = param(vp(v, fSpeed)).toNormalised(-2400.0f + 4800.0f * x);
                g.hasSpeed = hs;
                g.hasTime = ht;
                g.state = c >= 2 ? 2 : 0;
                g.t0 = nowMs();
            }
        }
        // version 5: the voices that were playing; the audio thread switches them on (Latch voices only)
        restoreGates_.store(d[0] >= 5 && p < n ? (0x100 | d[p]) : 0);
        {   // version 7: the originals of RELOAD
            std::string orig[kVoices];
            size_t q = p + 1;
            for (int v = 0; d[0] >= 7 && v < kVoices && q + 2 <= n; ++v)
            {
                const size_t len = d[q] | (d[q + 1] << 8); q += 2;
                if (q + len > n) break;
                orig[v].assign((const char*)d + q, len); q += len;
            }
            if (d[0] >= 8 && q + 2 <= n)   // version 8: the tuning (name, text); the worker applies it
            {
                const size_t nl = d[q] | (d[q + 1] << 8); q += 2;
                if (q + nl + 4 <= n)
                {
                    std::string name((const char*)d + q, nl); q += nl;
                    size_t tl = 0;
                    for (int b = 0; b < 4; ++b) tl |= (size_t)d[q + b] << (8 * b);
                    q += 4;
                    if (q + tl <= n)
                    {
                        { std::lock_guard<std::mutex> lt(tnStageM_); tnStagedName_ = name; tnStagedText_.assign((const char*)d + q, tl); }
                        tnStaged_.store(true);
                        q += tl;
                        // version 9: the MSEG marks (older projects: one flat mark each)
                        mseg::Marks ms[kVoices][2];
                        for (auto& a : ms) for (auto& b : a) b = mseg::flat(false);
                        const size_t per = 1 + mseg::kMax * 9;
                        if (d[0] >= 9 && q + kVoices * 2 * per <= n)
                            for (int v = 0; v < kVoices; ++v)
                                for (int k = 0; k < 2; ++k, q += per)
                                {
                                    mseg::Marks& m = ms[v][k];
                                    m.n = d[q];
                                    for (int i = 0; i < mseg::kMax; ++i)
                                    {
                                        const size_t o = q + 1 + (size_t)i * 9;
                                        float f[2];
                                        for (int c = 0; c < 2; ++c) { uint32_t u = 0; for (int b = 0; b < 4; ++b) u |= (uint32_t)d[o + 4 * c + b] << (8 * b); std::memcpy(&f[c], &u, 4); }
                                        m.m[i].x = f[0]; m.m[i].y = f[1]; m.m[i].shape = d[o + 8];
                                    }
                                    mseg::tidy(m);
                                }
                        {
                            std::lock_guard<std::mutex> lm(msM_);
                            for (int v = 0; v < kVoices; ++v) for (int k = 0; k < 2; ++k) msStore_[v][k] = ms[v][k];
                        }
                        msPublish();
                        msRedraw_.store(true);
                        loadBits(d, n, q, d[0] >= 10);   // version 10: the bits (older: 32 default bits)
                    }
                }
            }
            std::lock_guard<std::mutex> l(browseM_);
            for (int v = 0; v < kVoices; ++v) origPath_[v] = orig[v];
        }
        {
            std::lock_guard<std::mutex> l(stageM_);
            for (int v = 0; v < kVoices; ++v) stagedPaths_[v] = staged[v];
        }
        stagedPending_.store(true);   // the worker loads the files
        restoredAt_.store(nowMs());
        loadedAt_.store(nowMs());     // the worker holds still for a moment, then takes the mirrors from the voices
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "driftLoop";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC('B', 'x', 'D', 'l');
        info.version = 700;   // 0.7.0
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        info.tailSamples = 0;
        return info;
    }

    void addVoiceParams(const char* idp, const char* np, int v)
    {
        const std::string i = idp, n = np;
        const float defLevel = 0.0f;   // new voices at the bottom of the field (silent)
        const float defPans[kVoices] = {-21.0f, -7.0f, 7.0f, 21.0f};   // side by side in the middle
        const int defSample = 0;   // the Sample parameter only refreshes the name text (the path is in the state)
        addParam(mpc::floatParam((i + "start").c_str(), (n + "Start").c_str(), 0, 1, 0, "", 4));
        addParam(mpc::floatParam((i + "len").c_str(), (n + "Length").c_str(), 0, 1, 1, "", 4));
        addParam(mpc::floatParam((i + "speed").c_str(), (n + "Speed").c_str(), kSpeedStop, 2400, 0, "c", 1));   // below -2400: the stop zone
        // Level = field height 0..1, gain = level^2 (fader law; middle = -12 dB). Was -60..0 dB
        // (id "level"); new id so old values are not read as heights.
        addParam(mpc::floatParam((i + "gain").c_str(), (n + "Level").c_str(), 0, 1, defLevel, "", 3));
        addParam(mpc::floatParam((i + "pan").c_str(), (n + "Pan").c_str(), -100, 100, v < 0 ? 0.0f : defPans[v], "", 0));
        addParam(mpc::floatParam((i + "rand").c_str(), (n + "Rand Pos").c_str(), 0, 100, 0, "%", 0));
        addParam(mpc::choiceParam((i + "snap").c_str(), (n + "Snap").c_str(), {"Off", "On"}, 0));
        addParam(mpc::choiceParam((i + "dir").c_str(), (n + "Direction").c_str(), {"Fwd", "Rev", "Ping"}, 0));
        addParam(mpc::intParam((i + "sample").c_str(), (n + "Sample").c_str(), 0, 127, defSample));
        addParam(mpc::choiceParam((i + "mode").c_str(), (n + "Pad").c_str(), {"Latch", "Hold"}, 0));
        addParam(mpc::choiceParam((i + "entry").c_str(), (n + "Re-entry").c_str(), {"Ghost", "Restart"}, 0));
        if (v < 0)   // mirrors: not automatable (automation lives on the V1-V4 parameters)
            for (int k = numParams() - kVF; k < numParams(); ++k) params_[(size_t)k].automatable = false;
    }
    void addDisp(mpc::Param p) { p.automatable = false; addParam(p); }
    // 0.6.0: only the sound and playback controls are automation targets on the MPC (the host asks each parameter
    // once at load). Setup, pad notes, sample choice, MOD routing and the drawn MOD ENV points stay saved and
    // reachable on the pages, but are not automatable. The key is the parameter name without its voice prefix
    // ("V2 ") and with digits as '#' ("L# Amt #"). Indices and ids do not change.
    void limitAutomation()
    {
        static const char* keep[] = {
            "Master", "Crossfade",
            "Start", "Length", "Speed", "Pitch", "Time", "Level", "Pan", "Rand Pos", "Direction", "Snap", "Stretch",
            "Pad Att", "Pad Rel", "E# Rate", "E# Sync", "E# Time", "P# Rate", "P# Sync", "P# Time",
            "Filter On", "Morph", "Cutoff", "Resonance", "Filt Drive",
            "Drive On", "Drive", "Drive Type", "Drive Tone", "Dirt Mix",
            "Crush On", "Crush", "SRR On", "SRR", "SRR Jitter",
            "AM On", "AM Depth", "AM Rate", "AM Shape",
            "Delay On", "Dly Time", "Dly Feedback", "Dly Tone", "Dly Mix", "Wow", "Flutter", "Saturation", "Dly Width",
            "Reso On", "Reso Model", "Reso Pitch", "Structure", "Brightness", "Damping", "Position", "Reso Width",
            "Reso Mix", "Reso Bal",
            "Beads On", "Grain Time", "Time Rnd", "Grain Size", "Size Rnd", "Grain Shape", "Shape Rnd", "Grain Pitch",
            "Pitch Rnd", "Density", "Feedback", "Beads Mix", "Reverb", "Freeze",
            "Rec Feedback", "Mon Level",
            "L# Rate", "L# Div", "L# Shape", "L# Sync", "L# PW", "L# Amt #",
            "L# Rough", "L# Pull", "L# Lorenz", "L# Roessler", "L# Logistic", "L# Change", "L# Henon",
            "L# Exp Curve", "L# Shark", "L# Decay", "L# Steps",
            "ME# Time", "ME# Div", "ME# Sync", "ME# Amt #",
            "MS# Time", "MS# Div", "MS# Sync", "MS# Amt #",
            "Bit",   // user 2026-12-14: BIT can be automated (as driftMod)
        };
        for (mpc::Param& p : params_)
        {
            if (!p.automatable) continue;
            std::string n = p.name;
            if (n.size() > 3 && n[0] == 'V' && n[1] >= '1' && n[1] <= '4' && n[2] == ' ') n.erase(0, 3);
            std::string k;
            for (size_t c = 0; c < n.size(); ++c)
            {
                if (n[c] >= '0' && n[c] <= '9') { k += '#'; while (c + 1 < n.size() && n[c + 1] >= '0' && n[c + 1] <= '9') ++c; }
                else k += n[c];
            }
            bool ok = false;
            for (const char* s : keep) if (k == s) { ok = true; break; }
            p.automatable = ok;
        }
    }
    // REC parameters of voice v (v < 0: the mirrors, plain names). MODE LOOP / ROLLING, SYNC (bar), FEEDBACK (how much of
    // the old audio stays where the write head passes), INPUT (In 1 = left of the driftLoop In track, In 2 = right),
    // BUF LEN (the voice's buffer size), FADE (the dip where a play head crosses the write head lasts 2 x FADE)
    void addRecParams(int v)
    {
        const std::string i = v < 0 ? "rc" : "v" + std::to_string(v + 1) + "rc", n = v < 0 ? "" : "V" + std::to_string(v + 1) + " ";
        auto add = [&](mpc::Param p) { if (v < 0) addDisp(p); else addParam(p); };
        if (v < 0) addDisp(mpc::choiceParam((i + "rec").c_str(), "Rec", {"Off", "On"}, 0));
        else addDisp(mpc::choiceParam((i + "rec").c_str(), (n + "Rec").c_str(), {"Off", "On"}, 0));   // unused (block layout)
        add(mpc::choiceParam((i + "mode").c_str(), (n + "Rec Mode").c_str(), {"LOOP", "ROLLING"}, 0));
        add(mpc::choiceParam((i + "sync").c_str(), (n + "Rec Sync").c_str(), {"Off", "On"}, 0));
        add(mpc::floatParam((i + "fb").c_str(), (n + "Rec Feedback").c_str(), 0, 100, 75, "%", 0));
        add(mpc::choiceParam((i + "in").c_str(), (n + "Rec Input").c_str(), {"IN 1", "IN 2", "STEREO"}, 0));
        add(mpc::floatParam((i + "buf").c_str(), (n + "Buf Len").c_str(), 1, 60, 30, "s", 1));
        add(mpc::logParam((i + "fade").c_str(), (n + "Rec Fade").c_str(), 1, 50, 5, "ms", 1));
    }
    // resonator: names, ranges and defaults: Rings' defaults; Off
    void addResoParams(const char* idp, const char* np, int v)
    {
        const std::string i = idp, n = np;
        auto add = [&](mpc::Param q) { if (v < 0) q.automatable = false; addParam(q); };
        auto pct = [&](const char* id, const char* nm, float def) { add(mpc::floatParam((i + id).c_str(), (n + nm).c_str(), 0, 100, def, "%", 0)); };
        add(mpc::choiceParam((i + "on").c_str(), (n + "Reso On").c_str(), {"Off", "On"}, 0));
        add(mpc::choiceParam((i + "model").c_str(), (n + "Reso Model").c_str(), {"MODAL", "SYMP", "STRING"}, 0));
        add(mpc::floatParam((i + "pitch").c_str(), (n + "Reso Pitch").c_str(), 12, 108, 48, "", 2));   // C0-C8, C3
        pct("struct", "Structure", 25);
        pct("bright", "Brightness", 50);
        pct("damp", "Damping", 30);
        pct("pos", "Position", 99.9f);   // Rings: 0.999 for Modal (its default model)
        pct("width", "Reso Width", 100);
        pct("mix", "Reso Mix", 100);
        add(mpc::choiceParam((i + "out").c_str(), (n + "Reso Out").c_str(), {"Stereo", "Mono"}, 0));
        add(mpc::floatParam((i + "bal").c_str(), (n + "Reso Bal").c_str(), 0, 100, 50, "", 0));   // 0 odd .. 50 equal .. 100 even
    }
    // Beads: defaults = Off, Clean tape, Stereo, Seed Locked, Grain Time 0 % (grains at once), Size / Shape 50 %, Density 75 %, Beads Mix 50 %
    void addBeadsParams(const char* idp, const char* np, int v)
    {
        const std::string i = idp, n = np;
        auto add = [&](mpc::Param q) { if (v < 0) q.automatable = false; addParam(q); };
        auto pct = [&](const char* id, const char* nm, float def) { add(mpc::floatParam((i + id).c_str(), (n + nm).c_str(), 0, 100, def, "%", 0)); };
        auto rnd = [&](const char* id, const char* nm) { add(mpc::floatParam((i + id).c_str(), (n + nm).c_str(), -100, 100, 0, "%", 0)); };
        add(mpc::choiceParam((i + "on").c_str(), (n + "Beads On").c_str(), {"Off", "On"}, 0));
        pct("time", "Grain Time", 0); rnd("timernd", "Time Rnd");
        pct("size", "Grain Size", 50); rnd("sizernd", "Size Rnd");
        pct("shape", "Grain Shape", 50); rnd("shapernd", "Shape Rnd");
        add(mpc::floatParam((i + "pitch").c_str(), (n + "Grain Pitch").c_str(), -24, 24, 0, "st", 1)); rnd("pitchrnd", "Pitch Rnd");
        pct("density", "Density", 75);
        pct("feedback", "Feedback", 0);
        pct("mix", "Beads Mix", 50);
        pct("reverb", "Reverb", 0);
        add(mpc::choiceParam((i + "media").c_str(), (n + "Media").c_str(), {"Digital", "Vintage", "Clean tape", "Dirty tape"}, 2));
        add(mpc::choiceParam((i + "out").c_str(), (n + "Beads Out").c_str(), {"Stereo", "Mono"}, 0));
        add(mpc::boolParam((i + "freeze").c_str(), (n + "Freeze").c_str(), false));   // a toggle on FX 4
        add(mpc::choiceParam((i + "seed").c_str(), (n + "Seed").c_str(), {"Off", "On", "Locked"}, 2));
    }
    // MOD: LFO 1-2 and ENV 1-2 of voice v (v < 0: the mirrors of the focused voice). All Off; LFO 1 Hz Sine;
    // ENV ONCE 2 s, Pad Trig On, a flat line at 100 % (Unipolar; Bipolar CLEAR: the centre line)
    void addModParams(int v)
    {
        const std::string i = v < 0 ? "m" : "v" + std::to_string(v + 1) + "m", n = v < 0 ? "" : "V" + std::to_string(v + 1) + " ";
        auto add = [&](mpc::Param q) { if (v < 0) q.automatable = false; addParam(q); };
        auto onoff = [&](const std::string& id, const std::string& nm, int def) { add(mpc::choiceParam(id.c_str(), nm.c_str(), {"Off", "On"}, def)); };
        std::vector<std::string> divs;
        for (int d = 0; d < dmod::kDivs; ++d) divs.push_back(dmod::divName(d));
        auto slots = [&](const std::string& p, const std::string& P) {
            for (int j = 0; j < 4; ++j) add(mpc::intParam((p + "dest" + std::to_string(j + 1)).c_str(), (P + "Dest " + std::to_string(j + 1)).c_str(), 0, dmod::kDests - 1, 0));
            for (int j = 0; j < 4; ++j) add(mpc::floatParam((p + "amt" + std::to_string(j + 1)).c_str(), (P + "Amt " + std::to_string(j + 1)).c_str(), -100, 100, 0, "%", 0));
        };
        for (int k = 0; k < 2; ++k)
        {
            const std::string p = i + "l" + std::to_string(k + 1), P = n + "L" + std::to_string(k + 1) + " ";
            onoff(p + "on", P + "On", 0);
            add(mpc::logParam((p + "rate").c_str(), (P + "Rate").c_str(), 0.01f, 50.0f, 1.0f, "Hz", 2));
            add(mpc::choiceParam((p + "div").c_str(), (P + "Div").c_str(), divs, dmod::kDivDefault));
            { std::vector<std::string> shp; for (int sh = 0; sh < mshape::kShapes; ++sh) shp.push_back(mshape::shapeName(sh));   // 0.5.0: 19 (append only)
              add(mpc::choiceParam((p + "shape").c_str(), (P + "Shape").c_str(), shp, 0)); }
            add(mpc::floatParam((p + "pw").c_str(), (P + "PW").c_str(), 5, 95, 50, "%", 0));
            add(mpc::floatParam((p + "phase").c_str(), (P + "Phase").c_str(), 0, 360, 0, "", 0));
            onoff(p + "sync", P + "Sync", 0);
            onoff(p + "reset", P + "Reset", 0);
            slots(p, P);
        }
        for (int k = 0; k < 2; ++k)
        {
            const std::string p = i + "e" + std::to_string(k + 1), P = n + "ME" + std::to_string(k + 1) + " ";
            onoff(p + "on", P + "On", 0);
            add(mpc::logParam((p + "time").c_str(), (P + "Time").c_str(), 0.01f, 30.0f, 2.0f, "s", 2));
            add(mpc::choiceParam((p + "div").c_str(), (P + "Div").c_str(), divs, dmod::kDivDefault));
            add(mpc::choiceParam((p + "mode").c_str(), (P + "Mode").c_str(), {"ONCE", "LOOP"}, 0));
            onoff(p + "sync", P + "Sync", 0);
            onoff(p + "pad", P + "Pad Trig", 1);
            slots(p, P);
            add(mpc::intParam((p + "count").c_str(), (P + "Points").c_str(), 2, kEnvPts, 2));
            for (int q = 0; q < kEnvPts; ++q) add(mpc::floatParam((p + "x" + std::to_string(q)).c_str(), (P + "X" + std::to_string(q)).c_str(), 0, 1, q == 0 ? 0.0f : 1.0f, "", 4));
            for (int q = 0; q < kEnvPts; ++q) add(mpc::floatParam((p + "y" + std::to_string(q)).c_str(), (P + "Y" + std::to_string(q)).c_str(), 0, 1, 1.0f, "", 4));
        }
    }
    // MSEG 1-2 of voice v (v < 0: the mirrors of the focused voice; user 2026-12-13): as the MOD ENVs (ONCE 2 s, Pad Trig
    // On, Unipolar), the marks are in the extra state
    void addMsParams(int v)
    {
        const std::string i = v < 0 ? "ms" : "v" + std::to_string(v + 1) + "ms", n = v < 0 ? "" : "V" + std::to_string(v + 1) + " ";
        auto add = [&](mpc::Param q) { if (v < 0) q.automatable = false; addParam(q); };
        auto onoff = [&](const std::string& id, const std::string& nm, int def) { add(mpc::choiceParam(id.c_str(), nm.c_str(), {"Off", "On"}, def)); };
        std::vector<std::string> divs;
        for (int d = 0; d < dmod::kDivs; ++d) divs.push_back(dmod::divName(d));
        for (int k = 0; k < 2; ++k)
        {
            const std::string p = i + std::to_string(k + 1), P = n + "MS" + std::to_string(k + 1) + " ";
            onoff(p + "on", P + "On", 0);
            add(mpc::logParam((p + "time").c_str(), (P + "Time").c_str(), 0.01f, 30.0f, 2.0f, "s", 2));
            add(mpc::choiceParam((p + "div").c_str(), (P + "Div").c_str(), divs, dmod::kDivDefault));
            add(mpc::choiceParam((p + "mode").c_str(), (P + "Mode").c_str(), {"ONCE", "LOOP"}, 0));
            onoff(p + "sync", P + "Sync", 0);
            onoff(p + "pad", P + "Pad Trig", 1);
            for (int j = 0; j < 4; ++j) add(mpc::intParam((p + "dest" + std::to_string(j + 1)).c_str(), (P + "Dest " + std::to_string(j + 1)).c_str(), 0, dmod::kDests - 1, 0));
            for (int j = 0; j < 4; ++j) add(mpc::floatParam((p + "amt" + std::to_string(j + 1)).c_str(), (P + "Amt " + std::to_string(j + 1)).c_str(), -100, 100, 0, "%", 0));
            add(mpc::choiceParam((p + "pol").c_str(), (P + "Polarity").c_str(), {"Bipolar", "Unipolar"}, 1));
        }
    }
    void addMsEditor()
    {
        for (int c = 0; c < kMsCols; ++c) addDisp(mpc::intParam(("mshi" + std::to_string(c)).c_str(), ("MH " + std::to_string(c)).c_str(), 0, (kVoices + 1) * (kMsLevels + 1) - 1, kMsLevels));   // a frame set per voice colour + the white one (skin: mseg_skin colours)
        for (int c = 0; c < kMsCols; ++c) addDisp(mpc::intParam(("mslo" + std::to_string(c)).c_str(), ("MLo " + std::to_string(c)).c_str(), 0, kMsLevels, kMsLevels));
        for (int k = 0; k < kMsMax; ++k) addDisp(mpc::floatParam(("msx" + std::to_string(k)).c_str(), ("MsX " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        for (int k = 0; k < kMsMax; ++k) addDisp(mpc::floatParam(("msy" + std::to_string(k)).c_str(), ("MsY " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        for (int k = 0; k < kMsMax; ++k) addDisp(mpc::intParam(("mss" + std::to_string(k)).c_str(), ("MsS " + std::to_string(k)).c_str(), 0, mseg::kShapes - 1, 1));
        addDisp(mpc::intParam("mscount", "Ms Count", 0, kMsMax, 1));
        addDisp(mpc::intParam("mssel", "Ms Sel", 0, kMsMax, 0));
        addDisp(mpc::floatParam("msselx", "Ms Sel X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mssely", "Ms Sel Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mstx", "Ms Touch X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("msty", "Ms Touch Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mshead", "Ms Head", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("msvalue", "Value", -100, 100, 0, "%", 1));
        addDisp(mpc::choiceParam("msshape", "Ms Shape", {"JUMP", "LIN", "EXP", "LOG"}, 1));
        addDisp(mpc::floatParam("mspos", "Ms Position", 0, 1, 0, "", 4));
        addDisp(mpc::intParam("msmark", "Mark", 1, kMsMax, 1));
        addDisp(mpc::choiceParam("msdel", "Ms Delete", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("msclr", "Ms Clear", {"Off", "On"}, 0));
        addDisp(mpc::intParam("mscounttext", "Ms Count Text", 0, 100000, 0));
        addDisp(mpc::choiceParam("mssnap", "Snap MS", {"OFF", "1/4", "1/8", "1/16", "1/32"}, mseg::kSnapDefault));
        addDisp(mpc::choiceParam("msedit", "Ms Edit", {"Off", "On"}, 0));
        // the row-3 Q-Links of the MSEG pages: EDIT off = TIME, MODE, SYNC, PAD TRIG; EDIT on = VALUE, SHAPE, POSITION, MARK
        static const char* qn[4] = {"Time / Value", "Mode / Shape", "Sync / Position", "Pad Trig / Mark"};
        for (int q = 0; q < 4; ++q) addDisp(mpc::floatParam(("msq" + std::to_string(q + 1)).c_str(), qn[q], 0, 1, 0, "", 4));
        for (int k = 0; k < 2; ++k) addDisp(mpc::floatParam(("msprobe" + std::to_string(k + 1)).c_str(), ("Ms Probe " + std::to_string(k + 1)).c_str(), 0, 1, 0, "", 0));
    }
    // destination d of voice v -> its parameter(s): the second one where one knob shows two values (Reso Width / Bal,
    // Rate / Div, Time / Div)
    void buildDests()
    {
        for (int16_t& x : destOf_) x = -1;
        for (int v = 0; v < kVoices; ++v)
            for (int d = 0; d < dmod::kDests; ++d)
            {
                int a = -1, b = -1;
                static const int pb[8] = {fStart, fLen, fSpeed, -1, -1, fRand, fLevel, fPan};
                static const int rs[7] = {rPitch, rStruct, rBright, rDamp, rPos, rWidth, rMix};
                static const int fx[13] = {xMorph, xCutoff, xReso, xFDrive, xDrive, xDTone, xDirtMix, xCrush, xDither, xSrr, xJitter, xAmDepth, xAmRate};
                static const int bd[12] = {bTime, bTimeRnd, bSize, bSizeRnd, bShape, bShapeRnd, bPitch, bPitchRnd, bDensity, bFeedback, bMix, bReverb};
                static const int dl[8] = {xDTime, xDFb, xDlyTone, xDMix, xWow, xFlutter, xSat, xDWidth};
                if (d >= 1 && d <= 8) a = d == 4 ? sPitch(v) : d == 5 ? sTime(v) : vp(v, pb[d - 1]);
                else if (d <= 15) { a = rv(v, rs[d - 9]); if (d == 14) b = rv(v, rBal); }
                else if (d <= 28) a = xv(v, fx[d - 16]);
                else if (d <= 40) a = bv(v, bd[d - 29]);
                else if (d <= 48) a = xv(v, dl[d - 41]);
                else if (d <= 50) { a = lv(v, d - 49, lRate); b = lv(v, d - 49, lDiv); }
                else if (d <= 52)   // 'L1 Shape Prm': the shape's own control (PW and the 11 SHAPE PARAMs; only the shape's one is read)
                {
                    a = lv(v, d - 51, lPW);
                    for (int sl = 0; sl < dmod::kSPs; ++sl) destOf_[spv(v, d - 51, sl)] = (int16_t)(v * dmod::kDests + d);
                }
                else if (d <= 54) { a = qv(v, d - 53, qTime); b = qv(v, d - 53, qDiv); }
                else if (d < dmod::kDestAmtEnd) { const int s2 = (d - dmod::kDestAmt0) / 4, j = (d - dmod::kDestAmt0) % 4; a = srcAmt(v, s2, j); }
                else { a = msv(v, d - dmod::kDestMsTime0, wTime); b = msv(v, d - dmod::kDestMsTime0, wDiv); }   // MS1 / MS2 Time
                if (a >= 0) destOf_[a] = (int16_t)(v * dmod::kDests + d);
                if (b >= 0) destOf_[b] = (int16_t)(v * dmod::kDests + d);
            }
    }
    // Grain Pitch with the voice's Snap: the nearest degree of the tuning (semitones)
    static float beadsPitch(float st, bool snapOn, const SnapTable* snap) { return snapOn ? snapCents(st * 100.0f, snap) * 0.01f : st; }
    // effects: defaults = no effect, all Off
    void addFxParams(const char* idp, const char* np, int v)
    {
        const std::string i = idp, n = np;
        auto add = [&](mpc::Param q) { if (v < 0) q.automatable = false; addParam(q); };
        auto onoff = [&](const char* id, const char* nm) { add(mpc::choiceParam((i + id).c_str(), (n + nm).c_str(), {"Off", "On"}, 0)); };
        auto pct = [&](const char* id, const char* nm, float def) { add(mpc::floatParam((i + id).c_str(), (n + nm).c_str(), 0, 100, def, "%", 0)); };
        onoff("filton", "Filter On");
        add(mpc::floatParam((i + "morph").c_str(), (n + "Morph").c_str(), 0, 1, 0, "", 3));
        add(mpc::logParam((i + "cutoff").c_str(), (n + "Cutoff").c_str(), 20, 20000, 20000, "Hz", 0));
        pct("reso", "Resonance", 0);
        pct("fdrive", "Filt Drive", 0);
        onoff("driveon", "Drive On");
        pct("drive", "Drive", 0);
        add(mpc::choiceParam((i + "dtype").c_str(), (n + "Drive Type").c_str(), {"Soft", "Hard", "Fold"}, 0));
        add(mpc::floatParam((i + "dtone").c_str(), (n + "Drive Tone").c_str(), -100, 100, 0, "", 0));
        pct("dirtmix", "Dirt Mix", 100);
        onoff("crushon", "Crush On");
        pct("crush", "Crush", 0);
        pct("dither", "Dither", 0);
        onoff("srron", "SRR On");
        add(mpc::logParam((i + "srr").c_str(), (n + "SRR").c_str(), 50, 44100, 44100, "Hz", 0));
        pct("jitter", "SRR Jitter", 0);
        onoff("amon", "AM On");
        pct("amdepth", "AM Depth", 0);
        add(mpc::logParam((i + "amrate").c_str(), (n + "AM Rate").c_str(), 0.1f, 12000, 12, "Hz", 2));   // default 12 Hz
        add(mpc::choiceParam((i + "amshape").c_str(), (n + "AM Shape").c_str(), {"Sine", "Square", "Random"}, 0));
        add(mpc::choiceParam((i + "amtrack").c_str(), (n + "AM Track").c_str(), {"Off", "On"}, 0));
        onoff("dlyon", "Delay On");
        add(mpc::logParam((i + "dtime").c_str(), (n + "Dly Time").c_str(), 10, 2000, 350, "ms", 0));
        add(mpc::floatParam((i + "dfb").c_str(), (n + "Dly Feedback").c_str(), 0, 110, 40, "%", 0));
        add(mpc::floatParam((i + "dlytone").c_str(), (n + "Dly Tone").c_str(), -100, 100, 0, "", 0));
        pct("dmix", "Dly Mix", 0);
        pct("wow", "Wow", 15);
        pct("flutter", "Flutter", 10);
        pct("sat", "Saturation", 30);
        add(mpc::choiceParam((i + "ping").c_str(), (n + "Ping-pong").c_str(), {"Off", "On"}, 0));
        pct("dwidth", "Dly Width", 100);
    }

    static void buildPeaks(Sample& s)
    {
        const int nb = (s.len() + Sample::kPeakBlock - 1) / Sample::kPeakBlock;
        s.peak.assign((size_t)nb, 0.0f);
        for (int i = 0; i < s.len(); ++i)
        {
            float a = std::fabs(s.l[(size_t)i]);
            if (s.stereo()) a = std::max(a, std::fabs(s.r[(size_t)i]));
            float& p = s.peak[(size_t)(i / Sample::kPeakBlock)];
            if (a > p) p = a;
        }
    }

    int focus() const { return std::max(0, std::min(kVoices - 1, getInt(kFocus))); }
    // the voice's sample (audio thread: read once per block; the worker frees a sample only after the audio thread
    // has started 2 more blocks, see retire())
    const Sample* sampleOf(int v) const { return (v < 0 || v >= kVoices) ? nullptr : vsmp_[v].load(std::memory_order_acquire); }

    // loop bounds of voice v in frames (Start keeps the length: start is limited to 1 - length)
    // mode 1: with MOD (audio thread), 0: the knob values, 2: with the last block's MOD (worker display)
    void loopFrames(int v, const Sample& s, double& a, double& b, int mode = 1) const
    {
        if (rollingOf(v, s)) { rollRegion(v, s, mode == 1 ? rec_[v].wAbs : recWAbs_[v].load(std::memory_order_relaxed), a, b, mode); return; }
        auto rd = [&](int i) { return mode == 1 ? gm(i) : mode == 2 ? gd(i) : get(i); };
        const double minLen = std::min((double)s.len(), kMinLoopSec * s.rate);
        double len = std::max(minLen, (double)rd(vp(v, fLen)) * s.len());
        len = std::min(len, (double)s.len());
        double st = (double)rd(vp(v, fStart)) * s.len();
        st = std::max(0.0, std::min(st, s.len() - len));
        a = st; b = st + len;
    }

    // ---- voice engine ----
    struct Voice
    {
        bool init = false, gate = false;
        float gain = 0.0f;           // pad attack / release gain 0..1 (= ramp^3)
        float ramp = 0.0f;
        double pos = 0.0;            // read position (frames)
        int dir = 1;                 // +1 / -1 (ping-pong turns it)
        double a = 0, b = 0;         // current cycle's loop (with jitter)
        double na = 0, nb = 0;       // next cycle's loop (chosen when the crossfade starts)
        bool fading = false;
        double fx = 0;               // the crossfade length of the current edge (frames)
        float lvl = 0.0f, panL = 0.7071f, panR = 0.7071f;   // smoothed
        const Sample* smp = nullptr;
        double ratio = 1.0;          // smoothed speed ratio
        uint32_t rng = 0x12345678u;
        uint32_t cycles = 0;         // loop passes (envelope phase with rates below 1)
        double efree[2] = {0.0, 0.0};   // Free envelope phases 0..1 (amp, pan)
        float panL2 = 0.7071f, panR2 = 0.7071f, dPanL = 0.0f, dPanR = 0.0f;   // control-rate pan (pan envelope)
        bool rollMode = false;       // ROLLING: pos is in unwrapped frames (ring index = pos mod the buffer length)
        double rq = 0;               // ROLLING crossfade: the incoming head, its direction, its length and progress (frames)
        int rdir = 1, rfx = 0, rdone = 0;
        // loop-change jumps: the head fades in (power pm 0 -> 1) while the old heads fade out as tails (power tp), so
        // jumps that come faster than the Crossfade (a deep MOD sweep) stay smooth
        static constexpr int kTails = 3;
        float pm = 1.0f, jstep = 0.0f;
        double tq[kTails] = {};
        int tdir[kTails] = {1, 1, 1};
        float tp[kTails] = {};
    };
    // a Start / Length change (a knob, MOD) left the head outside the loop. A head before the loop (in its direction)
    // within one loop length plays on into it (no jump). Otherwise it goes to the loop edge it moves from; the old head
    // becomes a tail that fades out over xfOut frames (0: a plain jump, as for a silent voice)
    static void outOfLoop(Voice& vo, int xfOut)
    {
        if (vo.pos >= vo.a && vo.pos < vo.b) return;
        const double L = vo.b - vo.a;
        if ((vo.dir > 0 && vo.pos < vo.a && vo.a - vo.pos <= L) || (vo.dir < 0 && vo.pos >= vo.b && vo.pos - vo.b < L)) return;
        if (xfOut >= 1)
        {
            int k = 0;   // a free tail, or the quietest one
            for (int i = 1; i < Voice::kTails; ++i) if (vo.tp[i] < vo.tp[k]) k = i;
            vo.tq[k] = vo.pos; vo.tdir[k] = vo.dir; vo.tp[k] = vo.pm;
            vo.pm = 0.0f; vo.jstep = 1.0f / (float)xfOut;
        }
        vo.pos = vo.dir > 0 ? vo.a : vo.b - 1;
        vo.fading = false;
    }
    // the head's gain and the fading tails mixed into this frame (equal power); once per frame of the head's own clock
    static void jumpMix(Voice& vo, const Sample& s, bool stereo, double ratio, float& sl, float& sr)
    {
        if (vo.pm >= 1.0f) return;
        const float gm_ = std::sqrt(vo.pm);
        sl *= gm_; sr *= gm_;
        for (int i = 0; i < Voice::kTails; ++i)
        {
            if (vo.tp[i] <= 0.0f) continue;
            const float g = std::sqrt(vo.tp[i]);
            const float jl = s.at(s.l, vo.tq[i]);
            sl += jl * g; sr += (stereo ? s.at(s.r, vo.tq[i]) : jl) * g;
            vo.tq[i] += ratio * vo.tdir[i];
            vo.tp[i] = std::max(0.0f, vo.tp[i] - vo.jstep);
        }
        vo.pm = std::min(1.0f, vo.pm + vo.jstep);
    }
    Voice voices_[kVoices];

    float rnd(Voice& vo)   // 0..1
    {
        vo.rng ^= vo.rng << 13; vo.rng ^= vo.rng >> 17; vo.rng ^= vo.rng << 5;
        return (vo.rng & 0xFFFFFF) / 16777216.0f;
    }

    void jitter(Voice& vo, int v, const Sample& s, double a, double b, double& oa, double& ob)
    {
        const float amt = gm(vp(v, fRand)) * 0.01f;
        oa = a; ob = b;
        if (amt <= 0.0f) return;
        const double L = b - a;
        oa = a + (rnd(vo) * 2.0f - 1.0f) * amt * L;   // start and end jitter separately, 100 % = +- loop length
        ob = b + (rnd(vo) * 2.0f - 1.0f) * amt * L;
        const double minLen = std::min((double)s.len(), kMinLoopSec * s.rate);
        oa = std::max(0.0, std::min(oa, (double)s.len() - minLen));
        ob = std::max(oa + minLen, std::min(ob, (double)s.len()));
    }

    void gateOn(int v)
    {
        mod_[v].trig[0] = mod_[v].trig[1] = true;   // a voice start starts its ONCE MOD envelopes
        Voice& vo = voices_[v];
        if (getInt(vp(v, fEntry)) == 1 && vo.smp)   // Restart: from the loop start (the end when reversed)
        {
            double a, b;
            loopFrames(v, *vo.smp, a, b);
            vo.a = a; vo.b = b; vo.fading = false;
            const int d = getInt(vp(v, fDir));
            vo.dir = d == 1 ? -1 : 1;
            vo.pos = vo.dir > 0 ? a : b - 1;
            Voice& sv = str_[v].sv;   // Stretch: the virtual signal restarts there too (new pre-fill at the next block)
            sv.a = a; sv.b = b; sv.fading = false; sv.dir = vo.dir; sv.pos = vo.pos; sv.init = true;
            str_[v].active = false;
        }
    }

    struct EnvBlk { float x[kEnvPts], y[kEnvPts]; int n = 2; float rate = 1; uint32_t cycMod = 1; bool free = false; double step = 0; };
    void loadEnv(int e, int v, EnvBlk& b) const
    {
        b.n = std::max(2, std::min(kEnvPts, getInt(gCount(e, v))));
        for (int k = 0; k < b.n; ++k) { b.x[k] = get(gX(e, v, k)); b.y[k] = get(gY(e, v, k)); }
        b.rate = kEnvRates[std::max(0, std::min(6, getInt(gRate(e, v))))];
        b.cycMod = b.rate < 1.0f ? (uint32_t)std::lround(1.0f / b.rate) : 1u;
        b.free = getInt(gSync(e, v)) == 1;
        b.step = 1.0 / (std::max(0.05f, get(gTime(e, v))) * sr_);   // Free: own time per pass
    }
    static float envPhase(const EnvBlk& b, Voice& vo, int e, float frac)
    {
        if (b.free)
        {
            vo.efree[e] += b.step;
            if (vo.efree[e] >= 1.0) vo.efree[e] -= std::floor(vo.efree[e]);
            return (float)vo.efree[e];
        }
        float ph = ((float)(vo.cycles % b.cycMod) + frac) * b.rate;
        return ph - std::floor(ph);
    }
    static float envValue(const EnvBlk& b, float ph)
    {
        for (int k = 1; k < b.n; ++k)
            if (ph <= b.x[k])
            {
                const float dx = b.x[k] - b.x[k - 1];
                return dx > 1e-6f ? b.y[k - 1] + (b.y[k] - b.y[k - 1]) * (ph - b.x[k - 1]) / dx : b.y[k];
            }
        return b.y[b.n - 1];
    }

    // the position of a silent voice for n samples (the same edge rules as renderVoice, without crossfades)
    void ghostAdvance(Voice& vo, int v, const Sample& s, double a, double b, int dmode, int n, double ratio, EnvBlk* eb)
    {
        vo.fading = false;
        const double minLen = std::min((double)s.len(), kMinLoopSec * s.rate);
        for (int i = 0; i < n; ++i)
        {
            vo.pos += ratio * vo.dir;
            if (dmode == 2)
            {
                if (vo.dir > 0 && vo.pos >= vo.b)
                {
                    vo.pos = vo.b - (vo.pos - vo.b); vo.dir = -1;
                    double na, nb; jitter(vo, v, s, a, b, na, nb);
                    vo.a = std::max(0.0, std::min(na, vo.pos - minLen * 0.5));
                    if (vo.pos < vo.a) vo.pos = vo.a;
                }
                else if (vo.dir < 0 && vo.pos < vo.a)
                {
                    vo.pos = vo.a + (vo.a - vo.pos); vo.dir = 1; ++vo.cycles;
                    double na, nb; jitter(vo, v, s, a, b, na, nb);
                    vo.b = std::min((double)s.len(), std::max(nb, vo.pos + minLen * 0.5));
                    if (vo.pos >= vo.b) vo.pos = vo.a;
                }
            }
            else if (vo.dir > 0 && vo.pos >= vo.b)
            {
                const double over = vo.pos - vo.b;
                jitter(vo, v, s, a, b, vo.na, vo.nb);
                vo.a = vo.na; vo.b = vo.nb;
                vo.pos = vo.a + over; if (vo.pos >= vo.b) vo.pos = vo.a;
                ++vo.cycles;
            }
            else if (vo.dir < 0 && vo.pos < vo.a)
            {
                const double over = vo.a - vo.pos;
                jitter(vo, v, s, a, b, vo.na, vo.nb);
                vo.a = vo.na; vo.b = vo.nb;
                vo.pos = vo.b - over; if (vo.pos < vo.a) vo.pos = vo.b - 1;
                ++vo.cycles;
            }
        }
        vo.ratio = ratio;
        // envelope phases at the end of the block (Free: advance by the block; Loop: from the position)
        const double L = vo.b - vo.a;
        float frac = dmode == 2 ? (vo.dir > 0 ? (float)(0.5 * (vo.pos - vo.a) / L) : (float)(0.5 + 0.5 * (vo.b - vo.pos) / L))
                                : (vo.dir > 0 ? (float)((vo.pos - vo.a) / L) : (float)((vo.b - vo.pos) / L));
        frac = std::max(0.0f, std::min(0.9999f, frac));
        float ph[2];
        for (int e = 0; e < 2; ++e)
        {
            if (eb[e].free) { vo.efree[e] += eb[e].step * n; vo.efree[e] -= std::floor(vo.efree[e]); ph[e] = (float)vo.efree[e]; }
            else { const float p = ((float)(vo.cycles % eb[e].cycMod) + frac) * eb[e].rate; ph[e] = p - std::floor(p); }
        }
        envPhase_[v].store(ph[0]);
        panPhase_[v].store(ph[1]);
    }

    // writes the voice before the effects into outL / outR (+=: pad gain and envelope applied) and its level x pan per
    // frame into gainL / gainR (=); level, pan and master come after the effects
    void renderVoice(int v, float* outL, float* outR, float* gainL, float* gainR, int n, const SnapTable* snap, const float* pg, bool silent)
    {
        Voice& vo = voices_[v];
        const Sample* s = sampleOf(v);
        if (s != vo.smp) { if (!swapKeep(v, vo, s)) vo.init = false; vo.smp = s; }
        if (!s) { vo.gain = 0.0f; vo.ramp = 0.0f; playing_[v].store(false); return; }
        if (rollingOf(v, *s)) { renderRolling(v, vo, s, outL, outR, gainL, gainR, n, snap, pg, silent); return; }
        if (vo.rollMode) { vo.rollMode = false; vo.fading = false; vo.pos = ringIdx(vo.pos, s->len()); }   // back to LOOP
        double a, b;
        loopFrames(v, *s, a, b);
        const int dmode = getInt(vp(v, fDir));
        if (!vo.init)
        {
            vo.init = true; vo.a = a; vo.b = b; vo.fading = false;
            vo.dir = dmode == 1 ? -1 : 1;
            vo.pos = vo.dir > 0 ? a : b - 1;
            vo.rng = 0x9E3779B9u * (uint32_t)(v + 1);
        }
        // a loop edit takes effect at once when it moves the loop away from the play position
        if (!vo.fading && (std::fabs(vo.a - a) > 0.5 || std::fabs(vo.b - b) > 0.5) && gm(vp(v, fRand)) <= 0.0f) { vo.a = a; vo.b = b; }
        if (dmode != 2) vo.dir = dmode == 1 ? -1 : 1;
        outOfLoop(vo, silent ? 0 : (int)(get(kXfade) * 0.001 * sr_));

        const double target = speedRatio(gm(vp(v, fSpeed)), getInt(vp(v, fSnap)) == 1 ? snap : nullptr) * (s->rate / sr_);
        const double r0 = vo.ratio, r1 = target;
        vo.ratio = target;
        const float lvy = gm(vp(v, fLevel));
        const float lvlT = lvy * lvy;   // fader law
        const float pan = gm(vp(v, fPan)) * 0.01f;
        const float th = (pan + 1.0f) * 0.25f * 3.14159265f;
        const float pLT = std::cos(th), pRT = std::sin(th);
        const float l0 = vo.lvl, pl0 = vo.panL, pr0 = vo.panR;
        const bool stereo = s->stereo();
        const double xf = get(kXfade) * 0.001 * s->rate;   // crossfade length in sample frames (0-200 ms)
        const float inv = 1.0f / (float)n;
        // envelopes of this voice (amp, pan): points (sorted by x) copied once per block
        EnvBlk eb[2];
        for (int e = 0; e < 2; ++e) loadEnv(e, v, eb[e]);
        const bool panEnv = !stereo;   // the pan envelope is off for stereo samples
        float ephase = 0.0f, pphase = 0.0f;
        const bool recOn = s->live && rec_[v].on;   // this voice records into the buffer it plays
        const float basePan = gm(vp(v, fPan)) * 0.01f;

        // a silent voice (gate closed, release done): only the position moves on (Ghost needs it, no
        // audio work while off). Same wraps, Rand Pos and envelope phases as below, no sample reads, fades or gains.
        if (silent)
        {
            ghostAdvance(vo, v, *s, a, b, dmode, n, r1, eb);
            vo.lvl = lvlT; vo.panL = pLT; vo.panR = pRT; vo.panL2 = pLT; vo.panR2 = pRT; vo.dPanL = vo.dPanR = 0.0f;
            playing_[v].store(false);
            posFrames_[v].store(vo.pos);
            stereo_[v].store(stereo);
            return;
        }

        for (int i = 0; i < n; ++i)
        {
            const float t = (i + 1) * inv;
            const double ratio = r0 + (r1 - r0) * t;

            const double L = vo.b - vo.a;
            const double fx0 = std::min(xf, L * 0.5);
            if (recOn) recWrite(v, chunkOff_ + i);   // live recording: this frame is written before it can be read
            float sl = s->at(s->l, vo.pos), sr = stereo ? s->at(s->r, vo.pos) : sl;
            if (recOn) { const float g = recGain(v, vo.pos, ratio * vo.dir); sl *= g; sr *= g; }
            jumpMix(vo, *s, stereo, ratio, sl, sr);
            float xl = 0, xr = 0, g0 = 1, g1 = 0, qfrac = 0;   // the incoming head of a crossfade, its gains, its loop position
            bool xin = false, qNext = false;                    // qNext: the incoming head is already in the next pass
            // crossfade INSIDE the loops (the old pre-roll read silence before the sample start and
            // made pauses): over the last fx frames before an edge, fade in the head that the edge leads to:
            //   Fwd: the next loop from its start (play then continues at start + fx); Rev: mirrored;
            //   Ping: the other direction from the edge (play then continues at edge -/+ fx).
            if (fx0 > 1.0)
            {
                const double toEdge = vo.dir > 0 ? vo.b - vo.pos : vo.pos - vo.a;
                if (toEdge <= fx0)
                {
                    if (!vo.fading)
                    {
                        vo.fading = true;
                        if (dmode != 2) jitter(vo, v, *s, a, b, vo.na, vo.nb); else { vo.na = vo.a; vo.nb = vo.b; }
                        vo.fx = std::min(fx0, dmode != 2 ? (vo.nb - vo.na) * 0.5 : fx0);
                        vo.fx = std::min(vo.fx, toEdge);   // the edge moved toward the head: a shorter crossfade, from its start
                    }
                    if (toEdge <= vo.fx && vo.fx > 1.0)
                    {
                        const double done = vo.fx - toEdge;   // 0 -> fx
                        double q;
                        if (dmode == 2) q = vo.dir > 0 ? vo.b - done : vo.a + done;
                        else q = vo.dir > 0 ? vo.na + done : vo.nb - done;
                        const float w = (float)(done / vo.fx);
                        xl = s->at(s->l, q); xr = stereo ? s->at(s->r, q) : xl;
                        if (recOn) { const float gq = recGain(v, q, ratio * (dmode == 2 ? -vo.dir : vo.dir)); xl *= gq; xr *= gq; }
                        g0 = std::sqrt(1.0f - w); g1 = std::sqrt(w);
                        xin = true;
                        // where the incoming head is in ITS pass (envelope phase), so each head gets its own envelope
                        // value and the envelope does not jump at the wrap (clicks)
                        if (dmode == 2)
                        {
                            const double LL = vo.b - vo.a;
                            if (vo.dir > 0) qfrac = (float)(0.5 + 0.5 * (vo.b - q) / LL);              // the way back starts
                            else { qfrac = (float)(0.5 * (q - vo.a) / LL); qNext = true; }           // the next cycle starts
                        }
                        else
                        {
                            const double NL = vo.nb - vo.na;
                            qfrac = vo.dir > 0 ? (float)((q - vo.na) / NL) : (float)((vo.nb - q) / NL);
                            qNext = true;
                        }
                    }
                }
            }
            // envelope phase: the position in the loop pass (ping-pong: forward half, then back), times the rate
            float frac;
            if (dmode == 2) frac = vo.dir > 0 ? (float)(0.5 * (vo.pos - vo.a) / L) : (float)(0.5 + 0.5 * (vo.b - vo.pos) / L);
            else frac = vo.dir > 0 ? (float)((vo.pos - vo.a) / L) : (float)((vo.b - vo.pos) / L);
            frac = std::max(0.0f, std::min(0.9999f, frac));
            ephase = envPhase(eb[0], vo, 0, frac);
            const float env = envValue(eb[0], ephase);
            if (xin)
            {
                // the incoming head with its own envelope value (Loop mode; Free has one phase for both)
                float envQ = env;
                if (!eb[0].free)
                {
                    float ph = ((float)((vo.cycles + (qNext ? 1u : 0u)) % eb[0].cycMod) + std::max(0.0f, std::min(0.9999f, qfrac))) * eb[0].rate;
                    envQ = envValue(eb[0], ph - std::floor(ph));
                }
                const float a0 = g0 * env, a1 = g1 * envQ;
                sl = sl * a0 + xl * a1; sr = sr * a0 + xr * a1;
            }
            float gl, gr;
            if (panEnv)
            {
                // pan = field pan + the pan envelope's offset (centre = none, +-100), at control rate (every 16 samples)
                pphase = envPhase(eb[1], vo, 1, frac);
                if ((i & 15) == 0)
                {
                    const float off = (envValue(eb[1], pphase) - 0.5f) * 2.0f;
                    const float pt = std::max(-1.0f, std::min(1.0f, basePan + off));
                    const float th2 = (pt + 1.0f) * 0.25f * 3.14159265f;
                    vo.dPanL = (std::cos(th2) - vo.panL2) * (1.0f / 16.0f);
                    vo.dPanR = (std::sin(th2) - vo.panR2) * (1.0f / 16.0f);
                }
                vo.panL2 += vo.dPanL; vo.panR2 += vo.dPanR;
                gl = vo.panL2; gr = vo.panR2;
            }
            else
            {
                gl = pl0 + (pLT - pl0) * t; gr = pr0 + (pRT - pr0) * t;
                vo.panL2 = gl; vo.panR2 = gr; vo.dPanL = vo.dPanR = 0.0f;
            }

            const float lv = l0 + (lvlT - l0) * t;
            const float g = pg[i] * (xin ? 1.0f : env);   // in a crossfade the heads carry their envelopes
            outL[i] += sl * g;
            outR[i] += sr * g;
            gainL[i] = lv * gl; gainR[i] = lv * gr;

            // advance (Ghost: the loop keeps running while the gate is closed)
            vo.pos += ratio * vo.dir;
            const double minLen = std::min((double)s->len(), kMinLoopSec * s->rate);
            const double skip = vo.fading ? vo.fx : 0.0;   // the part already heard during the crossfade
            if (dmode == 2)
            {
                // jitter changes the far end only (new start at the end turn, new end at the start turn): no jump
                if (vo.dir > 0 && vo.pos >= vo.b)
                {
                    vo.pos = vo.b - skip - (vo.pos - vo.b); vo.dir = -1; vo.fading = false;
                    double na, nb; jitter(vo, v, *s, a, b, na, nb);
                    vo.a = std::max(0.0, std::min(na, vo.pos - minLen * 0.5));
                    if (vo.pos < vo.a) vo.pos = vo.a;
                }
                else if (vo.dir < 0 && vo.pos < vo.a)
                {
                    vo.pos = vo.a + skip + (vo.a - vo.pos); vo.dir = 1; vo.fading = false;
                    ++vo.cycles;   // one ping-pong cycle done
                    double na, nb; jitter(vo, v, *s, a, b, na, nb);
                    vo.b = std::min((double)s->len(), std::max(nb, vo.pos + minLen * 0.5));
                    if (vo.pos >= vo.b) vo.pos = vo.a;
                }
            }
            else if (vo.dir > 0 && vo.pos >= vo.b)
            {
                const double over = vo.pos - vo.b;
                if (!vo.fading) jitter(vo, v, *s, a, b, vo.na, vo.nb);
                vo.a = vo.na; vo.b = vo.nb; vo.fading = false;
                vo.pos = vo.a + skip + over;
                if (vo.pos >= vo.b) vo.pos = vo.a;
                ++vo.cycles;
            }
            else if (vo.dir < 0 && vo.pos < vo.a)
            {
                const double over = vo.a - vo.pos;
                if (!vo.fading) jitter(vo, v, *s, a, b, vo.na, vo.nb);
                vo.a = vo.na; vo.b = vo.nb; vo.fading = false;
                vo.pos = vo.b - skip - over;
                if (vo.pos < vo.a) vo.pos = vo.b - 1;
                ++vo.cycles;
            }
        }
        envPhase_[v].store(ephase);
        panPhase_[v].store(pphase);
        stereo_[v].store(stereo);
        vo.lvl = lvlT; vo.panL = pLT; vo.panR = pRT;
        playing_[v].store(vo.gate);
        posFrames_[v].store(vo.pos);
    }

    // ---- Stretch mode (Bungee, per voice; pitch and time apart) ----
    // Method (chosen by measurement, research/stretch/out-wrap): Bungee reads a VIRTUAL signal, the loop engine above
    // (crossfade inside the loop, Rand Pos, ping-pong, amp envelope per head in Loop mode) run at the original rate
    // into a ring. The grain position only moves forward through that signal, so Bungee never sees a jump; loops at
    // the sample start do not dip (direct jumps dipped 9-16 dB there). Time = how fast the grains move (0 = Freeze),
    // Pitch = Bungee's pitch. The ring also keeps, per virtual frame, the loop position and the envelope phases, so the
    // playhead and the pan envelope follow what is heard.
    static constexpr int kMaxN = 1024;          // frames rendered per call (longer host blocks are split)
    static constexpr int kRingCap = 1 << 15;    // virtual signal ring (> Bungee's largest input chunk + a few hops)
    static constexpr int kFifoCap = 1 << 13;    // Bungee output FIFO
    static constexpr double kModeFade = 0.020;  // VARI <-> STRETCH crossfade, fixed 20 ms
    // pre-fill before a start: Bungee's input chunk is 4096 frames and reaches at most 2048 frames before the start
    // position (measured 2026-11-29, pitch +-1200 c, speed 0-4, 1 and 2 channels); was maxInputFrameCount (16385)
    static constexpr int kPrefill = 4096;
    // at most one STRETCH start per block (measured on the MPC: 4 starts in one block = 87-95 % of a
    // 128-frame block); the other voices start in the next blocks
    int startsLeft_ = 1;
    struct StrVoice
    {
        // a mono sample uses a mono stretcher (about half the work); st points to the one in use
        std::unique_ptr<Bungee::Stretcher<Bungee::Basic>> st1, st2;
        Bungee::Stretcher<Bungee::Basic>* st = nullptr;
        int chans = 2;
        Bungee::Request req{};
        int maxIn = 0;
        std::vector<float> in;                          // grain input, planar (stride maxIn)
        std::vector<float> rl, rr, rpos, reph, rpph;    // ring: audio L/R, loop position, amp / pan envelope phase
        std::vector<int8_t> rdir;                       // ring: direction at that frame
        long rw = 0;                                    // virtual frames written
        std::vector<float> fl, fr;                      // output FIFO
        std::vector<double> fv;                         // output FIFO: virtual position of each frame
        int fRead = 0, fCount = 0;
        double dropBelow = 0;                           // pre-roll output (virtual position below this) is dropped
        Voice sv;                                       // the virtual signal's loop state
        const Sample* smp = nullptr;
        bool active = false;                            // Bungee is running (false = silent; restarts with a pre-fill)
        bool settled = false;                           // past the first block after a start (grain lead applies)
        int mode = 0;                                   // 0 VARI, 1 STRETCH (follows the voice's Stretch parameter)
        float mix = 0.0f;                               // 0 = varispeed heard, 1 = Stretch heard (20 ms fade between)
        float lvl = 0.0f, panL = 0.7071f, panR = 0.7071f, panL2 = 0.7071f, panR2 = 0.7071f, dPanL = 0.0f, dPanR = 0.0f;
        double heard = -1;                              // virtual position of the last output frame
        long minBegin = 1L << 30;                       // earliest ring frame a grain asked for (tests: pre-fill size)
    };
    StrVoice str_[kVoices];
    bool holdStart_ = false;
    uint32_t blockNo_ = 0;   // process() calls (grain slots of the STRETCH voices)
    float pg_[kMaxN] = {}, bufA_[2][kMaxN] = {}, bufB_[2][kMaxN] = {};

    void allocStretch()   // constructor (not the audio thread)
    {
        for (StrVoice& S : str_)
        {
            S.st1 = std::make_unique<Bungee::Stretcher<Bungee::Basic>>(Bungee::SampleRates{44100, 44100}, 1, 0);
            S.st2 = std::make_unique<Bungee::Stretcher<Bungee::Basic>>(Bungee::SampleRates{44100, 44100}, 2, 0);
            S.st = S.st2.get();
            S.maxIn = std::max(S.st1->maxInputFrameCount(), S.st2->maxInputFrameCount());
            S.in.assign((size_t)S.maxIn * 2, 0.0f);
            for (auto* r : {&S.rl, &S.rr, &S.rpos, &S.reph, &S.rpph}) r->assign(kRingCap, 0.0f);
            S.rdir.assign(kRingCap, 1);
            S.fl.assign(kFifoCap, 0.0f); S.fr.assign(kFifoCap, 0.0f); S.fv.assign(kFifoCap, 0.0);
        }
    }

    static float snapCents(float cents, const SnapTable* snap)
    {
        if (!snap || snap->cents.empty()) return cents;
        const auto& c = snap->cents;
        auto it = std::lower_bound(c.begin(), c.end(), cents);
        float best = it == c.end() ? c.back() : *it;
        if (it != c.begin() && std::fabs(*(it - 1) - cents) < std::fabs(best - cents)) best = *(it - 1);
        return best;
    }
    // Reso Pitch: snap a note (C4 = 60) to the tuning's degrees, degree 0 on C
    static float snapNote(float note, const SnapTable* snap)
    {
        if (!snap || snap->degrees.empty() || snap->period <= 0.0f) return note;
        const float c = (note - 60.0f) * 100.0f;
        const float k = std::floor(c / snap->period);
        float best = c, bd = 1e30f;
        for (float kk = k - 1.0f; kk <= k + 1.0f; kk += 1.0f)
            for (float d : snap->degrees) { const float x = kk * snap->period + d; if (std::fabs(x - c) < bd) { bd = std::fabs(x - c); best = x; } }
        return 60.0f + best * 0.01f;
    }
    // VARI playback ratio of a Speed value: cents (snapped with Snap), or the stop zone below -2400 c (no snap there)
    double speedRatio(float c, const SnapTable* snap) const
    {
        return c < -2400.0f ? stopZoneRatio(c) : std::pow(2.0, snapCents(c, snap) / 1200.0);
    }
    static std::string speedText(float c)
    {
        char b[48];
        if (c < -2400.0f) std::snprintf(b, sizeof b, "x%.3f", stopZoneRatio(c));
        else std::snprintf(b, sizeof b, "%+.1fc x%.3f", c, std::pow(2.0, c / 1200.0));
        return b;
    }
    static float loopPhase(const EnvBlk& b, uint32_t cycles, float frac)   // Loop mode envelope phase
    {
        const float ph = ((float)(cycles % b.cycMod) + frac) * b.rate;
        return ph - std::floor(ph);
    }

    // one frame of the virtual signal: the loop engine at `ratio` (sample frames per output frame), as renderVoice,
    // with the amp envelope inside (Loop mode; per crossfade head). Writes position and envelope phases.
    void genFrame(Voice& vo, int v, const Sample& s, double a, double b, int dmode, double xf, const EnvBlk* eb,
                  double ratio, float& outl, float& outr, float& opos, float& oeph, float& opph, int8_t& odir)
    {
        if (vo.rollMode && rollingOf(v, s))
        {
            // ROLLING: the virtual signal is made ahead, in bursts. Its region moves 1 / Time per virtual frame while REC
            // writes (counted from the frame heard at the block start), so a head at Time 1x stays in place
            const bool rw = rec_[v].on;
            const double tmv = std::max(1e-3, rollTm_[v]), off = rw ? rollVk_[v] / tmv : 0.0;
            rollStep(vo, v, s, a + off, b + off, rw ? 1.0 / tmv : 0.0, ratio, xf, dmode, s.live && rw, &outl, &outr);
            rollVk_[v] += 1.0;
            opos = (float)ringIdx(vo.pos, s.len()); oeph = (float)vo.efree[0]; opph = (float)vo.efree[1]; odir = (int8_t)vo.dir;
            return;
        }
        const bool stereo = s.stereo();
        const double L = vo.b - vo.a;
        const double fx0 = std::min(xf, L * 0.5);
        float sl = s.at(s.l, vo.pos), sr = stereo ? s.at(s.r, vo.pos) : sl;
        const bool recOn = s.live && rec_[v].on;   // STRETCH: the virtual signal is made ahead; the fade uses the write head now
        if (recOn) { const float g = recGain(v, vo.pos, ratio * vo.dir); sl *= g; sr *= g; }
        jumpMix(vo, s, stereo, ratio, sl, sr);
        float xl = 0, xr = 0, g0 = 1, g1 = 0, qfrac = 0;
        bool xin = false, qNext = false;
        if (fx0 > 1.0)
        {
            const double toEdge = vo.dir > 0 ? vo.b - vo.pos : vo.pos - vo.a;
            if (toEdge <= fx0)
            {
                if (!vo.fading)
                {
                    vo.fading = true;
                    if (dmode != 2) jitter(vo, v, s, a, b, vo.na, vo.nb); else { vo.na = vo.a; vo.nb = vo.b; }
                    vo.fx = std::min(fx0, dmode != 2 ? (vo.nb - vo.na) * 0.5 : fx0);
                        vo.fx = std::min(vo.fx, toEdge);   // the edge moved toward the head: a shorter crossfade, from its start
                }
                if (toEdge <= vo.fx && vo.fx > 1.0)
                {
                    const double done = vo.fx - toEdge;
                    double q;
                    if (dmode == 2) q = vo.dir > 0 ? vo.b - done : vo.a + done;
                    else q = vo.dir > 0 ? vo.na + done : vo.nb - done;
                    const float w = (float)(done / vo.fx);
                    xl = s.at(s.l, q); xr = stereo ? s.at(s.r, q) : xl;
                    if (recOn) { const float gq = recGain(v, q, ratio * (dmode == 2 ? -vo.dir : vo.dir)); xl *= gq; xr *= gq; }
                    g0 = std::sqrt(1.0f - w); g1 = std::sqrt(w);
                    xin = true;
                    if (dmode == 2)
                    {
                        const double LL = vo.b - vo.a;
                        if (vo.dir > 0) qfrac = (float)(0.5 + 0.5 * (vo.b - q) / LL);
                        else { qfrac = (float)(0.5 * (q - vo.a) / LL); qNext = true; }
                    }
                    else
                    {
                        const double NL = vo.nb - vo.na;
                        qfrac = vo.dir > 0 ? (float)((q - vo.na) / NL) : (float)((vo.nb - q) / NL);
                        qNext = true;
                    }
                }
            }
        }
        float frac;
        if (dmode == 2) frac = vo.dir > 0 ? (float)(0.5 * (vo.pos - vo.a) / L) : (float)(0.5 + 0.5 * (vo.b - vo.pos) / L);
        else frac = vo.dir > 0 ? (float)((vo.pos - vo.a) / L) : (float)((vo.b - vo.pos) / L);
        frac = std::max(0.0f, std::min(0.9999f, frac));
        const bool envIn = !eb[0].free;   // Free mode: the envelope runs in real time after Bungee
        const float eph = loopPhase(eb[0], vo.cycles, frac);
        const float env = envIn ? envValue(eb[0], eph) : 1.0f;
        if (xin)
        {
            float envQ = env;
            if (envIn) envQ = envValue(eb[0], loopPhase(eb[0], vo.cycles + (qNext ? 1u : 0u), std::max(0.0f, std::min(0.9999f, qfrac))));
            const float a0 = g0 * env, a1 = g1 * envQ;
            sl = sl * a0 + xl * a1; sr = sr * a0 + xr * a1;
        }
        else { sl *= env; sr *= env; }
        outl = sl; outr = sr;
        opos = (float)vo.pos; oeph = eph; opph = loopPhase(eb[1], vo.cycles, frac); odir = (int8_t)vo.dir;

        // advance (the same edge rules as renderVoice)
        vo.pos += ratio * vo.dir;
        const double minLen = std::min((double)s.len(), kMinLoopSec * s.rate);
        const double skip = vo.fading ? vo.fx : 0.0;
        if (dmode == 2)
        {
            if (vo.dir > 0 && vo.pos >= vo.b)
            {
                vo.pos = vo.b - skip - (vo.pos - vo.b); vo.dir = -1; vo.fading = false;
                double na, nb; jitter(vo, v, s, a, b, na, nb);
                vo.a = std::max(0.0, std::min(na, vo.pos - minLen * 0.5));
                if (vo.pos < vo.a) vo.pos = vo.a;
            }
            else if (vo.dir < 0 && vo.pos < vo.a)
            {
                vo.pos = vo.a + skip + (vo.a - vo.pos); vo.dir = 1; vo.fading = false;
                ++vo.cycles;
                double na, nb; jitter(vo, v, s, a, b, na, nb);
                vo.b = std::min((double)s.len(), std::max(nb, vo.pos + minLen * 0.5));
                if (vo.pos >= vo.b) vo.pos = vo.a;
            }
        }
        else if (vo.dir > 0 && vo.pos >= vo.b)
        {
            const double over = vo.pos - vo.b;
            if (!vo.fading) jitter(vo, v, s, a, b, vo.na, vo.nb);
            vo.a = vo.na; vo.b = vo.nb; vo.fading = false;
            vo.pos = vo.a + skip + over;
            if (vo.pos >= vo.b) vo.pos = vo.a;
            ++vo.cycles;
        }
        else if (vo.dir < 0 && vo.pos < vo.a)
        {
            const double over = vo.a - vo.pos;
            if (!vo.fading) jitter(vo, v, s, a, b, vo.na, vo.nb);
            vo.a = vo.na; vo.b = vo.nb; vo.fading = false;
            vo.pos = vo.b - skip - over;
            if (vo.pos < vo.a) vo.pos = vo.b - 1;
            ++vo.cycles;
        }
    }

    // move a loop state back along its path by d sample frames (the pre-fill starts there)
    static void stepBack(Voice& vo, int dmode, double d)
    {
        const double L = std::max(1.0, vo.b - vo.a);
        vo.fading = false;
        if (dmode != 2)
        {
            d = std::fmod(d, L);
            if (vo.dir > 0) { double p = vo.pos - d; if (p < vo.a) p += L; vo.pos = std::min(p, vo.b - 1); }
            else { double p = vo.pos + d; if (p >= vo.b) p -= L; vo.pos = std::max(p, vo.a); }
            return;
        }
        d = std::fmod(d, 2.0 * L);
        double q = vo.pos;
        int back = -vo.dir;   // going back in time = moving against the direction; edges reflect
        while (d > 0.0)
        {
            const double room = back < 0 ? q - vo.a : vo.b - 1 - q;
            if (d <= room) { q += back * d; d = 0.0; }
            else { d -= std::max(0.0, room); q = back < 0 ? vo.a : vo.b - 1; back = -back; }
        }
        vo.pos = q; vo.dir = -back;
    }

    void fillRing(StrVoice& S, int v, const Sample& s, double a, double b, int dmode, double xf, const EnvBlk* eb, double r, long upTo)
    {
        while (S.rw < upTo)
        {
            const size_t k = (size_t)(S.rw & (kRingCap - 1));
            genFrame(S.sv, v, s, a, b, dmode, xf, eb, r, S.rl[k], S.rr[k], S.rpos[k], S.reph[k], S.rpph[k], S.rdir[k]);
            ++S.rw;
        }
    }

    // (re)start Bungee at the virtual loop state: pre-fill maxIn frames that lead up to it, pre-roll, drop the pre-roll
    void startStretch(StrVoice& S, int v, const Sample& s, double a, double b, int dmode, double xf, const EnvBlk* eb,
                      double r, double tm, double pitch)
    {
        S.chans = s.stereo() ? 2 : 1;
        S.st = S.chans == 1 ? S.st1.get() : S.st2.get();
        // Bungee looks back 2048 + 512 x Time / pitch ratio frames before the start (measured 2026-11-29, research/fx/
        // reach.cpp): 4096 frames cover Pitch >= 0 c; low Pitch with high Time needs more (Pitch -2400 c, Time 4x: 10240)
        const int need = (int)std::ceil(2048.0 + 512.0 * tm / std::max(0.25, pitch)) + 512;
        const int H = std::min(kRingCap / 2, std::max(kPrefill, need));
        const uint32_t c0 = S.sv.cycles;
        if (S.sv.rollMode) { S.sv.pos -= H * r; rollVk_[v] = -H; rollTm_[v] = tm; }   // ROLLING: unwrapped; the pre-fill is the past
        else stepBack(S.sv, dmode, H * r);
        S.rw = 0;
        fillRing(S, v, s, a, b, dmode, xf, eb, r, H);
        S.sv.cycles = c0;
        S.req = Bungee::Request{};
        S.req.position = H; S.req.speed = tm; S.req.pitch = pitch; S.req.reset = true;
        S.req.resampleMode = resampleMode_autoOut;
        S.st->preroll(S.req);
        S.dropBelow = H;
        S.fRead = S.fCount = 0;
        S.heard = H;
        S.active = true;
        S.settled = false;
    }

    void grain(StrVoice& S, int v, const Sample& s, double a, double b, int dmode, double xf, const EnvBlk* eb, double r)
    {
        const Bungee::InputChunk ic = S.st->specifyGrain(S.req);
        S.minBegin = std::min(S.minBegin, (long)ic.begin);
        const int len = std::max(0, std::min(S.maxIn, ic.end - ic.begin));
        fillRing(S, v, s, a, b, dmode, xf, eb, r, ic.end);
        const int head = std::max(0, std::min(len, -ic.begin));
        for (int i = 0; i < len; ++i)
        {
            const long k = (long)ic.begin + i;
            const bool ok = k >= 0 && k < S.rw && k >= S.rw - kRingCap;
            const size_t j = (size_t)(k & (kRingCap - 1));
            S.in[(size_t)i] = ok ? S.rl[j] : 0.0f;
            if (S.chans == 2) S.in[(size_t)S.maxIn + i] = ok ? S.rr[j] : 0.0f;
        }
        S.st->analyseGrain(S.in.data(), S.maxIn, head, 0);
        Bungee::OutputChunk oc;
        S.st->synthesiseGrain(oc);
        const double pb = oc.request[0]->position, pe = oc.request[1]->position;
        S.st->next(S.req);
        if (std::isnan(pb) || std::isnan(pe) || oc.frameCount <= 0) return;
        for (int i = 0; i < oc.frameCount && S.fCount < kFifoCap; ++i)
        {
            const double vp_ = pb + (pe - pb) * i / oc.frameCount;
            if (vp_ < S.dropBelow - 1e-9) continue;   // pre-roll
            const int w = (S.fRead + S.fCount) & (kFifoCap - 1);
            float l = oc.data[i], rr = S.chans == 2 ? oc.data[oc.channelStride + i] : l;
            if (!std::isfinite(l)) l = 0.0f;
            if (!std::isfinite(rr)) rr = 0.0f;
            S.fl[(size_t)w] = l; S.fr[(size_t)w] = rr; S.fv[(size_t)w] = vp_;
            ++S.fCount;
        }
    }

    // the Stretch path of voice v: adds to out (gate gains pg)
    void renderStretch(int v, float* outL, float* outR, float* gainL, float* gainR, int n, const SnapTable* snap, const float* pg, bool silent)
    {
        StrVoice& S = str_[v];
        Voice& sv = S.sv;
        const Sample* s = sampleOf(v);
        if (s != S.smp) { if (!swapKeep(v, sv, s)) sv.init = false; S.smp = s; S.active = false; }
        if (!s) { playing_[v].store(false); return; }
        double a, b;
        loopFrames(v, *s, a, b);
        const int dmode = getInt(vp(v, fDir));
        if (!sv.init)
        {
            sv.init = true; sv.a = a; sv.b = b; sv.fading = false;
            sv.dir = dmode == 1 ? -1 : 1;
            sv.pos = sv.dir > 0 ? a : b - 1;
            sv.rng = 0x9E3779B9u * (uint32_t)(v + 1);
        }
        const bool roll = rollingOf(v, *s);
        if (roll && (!sv.rollMode || !sv.init)) { sv.pos = unwrapBefore(sv.init ? sv.pos : a, b, s->len()); sv.init = sv.rollMode = true; sv.fading = false; S.active = false; }
        if (!roll && sv.rollMode) { sv.rollMode = false; sv.fading = false; sv.pos = ringIdx(sv.pos, s->len()); S.active = false; }
        if (roll) { sv.a = a; sv.b = b; }
        else if (!sv.fading && (std::fabs(sv.a - a) > 0.5 || std::fabs(sv.b - b) > 0.5) && gm(vp(v, fRand)) <= 0.0f) { sv.a = a; sv.b = b; }
        if (dmode != 2) sv.dir = dmode == 1 ? -1 : 1;
        if (!roll) outOfLoop(sv, silent ? 0 : (int)(get(kXfade) * 0.001 * s->rate));   // (virtual frames)

        const double r = s->rate / sr_;
        const double pitch = std::pow(2.0, snapCents(gm(sPitch(v)), getInt(vp(v, fSnap)) == 1 ? snap : nullptr) / 1200.0);
        const double tm = timeOf(gm(sTime(v)));
        EnvBlk eb[2];
        for (int e = 0; e < 2; ++e) { loadEnv(e, v, eb[e]); if (roll) eb[e].free = true; }
        const float lvy = gm(vp(v, fLevel));
        const float lvlT = lvy * lvy;
        const float pan = gm(vp(v, fPan)) * 0.01f;
        const float th = (pan + 1.0f) * 0.25f * 3.14159265f;
        const float pLT = std::cos(th), pRT = std::sin(th);
        const bool stereo = s->stereo();
        stereo_[v].store(stereo);
        if (silent)   // gate closed, release done: the virtual loop moves on at the Time rate; Bungee stops
        {
            if (roll)
            {
                const Rec& R = rec_[v];
                for (int i = 0; i < n; ++i) rollStep(sv, v, *s, a + (R.on ? i : 0), b + (R.on ? i : 0), R.on ? 1.0 : 0.0, r * tm, get(kXfade) * 0.001 * sr_, dmode, false, nullptr, nullptr);
                for (int e = 0; e < 2; ++e) { sv.efree[e] += eb[e].step * n; sv.efree[e] -= std::floor(sv.efree[e]); }
            }
            else ghostAdvance(sv, v, *s, a, b, dmode, n, r * tm, eb);
            S.active = false;
            S.lvl = lvlT; S.panL = S.panL2 = pLT; S.panR = S.panR2 = pRT; S.dPanL = S.dPanR = 0.0f;
            playing_[v].store(false);
            posFrames_[v].store(sv.pos);
            return;
        }
        const double xf = get(kXfade) * 0.001 * s->rate;
        if (!S.active) startStretch(S, v, *s, a, b, dmode, xf, eb, r, tm, pitch);
        S.req.speed = tm; S.req.pitch = pitch;   // from the next grain on
        if (roll) { rollVk_[v] = (double)(S.rw - (long)std::floor(std::max(0.0, S.heard))); rollTm_[v] = tm; }   // ROLLING: virtual frames ahead of the heard one
        // grains of the 4 voices fall in different blocks (measured: otherwise all 4 compute in the same block): voice
        // v computes in every 4th block (block number % 4 == v) enough for this block and the next 3; in other blocks
        // only when its FIFO would run empty (after a start, a Time change)
        const bool slot = (blockNo_ & 3u) == (uint32_t)v;
        const int want = slot ? 4 * n : n;
        for (int guard = 0; S.fCount < want && guard < 64; ++guard) grain(S, v, *s, a, b, dmode, xf, eb, r);
        S.settled = true;

        const float inv = 1.0f / (float)n;
        const float l0 = S.lvl, pl0 = S.panL, pr0 = S.panR;
        const bool panEnv = !stereo;
        const float basePan = pan;
        float ephase = envPhase_[v].load(), pphase = panPhase_[v].load();
        double hpos = posFrames_[v].load();
        for (int i = 0; i < n; ++i)
        {
            const float t = (i + 1) * inv;
            float sl = 0.0f, sr = 0.0f;
            if (S.fCount > 0)
            {
                const size_t k = (size_t)S.fRead;
                sl = S.fl[k]; sr = S.fr[k]; S.heard = S.fv[k];
                S.fRead = (S.fRead + 1) & (kFifoCap - 1); --S.fCount;
            }
            // what is heard: loop position and envelope phases of the virtual frame under this output frame
            const long vi = (long)std::floor(std::max(0.0, S.heard));
            if (vi < S.rw && vi >= S.rw - kRingCap)
            {
                const size_t j = (size_t)(vi & (kRingCap - 1));
                hpos = S.rpos[j];
                if (!eb[0].free) ephase = S.reph[j];
                if (!eb[1].free) pphase = S.rpph[j];
            }
            float env = 1.0f;
            if (eb[0].free) { sv.efree[0] += eb[0].step; sv.efree[0] -= std::floor(sv.efree[0]); ephase = (float)sv.efree[0]; env = envValue(eb[0], ephase); }
            if (eb[1].free) { sv.efree[1] += eb[1].step; sv.efree[1] -= std::floor(sv.efree[1]); pphase = (float)sv.efree[1]; }
            float gl, gr;
            if (panEnv)
            {
                if ((i & 15) == 0)
                {
                    const float off = (envValue(eb[1], pphase) - 0.5f) * 2.0f;
                    const float pt = std::max(-1.0f, std::min(1.0f, basePan + off));
                    const float th2 = (pt + 1.0f) * 0.25f * 3.14159265f;
                    S.dPanL = (std::cos(th2) - S.panL2) * (1.0f / 16.0f);
                    S.dPanR = (std::sin(th2) - S.panR2) * (1.0f / 16.0f);
                }
                S.panL2 += S.dPanL; S.panR2 += S.dPanR;
                gl = S.panL2; gr = S.panR2;
            }
            else
            {
                gl = pl0 + (pLT - pl0) * t; gr = pr0 + (pRT - pr0) * t;
                S.panL2 = gl; S.panR2 = gr; S.dPanL = S.dPanR = 0.0f;
            }
            const float lv = l0 + (lvlT - l0) * t;
            const float g = pg[i] * env;
            outL[i] += sl * g;
            outR[i] += sr * g;
            gainL[i] = lv * gl; gainR[i] = lv * gr;
        }
        S.lvl = lvlT; S.panL = pLT; S.panR = pRT;
        envPhase_[v].store(ephase);
        panPhase_[v].store(pphase);
        playing_[v].store(voices_[v].gate);
        posFrames_[v].store(hpos);
    }

    // voice v: the gate ramp, then VARI and / or STRETCH (a 20 ms crossfade when the mode changes while it sounds), into
    // src_ / gain_ (before the effects). Returns true when the engine sounds in this block (not silent).
    bool renderEngines(int v, int n, const SnapTable* snap)
    {
        Voice& vo = voices_[v];
        StrVoice& S = str_[v];
        const bool silent = !vo.gate && vo.ramp <= 0.0f;
        const bool audible = vo.ramp > 0.0f;   // something is heard at the start of this block
        const int want0 = getInt(sStretch(v)) == 1 ? 1 : 0;
        // nothing heard: a mode change needs no fade (and a waiting STRETCH start must not play VARI meanwhile)
        if (want0 == 1 && S.mode != 1 && !audible)
        {
            const bool keepInit = S.sv.init;
            S.sv = vo; S.sv.init = vo.init || keepInit; S.smp = vo.smp; S.active = false;
            S.mode = 1; S.mix = 1.0f;
        }
        // a STRETCH voice that must start (pre-fill + pre-roll) waits when another voice started in this block
        // (a voice coming from VARI always starts again: its Bungee state is from an earlier STRETCH time)
        if (!silent && want0 == 1 && (!S.active || S.mode != 1) && sampleOf(v))
        {
            if (startsLeft_ <= 0)
            {
                if (S.mode == 1 && S.mix >= 1.0f)   // STRETCH only: silent for this block, the attack has not begun
                {
                    float dummy[1] = {0.0f};
                    renderStretch(v, srcL_, srcR_, gainL_, gainR_, n, snap, dummy, true);
                    return false;
                }
                // a switch from a sounding VARI voice: VARI goes on (the switch starts in a later block, from where
                // VARI is then)
                if (S.mode != 1) { S.sv = vo; S.smp = vo.smp; S.active = false; }
                holdStart_ = true;
            }
            else --startsLeft_;
        }
        if (!silent)
        {
            // pad attack / release: a ramp 0..1, heard as ramp^3 (exponential-like: even in loudness)
            const float attS = get(kAtt0 + v), relS = get(kRel0 + v);
            const float attStep = attS <= 0.0005f ? 1.0f : (float)(1.0 / (attS * sr_));
            const float relStep = relS <= 0.0005f ? 1.0f : (float)(1.0 / (relS * sr_));
            for (int i = 0; i < n; ++i)
            {
                if (vo.gate) { vo.ramp += attStep; if (vo.ramp > 1.0f) vo.ramp = 1.0f; }
                else { vo.ramp -= relStep; if (vo.ramp < 0.0f) vo.ramp = 0.0f; }
                pg_[i] = vo.ramp * vo.ramp * vo.ramp;
            }
            vo.gain = pg_[n - 1];
        }
        const int want = want0;
        if (holdStart_) { holdStart_ = false; renderVoice(v, srcL_, srcR_, gainL_, gainR_, n, snap, pg_, silent); return !silent; }
        if (want != S.mode)
        {
            if (want == 1)
            {
                // the virtual loop starts where the varispeed voice is (Bungee pre-fills from there)
                // (smp set here too: otherwise renderStretch takes the voice's sample as new and starts from the
                // loop start - found by a test that failed before this line)
                const bool keepInit = S.sv.init;
                S.sv = vo; S.sv.init = vo.init || keepInit; S.active = false;
                S.smp = vo.smp;
            }
            else if (S.heard >= 0)
            {
                // varispeed takes over where the Stretch voice is heard
                const long vi = (long)std::floor(S.heard);
                Voice& sv = S.sv;
                vo.a = sv.a; vo.b = sv.b; vo.cycles = sv.cycles; vo.rng = sv.rng;
                vo.efree[0] = sv.efree[0]; vo.efree[1] = sv.efree[1];
                if (S.active && vi < S.rw && vi >= S.rw - kRingCap)
                {
                    const size_t j = (size_t)(vi & (kRingCap - 1));
                    vo.pos = S.rpos[j]; vo.dir = S.rdir[j];
                }
                else { vo.pos = sv.pos; vo.dir = sv.dir; }
                vo.fading = false;
            }
            S.mode = want;
            if (!audible) S.mix = (float)want;   // nothing heard: no fade
        }
        const float step = (float)(1.0 / (kModeFade * sr_));
        const bool needV = !(S.mode == 1 && S.mix >= 1.0f);
        const bool needS = !(S.mode == 0 && S.mix <= 0.0f);
        if (needV && !needS) { renderVoice(v, srcL_, srcR_, gainL_, gainR_, n, snap, pg_, silent); return !silent; }
        if (needS && !needV) { renderStretch(v, srcL_, srcR_, gainL_, gainR_, n, snap, pg_, silent); return !silent; }
        for (int i = 0; i < n; ++i)
        {
            bufA_[0][i] = bufA_[1][i] = bufB_[0][i] = bufB_[1][i] = 0.0f;
            gA_[0][i] = gB_[0][i] = gainL_[i]; gA_[1][i] = gB_[1][i] = gainR_[i];
        }
        renderVoice(v, bufA_[0], bufA_[1], gA_[0], gA_[1], n, snap, pg_, silent);
        renderStretch(v, bufB_[0], bufB_[1], gB_[0], gB_[1], n, snap, pg_, silent);
        // both engines' signals and their level x pan are blended (one effect chain per voice)
        for (int i = 0; i < n; ++i)
        {
            S.mix = S.mode == 1 ? std::min(1.0f, S.mix + step) : std::max(0.0f, S.mix - step);
            const float w = S.mix;
            srcL_[i] = bufA_[0][i] * (1.0f - w) + bufB_[0][i] * w;
            srcR_[i] = bufA_[1][i] * (1.0f - w) + bufB_[1][i] * w;
            gainL_[i] = gA_[0][i] * (1.0f - w) + gB_[0][i] * w;
            gainR_[i] = gA_[1][i] * (1.0f - w) + gB_[1][i] * w;
        }
        return !silent;
    }

    // MONITOR: the voice's live INPUT added before its effects (gain ramps over the block: no clicks). While the voice is
    // off, its level and pan are set here (the engine wrote none). True when the monitor sounds in this block.
    float monG_[kVoices] = {};
    bool monitor(int v, int n, bool active)
    {
        const float lv = get(kMonV0 + v * 2 + 1);
        const float tgt = getInt(kMonV0 + v * 2) == 1 && lv > -59.9f ? mpc::dsp::dbToGain(lv) : 0.0f;
        const float g0 = monG_[v];
        if (tgt <= 0.0f && g0 <= 0.0f) return false;
        monG_[v] = tgt;
        const int in = getInt(cv(v, cIn));
        const float* L = in == 1 ? inR_ : inL_;
        const float* R = in == 2 ? inR_ : L;
        const float inv = 1.0f / (float)n;
        for (int i = 0; i < n; ++i)
        {
            const int k = std::min(kInMax - 1, chunkOff_ + i);
            const float g = g0 + (tgt - g0) * (i + 1) * inv;
            srcL_[i] += L[k] * g; srcR_[i] += R[k] * g;
        }
        if (!active)   // the voice is off: its level and pan
        {
            const float lvy = gm(vp(v, fLevel)), th = (gm(vp(v, fPan)) * 0.01f + 1.0f) * 0.25f * 3.14159265f;
            const float gl = lvy * lvy * std::cos(th), gr = lvy * lvy * std::sin(th);
            for (int i = 0; i < n; ++i) { gainL_[i] = gl; gainR_[i] = gr; }
        }
        return true;
    }
    // voice v: engines, then the effects, level / pan, delay and master into the output
    float srcL_[kMaxN] = {}, srcR_[kMaxN] = {}, gainL_[kMaxN] = {}, gainR_[kMaxN] = {}, gA_[2][kMaxN] = {}, gB_[2][kMaxN] = {};
    float lastGL_[kVoices] = {0.7071f, 0.7071f, 0.7071f, 0.7071f}, lastGR_[kVoices] = {0.7071f, 0.7071f, 0.7071f, 0.7071f};
    dfx::Voice fx_[kVoices];
    void renderAll(int v, float* outL, float* outR, int n, float master, const SnapTable* snap)
    {
        for (int i = 0; i < n; ++i) { srcL_[i] = srcR_[i] = 0.0f; gainL_[i] = lastGL_[v]; gainR_[i] = lastGR_[v]; }
        const bool active = renderEngines(v, n, snap);
        recFinish(v, n);   // the frames the voice's render did not write (silent, STRETCH)
        const bool mon = monitor(v, n, active);
        lastGL_[v] = gainL_[n - 1]; lastGR_[v] = gainR_[n - 1];
        const Sample* s = sampleOf(v);
        dfx::Settings st;
        fxSettings(v, st, snap);
        const bool monSt = mon && getInt(cv(v, cIn)) == 2;   // a STEREO input keeps the effects stereo
        fx_[v].process(srcL_, srcR_, gainL_, gainR_, (s && s->stereo()) || monSt, active || mon, n, st, sr_, master, outL, outR);
    }
    // the voice's effect parameters for this block (AM Track: rate x the voice's playback ratio; STRETCH = Pitch)
    void fxSettings(int v, dfx::Settings& st, const SnapTable* snap) const
    {
        for (int k = 0; k < 6; ++k)
        {
            static const int ons[6] = {xFiltOn, xDriveOn, xCrushOn, xSrrOn, xAmOn, xDlyOn};
            st.on[k] = getInt(xv(v, ons[k])) == 1;
        }
        st.morph = gm(xv(v, xMorph)); st.cutoff = gm(xv(v, xCutoff)); st.reso = gm(xv(v, xReso)) * 0.01f;
        st.fdrive = gm(xv(v, xFDrive)) * 0.01f;
        st.drive = gm(xv(v, xDrive)) * 0.01f; st.dtype = getInt(xv(v, xDType)); st.dtone = gm(xv(v, xDTone)) * 0.01f;
        st.dirtMix = gm(xv(v, xDirtMix)) * 0.01f;
        st.crush = gm(xv(v, xCrush)) * 0.01f; st.dither = gm(xv(v, xDither)) * 0.01f;
        st.srr = gm(xv(v, xSrr)); st.jitter = gm(xv(v, xJitter)) * 0.01f;
        st.amDepth = gm(xv(v, xAmDepth)) * 0.01f; st.amShape = getInt(xv(v, xAmShape));
        st.amRate = gm(xv(v, xAmRate));
        if (getInt(xv(v, xAmTrack)) == 1 && st.on[dfx::kAm])
        {
            const SnapTable* sn = getInt(vp(v, fSnap)) == 1 ? snap : nullptr;
            st.amRate *= (float)(getInt(sStretch(v)) == 1 ? std::pow(2.0, snapCents(gm(sPitch(v)), sn) / 1200.0) : speedRatio(gm(vp(v, fSpeed)), sn));
        }
        st.dTime = gm(xv(v, xDTime)); st.dFb = gm(xv(v, xDFb)) * 0.01f; st.dTone = gm(xv(v, xDlyTone)) * 0.01f;
        st.dMix = gm(xv(v, xDMix)) * 0.01f;
        st.wow = gm(xv(v, xWow)) * 0.01f; st.flutter = gm(xv(v, xFlutter)) * 0.01f; st.sat = gm(xv(v, xSat)) * 0.01f;
        st.ping = getInt(xv(v, xPing)) == 1;
        // resonator
        st.on[dfx::kReso] = getInt(rv(v, rOn)) == 1;
        st.rs.model = getInt(rv(v, rModel));
        st.rs.note = getInt(vp(v, fSnap)) == 1 ? snapNote(gm(rv(v, rPitch)), snap) : gm(rv(v, rPitch));
        st.rs.structure = gm(rv(v, rStruct)) * 0.01f; st.rs.brightness = gm(rv(v, rBright)) * 0.01f;
        st.rs.damping = gm(rv(v, rDamp)) * 0.01f; st.rs.position = gm(rv(v, rPos)) * 0.01f;
        st.rs.width = gm(rv(v, rWidth)) * 0.01f; st.rs.balance = gm(rv(v, rBal)) * 0.01f;
        st.rs.mono = getInt(rv(v, rOut)) == 1;
        st.resoMix = gm(rv(v, rMix)) * 0.01f;
        st.dWidth = gm(xv(v, xDWidth)) * 0.01f;
        // Beads
        dfx::BeadsSettings& b = st.bs;
        b.on = getInt(bv(v, bOn)) == 1;
        if (!b.on && !fx_[v].beadsBusy()) return;   // the Off fade (10 ms) still uses the voice's values
        b.time = gm(bv(v, bTime)) * 0.01f; b.size = gm(bv(v, bSize)) * 0.01f; b.shape = gm(bv(v, bShape)) * 0.01f;
        auto att = [&](int f) { return dfx::beadsAttenuverter((gm(bv(v, f)) + 100.0f) * 0.005f); };
        b.timeRnd = att(bTimeRnd); b.sizeRnd = att(bSizeRnd); b.shapeRnd = att(bShapeRnd); b.pitchRnd = att(bPitchRnd);
        b.pitch = beadsPitch(gm(bv(v, bPitch)), getInt(vp(v, fSnap)) == 1, snap);
        b.density = gm(bv(v, bDensity)) * 0.01f; b.feedback = gm(bv(v, bFeedback)) * 0.01f;
        b.mix = gm(bv(v, bMix)) * 0.01f; b.reverb = gm(bv(v, bReverb)) * 0.01f;
        b.media = getInt(bv(v, bMedia)); b.mono = getInt(bv(v, bOut)) == 1; b.seed = getInt(bv(v, bSeed));
        b.freeze = getInt(bv(v, bFreeze)) == 1;
    }

    // ---- tuning (snap table) ----
    // list entry e (0 = the built-in 12-EDO): read its file (worker / constructor: file I/O) and use it
    // (a file that cannot be read: the built-in 12-EDO, no row lit)
    void loadTuning(int e)
    {
        std::string text;
        if (e > 0 && e < (int)scales_.size() && mpc::readTextFile(scales_[(size_t)e].path, text))
        {
            useTuning(scales_[(size_t)e].name, text);
            tnLit_ = e;
            return;
        }
        useTuning(scales::builtin12Name(), kBuiltin12);
        tnLit_ = e == 0 ? 0 : -1;
    }
    // a tuning by its name and Scala text (also from a project): the snap table; a text that does not parse is 12-EDO
    void useTuning(const std::string& name, const std::string& text)
    {
        scala::Scale sc;
        const bool ok = scala::parseScl(text, sc);
        if (!ok) scala::parseScl(kBuiltin12, sc);
        {
            std::lock_guard<std::mutex> l(tnM_);
            tnName_ = ok ? name : std::string(scales::builtin12Name());
            tnText_ = ok ? text : std::string(kBuiltin12);
        }
        bump(kTnName);   // new text: bump the value (the Tuning knob's own value changes with every pick)
        auto t = std::make_unique<SnapTable>();
        const double period = sc.cents.back();
        for (int k = -64; k <= 64; ++k)
        {
            for (int i = 0; i < sc.size(); ++i)
            {
                const double c = k * period + sc.cents[(size_t)i];
                if (c >= -2400.0 - 1e-6 && c <= 2400.0 + 1e-6) t->cents.push_back((float)c);
            }
            if (t->cents.size() > 20000) break;
        }
        std::sort(t->cents.begin(), t->cents.end());
        t->period = (float)period;
        for (int i = 0; i < sc.size(); ++i) t->degrees.push_back((float)sc.cents[(size_t)i]);
        // every table is kept (a few KB per Tuning change), so the audio thread never reads a freed one
        snap_.store(t.get(), std::memory_order_release);
        std::lock_guard<std::mutex> l(snapMutex_);
        snapKeep_.push_back(std::move(t));
    }

    // ------------------------------------------------------------------------------------------------
    // worker: touch, mirrors, display
    // ------------------------------------------------------------------------------------------------
    void show(int i, float plain) { showN(i, param(i).toNormalised(plain)); }
    void showN(int i, float n)
    {
        if (getNormalised(i) == n && seen_[i] == n) return;
        setNormalised(i, n);
        seen_[i] = n;
        dirty_[i] = true;
    }
    // a voice parameter written by a touch: its mirror follows at once when the voice is focused
    // (syncMirrors only sees changes that it did not write itself)
    void setVoiceN(int v, int f, float n)
    {
        showN(vp(v, f), n);
        if (v == focus()) showN(mp(f), n);
    }
    void setVoice(int v, int f, float plain) { setVoiceN(v, f, param(vp(v, f)).toNormalised(plain)); }
    // the voice's Speed (VARI) or Pitch (STRETCH) and its mirror; same normalised scale for the knob
    int speedSlot(int v) const { return getInt(sStretch(v)) == 1 ? sPitch(v) : vp(v, fSpeed); }
    void setSpeedSlot(int v, float n) { showN(speedSlot(v), n); if (v == focus()) showN(mp(fSpeed), mirN(mp(fSpeed), speedSlot(v), n)); }
    // a voice value (normalised) as its mirror shows it, and back: the same plain value (the Speed mirror has the Speed
    // range with its stop zone; in STRETCH it drives Pitch, -2400..+2400 c)
    float mirN(int m, int vpi, float vn) const
    {
        const mpc::Param &a = param(m), &b = param(vpi);
        if (m != mp(fSpeed) || (a.min == b.min && a.max == b.max)) return vn;   // other pairs share the knob position on purpose
        return a.toNormalised(std::max(a.min, std::min(a.max, b.toPlain(vn))));
    }
    float voiceN(int m, int vpi, float mn) const
    {
        const mpc::Param &a = param(m), &b = param(vpi);
        if (m != mp(fSpeed) || (a.min == b.min && a.max == b.max)) return mn;
        return b.toNormalised(std::max(b.min, std::min(b.max, a.toPlain(mn))));
    }
    void setTimeN(int v, float n) { showN(sTime(v), n); if (v == focus()) showN(kFTime, n); }
    // Reports to the host per pass: everything except the waveform columns, then at most kWaveReports columns
    // (rotating). Precaution after percSeq 1.0.0 (crackles with 51-252 reports per action; not proven to be the
    // cause): a full waveform redraw is spread over a few passes.
    static constexpr int kWaveReports = 60;
    // Measured on the MPC One G2 (gestureSeq, 2026-12-06): each report costs the MPC's real-time audio thread about
    // 70 us, so a burst in one pass nearly empties its audio buffer (clicks). All reports now trickle: a pass every
    // kNotifyMs with at most kMaxNotify reports (about 600 per second); the limits above stay as upper bounds.
    static constexpr int kNotifyMs = 10, kMaxNotify = 6;
    int otherCursor_ = 0;
    int waveCursor_ = 0;
    static constexpr int kEnvReports = 90;   // envelope columns per pass (all 4 voices together), same precaution
    // the envelope picture of AMP ENV (e 0) / PAN ENV (e 1) per voice: level 0..kEnvLevels-1 per column (display thread)
    unsigned char vCol_[2][kVoices][kEnvCols] = {};
public:
    int vCol(int e, int v, int c) const { return vCol_[e][v][c]; }   // tests
private:
    static bool isEnvCol(int i)
    {
        for (int e = 0; e < 2; ++e) if (i >= mCol(e, 0) && i < mCol(e, 0) + kEnvCols) return true;
        return false;
    }
    int colReports_ = 0, maxColReports_ = 0, otherReports_ = 0, maxOtherReports_ = 0;   // column pictures reported in one pass (tests: the burst size)
    static bool isColumn(int i) { return (i >= kWave0 && i < kWave0 + kCols) || isEnvCol(i) || (i >= kModC0 && i < kModV0 && (i - kModC0) % kQCanvas >= 3) || (i >= kLfoCol0 && i < kLfoPolM0); }
    // the page shown (1 PLAY, 2 VOICE, 3 AMP ENV, 4 PAN ENV, 5-8 LFO 1 / LFO 2 / ENV 1 / ENV 2, 9-12 FX 1-4, 13 SETUP,
    // 14 LEARN; 0 = not known yet): the column pictures are computed only while their page is shown
    static constexpr int kPages = 15;   // 14 tabs + REC (probe 15)
    std::atomic<int> page_{0};
    bool shown(int pg) const { const int p = page_.load(std::memory_order_relaxed); return p == 0 || p == pg; }
    void notifyH(int i)
    {
#ifdef DL_MEASURE
        ++mNotPass_; ++mNotSec_;
#endif
        notifyHostParameterChanged(i);
    }
    void flush()
    {
#ifdef DL_MEASURE
        mNotPassMax_ = std::max(mNotPassMax_, mNotPass_); mNotPass_ = 0;
#endif
        colReports_ = 0; maxOtherReports_ = std::max(maxOtherReports_, otherReports_); otherReports_ = 0;
        // one budget for the whole pass (kMaxNotify): the other values first (round robin), then the columns
        int budget = kMaxNotify;
        for (int k = 0, i = otherCursor_; k < kNumParams && budget > 0; ++k, i = (i + 1) % kNumParams)
            if (dirty_[i] && !isColumn(i)) { dirty_[i] = false; notifyH(i); ++otherReports_; --budget; otherCursor_ = (i + 1) % kNumParams; }
        int sent = 0;
        for (int k = 0; k < kCols && sent < std::min(kWaveReports, budget); ++k)
        {
            const int i = kWave0 + (waveCursor_ + k) % kCols;
            if (dirty_[i]) { dirty_[i] = false; notifyH(i); ++sent; waveCursor_ = (i - kWave0 + 1) % kCols; }
        }
        colReports_ += sent;
        budget -= sent;
        sent = 0;
        // the shown envelope columns (AMP ENV / PAN ENV, MOD ENV 1 / 2, the LFO pictures), within kEnvReports per pass
        for (int k = 0; k < 4 * kEnvCols + 2 * kLfoCols && sent < std::min(kEnvReports, budget); ++k)
        {
            const int i = k < 2 * kEnvCols ? mCol(k / kEnvCols, k % kEnvCols) : k < 4 * kEnvCols ? qcCol((k - 2 * kEnvCols) / kEnvCols, k % kEnvCols)
                                                                                                    : kLfoCol0 + (k - 4 * kEnvCols);
            if (dirty_[i]) { dirty_[i] = false; notifyH(i); ++sent; }
        }
        colReports_ += sent;
        maxColReports_ = std::max(maxColReports_, colReports_);
    }

    // mirrors <-> the focused voice
    int mirFocus_ = -1;
    // RATE / TIME knob: 0..1 -> rate step 0..6 (Loop) or time 0.05..30 s log (Free)
    static int rtRate(float n) { return std::max(0, std::min(6, (int)std::lround(n * 6.0f))); }
    static float rtTime(float n) { return 0.05f * std::pow(600.0f, std::max(0.0f, std::min(1.0f, n))); }
    float rtSeen_[2][kVoices] = {}, rtSrcSeen_[2][kVoices] = {}; int rtSyncSeen_[2][kVoices] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    void syncRateTime()
    {
        for (int e = 0; e < 2; ++e)
            for (int v = 0; v < kVoices; ++v)
            {
                const int q = kRT0 + e * kVoices + v, sy = getInt(gSync(e, v));
                const int src = sy == 0 ? gRate(e, v) : gTime(e, v);
                const float qn = getNormalised(q), sn = getNormalised(src);
                if (sy != rtSyncSeen_[e][v]) { rtSyncSeen_[e][v] = sy; rtSrcSeen_[e][v] = -1; }
                if (qn != rtSeen_[e][v] && rtSrcSeen_[e][v] >= 0)   // the knob was turned
                {
                    rtSeen_[e][v] = qn;
                    if (sy == 0) show(gRate(e, v), (float)rtRate(qn)); else show(gTime(e, v), rtTime(qn));
                    rtSrcSeen_[e][v] = getNormalised(src);
                }
                else if (sn != rtSrcSeen_[e][v])   // Rate / Time changed elsewhere (pads, automation): the knob follows
                {
                    rtSrcSeen_[e][v] = sn;
                    const float nq = sy == 0 ? getInt(gRate(e, v)) / 6.0f : std::log(get(gTime(e, v)) / 0.05f) / std::log(600.0f);
                    showN(q, std::max(0.0f, std::min(1.0f, nq)));
                    rtSeen_[e][v] = getNormalised(q);
                }
            }
    }
    // ---- gesture recorder: pads 5-8. Hold = record the circle (pan, level) every 10 ms, whole hold,
    // max 60 s; release = loop playback; double tap (two presses within 350 ms) = clear. Saved in the project.
    static constexpr int kGestEv = 64, kGestMax = 6000;   // 60 s at 10 ms
    static constexpr double kGestStep = 10.0, kDoubleTap = 350.0;
    int8_t gestEv_[kGestEv] = {};
    std::atomic<uint32_t> gestW_{0};
    uint32_t gestR_ = 0;
    // state 0 off, 1 rec, 2 play; x, y = pan, level; sp = speed (speed changes are part of a gesture;
    // hasSpeed = it changed during the recording, so only then does playback drive Speed)
    // tm = Time (recorded too; hasTime = it changed). sp = the voice's Speed, or Pitch in STRETCH
    struct Gesture { int state = 0; std::vector<float> x, y, sp, tm; bool hasSpeed = false, hasTime = false; double t0 = 0, lastPress = -1e9; };
    Gesture gest_[kVoices];
    std::mutex gestM_;   // the data (worker writes, state save reads)
    // display = false for 300 ms after a state LOAD: the pads run, the G1-G4 State display waits (it would overwrite the
    // value being restored; host_sim round trip, 2026-11-29). A save does not hold it.
    void gesturePass(bool display = true)
    {
        const double now = nowMs();
        const uint32_t w = gestW_.load(std::memory_order_acquire);
        for (; gestR_ != w; ++gestR_)
        {
            const int e = gestEv_[gestR_ & (kGestEv - 1)];
            const int v = std::abs(e) - 1;
            Gesture& g = gest_[v];
            if (e > 0)   // press
            {
                std::lock_guard<std::mutex> l(gestM_);
                if (now - g.lastPress < kDoubleTap) { g.state = 0; g.x.clear(); g.y.clear(); g.sp.clear(); g.tm.clear(); g.lastPress = -1e9; }   // clear
                else { g.state = 1; g.x.clear(); g.y.clear(); g.sp.clear(); g.tm.clear(); g.t0 = now; g.lastPress = now; }
            }
            else if (g.state == 1)   // release while recording: play it back (a gesture needs 2 points or more)
            {
                std::lock_guard<std::mutex> l(gestM_);
                g.state = g.x.size() >= 2 ? 2 : 0;
                g.hasSpeed = false;
                for (float v2 : g.sp) if (std::fabs(v2 - g.sp.front()) > 1e-6f) { g.hasSpeed = true; break; }
                g.hasTime = false;
                for (float v2 : g.tm) if (std::fabs(v2 - g.tm.front()) > 1e-6f) { g.hasTime = true; break; }
                g.t0 = now;
            }
        }
        for (int v = 0; v < kVoices; ++v)
        {
            Gesture& g = gest_[v];
            if (g.state == 1)
            {
                // record on a fixed 10 ms grid (fill gaps with the current position), up to 60 s
                const size_t want = std::min((size_t)kGestMax, (size_t)((now - g.t0) / kGestStep) + 1);
                std::lock_guard<std::mutex> l(gestM_);
                while (g.x.size() < want)
                {
                    g.x.push_back(getNormalised(vp(v, fPan))); g.y.push_back(getNormalised(vp(v, fLevel)));
                    g.sp.push_back(getNormalised(speedSlot(v)));
                    g.tm.push_back(getNormalised(sTime(v)));
                }
            }
            else if (g.state == 2 && g.x.size() >= 2)
            {
                const double pos = std::fmod((now - g.t0) / kGestStep, (double)g.x.size());
                const size_t i0 = (size_t)pos, i1 = (i0 + 1) % g.x.size();
                const float f = (float)(pos - (double)i0);
                setVoiceN(v, fPan, g.x[i0] + (g.x[i1] - g.x[i0]) * f);
                setVoiceN(v, fLevel, g.y[i0] + (g.y[i1] - g.y[i0]) * f);
                if (g.hasSpeed && g.sp.size() == g.x.size()) setSpeedSlot(v, g.sp[i0] + (g.sp[i1] - g.sp[i0]) * f);
                if (g.hasTime && g.tm.size() == g.x.size()) setTimeN(v, g.tm[i0] + (g.tm[i1] - g.tm[i0]) * f);
            }
            if (display) show(kGState0 + v, (float)g.state);
            gestMask_[v].store(g.state == 2 ? (1 | (g.hasSpeed ? 2 : 0) | (g.hasTime ? 4 : 0)) : 0, std::memory_order_relaxed);
        }
    }
    int learnStep_ = 0;
    bool wasLearning_ = false;
    void learnPass()
    {
        const bool on = getInt(kLearn) == 1;
        if (on && !wasLearning_) { learnStep_ = 0; learnNote_.store(0); }
        wasLearning_ = on;
        if (!on) return;
        const int n = learnNote_.exchange(0);
        if (n <= 0) return;
        // LEARN takes 16 pads: voice pads, gesture pads, envelope trigger pads (row 3), Freeze pads (row 4)
        const int rows[4] = {kNote0, kGNote0, kENote0, kFNote0};
        show(rows[learnStep_ / kVoices] + learnStep_ % kVoices, (float)(n - 1));
        show(kFocus, (float)(learnStep_ % kVoices));   // the voice being learned has the focus (ring)
        if (++learnStep_ >= 4 * kVoices) { learnStep_ = 0; show(kLearn, 0.0f); wasLearning_ = false; }
    }
    void syncMirrors()
    {
        const int pf = padFocus_.exchange(0);
        if (pf > 0) show(kFocus, (float)(pf - 1));
        const int f = focus();
        // Stretch: the Speed mirror drives Speed (VARI) or Pitch (STRETCH: +-2400 c on the same knob
        // travel, so the normalised values are the same); Stretch and Time have their own mirrors
        const int mode = getInt(sStretch(f));
        const bool modeChanged = mode != mirMode_;
        // AMP ENV / PAN ENV: the knobs and switches of the focused voice's envelopes
        int pm[kPairsMax], pv[kPairsMax];   // + MSEG 1-2 (user 2026-12-13)
        int np = 0;
        for (int k = 0; k < kVF; ++k) { pm[np] = mp(k); pv[np++] = (k == fSpeed && mode == 1) ? sPitch(f) : vp(f, k); }
        pm[np] = kFStretch; pv[np++] = sStretch(f);
        pm[np] = kFTime; pv[np++] = sTime(f);
        for (int e = 0; e < 2; ++e)
        {
            pm[np] = mRate(e); pv[np++] = gRate(e, f);
            pm[np] = mSync(e); pv[np++] = gSync(e, f);
            pm[np] = mTime(e); pv[np++] = gTime(e, f);
            pm[np] = mRT(e); pv[np++] = kRT0 + e * kVoices + f;
            pm[np] = mClear(e); pv[np++] = kClear0 + e * kVoices + f;
        }
        pm[np] = kMAtt; pv[np++] = kAtt0 + f;
        pm[np] = kMRel; pv[np++] = kRel0 + f;
        for (int k = 0; k < kFXF; ++k) { pm[np] = xm(k); pv[np++] = xv(f, k); }   // effects
        // resonator: the Reso Width knob drives Width (Stereo) or Balance (Mono), as Speed / Pitch
        const int rout = getInt(rv(f, rOut));
        const bool routChanged = rout != mirROut_;
        const int kWidthPair = np + rWidth;
        for (int k = 0; k < kRF; ++k) { pm[np] = rm(k); pv[np++] = (k == rWidth && rout == 1) ? rv(f, rBal) : rv(f, k); }
        for (int k = 0; k < kBF; ++k) { pm[np] = bm(k); pv[np++] = bv(f, k); }   // Beads
        // MOD: the Rate (LFO) / Time (ENV) knob drives the rate / time, or the division with Sync On (as Width / Bal)
        int syncPair[8];
        bool syncChanged[8];
        for (int k = 0; k < 2; ++k)
        {
            const int sy = getInt(lv(f, k, lSync));
            syncChanged[k] = sy != mirSync_[k]; mirSync_[k] = sy; syncPair[k] = np + lRate;
            // 0.5.0: the PW fader drives the shape's own value (PW, CHAOS ...); a shape without one: paired with itself
            // (the fader stays at 0 and does nothing). A new shape: the fader is put on the new value, the name line
            // is re-read, and a pick closes the SHAPE pop-up.
            const int sh = getInt(lv(f, k, lShape)), spi = spParamOf(f, k, sh);
            syncChanged[4 + k] = sh != mirShape_[k] || f != mirFocus_; syncPair[4 + k] = np + lPW;
            if (sh != mirShape_[k])
            {
                if (mirShape_[k] >= 0 && f == mirFocus_ && getInt(kShapeList) == 1) show(kShapeList, 0.0f);
                mirShape_[k] = sh;
            }
            if (syncChanged[4 + k]) bump(kSPName0 + k);
            for (int q = 0; q < kLF; ++q)
            {
                pm[np] = lm(k, q);
                pv[np++] = (q == lRate && sy == 1) ? lv(f, k, lDiv) : q == lPW ? (spi >= 0 ? spi : lm(k, lPW)) : lv(f, k, q);
            }
        }
        for (int k = 0; k < 2; ++k)   // the drawn points are shown by the display pass, not paired
        {
            const int sy = getInt(qv(f, k, qSync));
            syncChanged[2 + k] = sy != mirSync_[2 + k]; mirSync_[2 + k] = sy; syncPair[2 + k] = np + qTime;
            for (int q = 0; q < qCount; ++q) { pm[np] = qm(k, q); pv[np++] = (q == qTime && sy == 1) ? qv(f, k, qDiv) : qv(f, k, q); }
        }
        for (int k = 0; k < 2; ++k)   // MSEG 1-2 (user 2026-12-13): the Time knob drives the time, or the division with Sync On
        {
            const int sy = getInt(msv(f, k, wSync));
            syncChanged[6 + k] = sy != mirSync_[4 + k]; mirSync_[4 + k] = sy; syncPair[6 + k] = np + wTime;
            for (int q = 0; q < kSF; ++q) { pm[np] = msm(k, q); pv[np++] = (q == wTime && sy == 1) ? msv(f, k, wDiv) : msv(f, k, q); }
        }
        for (int k = 0; k < 2; ++k) { pm[np] = kLfoPolM0 + k; pv[np++] = kLfoPolV0 + f * 2 + k; }   // LFO Polarity
        for (int k = cMode; k < kCF; ++k) { pm[np] = cm(k); pv[np++] = cv(f, k); }   // REC page
        for (int k = 0; k < 2; ++k) { pm[np] = kMonM0 + k; pv[np++] = kMonV0 + f * 2 + k; }   // MONITOR
        for (int k = 0; k < 2; ++k) { pm[np] = kQPolM0 + k; pv[np++] = kQPolV0 + f * 2 + k; }   // MOD ENV polarity
        for (int s = 0; s < 6; ++s) { pm[np] = kRunM0 + s; pv[np++] = kRunV0 + f * 6 + s; }      // RUN (user 2026-12-13)
        auto syncForced = [&](int k) { for (int q = 0; q < 8; ++q) if (k == syncPair[q] && syncChanged[q]) return true; return false; };
        for (int k = 0; k < np; ++k)
        {
            const int m = pm[k];
            const int vpi = pv[k];
            if (vpi == m) { if (getNormalised(m) != 0.0f) showN(m, 0.0f); seen_[m] = getNormalised(m); continue; }   // no partner: rests at 0
            const float mn = getNormalised(m), vn = getNormalised(vpi);
            // the knobs show the value with the modulation; a turn sets the centre (the voice's own value)
            if (f != mirFocus_ || (k == fSpeed && modeChanged) || (k == kWidthPair && routChanged) || syncForced(k))
            {
                showN(m, mirN(m, vpi, gdN(vpi))); seen_[vpi] = vn;
                // another voice: report the mirror also when its value is the same, so its text follows (the Sample name,
                // a Length in seconds of another sample; user 2026-12-15: SAMPLE kept the first voice's name)
                if (f != mirFocus_) dirty_[m] = true;
                continue;
            }
            // a reset glide on this value (the glide finishes first): the knob is put back
            const bool gl = (m == mp(fSpeed) && gliding(mode == 1 ? 1 : 0, f)) || (m == kFTime && gliding(2, f));
            if (gl) { const float t = mirN(m, vpi, vn); if (mn != t) showN(m, t); seen_[m] = getNormalised(m); seen_[vpi] = vn; continue; }
            // REC: BUF LEN and INPUT do not change while the voice records (the knob goes back)
            if (mn != seen_[m] && (m == cm(cBuf) || m == cm(cIn)) && recLocked(f)) { showN(m, vn); seen_[m] = getNormalised(m); continue; }
            if (mn != seen_[m] && (m == mp(fStart) || m == mp(fLen)) && get(kZoom) > 1.0f)
            {   // Start / Length with the waveform zoomed in: a turn moves 1 / Zoom as far (the step matches the view); the knob then
                // shows the voice's value again, so the next step goes on from there
                const float c = std::max(0.0f, std::min(1.0f, vn + (mn - seen_[m]) / get(kZoom)));
                if (vn != c) showN(vpi, c);
                showN(m, mirN(m, vpi, gdN(vpi) + (c - vn)));
                seen_[m] = getNormalised(m); seen_[vpi] = getNormalised(vpi);
                continue;
            }
            if (mn != seen_[m]) { seen_[m] = mn; const float c = std::max(0.0f, std::min(1.0f, voiceN(m, vpi, mn) - dOffOf(vpi))); if (vn != c) showN(vpi, c); }   // turned
            else if (vn != seen_[vpi]) { seen_[vpi] = vn; showN(m, mirN(m, vpi, gdN(vpi))); }   // the voice changed (automation)
        }
        for (int k = 0; k < np; ++k) { pm_[k] = pm[k]; pv_[k] = pv[k]; }
        np_ = np;
        mirFocus_ = f;
        mirMode_ = mode;
        mirROut_ = rout;
    }
    int mirMode_ = -1;
    int mirSync_[6] = {-1, -1, -1, -1, -1, -1};
    int mirShape_[2] = {-1, -1};   // the shape of the focused voice's LFO 1 / 2 the PW fader was paired for
    static constexpr int kPairsMax = kVF + 2 + 12 + kFXF + kRF + kBF + 2 * kLF + 2 * qCount + 2 * kSF + 2 + 6 + 2 + 2 + 6;   // as syncMirrors (+ MSEG 1-2, + RUN)
    int pm_[kPairsMax] = {}, pv_[kPairsMax] = {}, np_ = 0;
    int lfoDrawn_[2] = {-1, -1};          // LFO picture: the drawn voice x shape (-1 = redraw)
    float lfoDrawC_[2] = {0, 0}, lfoDrawPw_[2] = {0, 0}, lfoDrawPh_[2] = {0, 0};
    int lfoCursor_[2] = {-1, -1};
    // 15 per second: the modulated values on the pages (focused voice), the PLAY markers, header and the modulated
    // circles, and the LFO pictures (the knob values move with MOD, as the MPC's own LFOs)
    void modDisplayPass()
    {
        const int f = focus();
        for (int k = 0; k < np_; ++k)
            if (destOf_[pv_[k]] >= 0)
            {
                const float t = mirN(pm_[k], pv_[k], gdN(pv_[k]));
                if (getNormalised(pm_[k]) != t) showN(pm_[k], t);
            }
        for (int v = 0; v < kVoices; ++v)
            if (dOffOf(vp(v, fPan)) != 0.0f || dOffOf(vp(v, fLevel)) != 0.0f) { showN(kFPan0 + v, gdN(vp(v, fPan))); showN(kFLvl0 + v, gdN(vp(v, fLevel))); }
        {   // PLAY header text and loop markers (the waveform view stays on the knob loop)
            const std::string h = headerText(f);
            if (h != lastHdr_) { lastHdr_ = h; bump(kHdrSpd); }
            const Sample* sm; double v0, v1, a, b;
            bool rg = false;
            if (view(sm, v0, v1, a, b))
            {
                loopFrames(f, *sm, a, b, 2);
                const double w = v1 - v0;
                if (rollingOf(f, *sm))   // ROLLING: the region bar under the waveform (the ring view does not move)
                {
                    rg = true;
                    const double Lb = sm->len(), ra = ringIdx(a, Lb) / Lb, rb = ringIdx(b, Lb) / Lb;
                    show(kRgA, (float)ra); show(kRgB, (float)(rb <= 0.0 ? 1.0 : rb)); show(kRgWrap, rb > 0.0 && rb < ra ? 1.0f : 0.0f);
                }
                else
                {
                    show(kMkStart, (float)std::max(0.0, std::min(1.0, (a - v0) / w)));
                    show(kMkEnd, (float)std::max(0.0, std::min(1.0, (b - v0) / w)));
                }
            }
            show(kRgShow, rg ? 1.0f : 0.0f);
        }
        // LFO pictures: the periodic shapes over 2 s (Sync: 1 bar); noise and chaotic shapes are drawn as they run (a sweep). Unipolar: from the
        // bottom line (frames kVoices * kLfoLevels and up)
        for (int k = 0; k < 2; ++k)
        {
            if (!shown(5 + k)) { lfoDrawn_[k] = -1; lfoCursor_[k] = -1; continue; }   // drawn again when its page opens
            const bool on = getInt(lv(f, k, lOn)) == 1;
            const int sh = getInt(lv(f, k, lShape));
            const bool uni = getInt(kLfoPolV0 + f * 2 + k) == 1;
            const bool sync = getInt(lv(f, k, lSync)) == 1;
            const double bpmV = std::max(1.0, bpm_.load()), win = sync ? barBeats_.load() * 60.0 / bpmV : 2.0;
            // Off: the rate it would run at (Sync: the division, as computeMod; it was the free RATE, so the picture moved with the tempo)
            const float hz = on ? lfoHz_[f][k].load()
                                : sync ? (float)(bpmV / 60.0 / dmod::divBeats((int)std::lround(getNormalised(lv(f, k, lDiv)) * (dmod::kDivs - 1)), barBeats_.load())) : (float)get(lv(f, k, lRate));
            const int spi = spParamOf(f, k, sh);
            const float pw = on ? lfoPw_[f][k].load() : spi >= 0 ? getNormalised(spi) : 0.0f;   // SHAPE PARAM 0..1
            const float phOff = get(lv(f, k, lPhase)) / 360.0f;
            const float C = (float)(hz * win);
            const int base = (uni ? kVoices : 0) * kLfoLevels + f * kLfoLevels;
            auto lvl = [&](float x) { x = std::max(-1.0f, std::min(1.0f, x)); return (int)std::lround((x + 1.0f) * 0.5f * (kLfoLevels - 1)); };
            if (dmod::periodic(sh))
            {
                const int id = (uni ? 1000 : 0) + f * 32 + sh;
                if (id != lfoDrawn_[k] || std::fabs(C - lfoDrawC_[k]) > 0.02f * std::max(0.05f, lfoDrawC_[k]) || pw != lfoDrawPw_[k] || phOff != lfoDrawPh_[k])
                {
                    lfoDrawn_[k] = id; lfoDrawC_[k] = C; lfoDrawPw_[k] = pw; lfoDrawPh_[k] = phOff;
                    for (int c = 0; c < kLfoCols; ++c)
                    {
                        mshape::Core at;   // the periodic shapes depend on the phase only
                        const double x = (c + 0.5) / kLfoCols * C;
                        at.ph = x - std::floor(x);
                        show(kLfoCol0 + k * kLfoCols + c, (float)(base + lvl(at.value(sh, phOff, pw))));
                    }
                }
            }
            else
            {
                lfoDrawn_[k] = -1;
                const double t = nowMs() * 0.001 / win;
                const float x = (float)(t - std::floor(t));
                const int cur = std::min(kLfoCols - 1, (int)(x * kLfoCols));
                float val = on ? lfoVal_[f][k].load() : 0.0f;
                if (uni) val = val * 2.0f - 1.0f;   // the published value is 0..1 in Unipolar
                if (lfoCursor_[k] < 0) lfoCursor_[k] = cur;
                for (int c = lfoCursor_[k]; c != cur; c = (c + 1) % kLfoCols) show(kLfoCol0 + k * kLfoCols + c, (float)(base + lvl(val)));
                show(kLfoCol0 + k * kLfoCols + cur, (float)(base + lvl(val)));
                lfoCursor_[k] = cur;
    }
        }
    }

    // ---- MOD (audio thread; computed once per audio block for each voice with a source On) ----
    // env / trig 0-1: MOD ENV 1-2, 2-3: MSEG 1-2
    struct ModRt { mshape::Core lfo[2]; dmod::Env env[4]; bool trig[4] = {}; float mute[3] = {1.0f, 1.0f, 1.0f}; bool any = false; };
    ModRt mod_[kVoices];
    float modOff_[kVoices][dmod::kDests] = {};   // normalised offset of each destination for this block
    int16_t destOf_[kNumParams];                 // parameter -> voice x kDests + destination, or -1 (constructor)
    bool wasPlaying_ = false;
    double lastPpq_ = -1.0;
    std::atomic<int> gestMask_[kVoices] = {};    // worker -> audio: a playing gesture's parameters (1 pan / level, 2 Speed / Pitch, 4 Time)
    std::atomic<float> modEnvPh_[kVoices][2] = {};   // display: MOD ENV positions
    // MSEG 1-2 (user 2026-12-13): the marks per voice; the worker writes msStore_ and publishes a copy (3 buffers, as
    // driftMod's envelope points); the audio thread reads msBuf_[msPub_]
    mseg::Marks msStore_[kVoices][2];
    std::mutex msM_;                       // msStore_ (worker edits, state save / load)
    std::atomic<bool> msRedraw_{false};    // a project load: the editor shows the new marks
    mseg::Marks msBuf_[3][kVoices][2];
    std::atomic<int> msPub_{0}, msUse_{0};
    std::atomic<float> msPh_[kVoices][2] = {};
    std::atomic<bool> msRun_[kVoices][2] = {};
    void msPublish()
    {
        const int pub = msPub_.load(), use = msUse_.load();
        int b = 0;
        while (b == pub || b == use) ++b;
        for (int v = 0; v < kVoices; ++v) for (int k = 0; k < 2; ++k) msBuf_[b][v][k] = msStore_[v][k];
        msPub_.store(b, std::memory_order_release);
    }
    std::atomic<bool> modEnvRun_[kVoices][2] = {};   // pads: a MOD envelope runs (LOOP: always while On; ONCE: after a trigger)
    std::atomic<float> dOff_[kVoices][dmod::kDests] = {};   // display: the offsets of the last block (audio -> worker)
    std::atomic<double> lfoCyc_[kVoices][2] = {};    // display: LFO cycles run, modulated rate (Hz), PW, value
    std::atomic<float> lfoHz_[kVoices][2] = {}, lfoPw_[kVoices][2] = {}, lfoVal_[kVoices][2] = {};   // value: after Polarity
    std::atomic<double> bpm_{120.0}, barBeats_{4.0};
    // a parameter's plain value with the voice's modulation (audio thread only; the pages show the knob value)
    float gm(int i) const
    {
        const int d = destOf_[i];
        if (d < 0) return get(i);
        const float o = modOff_[d / dmod::kDests][d % dmod::kDests];
        if (o == 0.0f) return get(i);
        return param(i).toPlain(std::max(0.0f, std::min(1.0f, getNormalised(i) + o)));
    }
    // worker: a parameter's offset / plain value with the last block's modulation (display)
    float dOffOf(int i) const
    {
        const int d = destOf_[i];
        return d < 0 ? 0.0f : dOff_[d / dmod::kDests][d % dmod::kDests].load(std::memory_order_relaxed);
    }
    float gdN(int i) const { return std::max(0.0f, std::min(1.0f, getNormalised(i) + dOffOf(i))); }
    float gd(int i) const { return param(i).toPlain(gdN(i)); }
    // playing: the MPC plays. RUN decides (user 2026-12-14; SYNC plays no part): with RUN PLAY a source waits while the
    // MPC is stopped and gives 0 (no modulation): an LFO waits at PHASE (random, noise and chaos shapes continue on Play),
    // a LOOP envelope / MSEG at its start. A ONCE envelope / MSEG runs on a hit also while stopped
    void computeMod(int v, int n, double bpm, double barBeats, bool resetEvt, bool playing)
    {
        ModRt& m = mod_[v];
        bool on[dmod::kSources];
        bool anyOn = false;
        for (int s2 = 0; s2 < dmod::kSources; ++s2) { on[s2] = getInt(srcOn(v, s2)) == 1; anyOn = anyOn || on[s2]; }
        if (!anyOn)   // no MOD source On: nothing to compute
        {
            if (m.any) { for (float& o : modOff_[v]) o = 0.0f; for (auto& o : dOff_[v]) o.store(0.0f, std::memory_order_relaxed); m.any = false; }
            for (bool& t : m.trig) t = false;
            return;
        }
        const float* prev = modOff_[v];   // modulation of rates, times and amounts: the previous block's values
        auto modN = [&](int idx, int d) { return std::max(0.0f, std::min(1.0f, getNormalised(idx) + prev[d])); };
        const double dt = (double)n / sr_;
        float val[dmod::kSources] = {};
        for (int k = 0; k < 2; ++k)
        {
            if (!on[k]) continue;
            double hz;
            if (getInt(lv(v, k, lSync)) == 1)
            {
                const int di = (int)std::lround(modN(lv(v, k, lDiv), dmod::kDestRate0 + k) * (dmod::kDivs - 1));
                hz = bpm / 60.0 / dmod::divBeats(di, barBeats);
            }
            else hz = param(lv(v, k, lRate)).toPlain(modN(lv(v, k, lRate), dmod::kDestRate0 + k));
            if (resetEvt && getInt(lv(v, k, lReset)) == 1) m.lfo[k].ph = 0.0;   // the phase only: noise and chaos go on (never repeat)
            const int sh = getInt(lv(v, k, lShape)), spi = spParamOf(v, k, sh);
            const float pw = spi >= 0 ? modN(spi, dmod::kDestPW0 + k) : 0.0f;   // SHAPE PARAM 0..1 (Square: PW 5-95 %)
            const bool wait = !playing && getInt(kRunV0 + v * 6 + k) == 1;   // RUN PLAY (RUN decides, user 2026-12-14)
            if (wait)   // RUN PLAY, stopped: 0, no modulation (user 2026-12-14); a periodic shape waits at PHASE and starts there on Play
            {
                if (dmod::periodic(sh)) m.lfo[k].resetPhase();
                val[k] = 0.0f;
            }
            else
            {
                m.lfo[k].advance(hz * dt, sh, pw);
                val[k] = m.lfo[k].value(sh, get(lv(v, k, lPhase)) / 360.0f, pw);
                if (getInt(kLfoPolV0 + v * 2 + k) == 1) val[k] = (val[k] + 1.0f) * 0.5f;   // Unipolar: 0..+1
            }
            lfoCyc_[v][k].store(m.lfo[k].cycles, std::memory_order_relaxed); lfoHz_[v][k].store((float)hz, std::memory_order_relaxed);
            lfoPw_[v][k].store(pw, std::memory_order_relaxed); lfoVal_[v][k].store(val[k], std::memory_order_relaxed);
        }
        for (int k = 0; k < 2; ++k)
        {
            if (!on[2 + k]) { m.trig[k] = false; modEnvRun_[v][k].store(false, std::memory_order_relaxed); continue; }
            double secs;
            if (getInt(qv(v, k, qSync)) == 1)
            {
                const int di = (int)std::lround(modN(qv(v, k, qDiv), dmod::kDestTime0 + k) * (dmod::kDivs - 1));
                secs = dmod::divBeats(di, barBeats) * 60.0 / bpm;
            }
            else secs = param(qv(v, k, qTime)).toPlain(modN(qv(v, k, qTime), dmod::kDestTime0 + k));
            const bool loop = getInt(qv(v, k, qMode)) == 1;
            if (m.trig[k] && !loop) m.env[k].trigger();
            m.trig[k] = false;
            const bool qWait = loop && !playing && getInt(kRunV0 + v * 6 + 2 + k) == 1;   // RUN PLAY: a LOOP waits for Play
            if (qWait) m.env[k].ph = 0.0;
            else m.env[k].advance(dt / std::max(1e-3, secs), loop);
            const int np = std::max(2, std::min(kEnvPts, getInt(qv(v, k, qCount))));
            float x[kEnvPts], y[kEnvPts];
            for (int q = 0; q < np; ++q) { x[q] = get(qv(v, k, qX0 + q)); y[q] = get(qv(v, k, qY0 + q)); }
            val[2 + k] = dmod::envAt(np, x, y, (float)m.env[k].ph);
            if (getInt(kQPolV0 + v * 2 + k) == 0) val[2 + k] = (val[2 + k] - 0.5f) * 2.0f;   // Bipolar: centre = no change, -1..+1
            if (qWait) val[2 + k] = 0.0f;   // a waiting LOOP gives 0, no modulation (user 2026-12-14)
            modEnvPh_[v][k].store((float)m.env[k].ph, std::memory_order_relaxed);
            modEnvRun_[v][k].store(loop || m.env[k].running, std::memory_order_relaxed);   // LOOP runs all the time
        }
        // MSEG 1-2 (user 2026-12-13): as the MOD ENVs, the marks in place of the drawn points
        {
            const int pub = msPub_.load(std::memory_order_acquire);
            msUse_.store(pub, std::memory_order_release);
            for (int k = 0; k < 2; ++k)
            {
                if (!on[4 + k]) { m.trig[2 + k] = false; msRun_[v][k].store(false, std::memory_order_relaxed); continue; }
                double secs;
                if (getInt(msv(v, k, wSync)) == 1)
                {
                    const int di = (int)std::lround(modN(msv(v, k, wDiv), dmod::kDestMsTime0 + k) * (dmod::kDivs - 1));
                    secs = dmod::divBeats(di, barBeats) * 60.0 / bpm;
                }
                else secs = param(msv(v, k, wTime)).toPlain(modN(msv(v, k, wTime), dmod::kDestMsTime0 + k));
                const bool loop = getInt(msv(v, k, wMode)) == 1;
                dmod::Env& e = m.env[2 + k];
                if (m.trig[2 + k] && !loop) e.trigger();
                m.trig[2 + k] = false;
                const bool wWait = loop && !playing && getInt(kRunV0 + v * 6 + 4 + k) == 1;   // RUN PLAY: a LOOP waits for Play
                if (wWait) e.ph = 0.0;
                else e.advance(dt / std::max(1e-3, secs), loop);
                float y = mseg::at(msBuf_[pub][v][k], e.ph);
                if (getInt(msv(v, k, wPol)) == 0) y = (y - 0.5f) * 2.0f;   // Bipolar: centre = no change, -1..+1
                if (wWait) y = 0.0f;   // a waiting LOOP gives 0, no modulation (user 2026-12-14)
                val[4 + k] = y;
                msPh_[v][k].store((float)e.ph, std::memory_order_relaxed);
                msRun_[v][k].store(loop || e.running, std::memory_order_relaxed);
            }
        }
        // a playing gesture sets the centre of Pan, Level, Speed and Time (as the finger did); MOD adds on top of it
        float off[dmod::kDests] = {};
        for (int s2 = 0; s2 < dmod::kSources; ++s2)
        {
            if (!on[s2]) continue;
            for (int j = 0; j < dmod::kSlots; ++j)
            {
                const int d = getInt(srcDest(v, s2, j));
                if (d <= 0 || d >= dmod::kDests || !dmod::allowed(s2, d)) continue;
                // Amount 100 % (user 2026-12-13): a UNIPOLAR source (0..+1) moves the destination over its full range;
                // a BIPOLAR source (-1..+1) over half the range each way (the full range around the centre)
                const bool uni = s2 < 2 ? getInt(kLfoPolV0 + v * 2 + s2) == 1 : s2 < 4 ? getInt(kQPolV0 + v * 2 + (s2 - 2)) == 1
                                                                                      : getInt(msv(v, s2 - 4, wPol)) == 1;
                const float amt = param(srcAmt(v, s2, j)).toPlain(modN(srcAmt(v, s2, j), dmod::amtDest(s2, j))) * (uni ? 0.01f : 0.005f);
                off[d] += val[s2] * amt;
            }
        }
        for (int d = 0; d < dmod::kDests; ++d) { modOff_[v][d] = off[d]; dOff_[v][d].store(off[d], std::memory_order_relaxed); }
        m.any = true;
    }
    int mirROut_ = -1;

    // ---- PLAY header reset buttons: 1x (VARI Speed), P 1x (STRETCH Pitch), T 1x (STRETCH Time) ----
    // A tap glides the focused voice's value back over 1 s: evenly in cents (Speed, Pitch), evenly per doubling
    // (Time; from Freeze evenly on the knob). Knob / header moves meanwhile are ignored (the glide finishes first).
    // The glide writes the voice parameters, so a running gesture recording takes it like any change.
    static constexpr double kGlideMs = 1000.0;
    struct Glide { int v = -1; double t0 = 0; float from = 0; };
    Glide glide_[3];   // 0 Speed, 1 Pitch, 2 Time
    static float knobOfTime(double t) { return t <= 1.0 ? (float)(0.5 * t) : (float)(0.5 + 0.5 * std::log(t) / std::log(4.0)); }
    bool gliding(int k, int v) const { return glide_[k].v == v; }
    void glideWrite(int k, int v, float plain)
    {
        const int pi = k == 0 ? vp(v, fSpeed) : k == 1 ? sPitch(v) : sTime(v);
        const float n = param(pi).toNormalised(plain);
        showN(pi, n);
        if (v != focus()) return;
        const bool str = getInt(sStretch(v)) == 1;
        if (k == 2) showN(kFTime, n);
        else if ((k == 1) == str) showN(mp(fSpeed), mirN(mp(fSpeed), pi, n));   // the Speed mirror shows Pitch in STRETCH
    }
    void glidePass()
    {
        const double now = nowMs();
        const int trig[3] = {kRstSpeed, kRstPitch, kRstTime};
        for (int k = 0; k < 3; ++k)
        {
            if (getInt(trig[k]) == 1)
            {
                show(trig[k], 0.0f);
                const int v = focus();
                glide_[k].v = v; glide_[k].t0 = now;
                glide_[k].from = k == 0 ? get(vp(v, fSpeed)) : k == 1 ? get(sPitch(v)) : get(sTime(v));
            }
            Glide& g = glide_[k];
            if (g.v < 0) continue;
            const float s = (float)std::min(1.0, (now - g.t0) / kGlideMs);
            float val;
            if (k < 2) val = g.from * (1.0f - s);
            else
            {
                const double t0 = timeOf(g.from);
                val = t0 <= 0.0 ? g.from + (0.5f - g.from) * s : knobOfTime(std::pow(t0, 1.0 - s));
            }
            if (s >= 1.0f) val = k < 2 ? 0.0f : 0.5f;
            glideWrite(k, g.v, val);
            if (s >= 1.0f) g.v = -1;
        }
        // the buttons light while the focused voice is at 1x / 0 c
        const int f = focus();
        show(kAt1Speed, std::fabs(get(vp(f, fSpeed))) < 0.05f ? 1.0f : 0.0f);
        show(kAt1Pitch, std::fabs(get(sPitch(f))) < 0.05f ? 1.0f : 0.0f);
        show(kAt1Time, std::fabs(timeOf(get(sTime(f))) - 1.0) < 1e-3 ? 1.0f : 0.0f);
    }

    // view of the focused voice's sample (frames): whole sample / zoomed around the loop
    bool view(const Sample*& s, double& v0, double& v1, double& a, double& b)
    {
        const int f = focus();
        s = sampleOf(f);
        if (!s) return false;
        loopFrames(f, *s, a, b, 0);
        if (rollingOf(f, *s)) { v0 = 0.0; v1 = s->len(); return true; }   // ROLLING: the whole ring, standing still
        if (viewFrozen_ && viewFrozenFor_ == s) { v0 = frozenV0_; v1 = frozenV1_; return true; }   // during a waveform drag
        const double z = std::max(1.0f, get(kZoom));
        const double w = s->len() / z;
        double c = (a + b) * 0.5;
        v0 = std::max(0.0, std::min(c - w * 0.5, s->len() - w));
        v1 = v0 + w;
        return true;
    }

    // ---- touch gestures ----
    struct Touch { bool down = false; float x = 0, y = 0; int target = -1; float ox = 0, oy = 0; double t0 = 0; float sx = 0, sy = 0; bool moved = false; int s0 = 0; };
    Touch ft_, wt_, lt_, et_[4][kVoices], mt_[4];
    int mtVoice_[4] = {0, 0, 0, 0};
    bool viewFrozen_ = false;
    const Sample* viewFrozenFor_ = nullptr;
    double frozenV0_ = 0, frozenV1_ = 1;

    // geometry shared with skin/make_skin.py (pixels)
    static constexpr float kFieldW = 1200, kFieldH = 380, kMarker = 64;   // field and marker size
    static constexpr float kWaveW = 1200;                                  // waveform width
    static constexpr float kListPitch = 46;                                // list row pitch
    static constexpr float kPadM = 16;   // the touch pads reach this far past the field / waveform edges, so a touch
                                         // at an edge never reads 0 (0, 0 means "finger up")

    void fieldTouch(float x, float y, bool down, bool pressed)
    {
        // x, y: 0..1 over the touch pad (which is the field). Markers: centre = (pan, level) mapped to the pad.
        // the circles as shown (with the modulation); a drag sets the centre so that the circle stays under the finger
        auto mx = [&](int v) { return getNormalised(kFPan0 + v) * (kFieldW - kMarker) + kMarker * 0.5f; };
        auto my = [&](int v) { return getNormalised(kFLvl0 + v) * (kFieldH - kMarker) + kMarker * 0.5f; };
        const float px = x * (kFieldW + 2 * kPadM) - kPadM, py = y * (kFieldH + 2 * kPadM) - kPadM;
        if (pressed)
        {
            int best = -1; float bd = 1e9f;
            for (int v = 0; v < kVoices; ++v)
            {
                const float d = std::hypot(px - mx(v), py - my(v));
                if (d < bd) { bd = d; best = v; }
            }
            ft_.target = bd <= kMarker ? best : -1;   // within one marker size of its centre
            if (ft_.target >= 0) { ft_.ox = px - mx(best); ft_.oy = py - my(best); show(kFocus, (float)best); }
            if (ft_.target >= 0 && gest_[best].state == 2) ft_.target = -1;   // a playing gesture: the tap selects, no drag
        }
        if (down && ft_.target >= 0)
        {
            const int v = ft_.target;
            const float cx = std::max(0.0f, std::min(1.0f, (px - ft_.ox - kMarker * 0.5f) / (kFieldW - kMarker)));
            const float cy = std::max(0.0f, std::min(1.0f, (py - ft_.oy - kMarker * 0.5f) / (kFieldH - kMarker)));
            setVoiceN(v, fPan, std::max(0.0f, std::min(1.0f, cx - dOffOf(vp(v, fPan)))));
            setVoiceN(v, fLevel, std::max(0.0f, std::min(1.0f, cy - dOffOf(vp(v, fLevel)))));
            showN(kFPan0 + v, cx); showN(kFLvl0 + v, cy);
        }
        if (!down) ft_.target = -1;
    }

    void waveTouch(float x, bool down, bool pressed)
    {
        const Sample* s; double v0, v1, a, b;
        if (!view(s, v0, v1, a, b)) return;
        if (rollingOf(focus(), *s)) return;   // ROLLING: no markers to drag (the region moves; Start / Length set it)
        const int f = focus();
        const double w = v1 - v0;
        const float px = std::max(0.0f, std::min(kWaveW, x * (kWaveW + 2 * kPadM) - kPadM));
        const float ax = (float)((a - v0) / w * kWaveW), bx = (float)((b - v0) / w * kWaveW);
        if (pressed)
        {
            viewFrozen_ = true; viewFrozenFor_ = s; frozenV0_ = v0; frozenV1_ = v1;
            const float da = std::fabs(px - ax), db = std::fabs(px - bx);
            const bool inside = px > ax && px < bx;
            if (inside && da > 30 && db > 30) wt_.target = 2;   // move the whole loop
            else wt_.target = da <= db ? 0 : 1;                 // the nearest marker
            wt_.ox = px - ax;
            wt_.sx = (float)(b - a);
        }
        if (!down) { wt_.target = -1; viewFrozen_ = false; return; }
        const double pos = v0 + (double)px / kWaveW * w;   // frames under the finger
        const double N = s->len();
        const double minLen = std::min(N, kMinLoopSec * s->rate);
        if (wt_.target == 0)        // start: the end stays
        {
            const double na = std::max(0.0, std::min(pos, b - minLen));
            setVoiceN(f, fStart, (float)(na / N));
            setVoiceN(f, fLen, (float)((b - na) / N));
        }
        else if (wt_.target == 1)   // end: the start stays
        {
            const double nb = std::max(a + minLen, std::min(pos, N));
            setVoiceN(f, fLen, (float)((nb - a) / N));
        }
        else if (wt_.target == 2)   // move: the length stays
        {
            const double L = wt_.sx;
            const double na = std::max(0.0, std::min(v0 + (double)(px - wt_.ox) / kWaveW * w, N - L));
            setVoiceN(f, fStart, (float)(na / N));
        }
    }

    // ---- envelope pages (like the MPC's envelope editor, with points added and removed) ----
    // e = 0: amp envelope (ENV pages), e = 1: pan envelope (PAN sub-pages, bipolar around the centre)
    static constexpr float kEnvW = 1200, kEnvH = 320, kEnvHit = 36;   // canvas (skin: ENV / PAN pages)
    static constexpr float kQEnvH = 256;                                // MOD ENV canvas height (skin: ENV 1 / ENV 2 pages)
    int envTapK_[4][kVoices] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}, {-1, -1, -1, -1}, {-1, -1, -1, -1}};
    double envTapT_[4][kVoices] = {};
    void envRead(int e, int v, int& n, float* x, float* y) const
    {
        n = std::max(2, std::min(kEnvPts, getInt(gCount(e, v))));
        for (int k = 0; k < n; ++k) { x[k] = get(gX(e, v, k)); y[k] = get(gY(e, v, k)); }
    }
    void envWrite(int e, int v, int n, const float* x, const float* y)
    {
        show(gCount(e, v), (float)n);
        for (int k = 0; k < kEnvPts; ++k)
        {
            // unused slots: parked on the last point (hidden by the skin)
            show(gX(e, v, k), k < n ? x[k] : x[n - 1]);
            show(gY(e, v, k), k < n ? y[k] : y[n - 1]);
        }
    }
    void envTouch(int e, int v, float tx, float ty, bool down, bool pressed)
    {
        Touch& t = et_[e][v];
        const float kEnvH = e >= 2 ? kQEnvH : DriftLoop::kEnvH;   // MOD ENV canvases are lower
        int n; float x[kEnvPts], y[kEnvPts];
        envRead(e, v, n, x, y);
        const float px = std::max(0.0f, std::min(kEnvW, tx * (kEnvW + 2 * kPadM) - kPadM));
        const float py = std::max(0.0f, std::min(kEnvH, ty * (kEnvH + 2 * kPadM) - kPadM));   // from the bottom
        const double now = nowMs();
        if (pressed)
        {
            t.sx = px; t.sy = py; t.moved = false; t.target = -1; t.s0 = 0;
            int best = -1; float bd = 1e9f;
            for (int k = 0; k < n; ++k) { const float d = std::hypot(px - x[k] * kEnvW, py - y[k] * kEnvH); if (d < bd) { bd = d; best = k; } }
            if (best >= 0 && bd <= kEnvHit)
            {
                // double tap on an inner point removes it (tap empty = add, drag = move, double-tap = remove)
                if (best == envTapK_[e][v] && now - envTapT_[e][v] < 350.0 && best > 0 && best < n - 1 && n > 2)
                {
                    for (int k = best; k < n - 1; ++k) { x[k] = x[k + 1]; y[k] = y[k + 1]; }
                    envWrite(e, v, n - 1, x, y);
                    envTapK_[e][v] = -1;
                    t.target = -2;   // nothing to drag
                    return;
                }
                t.target = best;
            }
            else if (n < kEnvPts)
            {
                const float nx = px / kEnvW, ny = py / kEnvH;
                int at = 1;
                while (at < n - 1 && x[at] <= nx) ++at;   // keep the first and last points at the ends
                for (int k = n; k > at; --k) { x[k] = x[k - 1]; y[k] = y[k - 1]; }
                x[at] = std::max(x[at - 1], std::min(x[at + 1], nx)); y[at] = ny;
                envWrite(e, v, n + 1, x, y);
                t.target = at;
                t.s0 = 1;   // added by this touch: its lift does not arm a double tap
                envTapK_[e][v] = -1;
                return;
            }
        }
        if (down)
        {
            if (std::hypot(px - t.sx, py - t.sy) > 8) t.moved = true;
            const int k = t.target;
            if (k < 0 || k >= n || !t.moved) return;
            y[k] = py / kEnvH;
            if (k > 0 && k < n - 1) x[k] = std::max(x[k - 1], std::min(x[k + 1], px / kEnvW));   // the ends move up / down only
            envWrite(e, v, n, x, y);
            return;
        }
        // lift: a tap on a point arms the double tap
        if (!t.moved && t.target >= 0 && t.s0 == 0) { envTapK_[e][v] = t.target; envTapT_[e][v] = now; }
        t.target = -1;
    }
    // CLEAR: the shape only (amp: flat at 100 %, pan: flat at the centre); timing stays
    void clearPass()
    {
        for (int k = 0; k < 2; ++k)   // ENV 1 / 2 page CLEAR: the focused voice's shape back to the default line of its polarity
            if (getInt(kQClr0 + k) == 1)
            {
                const int f = focus();
                const float yv = getInt(kQPolV0 + f * 2 + k) == 0 ? 0.5f : 1.0f;
                const float x[2] = {0.0f, 1.0f}, y[2] = {yv, yv};
                envWrite(2 + k, f, 2, x, y);
                show(kQClr0 + k, 0.0f);
            }
        for (int e = 0; e < 2; ++e)
            for (int v = 0; v < kVoices; ++v)
                if (getInt(kClear0 + e * kVoices + v) == 1)
                {
                    const float x[2] = {0.0f, 1.0f}, y[2] = {e ? 0.5f : 1.0f, e ? 0.5f : 1.0f};
                    envWrite(e, v, 2, x, y);
                    show(kClear0 + e * kVoices + v, 0.0f);
                    if (v == focus()) show(mClear(e), 0.0f);   // show() also sets seen_: the mirror needs its own reset
                }
    }
    void envDisplay(int e, int v)
    {
        int n; float x[kEnvPts], y[kEnvPts];
        envRead(e, v, n, x, y);
        for (int c = 0; c < kEnvCols; ++c)
        {
            const float ph = (c + 0.5f) / kEnvCols;
            float val = y[n - 1];
            for (int k = 1; k < n; ++k)
                if (ph <= x[k]) { const float dx = x[k] - x[k - 1]; val = dx > 1e-6f ? y[k - 1] + (y[k] - y[k - 1]) * (ph - x[k - 1]) / dx : y[k]; break; }
            vCol_[e][v][c] = (unsigned char)std::lround(std::max(0.0f, std::min(1.0f, val)) * (kEnvLevels - 1));
        }
        if (e == 1) show(kPStereo0 + v, stereo_[v].load() ? 1.0f : 0.0f);
    }

    void listTouch(float x, float y, bool down, bool pressed)
    {
        (void)x;
        const float py = y;   // pixels from the top of the list (y value 1 = top)
        int count;
        { std::lock_guard<std::mutex> l(browseM_); count = (int)entries_.size(); }
        if (pressed) { lt_.sy = py; lt_.moved = false; lt_.s0 = listScroll_.load(); }
        if (down)
        {
            const float d = lt_.sy - py;   // finger up = scroll down the list
            if (std::fabs(d) >= kListPitch * 0.5f) lt_.moved = true;
            if (lt_.moved)
            {
                const int s = std::max(0, std::min(std::max(0, count - kListRows), lt_.s0 + (int)(d / kListPitch)));   // as percSeq (finger-tested)
                listScroll_.store(s);
            }
            return;
        }
        if (!lt_.moved)   // a tap: open a folder, or load the file on the focused voice
        {
            const int r = (int)std::floor(lt_.sy / kListPitch);
            const int i = listScroll_.load() + r;
            if (r < 0 || r >= kListRows || i >= count) return;
            BEntry e;
            { std::lock_guard<std::mutex> l(browseM_); e = entries_[(size_t)i]; }
            if (pickSlot_ > 0)   // destinations: a group opens, '..' goes back, a parameter is picked (closes the panel)
            {
                if (e.kind == 3) { setDest(focus(), (pickSlot_ - 1) / 4, (pickSlot_ - 1) % 4, std::atoi(e.path.c_str())); show(kListOpen, 0.0f); }
                else if (e.kind == 4) destBrowse(std::atoi(e.path.c_str()));
                else destBrowse(0);
                return;
            }
            if (e.kind == 2)
            {
                if (assignVoice(focus(), storedOf(e.path), true, true)) show(kListOpen, 0.0f);   // a pick closes the panel
            }
            else browseTo(e.path);
        }
    }

    // ---- folder browser (all drives + the plugin's samples; load on pick, max 5 min, shared) ----
    struct BEntry { std::string name, path; int kind = 1; };   // kind 0 = up, 1 = folder (or drive), 2 = WAV, 3 = destination, 4 = destination group
    int pickSlot_ = 0;              // worker: the list shows destinations for slot pickSlot_ - 1 (source x 4 + slot); 0 = samples
    std::string samplesDir_;        // the sample folder to go back to
    int lastDest_[dmod::kSources][dmod::kSlots] = {};
    // the worker sets a slot's destination: the voice's value and, for the focused voice, the page's mirror (show() also
    // marks the value as seen, so the mirror sync would not copy it)
    void setDest(int v, int s2, int j, int d)
    {
        show(srcDest(v, s2, j), (float)d);
        if (v == focus()) show(s2 < 2 ? lm(s2, lDest0 + j) : s2 < 4 ? qm(s2 - 2, qDest0 + j) : msm(s2 - 4, wDest0 + j), (float)d);
    }
    // the destination list for the picked slot: group 0 = the groups ('none' on top), else the group's parameters
    void destBrowse(int g)
    {
        const int s2 = (pickSlot_ - 1) / 4, j = (pickSlot_ - 1) % 4;
        std::vector<BEntry> out;
        std::string title;
        if (g == 0)
        {
            out.push_back({"none", "0", 3});
            for (int gg = 1; gg < dmod::kGroups; ++gg) out.push_back({dmod::groupName(gg), std::to_string(gg), 4});
            static const char* src[4] = {"LFO 1", "LFO 2", "ENV 1", "ENV 2"};
            title = std::string(src[s2]) + " DEST " + std::to_string(j + 1);
        }
        else
        {
            out.push_back({"..", "", 0});
            for (int d = 1; d < dmod::kDests; ++d)
                if (dmod::dest(d).group == g && dmod::allowed(s2, d)) out.push_back({dmod::dest(d).name, std::to_string(d), 3});
            title = dmod::groupName(g);
        }
        {
            std::lock_guard<std::mutex> l(browseM_);
            entries_ = std::move(out); curDir_ = "\x01"; title_ = title;
        }
        listScroll_.store(0);
        lastListScroll_ = -1;
        bump(kListTitle);
    }
    static constexpr double kMaxSampleSec = 300.0;
    std::mutex browseM_;                       // entries_, title_, status_, vpath_ (worker writes, host reads)
    std::vector<BEntry> entries_;
    std::string curDir_, title_ = "DRIVES", status_;
    double statusUntil_ = 0;
    std::string vpath_[kVoices];               // stored path of each voice ("content:<file>" or absolute)
    std::atomic<const Sample*> vsmp_[kVoices] = {};
    std::atomic<double> vsecs_[kVoices] = {};
    std::map<std::string, std::shared_ptr<Sample>> cache_;   // worker only: one copy per file
    std::vector<std::pair<std::shared_ptr<Sample>, uint32_t>> retired_;
    double retiredAt_ = 0;
    std::mutex stageM_;
    std::string stagedPaths_[kVoices];

    static std::string lower(std::string x) { for (char& c : x) c = (char)std::tolower((unsigned char)c); return x; }
    static std::string displayName(const std::string& path)
    {
        std::string n = path.substr(path.find_last_of("/:") + 1);
        if (n.size() > 4 && lower(n.substr(n.size() - 4)) == ".wav") n.resize(n.size() - 4);
        return n;
    }
    static std::string resolve(const std::string& stored)
    {
        return stored.compare(0, 8, "content:") == 0 ? mpc::contentPath("Samples/" + stored.substr(8)) : stored;
    }
    static std::string storedOf(const std::string& abs)
    {
        const std::string c = mpc::contentPath("Samples") + "/";
        return abs.compare(0, c.size(), c) == 0 ? "content:" + abs.substr(c.size()) : abs;
    }
    static std::vector<std::pair<std::string, std::string>> roots()   // (label, folder)
    {
        std::vector<std::pair<std::string, std::string>> r = {{"driftLoop samples", mpc::contentPath("Samples")}, {"Internal", "/storage"}};
        if (DIR* d = opendir("/media"))
        {
            while (dirent* e = readdir(d))
                if (e->d_name[0] != '.') r.push_back({e->d_name, std::string("/media/") + e->d_name});
            closedir(d);
        }
        return r;
    }
    void setStatus(const std::string& t)
    {
        { std::lock_guard<std::mutex> l(browseM_); status_ = t; statusUntil_ = nowMs() + 3000; }
        bump(kListTitle);
    }
    void bump(int i) { show(i, (float)((getInt(i) + 1) % (int)(param(i).max + 1))); }

    void browseTo(const std::string& dir)
    {
        std::vector<BEntry> out;
        std::string title;
        const auto rs = roots();
        if (dir.empty())
        {
            for (const auto& r : rs) out.push_back({r.first, r.second, 1});
            title = "DRIVES";
        }
        else
        {
            std::string up;   // the parent, or the drive list above a drive's top folder
            bool isRoot = false;
            for (const auto& r : rs) if (r.second == dir) { isRoot = true; title = r.first; }
            if (!isRoot)
            {
                up = dir.substr(0, dir.find_last_of('/'));
                for (const auto& r : rs)
                    if (dir.compare(0, r.second.size() + 1, r.second + "/") == 0) title = r.first + dir.substr(r.second.size());
                if (title.empty()) title = dir;
            }
            out.push_back({"..", up, 0});
            std::vector<BEntry> dirs, wavs;
            if (DIR* d = opendir(dir.c_str()))
            {
                while (dirent* e = readdir(d))
                {
                    if (e->d_name[0] == '.') continue;
                    const std::string full = dir + "/" + e->d_name;
                    bool isDir = e->d_type == DT_DIR;
                    if (e->d_type == DT_UNKNOWN || e->d_type == DT_LNK) { struct stat st; isDir = stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
                    const std::string n = e->d_name;
                    if (isDir) dirs.push_back({n, full, 1});
                    else if (n.size() > 4 && lower(n.substr(n.size() - 4)) == ".wav") wavs.push_back({n, full, 2});
                    if (dirs.size() + wavs.size() > 4000) break;
                }
                closedir(d);
            }
            auto byName = [](const BEntry& a, const BEntry& b) { return lower(a.name) < lower(b.name); };
            std::sort(dirs.begin(), dirs.end(), byName);
            std::sort(wavs.begin(), wavs.end(), byName);
            out.insert(out.end(), dirs.begin(), dirs.end());
            out.insert(out.end(), wavs.begin(), wavs.end());
        }
        if (title.size() > 44) title = "..." + title.substr(title.size() - 41);
        {
            std::lock_guard<std::mutex> l(browseM_);
            entries_ = std::move(out); curDir_ = dir; title_ = title;
        }
        listScroll_.store(0);
        lastListScroll_ = -1;   // rows get new text
        bump(kListTitle);
    }

    // WAV header only: rate, channels, data bytes, bytes per sample (to refuse long files before reading them)
    static bool wavInfo(const std::string& path, double& secs)
    {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        uint8_t h[12];
        bool ok = std::fread(h, 1, 12, f) == 12 && std::memcmp(h, "RIFF", 4) == 0 && std::memcmp(h + 8, "WAVE", 4) == 0;
        uint32_t rate = 0, chans = 0, bits = 0, data = 0;
        while (ok)
        {
            uint8_t c[8];
            if (std::fread(c, 1, 8, f) != 8) break;
            const uint32_t len = c[4] | (c[5] << 8) | (c[6] << 16) | ((uint32_t)c[7] << 24);
            if (std::memcmp(c, "fmt ", 4) == 0)
            {
                uint8_t fm[16];
                if (len < 16 || std::fread(fm, 1, 16, f) != 16) { ok = false; break; }
                chans = fm[2] | (fm[3] << 8); rate = fm[4] | (fm[5] << 8) | (fm[6] << 16) | ((uint32_t)fm[7] << 24); bits = fm[14] | (fm[15] << 8);
                if (std::fseek(f, (long)(len - 16 + (len & 1)), SEEK_CUR) != 0) break;
            }
            else if (std::memcmp(c, "data", 4) == 0) { data = len; break; }
            else if (std::fseek(f, (long)(len + (len & 1)), SEEK_CUR) != 0) break;
        }
        std::fclose(f);
        if (!ok || rate == 0 || chans == 0 || bits < 8) return false;
        secs = (double)data / ((double)rate * chans * (bits / 8));
        return true;
    }

    std::shared_ptr<Sample> loadFile(const std::string& abs, std::string& err)
    {
        auto it = cache_.find(abs);
        if (it != cache_.end()) return it->second;
        double secs = 0;
        if (!wavInfo(abs, secs)) { err = "cannot read " + displayName(abs); return nullptr; }
        if (secs > kMaxSampleSec + 0.5) { err = displayName(abs) + ": over 5 min"; return nullptr; }
        ::dsp::WavData w;
        if (!::dsp::loadWav(abs, w) || w.channels.empty() || w.channels[0].size() < 4) { err = "cannot read " + displayName(abs); return nullptr; }
        auto s = std::make_shared<Sample>();
        s->name = displayName(abs);
        s->l = std::move(w.channels[0]);
        if (w.channels.size() > 1) s->r = std::move(w.channels[1]);
        s->rate = w.sampleRate > 0 ? w.sampleRate : 44100.0;
        s->setLen((int)s->l.size());
        s->setStereo(!s->r.empty());
        buildPeaks(*s);
        cache_[abs] = s;
        return s;
    }

    // give voice v the file at `stored`; false (and a status text) when it cannot be loaded
    // pick = a user pick: a file that cannot be loaded keeps the old sample (a project load shows it as missing)
    bool assignVoice(int v, const std::string& stored, bool notify, bool pick = false)
    {
        if (stored.empty()) return false;
        std::string err;
        const std::string abs = resolve(stored);
        std::shared_ptr<Sample> s = loadFile(abs, err);
        if (!s && pick) { setStatus(err); return false; }
        const Sample* old = vsmp_[v].load();
        {
            std::lock_guard<std::mutex> l(browseM_);
            vpath_[v] = stored;
        }
        missing_[v].store(!s);
        vsmp_[v].store(s.get(), std::memory_order_release);
        vsecs_[v].store(s ? s->len() / s->rate : 0.0);
        if (!s && notify) setStatus(err);
        if (old && old != s.get()) retire(old);
        if (notify)   // the name text changes: new value for the voice's Sample and (focused voice) its mirror, so the MPC re-reads it
            setVoiceN(v, fSample, param(vp(v, fSample)).toNormalised((float)((getInt(vp(v, fSample)) + 1) % 128)));
        return (bool)s;
    }

    // a sample no voice uses any more leaves the cache; it is freed after the audio thread started 2 more blocks
    void retire(const Sample* p)
    {
        for (int v = 0; v < kVoices; ++v) if (vsmp_[v].load() == p) return;
        for (auto it = cache_.begin(); it != cache_.end(); ++it)
            if (it->second.get() == p) { retired_.push_back({it->second, blocks_.load()}); cache_.erase(it); retiredAt_ = nowMs(); return; }
    }
    void freeRetired()
    {
        const uint32_t now = blocks_.load();
        const bool idle = nowMs() - retiredAt_ > 2000.0;   // no audio running: nothing reads it any more
        retired_.erase(std::remove_if(retired_.begin(), retired_.end(),
                                      [&](const std::pair<std::shared_ptr<Sample>, uint32_t>& r) { return idle || now - r.second >= 2; }),
                       retired_.end());
    }
    void stagedPass()
    {
        if (!stagedPending_.exchange(false)) return;
        std::string st[kVoices];
        { std::lock_guard<std::mutex> l(stageM_); for (int v = 0; v < kVoices; ++v) st[v] = stagedPaths_[v]; }
        for (int v = 0; v < kVoices; ++v)
            if (!st[v].empty()) assignVoice(v, st[v], true);
    }

    struct Ev { int idx; float v; };
    static constexpr uint32_t kRing = 1024;
    Ev ring_[kRing];
    std::atomic<uint32_t> ringW_{0};
    uint32_t ringR_ = 0;

    void touchPass()
    {
        const uint32_t w = ringW_.load(std::memory_order_acquire);
        for (; ringR_ != w; ++ringR_)
        {
            const Ev& e = ring_[ringR_ & (kRing - 1)];
            int ev = -1, ee = 0;
            for (int g = 0; g < 2; ++g) for (int v = 0; v < kVoices; ++v) if (e.idx == gTX(g, v) || e.idx == gTY(g, v)) { ev = v; ee = g; }
            int me = -1;   // AMP ENV / PAN ENV / MOD ENV canvas: edits the voice that has the focus when the finger goes down
            auto mtx = [](int g) { return g < 2 ? mTX(g) : qcTX(g - 2); };
            auto mty = [](int g) { return g < 2 ? mTY(g) : qcTY(g - 2); };
            for (int g = 0; g < 4; ++g) if (e.idx == mtx(g) || e.idx == mty(g)) me = g;
            if (me >= 0)
            {
                Touch& m = mt_[me];
                if (e.idx == mtx(me)) m.x = e.v; else m.y = e.v;
                const bool rest = m.x == 0.0f && m.y == 0.0f, bothM = m.x != 0.0f && m.y != 0.0f;
                bool pr = false;
                if (!m.down && bothM) { m.down = true; pr = true; mtVoice_[me] = focus(); }
                else if (m.down && rest) m.down = false;
                else if (!(m.down && bothM)) continue;
                envTouch(me, mtVoice_[me], m.x, m.y, m.down, pr);
                continue;
            }
            Touch* t = ev >= 0 ? &et_[ee][ev] : (e.idx == kFTouchX || e.idx == kFTouchY) ? &ft_ : (e.idx == kWTouchX || e.idx == kWTouchY) ? &wt_ : &lt_;
            if ((ev >= 0 && e.idx == gTX(ee, ev)) || e.idx == kFTouchX || e.idx == kWTouchX || e.idx == kLTouchX) t->x = e.v; else t->y = e.v;
            const bool atRest = t->x == 0.0f && t->y == 0.0f;
            const bool both = t->x != 0.0f && t->y != 0.0f;   // one axis at 0 = the lift has begun (measured)
            // only three events reach the gestures: press (both axes set), move (both set while down) and lift
            // (both back to 0). Half states (the second axis of a press, the first axis of a lift) are skipped.
            bool pressed = false;
            if (!t->down && both) { t->down = true; pressed = true; }
            else if (t->down && atRest) t->down = false;
            else if (!(t->down && both)) continue;
            if (ev >= 0) envTouch(ee, ev, t->x, t->y, t->down, pressed);
            else if (t == &ft_) fieldTouch(t->x, t->y, t->down, pressed);
            else if (t == &wt_) waveTouch(t->x, t->down, pressed);
            else listTouch(t->x, (1.0f - t->y) * listPadH(), t->down, pressed);
        }
    }
    static float listPadH() { return kListRows * kListPitch + 16; }   // the pad runs 16 px below the last row

    // ---- the TUNING list and knob (worker, 0.4.0) ----
    // The knob is the list entry 1-64 (fixed steps in the skin); past the last entry it goes back to the last one.
    // A touch on a row picks that entry. A project's tuning (name + text) wins over the knob value it was saved with.
    void tuningPass()
    {
        if (tnStaged_.exchange(false))
        {
            std::string name, text;
            { std::lock_guard<std::mutex> l(tnStageM_); name = tnStagedName_; text = tnStagedText_; }
            useTuning(name, text);
            tnLit_ = scales::find(scales_, name);
            if (tnLit_ >= 0) show(kTuning, (float)(tnLit_ + 1));
            lastScale_ = tnLit_ >= 0 ? tnLit_ + 1 : getInt(kTuning);
            std::lock_guard<std::mutex> l(tnM_);
            tnL_.show(std::max(0, tnLit_));
            tnDirty_ = true;
        }
        bool scrolled = false;
        int pick;
        {
            std::lock_guard<std::mutex> l(tnM_);
            pick = tnL_.touch(getNormalised(kTnTX), getNormalised(kTnTY), &scrolled);
        }
        if (scrolled) tnDirty_ = true;
        if (pick >= 0) show(kTuning, (float)(pick + 1));
        const int st = getInt(kTuning);
        if (st != lastScale_)
        {
            const int e = scales::entryOfStep(st, (int)scales_.size());
            if (e + 1 != st) show(kTuning, (float)(e + 1));
            lastScale_ = e + 1;
            loadTuning(e);
            std::lock_guard<std::mutex> l(tnM_);
            tnL_.show(e);
            tnDirty_ = true;
        }
        // a touch outside the list can move a bar piece (XYPad); a value moved from outside is put back
        for (int k = 0; k < 2 * flist::kBarPieces && !tnDirty_; ++k) tnDirty_ = getNormalised(kTnBar0 + k) != tnBarC_[k];
        for (int r = 0; r < kTnRows && !tnDirty_; ++r) tnDirty_ = getNormalised(kTnSel0 + r) != tnSelC_[r];
        if (!tnDirty_) return;
        tnDirty_ = false;
        int scroll;
        float bx[flist::kBarPieces], by[flist::kBarPieces];
        {
            std::lock_guard<std::mutex> l(tnM_);
            tnL_.clampScroll();
            scroll = tnL_.scroll;
            tnL_.bar(bx, by);
        }
        if (scroll != tnShownScroll_)
        {
            tnShownScroll_ = scroll;
            for (int r = 0; r < kTnRows; ++r) bump(kTnRow0 + r);   // new texts: bump the values
        }
        for (int r = 0; r < kTnRows; ++r)
        {
            tnSelC_[r] = scroll + r == tnLit_ ? 1.0f : 0.0f;
            if (getNormalised(kTnSel0 + r) != tnSelC_[r]) { seen_[kTnSel0 + r] = -1.0f; showN(kTnSel0 + r, tnSelC_[r]); }
        }
        for (int k = 0; k < flist::kBarPieces; ++k)
        {
            tnBarC_[2 * k] = bx[k]; tnBarC_[2 * k + 1] = by[k];
            for (int j = 0; j < 2; ++j)
                if (getNormalised(kTnBar0 + 2 * k + j) != tnBarC_[2 * k + j]) { seen_[kTnBar0 + 2 * k + j] = -1.0f; showN(kTnBar0 + 2 * k + j, tnBarC_[2 * k + j]); }
        }
    }
    int tnShownScroll_ = -1;
    float tnBarC_[2 * flist::kBarPieces] = {}, tnSelC_[kTnRows] = {};   // worker: the values last computed

    // ---- display ----
    int lastScale_ = -1;
    int lastListScroll_ = -1;

    void displayPass()
    {
        for (int v = 0; v < kVoices; ++v) show(kOn0 + v, playing_[v].load() ? 1.0f : 0.0f);
        const int f = focus();
        show(kFocusOn, playing_[f].load() ? 1.0f : 0.0f);
        for (int v = 0; v < kVoices; ++v)   // field circles without MOD on Level / Pan (with MOD: modDisplayPass, 15 per second)
            if (dOffOf(vp(v, fPan)) == 0.0f && dOffOf(vp(v, fLevel)) == 0.0f) { showN(kFPan0 + v, getNormalised(vp(v, fPan))); showN(kFLvl0 + v, getNormalised(vp(v, fLevel))); }

        const Sample* s; double v0, v1, a, b;
        // the waveform is always drawn: the MPC asks for the PLAY probe only once, at load (measured), so a return to PLAY
        // cannot be seen
        if (view(s, v0, v1, a, b))
        {
            const double w = v1 - v0;
            // the start / end markers: modDisplayPass (with the modulation)
            // waveform columns: max |x| per column, colour of the focused voice
            for (int c = 0; c < kCols; ++c)
            {
                const double c0 = v0 + w * c / kCols, c1 = v0 + w * (c + 1) / kCols;
                float pk = 0.0f;
                const int i0 = (int)c0, i1 = std::max(i0 + 1, (int)c1);
                if (i1 - i0 >= 2 * Sample::kPeakBlock)
                {
                    for (int k = i0 / Sample::kPeakBlock; k <= (i1 - 1) / Sample::kPeakBlock && k < (int)s->peak.size(); ++k) pk = std::max(pk, ldf(&s->peak[(size_t)k]));
                }
                else
                {
                    for (int k = std::max(0, i0); k < std::min(s->len(), i1); ++k)
                    {
                        float x = std::fabs(ldf(&s->l[(size_t)k]));
                        if (s->stereo()) x = std::max(x, std::fabs(ldf(&s->r[(size_t)k])));
                        pk = std::max(pk, x);
                    }
                }
                const int h = std::max(0, std::min(kLevels - 1, (int)std::lround(std::sqrt(std::min(1.0f, pk)) * (kLevels - 1))));
                show(kWave0 + c, (float)(f * kLevels + h));
            }
        }
        else
        {
            for (int c = 0; c < kCols; ++c) show(kWave0 + c, (float)(f * kLevels));
        }

        for (int e = 0; e < 2; ++e) for (int v = 0; v < kVoices; ++v) envDisplay(e, v);
        for (int e = 0; e < 2; ++e)   // AMP ENV / PAN ENV: the focused voice's shape (columns carry its colour)
        {
            show(mCount(e), (float)getInt(gCount(e, f)));
            for (int k = 0; k < kEnvPts; ++k) { show(mX(e, k), get(gX(e, f, k))); show(mY(e, k), get(gY(e, f, k))); }
            if (shown(3 + e)) for (int c = 0; c < kEnvCols; ++c) show(mCol(e, c), (float)(f * kEnvLevels + vCol_[e][f][c]));
            show(mStereo(e), stereo_[f].load() ? 1.0f : 0.0f);
        }

        // MOD ENV 1 / 2: the focused voice's shapes (columns carry its colour)
        for (int k = 0; k < 2; ++k)
        {
            int np; float x[kEnvPts], y[kEnvPts];
            envRead(2 + k, f, np, x, y);
            show(qm(k, qCount), (float)np);
            for (int q = 0; q < kEnvPts; ++q) { show(qm(k, qX0 + q), get(qv(f, k, qX0 + q))); show(qm(k, qY0 + q), get(qv(f, k, qY0 + q))); }
            if (shown(7 + k))
            for (int c = 0; c < kEnvCols; ++c)
            {
                const float val = dmod::envAt(np, x, y, (c + 0.5f) / kEnvCols);
                const int bip = getInt(kQPolV0 + f * 2 + k) == 0 ? 1 : 0;
                show(qcCol(k, c), (float)((bip * kVoices + f) * kEnvLevels + std::lround(std::max(0.0f, std::min(1.0f, val)) * (kEnvLevels - 1))));
            }
        }
        // MOD: a DEST knob skips the source's own Amounts (in the direction it was turned); PLAY field marks
        for (int s2 = 0; s2 < dmod::kSources; ++s2)
            for (int j = 0; j < dmod::kSlots; ++j)
            {
                int d = getInt(srcDest(f, s2, j));
                if (!dmod::allowed(s2, d))
                {
                    const int dir = d >= lastDest_[s2][j] ? 1 : -1;
                    while (!dmod::allowed(s2, d) && d > 0 && d < dmod::kDests - 1) d += dir;
                    if (!dmod::allowed(s2, d)) { d = lastDest_[s2][j]; if (!dmod::allowed(s2, d)) d = 0; }
                    setDest(f, s2, j, d);
                }
                lastDest_[s2][j] = d;
            }
        for (int v = 0; v < kVoices; ++v)
        {
            bool mk = false;
            for (int s2 = 0; s2 < dmod::kSources; ++s2)
                if (getInt(srcOn(v, s2)) == 1)
                    for (int j = 0; j < dmod::kSlots; ++j) { const int d = getInt(srcDest(v, s2, j)); if (d == 7 || d == 8) mk = true; }
            show(kModMark0 + v, mk ? 1.0f : 0.0f);
        }
        // DEST field tap: the list panel shows the destinations (groups, then parameters)
        if (const int ps = getInt(kPickSlot); ps > 0)
        {
            show(kPickSlot, 0.0f);
            if (pickSlot_ == 0) { std::lock_guard<std::mutex> l(browseM_); samplesDir_ = curDir_; }
            pickSlot_ = ps;
            destBrowse(0);
            show(kListOpen, 1.0f);
            listWasOpen_ = true;
        }
        if (pickSlot_ > 0 && getInt(kListOpen) == 0)   // closed: back to the samples
        {
            pickSlot_ = 0;
            browseTo(samplesDir_);
        }
        // Sample List (Q-Link 10): a turn opens the closed list; while it is open, it scrolls
        {
            const int q = getInt(kListQ);
            if (q != lastListQ_)
            {
                if (lastListQ_ >= 0)
                {
                    if (getInt(kListOpen) == 0) show(kListOpen, 1.0f);
                    else
                    {
                        int count;
                        { std::lock_guard<std::mutex> l(browseM_); count = (int)entries_.size(); }
                        listScroll_.store(std::max(0, std::min(std::max(0, count - kListRows), q)));
                    }
                }
                lastListQ_ = q;
            }
        }
        // sample list: opening it shows the folder of the focused voice's file, scrolled to it
        const bool open = getInt(kListOpen) == 1;
        std::string curPath;
        { std::lock_guard<std::mutex> l(browseM_); curPath = vpath_[f].empty() ? std::string() : resolve(vpath_[f]); }
        if (open && !listWasOpen_ && !curPath.empty() && pickSlot_ == 0)
        {
            const std::string dir = curPath.substr(0, curPath.find_last_of('/'));
            struct stat st;
            if (stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            {
                bool here;
                { std::lock_guard<std::mutex> l(browseM_); here = curDir_ == dir; }
                if (!here) browseTo(dir);
                int idx = 0, count;
                {
                    std::lock_guard<std::mutex> l(browseM_);
                    count = (int)entries_.size();
                    for (int i = 0; i < count; ++i) if (entries_[(size_t)i].path == curPath) idx = i;
                }
                listScroll_.store(std::max(0, std::min(std::max(0, count - kListRows), idx - kListRows / 2)));
            }
        }
        listWasOpen_ = open;
        int count;
        std::vector<char> hi(kListRows, 0);
        const int ls = listScroll_.load();
        {
            std::lock_guard<std::mutex> l(browseM_);
            count = (int)entries_.size();
            for (int r = 0; r < kListRows; ++r)
                if (ls + r < count && entries_[(size_t)(ls + r)].kind == 2 && entries_[(size_t)(ls + r)].path == curPath) hi[(size_t)r] = 1;
            if (pickSlot_ > 0)   // the destination that the slot has now
            {
                const std::string cur = std::to_string(getInt(srcDest(f, (pickSlot_ - 1) / 4, (pickSlot_ - 1) % 4)));
                for (int r = 0; r < kListRows; ++r)
                    if (ls + r < count && entries_[(size_t)(ls + r)].kind == 3 && entries_[(size_t)(ls + r)].path == cur) hi[(size_t)r] = 1;
            }
        }
        if (getInt(kListQ) != ls) { show(kListQ, (float)ls); lastListQ_ = ls; }   // the knob follows the list
        if (ls != lastListScroll_)
        {
            lastListScroll_ = ls;
            for (int r = 0; r < kListRows; ++r) bump(kListRow0 + r);   // new text: bump the value
        }
        for (int r = 0; r < kListRows; ++r) show(kListSel0 + r, hi[(size_t)r] ? 1.0f : 0.0f);
        show(kListPos, count > kListRows ? (float)ls / (count - kListRows) : 0.0f);
        if (statusShown_ && nowMs() > statusUntil_) { statusShown_ = false; bump(kListTitle); }
        if (!statusShown_ && statusUntil_ > nowMs()) statusShown_ = true;
    }
    // playheads (PLAY waveform, ENV1-4, PAN1-4) at 15 per second, in their own pass. Measured on the
    // MPC One G2: each value update costs the MPC's UI thread about 1.65 ms while driftLoop's page is shown; the
    // playheads were 270 updates per second (51 % of a core)
    static constexpr double kHeadsPeriod = 1000.0 / 15.0;
    double nextHeads_ = 0;
    void headsPass()
    {
        const int f = focus();
        const Sample* s; double v0, v1, a, b;
        float ph = 0.0f;
        if (view(s, v0, v1, a, b)) ph = (float)std::max(0.0, std::min(1.0, (posFrames_[f].load() - v0) / (v1 - v0)));
        show(kPlayhead, ph);
        {   // REC: the write head square of the focused voice while it records
            const Sample* B = recMem_[f].get();
            bool ws = false;
            if (B && s == B && recRun_[f].load(std::memory_order_relaxed))
            {
                const double x = (recW_[f].load(std::memory_order_relaxed) - v0) / (v1 - v0);
                ws = x >= 0.0 && x <= 1.0;
                if (ws) show(kWHead, (float)x);
            }
            show(kWShow, ws ? 1.0f : 0.0f);
        }
        // only the focused voice's ENV / PAN playheads move (measured: the 8 playheads were 240 of
        // about 270 updates per second)
        for (int e = 0; e < 2; ++e) show(mHead(e), e == 0 ? envPhase_[f].load() : panPhase_[f].load());
        for (int k = 0; k < 2; ++k) show(qcHead(k), modEnvPh_[f][k].load(std::memory_order_relaxed));
        modDisplayPass();
        auto send = [&](int i) { if (dirty_[i]) { dirty_[i] = false; notifyH(i); } };
        send(kPlayhead);
        send(kWHead);
        send(kWShow);
        for (int e = 0; e < 2; ++e) send(mHead(e));
        for (int k = 0; k < 2; ++k) send(qcHead(k));
        send(mse(zHead));
    }
    // ===== MSEG 1-2 (user 2026-12-13, notes/mpc-plugins/mseg-decisions.md) =========================================
    // One editor (common/mseg.h) for the MSEG 1 and MSEG 2 pages: it shows the focused voice's MSEG of the page on
    // screen (the page probes). Row 3 shows TIME / MODE / SYNC / PAD TRIG, or with EDIT on the mark controls (skin).
    struct MsHost
    {
        DriftLoop& p;
        float getN(int i) { return p.getNormalised(i); }
        void echoN(int i, float n) { p.setNormalised(i, n); p.seen_[i] = n; p.dirty_[i] = true; }
        void setDisp(int i, float v) { p.show(i, v); }
        void setDispN(int i, float n) { p.showN(i, n); }
        bool changed(int i) { const float v = p.getNormalised(i); if (v == p.seen_[i]) return false; p.seen_[i] = v; return true; }
        void textNotify(int i) { p.dirty_[i] = true; }
        double nowMs() { return ::nowMs(); }
    };
    static mseg::Idx msIdx()
    {
        mseg::Idx x;
        x.hi0 = mse(zHi0); x.lo0 = mse(zLo0); x.x0 = mse(zX0); x.y0 = mse(zY0); x.s0 = mse(zS0); x.count = mse(zCount);
        x.sel = mse(zSel); x.selX = mse(zSelX); x.selY = mse(zSelY); x.touchX = mse(zTouchX); x.touchY = mse(zTouchY);
        x.head = mse(zHead); x.value = mse(zValue); x.shape = mse(zShape); x.pos = mse(zPos); x.mark = mse(zMark);
        x.del = mse(zDel); x.clr = mse(zClr); x.countText = mse(zCountText);
        return x;
    }
    MsHost msHost_{*this};
    static constexpr float kMsEditorH = 350.0f;   // the editor's height on the MSEG pages (skin MS_H, user 2026-12-13)
    mseg::Editor<MsHost> msEditor_{msHost_, msIdx(), kMsEditorH, kVoices};   // the line in the voice colours
    int msK_ = 0, msBipShown_ = -1;
    int msPolSeen_[kVoices][2] = {{-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}};   // the polarity last seen per voice and MSEG
    // the parameter that row-3 Q-Link q turns now (EDIT off: the MSEG's mirror; EDIT on: the mark control)
    int msQTarget(int q) const
    {
        static const int ed[4] = {zValue, zShape, zPos, zMark}, st[4] = {wTime, wMode, wSync, wPad};
        return getInt(mse(zEdit)) == 1 ? mse(ed[q]) : msm(msK_, st[q]);
    }
    void msQPass()
    {
        for (int q = 0; q < 4; ++q)
        {
            const int pq = mse(zQ0 + q), t = msQTarget(q);
            const float v = getNormalised(pq);
            if (v != seen_[pq]) { seen_[pq] = v; setNormalised(t, v); dirty_[t] = true; }   // a turn: the target takes it (its own pass sees the change)
            else if (v != getNormalised(t)) showN(pq, getNormalised(t));                    // the Q-Link follows its target
        }
    }
    void msegPass(int f)
    {
        msQPass();
        // a polarity switch moves an untouched curve (one flat mark) to "no modulation" of the new polarity: BIPOLAR the
        // centre, UNIPOLAR 0 (user 2026-12-13); an edited curve stays as it is
        bool moved = false;
        for (int v = 0; v < kVoices; ++v)
            for (int k = 0; k < 2; ++k)
            {
                const int b = getInt(msv(v, k, wPol)) == 0;
                if (b == msPolSeen_[v][k]) continue;
                const bool first = msPolSeen_[v][k] < 0;
                msPolSeen_[v][k] = b;
                if (first) continue;
                std::lock_guard<std::mutex> l(msM_);
                if (mseg::isFlat(msStore_[v][k], !b)) { msStore_[v][k] = mseg::flat(b); moved = true; }
            }
        if (moved) { msPublish(); msEditor_.redraw(); }
        const int pg = page_.load(std::memory_order_relaxed);
        if (pg == 16 || pg == 17) msK_ = pg - 16;
        const int k = msK_;
        msEditor_.show(f * 2 + k);
        msEditor_.colour(f);   // the focused voice's colour (user 2026-12-13)
        if (msRedraw_.exchange(false)) msEditor_.redraw();
        const bool bip = getInt(msv(f, k, wPol)) == 0;
        if ((int)bip != msBipShown_) { msBipShown_ = bip; msEditor_.redraw(); }
        if (MsHost{*this}.changed(mse(zSnap))) msEditor_.redraw();
        mseg::Marks mk;
        { std::lock_guard<std::mutex> l(msM_); mk = msStore_[f][k]; }
        if (msEditor_.pass(mk, bip, getInt(mse(zSnap))))
        {
            { std::lock_guard<std::mutex> l(msM_); msStore_[f][k] = mk; }
            msPublish();
        }
        msEditor_.head(msRun_[f][k].load(std::memory_order_relaxed), msPh_[f][k].load(std::memory_order_relaxed));
    }
    // ===== BITS (user 2026-12-14, notes/mpc-plugins/driftloop-bits-decisions.md) =====================================
    // 32 bits. A bit holds the voices' settings (bitIdx: not the Sample, SETUP, REC / MONITOR, the mirrors, the display),
    // the MSEG marks, which voices play, and the gestures (their data, and whether they play). The parameters are the
    // playing bit; the others are stored here. The audio thread decides the moment (a seqSwitch command at its time; the
    // knob and the buttons at the next bar line, at once while stopped); the worker applies the switch.
    struct GestBit { std::vector<float> x, y, sp, tm; bool hs = false, ht = false, play = false; };
    struct Bit { std::vector<float> v; mseg::Marks ms[kVoices][2]; uint8_t on = 0; GestBit g[kVoices]; };
    static const std::vector<int>& bitIdx()
    {
        static const std::vector<int> ix = [] {
            std::vector<int> r;
            auto add = [&](int a, int n) { for (int i = 0; i < n; ++i) r.push_back(a + i); };
            for (int v = 0; v < kVoices; ++v)
                for (int f = 0; f < kVF; ++f)
                    if (f != fSample) r.push_back(vp(v, f));
            for (int v = 0; v < kVoices; ++v) add(kEnv0 + v * kEnvBlock, 2 + 2 * kEnvPts);   // AMP ENV: count, rate, points
            add(kEnvSync0, kVoices); add(kEnvTime0, kVoices);
            add(kAtt0, kVoices); add(kRel0, kVoices);
            for (int v = 0; v < kVoices; ++v) { const int b = kPEnv0 + v * kPEnvBlock; add(b, 2 + 2 * kEnvPts); add(b + kEnvBlock, 2); }   // PAN ENV + sync, time
            add(kStr0, 3 * kVoices);
            add(kFxV0, kVoices * kFXF); add(kResV0, kVoices * 11); add(kBdsV0, kVoices * kBF);
            add(kModV0, kVoices * kModBlk);
            add(kLfoPolV0, kVoices * 2); add(kQPolV0, kVoices * 2);
            add(kSP0, kVoices * 2 * dmod::kSPs);
            add(kMsV0, kVoices * 2 * kSF);
            add(kRunV0, kVoices * 6);
            return r;
        }();
        return ix;
    }
    seqbus::Client seqBus_;
    std::mutex bitM_;                        // bits_, bitCur_ (state save on another thread)
    std::vector<Bit> bits_ = std::vector<Bit>(kBits);
    int bitCur_ = 0;
    std::atomic<int> reqBit_{-1}, applyBit_{-1}, bitBusWait_{0};
    double bitFlashMs_ = -1;   // when the paste / clear flash was set or first seen (worker thread); -1 none
    std::atomic<int> bitGates_{0};           // 0x100 | the voices of the new bit: the audio thread starts / stops them
    std::atomic<bool> gateNow_[kVoices] = {};   // each voice's gate after the last block (audio thread)
    std::atomic<bool> bitsStaged_{false};    // a project load: the worker takes stagedBits_ / stagedBitCur_
    std::vector<Bit> stagedBits_;
    int stagedBitCur_ = 0;
    Bit defaultBit() const
    {
        Bit b;
        for (int i : bitIdx()) b.v.push_back(param(i).toNormalised(param(i).def));
        for (auto& a : b.ms) for (auto& m : a) m = mseg::flat(false);   // the MSEGs start UNIPOLAR
        return b;
    }
    Bit captureBit()   // the playing bit: the parameters, the MSEG marks, the playing voices, the gestures
    {
        Bit b;
        for (int i : bitIdx()) b.v.push_back(getNormalised(i));
        { std::lock_guard<std::mutex> l(msM_); for (int v = 0; v < kVoices; ++v) for (int k = 0; k < 2; ++k) b.ms[v][k] = msStore_[v][k]; }
        for (int v = 0; v < kVoices; ++v) if (gateNow_[v].load(std::memory_order_relaxed)) b.on |= (uint8_t)(1u << v);   // the gate: also a voice that is silent now
        std::lock_guard<std::mutex> l(gestM_);
        for (int v = 0; v < kVoices; ++v)
        {
            const Gesture& g = gest_[v];
            if (g.state == 0 || g.x.size() < 2) continue;   // a recording that is running counts as playing
            GestBit& o = b.g[v];
            o.x = g.x; o.y = g.y; o.sp = g.sp; o.tm = g.tm; o.hs = g.hasSpeed; o.ht = g.hasTime; o.play = true;
        }
        return b;
    }
    void restoreBit(const Bit& b)   // make a bit the playing one (as a project load: the mirrors show it again)
    {
        const std::vector<int>& ix = bitIdx();
        for (size_t k = 0; k < ix.size() && k < b.v.size(); ++k)
        {
            const int i = ix[k];
            if (getNormalised(i) != b.v[k]) { setNormalised(i, b.v[k]); dirty_[i] = true; }
            seen_[i] = getNormalised(i);   // a restored value is no turn
        }
        { std::lock_guard<std::mutex> l(msM_); for (int v = 0; v < kVoices; ++v) for (int k = 0; k < 2; ++k) msStore_[v][k] = b.ms[v][k]; }
        msPublish();
        msRedraw_.store(true);
        {
            std::lock_guard<std::mutex> l(gestM_);
            const double now = nowMs();
            for (int v = 0; v < kVoices; ++v)
            {
                Gesture& g = gest_[v];
                const GestBit& o = b.g[v];
                if (o.play && o.x.size() >= 2)   // it played when the bit was stored: it plays again from its start
                {
                    g.x = o.x; g.y = o.y; g.sp = o.sp; g.tm = o.tm; g.hasSpeed = o.hs; g.hasTime = o.ht; g.state = 2; g.t0 = now;
                }
                else { g.state = 0; g.x.clear(); g.y.clear(); g.sp.clear(); g.tm.clear(); }
            }
        }
        bitGates_.store(0x100 | b.on, std::memory_order_release);
        mirFocus_ = -1;   // the mirrors show the focused voice's restored values
    }
    void switchBit(int a)
    {
        std::lock_guard<std::mutex> l(bitM_);
        if (a == bitCur_) return;
        bits_[(size_t)bitCur_] = captureBit();
        restoreBit(bits_[(size_t)a]);
        bitCur_ = a;
    }
    // a project's bits (version 10, see saveExtraState) from d[q]; older projects (has = false) or a short state: 32
    // default bits, bit 1 playing. The worker applies them (bitPass).
    void loadBits(const uint8_t* d, size_t n, size_t q, bool has)
    {
        std::vector<Bit> bs((size_t)kBits);
        for (Bit& b : bs) b = defaultBit();
        int cur = 0;
        bool ok = has && q + 6 <= n;
        auto get32 = [&]() -> uint32_t { if (q + 4 > n) { ok = false; return 0; } uint32_t u = 0; for (int b = 0; b < 4; ++b) u |= (uint32_t)d[q + b] << (8 * b); q += 4; return u; };
        auto getF = [&]() { const uint32_t u = get32(); float f; std::memcpy(&f, &u, 4); return std::isfinite(f) ? f : 0.0f; };
        auto get8 = [&]() -> int { if (q >= n) { ok = false; return 0; } return d[q++]; };
        if (ok)
        {
            const int count = get8();
            cur = get8();
            const uint32_t nv = get32();
            const size_t mine = bitIdx().size();
            for (int bi = 0; bi < count && ok; ++bi)
            {
                Bit b = defaultBit();
                for (uint32_t k = 0; k < nv && ok; ++k) { const float f = std::max(0.0f, std::min(1.0f, getF())); if (k < mine) b.v[k] = f; }
                for (int v = 0; v < kVoices && ok; ++v)
                    for (int k = 0; k < 2 && ok; ++k)
                    {
                        mseg::Marks& m = b.ms[v][k];
                        m.n = get8();
                        for (int i = 0; i < mseg::kMax && ok; ++i) { m.m[i].x = getF(); m.m[i].y = getF(); m.m[i].shape = get8(); }
                        mseg::tidy(m);
                    }
                b.on = (uint8_t)get8();
                for (int v = 0; v < kVoices && ok; ++v)
                {
                    GestBit& g = b.g[v];
                    g.play = get8() != 0;
                    const int fl = get8();
                    g.hs = (fl & 1) != 0; g.ht = (fl & 2) != 0;
                    const uint32_t c = get32();
                    if (!ok || c > (uint32_t)kGestMax) { ok = false; break; }
                    g.x.resize(c); g.y.resize(c); g.sp.assign(g.hs ? c : 0, 0.0f); g.tm.assign(g.ht ? c : 0, 0.0f);
                    for (uint32_t i = 0; i < c && ok; ++i) { g.x[i] = getF(); g.y[i] = getF(); if (g.hs) g.sp[i] = getF(); if (g.ht) g.tm[i] = getF(); }
                }
                if (ok && bi < kBits) bs[(size_t)bi] = b;
            }
            if (!ok || cur < 0 || cur >= kBits) { for (Bit& b : bs) b = defaultBit(); cur = 0; }
        }
        std::lock_guard<std::mutex> l(bitM_);
        stagedBits_ = bs;
        stagedBitCur_ = cur;
        bitsStaged_.store(true, std::memory_order_release);
    }
    bool bitChanged(int i) { const float v = getNormalised(i); if (v == seen_[i]) return false; seen_[i] = v; return true; }
    void bitPass()
    {
        if (bitsStaged_.exchange(false, std::memory_order_acq_rel))   // a project load (the parameters are the playing bit)
        {
            std::lock_guard<std::mutex> l(bitM_);
            bits_ = stagedBits_;
            bitCur_ = stagedBitCur_;
            show(kBitP, (float)(bitCur_ + 1));
        }
        // PASTE and CLEAR are modes (user 2026-12-15): a touch switches one on (lit) and the other off, another touch ends it
        if (bitChanged(kBitPaste) && getInt(kBitPaste) == 1) show(kBitClear, 0.0f);
        if (bitChanged(kBitClear) && getInt(kBitClear) == 1) show(kBitPaste, 0.0f);
        if (bitChanged(kBitPick) && getInt(kBitPick) > 0)   // a bit button
        {
            const int k = getInt(kBitPick) - 1;
            show(kBitPick, 0.0f);
            const bool paste = getInt(kBitPaste) == 1, clear = getInt(kBitClear) == 1;
            if (paste || clear)   // a mode: the tapped bit gets the copy / the defaults, no switch (the playback goes on)
            {
                Bit c; bool ok = true;
                if (paste) { std::lock_guard<std::mutex> l(bitCopyM()); ok = bitCopyValid(); if (ok) c = bitCopy(); }
                else c = defaultBit();
                if (ok)
                {
                    {
                        std::lock_guard<std::mutex> l(bitM_);
                        if (k == bitCur_) restoreBit(c);   // the playing bit: its settings change at once
                        bits_[(size_t)k] = c;
                    }
                    show(kBitFlash, (float)(paste ? k + 1 : k + 1 + kBits));   // the tile flashes (user 2026-12-16)
                    bitFlashMs_ = nowMs();
                }
            }
            else
            {
                show(kBitP, (float)(k + 1));
                reqBit_.store(k, std::memory_order_release);
            }
        }
        // the flash goes out 1 s after it was set or first seen (also one that came back with a project)
        if (getInt(kBitFlash) != 0)
        {
            const double t = nowMs();
            if (bitFlashMs_ < 0) bitFlashMs_ = t;
            else if (t - bitFlashMs_ >= 1000.0) { show(kBitFlash, 0.0f); bitFlashMs_ = -1; }
        }
        else bitFlashMs_ = -1;
        if (bitChanged(kBitP)) reqBit_.store(getInt(kBitP) - 1, std::memory_order_release);   // the knob or automation
        const int a = applyBit_.exchange(-1, std::memory_order_acq_rel);
        if (a >= 0 && a < kBits)
        {
            switchBit(a);
            show(kBitP, (float)(a + 1));
        }
        int cur;
        { std::lock_guard<std::mutex> l(bitM_); cur = bitCur_; }
        show(kBitCur, (float)cur);
        const int r = reqBit_.load(std::memory_order_acquire), bw = bitBusWait_.load(std::memory_order_acquire);
        show(kBitWait, r >= 0 && r != cur ? (float)(r + 1) : (float)bw);
        // COPY: one touch
        if (bitChanged(kBitCopy) && getInt(kBitCopy) == 1)
        {
            show(kBitCopy, 0.0f);
            Bit c = captureBit();
            std::lock_guard<std::mutex> l(bitCopyM());
            bitCopy() = c; bitCopyValid() = true;
        }
    }
    // the copied bit, shared by all driftLoop instances (lost when the MPC app restarts; as driftMod)
    static std::mutex& bitCopyM() { static std::mutex m; return m; }
    static Bit& bitCopy() { static Bit b; return b; }
    static bool& bitCopyValid() { static bool v = false; return v; }
    bool listWasOpen_ = false;
    std::string lastHdr_;
    bool statusShown_ = false;
    int lastListQ_ = -1;

    std::atomic<uint32_t> blocks_{0};
#ifdef DL_MEASURE
    std::atomic<bool> mTr_[5] = {};
    std::atomic<double> mBpm_{0}, mPpq_{0}, mBar_{0}, mCs_{0}, mCe_{0}, mJumpFrom_{0}, mJumpTo_{0};
    std::atomic<int> mJumps_{0};
    double mLastPpq_ = -1;
    struct MRec { uint8_t a, b, c; };
    MRec mMidi_[256] = {};
    std::atomic<uint32_t> mMidiW_{0};
    uint32_t mMidiR_ = 0; int mJumpsSeen_ = 0; double mLastLog_ = 0; FILE* mLog_ = nullptr;
    void measurePass(double t)
    {
        if (mLog_ && !mLoadLogged_ && mFirstBlock_.load() > 0)   // load timing, once: constructor phases, prepare, first audio block
        {
            mLoadLogged_ = true;
            std::fprintf(mLog_, "%.3f LOAD constructor %.0f ms (params %.0f, samples %.0f, stretch %.0f, effects %.0f, rest %.0f); constructor end -> prepare %.0f ms; prepare -> first block %.0f ms; texts asked before prepare %u, before first block %u\n",
                         t / 1000.0, mCt_[5] - mCt_[0], mCt_[1] - mCt_[0], mCt_[2] - mCt_[1], mCt_[3] - mCt_[2], mCt_[4] - mCt_[3], mCt_[5] - mCt_[4],
                         mPrep_.load() - mCt_[5], mFirstBlock_.load() - mPrep_.load(), mFmtAtPrep_.load(), mFmtAtBlock_.load());
            std::fflush(mLog_);
        }
        if (!mLog_)   // one file per instance (several driftLoops run at once)
        {
            static std::atomic<int> instances{0};
            const int k = ++instances;
            char fn[64]; std::snprintf(fn, sizeof fn, "/tmp/driftloop-measure-%d.log", k);
            mLog_ = std::fopen(fn, "a"); if (!mLog_) return; std::fprintf(mLog_, "%.3f start (instance %d)\n", t / 1000.0, k);
        }
        const uint32_t w = mMidiW_.load(std::memory_order_acquire);
        for (; mMidiR_ != w; ++mMidiR_) { const MRec& m = mMidi_[mMidiR_ & 255]; std::fprintf(mLog_, "%.3f midi %02x %d %d\n", t / 1000.0, m.a, m.b, m.c); }
        const int j = mJumps_.load();
        if (j != mJumpsSeen_) { mJumpsSeen_ = j; std::fprintf(mLog_, "%.3f JUMP %d ppq %.4f -> %.4f\n", t / 1000.0, j, mJumpFrom_.load(), mJumpTo_.load()); }
        if (t - mLastLog_ >= 1000)
        {
            mLastLog_ = t;
            std::fprintf(mLog_, "%.3f tr valid=%d play=%d cyc=%d tv=%d pv=%d bpm=%.3f ppq=%.4f bar=%.4f cs=%.4f ce=%.4f\n", t / 1000.0,
                         (int)mTr_[0].load(), (int)mTr_[1].load(), (int)mTr_[2].load(), (int)mTr_[3].load(), (int)mTr_[4].load(),
                         mBpm_.load(), mPpq_.load(), mBar_.load(), mCs_.load(), mCe_.load());
        }
        // formatValue calls: probes one by one, everything else as counts per second
        const uint32_t fw = mFmtW_.load(std::memory_order_acquire);
        for (; mFmtR_ != fw; ++mFmtR_)
        {
            const FRec& r = mFmt_[mFmtR_ & 4095];
            if (r.idx <= -1000) std::fprintf(mLog_, "%.3f WRITE probe %d = %.3f\n", t / 1000.0, -1000 - r.idx - kProbe0 + 1, r.t);
            else if (r.idx >= kProbe0 && r.idx < kProbe0 + 16) std::fprintf(mLog_, "%.3f text probe %d (at %.3f)\n", t / 1000.0, r.idx - kProbe0 + 1, r.t / 1000.0);
            else if (r.idx == kSeen) ++mSeenN_;
            else { ++mFmtCount_; if (r.idx >= 0 && r.idx < kNumParams) mFmtLast_ = r.idx; }
        }
        if (!mSeg_.load() && t - mSegTry_ >= 1000)   // live input test: the segment of driftLoop In, once it exists
        {
            mSegTry_ = t;
            if (const livein::Segment* sg = livein::openReader(0)) { mSeg_.store(sg, std::memory_order_release); std::fprintf(mLog_, "%.3f LIVE segment found (writers %u)\n", t / 1000.0, sg->h.writers.load()); }
        }
        if (mSeg_.load() && t - mSegLog_ >= 1000)
        {
            mSegLog_ = t;
            const livein::Segment* sg = mSeg_.load();
            std::fprintf(mLog_, "%.3f LIVE blocks %d advance/block %lld..%lld frames, effect ran %.2f..%.2f ms before driftLoop, input peak %.4f, writers %u, writePos %llu\n",
                         t / 1000.0, mSegBlocks_, (long long)mSegAdvMin_, (long long)mSegAdvMax_, mSegSinceMin_, mSegSinceMax_, mSegPeak_, sg->h.writers.load(),
                         (unsigned long long)sg->h.writePos.load());
            mSegBlocks_ = 0; mSegAdvMin_ = 1 << 30; mSegAdvMax_ = -(1 << 30); mSegSinceMin_ = 1e9; mSegSinceMax_ = -1e9; mSegPeak_ = 0.0f;   // (a race with the audio thread: test log only)
        }
        if (t - mSeenLog_ >= 1000) { mSeenLog_ = t; std::fprintf(mLog_, "%.3f SEEN %d\n", t / 1000.0, mSeenN_); mSeenN_ = 0; }
        if (focus() != mFocusSeen_) { mFocusSeen_ = focus(); std::fprintf(mLog_, "%.3f FOCUS voice %d\n", t / 1000.0, mFocusSeen_ + 1); }
        if (page_.load() != mPageSeen_) { mPageSeen_ = page_.load(); std::fprintf(mLog_, "%.3f PAGE %d\n", t / 1000.0, mPageSeen_); }
        if (t - mFmtLog_ >= 1000)
        {
            std::fprintf(mLog_, "%.3f audio frames %d proc max %.2f ms gap max %.2f ms late calls %d | updates %d/s max/pass %d\n", t / 1000.0, mFrames_.load(),
                         mProcMax_.exchange(0.0), mGapMax_.exchange(0.0), mGaps_.exchange(0), mNotSec_, mNotPassMax_);
            mNotSec_ = 0; mNotPassMax_ = 0;
        }
        if (t - mFmtLog_ >= 1000) { mFmtLog_ = t; if (mFmtCount_) std::fprintf(mLog_, "%.3f texts %d (last %d %s)\n", t / 1000.0, mFmtCount_, mFmtLast_, param(mFmtLast_).name.c_str()); mFmtCount_ = 0; }
        std::fflush(mLog_);
    }
    struct FRec { int idx; double t; };
    std::atomic<double> mProcMax_{0}, mGapMax_{0}, mLastStart_{0};
    std::atomic<int> mFrames_{0}, mGaps_{0};
    int mNotPass_ = 0, mNotPassMax_ = 0, mNotSec_ = 0, mFocusSeen_ = -1, mPageSeen_ = -1;
    std::atomic<const livein::Segment*> mSeg_{nullptr};
    uint64_t mSegLastW_ = 0;
    int64_t mSegAdvMin_ = 1 << 30, mSegAdvMax_ = -(1 << 30);
    double mSegSinceMin_ = 1e9, mSegSinceMax_ = -1e9, mSegTry_ = 0, mSegLog_ = 0;
    float mSegPeak_ = 0.0f;
    int mSegBlocks_ = 0;
    FRec mFmt_[4096];
    std::atomic<uint32_t> mFmtW_{0};
    uint32_t mFmtR_ = 0;
    int mFmtCount_ = 0, mFmtLast_ = 0, mSeenN_ = 0;
    double mCt_[6] = {};
    std::atomic<double> mPrep_{0}, mFirstBlock_{0};
    std::atomic<uint32_t> mFmtAtPrep_{0}, mFmtAtBlock_{0};
    bool mLoadLogged_ = false;
    double mSeenBump_ = 0, mSeenLog_ = 0;
    double mFmtLog_ = 0;
#endif

    void workerLoop()
    {
        workerId_ = std::this_thread::get_id();
        double lastNotify = 0, lastFlush = 0;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (foreign_.exchange(0, std::memory_order_relaxed) > 40) { loadedAt_.store(nowMs()); restoredAt_.store(nowMs()); }
            const double tl = loadedAt_.load();
            if (tl > 0 && nowMs() - tl < 300.0)   // a state save / load: the display and the mirrors hold still
            {
                mirFocus_ = -1;
                gesturePass(nowMs() - restoredAt_.load() >= 300.0);   // gesture pads never wait (a recording keeps its timing); touches are handled after the hold
                continue;
            }
            if (tl > 0)
            {
                loadedAt_.store(0); mirFocus_ = -1;
                recMirF_ = -1;
                if (nowMs() - restoredAt_.load() < 2000.0) { show(kRecClr, 0.0f); show(kReload, 0.0f); show(kQClr0, 0.0f); show(kQClr0 + 1, 0.0f); }   // after a load: REC, CLEAR and RELOAD are taps: a project saved with them on must not act on load
                for (int i = 0; i < kNumParams; ++i) seen_[i] = getNormalised(i);
            }
            stagedPass();
            freeRetired();
            seqBus_.tick();   // seqSwitch: the bus and this instance's time stamp (user 2026-12-14)
            touchPass();
            msegPass(focus());
            bitPass();   // the MSEG editor every 5 ms, as the other touch areas: a short tap is not lost (user 2026-12-13)
            tuningPass();   // 0.4.0: the TUNING list (touches every 5 ms, as the other lists)
            gesturePass();
            glidePass();
            clearPass();
            learnPass();
            syncMirrors();
            syncRateTime();
            recPass();
            padPass();
            const double t = nowMs();
#ifdef DL_MEASURE
            measurePass(t);
#endif
            if (t >= nextHeads_)
            {
                nextHeads_ = (t - nextHeads_ > 200.0) ? t + kHeadsPeriod : nextHeads_ + kHeadsPeriod;
                headsPass();
            }
            if (t - lastNotify >= 30)
            {
                lastNotify = t;
                displayPass();
            }
            if (t - lastFlush >= kNotifyMs)
            {
                lastFlush = t;
                flush();
            }
        }
    }

    // ---- ROLLING: the region trails the write head. Positions are unwrapped frames (ring index = position mod the
    // buffer length), so the region can run across the buffer's end. A head that leaves the region jumps one region
    // length (Ping: turns where it runs into an edge), crossfaded over the SETUP Crossfade in time. Rand Pos is ignored;
    // Loop-synced envelopes run on their Free TIME. ----
    bool rollingOf(int v, const Sample& s) const { return s.live && s.len() > 0 && getInt(cv(v, cMode)) == 1; }
    // the region [A, E): E = the write head - Start x (buffer - region), A = E - Length x buffer (at least 50 ms)
    void rollRegion(int v, const Sample& s, double wAbs, double& A, double& E, int mode) const
    {
        auto rd = [&](int i) { return mode == 1 ? gm(i) : mode == 2 ? gd(i) : get(i); };
        const double Lb = s.len();
        const double len = std::max(std::min(Lb, kMinLoopSec * s.rate), std::min(Lb, (double)rd(vp(v, fLen)) * Lb));
        E = wAbs - (double)rd(vp(v, fStart)) * (Lb - len);
        A = E - len;
    }
    static double ringIdx(double u, double Lb) { double x = std::fmod(u, Lb); if (x < 0) x += Lb; return x; }
    static float atRing(const std::vector<float>& ch, double u, double Lb)
    {
        const double x = ringIdx(u, Lb);
        const int i = std::min((int)x, (int)Lb - 1);
        const int j = i + 1 >= (int)Lb ? 0 : i + 1;
        return ch[(size_t)i] + (ch[(size_t)j] - ch[(size_t)i]) * (float)(x - i);
    }
    // a head enters ROLLING: its ring position becomes the unwrapped position within one buffer length before E
    static double unwrapBefore(double ringPos, double E, double Lb) { return E - ringIdx(E - ringPos, Lb); }
    // one frame of a ROLLING head: the sample (out != nullptr) and the move. regionVel: frames the region moves per frame
    // (1 while REC writes, 0 frozen; the STRETCH virtual signal: 0 within a block)
    void rollStep(Voice& vo, int v, const Sample& s, double A, double E, double regionVel, double ratio, double fxF, int dmode, bool rec,
                  float* ol, float* orr)
    {
        const double Lb = s.len(), len = std::max(1.0, E - A);
        if (vo.pos < A - len || vo.pos > E + len) { vo.pos = vo.dir > 0 ? A : E - 1; vo.fading = false; }   // far out (a knob moved the region)
        const double vel = ratio * vo.dir;
        if (ol)
        {
            const bool st = s.stereo();
            float l = atRing(s.l, vo.pos, Lb), r = st ? atRing(s.r, vo.pos, Lb) : l;
            if (rec) { const float g = recGain(v, ringIdx(vo.pos, Lb), vel); l *= g; r *= g; }
            if (vo.fading)
            {
                const float w = (float)vo.rdone / (float)std::max(1, vo.rfx);
                float ql = atRing(s.l, vo.rq, Lb), qr = st ? atRing(s.r, vo.rq, Lb) : ql;
                if (rec) { const float g = recGain(v, ringIdx(vo.rq, Lb), ratio * vo.rdir); ql *= g; qr *= g; }
                const float g0 = std::sqrt(1.0f - w), g1 = std::sqrt(w);
                l = l * g0 + ql * g1; r = r * g0 + qr * g1;
            }
            *ol = l; *orr = r;
        }
        vo.pos += vel;
        if (vo.fading)
        {
            vo.rq += ratio * vo.rdir;
            if (++vo.rdone >= vo.rfx) { vo.pos = vo.rq; vo.dir = vo.rdir; vo.fading = false; ++vo.cycles; }
            return;
        }
        const double rel = vel - regionVel;
        double t = 1e300;   // output frames until the head leaves the region
        if (rel > 1e-9) t = (E - vo.pos) / rel;
        else if (rel < -1e-9) t = (vo.pos - A) / -rel;
        const bool turn = dmode == 2 && ((rel > 0 && vo.dir > 0) || (rel < 0 && vo.dir < 0));   // Ping: it runs into the edge
        if (t <= fxF && fxF >= 1.0)
        {
            vo.fading = true; vo.rfx = std::max(1, (int)std::floor(t)); vo.rdone = 0;
            if (turn) { vo.rq = vo.pos; vo.rdir = -vo.dir; }
            else { vo.rq = rel > 0 ? vo.pos - len : vo.pos + len; vo.rdir = vo.dir; }
        }
        else if (t <= 0.0)
        {
            if (turn) vo.dir = -vo.dir; else vo.pos += rel > 0 ? -len : len;
            ++vo.cycles;
        }
    }
    // the VARI voice in ROLLING (renderVoice's job: writes before reads, envelopes on their Free TIME, level, pan)
    void renderRolling(int v, Voice& vo, const Sample* s, float* outL, float* outR, float* gainL, float* gainR, int n, const SnapTable* snap,
                       const float* pg, bool silent)
    {
        Rec& R = rec_[v];
        const double Lb = s->len();
        const int dmode = getInt(vp(v, fDir));
        if (!vo.rollMode || !vo.init)
        {
            double A, E; rollRegion(v, *s, R.wAbs, A, E, 1);
            vo.pos = unwrapBefore(vo.init ? vo.pos : A, E, Lb);
            vo.init = vo.rollMode = true; vo.fading = false;
            vo.dir = dmode == 1 ? -1 : 1;
            vo.rng = 0x9E3779B9u * (uint32_t)(v + 1);
        }
        if (dmode != 2) { if (vo.dir != (dmode == 1 ? -1 : 1)) vo.fading = false; vo.dir = dmode == 1 ? -1 : 1; }
        const double target = speedRatio(gm(vp(v, fSpeed)), getInt(vp(v, fSnap)) == 1 ? snap : nullptr) * (s->rate / sr_);
        const double r0 = vo.ratio, r1 = target;
        vo.ratio = target;
        const float lvy = gm(vp(v, fLevel));
        const float lvlT = lvy * lvy;
        const float pan = gm(vp(v, fPan)) * 0.01f;
        const float th = (pan + 1.0f) * 0.25f * 3.14159265f;
        const float pLT = std::cos(th), pRT = std::sin(th);
        const float l0 = vo.lvl, pl0 = vo.panL, pr0 = vo.panR;
        const bool stereo = s->stereo();
        EnvBlk eb[2];
        for (int e = 0; e < 2; ++e) { loadEnv(e, v, eb[e]); eb[e].free = true; }
        const bool panEnv = !stereo;
        const double fxF = get(kXfade) * 0.001 * sr_;
        const bool rec = s->live && R.on;
        const float inv = 1.0f / (float)n;
        float ephase = 0.0f, pphase = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const float t = (i + 1) * inv;
            const double ratio = r0 + (r1 - r0) * t;
            if (rec) recWrite(v, chunkOff_ + i);
            double A, E; rollRegion(v, *s, R.wAbs, A, E, 1);
            const double rv = R.on ? 1.0 : 0.0;
            if (silent) { rollStep(vo, v, *s, A, E, rv, ratio, fxF, dmode, false, nullptr, nullptr); continue; }
            float sl, sr;
            rollStep(vo, v, *s, A, E, rv, ratio, fxF, dmode, rec, &sl, &sr);
            ephase = envPhase(eb[0], vo, 0, 0.0f);
            const float env = envValue(eb[0], ephase);
            float gl, gr;
            if (panEnv)
            {
                pphase = envPhase(eb[1], vo, 1, 0.0f);
                if ((i & 15) == 0)
                {
                    const float off = (envValue(eb[1], pphase) - 0.5f) * 2.0f;
                    const float pt = std::max(-1.0f, std::min(1.0f, pan + off));
                    const float th2 = (pt + 1.0f) * 0.25f * 3.14159265f;
                    vo.dPanL = (std::cos(th2) - vo.panL2) * (1.0f / 16.0f);
                    vo.dPanR = (std::sin(th2) - vo.panR2) * (1.0f / 16.0f);
                }
                vo.panL2 += vo.dPanL; vo.panR2 += vo.dPanR;
                gl = vo.panL2; gr = vo.panR2;
            }
            else { gl = pl0 + (pLT - pl0) * t; gr = pr0 + (pRT - pr0) * t; vo.panL2 = gl; vo.panR2 = gr; vo.dPanL = vo.dPanR = 0.0f; }
            const float lv = l0 + (lvlT - l0) * t;
            const float g = pg[i] * env;
            outL[i] += sl * g;
            outR[i] += sr * g;
            gainL[i] = lv * gl; gainR[i] = lv * gr;
        }
        if (silent)
        {
            for (int e = 0; e < 2; ++e) { vo.efree[e] += eb[e].step * n; vo.efree[e] -= std::floor(vo.efree[e]); }
            ephase = (float)vo.efree[0]; pphase = (float)vo.efree[1];
            vo.panL2 = pLT; vo.panR2 = pRT; vo.dPanL = vo.dPanR = 0.0f;
        }
        envPhase_[v].store(ephase);
        panPhase_[v].store(pphase);
        stereo_[v].store(stereo);
        vo.lvl = lvlT; vo.panL = pLT; vo.panR = pRT;
        playing_[v].store(vo.gate && !silent);
        posFrames_[v].store(ringIdx(vo.pos, Lb));
    }

    // ---- live recording (REC page; the input comes from the 'driftLoop In' effect through common/live_in.h) ----
    // Each voice gets a 60 s buffer at its first REC: a Sample marked live. The worker allocates and fills it; from then on
    // the audio thread is the only writer of its data, length and write head. REC makes the buffer the voice's sample: a
    // copy of the voice's file (resampled to 44.1 kHz, cut to BUF LEN) or empty (the first take grows up to BUF LEN, then
    // the write head wraps). LOOP: the write head runs at 1x through the whole buffer from the loop start and wraps at the
    // buffer end; new = old x FEEDBACK + input. The start and the end of a take fade over FADE (no seam in the buffer).
    // A play head that crosses the write head dips for 2 x FADE (drec::crossGain). A take ends with a WAV file.
    static constexpr int kRecCap = 60 * 44100;
    static constexpr int kInMax = 4096;
    std::string recDir_ = "/storage/driftLoop Recordings";   // the takes (internal storage; the tests use a temporary folder)
    struct Rec
    {
        bool on = false;          // the write head runs (also during the stop fade)
        bool stopping = false;    // the stop fade runs; then the take ends
        bool growing = false;     // the first take of an empty buffer: the length grows with the write head
        double w = 0;             // write head (frame)
        double wAbs = 0;          // write head in unwrapped frames (ROLLING: wAbs mod the length = w)
        float g = 0, gStep = 0;   // write gain (the seam fades in at the start, out at the stop)
        float fb = 0.75f;         // FEEDBACK
        float fbSm = 0.75f;       // FEEDBACK as written, after a 50 ms smoothing (user 2026-12-16): a change makes no step in the buffer
        float fadeF = 220;        // FADE in frames
        int in = 0;               // INPUT at the take start (0 IN 1, 1 IN 2, 2 STEREO)
        int maxLen = 0;           // BUF LEN in frames at the take start
        int done = 0, n = 0;      // frames of this block written / in this block
    };
    Rec rec_[kVoices];
    static constexpr float kFbSmA = 4.5341e-4f;   // 1 - exp(-1 / (0.050 s x 44100)): Rec Feedback, 50 ms
    float inL_[kInMax] = {}, inR_[kInMax] = {};
    drec::Reader reader_;
    int chunkOff_ = 0;
    std::atomic<const livein::Segment*> seg_{nullptr};
    std::unique_ptr<Sample> recMem_[kVoices];          // worker: the buffers (kept while the plugin lives)
    std::atomic<Sample*> recBuf_[kVoices] = {};        // the buffers, for the audio thread
    std::atomic<int> recWant_[kVoices] = {};           // REC wanted (button: worker; pads 13-16: audio thread)
    std::atomic<int> recPrep_[kVoices] = {};           // audio -> worker: make the buffer the voice's sample
    std::atomic<int> recState_[kVoices] = {};          // audio -> display: 0 off, 1 recording, 2 waiting (bar, buffer)
    std::atomic<double> recW_[kVoices] = {};           // audio -> display: write head (frame)
    std::atomic<bool> recRun_[kVoices] = {};           // audio -> worker: the write head runs
    std::atomic<double> recWAbs_[kVoices] = {};        // audio -> worker: the write head in unwrapped frames (ROLLING)
    std::atomic<int> extendReq_[kVoices] = {};         // audio -> worker: ROLLING needs the buffer at BUF LEN first
    std::atomic<int> lenReq_[kVoices];                  // worker -> audio: new length (BUF LEN) while REC is off; -1 none
    std::atomic<int> takeEnd_[kVoices] = {};           // audio -> worker: a take ended (its file is written)
    std::atomic<bool> snapBusy_[kVoices] = {};         // the worker copies the buffer for the file: a new take waits
    std::atomic<int> clearReq_[kVoices] = {};          // CLEAR: 1 = the worker asks, 2 = the audio thread stopped the take
    std::atomic<double> swapScale_[kVoices] = {};      // worker -> audio: the file became the buffer (position scale)
    std::atomic<int> forceStop_[kVoices] = {};         // worker -> audio: stop the take now (its fade, no SYNC wait): RELOAD
    std::atomic<int> discard_[kVoices] = {};           // worker -> audio: the take that stops now is not saved (RELOAD)
    std::string origPath_[kVoices];                    // the file (not a take) the voice played before REC; "" = none (browseM_)
    std::shared_ptr<Sample> origKeep_[kVoices];        // worker: that file kept in memory, so RELOAD is instant
    std::string origKeepPath_[kVoices];                // worker: the path origKeep_ belongs to
    bool reloadPending_[kVoices] = {};
    float lastBuf_[kVoices] = {-1, -1, -1, -1};        // worker: BUF LEN when the buffer length was last set
    double rollVk_[kVoices] = {}, rollTm_[kVoices] = {1, 1, 1, 1};   // audio: STRETCH in ROLLING, the virtual clock

    // the voice's sample became its REC buffer (a copy of the file it played): the play position stays (scaled)
    bool swapKeep(int v, Voice& vo, const Sample* s)
    {
        const double k = swapScale_[v].load(std::memory_order_acquire);
        if (!s || !s->live || k <= 0.0 || !vo.init) return false;
        vo.pos *= k; vo.a *= k; vo.b *= k; vo.na *= k; vo.nb *= k; vo.fx *= k;
        return true;
    }

    // audio thread, block start: REC requests (button, pads, SYNC), BUF LEN, CLEAR
    void recBlock(int v, int n, bool playing, bool barNow)
    {
        Rec& R = rec_[v];
        R.n = std::min(n, kInMax); R.done = 0;
        Sample* B = recBuf_[v].load(std::memory_order_acquire);
        const bool live = B && sampleOf(v) == B;
        if (clearReq_[v].load(std::memory_order_acquire) == 1) { R.on = R.stopping = false; recWant_[v].store(0); clearReq_[v].store(2, std::memory_order_release); }
        if (R.on && !live) endTake(v);   // the voice got another file during a take: the take ends here (and is saved)
        const int want = recWant_[v].load(std::memory_order_relaxed);
        if (!live)
        {
            if (want) recPrep_[v].store(1, std::memory_order_release);
            recState_[v].store(want ? 2 : 0, std::memory_order_relaxed);
            R.done = R.n;
            return;
        }
        if (!R.on)
        {
            const int lr = lenReq_[v].exchange(-1);
            if (lr >= 0) { B->setLen(lr); if (R.w >= lr) R.w = 0; R.wAbs = R.w; }
        }
        const bool sync = playing && getInt(cv(v, cSync)) == 1;
        if (want && !R.on)
        {
            const bool rolling = getInt(cv(v, cMode)) == 1;
            const int maxLen = std::max(44100, std::min(kRecCap, (int)std::lround(get(cv(v, cBuf)) * 44100.0)));
            if (rolling && B->len() < maxLen) extendReq_[v].store(1, std::memory_order_release);   // the worker makes the ring
            else if (!snapBusy_[v].load(std::memory_order_acquire) && (!sync || barNow)) startTake(v, *B);
        }
        else if (!want && R.on && !R.stopping && (!sync || barNow || forceStop_[v].load(std::memory_order_relaxed))) { R.stopping = true; R.gStep = -1.0f / R.fadeF; }
        if (!R.on) forceStop_[v].store(0, std::memory_order_relaxed);
        if (R.on && !R.stopping) { R.fb = get(cv(v, cFb)) * 0.01f; R.fadeF = std::max(1.0f, get(cv(v, cFade)) * 44.1f); }
        recState_[v].store(R.on && !R.stopping ? (want ? 1 : 2) : (want ? 2 : 0), std::memory_order_relaxed);
    }
    void startTake(int v, Sample& B)
    {
        Rec& R = rec_[v];
        R.fb = get(cv(v, cFb)) * 0.01f;
        R.fbSm = R.fb;
        R.fadeF = std::max(1.0f, get(cv(v, cFade)) * 44.1f);
        R.in = getInt(cv(v, cIn));
        R.maxLen = std::max(44100, std::min(kRecCap, (int)std::lround(get(cv(v, cBuf)) * 44100.0)));
        const int len = B.len();
        if (getInt(cv(v, cMode)) == 1)   // ROLLING: the write head goes on where it stopped (the ring keeps its history)
        {
            R.growing = false;
            if (R.w >= len) R.w = 0;
        }
        else
        {
            R.growing = len < 2;
            if (R.growing) { B.setLen(0); R.w = 0; R.wAbs = 0; }
            else { double a, b; loopFrames(v, B, a, b); R.w = std::floor(std::max(0.0, std::min(a, (double)len - 1))); R.wAbs = R.w; }
        }
        if (R.in == 2 && !B.stereo()) B.setStereo(true);   // a mono buffer holds r = l: a STEREO take makes it stereo
        R.on = true; R.stopping = false; R.g = 0.0f; R.gStep = 1.0f / R.fadeF;
    }
    void endTake(int v)
    {
        Rec& R = rec_[v];
        R.on = R.stopping = false;
        if (discard_[v].exchange(0, std::memory_order_acq_rel)) return;   // RELOAD: the take is not saved
        snapBusy_[v].store(true, std::memory_order_relaxed);
        takeEnd_[v].store(1, std::memory_order_release);
    }
    // audio thread: frame i of the block (i = the next frame to write)
    void recWrite(int v, int i)
    {
        Rec& R = rec_[v];
        if (!R.on || i != R.done || i >= R.n) return;
        Sample& B = *recBuf_[v].load(std::memory_order_relaxed);
        int len = B.len();
        if (R.growing)
        {
            if (len < R.maxLen) { B.setLen(++len); R.w = len - 1; }
            else { R.growing = false; R.w = 0; }
        }
        const int k = std::max(0, std::min((int)R.w, len - 1));
        const float il = R.in == 1 ? inR_[i] : inL_[i];
        const float ir = R.in == 2 ? inR_[i] : il;
        R.g = std::max(0.0f, std::min(1.0f, R.g + R.gStep));
        R.fbSm += (R.fb - R.fbSm) * kFbSmA;
        const float keep = 1.0f - R.g + R.g * R.fbSm;   // g 0: the old audio stays; g 1: x FEEDBACK
        const float nl = B.l[(size_t)k] * keep + il * R.g, nr = B.r[(size_t)k] * keep + ir * R.g;
        stf(&B.l[(size_t)k], nl); stf(&B.r[(size_t)k], nr);
        const size_t pb = (size_t)k / Sample::kPeakBlock;   // waveform: a peak block starts again when the write head enters it
        const float a = std::max(std::fabs(nl), std::fabs(nr));
        stf(&B.peak[pb], k % Sample::kPeakBlock == 0 ? a : std::max(ldf(&B.peak[pb]), a));
        R.w = k + 1;
        R.wAbs += 1.0;
        if (!R.growing && R.w >= len) R.w = 0;
        ++R.done;
        if (R.stopping && R.g <= 0.0f) endTake(v);
    }
    // audio thread, after the voice's render: the frames of this chunk it did not write
    void recFinish(int v, int m)
    {
        Rec& R = rec_[v];
        while (R.on && R.done < chunkOff_ + m && R.done < R.n) recWrite(v, R.done);
        if (R.done < chunkOff_ + m) R.done = std::min(R.n, chunkOff_ + m);
        recW_[v].store(R.w, std::memory_order_relaxed);
        recRun_[v].store(R.on, std::memory_order_relaxed);
        recWAbs_[v].store(R.wAbs, std::memory_order_relaxed);
    }
    float recGain(int v, double pos, double vel) const
    {
        const Rec& R = rec_[v];
        const Sample* B = recBuf_[v].load(std::memory_order_relaxed);
        if (!R.on || !B) return 1.0f;
        return drec::crossGain(drec::ringDist(pos - R.w, (double)B->len()), vel, R.fadeF);
    }

    // ---- worker side ----
    struct SaveJob { int v = 0; std::string path; std::vector<float> l, r; bool del = false; };   // del: delete the file instead
    struct SaveDone { int v; std::string path; bool ok; };
    std::thread saver_;
    std::mutex saveM_;
    std::condition_variable saveCv_;
    std::deque<SaveJob> jobs_;
    std::vector<SaveDone> saved_;
    bool saveQuit_ = false;
    double segTry_ = -1e9;
    int recMirF_ = -1, recMirSeen_ = -1;
    int oldN_ = 0;

    void saverLoop()   // its own thread: a 60 s stereo file is 21 MB (the worker keeps the display and touches going)
    {
        for (;;)
        {
            SaveJob j;
            {
                std::unique_lock<std::mutex> l(saveM_);
                saveCv_.wait(l, [&] { return saveQuit_ || !jobs_.empty(); });
                if (jobs_.empty()) return;
                j = std::move(jobs_.front());
                jobs_.pop_front();
            }
            if (j.del) { std::remove(j.path.c_str()); std::remove((j.path + ".tmp").c_str()); continue; }   // RELOAD: the discarded take's file
            ::mkdir(recDir_.c_str(), 0777);
            const bool ok = drec::writeWav(j.path, j.l.data(), j.r.empty() ? nullptr : j.r.data(), (uint32_t)j.l.size(), 44100);
            std::lock_guard<std::mutex> l(saveM_);
            saved_.push_back({j.v, j.path, ok});
        }
    }
    // a take ended: copy the buffer (a new take waits for this), then the saver writes the file
    void recSnapshot(int v)
    {
        Sample* B = recMem_[v].get();
        if (!B) { snapBusy_[v].store(false); return; }
        SaveJob j;
        j.v = v;
        const int len = B->len();
        j.l.resize((size_t)len);
        for (int i = 0; i < len; ++i) j.l[(size_t)i] = ldf(&B->l[(size_t)i]);
        if (B->stereo()) { j.r.resize((size_t)len); for (int i = 0; i < len; ++i) j.r[(size_t)i] = ldf(&B->r[(size_t)i]); }
        snapBusy_[v].store(false, std::memory_order_release);
        if (len < 2) return;
        std::string cur;
        { std::lock_guard<std::mutex> l(browseM_); cur = vpath_[v]; }
        const std::string dir = recDir_ + "/";
        if (cur.compare(0, dir.size(), dir) == 0 && displayName(cur).compare(0, 9, "LiveLoop-") == 0) j.path = cur;   // overwrite
        else
        {
            const std::time_t now = std::time(nullptr);
            std::tm lt{};
            localtime_r(&now, &lt);
            char b[48];
            std::strftime(b, sizeof b, "LiveLoop-%Y%m%d-%H%M%S", &lt);
            j.path = dir + b + "-Voice" + std::to_string(v + 1) + ".wav";
        }
        std::lock_guard<std::mutex> l(saveM_);
        jobs_.push_back(std::move(j));
        saveCv_.notify_one();
    }
    // REC asked on a voice whose sample is not its buffer yet: allocate (first time), copy the file in, swap
    void recPrepare(int v)
    {
        if (!recMem_[v])
        {
            auto b = std::make_unique<Sample>();
            b->l.assign(kRecCap, 0.0f); b->r.assign(kRecCap, 0.0f);   // zero-filled here, so the audio thread never touches new pages
            b->peak.assign(kRecCap / Sample::kPeakBlock + 1, 0.0f);
            b->rate = 44100.0; b->live = true;
            recMem_[v] = std::move(b);
        }
        Sample* B = recMem_[v].get();
        const Sample* src = sampleOf(v);
        if (src && src != B)   // the file the voice plays now is the original for RELOAD unless it is a take
        {
            std::string cur;
            { std::lock_guard<std::mutex> l(browseM_); cur = vpath_[v]; }
            if (!cur.empty() && resolve(cur).compare(0, recDir_.size() + 1, recDir_ + "/") != 0)
            {
                { std::lock_guard<std::mutex> l(browseM_); origPath_[v] = cur; }
                origKeep_[v].reset(); origKeepPath_[v] = cur;
                for (auto& e : cache_) if (e.second.get() == src) origKeep_[v] = e.second;
            }
        }
        const float bufS = get(cv(v, cBuf));
        const int maxLen = std::max(44100, std::min(kRecCap, (int)std::lround(bufS * 44100.0)));
        int len = 0;
        double scale = 0.0;
        if (src && src != B)
        {
            const double k = 44100.0 / src->rate;
            len = std::min(maxLen, (int)std::floor(src->len() * k));
            const bool st = src->stereo();
            for (int i = 0; i < len; ++i)
            {
                const double pos = i / k;
                const float l = src->at(src->l, pos);
                B->l[(size_t)i] = l; B->r[(size_t)i] = st ? src->at(src->r, pos) : l;
            }
            B->setStereo(st);
            scale = k;
        }
        else B->setStereo(false);
        for (int pb = 0; pb * Sample::kPeakBlock < std::max(len, 1); ++pb)
        {
            float pk = 0.0f;
            for (int i = pb * Sample::kPeakBlock; i < std::min(len, (pb + 1) * Sample::kPeakBlock); ++i)
                pk = std::max(pk, std::max(std::fabs(B->l[(size_t)i]), std::fabs(B->r[(size_t)i])));
            B->peak[(size_t)pb] = pk;
        }
        B->setLen(len);
        lastBuf_[v] = bufS;
        swapScale_[v].store(scale, std::memory_order_release);
        recBuf_[v].store(B, std::memory_order_release);
        const Sample* old = vsmp_[v].load();
        vsmp_[v].store(B, std::memory_order_release);   // the voice plays the buffer; its path stays until the take's file exists
        vsecs_[v].store(len / 44100.0);
        missing_[v].store(false);
        if (old && old != B) retire(old);
        recPrep_[v].store(0, std::memory_order_release);
    }
    void emptyVoice(int v)   // CLEAR: no file, no audio (the next take grows from 0); RELOAD still brings back the original
    {
        {   // a plain file (not a take) that the voice plays now becomes the original
            std::string cur;
            { std::lock_guard<std::mutex> l(browseM_); cur = vpath_[v]; }
            const Sample* src = sampleOf(v);
            if (!cur.empty() && src && !src->live && resolve(cur).compare(0, recDir_.size() + 1, recDir_ + "/") != 0)
            {
                { std::lock_guard<std::mutex> l(browseM_); origPath_[v] = cur; }
                origKeep_[v].reset(); origKeepPath_[v] = cur;
                for (auto& e : cache_) if (e.second.get() == src) origKeep_[v] = e.second;
            }
        }
        const Sample* old = vsmp_[v].load();
        vsmp_[v].store(nullptr, std::memory_order_release);
        { std::lock_guard<std::mutex> l(browseM_); vpath_[v].clear(); }
        vsecs_[v].store(0.0);
        missing_[v].store(false);
        if (old && !old->live) retire(old);
        setVoiceN(v, fSample, param(vp(v, fSample)).toNormalised((float)((getInt(vp(v, fSample)) + 1) % 128)));
    }
    bool recLocked(int v) const { return recState_[v].load(std::memory_order_relaxed) != 0 || recRun_[v].load(std::memory_order_relaxed); }
    void recPass()
    {
        const double t = nowMs();
        if (!seg_.load() && t - segTry_ >= 1000.0)
        {
            segTry_ = t;
            if (const livein::Segment* sg = livein::openReader(0)) seg_.store(sg, std::memory_order_release);
        }
        for (int v = 0; v < kVoices; ++v)
        {
            if (recPrep_[v].load(std::memory_order_acquire) == 1) recPrepare(v);
            if (takeEnd_[v].exchange(0, std::memory_order_acquire)) recSnapshot(v);
            if (clearReq_[v].load(std::memory_order_acquire) == 2) { emptyVoice(v); clearReq_[v].store(0); }
            if (extendReq_[v].load(std::memory_order_acquire) == 1 && recMem_[v] && lenReq_[v].load() < 0)
            {   // ROLLING on a buffer shorter than BUF LEN: silence up to BUF LEN, then the take starts
                Sample* E = recMem_[v].get();
                const float bufS = get(cv(v, cBuf));
                const int nl = std::max(44100, std::min(kRecCap, (int)std::lround(bufS * 44100.0))), ol = E->len();
                for (int i = ol; i < nl; ++i) { stf(&E->l[(size_t)i], 0.0f); stf(&E->r[(size_t)i], 0.0f); }
                for (int pb = ol / Sample::kPeakBlock; pb * Sample::kPeakBlock < nl; ++pb) if (pb * Sample::kPeakBlock >= ol) stf(&E->peak[(size_t)pb], 0.0f);
                lastBuf_[v] = bufS;
                lenReq_[v].store(nl, std::memory_order_release);
                extendReq_[v].store(0);
            }
            Sample* B = recMem_[v].get();
            if (B && sampleOf(v) == B)
            {
                vsecs_[v].store(B->len() / 44100.0);
                // BUF LEN turned (REC off): the buffer is cut, or gets silence at its end
                const float bufS = get(cv(v, cBuf));
                if (bufS != lastBuf_[v] && !recLocked(v) && B->len() > 0 && lenReq_[v].load() < 0)
                {
                    lastBuf_[v] = bufS;
                    const int nl = std::max(44100, std::min(kRecCap, (int)std::lround(bufS * 44100.0))), ol = B->len();
                    for (int i = ol; i < nl; ++i) { stf(&B->l[(size_t)i], 0.0f); stf(&B->r[(size_t)i], 0.0f); }
                    for (int pb = ol / Sample::kPeakBlock + (ol % Sample::kPeakBlock ? 1 : 0); pb * Sample::kPeakBlock < nl; ++pb) stf(&B->peak[(size_t)pb], 0.0f);
                    lenReq_[v].store(nl, std::memory_order_release);
                }
            }
        }
        {   // files written: the voice's file is now the take (if it still plays the buffer)
            std::vector<SaveDone> done;
            { std::lock_guard<std::mutex> l(saveM_); done.swap(saved_); }
            for (const SaveDone& d : done)
            {
                if (!d.ok) { setStatus("cannot write " + displayName(d.path)); continue; }
                auto it = cache_.find(d.path);   // an older copy of an overwritten file must not be loaded again
                if (it != cache_.end()) { cache_["\x01old" + std::to_string(++oldN_)] = it->second; cache_.erase(it); }
                if (sampleOf(d.v) == recMem_[d.v].get())
                {
                    { std::lock_guard<std::mutex> l(browseM_); vpath_[d.v] = d.path; }
                    setVoiceN(d.v, fSample, param(vp(d.v, fSample)).toNormalised((float)((getInt(vp(d.v, fSample)) + 1) % 128)));
                }
            }
        }
        const int f = focus();
        {   // REC button (the focused voice's mirror): a tap sets REC; the pads change it from the audio thread
            const int mv = getInt(cm(cRec)), w = recWant_[f].load();
            const bool hostBusy = foreign_.load(std::memory_order_relaxed) > 0;   // the host writes parameters now (a load?): taps wait
            if (f != recMirF_) { recMirF_ = f; show(cm(cRec), (float)w); recMirSeen_ = w; }
            else if (mv != recMirSeen_) { if (!hostBusy) { recWant_[f].store(mv); recMirSeen_ = mv; } }
            else if (w != mv) { show(cm(cRec), (float)w); recMirSeen_ = w; }
        }
        if (getInt(kReload) == 1 && foreign_.load(std::memory_order_relaxed) == 0)
        {   // RELOAD: a running take stops now (its fade) and is saved; then the voice plays its original file
            show(kReload, 0.0f);
            bool has;
            { std::lock_guard<std::mutex> l(browseM_); has = !origPath_[f].empty(); }
            if (has)
            {
                if (recLocked(f)) discard_[f].store(1, std::memory_order_release);   // a running take is not saved
                recWant_[f].store(0); forceStop_[f].store(1, std::memory_order_release); reloadPending_[f] = true;
            }
        }
        for (int v = 0; v < kVoices; ++v)
            if (reloadPending_[v] && !recRun_[v].load(std::memory_order_relaxed) && recState_[v].load(std::memory_order_relaxed) == 0)
            {
                reloadPending_[v] = false;
                std::string op;
                { std::lock_guard<std::mutex> l(browseM_); op = origPath_[v]; }
                if (op.empty()) continue;
                discard_[v].store(0, std::memory_order_relaxed);
                {   // the voice's take file is discarded: deleted (after any write still queued), unless another voice plays it
                    std::string cur;
                    { std::lock_guard<std::mutex> l(browseM_); cur = vpath_[v]; }
                    const std::string dir = recDir_ + "/";
                    if (cur.compare(0, dir.size(), dir) == 0 && displayName(cur).compare(0, 9, "LiveLoop-") == 0 && !pathInUse(cur, v))
                    {
                        auto it = cache_.find(cur);
                        if (it != cache_.end()) { cache_["\x01old" + std::to_string(++oldN_)] = it->second; cache_.erase(it); }
                        SaveJob j; j.v = v; j.path = cur; j.del = true;
                        std::lock_guard<std::mutex> l(saveM_);
                        jobs_.push_back(std::move(j));
                        saveCv_.notify_one();
                    }
                }
                if (origKeep_[v] && origKeepPath_[v] == op && cache_.find(resolve(op)) == cache_.end()) cache_[resolve(op)] = origKeep_[v];   // instant
                assignVoice(v, op, true, true);
            }
        {
            bool has;
            { std::lock_guard<std::mutex> l(browseM_); has = !origPath_[f].empty(); }
            show(kHasOrig, has ? 1.0f : 0.0f);
        }
        if (getInt(kRecClr) == 1 && foreign_.load(std::memory_order_relaxed) == 0) { show(kRecClr, 0.0f); recWant_[f].store(0); clearReq_[f].store(1, std::memory_order_release); }
        const int st = recState_[f].load(std::memory_order_relaxed);
        show(kRecLamp, st == 1 || (st == 2 && std::fmod(t, 500.0) < 250.0) ? 1.0f : 0.0f);
        const livein::Segment* sg = seg_.load();
        const bool noIn = !sg || (double)(livein::nowNs() - sg->h.lastProcessNs.load(std::memory_order_relaxed)) > 200e6;
        show(kNoInput, noIn ? 1.0f : 0.0f);
    }

    // ---- pad colours (unofficial: measured on the MPC One G2, OS 3.10.1) ----
    // The MPC app sets each pad's colour with F0 47 7F 00 65 00 04 <pad 0-15> <R> <G> <B> F7 (7-bit) on the panel's raw
    // MIDI output, subdevice 0; it writes only on its own events (a hit, a track or mode change), and repaints all 16
    // pads at a track change. driftLoop runs in the same process and writes the same message on the app's open handle.
    // Only the instance whose page is on screen paints: a hidden label on every page (Seen Probe) is changed twice a second;
    // the MPC asks for its text only while the page is shown (measured: 2 per second shown, 0 otherwise). When the window
    // closes, the pads keep their last colours until the MPC repaints them.
    // Rows: 1 voice colour while the voice plays; 2 orange while a gesture records, green while it plays back; 3 voice
    // colour while a MOD envelope runs (LOOP: while On; ONCE: after a trigger until its end); 4 red while REC writes, blinking while it waits, dim red when the voice holds a live
    // buffer. Brightest channel 76 (as the MPC's own pads).
    std::atomic<double> seenAt_{-1e9};
    std::atomic<uint32_t> padHeld_{0}, padTouched_{0};
    // all driftLoop instances of this process (a take file another voice plays is not deleted)
    static std::mutex& regM() { static std::mutex m; return m; }
    static std::vector<DriftLoop*>& reg() { static std::vector<DriftLoop*> r; return r; }
    bool pathInUse(const std::string& path, int exceptVoice)
    {
        std::lock_guard<std::mutex> g(regM());
        for (DriftLoop* d : reg())
        {
            std::lock_guard<std::mutex> l(d->browseM_);
            for (int v = 0; v < kVoices; ++v)
                if ((d != this || v != exceptVoice) && d->vpath_[v] == path) return true;
        }
        return false;
    }
    static std::atomic<void*>& padOwner() { static std::atomic<void*> o{nullptr}; return o; }   // shared by all instances
    static std::atomic<double>& padOwnerSeen() { static std::atomic<double> t{-1e9}; return t; }   // the owner's last heartbeat
    int padFd_ = -1;
    double padFdCheck_ = -1e9, padFull_ = 0, padSeenBump_ = 0;
    uint32_t padSent_[16] = {};
    bool padValid_[16] = {};
    double padTouchUntil_[16] = {}, padLastWrite_[16] = {};
    // the app's open handle to the panel's output subdevice 0 (a raw MIDI device whose name has "MPC"); -1 = none
    static int findPadFd()
    {
#ifdef __linux__
        for (int fd = 3; fd < 1024; ++fd)
        {
            char link[48], path[128];
            std::snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
            const ssize_t n = readlink(link, path, sizeof path - 1);
            if (n <= 0) continue;
            path[n] = 0;
            if (std::strncmp(path, "/dev/snd/midiC", 14) != 0) continue;
            const int fl = fcntl(fd, F_GETFL);
            if (fl < 0 || (fl & O_ACCMODE) == O_RDONLY) continue;
            snd_rawmidi_info inf;
            std::memset(&inf, 0, sizeof inf);
            if (ioctl(fd, SNDRV_RAWMIDI_IOCTL_INFO, &inf) != 0) continue;
            if (inf.stream == SNDRV_RAWMIDI_STREAM_OUTPUT && inf.subdevice == 0 && std::strstr((const char*)inf.name, "MPC")) return fd;
        }
#endif
        return -1;
    }
    static uint32_t rgb(int r, int g, int b) { return (uint32_t)(r << 16 | g << 8 | b); }
    uint32_t padColour(int pad, double t) const
    {
        // the screen's voice colours, saturated (LEDs mix a grey part to white): the smallest channel removed, the largest at 76
        static const uint32_t voiceC[kVoices] = {rgb(76, 48, 0), rgb(0, 67, 76), rgb(76, 0, 58), rgb(43, 76, 0)};   // amber, cyan, magenta, lime
        const int r = pad / 4, v = pad % 4;
        switch (r)
        {
            case 0: return playing_[v].load(std::memory_order_relaxed) ? voiceC[v] : 0;
            case 1: { const int st = gest_[v].state; return st == 1 ? rgb(76, 30, 0) : st == 2 ? rgb(0, 76, 0) : 0; }
            case 2: return modEnvRun_[v][0].load(std::memory_order_relaxed) || modEnvRun_[v][1].load(std::memory_order_relaxed) ? voiceC[v] : 0;
            default:
            {
                const int st = recState_[v].load(std::memory_order_relaxed);
                if (st == 1) return rgb(76, 0, 0);
                if (st == 2) return std::fmod(t, 500.0) < 250.0 ? rgb(76, 0, 0) : 0;
                return recMem_[v] && sampleOf(v) == recMem_[v].get() ? rgb(10, 0, 0) : 0;
            }
        }
    }
    void padPass()
    {
        const double t = nowMs();
        if (t - padSeenBump_ >= 500.0) { padSeenBump_ = t; bump(kSeen); }   // the heartbeat
        const bool visible = t - seenAt_.load(std::memory_order_relaxed) < 1200.0;
        std::atomic<void*>& owner = padOwner();
        if (!visible) { void* me = this; owner.compare_exchange_strong(me, nullptr); for (bool& b : padValid_) b = false; return; }
        // after a page switch both instances look shown for up to 1.2 s: the newer heartbeat wins (no back and forth)
        const double mine = seenAt_.load(std::memory_order_relaxed);
        if (owner.load() != this)
        {
            if (owner.load() != nullptr && mine <= padOwnerSeen().load() + 1.0) return;
            owner.store(this);
            for (bool& b : padValid_) b = false;   // newly shown: paint all 16
        }
        padOwnerSeen().store(mine);
        if (t - padFdCheck_ >= 2000.0 || padFd_ < 0)   // the handle can change (the app reopens its devices)
        {
            if (t - padFdCheck_ >= 2000.0) { padFdCheck_ = t; padFd_ = findPadFd(); }
            if (padFd_ < 0) return;
        }
        if (t - padFull_ >= 1000.0) { padFull_ = t; for (bool& b : padValid_) b = false; }   // once a second: all 16 again
        const uint32_t held = padHeld_.load(std::memory_order_relaxed), touched = padTouched_.exchange(0, std::memory_order_relaxed);
        if (touched) padTouchUntil_[0] = t + 400.0;   // the MPC's flash fades for a while after the release
        // a hit makes the MPC paint the hit pad and other pads too (measured: pad 12 and pad 5 for one hit): while any pad
        // is held, and 0.4 s after a release, all 16 are painted every 30 ms
        const bool hot = held != 0 || t < padTouchUntil_[0];
        for (int p = 0; p < 16; ++p)
        {
            const uint32_t c = padColour(p, t);
            if (padValid_[p] && padSent_[p] == c && (!hot || t - padLastWrite_[p] < 30.0)) continue;   // a held pad: every 30 ms
            const uint8_t m[12] = {0xF0, 0x47, 0x7F, 0x00, 0x65, 0x00, 0x04, (uint8_t)p, (uint8_t)(c >> 16 & 0x7F), (uint8_t)(c >> 8 & 0x7F), (uint8_t)(c & 0x7F), 0xF7};
#ifdef __linux__
            if (::write(padFd_, m, sizeof m) != (ssize_t)sizeof m) { padFd_ = -1; return; }
#else
            (void)m;
#endif
            padSent_[p] = c; padValid_[p] = true; padLastWrite_[p] = t;
        }
    }

    // ---- members ----
    std::vector<scales::Entry> scales_;   // the tuning list (constructor; then read only)
    std::mutex tnM_;                       // tnName_, tnText_, tnL_ (worker writes, host reads, state save reads)
    std::string tnName_, tnText_;          // the tuning in use (saved in the project, 0.4.0)
    flist::List tnL_;
    int tnLit_ = 0;                        // the list entry in use (amber row), -1: a saved tuning that is not in the list
    bool tnDirty_ = true;                  // worker: rows / bar need a refresh
    std::mutex tnStageM_;
    std::string tnStagedName_, tnStagedText_;
    std::atomic<bool> tnStaged_{false};    // a state load brought a tuning: the worker applies it
    std::atomic<const SnapTable*> snap_{nullptr};
    std::vector<std::unique_ptr<SnapTable>> snapKeep_;
    std::mutex snapMutex_;
    double sr_ = 44100.0;
    float gateStep_ = 1.0f / 441.0f;
    std::atomic<int> padFocus_{0};
    std::atomic<int> learnNote_{0};
    std::atomic<double> loadedAt_{0};
    std::atomic<double> restoredAt_{-1e9};   // last state load (not save)
    std::atomic<int> restoreGates_{0};       // 0x100 | voices to switch on after a load (state version 5)
    std::atomic<int> foreign_{0};
    std::thread::id workerId_;
    std::atomic<bool> playing_[kVoices] = {};
    std::atomic<double> posFrames_[kVoices] = {};
    std::atomic<float> envPhase_[kVoices] = {};
    std::atomic<float> panPhase_[kVoices] = {};
    std::atomic<bool> stereo_[kVoices] = {};
    std::atomic<bool> missing_[kVoices] = {};
    std::atomic<int> listScroll_{0};
    std::atomic<bool> stagedPending_{false};
    float seen_[kNumParams] = {};
    bool dirty_[kNumParams] = {};
    std::atomic<bool> quit_{false};
    std::thread worker_;
};

MPC_PLUGIN_ENTRY(DriftLoop)
