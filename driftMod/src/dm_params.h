// dm_params.h - driftMod's parameter indices. The ORDER IS PERMANENT once a project uses the plugin: append only.
//
// SPDX-License-Identifier: MIT
//
// 0            Seen (hidden; the MPC asks for its text while a driftMod page is on screen; harmless when nudged)
// 1..108       LFO 1-4, 27 each (automatable): Rate, Div, Sync, Shape, 12 SHAPE PARAMs, Phase, Bipolar, Gate,
//              Restart, Reset, Vel, Onset, Release, Amt 1, Amt 2, Note
// 109..228     envelope-style modulators 0-11, 10 each (automatable): MSEG 1-8 ("M#"), then ENV 1-4 ("E#"): Time, Div,
//              Sync, Mode, Sus Pt, Bipolar, Vel, Amt 1, Amt 2, Note
// 229..        UI: selectors, mirrors of the shown LFO / envelope / MSEG (not automatable), display columns, texts,
//              the ASSIGN panel, OVERVIEW, SETUP.
//
// The split (user 2026-12-13, notes/mpc-plugins/driftmod-split-plan.md): 4 LFOs, 4 drawn envelopes, 8 MSEGs. A modulator
// m (slots, outputs, OVERVIEW, notes, pads) in pad order: 0-7 MSEG 1-8, 8-11 ENV 1-4, 12-15 LFO 1-4. Envelope-style
// item i = m for m < 12 (i < 8: an MSEG, the marks in place of drawn points).

#ifndef DRIFTMOD_PARAMS_H
#define DRIFTMOD_PARAMS_H

namespace dmp {

constexpr int kL = 4, kE = 4, kM = 8;         // LFOs, drawn envelopes, MSEGs
constexpr int kEnv = kM + kE;                    // envelope-style items: MSEG 1-8, ENV 1-4
constexpr int kMods = kEnv + kL;                 // 16 modulators
constexpr int kSPs = 12;
constexpr int envOfE(int e) { return kM + e; }   // ENV e (0..3) -> envelope-style item
constexpr int modOfL(int l) { return kEnv + l; } // LFO l (0..3) -> modulator
constexpr int kSeen = 0;
// ---- LFO block ----
constexpr int kL0 = 1, kLS = 27;
enum LfoField { lRate = 0, lDiv, lSync, lShape, lSP0, lPhase = lSP0 + kSPs, lBipolar, lGate, lRestart, lReset, lVel,
                lOnset, lRelease, lAmt1, lAmt2, lNote, kLfoFields };
static_assert(kLfoFields == kLS, "LFO block size");
constexpr int lp(int i, int f) { return kL0 + i * kLS + f; }
// ---- ENV block ----
constexpr int kE0 = kL0 + kL * kLS, kES = 10;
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
constexpr int kU0 = kE0 + kEnv * kES;
constexpr int kBandW = 160;   // CENTRE fader: bar width in pixels (skin/make_skin.py BANDW)
constexpr int kLCols = 62, kLLevels = 41;     // LFO picture: columns, levels per column
constexpr int kECols = 150, kELevels = 80;    // envelope canvas: columns, levels
constexpr int kPts = 16;
constexpr int kTrRows = 4, kPrRows = 9, kBar = 10;   // TRACK 4 rows: LAYER sits under it (user 2026-12-16)   // ASSIGN panel lists, position bar pieces
constexpr int kOvSlots = kMods * 2;           // OVERVIEW slot texts (16 modulators x 2)
enum UiField {
    uLSel = 0, uESel, uMSel,         // the LFO (1-4), ENV (1-4) and MSEG (1-8) shown
    // LFO page mirrors (the shown LFO)
    uMRate, uMShape, uMSP, uMSPName, uMPhase, uMSync, uMGate, uMRestart, uMReset, uMVel, uMOnset, uMRelease,
    uMLAmt1, uMLAmt2, uMLBipolar,
    uLSlotT0,                       // the MATRIX row list (user 2026-12-18): row 1 / 2 text, row 1 / 2 AMT
    uLAdd = uLSlotT0 + 4,           // + ADD
    uLCol0,                         // LFO picture columns
    // ENV page mirrors (the shown envelope)
    uMTime = uLCol0 + kLCols, uMESync, uMMode, uMSus, uMEBipolar, uMEVel, uMClear, uMEAmt1, uMEAmt2,
    uESlotT0, uEAdd = uESlotT0 + 4,
    uMCount, uMX0, uMY0 = uMX0 + kPts, uETouchX = uMY0 + kPts, uETouchY, uEHead,
    uECol0, // envelope columns
    // OVERVIEW
    uOvLit0 = uECol0 + kECols,      // 16: modulator m lit (M1-M8, E1-E4, L1-L4)
    uOvText0 = uOvLit0 + kMods,     // 32: modulator m slot k
    uOvPick = uOvText0 + kOvSlots,  // a touch on a modulator's button: m + 1 (0 = none)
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
    // MSEG page mirrors (the shown MSEG; user 2026-12-13): as the ENV page's, with their own SLOT fields
    uSTime, uSSync, uSMode, uSSus, uSBip, uSVel, uSAmt1, uSAmt2,
    uSSlotT0, uSAdd = uSSlotT0 + 4,
    uSCtr0, uSBand0 = uSCtr0 + 2, uSCtrOn0 = uSBand0 + 4, uSRun = uSCtrOn0 + 2, uSGate,
    kUiFields
};
constexpr int up(int f) { return kU0 + f; }
// after the UI (automatable): L1-L4 RUN, RUN of the 12 envelope-style items, GATE of the 12
constexpr int kX0 = kU0 + kUiFields;
constexpr int lRunP(int i) { return kX0 + i; }
constexpr int eRunP(int i) { return kX0 + kL + i; }
constexpr int eGateP(int i) { return kX0 + kL + kEnv + i; }
// SESSIONS (user 2026-12-12): Session 1-32 (automatable; seqSwitch, the knob and the buttons switch), then the SESSION
// page's display parameters: the playing session 0..31, the waiting one (0 none, 1..32), a button touch (0 none,
// 1..32), COPY (one touch), PASTE and CLEAR (modes: on while lit; a bit button pastes into / clears its bit without switching; user 2026-12-15)
constexpr int kSessions = 32;
constexpr int kSesP = kX0 + kL + 2 * kEnv;
constexpr int kSesCur = kSesP + 1, kSesWait = kSesP + 2, kSesPick = kSesP + 3, kSesCopy = kSesP + 4, kSesPaste = kSesP + 5,
              kSesClear = kSesP + 6;
// MSEG (user 2026-12-13, notes/mpc-plugins/mseg-decisions.md): the MSEG page's editor (display): the line, the markers,
// the selection, the touch pad, the playhead, VALUE / SHAPE / POSITION / MARK, DELETE, CLEAR, SNAP, EDIT
constexpr int kMsCols = 150, kMsLevels = 64, kMsMax = 16;   // common/mseg.h kCols, kLevels, kMax
constexpr int kMs0 = kSesClear + 1;
enum MsField {
    msHi0 = 0, msLo0 = msHi0 + kMsCols, msX0 = msLo0 + kMsCols, msY0 = msX0 + kMsMax, msS0 = msY0 + kMsMax,
    msCount = msS0 + kMsMax, msSel, msSelX, msSelY, msTouchX, msTouchY, msHead,
    msValue, msShape, msPos, msMark, msDel, msClr, msCountText,
    msSnap,          // SNAP (Off, 1/4, 1/8, 1/16, 1/32), one for the plugin
    msEdit,          // EDIT: row A shows VALUE / SHAPE / POSITION / MARK
    msQ0,            // 4 Q-Link helpers of bank 1: TIME / VALUE, MODE / SHAPE, SYNC / POSITION, SUS or GATE / MARK
    kMsFields = msQ0 + 4
};
constexpr int ms(int f) { return kMs0 + f; }
// paste / clear feedback (user 2026-12-16): 0 none, 1-32 bit n got the copy (lime), 33-64 bit n - 32 cleared (red), 1 s
constexpr int kBitFlash = kMs0 + kMsFields;
// search in the ASSIGN panel's PARAM list (user 2026-12-16, common/search_kbd.h): the keyboard is shown, its touch
// pad X / Y, the lit key (0 none, k + 1), the top row shows digits, the search text, the text is empty, nothing matches
constexpr int kSrOpen = kBitFlash + 1, kKbdX = kSrOpen + 1, kKbdY = kSrOpen + 2, kKbdLit = kSrOpen + 3,
              kKbdDig = kSrOpen + 4, kSrText = kSrOpen + 5, kSrEmpty = kSrOpen + 6, kSrNoMatch = kSrOpen + 7;
// LAYER (user 2026-12-16): on drum / keygroup tracks, under the TRACK list: 0 Pad / Keygroup, 1-8 Layer n, 9 All Layers;
// shown while TARGET is a pad / keygroup (not Prog)
constexpr int kAsLayer = kSrNoMatch + 1, kLayerOn = kSrNoMatch + 2;
// MATRIX (user 2026-12-16/17, notes/mpc-plugins/mockups/modmatrix): the 32 rows live in the plugin state (dm_matrix.h,
// not automatable); these are the shown page, its 4 rows as mirrors (row page * 4 + r), the SOURCE / VIA / SHAPER
// picker (a finger list) and the MATRIX line of the LFO / ENV / MSEG pages. None is automatable.
constexpr int kMx0 = kLayerOn + 1;
#include "../../common/mod_matrix_params.h"
static_assert(kBar == 10, "the picker's bar has 10 pieces (common/mod_matrix_params.h)");
enum { mxLineL = kMxCore, mxLineE, mxLineM,   // the MATRIX line of the LFO / ENV / MSEG page (texts)
       kMxFields };
// the MATRIX row lists of the LFO / ENV / MSEG pages (user 2026-12-18): per page the touch pad X / Y and the position
// bar (10 pieces X / Y); the row texts are uLSlotT0 .. (2 rows of 64 px, common/finger_list.h)
constexpr int kRl0 = kMx0 + kMxFields;
constexpr int kRlRows = 2, kRlPitch = 64, kRlPage = 2 + 2 * kBar;
constexpr int rlX(int page) { return kRl0 + page * kRlPage; }
constexpr int rlBar(int page) { return rlX(page) + 2; }
// centred Q-Link helpers (user 2026-12-18): a page's Q-Links turn these; they rest at 0.5, a turn moves the control
// (or, while the TARGET panel is open on the page, TRACK / PARAM / TARGET / LAYER) and they go back to 0.5, so both
// directions always work. ENV: Q-Links 13-16 = MODE, TIME, SYNC, SUS POINT; LFO: 13-16 RATE, SHAPE, SHAPE PARAM,
// PHASE, 9-12 SYNC, GATE, RESTART, VEL, 6 RELEASE; MSEG: 9 VEL, 10 RUN (13-16 are the msq helpers); MATRIX: per shown
// row r (Q-Links 13 - 4r ..): SOURCE, AMT, VIA AMT (TARGET is the centred step parameter). Not automatable.
constexpr int kQh0 = kRl0 + 3 * kRlPage;
enum { qhEnv0 = 0, qhLfo0 = qhEnv0 + 4, qhMs0 = qhLfo0 + 9, qhMx0 = qhMs0 + 2, kQhFields = qhMx0 + 12 };
constexpr int qh(int f) { return kQh0 + f; }
constexpr int kNumParams = kQh0 + kQhFields;
// the parameters a session holds: all LFO, envelope and MSEG settings except the pad notes, and RUN / GATE
inline bool inSession(int i)
{
    if (i >= kL0 && i < kE0) return (i - kL0) % kLS != lNote;
    if (i >= kE0 && i < kU0) return (i - kE0) % kES != eNote;
    return i >= kX0 && i < kX0 + kL + 2 * kEnv;
}

} // namespace dmp

#endif
