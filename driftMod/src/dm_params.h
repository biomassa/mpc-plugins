// dm_params.h - driftMod's parameter indices. The ORDER IS PERMANENT once a project uses the plugin: append only.
//
// SPDX-License-Identifier: MIT
//
// 0            Seen (hidden; the MPC asks for its text while a driftMod page is on screen; harmless when nudged)
// 1..216       LFO 1-8, 27 each (automatable): Rate, Div, Sync, Shape, 12 SHAPE PARAMs, Phase, Bipolar, Gate,
//              Restart, Reset, Vel, Onset, Release, Amt 1, Amt 2, Note
// 217..296     ENV 1-8, 10 each (automatable): Time, Div, Sync, Mode, Sus Pt, Bipolar, Vel, Amt 1, Amt 2, Note
// 297..        UI: selectors, mirrors of the shown LFO / envelope (not automatable), display columns, texts, the
//              ASSIGN panel, OVERVIEW, SETUP.

#ifndef DRIFTMOD_PARAMS_H
#define DRIFTMOD_PARAMS_H

namespace dmp {

constexpr int kN = 8, kSPs = 12;
constexpr int kSeen = 0;
// ---- LFO block ----
constexpr int kL0 = 1, kLS = 27;
enum LfoField { lRate = 0, lDiv, lSync, lShape, lSP0, lPhase = lSP0 + kSPs, lBipolar, lGate, lRestart, lReset, lVel,
                lOnset, lRelease, lAmt1, lAmt2, lNote, kLfoFields };
static_assert(kLfoFields == kLS, "LFO block size");
constexpr int lp(int i, int f) { return kL0 + i * kLS + f; }
// ---- ENV block ----
constexpr int kE0 = kL0 + kN * kLS, kES = 10;
enum EnvField { eTime = 0, eDiv, eSync, eMode, eSus, eBipolar, eVel, eAmt1, eAmt2, eNote, kEnvFields };
static_assert(kEnvFields == kES, "ENV block size");
constexpr int ep(int i, int f) { return kE0 + i * kES + f; }

// the SHAPE PARAM slot (0..11) of a shape, -1 = the shape has none (order of mshape::Shape)
inline int spSlot(int shape)
{
    static const int s[19] = {-1, -1, -1, -1, 0, -1, -1, -1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    return shape >= 0 && shape < 19 ? s[shape] : -1;
}
inline int spShape(int slot)   // the shape of SHAPE PARAM slot 0..11
{
    static const int s[kSPs] = {4, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
    return slot >= 0 && slot < kSPs ? s[slot] : 4;
}

// ---- UI block ----
constexpr int kU0 = kE0 + kN * kES;
constexpr int kBandW = 160;   // CENTRE fader: bar width in pixels (skin/make_skin.py BANDW)
constexpr int kLCols = 62, kLLevels = 41;     // LFO picture: columns, levels per column
constexpr int kECols = 150, kELevels = 80;    // envelope canvas: columns, levels
constexpr int kPts = 16;
constexpr int kTrRows = 9, kPrRows = 9, kBar = 10;   // ASSIGN panel lists, position bar pieces
constexpr int kOvSlots = 2 * kN * 2;          // OVERVIEW slot texts (16 modulators x 2)
enum UiField {
    uLSel = 0, uESel,
    // LFO page mirrors (the shown LFO)
    uMRate, uMShape, uMSP, uMSPName, uMPhase, uMSync, uMGate, uMRestart, uMReset, uMVel, uMOnset, uMRelease,
    uMLAmt1, uMLAmt2, uMLBipolar,
    uLSlotT0,                       // 4 texts: slot 1 line 1, slot 1 line 2, slot 2 line 1, slot 2 line 2
    uLAssign1 = uLSlotT0 + 4, uLAssign2,
    uLCol0,                         // LFO picture columns
    // ENV page mirrors (the shown envelope)
    uMTime = uLCol0 + kLCols, uMESync, uMMode, uMSus, uMEBipolar, uMEVel, uMClear, uMEAmt1, uMEAmt2,
    uESlotT0, uEAssign1 = uESlotT0 + 4, uEAssign2,
    uMCount, uMX0, uMY0 = uMX0 + kPts, uETouchX = uMY0 + kPts, uETouchY, uEHead,
    uECol0, // envelope columns
    // OVERVIEW
    uOvLit0 = uECol0 + kECols,      // 16: E1-E8, L1-L8 lit
    uOvText0 = uOvLit0 + 2 * kN,    // 32: modulator m slot k
    uOvPick = uOvText0 + kOvSlots,  // a touch on an E/L button: 1..16 (0 = none)
    // SETUP
    uLearn, uStatus,
    // ASSIGN panel
    uAsOpen, uAsTitle, uAsTarget, uAsLearn, uAsPopulate, uAsCentre,
    uTrRow0, uTrSel0 = uTrRow0 + kTrRows, uTrTX = uTrSel0 + kTrRows, uTrTY, uTrQS, uTrBar0,   // bar piece k: x = uTrBar0 + 2k, y = + 2k + 1
    uPrRow0 = uTrBar0 + 2 * kBar, uPrSel0 = uPrRow0 + kPrRows, uPrTX = uPrSel0 + kPrRows, uPrTY, uPrQS, uPrBar0,
    uListOpen = uPrBar0 + 2 * kBar,                      // the SHAPE pop-up list (common/skin_ui.py)
    uTargetOn,                      // the TARGET knob is shown (not on plugin / CV tracks)
    uCentreOn,                      // the CENTRE knob is shown (the slot has a target; user 2026-12-10)
    // CENTRE faders in the SLOT fields of the LFO and ENV pages (user 2026-12-12): the centre of slot 1 / 2, the reach
    // band of the slot's AMOUNT (low / high end in bar pixels, 0..kBandW) and "the slot has a target" (fader shown)
    uLCtr0, uECtr0 = uLCtr0 + 2,
    uLBand0 = uECtr0 + 2,           // slot 1 low, slot 1 high, slot 2 low, slot 2 high
    uEBand0 = uLBand0 + 4,
    uLCtrOn0 = uEBand0 + 4, uECtrOn0 = uLCtrOn0 + 2,
    // RUN / GATE (user 2026-12-12): the mirrors of the shown LFO's RUN, the shown envelope's RUN and GATE
    uMRun = uECtrOn0 + 2, uMERun, uMEGate,
    kUiFields
};
constexpr int up(int f) { return kU0 + f; }
// after the UI (appended 2026-12-12, automatable): L1-L8 RUN, E1-E8 RUN, E1-E8 GATE
constexpr int kX0 = kU0 + kUiFields;
constexpr int lRunP(int i) { return kX0 + i; }
constexpr int eRunP(int i) { return kX0 + kN + i; }
constexpr int eGateP(int i) { return kX0 + 2 * kN + i; }
// SESSIONS (user 2026-12-12): Session 1-32 (automatable; seqSwitch, the knob and the buttons switch), then the SESSION
// page's display parameters: the playing session 0..31, the waiting one (0 none, 1..32), a button touch (0 none,
// 1..32), COPY, PASTE, CLEAR (PASTE / CLEAR armed by the first touch, done by a second within 3 s)
constexpr int kSessions = 32;
constexpr int kSesP = kX0 + 3 * kN;
constexpr int kSesCur = kSesP + 1, kSesWait = kSesP + 2, kSesPick = kSesP + 3, kSesCopy = kSesP + 4, kSesPaste = kSesP + 5,
              kSesClear = kSesP + 6;
constexpr int kNumParams = kSesClear + 1;
// the parameters a session holds: all LFO and envelope settings except the pad notes, and RUN / GATE
inline bool inSession(int i)
{
    if (i >= kL0 && i < kE0) return (i - kL0) % kLS != lNote;
    if (i >= kE0 && i < kU0) return (i - kE0) % kES != eNote;
    return i >= kX0 && i < kX0 + 3 * kN;
}

} // namespace dmp

#endif
