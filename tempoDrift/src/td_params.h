// td_params.h - tempoDrift's parameter indices. The ORDER IS PERMANENT once a project uses the plugin: append only.
//
// SPDX-License-Identifier: MIT
//
// 0         Seen (hidden; harmless when the MPC nudges parameter 0)
// 1..31     the settings (automatable): MODE, timeline, DRIFT, MACRO, CURVE
// 32..      UI (not automatable): the selected mark's mirrors and buttons, texts, touch pads, markers, columns

#ifndef TEMPODRIFT_PARAMS_H
#define TEMPODRIFT_PARAMS_H

namespace tdp {

constexpr int kSPs = 12;          // SHAPE PARAM slots (as driftMod: one per shape that has a control)
constexpr int kMarksMax = 32;
constexpr int kCols = 238;        // timeline columns (5 px each, 1190 px)
constexpr int kLevels = 96;       // timeline levels per column
constexpr int kDCols = 121;       // DRIFT preview columns (10 px each)
constexpr int kDLevels = 41;
constexpr int kAxis = 5;          // BPM labels on the timeline's left edge

enum Real {
    kSeen = 0,
    kMode, kLength, kSnap, kViewLow, kViewHigh,
    kCentre, kDepth, kShape, kSP0,
    kSync = kSP0 + kSPs, kDiv, kRate, kPhase, kRestart,
    kMacro, kLow, kHigh, kGlide,
    kSmooth, kFillBpm,
    kU0
};

enum UiField {
    uSel = 0,                    // selected mark: 0 = none, 1..32
    uMarkBpm, uMarkShape, uMarkPos, uDelete, uClear,
    uMarkCount,                  // text "MARK 2 / 5"
    uSelText,                    // text: the selected mark's BPM (top-right of the timeline)
    uTempoText,                  // text: the MPC tempo now ("100.37 BPM")
    uStatus,                     // text: paramBridge status (SETUP)
    uAxis0,                      // texts: kAxis BPM labels (top to bottom)
    uDraw = uAxis0 + kAxis,      // CURVE DRAW / ERASE
    uFill, uCurveClear,
    uMTouchX, uMTouchY,          // the MARKS timeline touch pad (ResetOnGestureEnd)
    uCTouchX, uCTouchY,          // the CURVE timeline touch pad
    uHead,                       // playhead x 0..1
    uSelX, uSelY,                // the selected mark's ring
    uMX0, uMY0 = uMX0 + kMarksMax,
    uMarkN = uMY0 + kMarksMax,   // number of marks (marker visibility)
    uTarget,                     // text: MACRO target
    uRateM, uSPM, uSPName,       // DRIFT: RATE knob (Hz or division), SHAPE PARAM mirror, its name
    uListOpen,                   // the SHAPE pop-up list (common/skin_ui.py)
    uMCol0,                      // MARKS columns
    uCCol0 = uMCol0 + kCols,     // CURVE columns
    uDCol0 = uCCol0 + kCols,     // DRIFT preview columns
    // appended (round 14): the line's span bottoms, the grid kinds, the marks' shapes (icons)
    uMLo0 = uDCol0 + kDCols,     // MARKS: the span bottom per column (mask frame)
    uCLo0 = uMLo0 + kCols,       // CURVE: the same
    uGrid0 = uCLo0 + kCols,      // grid kind per column (0 none, 1 1/16, 2 beat, 3 bar), both pages
    uMS0 = uGrid0 + kCols,       // mark k's SHAPE (for its icon)
    kUiFields = uMS0 + kMarksMax
};
constexpr int up(int f) { return kU0 + f; }
// RELATIVE (user 2026-12-12), appended: the switch and the percent values (automatable), then the knob mirrors that
// show and turn the active value (ABSOLUTE or RELATIVE) so one Q-Link works in both modes
enum Rel {
    kRel = kU0 + kUiFields,      // ABSOLUTE / RELATIVE
    kCentreR, kDepthR, kLowR, kHighR, kFillR, kViewLowR, kViewHighR,
    kMCentre, kMDepth, kMLow, kMHigh, kMFill, kMViewLow, kMViewHigh,
    kRelM,                       // the SETUP switch: a touch converts the values (a load / automation of kRel does not)
    kLearnT,                     // LEARN TEMPO (header button; user 2026-12-12)
    kLearnState,                 // 1 = "STOP FIRST" is shown (LEARN TEMPO touched while playing)
    kTDrag,                      // review C-2 audit: 1 while a finger is on the MARKS / CURVE timeline (hides its columns)
    kRelEnd
};
constexpr int kNumParams = kRelEnd;

// the SHAPE PARAM slot (0..11) of a shape, -1 = none (as driftMod's dm_params.h)
inline int spSlot(int shape)
{
    static const int s[19] = {-1, -1, -1, -1, 0, -1, -1, -1, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    return shape >= 0 && shape < 19 ? s[shape] : -1;
}
inline int spShape(int slot)
{
    static const int s[kSPs] = {4, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
    return slot >= 0 && slot < kSPs ? s[slot] : 4;
}

} // namespace tdp

#endif
