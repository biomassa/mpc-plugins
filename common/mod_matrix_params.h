// mod_matrix_params.h - the MATRIX page's parameters, shared by our plugins (driftMod first, 2026-12-16/17).
//
// SPDX-License-Identifier: MIT
//
// Include it INSIDE the plugin's parameter header, after `constexpr int kMx0 = <first MATRIX parameter>;`. The rows
// themselves live in the plugin state (not automatable); these are the shown page, its 4 rows as mirrors (row
// page * 4 + r), the SOURCE / VIA / SHAPER picker (a finger list) and nothing else. A plugin appends its own MATRIX
// parameters after kMxCore (driftMod: the MATRIX lines of its modulator pages). None is automatable.

constexpr int kMxPkRows = 6;   // the picker: 6 rows of 80 px under a 110 px title (as the MPC; user 2026-12-17)
constexpr float kMxPkPitch = 80;
enum MxRowField {
    rSrc = 0, rAmt, rDir, rMin, rMax, rVia, rVamt, rShp, rSamt,
    rTgtStep,                        // Q-Link 15: steps the row's target through its PARAM list (common/rel_knob.h)
    rOpenSrc, rOpenTgt, rOpenVia, rOpenShp,   // a double tap / Enter on a cell toggles one: the plugin opens the picker
    rLine1, rLine2,                  // the TARGET cell's two lines (texts)
    rTgtOn,                          // the row has a target
    kMxRowF
};
enum MxField {
    mxPage = 0,                      // the shown page 0-7
    mxRow0,                          // 4 rows x kMxRowF
    mxPkOpen = mxRow0 + 4 * kMxRowF, // the picker: 0 closed, 1 SOURCE, 2 VIA SOURCE, 3 SHAPER
    mxPkTitle,                       // "MOD 5 SOURCE" / "MSEGS" (text)
    mxPkBackOn,                      // the title has a back arrow (inside a group)
    mxPkBack,                        // the back arrow (button)
    mxPkRow0,                        // the list's rows (texts)
    mxPkSel0 = mxPkRow0 + kMxPkRows, // a row is the current choice (lit)
    mxPkArrow0 = mxPkSel0 + kMxPkRows,   // a row opens a group (arrow)
    mxPkTick0 = mxPkArrow0 + kMxPkRows,  // a row is the current choice (tick)
    mxPkTX = mxPkTick0 + kMxPkRows, mxPkTY,   // the list's touch pad
    mxPkBar0,                        // position bar pieces (x, y), flist::kBarPieces of them
    mxPgUsed0 = mxPkBar0 + 2 * flist::kBarPieces,   // review C-12: the list's bar size (common/finger_list.h); page p has a used row (a SOURCE or a TARGET): its tab number orange, else green (user 2026-12-18)
    mxRowUsed0 = mxPgUsed0 + 8,      // shown row r is used: an orange strip at its left, else green
    kMxCore = mxRowUsed0 + 4
};
// The Q-Links SOURCE, AMT and VIA AMT of the 4 shown rows turn 12 helper parameters (common/rel_knob.h), not the mirrors:
// a mirror at its end (AMT 100, SOURCE None) could turn only one way while the TARGET panel is open. The plugin appends
// them where it has room (kMxHelp0; driftMod: qh(qhMx0)); helper k: row k / 3, field kMxHelpField[k % 3].
constexpr int kMxHelpN = 12;
constexpr int kMxHelpField[3] = {rSrc, rAmt, rVamt};
constexpr int mx(int f) { return kMx0 + f; }
constexpr int mxr(int r, int f) { return kMx0 + mxRow0 + r * kMxRowF + f; }
constexpr int mxHelpControl(int k) { return mxr(k / 3, kMxHelpField[k % 3]); }
