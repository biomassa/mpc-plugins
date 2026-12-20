// gt_params.h - gestureTwister's parameter indices. The ORDER IS PERMANENT once a project uses the plugin: append only.
//
// SPDX-License-Identifier: MIT
//
// All parameters are UI parameters (not automatable): the knobs' settings, targets and loops are saved in the plugin's
// extra state (decision 2026-12-11). Parameter 0 is harmless (the host nudges it on every prepare).

#ifndef GESTURETWISTER_PARAMS_H
#define GESTURETWISTER_PARAMS_H

namespace gtp {

constexpr int kCells = 16;
constexpr int kTrRows = 4, kPrRows = 9, kBar = 10;   // panel lists, position bar pieces (common/finger_list.h); review GT-23: 4 track rows (5-9 were unused)
constexpr int kTrRowsShown = 4;   // user 2026-12-16: TRACK shows 4 rows (PAD / KG and LAYER under it); Track Row 5-9 stay, unused
enum Field {
    kSeen = 0,          // harmless, hidden
    kView,              // the shown bank 0..3 (buttons 1-4)
    kCellCol0,          // 16: the cell's colour 0 REC, 1 PLAY, 2..5 idle bank 1..4
    kCellTgt0 = kCellCol0 + kCells,    // 16: the cell has a target
    kCellLine1 = kCellTgt0 + kCells,   // 16 texts: track line
    kCellLine2 = kCellLine1 + kCells,  // 16 texts: parameter
    kCellTop = kCellLine2 + kCells,    // 16 texts: mode and length
    kPick = kCellTop + kCells,         // a tap on cell c: c + 1 (0 = none)
    // SETUP
    kLearn, kStTwister, kStBridge, kStLearn, kClearTX, kClearTY, kClearLit, kResync,
    // panel
    kAsOpen, kAsTitle, kMode, kDiv, kListOpen, kClearLoop, kTgt1, kTgt2, kAsLearn, kAsPop,
    kTrRow0, kTrSel0 = kTrRow0 + kTrRows, kTrTX = kTrSel0 + kTrRows, kTrTY, kTrQS, kTrBar0,
    kPrRow0 = kTrBar0 + 2 * kBar, kPrSel0 = kPrRow0 + kPrRows, kPrTX = kPrSel0 + kPrRows, kPrTY, kPrQS, kPrBar0,
    kPrPage = kPrBar0 + 2 * kBar,     // PARAM scroll by a page (9 rows) per Q-Link step (user 2026-12-11)
    // the PARAM list search (user 2026-12-16; common/search_kbd.h, common/search_skin.py): the keyboard open, its touch
    // pad, the lit key (0 none, key + 1), the digits row, the text, text empty, nothing matches
    kSrOpen, kKbdX, kKbdY, kKbdLit, kKbdDig, kSrText, kSrEmpty, kSrNoMatch,
    // PAD / KG (0-127 pad / keygroup, 128 Prog) and LAYER (0 pad / keygroup, 1-8 layer n, 9 all layers), shown while the
    // browsed track is a drum / keygroup track (user 2026-12-16)
    kAsTgt, kTgtOn, kAsLayer, kLayerOn,
    kNumParams
};

} // namespace gtp

#endif
