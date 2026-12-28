// percSeq - an MPC instrument plugin by blackdingus
//
// The percussion version of scalaSeq: a 16-row hit sequencer for MPC drum tracks and chopped
// samples. It makes no sound. It plays its hits as MIDI notes through its own ALSA port
// ("percSeq MIDI Out"), one note per row, on one channel (Out Ch).
//
// Each row has its own playhead with its own Rate, Steps, Range, Direction and Swing (polyrhythms).
// The chance ops of scalaSeq stay; the pitch ops change the sound (SND+, SND-, SND?, ...), picked
// from the POOL rows. New ops: FLAM, SMP REV (a CC for MIDI Learn -> Layer Reverse) and CC.
//
// Signal flow
//   MPC song position -> each row's phase -> row Engine::tick() per sample, half a step AHEAD of the
//     song (so a FLAM grace hit can come before its hit)
//     -> events stamped with their song position -> queue -> sent when the song reaches them
//     -> lock-free ring -> MIDI thread (real-time priority) -> ALSA sequencer port
//   A jump (start, loop, locate), a sequence switch or a Reset restarts every row: the queue is
//   flushed and the rows catch up over their look-ahead in 64 sub-ticks.
//   Pads / keys on this track: step entry at the cursor (Step Entry on) and preview.
//   MIDI notes 60-91 on this track select sequences 1-32.
//
// Threads: as scalaSeq. Audio thread: owns the 32 sequences, edits, engines, display values.
// MIDI thread: sends the queued MIDI to ALSA. Worker: tells the host which display values changed.

#include "mpc_plugin.h"
#ifdef PERCSEQ_TRACE
#include "psq_trace.h"
#endif
#include "perc_engine.h"
#include "../../common/instance_slot.h"
#include "../../common/track_keys.h"   // review PB-15: targets follow their track by name
#include "../../common/insert_targets.h"   // insert effects as targets (user 2026-12-26)
#include "../../common/alsa_out.h"
#include "../../common/rt_util.h"
#include "../../common/keep_automation.h"   // automation targets (user 2026-12-12)
#include "../../common/param_bridge_api.h"
#include "../../common/pb_lists.h"   // the targets paramBridge allows (API 9, 2026-12-20)
#include "../../common/seq_bus.h"
#include "../../common/search_kbd.h"   // the PARAM list search (user 2026-12-16)
#include "../../common/finger_list.h"   // the MATRIX picker (common/matrix_ui.inc)
#include "../../common/rel_knob.h"   // Q-Links that step: the clicks of a turn

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#if defined(__linux__)
  #include <pthread.h>
  #include <sched.h>
#endif

namespace {

using namespace perc;

constexpr int kShown = 32;          // hits drawn exactly on one screen (1.0.1: was 64)
constexpr int kPieces = 10;         // bar pieces of 1, 2, 4 ... 512 px
constexpr int kGaps = 7;            // ratchet gaps per hit (8 ratchets)
// 2026-11-25: ratchet hits of the selected hit: 4 brightness steps x 8 ratchet hits; pieces of ratchet hit k
constexpr int kHitLevels = 4, kHitSet = 73;
constexpr int hitPieces(int k) { return k == 0 ? 10 : 9; }
constexpr int hitOffset(int k) { return k == 0 ? 0 : 10 + (k - 1) * 9; }
const float kHitOpacity[kHitLevels] = {0.30f, 0.55f, 0.80f, 1.0f};
constexpr int kZoomN = 4;
constexpr int kNumLists = 14;        // 2026-11-25: + Restart Rate
//        // 1.3: + Ratio, Lane Rate, Lane Ratio       // 1.1: drawn pop-up lists: Entry Len, Op 1-4, PTN 1-4, Rate           // 1.1: Steps/Page 8, 16, 32, 64
constexpr int kStepLines = 65, kSnapLines = 89, kGrpLines = 65, kNums = 64;

constexpr int kTrRowsN = 9, kPrRowsN = 11, kBarPieces = 10;   // 2026-11-28 (user): list rows; position bar pieces
constexpr int kTrRowsV = 7, kPrRowsV = 10;   // 2026-11-28 (user): rows on the page at 34 px (the parameters above stay)
constexpr int kTrRowsShown = 4;   // user 2026-12-16: TRACK shows 4 rows (LAYER under it); Track Sel 5-7 stay, unused

enum ParamIndex
{
    // SETUP (parameter 0 is nudged by the host on every prepare: Group only redraws)
    kGroup = 0, kZoom, kPadNote, kOutCh, kPtnMode, kReset, kSnap,
    // HIT
    kHitSel, kHitRow, kMove, kLen, kNudge, kVel, kRatch, kFade, kDuty,
    kCursor, kEntryLen, kStepEntry, kDelete,
    // VIEW
    kViewStart, kSequence, kSelRow,
    // ROW (the selected row)
    kRNote, kRVel, kRRate, kRSteps, kRStart, kREnd, kRDir, kRSwing, kCCRest,   // review PS-17: Rev CC, CC Num removed
    // CHANCE: 4 lanes x (op, prob, ptn, amount)
    kLane0,
    // POOL
    kPool0 = kLane0 + 4 * kLanes,
    kClearNote = kPool0 + kRows, kClearAll,
    // texts (written by the plugin)
    kLastKey, kViewText, kMoreText, kFreeLit, kChanceText0, kLabText0 = kChanceText0 + kLanes,
    // touch surfaces (ResetOnGestureEnd: 0, 0 = no finger)
    kRollTX = kLabText0 + kRows, kRollTY, kRulTX, kRulTY, kLabTX, kLabTY, kVelTX, kVelTY, kFreeTX, kFreeTY,
    // display markers (written by the plugin)
    kLineY, kCursorX, kCellX0, kEndX0 = kCellX0 + kRows * kZoomN,
    kStepLine0 = kEndX0 + kRows, kSnapLine0 = kStepLine0 + kStepLines, kGrpLine0 = kSnapLine0 + kSnapLines,
    kNumX0 = kGrpLine0 + kGrpLines,
    kHitY0 = kNumX0 + kNums, kPieceX0 = kHitY0 + kShown, kNotchX0 = kPieceX0 + kShown * kPieces,
    kGapX0 = kNotchX0 + kShown, kChanceX0 = kGapX0 + kShown * kGaps, kVelX0 = kChanceX0 + kShown,
    kVelY0 = kVelX0 + kShown,
    kSelY = kVelY0 + kShown, kSelPieceX0, kSelNotchX = kSelPieceX0 + kPieces, kSelGapX0,
    kSelChanceX = kSelGapX0 + kGaps, kSelVelX, kSelVelY,
    // 1.1: row on/off (the edited sequence's rows)
    kOn0,
    // 1.1: page buttons, FOLLOW, which drawn list is open (0 = none)
    kPagePrev = kOn0 + kRows, kPageNext, kFollow, kListOpen,
    // 1.2: momentary < > buttons of the step controls on the HIT page (Hit, Row, Move, Length)
    kHitPrev, kHitNext, kRowPrev, kRowNext, kMovePrev, kMoveNext, kLenPrev, kLenNext,
    // 1.3: Row < > (select the row) on RATE and LOCK; RATE: rate mode of the selected row
    kSelRowPrev, kSelRowNext, kRMode, kRRatio, kRFine,
    // 1.3: LOCK: the selected hit's lock values, the selected row's lock CC numbers
    kLock0,
    // 1.3: LANE: which lane is shown (VEL, CC 1, CC 2) and the shown CC lane of the selected row
    kLaneSel = kLock0 + 4, kLnSteps,   // review PS-17: Lock CC 1-4, Lane CC removed
    kLnRate, kLnMode, kLnRatio, kLnFine, kLnDir, kLnRest,
    // 1.3: LANE display: the lane's current step (one marker per zoom size) and the bars of the page
    kLnPlayX0, kLnBarY0 = kLnPlayX0 + kZoomN,
    // 1.3: copy, paste and clear (BITS page, user 2026-12-15: COPY one touch; PASTE and CLEAR modes)
    kSeqCopy = kLnBarY0 + kMaxSteps, kSeqPaste, kSeqClear,
    // 2026-11-22: each row's note alone (POOL pads and SEQ row labels show the row number and the note
    // in two colours; "Lab N" keeps "row note" for older skins)
    kNoteText0 = kSeqClear + 1,   // review PS-17: the SEND buttons are removed
    // 2026-11-24: LANE drawing knobs (CC lane: step and value; VEL: hit and VEL) and the lane cursor (one per Steps/Page)
    kLnStep = kNoteText0 + kRows, kLnValue, kLnCurX0,
    // 2026-11-25: < > of the Lane Step control (LANE page, column 1)
    kLnPrev = kLnCurX0 + kZoomN, kLnNext,
    // 2026-11-25 (user): the selected hit's ratchet hits on the roll, as in the Max roll: one marker set per
    // brightness step (kHitLevels) and ratchet hit (8); hit 1 has 10 pieces (up to 1023 px), hits 2-8 have 9
    kRHitX0,
    // 2026-11-25 (user): SETUP: Max Steps, Restart, Restart Rate of the edited sequence
    kMaxSt = kRHitX0 + 4 * 73, kRestart, kRestartRate,
    // 2026-11-25 (user): a see-through shade from each row's end to the right (SEQ) and from Max Steps (LANE)
    kShadeX0, kLnShadeX = kShadeX0 + kRows,
    // 2026-11-26 (user): SEQ header COPY (the selected hit) and PASTE (armed; the next roll touch places it)
    kHitCopy, kHitPaste,
    // direct-params: locks 5-8 of the selected hit, the Drum Track of row-pad targets, the paramBridge status text
    kLock4, kDrumTrack = kLock4 + 4, kPbStatus,
    // direct-params: ASSIGN page: which slot of the selected row, its mode and target, LEARN (move-to-assign),
    // All Rows (the slot's target to the same slot of every row), the status text
    kAsSlot, kAsMode, kAsTrack, kAsTarget, kAsParam, kAsLearn, kAsAll, kAsText, kAsPopulate,
    // direct-params (user 2026-11-29): the Track and Param lists: row texts, row touches, page buttons
    kTrRow0, kPrRow0 = kTrRow0 + 6,
    // 2026-11-28 (user): finger-scrolled lists (review PS-17: the old pick and UP / DOWN parameters are removed): the
    // touch pads, the rows beyond 6 / 10, the position bar pieces (x, y of each)
    kLtTX = kPrRow0 + 10, kLtTY, kLpTX, kLpTY,
    kTrRowX0, kPrRowX0 = kTrRowX0 + (kTrRowsN - 6), kTrBar0 = kPrRowX0 + (kPrRowsN - 10),
    kPrBar0 = kTrBar0 + 2 * kBarPieces,
    // 2026-11-28 round 3 (user): the picked rows (amber), the Q-Link scroll knobs, the assign panel, REV / CC
    kTrSel0 = kPrBar0 + 2 * kBarPieces, kPrSel0 = kTrSel0 + kTrRowsV, kTrQS = kPrSel0 + kPrRowsV, kPrQS,
    kAsOpen, kAsTitle, kAsOp, kLaneAs, kLockAs0, kAsHint = kLockAs0 + 8,
    // user 2026-11-28: assigned slots: lock / lane target names, amber ASSIGN, the pad marks
    kLockName0, kLaneName = kLockName0 + 8, kLockOn0, kLaneOn = kLockOn0 + 8, kLaneMark0, kOpMark0 = kLaneMark0 + 4,
    // user 2026-11-29: Target hidden (always Plug) while the browsed track is a plugin track
    kTgtOn = kOpMark0 + 2,
    // selection phase (user 2026-12-05): the roll tool, the header actions (ALL, DEL, UNDO, DUP; COPY and PASTE are
    // Copy Hit and Paste Hit), the "SEL n" text, one selection mark per drawn hit, the box corners
    // (2 corners x horizontal arm x, y and vertical arm x, y)
    kTool, kSelAll, kSelDel, kSelUndo, kSelDup, kSelText,
    kMarkX0, kBoxX0 = kMarkX0 + kShown,
    kPrPage = kBoxX0 + 8,   // user 2026-12-12: PARAM list scroll by a page
    // BITS page (user 2026-12-15): the playing bit (0-31), the waiting bit (0 none, 1-32), a bit button (0 none, 1-32)
    kBitCur, kBitWait, kBitPick,
    // paste / clear feedback (user 2026-12-16): 0 none, 1-32 bit n got the copy (lime), 33-64 bit n - 32 cleared (red), 1 s
    kBitFlash,
    // the PARAM list search (user 2026-12-16; common/search_kbd.h, common/search_skin.py): the keyboard open, its touch
    // pad, the lit key (0 none, key + 1), the digits row, the text, text empty, nothing matches
    kSrOpen, kKbdX, kKbdY, kKbdLit, kKbdDig, kSrText, kSrEmpty, kSrNoMatch,
    // LAYER (user 2026-12-16): 0 pad / keygroup, 1-8 layer n, 9 all layers; shown on drum and keygroup tracks
    kAsLayer, kLayerOn,
    kMxFirst,                     // MATRIX (user 2026-12-17; common/mod_matrix_params.h)
    kNumParams = kMxFirst
};
constexpr int kMx0 = kMxFirst;
#include "../../common/mod_matrix_params.h"
constexpr int kMxHelp0 = kMx0 + kMxCore;   // the MATRIX Q-Links' helpers
constexpr int kNumAll = kMxHelp0 + kMxHelpN;   // every parameter
constexpr int kFirstEdit = kGroup, kLastEdit = kCCRest;
// direct-params: parameter index of lock k (0-3 kept from 1.3, 4-7 appended)
constexpr int lockParam(int k) { return k < 4 ? kLock0 + k : kLock4 + (k - 4); }
// MIDI notes 60-91 on this track select sequences 1-32. The 16 pad rows (Pad 1 Note .. +15) must
// not overlap them, so Pad 1 Note cannot be 45-91.
constexpr int kSeqNote0 = 60;
constexpr int kPadLowMax = kSeqNote0 - kRows, kPadHighMin = kSeqNote0 + kSeqs;   // 44 and 92
inline bool padNoteOk(int v) { return v <= kPadLowMax || v >= kPadHighMin; }

// ---- SEQ page geometry in pixels (must match skin/make_skin.py) -------------------------------
constexpr float kGW = 880, kGH = 540;            // the roll (1.3: + the old velocity lane, was 476)
constexpr float kRowH = kGH / kRows;             // 29.75
constexpr float kPARK = 40;                      // masked strip right of the roll (parked lines)
constexpr float kOFF = 1100;                     // x-parked markers: pad starts kOFF px left of the roll
constexpr float kNoteH = 24;
constexpr float kNotchW = 4, kGapW = 2, kBadgeW = 16, kNumW = 40, kVelW = 5, kVelH = 250, kFreeW = 272;   // 1.3: kVelH = the LANE page lane height
// 2026-11-25 (user): the LANE page lane starts at Q-Link column 2 and runs to the right edge (918 px). It shows
// the SEQ view (page, Steps/Page) like the roll; lane x = roll x * kLK.
constexpr float kLW = 918, kLK = kLW / kGW;
constexpr float kRulerPadH = 2628;               // ruler touch pad height (tall, so drags have room)
constexpr float kMinLinePx = 10;                 // snap lines closer than this are hidden
constexpr float kNumMinPx = 30;                  // ruler numbers at least this far apart
constexpr float kDragPx = 6;                     // a touch that moves less is a tap
// selection phase (user 2026-12-05, measured with touchProbe 1.2): a tap selects a hit in its row within kTolPx of its
// body; a jump of more than kJumpPx between two reports, or a press less than kRepressMs after a release, is a second
// finger (C9): the gesture is cancelled
constexpr float kTolPx = 21, kJumpPx = 40;
constexpr double kRepressMs = 15;
constexpr int kUndo = 8;                         // UNDO steps
constexpr float kMarkW = 19, kMarkH = 34;        // the selection mark (a teal bracket at the hit's start)
constexpr float kArmL = 22, kArmT = 4;           // box corner arms
constexpr float kSwipePx = 60;                   // 1.1: ruler: a sideways swipe this long flips one page
constexpr float kZoomPx = 24;                    // ruler: px of vertical drag for one zoom size (1.1: 8/16/32/64 steps)
const int kSnapDiv[6] = {1, 2, 3, 4, 6, 8};
const float kEntryLens[9] = {0.125f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f};
constexpr double kAheadSteps = 0.5;              // look-ahead of every row (FLAM up to 48/96 step)
constexpr int kCatchUp = 64;                     // sub-ticks of a restart's catch-up

struct Model
{
    Sequence seqs[kSeqs];
    bool pool[kRows];
    Model() { for (bool& p : pool) p = true; }
};

struct Touch
{
    bool down = false, dragged = false;
    bool cancelled = false;  // selection phase: a second finger was seen (C9); the rest of the gesture is ignored
    float x = 0, y = 0;      // last position (0..1)
    float x0 = 0, y0 = 0;    // press position
    double t0 = 0;
};

// A MIDI message waiting for its song position.
struct Ev
{
    double t = 0;            // song position (quarter notes)
    uint8_t type = 0;        // 0 note on, 1 note off, 2 CC, 3 parameter (direct-params)
    uint8_t a = 0, b = 0;    // note / velocity, or CC number / value
    int8_t row = -1;         // the row whose note it is (note on / off)
    int8_t track = 0;        // 3: the resolved target (paramBridge)
    int16_t inst = 0, id = 0;
    uint16_t val = 0;        // 3: 0..1000
};

std::atomic<uint64_t> g_instances{0};   // review PS-14 / MPE-7: the numbers in use (common/instance_slot.h)
// 1.3: the copied sequence, shared by all percSeq instances (lost when the MPC app restarts)
Sequence g_clip;
const Sequence kEmptySeq{};   // review PS-3 / SS-3: CLEAR copies from here (not from a temporary on the audio thread's stack)
bool g_clipHas = false;
std::mutex g_clipMutex;
// 2026-11-26 (user): the copied hit (SEQ header COPY), shared by all percSeq instances; selection phase: the copied
// hits with their rows (the selection, or the lead hit)
struct HitClip { int n = 0; int8_t row[kRows * kMaxHits]; Hit h[kRows * kMaxHits]; };
HitClip g_hitClip;
std::atomic<bool> g_hitClipHas{false};
std::mutex g_hitClipMutex;

} // namespace

class PercSeq : public mpc::Plugin
{
public:
    PercSeq() : mpc::Plugin(makeInfo()), model_(new Model), saved_(new Model), staging_(new Model),
                tables_(new Tables[2 * kRows]), undo_(new UndoSnap[kUndo + 1]), gScratch_(new GHit[kRows * kMaxHits])
    {
        auto num = [](const char* a, int i) { return std::string(a) + std::to_string(i + 1); };
        std::vector<std::string> rates;
        for (int i = 0; i < kNumRates; ++i) rates.push_back(rateNames()[i]);

        // SETUP
        addParam(mpc::intParam   ("group",     "Group",      0, 64, 0));
        addParam(mpc::choiceParam("zoom",      "Steps/Page", {"8 st", "16 st", "32 st", "64 st"}, 0));   // 1.1: default 8 steps
        addParam(mpc::intParam   ("padnote",   "Pad 1 Note", 0, 127, 37));
        addParam(mpc::intParam   ("outch",     "Out Ch",     1, 16, 1));
        addParam(mpc::choiceParam("ptnmode",   "PTN Count",  {"Loops", "Bars"}, 0));
        addParam(mpc::intParam   ("reset",     "Reset",      0, 64, 0));
        addParam(mpc::choiceParam("snap",      "Snap",       {"1", "1/2", "1/3", "1/4", "1/6", "1/8"}, 0));   // 1.1: default 1
        // HIT (knobs with 64 values or fewer: the MPC gives a knob about 128 positions)
        addParam(mpc::intParam   ("hit",       "Hit",        1, kMaxHits, 1));
        addParam(mpc::intParam   ("row",       "Row",        1, kRows, 1));
        addParam(mpc::intParam   ("move",      "Move",       0, 63, 0));   // snap steps
        addParam(mpc::intParam   ("length",    "Length",     1, 64, 1));   // snap steps
        addParam(mpc::intParam   ("nudge",     "Nudge",      -96, 96, 0)); // 1/96 step (1.1: was -32..31)
        addParam(mpc::floatParam ("vel",       "VEL",        0, 100, 100, "%", 0));
        addParam(mpc::intParam   ("ratch",     "RATCH",      1, 8, 1));
        addParam(mpc::intParam   ("fade",      "FADE",       -50, 50, 0));
        addParam(mpc::floatParam ("duty",      "DUTY",       0.05f, 0.95f, 0.5f, "", 2));
        addParam(mpc::floatParam ("cursor",    "Cursor",     0, kMaxSteps, 0, "st", 2));
        addParam(mpc::choiceParam("entrylen",  "Entry Len",  {"1/8", "1/4", "1/2", "3/4", "1", "1.5", "2", "3", "4"}, 4));
        addParam(mpc::boolParam  ("stepentry", "Step Entry", false));
        addParam(mpc::boolParam  ("delete",    "Delete",     false));
        // VIEW
        addParam(mpc::intParam   ("page",      "Page",       1, kMaxSteps / 8, 1));   // 1.1: pages of Steps/Page steps (was View Start)
        addParam(mpc::intParam   ("sequence",  "Bit",        1, kSeqs, 1));
        addParam(mpc::intParam   ("selrow",    "Sel Row",    1, kRows, 1));
        // ROW
        addParam(mpc::intParam   ("rnote",     "MIDI Note",  0, 127, 36));
        addParam(mpc::floatParam ("rvel",      "Velocity",   0, 100, 100, "%", 0));
        addParam(mpc::choiceParam("rrate",     "Rate",       rates, kDefRate));
        addParam(mpc::intParam   ("rsteps",    "Steps",      1, kMaxSteps, 16));
        addParam(mpc::intParam   ("rstart",    "Range Start", 1, kMaxSteps, 1));
        addParam(mpc::intParam   ("rend",      "Range End",  1, kMaxSteps, 16));
        addParam(mpc::choiceParam("rdir",      "Direction",  {"Fwd", "Rev", "Rnd"}, 0));
        addParam(mpc::floatParam ("rswing",    "Swing",      50, 75, 50, "%", 0));
        addParam(mpc::intParam   ("ccrest",    "CC Rest",    0, 127, 64));
        // CHANCE
        std::vector<std::string> opNames, ptnNames{"always"};
        for (int o = 0; o < kNumOps; ++o) opNames.push_back(opInfo(opOfChoice(o)).name);
        for (int k = 1; k < kNumPtns; ++k) { int a, b; ptnOf(k, a, b); ptnNames.push_back(std::to_string(a) + ":" + std::to_string(b)); }
        for (int l = 0; l < kLanes; ++l)
        {
            const std::string n = std::to_string(l + 1);
            addParam(mpc::choiceParam(("op" + n).c_str(), ("Op " + n).c_str(), opNames, 0));
            addParam(mpc::floatParam(("prob" + n).c_str(), ("Prob " + n).c_str(), 0, 100, 0, "%", 0));
            addParam(mpc::choiceParam(("ptn" + n).c_str(), ("PTN " + n).c_str(), ptnNames, 0));
            addParam(mpc::intParam(("amt" + n).c_str(), ("Amount " + n).c_str(), 0, 127, 0));
        }
        // POOL
        for (int r = 0; r < kRows; ++r) addParam(mpc::boolParam(num("pool", r).c_str(), num("Row ", r).c_str(), true));
        addParam(mpc::boolParam  ("clearnote", "Clear Ops",  false));   // clears the chance lanes of the selected hit
        addParam(mpc::boolParam  ("clearall",  "Clear All Ops", false));   // 1st touch arms, 2nd touch within 3 s clears all
        // texts
        addParam(mpc::intParam   ("lastkey",   "Last Note",  0, 127, 0));
        addParam(mpc::floatParam ("viewtext",  "View Text",  0, 1, 0, "", 3));
        addParam(mpc::floatParam ("moretext",  "More Text",  0, 1, 0, "", 3));
        addParam(mpc::floatParam ("freelit",   "Free Lit",   0, 1, 1, "", 4));   // 1 = parked off the right edge
        auto disp = [&](const std::string& id, const std::string& name, float def) { addParam(mpc::floatParam(id.c_str(), name.c_str(), 0, 1, def, "", 4)); };
        for (int l = 0; l < kLanes; ++l) disp(num("chancetext", l), num("Chance ", l), 0);
        for (int r = 0; r < kRows; ++r) disp(num("labtext", r), num("Lab ", r), 0);
        // touch surfaces
        const char* tn[5] = {"roll", "ruler", "labels", "lane", "free"};
        for (int t = 0; t < 5; ++t)
        {
            addParam(mpc::floatParam((std::string(tn[t]) + "tx").c_str(), (std::string("Touch ") + tn[t] + " X").c_str(), 0, 1, 0, "", 4));
            addParam(mpc::floatParam((std::string(tn[t]) + "ty").c_str(), (std::string("Touch ") + tn[t] + " Y").c_str(), 0, 1, 0, "", 4));
        }
        // display markers
        disp("liney", "Line Y", 0.5f);
        disp("cursorx", "Cursor X", 1);
        for (int r = 0; r < kRows; ++r)
            for (int k = 0; k < kZoomN; ++k)
                disp("cellx" + std::to_string(r + 1) + "_" + std::to_string(k), "Cell X " + std::to_string(r + 1) + "." + std::to_string(k), 0);
        for (int r = 0; r < kRows; ++r) disp(num("endx", r), num("End X ", r), 1);
        for (int i = 0; i < kStepLines; ++i) disp(num("stepline", i), num("Step Line ", i), 1);
        for (int i = 0; i < kSnapLines; ++i) disp(num("snapline", i), num("Snap Line ", i), 1);
        for (int i = 0; i < kGrpLines; ++i) disp(num("grpline", i), num("Grp Line ", i), 1);
        for (int i = 0; i < kNums; ++i) disp(num("numx", i), num("Num X ", i), 0);
        for (int j = 0; j < kShown; ++j) disp(num("hity", j), num("Hit Y ", j), 0);
        for (int j = 0; j < kShown; ++j)
            for (int k = 0; k < kPieces; ++k) disp("piece" + std::to_string(j + 1) + "_" + std::to_string(k), "Piece " + std::to_string(j + 1) + "." + std::to_string(k), 0);
        for (int j = 0; j < kShown; ++j) disp(num("notchx", j), num("Notch X ", j), 0);
        for (int j = 0; j < kShown; ++j)
            for (int k = 0; k < kGaps; ++k) disp("gap" + std::to_string(j + 1) + "_" + std::to_string(k + 1), "Gap " + std::to_string(j + 1) + "." + std::to_string(k + 1), 0);
        for (int j = 0; j < kShown; ++j) disp(num("chancex", j), num("Chance X ", j), 0);
        for (int j = 0; j < kShown; ++j) disp(num("velx", j), num("Vel X ", j), 0);
        for (int j = 0; j < kShown; ++j) disp(num("vely", j), num("Vel Y ", j), 0);
        disp("sely", "Sel Y", 0);
        for (int k = 0; k < kPieces; ++k) disp("selpiece" + std::to_string(k), "Sel Piece " + std::to_string(k), 0);
        disp("selnotchx", "Sel Notch X", 0);
        for (int k = 0; k < kGaps; ++k) disp("selgap" + std::to_string(k + 1), "Sel Gap " + std::to_string(k + 1), 0);
        disp("selchancex", "Sel Chance X", 0);
        disp("selvelx", "Sel Vel X", 0); disp("selvely", "Sel Vel Y", 0);
        for (int r = 0; r < kRows; ++r) addParam(mpc::boolParam(num("on", r).c_str(), num("On ", r).c_str(), true));
        addParam(mpc::boolParam  ("pageprev",  "Page Prev",  false));   // momentary: the plugin sets it back to off
        addParam(mpc::boolParam  ("pagenext",  "Page Next",  false));
        addParam(mpc::boolParam  ("follow",    "Follow",     false));
        addParam(mpc::intParam   ("listopen",  "List Open",  0, kNumLists, 0));
        // 1.2: momentary step buttons (the plugin sets them back to off); appended, so old projects keep their indices
        addParam(mpc::boolParam  ("hitprev",   "Hit Prev",   false));
        addParam(mpc::boolParam  ("hitnext",   "Hit Next",   false));
        addParam(mpc::boolParam  ("rowprev",   "Row Prev",   false));
        addParam(mpc::boolParam  ("rownext",   "Row Next",   false));
        addParam(mpc::boolParam  ("moveprev",  "Move Prev",  false));
        addParam(mpc::boolParam  ("movenext",  "Move Next",  false));
        addParam(mpc::boolParam  ("lenprev",   "Len Prev",   false));
        addParam(mpc::boolParam  ("lennext",   "Len Next",   false));
        // 1.3 (appended)
        std::vector<std::string> ratios, ccs{"off"};
        for (int i = 0; i < kNumRatios; ++i) ratios.push_back(ratioNames()[i]);
        addParam(mpc::boolParam  ("selrowprev", "Sel Row Prev", false));
        addParam(mpc::boolParam  ("selrownext", "Sel Row Next", false));
        addParam(mpc::choiceParam("rmode",     "Rate Mode",  {"Musical", "Ratio"}, 0));
        addParam(mpc::choiceParam("rratio",    "Ratio",      ratios, kDefRatio));
        addParam(mpc::intParam   ("rfine",     "Fine",       -10, 10, 0));
        for (int k = 0; k < 4; ++k) addParam(mpc::intParam(num("lock", k).c_str(), num("Lock ", k).c_str(), -1, kValMax, -1));
        addParam(mpc::choiceParam("lanesel",   "Lane",       {"VEL", "L1", "L2", "L3", "L4"}, 0));
        addParam(mpc::intParam   ("lnsteps",   "Lane Steps", 1, kMaxSteps, 16));
        addParam(mpc::choiceParam("lnrate",    "Lane Rate",  rates, kDefRate));
        addParam(mpc::choiceParam("lnmode",    "Lane Mode",  {"Musical", "Ratio"}, 0));
        addParam(mpc::choiceParam("lnratio",   "Lane Ratio", ratios, kDefRatio));
        addParam(mpc::intParam   ("lnfine",    "Lane Fine",  -10, 10, 0));
        addParam(mpc::choiceParam("lndir",     "Lane Dir",   {"Fwd", "Rev", "Rnd"}, 0));
        addParam(mpc::intParam   ("lnrest",    "Rest",       0, kValMax, 500));
        for (int k = 0; k < kZoomN; ++k) disp(num("lnplayx", k), num("Lane Play X ", k), 0);
        for (int j = 0; j < kMaxSteps; ++j) disp(num("lnbary", j), num("Lane Bar Y ", j), 0);
        addParam(mpc::boolParam  ("seqcopy",   "Copy",       false));
        addParam(mpc::boolParam  ("seqpaste",  "Paste",      false));
        addParam(mpc::boolParam  ("seqclear",  "Clear Bit",  false));
        for (int r = 0; r < kRows; ++r) disp(num("notetext", r), num("Note Text ", r), 0);
        // 2026-11-24: LANE drawing knobs and the cursor (one marker per Steps/Page size)
        addParam(mpc::intParam   ("lnstep",    "Lane Step",  1, kMaxSteps, 1));
        addParam(mpc::intParam   ("lnvalue",   "Lane Value", 0, kValMax, 500));
        for (int k = 0; k < kZoomN; ++k) disp(num("lncurx", k), num("Lane Cur X ", k), 0);
        addParam(mpc::boolParam  ("lnprev",    "Lane Prev",  false));   // 2026-11-25: < > of Lane Step
        addParam(mpc::boolParam  ("lnnext",    "Lane Next",  false));
        // 2026-11-25: ratchet hits of the selected hit (x-park values of the pieces)
        for (int l = 0; l < kHitLevels; ++l)
            for (int k = 0; k < 8; ++k)
                for (int pc = 0; pc < hitPieces(k); ++pc)
                {
                    const std::string sfx = std::to_string(l + 1) + "." + std::to_string(k + 1) + "." + std::to_string(pc);
                    addParam(mpc::floatParam(("rhitx" + sfx).c_str(), ("RHit X " + sfx).c_str(), 0, 1, 0, "", 4));
                }
        // 2026-11-25 (user): the edited sequence's length cap and common restart
        addParam(mpc::intParam   ("maxsteps",  "Max Steps",  1, kMaxSteps, 7));
        addParam(mpc::boolParam  ("restart",   "Restart",    false));
        addParam(mpc::choiceParam("restartrate", "Restart Rate", rates, kDefRate));
        for (int r = 0; r < kRows; ++r) disp(num("shadex", r), num("Shade X ", r), 1);
        disp("lnshadex", "Lane Shade X", 1);
        addParam(mpc::boolParam  ("hitcopy",   "Copy Hit",   false));
        addParam(mpc::boolParam  ("hitpaste",  "Paste Hit",  false));
        for (int k = 4; k < kLocks; ++k) addParam(mpc::intParam(num("lock", k).c_str(), num("Lock ", k).c_str(), -1, kValMax, -1));
        addParam(mpc::intParam   ("drumtrack", "Drum Track", 1, 64, 1));
        disp("pbstatus", "paramBridge", 0);
        addParam(mpc::choiceParam("asslot",   "Slot",       {"L1", "L2", "L3", "L4", "Lock 1", "Lock 2", "Lock 3", "Lock 4",
                                                             "Lock 5", "Lock 6", "Lock 7", "Lock 8", "REV", "CC"}, 0));
        addParam(mpc::choiceParam("asmode",   "Mode",       {"Off", "Fixed", "Row Pad"}, 0));
        addParam(mpc::intParam   ("astrack",  "Track",      1, 64, 1));
        addParam(mpc::intParam   ("astarget", "Target",     0, 133, 0));
        addParam(mpc::intParam   ("asparam",  "Param",      0, 4095, 0));
        addParam(mpc::boolParam  ("aslearn",  "Learn",      false));
        addParam(mpc::boolParam  ("asall",    "All Rows",   false));
        disp("astext", "Assign", 0);
        addParam(mpc::boolParam  ("aspopulate", "Populate", false));   // user 2026-11-29: fetch the names on a press
        for (int r = 0; r < 6; ++r) disp(num("trrow", r), num("Track Row ", r), 0);
        for (int r = 0; r < 10; ++r) disp(num("prrow", r), num("Param Row ", r), 0);
        // 2026-11-28 (user): finger-scrolled lists
        for (const char* t : {"trk", "prm"})
        {
            addParam(mpc::floatParam((std::string("l") + t + "tx").c_str(), (std::string("Touch ") + t + " X").c_str(), 0, 1, 0, "", 4));
            addParam(mpc::floatParam((std::string("l") + t + "ty").c_str(), (std::string("Touch ") + t + " Y").c_str(), 0, 1, 0, "", 4));
        }
        for (int r = 6; r < kTrRowsN; ++r) disp(num("trrow", r), num("Track Row ", r), 0);
        for (int r = 10; r < kPrRowsN; ++r) disp(num("prrow", r), num("Param Row ", r), 0);
        for (const char* b : {"trbar", "prbar"})
            for (int k = 0; k < kBarPieces; ++k)
            {
                disp(std::string(b) + "x" + std::to_string(k), std::string(b) + " X" + std::to_string(k), 0);
                disp(std::string(b) + "y" + std::to_string(k), std::string(b) + " Y" + std::to_string(k), 0);
            }
        // 2026-11-28 round 3 (user)
        for (int r = 0; r < kTrRowsV; ++r) addParam(mpc::choiceParam(num("trsel", r).c_str(), num("Track Sel ", r).c_str(), {"Off", "On"}, 0));
        for (int r = 0; r < kPrRowsV; ++r) addParam(mpc::choiceParam(num("prsel", r).c_str(), num("Param Sel ", r).c_str(), {"Off", "On"}, 0));
        addParam(mpc::floatParam ("trqs",     "Track Scroll", 0, 1, 0.5f, "", 4));
        addParam(mpc::floatParam ("prqs",     "Param Scroll", 0, 1, 0.5f, "", 4));
        addParam(mpc::choiceParam("asopen",   "Assign Open", {"Off", "On"}, 0));
        disp("astitle", "Assign Title", 0);
        addParam(mpc::choiceParam("asop",     "As Op",      {"REV", "CC"}, 0));
        addParam(mpc::boolParam  ("laneas",   "Lane Assign", false));
        for (int k = 0; k < 8; ++k) addParam(mpc::boolParam(num("lockas", k).c_str(), num("Lock Assign ", k).c_str(), false));
        disp("ashint", "Assign Hint", 0);   // user 2026-11-28: which Q-Link scrolls
        for (int k = 0; k < 8; ++k) disp(num("lockname", k), num("Lock Name ", k), 0);   // user 2026-11-28: assigned slots
        disp("lanename", "Lane Name", 0);
        for (int k = 0; k < 8; ++k) addParam(mpc::choiceParam(num("lockon", k).c_str(), num("Lock On ", k).c_str(), {"Off", "On"}, 0));
        addParam(mpc::choiceParam("laneon", "Lane On", {"Off", "On"}, 0));
        for (int k = 0; k < 4; ++k) addParam(mpc::choiceParam(num("lanemark", k).c_str(), num("Lane Mark ", k).c_str(), {"Off", "On"}, 0));
        for (int k = 0; k < 2; ++k) addParam(mpc::choiceParam(num("opmark", k).c_str(), num("Op Mark ", k).c_str(), {"Off", "On"}, 0));
        addParam(mpc::choiceParam("tgton", "Target On", {"Off", "On"}, 1));   // user 2026-11-29
        // selection phase (user 2026-12-05)
        addParam(mpc::choiceParam("tool",     "Tool",       {"DRAW", "SELECT", "ERASE"}, 0));
        addParam(mpc::boolParam  ("selall",   "All",        false));   // lit while every hit is selected
        addParam(mpc::boolParam  ("seldel",   "Del",        false));   // momentary
        addParam(mpc::boolParam  ("selundo",  "Undo",       false));   // momentary
        addParam(mpc::boolParam  ("seldup",   "Dup",        false));   // momentary
        disp("seltext", "Sel Text", 0);
        for (int j = 0; j < kShown; ++j) disp(num("markx", j), num("Mark X ", j), 0);
        for (int k = 0; k < 2; ++k)
            for (const char* a : {"hx", "hy", "vx", "vy"}) disp("box" + std::to_string(k + 1) + a, "Box " + std::to_string(k + 1) + " " + a, 0);
        addParam(mpc::floatParam ("prpage",   "Param Page", 0, 1, 0.5f, "", 4));   // user 2026-12-12: one page per step
        addParam(mpc::intParam   ("bitcur",   "Bit Cur",    0, kSeqs - 1, 0));   // BITS page (user 2026-12-15)
        addParam(mpc::intParam   ("bitwait",  "Bit Wait",   0, kSeqs, 0));
        addParam(mpc::intParam   ("bitpick",  "Bit Pick",   0, kSeqs, 0));
        addParam(mpc::intParam   ("bitflash", "Bit Flash",  0, 2 * kSeqs, 0));   // paste / clear feedback (user 2026-12-16)
        addParam(mpc::boolParam  ("sropen",   "Search Open", false));   // the PARAM list search (user 2026-12-16)
        disp("kbdx", "Kbd X", 0);
        disp("kbdy", "Kbd Y", 0);
        addParam(mpc::intParam   ("kbdlit",   "Kbd Lit",    0, skbd::keyCount(), 0));
        addParam(mpc::boolParam  ("kbddig",   "Kbd Digits", false));
        disp("srtext", "Search Text", 0);
        addParam(mpc::boolParam  ("srempty",  "Search Empty", true));
        addParam(mpc::boolParam  ("srnone",   "Search No Match", false));
        addParam(mpc::intParam   ("aslayer",  "Layer",      0, 9, 0));   // LAYER (user 2026-12-16)
        addParam(mpc::boolParam  ("layeron",  "Layer On",   false));
        // MATRIX (user 2026-12-17): the shown page, its 4 rows as mirrors (named as the column headers: the knob overlay
        // and the Q-Link display show them), the picker. None is automatable (user: "the matrix stuff is not automatable")
        addParam(mpc::intParam("mxpage", "Mx Page", 0, mmx::kPages - 1, 0));
        for (int r = 0; r < mmx::kRowsShown; ++r)
        {
            const std::string k = "mx" + std::to_string(r + 1), n = "Mx" + std::to_string(r + 1) + " ";
            addParam(mpc::intParam((k + "src").c_str(), "SOURCE", 0, kMxSources - 1, 0));
            addParam(mpc::intParam((k + "amt").c_str(), "AMT", -100, 100, 100));
            addParam(mpc::boolParam((k + "dir").c_str(), "DIR", false));
            addParam(mpc::intParam((k + "min").c_str(), "MIN", 0, 100, 0));
            addParam(mpc::intParam((k + "max").c_str(), "MAX", 0, 100, 100));
            addParam(mpc::intParam((k + "via").c_str(), "VIA SOURCE", 0, kMxSources - 1, 0));
            addParam(mpc::intParam((k + "vamt").c_str(), "VIA AMT", 0, 100, 100));
            addParam(mpc::intParam((k + "shp").c_str(), "SHAPER", 0, mmx::kShapers - 1, 0));
            addParam(mpc::intParam((k + "samt").c_str(), "SHAPER AMT", 0, 100, 100));
            addParam(mpc::floatParam((k + "tstep").c_str(), "TARGET", 0, 1, 0.5f, "", 2));
            for (const char* o : {"osrc", "otgt", "ovia", "oshp"}) addParam(mpc::boolParam((k + o).c_str(), (n + o).c_str(), false));
            disp(k + "line1", n + "Line 1", 0);
            disp(k + "line2", n + "Line 2", 0);
            addParam(mpc::boolParam((k + "tgton").c_str(), (n + "Tgt On").c_str(), false));
        }
        addParam(mpc::intParam("mxpkopen", "Pk Open", 0, 3, 0));
        disp("mxpktitle", "Pk Title", 0);
        addParam(mpc::boolParam("mxpkbackon", "Pk Back On", false));
        addParam(mpc::boolParam("mxpkback", "Pk Back", false));
        for (int r = 0; r < kMxPkRows; ++r) disp("mxpkrow" + std::to_string(r), "Pk Row " + std::to_string(r + 1), 0);
        for (int r = 0; r < kMxPkRows; ++r) addParam(mpc::boolParam(("mxpksel" + std::to_string(r)).c_str(), ("Pk Sel " + std::to_string(r + 1)).c_str(), false));
        for (int r = 0; r < kMxPkRows; ++r) addParam(mpc::boolParam(("mxpkarrow" + std::to_string(r)).c_str(), ("Pk Arrow " + std::to_string(r + 1)).c_str(), false));
        for (int r = 0; r < kMxPkRows; ++r) addParam(mpc::boolParam(("mxpktick" + std::to_string(r)).c_str(), ("Pk Tick " + std::to_string(r + 1)).c_str(), false));
        addParam(mpc::floatParam("mxpktx", "Pk X", 0, 1, 0, "", 4));
        addParam(mpc::floatParam("mxpkty", "Pk Y", 0, 1, 0, "", 4));
        for (int b = 0; b < 10; ++b)
        {
            addParam(mpc::floatParam(("mxpkbx" + std::to_string(b)).c_str(), ("PkBar X" + std::to_string(b)).c_str(), 0, 1, 0, "", 4));
            addParam(mpc::floatParam(("mxpkby" + std::to_string(b)).c_str(), ("PkBar Y" + std::to_string(b)).c_str(), 0, 1, 0, "", 4));
        }
        for (int k = 0; k < 8; ++k) addParam(mpc::boolParam(("mxpgu" + std::to_string(k + 1)).c_str(), ("Pg Used " + std::to_string(k + 1)).c_str(), false));   // user 2026-12-18
        for (int k = 0; k < 4; ++k) addParam(mpc::boolParam(("mxrwu" + std::to_string(k + 1)).c_str(), ("Row Used " + std::to_string(k + 1)).c_str(), false));
        // the MATRIX Q-Links' helpers (common/mod_matrix_params.h): not automatable
        static const char* helpName[3] = {"SOURCE", "AMT", "VIA AMT"};
        for (int k = 0; k < kMxHelpN; ++k) addParam(mpc::floatParam(("qhx" + std::to_string(k + 1)).c_str(), helpName[k % 3], 0, 1, 0.5f, "", 3));
        // automation targets: the Q-Link controls without navigation and note/hit editing (user 2026-12-12);
        // screen markers, touch pads, buttons and texts are not automatable
        keepauto::apply(params_, {
            "Group", "Pad # Note", "Out Ch", "PTN Count", "Reset", "MIDI Note", "Velocity", "Rate", "Steps",
            "Range Start", "Range End", "Direction", "Swing", "CC Rest", "Bit",
            "Op #", "Prob #", "PTN #", "Amount #", "Row #", "Rate Mode", "Ratio", "Fine", "Lock #",
            "Lane Steps", "Lane Rate", "Lane Mode", "Lane Ratio", "Lane Fine", "Lane Dir", "Rest",
            "Max Steps", "Restart", "Restart Rate", "Drum Track",
        });

        if (numParams() != kNumAll) std::abort();
        mxSrcName(0);   // MATRIX: the 239 source names, made here (not on the audio thread)   // the index layout and the parameter list must match
        for (auto& f : notify_) f.store(false);
        for (int r = 0; r < kRows; ++r) for (int l = 0; l < kParamLanes; ++l) { lnN_[r][l] = kNoStep; lnIdx_[r][l] = -1; laneSent_[r][l] = -1; }
        asSearch_.reserve(skbd::kMaxText + 8); kbd_.text.reserve(skbd::kMaxText + 8);   // the search: no allocation later
        pb_ = pb_load();   // direct-params: paramBridge, loaded by the plugin itself (NULL: lanes and locks set nothing)
        for (int i = 0; i < kNumAll; ++i) { lastSeen_[i] = getNormalised(i); computed_[i] = -1; }
        for (int& k : keyNote_) k = -1;
        for (int r = 0; r < kRows; ++r) { engines_[r].home = r; engines_[r].reset(); }
        sctx_.pool = &pool_;
        sctx_.nextRow = &PercSeq::nextRowThunk;
        sctx_.user = this;
        pool_.set(model_->pool);
        rebuildAll();
        refreshView();
        *saved_ = *model_;   // 2026-11-25: here, not as a full copy on the first audio block
        savedAll_ = false; savedDirty_ = true;
        const int n = slot_.take(g_instances);
        if (n == 0) std::snprintf(clientName_, sizeof clientName_, "percSeq");
        else        std::snprintf(clientName_, sizeof clientName_, "percSeq %d", n + 1);
        midiThread_ = std::thread([this] { midiLoop(); });
        worker_ = std::thread([this] { workerLoop(); });
    }

    ~PercSeq() override
    {
        quit_.store(true);
        wake_.post();
        wakeMidi_.post();
        if (worker_.joinable()) worker_.join();
        if (midiThread_.joinable()) midiThread_.join();
        seqBus_.close();
    }

    void prepare(double, int) override {}

    // Audio thread, after resume or a state load.
    void reset() override
    {
        bool loaded = false;
        int ready = 2;
        if (stState_.compare_exchange_strong(ready, 3))   // review PS-11: take a finished load (a pointer swap, no copy)
        {
            std::swap(model_, staging_);
            stState_.store(0);
            edSeq_ = engSeq_ = std::max(0, std::min(kSeqs - 1, stagingView_[0]));
            selRow_ = std::max(0, std::min(kRows - 1, stagingView_[1]));
            sel_ = stagingView_[2]; viewStart_ = stagingView_[3];
            savedDirty_ = true;   // 2026-11-25: saved_ got the whole model in loadExtraState (UI thread); this
                                  // copies the edited sequence and the mask / pool again (small)
            for (Sequence& q : model_->seqs) clearSelIn(q);   // selection phase: the selection is not loaded
            dropUndo();
            loaded = true;
        }
        allNotesOff();
        for (Engine& e : engines_) { e.reset(); e.restart(); }
        for (int i = 0; i < kNumAll; ++i) lastSeen_[i] = getNormalised(i);
        for (Touch& t : touch_) t = Touch();
        if (edSeq_ != engSeq_) { engSeq_ = edSeq_; pendSwitch_ = false; }
        refresh();   // 12d: the selection is not loaded, so after a load nothing is selected
        if (sel_ < 0) refRow_ = selRow_;
        hitSelPrev_ = (int)std::lround(get(kHitSel));
        viewStart_ = std::max(0, std::min(kMaxSteps - 1, viewStart_));
        cursor_ = std::max(0.0f, std::min((float)kMaxSteps, get(kCursor)));
        echo(kListOpen, 0);
        searchInit();   // the PARAM list search (user 2026-12-16)
        mxAfterLoad();   // MATRIX: the picker closed, restored touch values are no touch (2026-12-17)
        trK_.seed(getNormalised(kTrQS)); prK_.seed(getNormalised(kPrQS)); pgK_.seed(getNormalised(kPrPage));   // loaded knob values are no turn
        mxStepTries_ = 0;
        for (int i = kHitPrev; i <= kLenNext; ++i) echo(i, 0);   // momentary buttons start off
        echo(kSeqCopy, 0);   // PASTE and CLEAR modes come back as saved (user 2026-12-15)
        echo(kBitPick, 0);
        for (int i = kSelDel; i <= kSelDup; ++i) echo(i, 0);   // selection phase: momentary
        padNote_ = getInt(kPadNote);
        if (!padNoteOk(padNote_)) { padNote_ = kPadHighMin; echo(kPadNote, (float)padNote_); }
        for (int r = 0; r < kRows; ++r) model_->pool[r] = getBool(kPool0 + r);
        pool_.set(model_->pool);
        seqEvN_ = 0;
        for (double& a : anchor_) a = 0;
        rebuildAll();
        syncLaneOps();
        echoRow();
        echoHit();
        if (loaded)
        {
            primeOnly_ = true;
            refreshView();
            primeOnly_ = false;
            trustRestored_ = true;
            // selection phase: a project saved with a selection or a box restores their marks; nothing is
            // selected after a load, so these are written as computed
            for (int i = kMarkX0; i < kSrOpen; ++i)   // the x values only: a parked x hides the picture (not the search / LAYER, 2026-12-16)
                if (i != kPrPage && (i < kBoxX0 || (i - kBoxX0) % 2 == 0) && getNormalised(i) != computed_[i]) { setNormalised(i, computed_[i]); lastSeen_[i] = computed_[i]; textNotify(i); }
            for (int i : {(int)kSelAll, (int)kSelText})
                if (getNormalised(i) != computed_[i]) { setNormalised(i, computed_[i]); lastSeen_[i] = computed_[i]; textNotify(i); }
        }
        else
        {
            for (int i = 0; i < kNumAll; ++i) computed_[i] = -1;
            refreshView();
        }
        viewDirty_ = false;
        wake_.post();
    }

    void process(mpc::ProcessContext& ctx) override
    {
        bool sent = false;
        mxUsedOf(model_->seqs[engSeq_]);   // MATRIX: which sources a row with a target uses (user 2026-12-17)
        knobDt_ = (float)(ctx.numFrames / (ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0));
        pollEdits();
        if (previewNote_ >= 0 && msNow() >= previewOffMs_) { sendNow(0x80, (uint8_t)previewNote_, 0); previewNote_ = -1; sent = true; }
        if (previewSent_) { previewSent_ = false; sent = true; }

        // MIDI in: sequence notes, step entry and preview
        const mpc::Transport& tr = ctx.transport;
        const bool playing = tr.valid && tr.playing && tr.ppqValid;
        for (int i = 0; i < ctx.numMidiEvents; ++i)
        {
            const mpc::MidiEvent& e = ctx.midi[i];
            if (e.isNoteOn() && isSeqNote(e.note()))
            {
                echo(kLastKey, (float)e.note());
                if (!playing) selectSequence(e.note() - kSeqNote0);
                else if (seqEvN_ < kMaxSeqEv) { seqEv_[seqEvN_].at = std::max(0, std::min(ctx.numFrames - 1, e.sampleOffset)); seqEv_[seqEvN_].seq = e.note() - kSeqNote0; ++seqEvN_; }
            }
            else if (e.isNoteOff() && isSeqNote(e.note())) {}   // ignored
            else if (e.isNoteOn()) { onKey(e.note(), e.velocity()); sent = true; }
            else if (e.isNoteOff()) { offKey(e.note()); sent = true; }
            else if (e.isAllNotesOff()) { for (int k = 0; k < 128; ++k) offKey(k); sent = true; }
        }
        if (dirtyRows_) { rebuildDirty(); savedDirty_ = true; viewDirty_ = true; }

        // transport
        const double sr = ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0;
        const double bpm = (tr.tempoValid && tr.bpm > 1) ? tr.bpm : 120.0;
        const double qps = bpm / 60.0 / sr;   // quarter notes per sample
        bpm_ = bpm;
        // The MPC reports the song position rounded to small ticks; the plugin runs its own steady
        // clock and follows the MPC only slowly (forward only); a jump restarts every row (scalaSeq 2.0.1).
        const bool jump = !wasPlaying_ || std::fabs(tr.ppqPos - expectPpq_) > 0.05;
        const double base = jump ? tr.ppqPos : expectPpq_ + std::max(0.0, 0.05 * (tr.ppqPos - expectPpq_));
        if (!playing && wasPlaying_) { flushOutput(); restCCs(); sent = true; }
        barQ_ = tr.timeSigDenominator > 0 ? 4.0 * tr.timeSigNumerator / tr.timeSigDenominator : 4.0;
        const bool ptnBars = choiceAt(kPtnMode) == 1;
        const int barCount = (int)std::floor(tr.ppqPos / barQ_);
        for (int r = 0; r < kRows; ++r)
        {
            engines_[r].dir = model_->seqs[engSeq_].rows[r].dir;
            engines_[r].ptnBars = ptnBars;
            engines_[r].barCount = barCount;
        }
        const int resetBars = getInt(kReset);
        const double resetQ = resetBars > 0 ? resetBars * barQ_ : 0;
        const double cycQ = cycleQ();   // 2026-11-25: Restart of the playing sequence (0 = off)

        // seqSwitch (common/seq_bus.h): a command switches as a sequence note does (the notes stay)
        {
            int q = -1;
            const int at = seqBus_.block(playing, base, qps, ctx.numFrames, q);
            if (at >= 0 && q >= 0 && q < kSeqs)
            {
                if (!playing) selectSequence(q);
                else if (seqEvN_ < kMaxSeqEv)
                {
                    int j = seqEvN_++;   // in sample order with the sequence notes of this block
                    while (j > 0 && seqEv_[j - 1].at > at) { seqEv_[j] = seqEv_[j - 1]; --j; }
                    seqEv_[j].at = at; seqEv_[j].seq = q;
                }
            }
        }
        if (playing)
        {
            cacheRows();
            if (jump) { restartAll(base, false); sent = true; }
            else
                // 1.1: a row switched off stops now; a row switched on waits for the next bar line
                for (int r = 0; r < kRows; ++r)
                {
                    const bool on = playRow(r).on;
                    if (!on && (rowLive_[r] || rowPend_[r])) { stopRow(r); sent = true; }
                    else if (on && !rowLive_[r]) rowPend_[r] = true;
                }
            int ev = 0;
            double prevP = jump ? base : lastP_;
            // 2026-11-25 (performance): the next bar line and Reset point after prevP. The exact checks below
            // (floor of p and prevP) run only from 1e-6 quarter before them on (before: 3 floor divisions
            // per sample); far from a boundary they cannot be true.
            double barNext = (std::floor(prevP / barQ_) + 1) * barQ_;
            double resetNext = resetQ > 0 ? (std::floor(prevP / resetQ) + 1) * resetQ : 0;
            double cycNext = cycQ > 0 ? (std::floor(prevP / cycQ) + 1) * cycQ : 0;
            // 2026-11-25 (performance): a row that stays idle the whole block (no hit sounds, waits or starts,
            // the step does not change) is ticked once, at the last sample, instead of at every sample: the
            // engine ends the same (Engine::idleTill). Not in a block with a sequence note, a jump, a pending
            // switch, a Reset or a row start, or while a hit uses SND NEXT (it reads every row's position).
            {
                const double pEnd = base + (ctx.numFrames - 1) * qps;
                bool blockOk = !jump && seqEvN_ == 0 && !pendSwitch_ && !anySndNext_ && ctx.numFrames > 0
                               && !(resetQ > 0 && pEnd >= resetNext - 1e-6) && !(cycQ > 0 && pEnd >= cycNext - 1e-6);
                if (blockOk && pEnd >= barNext - 1e-6)
                    for (int r = 0; r < kRows; ++r) if (rowPend_[r]) blockOk = false;
#ifdef PERCSEQ_TEST
                if (testNoSkip) blockOk = false;
#endif
                for (int r = 0; r < kRows; ++r)
                {
                    skip_[r] = false;
                    if (!blockOk || !rowLive_[r] || empty_[r] || rowStarted_[r]) continue;
                    const double x0 = (base + ahead_[r] - anchor_[r]) * invLoop_[r];
                    const double x1 = (pEnd + ahead_[r] - anchor_[r]) * invLoop_[r];
                    if (std::floor(x0) != std::floor(x1)) continue;   // the loop wraps in the block
                    skip_[r] = engines_[r].idleTill(phaseOf(r, pEnd + ahead_[r]), tab(tIdx_, r));
                }
            }
            for (int i = 0; i < ctx.numFrames; ++i)
            {
                const double p = base + i * qps;
                bool restarted = false;
                const bool nearBar = p >= barNext - 1e-6, nearReset = resetQ > 0 && p >= resetNext - 1e-6;
                const bool nearCyc = cycQ > 0 && p >= cycNext - 1e-6;
                // sequence notes switch at their sample and start the sequence there
                while (ev < seqEvN_ && seqEv_[ev].at <= i)
                {
                    selectSequence(seqEv_[ev].seq);
                    switchNow();
                    restartAll(p, true);
                    restarted = true;
                    ++ev;
                }
                if (!restarted && !(jump && i == 0) && (nearBar || nearReset || nearCyc))
                {
                    // the Sequence knob: the new sequence starts at the next bar line
                    if (pendSwitch_ && std::floor(p / barQ_) > std::floor(prevP / barQ_))
                    {
                        switchNow();
                        restartAll(std::floor(p / barQ_) * barQ_, true);
                        restarted = true;
                    }
                    // Reset: every N bars all rows start again at their Range Start
                    else if (resetQ > 0 && std::floor(p / resetQ) > std::floor(prevP / resetQ))
                    {
                        restartAll(std::floor(p / resetQ) * resetQ, true);
                        restarted = true;
                    }
                    // 2026-11-25 (user): Restart: every Max Steps x Restart Rate all rows start again at their Range Start
                    else if (cycQ > 0 && std::floor(p / cycQ) > std::floor(prevP / cycQ))
                    {
                        restartAll(std::floor(p / cycQ) * cycQ, true);
                        restarted = true;
                    }
                    // rows switched on start at their Range Start at the next bar line
                    else if (std::floor(p / barQ_) > std::floor(prevP / barQ_))
                        for (int r = 0; r < kRows; ++r)
                            if (rowPend_[r]) { restartRow(r, std::floor(p / barQ_) * barQ_); rowStarted_[r] = true; }
                }
                if (nearBar) barNext = (std::floor(p / barQ_) + 1) * barQ_;
                if (nearReset) resetNext = (std::floor(p / resetQ) + 1) * resetQ;
                if (nearCyc) cycNext = (std::floor(p / cycQ) + 1) * cycQ;
                if (!restarted)
                    for (int r = 0; r < kRows; ++r)
                    {
                        if (rowStarted_[r]) { rowStarted_[r] = false; continue; }
                        if (rowLive_[r] && !empty_[r] && !skip_[r]) tickRow(r, p + ahead_[r], true);
                    }
                for (int r = 0; r < kRows; ++r) if (rowLive_[r] && laneOn_[r]) tickLanes(r, p);   // 1.3; 2026-11-25: rows with a lane on
                if (emitDue(p)) sent = true;
                prevP = p;
            }
            expectPpq_ = base + ctx.numFrames * qps;
            lastP_ = prevP;
            // rows without hits only move their playhead: one tick per block (a block is shorter
            // than the shortest step, 1/64 at 300 bpm = 551 samples, except 512-frame blocks above 320 bpm)
            for (int r = 0; r < kRows; ++r) if (empty_[r] && rowLive_[r]) tickRow(r, prevP + ahead_[r], true);
            for (int r = 0; r < kRows; ++r)
                if (skip_[r])   // 2026-11-25
                {
                    tickRow(r, prevP + ahead_[r], true);
                    skip_[r] = false;
#ifdef PERCSEQ_TEST
                    ++testSkips;
#endif
                }
            // playheads: the step each row is at now (the engines run ahead); see FOLLOW below
            for (int r = 0; r < kRows; ++r)
            {
                StepFifo& f = stepFifo_[r];
                while (f.n > 0 && f.t[f.head] <= expectPpq_)
                {
                    dispStep_[r] = f.step[f.head];
                    f.head = (f.head + 1) % kFifo; --f.n;
                }
            }
        }
        else
        {
            for (int& s : dispStep_) s = -1;
            if (pendSwitch_) switchNow();
        }
        wasPlaying_ = playing;
        seqEvN_ = 0;
        // BITS page (user 2026-12-15): amber = the playing bit; blue = the bit that waits for the bar line (the Bit
        // knob or a bit button), else a seqSwitch command that waits (NEXT BAR)
        echo(kBitCur, (float)engSeq_);
        echo(kBitWait, pendSwitch_ ? (float)(edSeq_ + 1) : seqBus_.follow.waiting ? (float)(seqBus_.follow.seq + 1) : 0.0f);
        sampleCount_ += (uint64_t)std::max(0, ctx.numFrames);
        // 1.1: FOLLOW: the page follows the selected row's playhead
        if (playing && getBool(kFollow) && dispStep_[selRow_] >= 0 && dispStep_[selRow_] / (int)zoom() != page())
            setPage(dispStep_[selRow_] / (int)zoom());
        if (viewDirty_) { refreshView(); viewDirty_ = false; }
        // 1.1: each row's current step as a square, one marker per zoom size (the others parked). Review PS-6 (user
        // 2026-12-18): while playing at most 15 updates a second, so edits get the report budget first
        const uint64_t phGap = (uint64_t)(0.066 * std::max(8000.0, (double)ctx.sampleRate));
        const bool phNow = !playing || sampleCount_ - phLast_ >= phGap;
        if (phNow) phLast_ = sampleCount_;
        if (phNow) for (int r = 0; r < kRows; ++r)
        {
            const int st = rowLive_[r] ? dispStep_[r] : -1;
            const bool show = st >= 0 && st >= viewStart_ && st < viewStart_ + zoom() - kEps;
            for (int k = 0; k < kZoomN; ++k)
                setDisp(kCellX0 + r * kZoomN + k, xPark(pxOfPos((float)st), kGW / (8 << k), show && k == zoomClass()));
        }
        // 1.3: LANE: the current step of the shown lane (red line under the bars)
        {
            const int ls = choiceAt(kLaneSel);
            // 2026-11-22 (user): VEL shows the selected row's playhead; a CC lane its own current step
            const int st = !playing ? -1 : ls > 0 ? lnIdx_[selRow_][ls - 1] : dispStep_[selRow_];
            const bool show = st >= 0 && st >= viewStart_ && st < viewStart_ + zoom() - kEps;
            for (int k = 0; k < kZoomN; ++k)
                setDisp(kLnPlayX0 + k, xParkLane(pxOfPos((float)st) * kLK, show && k == zoomClass()));
        }
        {   // 2026-11-22: "+N kept" of the selected row
            const int k = row().keptOutside();
            if (tKept_.exchange(k) != k) textNotify(kMoreText);
        }
        // review PS-5: only MIDI or a paramBridge send wakes the MIDI thread (screen changes go out from the worker)
        if (sendPending_) { sendPending_ = false; sent = true; }
        // copy for project saving: the edited sequence only (2026-11-25: the full copy after a load is made in
        // loadExtraState on the UI thread; savedAll_ is left for the tests)
        if ((savedDirty_ || savedAll_ || savedSeqs_) && savedMutex_.try_lock())
        {
            if (stState_.load() == 0)   // 2026-11-25: not while a load is written or waits for reset() (saved_ has the loaded data)
            {
                if (savedAll_) *saved_ = *model_;
                else saved_->seqs[edSeq_] = model_->seqs[edSeq_];
                for (int q = 0; q < kSeqs; ++q)   // bits that a PASTE / CLEAR mode changed (user 2026-12-15)
                    if (savedSeqs_ & (1u << q)) saved_->seqs[q] = model_->seqs[q];
                savedSeqs_ = 0;
                for (int r = 0; r < kRows; ++r) saved_->pool[r] = model_->pool[r];
                savedMutex_.unlock();
                savedDirty_ = savedAll_ = false;
            }
            else savedMutex_.unlock();
        }
        if (sent) { wakeMidi_.post(); notifyPending_ = false; }
    }

    // the text of a chance lane's Amount (as the Amount knob shows it)
    static std::string amountText(int op, int v)
    {
        char b[32];
        switch (opInfo(op).unit)
        {
            case U_NONE: return "-";
            case U_GATE: std::snprintf(b, sizeof b, "%s st", gateName(v)); break;
            case U_ROWS:
                if (v == 0 && (op == O_SNDRP || op == O_SNDRM || op == O_SNDR)) return "pool";
                std::snprintf(b, sizeof b, "%d rows", v); break;
            case U_X: std::snprintf(b, sizeof b, "x%d", v); break;
            case U_REP: std::snprintf(b, sizeof b, "+%d", v); break;
            case U_RND: std::snprintf(b, sizeof b, "+-%d", v); break;
            case U_PCT: std::snprintf(b, sizeof b, "%d%%", v); break;
            case U_TO: std::snprintf(b, sizeof b, "step %d", v); break;
            case U_FLAM: std::snprintf(b, sizeof b, "%d/96", v); break;
            case U_CC: std::snprintf(b, sizeof b, "val %d", v); break;
            default: std::snprintf(b, sizeof b, "%d", v); break;
        }
        return b;
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        if (index >= kMxHelp0) { const int c = mxHelpControl(index - kMxHelp0); return mxText(c - kMx0, getInt(c), out); }   // the text of the control it turns
        if (index >= kMx0) return mxText(index - kMx0, (int)std::lround(plain), out);   // MATRIX (user 2026-12-17)
        char b[40];
        const int v = (int)std::lround(plain);
        switch (index)
        {
            // direct-params: ASSIGN texts (cached by the worker thread; no paramBridge call here)
            case kAsTrack: { std::lock_guard<std::mutex> l(asMutex_); out = trackLabel(v); return true; }
            case kAsTarget:
                if (v >= fxt::kKnobFirst) out = insertKnobText(v);
                else if (v >= 128) out = v == 128 ? "Prog" : "Plug";
                else if (browsedKeygroup()) out = "KG " + std::to_string(v + 1);   // user 2026-12-16: keygroups as pads
                else { std::snprintf(b, sizeof b, "%c%02d", 'A' + v / 16, v % 16 + 1); out = b; }
                return true;
            case kAsParam: { std::lock_guard<std::mutex> l(asMutex_); out = v >= 0 && v < (int)prList_.size() ? prList_[v].name : std::string(); return true; }
            case kSrText: { std::lock_guard<std::mutex> l(asMutex_); out = asSearch_; return true; }
            case kAsLayer: out = v <= 0 ? (browsedKeygroup() ? "Keygroup" : "Pad") : v >= 9 ? "All Layers" : "Layer " + std::to_string(v); return true;
            case kAsText: { std::lock_guard<std::mutex> l(asMutex_); out = asStatus_; return true; }
            case kAsTitle:   // the MATRIX row, as the MPC (user 2026-12-17): "MOD 2 TARGET"
            {
                const int j = asMxShown_.load();
                out = j >= 0 ? "MOD " + std::to_string(j + 1) + " TARGET" : std::string("MOD TARGET");
                return true;
            }
            case kAsHint:   // user 2026-11-28: the MPC's numbering (page x 4 + knob; LOCK 15 seen by the user)
                // Layer: user 2026-12-16
                if (choiceAt(kAsOpen) == 0) out = "Q-Link 5: TRACK, Q-Link 9: PARAM, Q-Link 10: PAGE, Q-Link 7: Layer";   // page: user 2026-12-12
                else out = choiceAt(kAsSlot) < 4 ? "Q-Link 14: scroll, Q-Link 13: page, Q-Link 3: Target, Q-Link 6: Layer"
                                                 : "Q-Link 15: scroll, Q-Link 14: page, Q-Link 11: Target, Q-Link 12: Layer";
                return true;
            case kLaneName:
            {
                const int ls = choiceAt(kLaneSel);
                std::lock_guard<std::mutex> l(asMutex_);
                out = ls > 0 ? targetName(slotMirror_[ls - 1]) : std::string();
                return true;
            }
            case kTrQS: case kPrQS: case kPrPage:   // user 2026-11-28: the first shown row / the entries
            {
                const bool pr = index != kTrQS;
                const int n = (pr ? prCount_ : trCount_).load();
                out = std::to_string(std::min(n, (pr ? prScroll_ : trScroll_).load() + 1)) + " / " + std::to_string(n);
                return true;
            }
            default: break;
        }
        if (index >= kLockName0 && index < kLockName0 + 8) { std::lock_guard<std::mutex> l(asMutex_); out = targetName(slotMirror_[4 + index - kLockName0]); return true; }
        for (int r = 0; r < kTrRows; ++r) if (index == trRowIdx(r)) { std::lock_guard<std::mutex> l(asMutex_); out = trackRowText(r); return true; }
        for (int r = 0; r < kPrRows; ++r) if (index == prRowIdx(r)) { std::lock_guard<std::mutex> l(asMutex_); out = paramRowText(r); return true; }
        if (tSel_.load() == 0 && isHitControl(index)) { out = "-"; return true; }   // 12d: nothing selected
        switch (index)
        {
            case kPbStatus: out = pb_ ? "paramBridge loaded" : "paramBridge not loaded"; return true;
            case kHitSel:
                if (tSel_.load() == 0) out = "-";
                else { std::snprintf(b, sizeof b, "%d/%d", tSel_.load(), tCount_.load()); out = b; }
                return true;
            case kLnStep:   // VEL lane: the selected hit (as Hit); CC lane: the cursor step
                if (tLnMode_.load() > 0) { std::snprintf(b, sizeof b, "%d", tLnStep_.load()); out = b; }
                else if (tSel_.load() == 0) out = "-";
                else { std::snprintf(b, sizeof b, "%d/%d", tSel_.load(), tCount_.load()); out = b; }
                return true;
            case kLnValue:  // VEL lane: VEL of the selected hit (%); CC lane: the value at the cursor
                if (tLnMode_.load() == 0 && tSel_.load() == 0) out = "-";
                else { std::snprintf(b, sizeof b, "%d", tLnVal_.load()); out = b; }
                return true;
            case kViewText: std::snprintf(b, sizeof b, "%d/%d", tView0_.load() / std::max(1, tZoom_.load()) + 1, tPages_.load()); out = b; return true;
            case kSelText:   // selection phase: "SEL n" while hits are selected
                if (tSelN_.load() > 0) { std::snprintf(b, sizeof b, "SEL %d", tSelN_.load()); out = b; }
                else out = "";
                return true;
            case kMoreText:   // 2026-11-22 (user): "+N kept" (hits outside Steps of the selected row) wins over "more"
                if (tKept_.load() > 0) { std::snprintf(b, sizeof b, "+%d kept", tKept_.load()); out = b; }
                else out = tMore_.load() ? "more" : "";
                return true;
            case kNudge: std::snprintf(b, sizeof b, v == 0 ? "0" : "%+d", v); out = b; return true;
            case kRSteps:   // 2026-11-25 (user): "16 (7)" while Max Steps caps the row
                if (v > tCap_.load()) std::snprintf(b, sizeof b, "%d (%d)", v, tCap_.load()); else std::snprintf(b, sizeof b, "%d", v);
                out = b;
                return true;
            // 1.3
            case kLock0: case kLock0 + 1: case kLock0 + 2: case kLock0 + 3:
            case kLock4: case kLock4 + 1: case kLock4 + 2: case kLock4 + 3:
                if (v < 0) out = "off"; else { std::snprintf(b, sizeof b, "%d", v); out = b; }
                return true;
            case kRFine: case kLnFine:   // the sum of Ratio and Fine
            {
                const int ri = choiceAt(index == kRFine ? kRRatio : kLnRatio);
                std::snprintf(b, sizeof b, "%.2f", ratioOf(ri, v));
                out = b;
                return true;
            }
            case kMove: case kLen:
            {
                const float q = 1.0f / kSnapDiv[std::max(0, std::min(5, choiceAt(kSnap)))];
                std::snprintf(b, sizeof b, "%g", std::round(v * q * 1000) / 1000); out = b; return true;
            }
            case kGroup: if (v == 0) out = "off"; else { std::snprintf(b, sizeof b, "%d st", v); out = b; } return true;
            case kReset: if (v == 0) out = "off"; else { std::snprintf(b, sizeof b, v == 1 ? "%d bar" : "%d bars", v); out = b; } return true;
            default: break;
        }
        if (index >= kChanceText0 && index < kChanceText0 + kLanes)
        {
            const int l = index - kChanceText0, op = tChOp_[l].load();
            if (tSel_.load() == 0) out = "";
            else if (op == 0) { std::snprintf(b, sizeof b, "%d -", l + 1); out = b; }
            else
            {
                std::snprintf(b, sizeof b, "%d %s %d%%", l + 1, opInfo(op).name, tChProb_[l].load());
                out = b;
                if (opInfo(op).unit != U_NONE) out += " " + amountText(op, tChAmt_[l].load());   // the Amount knob's text
            }
            return true;
        }
        if (index >= kLabText0 && index < kLabText0 + kRows)
        {
            const int r = index - kLabText0;
            std::snprintf(b, sizeof b, "%d %d", r + 1, tRowNote_[r].load());
            out = b;
            return true;
        }
        if (index >= kNoteText0 && index < kNoteText0 + kRows)
        {
            out = std::to_string(tRowNote_[index - kNoteText0].load());
            return true;
        }
        if (index >= kLane0 && index < kPool0 && (index - kLane0) % 4 == 3)
        {
            out = amountText(laneOp_[(index - kLane0) / 4].load(std::memory_order_relaxed), v);
            return true;
        }
        return false;
    }

    // Project state (format PSQ5; 1.1 PSQ2: + row on/off; 1.3 PSQ3: + rate mode, lock CCs, CC lanes, hit locks;
    // 2026-11-25 PSQ4: + Max Steps, Restart, Restart Rate; direct-params PSQ5: parameter targets instead of CC
    // numbers, 8 locks 0..1000, 4 parameter lanes 0..1000; PSQ1-PSQ4 still load: lane and lock values are
    // scaled to 0..1000, CC numbers are dropped, targets start unassigned).
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        auto put32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) out.push_back((uint8_t)(x >> (8 * i))); };
        auto put16 = [&](uint16_t x) { out.push_back((uint8_t)x); out.push_back((uint8_t)(x >> 8)); };
        auto putF = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); put32(u); };
        auto putT = [&](const Target& t) { const uint8_t* b = reinterpret_cast<const uint8_t*>(&t); out.insert(out.end(), b, b + sizeof(Target)); };
        out.insert(out.end(), {'P', 'S', 'Q', '5'});
        put32((uint32_t)edSeq_); put32((uint32_t)selRow_); put32((uint32_t)sel_); put32((uint32_t)viewStart_);
        std::lock_guard<std::mutex> l(savedMutex_);
        for (int r = 0; r < kRows; ++r) out.push_back(saved_->pool[r] ? 1 : 0);
        for (int s = 0; s < kSeqs; ++s)
            for (int r = 0; r < kRows; ++r)
            {
                const Row& q = saved_->seqs[s].rows[r];
                put32((uint32_t)q.steps); put32((uint32_t)q.rStart); put32((uint32_t)q.rEnd); putF(q.swing);
                put32((uint32_t)q.rate); put32((uint32_t)q.dir); put32((uint32_t)q.note); putF(q.vel);
                put32((uint32_t)q.revCC); put32((uint32_t)q.ccNum); put32((uint32_t)q.ccRest);
                put32(q.on ? 1u : 0u);
                put32((uint32_t)q.mode); put32((uint32_t)q.ratio); put32((uint32_t)q.fine);
                for (const Target& t : q.lockTgt) putT(t);
                putT(q.revTgt); putT(q.ccTgt); put16(q.ccRestV);
                for (const ParamLane& L : q.lane)
                {
                    putT(L.tgt);
                    out.insert(out.end(), {L.steps, L.rate, L.mode, L.ratio, L.dir, (uint8_t)L.fine});
                    put16(L.rest);
                    for (uint16_t v : L.val) put16(v);
                }
                // 2026-11-22: all hits at full length, also the kept ones (the load splits them again)
                const int n = q.logical(saveList_);
                put32((uint32_t)n);
                const uint8_t* p = reinterpret_cast<const uint8_t*>(saveList_);
                out.insert(out.end(), p, p + sizeof(Hit) * (size_t)n);
            }
        for (int s = 0; s < kSeqs; ++s)
        {
            const Sequence& q = saved_->seqs[s];
            out.insert(out.end(), {(uint8_t)q.maxSteps, (uint8_t)(q.restart ? 1 : 0), (uint8_t)q.restartRate});
        }
        // MATRIX (user 2026-12-17): "MXP1" + per sequence its 32 rows (settings, targets)
        out.insert(out.end(), {'M', 'X', 'P', '1'});
        for (int s = 0; s < kSeqs; ++s)
        {
            const MxRows& m = saved_->seqs[s].mx;
            for (const mmx::RowCfg& c : m.c)
            {
                out.insert(out.end(), {c.src, c.via, c.shp, (uint8_t)(c.bip ? 1 : 0)});
                for (float f : {c.amt, c.mn, c.mx, c.vamt, c.samt}) { uint32_t u; std::memcpy(&u, &f, 4); put32(u); }
            }
            const uint8_t* b = reinterpret_cast<const uint8_t*>(m.t);
            out.insert(out.end(), b, b + sizeof m.t);
        }
        out.insert(out.end(), {'T', 'K', 'Y', '1'});   // review PB-15: the targets' track names
        keys_.save(out);
        fx_.save(out);   // the insert effects (user 2026-12-26)
    }

    static Target cleanTarget(Target t)
    {
        if (t.mode > 2) t.mode = 0;
        if (t.mode == 0) return Target();
        t.inst = (int16_t)(fxt::isCode(t.inst) ? (int)t.inst : std::max(0, std::min(257, (int)t.inst)));
        if (t.track < 0) t.track = 0;
        return t;
    }

    void loadExtraState(const uint8_t* data, size_t size) override
    {
        // review PS-11: staging_ belongs to this thread while the state is 1; a load waits while the audio thread swaps
        // (3), and a damaged chunk (an early return) leaves no load to take
        for (int e = stState_.load(); ; e = stState_.load())
        {
            if (e == 3) { std::this_thread::yield(); continue; }
            if (stState_.compare_exchange_weak(e, 1)) break;
        }
        struct Guard { std::atomic<int>& st; bool done = false; ~Guard() { if (!done) st.store(0); } } guard{stState_};
        size_t pos = 0;
        auto get32 = [&](uint32_t& x) { if (pos + 4 > size) return false; x = 0; for (int i = 0; i < 4; ++i) x |= (uint32_t)data[pos + i] << (8 * i); pos += 4; return true; };
        auto get16 = [&](uint16_t& x) { if (pos + 2 > size) return false; x = (uint16_t)(data[pos] | (data[pos + 1] << 8)); pos += 2; return true; };
        auto getF = [&](float& f) { uint32_t u; if (!get32(u)) return false; std::memcpy(&f, &u, 4); return true; };
        auto getT = [&](Target& t) { if (pos + sizeof(Target) > size) return false; std::memcpy(&t, data + pos, sizeof(Target)); pos += sizeof(Target); t = cleanTarget(t); return true; };
        if (size < 4 || std::memcmp(data, "PSQ", 3) != 0 || data[3] < '1' || data[3] > '5') return;
        const int fmt = data[3] - '0';
        const bool v2 = fmt >= 2, v3 = fmt >= 3, v5 = fmt >= 5;
        pos = 4;
        int view[4] = {0, 0, 0, 0};
        for (int& x : view) { uint32_t u; if (!get32(u)) return; x = (int)u; }
        if (pos + kRows > size) return;
        Model& m = *staging_;
        for (int r = 0; r < kRows; ++r) m.pool[r] = data[pos++] != 0;
        for (int s = 0; s < kSeqs; ++s)
            for (int r = 0; r < kRows; ++r)
            {
                Row& q = m.seqs[s].rows[r];
                uint32_t st, rs, re, rate, dir, note, rc, cn, cr, cnt;
                float sw, vel;
                if (!get32(st) || !get32(rs) || !get32(re) || !getF(sw) || !get32(rate) || !get32(dir) || !get32(note)
                    || !getF(vel) || !get32(rc) || !get32(cn) || !get32(cr)) return;
                uint32_t on = 1;
                if (v2 && !get32(on)) return;
                Row fresh;   // settings of older projects: defaults
                q.mode = fresh.mode; q.ratio = fresh.ratio; q.fine = fresh.fine;
                for (Target& t : q.lockTgt) t = Target();
                q.revTgt = Target(); q.ccTgt = Target();
                for (int l = 0; l < kParamLanes; ++l) q.lane[l] = ParamLane();
                q.ccRestV = valOf127((int)cr);
                if (v3)
                {
                    uint32_t md, ra, fi;
                    if (!get32(md) || !get32(ra) || !get32((fi))) return;
                    q.mode = std::max(0, std::min(1, (int)md)); q.ratio = std::max(0, std::min(kNumRatios - 1, (int)ra));
                    q.fine = std::max(-10, std::min(10, (int)(int32_t)fi));
                }
                if (v5)
                {
                    for (Target& t : q.lockTgt) if (!getT(t)) return;
                    if (!getT(q.revTgt) || !getT(q.ccTgt) || !get16(q.ccRestV)) return;
                    q.ccRestV = std::min<uint16_t>(kValMax, q.ccRestV);
                    for (ParamLane& L : q.lane)
                    {
                        if (!getT(L.tgt) || pos + 6 > size) return;
                        const uint8_t* b = data + pos;
                        L.steps = (uint8_t)std::max(1, std::min(kMaxSteps, (int)b[0]));
                        L.rate = (uint8_t)std::min(kNumRates - 1, (int)b[1]); L.mode = (uint8_t)std::min(1, (int)b[2]);
                        L.ratio = (uint8_t)std::min(kNumRatios - 1, (int)b[3]); L.dir = (uint8_t)std::min(2, (int)b[4]);
                        L.fine = (int8_t)std::max(-10, std::min(10, (int)(int8_t)b[5]));
                        pos += 6;
                        if (!get16(L.rest)) return;
                        L.rest = std::min<uint16_t>(kValMax, L.rest);
                        for (uint16_t& v : L.val) { if (!get16(v)) return; v = std::min<uint16_t>(kValMax, v); }
                    }
                }
                else if (v3)
                {
                    // PSQ3/PSQ4: 4 lock CCs (dropped), 2 CC lanes (values scaled to 0..1000, CC numbers dropped)
                    if (pos + 4 + kCcLanes * (8 + kMaxSteps) > size) return;
                    pos += 4;
                    for (int l = 0; l < kCcLanes; ++l)
                    {
                        const uint8_t* b = data + pos;
                        ParamLane& L = q.lane[l];
                        L.steps = (uint8_t)std::max(1, std::min(kMaxSteps, (int)b[1]));
                        L.rate = (uint8_t)std::min(kNumRates - 1, (int)b[2]); L.mode = (uint8_t)std::min(1, (int)b[3]);
                        L.ratio = (uint8_t)std::min(kNumRatios - 1, (int)b[4]); L.dir = (uint8_t)std::min(2, (int)b[5]);
                        L.rest = valOf127(b[6]); L.fine = (int8_t)std::max(-10, std::min(10, (int)(int8_t)b[7]));
                        for (int k = 0; k < kMaxSteps; ++k) L.val[k] = valOf127(b[8 + k]);
                        pos += 8 + kMaxSteps;
                    }
                }
                if (!get32(cnt)) return;
                q.on = on != 0;
                const size_t hsz = v5 ? sizeof(Hit) : (v3 ? sizeof(HitV3) : sizeof(HitV2));
                if (cnt > (uint32_t)kMaxHits || pos + hsz * cnt > size) return;
                q.steps = std::max(1, std::min(kMaxSteps, (int)st));
                // review PS-18: the play range inside the row (a damaged chunk)
                q.rStart = std::max(0, std::min(q.steps - 1, (int)(int32_t)rs)); q.rEnd = std::max(q.rStart, std::min(q.steps - 1, (int)(int32_t)re));
                q.swing = std::max(50.0f, std::min(75.0f, sw));
                q.rate = std::max(0, std::min(kNumRates - 1, (int)rate)); q.dir = std::max(0, std::min(2, (int)dir));
                q.note = std::max(0, std::min(127, (int)note)); q.vel = std::max(0.0f, std::min(100.0f, vel));
                q.revCC = std::max(0, std::min(127, (int)rc)); q.ccNum = std::max(0, std::min(127, (int)cn));
                q.ccRest = std::max(0, std::min(127, (int)cr));
                q.count = (int)cnt; q.kept = 0;
                if (v5) std::memcpy(q.hits, data + pos, sizeof(Hit) * cnt);
                else
                    for (uint32_t i = 0; i < cnt; ++i)
                    {
                        Hit& h = q.hits[i];
                        h = Hit();
                        if (v3)   // PSQ3/PSQ4: 4 locks 0..127
                        {
                            HitV3 o;
                            std::memcpy(&o, data + pos + i * sizeof(HitV3), sizeof(HitV3));
                            h.st = o.st; h.len = o.len; h.v = o.v; h.d = o.d; h.r = o.r; h.fd = o.fd; h.nd = o.nd;
                            std::memcpy(h.ch, o.ch, sizeof h.ch);
                            for (int k = 0; k < 4; ++k) h.lock[k] = o.lock[k] < 0 ? (int16_t)-1 : (int16_t)valOf127(o.lock[k]);
                        }
                        else      // PSQ1/PSQ2: no locks
                        {
                            HitV2 o;
                            std::memcpy(&o, data + pos + i * sizeof(HitV2), sizeof(HitV2));
                            h.st = o.st; h.len = o.len; h.v = o.v; h.d = o.d; h.r = o.r; h.fd = o.fd; h.nd = o.nd;
                            std::memcpy(h.ch, o.ch, sizeof h.ch);
                        }
                    }
                for (uint32_t i = 0; i < cnt; ++i)
                    for (int16_t& lk : q.hits[i].lock) lk = lk < 0 ? (int16_t)-1 : (int16_t)std::min<int>(kValMax, lk);
                pos += hsz * cnt;
                // 2026-11-22: the saved list has all hits at full length: split it (hits outside Steps are kept)
                std::memcpy(loadList_, q.hits, sizeof(Hit) * cnt);
                q.fromList(loadList_, (int)cnt);
            }
        // 2026-11-25 (user): projects saved before Max Steps play as before (64, Restart off)
        for (int s = 0; s < kSeqs; ++s)
        {
            Sequence& q = m.seqs[s];
            q.maxSteps = kMaxSteps; q.restart = false; q.restartRate = kDefRate;
            if (fmt >= 4 && pos + 3 <= size)
            {
                q.maxSteps = std::max(1, std::min(kMaxSteps, (int)data[pos]));
                q.restart = data[pos + 1] != 0;
                q.restartRate = std::min(kNumRates - 1, (int)data[pos + 2]);
                pos += 3;
            }
        }
        for (int s = 0; s < kSeqs; ++s) m.seqs[s].mx = MxRows();   // MATRIX: defaults unless the MXP1 trailer has rows
        if (pos + 4 <= size && std::memcmp(data + pos, "MXP1", 4) == 0)
        {
            pos += 4;
            for (int s = 0; s < kSeqs; ++s)
            {
                MxRows rows;
                bool ok = true;
                for (mmx::RowCfg& c : rows.c)
                {
                    if (pos + 24 > size) { ok = false; break; }
                    c.src = std::min<uint8_t>(data[pos], kMxSources - 1); c.via = std::min<uint8_t>(data[pos + 1], kMxSources - 1);
                    c.shp = std::min<uint8_t>(data[pos + 2], mmx::kShapers - 1); c.bip = data[pos + 3] != 0;
                    pos += 4;
                    float f[5];
                    for (float& x : f) getF(x);
                    auto c01 = [](float x) { return std::isfinite(x) ? std::max(0.0f, std::min(1.0f, x)) : 0.0f; };
                    c.amt = std::isfinite(f[0]) ? std::max(-1.0f, std::min(1.0f, f[0])) : 1.0f;
                    c.mn = c01(f[1]); c.mx = c01(f[2]); c.vamt = c01(f[3]); c.samt = c01(f[4]);
                }
                if (!ok || pos + sizeof rows.t > size) break;
                for (Target& t : rows.t) getT(t);
                m.seqs[s].mx = rows;
            }
        }
        {   // review PB-15: the track key table ("TKY1"; missing: keys are track numbers)
            size_t kp = pos + 4;
            if (!(pos + 4 <= size && std::memcmp(data + pos, "TKY1", 4) == 0 && keys_.load(data, size, kp))) keys_.clear();
            if (!fx_.load(data, size, kp)) fx_.clear();
        }
        for (int k = 0; k < 4; ++k) stagingView_[k] = view[k];
        // 2026-11-25 (performance): the copy for project saving is made here (UI thread), not by a full-model
        // copy on the audio thread after the load
        // the state goes to ready under the lock: the audio thread copies into saved_ only while no load waits
        { std::lock_guard<std::mutex> l(savedMutex_); *saved_ = *staging_; stState_.store(2); guard.done = true; }
        wake_.post();
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "percSeq";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC('B', 'x', 'P', 'q');
        info.version = 2500;   // plugin.json (review PS-15 / GS-13; user 2026-12-19)
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        info.tailSamples = 1;
        return info;
    }

    // ===== audio thread: model and edits ==========================================================
    Sequence& ed() { return model_->seqs[edSeq_]; }
    Row& row() { return ed().rows[selRow_]; }
    Row& rowOf(int r) { return ed().rows[r]; }
    // 12d (user 2026-12-06, "selected means affected"): (refRow_, sel_) is the first selected hit (leftmost as drawn,
    // then the lowest row), sel_ -1 = none. The hit controls show it and change every selected hit. Sel Row (selRow_)
    // follows it when it changes; Sel Row set by hand only changes which row settings are shown.
    Row& hrow() { return ed().rows[refRow_]; }
    Hit* selHit() { Row& s = hrow(); return (sel_ >= 0 && sel_ < s.count) ? &s.hits[sel_] : nullptr; }
    bool firstSel(int& fr, int& fi)
    {
        fr = -1; fi = -1;
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = rowOf(r);
            for (int i = 0; i < w.count; ++i)
                if (isSel(w.hits[i])) { if (fr < 0 || w.hits[i].st < rowOf(fr).hits[fi].st - kEps) { fr = r; fi = i; } break; }   // sorted rows
        }
        return fr >= 0;
    }
    // the reference again from the selection (no knob echo). Sel Row follows it when the selected hits changed, or
    // when Sel Row showed the reference's row before; Sel Row set by hand to another row stays (user)
    void refresh()
    {
        const bool with = sel_ >= 0 && selRow_ == refRow_;
        const bool changed = selChanged_;
        selChanged_ = false;
        int fr, fi;
        if (!firstSel(fr, fi)) { sel_ = -1; return; }
        refRow_ = fr; sel_ = fi;
        if ((changed || with) && refRow_ != selRow_) { selRow_ = refRow_; echoRow(); }
    }
    bool refStale() { int fr, fi; return firstSel(fr, fi) ? (fr != refRow_ || fi != sel_) : sel_ >= 0; }
    void syncRef() { refresh(); viewDirty_ = true; echoHit(); }
    void selectAlone(int r, int i)
    {
        clearSel();
        Row& w = rowOf(r);
        if (i >= 0 && i < w.count) setSel(w.hits[i], true);
        syncRef();
    }
    Tables& tab(int set, int r) { return tables_[set * kRows + r]; }
    const Row& playRow(int r) const { return model_->seqs[engSeq_].rows[r]; }
    // A choice parameter as the MPC shows it (rounded down, see scalaSeq 2.3.1).
    int choiceAt(int i) const
    {
        const int n = (int)param(i).choices.size();
        if (n < 2) return 0;
        return std::max(0, std::min(n - 1, (int)std::floor(getNormalised(i) * (float)(n - 1) + 1e-4f)));
    }
    float plainOf(int i, float norm) const
    {
        const int n = (int)param(i).choices.size();
        if (n >= 2) return (float)std::max(0, std::min(n - 1, (int)std::floor(norm * (float)(n - 1) + 1e-4f)));
        return param(i).toPlain(norm);
    }
    float snapQ() const { return 1.0f / kSnapDiv[std::max(0, std::min(5, choiceAt(kSnap)))]; }
    float snapTo(float x) const { const float q = snapQ(); return std::round(x / q) * q; }
    int zoomClass() const { return std::max(0, std::min(kZoomN - 1, choiceAt(kZoom))); }
    float zoom() const { return (float)(8 << zoomClass()); }
    double stepQ(int r) const { const Row& w = playRow(r); return stepQOf(w.rate, w.mode, w.ratio, w.fine); }
    int maxSteps() const
    {
        int m = 1;
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = model_->seqs[edSeq_].rows[r];
            m = std::max(m, w.steps);
            for (const ParamLane& L : w.lane) m = std::max(m, (int)L.steps);   // 1.3: the LANE page pages too
        }
        return m;
    }

    void rebuildAll()
    {
        for (int r = 0; r < kRows; ++r)
        {
            buildTables(model_->seqs[engSeq_].rows[r], tab(tIdx_, r), model_->seqs[engSeq_].maxSteps);
            if (pendSwitch_) buildTables(model_->seqs[edSeq_].rows[r], tab(1 - tIdx_, r), model_->seqs[edSeq_].maxSteps);
        }
        dirtyRows_ = 0;
    }
    void rebuildDirty()
    {
        for (int r = 0; r < kRows; ++r)
            if (dirtyRows_ & (1u << r))
                buildTables(ed().rows[r], tab(edSeq_ == engSeq_ ? tIdx_ : 1 - tIdx_, r), ed().maxSteps);
        dirtyRows_ = 0;
    }
    void markRow(int r) { dirtyRows_ |= 1u << r; }

    // the edited sequence (the Sequence knob); while playing the playing one follows at the next bar
    void setEdSeq(int q)
    {
        if (q == edSeq_) return;
        clearSelIn(ed());   // selection phase: the selection and the UNDO history belong to the edited sequence
        dropUndo();
        if (savedDirty_) savedSeqs_ |= 1u << edSeq_;   // review PS-9 / SS-9: the old bit's last edit still goes to the saved copy
        edSeq_ = q;
        sel_ = -1;
        if (edSeq_ != engSeq_)
        {
            pendSwitch_ = true;
            for (int r = 0; r < kRows; ++r) buildTables(ed().rows[r], tab(1 - tIdx_, r), ed().maxSteps);
        }
        else pendSwitch_ = false;
        echoRow();
        echoHit();
        keepVisible();
    }
    static bool isSeqNote(int n) { return n >= kSeqNote0 && n < kSeqNote0 + kSeqs; }
    void selectSequence(int q) { setEdSeq(q); echo(kSequence, (float)(edSeq_ + 1)); }
    void switchNow()
    {
        if (!pendSwitch_) return;
        tIdx_ = 1 - tIdx_;
        engSeq_ = edSeq_;
        pendSwitch_ = false;
        mxUsedOf(model_->seqs[engSeq_]);   // review PS-2: the new bit's MATRIX mask (the switch can be inside a block)
    }

    // ---- playback ---------------------------------------------------------------------------------
    // the unswung position (in steps) where step lo begins (the engine swings pairs of steps)
    static double startPos(const Tables& T)
    {
        const int n = std::max(1, std::min(kMaxSteps, T.steps));
        const int lo = std::max(0, std::min(n - 1, T.rs));
        const double msw = std::max(50.0f, std::min(75.0f, T.swing)) / 100.0;
        return ((lo & 1) && lo < n) ? (lo - 1) + 2 * msw : (double)lo;
    }
    // per-row loop length and look-ahead, refreshed once per block and after a switch
    void cacheRows()
    {
        bool sndNext = false;
        for (int r = 0; r < kRows; ++r)
        {
            const double sq = stepQ(r);
            invLoop_[r] = 1.0 / (sq * std::max(1, tab(tIdx_, r).steps));
            ahead_[r] = kAheadSteps * sq;
            empty_[r] = playRow(r).count == 0;
            // 2026-11-25 (performance): the row's CC lanes, once per block (tickLanes ran for every lane and
            // sample, also with the lane off)
            const Row& w = playRow(r);
            for (int i = 0; i < w.count; ++i)
                for (int l = 0; l < kLanes; ++l)
                    if (tab(tIdx_, r).cells[i][l].op == O_SNDNEXT) sndNext = true;
            laneOn_[r] = false;
            for (int l = 0; l < kParamLanes; ++l)
            {
                const ParamLane& L = w.lane[l];
                if (!mxUses(r, l)) { lnIdx_[r][l] = -1; laneSq_[r][l] = 0; continue; }   // MATRIX: no row uses this lane
                laneOn_[r] = true;
                laneSq_[r][l] = stepQOf(L.rate, L.mode, L.ratio, L.fine);
            }
        }
        anySndNext_ = sndNext;   // 2026-11-25: SND NEXT reads every row's position (no idle skip)
    }
    // 2026-11-25 (user): the Restart cycle of the playing sequence in quarter notes (0 = Restart off)
    double cycleQ() const
    {
        const Sequence& q = model_->seqs[engSeq_];
        return q.restart ? std::max(1, q.maxSteps) * rateQ(q.restartRate) : 0.0;
    }
    double phaseOf(int r, double e) const
    {
        double ph = (e - anchor_[r]) * invLoop_[r];
        ph -= std::floor(ph);
        if (ph >= 1) ph = 0;
        return ph;
    }

    // Every row starts again at song position p. atStart: each row starts at its Range Start at p
    // (sequence notes, the Sequence knob, Reset). Otherwise (a jump) the rows follow the song grid
    // (with Reset: the last Reset boundary).
    void restartAll(double p, bool atStart)
    {
        flushOutput();
        nowP_ = p;
        cacheRows();
        const int resetBars = getInt(kReset);
        const double resetQ = resetBars > 0 ? resetBars * barQ_ : 0, cycQ = cycleQ();
        // after a jump: the last Reset or Restart boundary before p (-1: none, the rows follow the song grid)
        double grid = -1;
        if (resetQ > 0) grid = std::floor(p / resetQ + 1e-9) * resetQ;
        if (cycQ > 0) grid = std::max(grid, std::floor(p / cycQ + 1e-9) * cycQ);
        for (int r = 0; r < kRows; ++r)
        {
            const Tables& T = tab(tIdx_, r);
            const double sq = stepQ(r);
            if (atStart) anchor_[r] = p - (startPos(T) + 1e-6) * sq;
            else if (grid >= 0) anchor_[r] = grid - (startPos(T) + 1e-6) * sq;
            else anchor_[r] = 0;
            engines_[r].restart();
            stepFifo_[r] = StepFifo();
            lastStep_[r] = -1;
            dispStep_[r] = -1;
            rowPend_[r] = false;
            // 1.3: CC lanes start at their step 1 at p (or follow the song / Reset grid after a jump)
            lnAnchor_[r] = atStart ? p : (grid >= 0 ? grid : 0.0);
            for (int l = 0; l < kParamLanes; ++l) { lnN_[r][l] = kNoStep; lnIdx_[r][l] = -1; laneSent_[r][l] = -1; }
            for (bool& h : mxHas_[r]) h = false;   // MATRIX: the row's sources start again
            rowLive_[r] = playRow(r).on;
            if (!rowLive_[r]) continue;
            // catch up over the look-ahead
            const double L = ahead_[r];
            for (int k = 0; k <= kCatchUp; ++k) tickRow(r, p + L * k / kCatchUp, true);
        }
    }
    // 1.1: one row starts at its Range Start at song position p (switched on while playing)
    void restartRow(int r, double p)
    {
        const Tables& T = tab(tIdx_, r);
        anchor_[r] = p - (startPos(T) + 1e-6) * stepQ(r);
        lnAnchor_[r] = p;
        for (int l = 0; l < kParamLanes; ++l) { lnN_[r][l] = kNoStep; lnIdx_[r][l] = -1; laneSent_[r][l] = -1; }
        for (bool& h : mxHas_[r]) h = false;
        engines_[r].restart();
        stepFifo_[r] = StepFifo();
        lastStep_[r] = -1;
        rowPend_[r] = false;
        rowLive_[r] = true;
        const double L = ahead_[r];
        for (int k = 0; k <= kCatchUp; ++k) tickRow(r, p + L * k / kCatchUp, true);
    }
    // 1.1: a row switched off: its note ends now and its queued notes are dropped
    void stopRow(int r)
    {
        rowLive_[r] = false;
        rowPend_[r] = false;
        int w = 0;
        for (int i = 0; i < evN_; ++i) if (!(evq_[i].row == r && evq_[i].type == 0)) evq_[w++] = evq_[i];
        evN_ = w;
        // the sounding note (its off is not queued yet) ends now; queued offs stay (an off for a
        // dropped note-on only lowers a count that is above 0)
        if (rowNote_[r] >= 0) { Ev off; off.t = nowP_; off.type = 1; off.a = (uint8_t)rowNote_[r]; emit(off); rowNote_[r] = -1; }
        stepFifo_[r] = StepFifo();
        dispStep_[r] = -1;
        for (int l = 0; l < kParamLanes; ++l) lnIdx_[r][l] = -1;
    }

    // 1.3: the CC lanes of row r at song position p: a new step sends its value when it differs from
    // the last value sent on that CC (queued just before p, so a lock at the same time comes after it)
    void tickLanes(int r, double p)
    {
        const Row& w = playRow(r);
        for (int l = 0; l < kParamLanes; ++l)
        {
            const ParamLane& L = w.lane[l];
            if (!mxUses(r, l)) { lnIdx_[r][l] = -1; continue; }   // MATRIX: no row uses this lane
            const double sq = laneSq_[r][l];   // cacheRows
            // review PS-7: inside the range where the step number cannot change, no division (it was one per lane and
            // sample). The range is narrower than the step by a margin far above the rounding error, so near a
            // boundary the floor below still decides, as before
            if (lnN_[r][l] != kNoStep && sq == lnSqC_[r][l] && p >= lnLo_[r][l] && p < lnHi_[r][l]) continue;
            const long n = (long)std::floor((p - lnAnchor_[r]) / sq + 1e-9);
            lnSqC_[r][l] = sq;
            lnLo_[r][l] = lnAnchor_[r] + ((double)n - 1e-9 + 1e-6) * sq;
            lnHi_[r][l] = lnAnchor_[r] + ((double)n + 1.0 - 1e-9 - 1e-6) * sq;
            if (n == lnN_[r][l]) continue;
            lnN_[r][l] = n;
            const int steps = std::max(1, std::min((int)L.steps, model_->seqs[engSeq_].maxSteps));   // 2026-11-25: Max Steps
            const int m = (int)(((n % steps) + steps) % steps);
            int idx = m;
            if (L.dir == 1) idx = steps - 1 - m;
            else if (L.dir == 2) { rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5; idx = (int)(rng_ % (uint32_t)steps); }
            lnIdx_[r][l] = idx;
            const int v = L.val[idx];
            if (laneSent_[r][l] != v) { emitSrc(r, l, v, p - 1e-7, false); laneSent_[r][l] = v; }
        }
    }

    void tickRow(int r, double e, bool running)
    {
        RowOut o = engines_[r].tick(phaseOf(r, e), running, tab(tIdx_, r), sctx_);
        if (o.step != lastStep_[r])
        {
            lastStep_[r] = o.step;
            StepFifo& f = stepFifo_[r];
            if (f.n < kFifo) { const int w = (f.head + f.n) % kFifo; f.t[w] = e; f.step[w] = o.step; ++f.n; }
#ifdef PERCSEQ_TEST
            testSteps_.push_back({e, r, o.step});
#endif
        }
        if (o.off && rowNote_[r] >= 0) { queue(e, 1, (uint8_t)rowNote_[r], 0, r); rowNote_[r] = -1; }
        if (o.start)
        {
            const Fire& f = o.fire;
            const int dest = std::max(0, std::min(kRows - 1, f.sound));
            const Row& home = playRow(r);
            const Row& dr = playRow(dest);
            curSound_[r] = dest;
            curVel_[r] = home.vel / 100.0f;
            sctx_.lastPlayed = dest;
            sctx_.lastHome = r;
            if (curVel_[r] <= 0 || !dr.on) { curVel_[r] = 0; return; }   // Velocity 0 % or a hit on an off row: nothing
            // FLAM: a grace hit before the hit (half its velocity, the same sound); dropped if its
            // time has passed (the first hit after a restart)
            double tMsg = e;
            if (f.flam > 0)
            {
                const double tg = e - f.flam / 96.0 * stepQ(r);
                if (tg >= nowP_ - 1e-9) tMsg = tg;
            }
            // SMP REV and CC of the sound's row, before the hit (only when the state changes)
            // direct-params: parameter changes go out kLeadMs before the hit (paramBridge latency: max about 3 ms)
            const double tP = std::max(nowP_, tMsg - leadQ());
            if (f.rev && revState_[dest] != 127) { if (mxUses(dest, 12)) emitSrc(dest, 12, kValMax, tP, false); revState_[dest] = 127; }
            else if (!f.rev && revState_[dest] == 127) { if (mxUses(dest, 12)) emitSrc(dest, 12, 0, tP, false); revState_[dest] = 0; }
            if (f.cc >= 0) { if (ccState_[dest] != f.cc) { if (mxUses(dest, 13)) emitSrc(dest, 13, valOf127(f.cc), tP, false); ccState_[dest] = f.cc; } }
            else if (ccState_[dest] >= 0) { if (mxUses(dest, 13)) emitSrc(dest, 13, dr.ccRestV, tP, false); ccState_[dest] = -1; }
            // 1.3: the hit's locks, on the Lock CCs of the sound's row (always sent, they win over a lane)
            if (f.hit >= 0 && f.hit < home.count)
                for (int k = 0; k < kLocks; ++k)
                {
                    const int lv = home.hits[f.hit].lock[k];
                    if (lv >= 0 && mxUses(dest, 4 + k)) emitSrc(dest, 4 + k, lv, tP, false);
                }
            if (tMsg < e)
            {
                const int gv = velByte(o.vel * 0.5f * curVel_[r]);
                queue(tMsg, 0, (uint8_t)dr.note, (uint8_t)gv, -1);
                queue(e - 1e-7, 1, (uint8_t)dr.note, 0, -1);
            }
        }
        if (o.on && curVel_[r] > 0)
        {
            const int dest = curSound_[r];
            const int note = playRow(dest).note;
            queue(e, 0, (uint8_t)note, (uint8_t)velByte(o.vel * curVel_[r]), r);
            rowNote_[r] = note;
        }
    }
    static int velByte(float v01) { const int v = (int)std::lround(v01 * 127.0f); return v < 1 ? 1 : (v > 127 ? 127 : v); }

    // queue of timed messages (sorted by time; equal times keep their order)
    void queue(double t, uint8_t type, uint8_t a, uint8_t b, int row)
    {
        if (evN_ >= kMaxEv) return;
        int i = evN_;
        while (i > 0 && evq_[i - 1].t > t) { evq_[i] = evq_[i - 1]; --i; }
        evq_[i].t = t; evq_[i].type = type; evq_[i].a = a; evq_[i].b = b; evq_[i].row = (int8_t)row;
        ++evN_;
    }
    // direct-params: parameter changes go out kLeadMs before the hit
    static constexpr double kLeadMs = 3.0;
    double leadQ() const { return kLeadMs / 1000.0 * bpm_ / 60.0; }
#include "../../common/matrix_ui.inc"
    // ---- MATRIX page hooks (user 2026-12-17; common/matrix_ui.inc): the audio thread runs the pass (it owns the
    // sequences); the texts come from formatValue through mxMirror_ (under asMutex_) ----
    void echoNorm(int i, float n) { setRT(i, n); }
    void setDispN(int i, float n) { setDisp(i, n); }
    bool changed(int i) { const float v = getNormalised(i); if (v == lastSeen_[i]) return false; lastSeen_[i] = v; return true; }
    Target mxMirror_[mmx::kRows];   // the edited sequence's row targets, for formatValue (under asMutex_)
    struct MxSeen { decltype(Target::mode) mode{}; decltype(Target::track) track{}; decltype(Target::inst) inst{}; decltype(Target::id) id{}; mmx::RowCfg c{}; };
    MxSeen mxSeen_[mmx::kRows] = {};   // review PS-7 / SS-7: the MATRIX rows as last seen
    int mxSeenSeq_ = -1;               // -1: the first block reports a change
    int mxStepRow_ = -1, mxStepDir_ = 0, mxStepTries_ = 0;
    void rowsChanged()
    {
        ++rowsGen_;
        rowsDirty_ = true;   // the lane cache follows which lanes a row uses
        assignStatus();   // review PS-1: the row targets go to the worker with the names (was a lock on the audio thread)
    }
    // a row changed elsewhere (ASSIGN, LEARN, a load, a sequence switch or paste): a cheap signature per block
    void mxPrePass()
    {
        // review PS-7 / SS-7: the MATRIX rows are compared with a kept copy (it was a byte-wise hash of about 1 kB per
        // block, 7 percent of process() in a percSeq benchmark); the same changes are found, without hash collisions
        const Sequence& q = ed();
        bool same = edSeq_ == mxSeenSeq_;
        for (int j = 0; j < mmx::kRows; ++j)
        {
            const Target& t = q.mx.t[j];
            MxSeen& m = mxSeen_[j];
            if (same && t.mode == m.mode && t.track == m.track && t.inst == m.inst && t.id == m.id
                && std::memcmp(&q.mx.c[j], &m.c, sizeof(mmx::RowCfg)) == 0) continue;
            same = false;
            m.mode = t.mode; m.track = t.track; m.inst = t.inst; m.id = t.id; std::memcpy(&m.c, &q.mx.c[j], sizeof(mmx::RowCfg));
        }
        if (!same) { mxSeenSeq_ = edSeq_; rowsChanged(); }
        if (mxStepTries_ > 0) mxStepPending();
    }
    mmx::RowCfg mxCfg(int row) { return ed().mx.c[row]; }
    void mxSetCfg(int row, const mmx::RowCfg& c) { ed().mx.c[row] = c; savedDirty_ = true; rowsDirty_ = true; }
    bool mxTargetOn(int row) { return ed().mx.t[row].on(); }
    bool mxTarget(int row, std::string& l1, std::string& l2)   // formatValue's thread
    {
        std::lock_guard<std::mutex> l(asMutex_);
        const Target t = mxMirror_[std::max(0, std::min(mmx::kRows - 1, row))];
        if (!t.on()) return false;
        if (t.mode == 2) { l1 = "Row Pad"; l2 = targetName(t); return true; }   // the pad of the row (user 2026-11-28)
        if (keys_.gone(t.track)) { l1 = tkey::goneLine(keys_, t.track); l2 = targetName(t); return true; }   // review PB-15
        const int tn = keys_.trackOf(t.track);
        if (fxt::isCode(t.inst)) { l1 = insertWhere(t.track, tn, t.inst); l2 = targetName(t); return true; }   // "1 drum: vastFX"
        l1 = std::to_string(tn) + " " + trackText_[std::max(1, std::min(64, tn)) - 1];
        if (t.inst == 257) l1 += " Prog";
        else if (t.inst >= 0 && t.inst < 128)
        {
            char b[16];
            if (trackIs(tn, "keygroup")) std::snprintf(b, sizeof b, " KG %d", t.inst + 1);
            else std::snprintf(b, sizeof b, " %c%02d", 'A' + t.inst / 16, t.inst % 16 + 1);
            l1 += b;
        }
        l2 = targetName(t);
        return true;
    }
    // SOURCE names (user 2026-12-17): "All L1" .. "All CC", "R1 L1" .. "R16 CC" (made once)
    static const char* mxSrcName(int v)
    {
        static char names[kMxSources][16];
        static bool made = false;
        if (!made)
        {
            static const char* sl[kMxSlots] = {"L1", "L2", "L3", "L4", "Lock 1", "Lock 2", "Lock 3", "Lock 4", "Lock 5", "Lock 6",
                                               "Lock 7", "Lock 8", "REV", "CC"};
            std::snprintf(names[0], 16, "None");
            for (int k = 0; k < kMxSlots; ++k) std::snprintf(names[mxSrcAll(k)], 16, "All %s", sl[k]);
            for (int r = 0; r < kRows; ++r) for (int k = 0; k < kMxSlots; ++k) std::snprintf(names[mxSrcRow(r, k)], 16, "R%d %s", r + 1, sl[k]);
            made = true;
        }
        return names[std::max(0, std::min(kMxSources - 1, v))];
    }
    // the SOURCE tree (user 2026-12-17): None | All rows | Row 1 .. Row 16, each with L1-L4, Lock 1-8, REV, CC
    int mxSrcItems(int group, MxPkItem* it, int)
    {
        static const char* rowNames[kRows] = {"Row 1", "Row 2", "Row 3", "Row 4", "Row 5", "Row 6", "Row 7", "Row 8", "Row 9", "Row 10",
                                              "Row 11", "Row 12", "Row 13", "Row 14", "Row 15", "Row 16"};
        int n = 0;
        if (group == 0)   // user 2026-12-18: None | All rows | Row n (the selected pad row) | Other rows -> Row 1-16
        {
            const int sr = std::max(0, std::min(kRows - 1, selRow_));
            it[n++] = {0, 0, "None"}; it[n++] = {-1, 1, "All rows"}; it[n++] = {-1, 2 + sr, rowNames[sr]}; it[n++] = {-1, kMxOtherRows, "Other rows"};
            return n;
        }
        if (group == kMxOtherRows)
        {
            for (int r = 0; r < kRows; ++r) it[n++] = {-1, 2 + r, rowNames[r]};
            return n;
        }
        for (int k = 0; k < kMxSlots; ++k) { const int v = group == 1 ? mxSrcAll(k) : mxSrcRow(group - 2, k); it[n++] = {v, 0, mxSrcName(v)}; }
        return n;
    }
    static int mxSrcGroupOf(int v) { return v <= 0 ? 0 : (mxIsRowSrc(v) ? 2 + mxRowOf(v) : 1); }
    static constexpr int kMxOtherRows = 2 + kRows;   // the "Other rows" group (user 2026-12-18)
    static const char* mxSrcGroupTitle(int g)
    {
        static const char* t[3 + kRows] = {"", "ALL ROWS", "ROW 1", "ROW 2", "ROW 3", "ROW 4", "ROW 5", "ROW 6", "ROW 7", "ROW 8",
                                           "ROW 9", "ROW 10", "ROW 11", "ROW 12", "ROW 13", "ROW 14", "ROW 15", "ROW 16", "OTHER ROWS"};
        return t[std::max(0, std::min(2 + kRows, g))];
    }
    void mxOpenPanel(int row)
    {
        const int sv = ed().mx.c[row].src;
        if (sv > 0) echo(kAsSlot, (float)mxSlotOf(sv));
        asMx_ = row; asMxPinned_ = true;   // the panel edits this matrix row
        echoAssign();
        echo(kAsOpen, 1);
        searchReset();
        textNotify(kAsTitle); textNotify(kAsHint);
    }
    bool mxPanelOpen() { return choiceAt(kAsOpen) == 1; }
    relk::Knob trK_, prK_, pgK_;   // the list knobs: TRACK, PARAM, Param Page
    float knobDt_ = 0.0f;          // the length of this block in seconds (set in process)
    float knobDt() const { return knobDt_; }
    int mxHelpIdx(int k) const { return kMxHelp0 + k; }
    void scrollList(bool pr, int rows)
    {
        std::atomic<int>& sc = pr ? prScroll_ : trScroll_;
        sc.store(std::max(0, std::min(std::max(0, (pr ? prCount_ : trCount_).load() - (pr ? kPrRows : kTrRows)), sc.load() + rows)));
        listsNotify();
    }
    // the panel is open: the row's Q-Links drive it (as driftMod): 13 TRACK, 14 PARAM (one row per click), 15 TARGET,
    // 16 LAYER; TARGET and LAYER as if their own knobs moved (the assign code handles them)
    void mxPanelStep(int pos, int n)
    {
        if (pos < 2) scrollList(pos == 1, n);
        else if (pos == 2) setNormalised(kAsTarget, param(kAsTarget).toNormalised((float)std::max(0, std::min(fxt::kKnobLast, getInt(kAsTarget) + n))));
        else if (getBool(kLayerOn)) setNormalised(kAsLayer, param(kAsLayer).toNormalised((float)std::max(0, std::min(9, getInt(kAsLayer) + n))));
    }
    // a mirror changed while the panel is open: the same, and the row keeps its values
    void mxPanelKnobs(int r)
    {
        auto moved = [&](int i) { const float d = getNormalised(i) - lastSeen_[i]; return d > 0 ? 1 : (d < 0 ? -1 : 0); };
        bool back = false;
        if (const int d = moved(mxr(r, rSrc))) { mxPanelStep(0, d); back = true; }
        if (const int d = moved(mxr(r, rAmt))) { mxPanelStep(1, d); back = true; }
        if (const int d = moved(mxr(r, rVamt))) { mxPanelStep(3, d); back = true; }
        if (back) mirrorsFromRow(r);
        mxSwallow(r, {rSrc, rAmt, rDir, rMin, rMax, rVia, rVamt, rShp, rSamt, rOpenSrc, rOpenTgt, rOpenVia, rOpenShp});
    }
    // Q-Link 15: the next / previous entry of the row's PARAM list. The browse state follows the row (the worker builds
    // its list); the step is made when the list for that track and TARGET is there (at most ~1 s later).
    void mxStepTarget(int row, int dir)
    {
        if (!ed().mx.t[row].on()) return;
        if (asMx_ != row) { asMx_ = row; asMxPinned_ = true; echoAssign(); }
        mxStepDir_ = (mxStepTries_ > 0 && mxStepRow_ == row ? mxStepDir_ : 0) + dir;   // clicks while the list is on its way add up
        mxStepRow_ = row; mxStepTries_ = 400;
        mxStepPending();
    }
    void mxStepPending()
    {
        if (--mxStepTries_ <= 0 && choiceAt(kAsOpen) == 0) { asMxPinned_ = false; asMxFollow(); }   // gave up: follow the selected row again
        Target& t = ed().mx.t[mxStepRow_];
        if (!t.on()) { mxStepTries_ = 0; return; }
        int nid = -1;
        {
            std::lock_guard<std::mutex> l(asMutex_);
            if (prKey_[0] != targetKnobOf(t.inst) || prKey_[1] != keys_.trackOf(t.track)) return;   // not this row's list yet
            int k = -1;
            for (int i = 0; i < (int)prList_.size(); ++i) if (prList_[i].id == t.id) { k = i; break; }
            if (k < 0 && t.inst == PB_INST_PROG && !pbl::isCvOut(t.inst, t.id) && prOwn_ != t.id
                && trackType_[std::max(1, std::min(64, prKey_[1])) - 1] == "cv") return;   // a CV track: the learned row is on its way
            if (k < 0) { mxStepTries_ = 0; return; }
            const int dir = mxStepDir_ > 0 ? 1 : -1;
            for (int left = std::abs(mxStepDir_), n = k + dir; left > 0 && n >= 0 && n < (int)prList_.size(); n += dir)
                if (prList_[n].id >= 0) { nid = prList_[n].id; --left; }
        }
        mxStepTries_ = 0;
        if (nid < 0) return;
        t.id = (int16_t)nid;
        savedDirty_ = true;
        echoAssign();
        if (choiceAt(kAsOpen) == 0) { asMxPinned_ = false; asMxFollow(); }   // the sub-page follows the selected row again
    }

    // ---- MATRIX (user 2026-12-17): a slot event (pad row ctx, slot k) is a source value; every matrix row that uses it
    // sends the sum of its target's rows (from 0, clamped), at the event's time (now: at once, the rests at stop).
    // Audio thread: no allocation, no lock; 32 rows.
    float mxVal_[kRows][kMxSlots] = {};
    bool mxHas_[kRows][kMxSlots] = {};
    uint16_t mxRowUse_[kRows] = {}, mxAllUse_ = 0;   // bit k: a row with a target uses slot k (of this row / All rows)
    void mxUsedOf(const Sequence& q)
    {
        for (uint16_t& u : mxRowUse_) u = 0;
        mxAllUse_ = 0;
        for (int j = 0; j < mmx::kRows; ++j)
        {
            if (!q.mx.t[j].on()) continue;
            for (int sv : {(int)q.mx.c[j].src, (int)q.mx.c[j].via})
            {
                if (sv <= 0) continue;
                if (mxIsRowSrc(sv)) mxRowUse_[mxRowOf(sv)] |= (uint16_t)(1u << mxSlotOf(sv));
                else mxAllUse_ |= (uint16_t)(1u << mxSlotOf(sv));
            }
        }
    }
    bool mxUses(int r, int k) const { return ((mxRowUse_[r] | mxAllUse_) >> k) & 1u; }
    // a target on a parameter (track, inst): a row-pad target is the pad of padRow
    bool mxResolve(const Target& t, int padRow, int& track, int& inst) const
    {
        track = keys_.trackOf(t.track); inst = t.inst;   // review PB-15
        if (t.mode == 2)
        {
            track = getInt(kDrumTrack);
            inst = playRow(std::max(0, std::min(kRows - 1, padRow))).note - getInt(kPadNote);
            if (inst < 0 || inst > 127) return false;   // the row's note is not on a pad
        }
        return track >= 1;
    }
    float mxX(int sv, int ctx, bool& has) const
    {
        if (sv <= 0) { has = false; return 0.0f; }
        const int r = mxIsRowSrc(sv) ? mxRowOf(sv) : ctx, k = mxSlotOf(sv);
        has = mxHas_[r][k];
        return mxVal_[r][k];
    }
    void emitSrc(int ctx, int k, int val, double t, bool now)
    {
        const Sequence& q = model_->seqs[engSeq_];
        mxVal_[ctx][k] = (float)val / (float)kValMax; mxHas_[ctx][k] = true;
        const int sr = mxSrcRow(ctx, k), sa = mxSrcAll(k);
        uint32_t done = 0;
        for (int j = 0; j < mmx::kRows; ++j)
        {
            const mmx::RowCfg& c = q.mx.c[j];
            if ((c.src != sr && c.src != sa && c.via != sr && c.via != sa) || (done >> j & 1u)) continue;
            const Target& T = q.mx.t[j];
            if (!T.on()) continue;
            int tr, in;
            if (!mxResolve(T, mxIsRowSrc(c.src) ? mxRowOf(c.src) : ctx, tr, in)) continue;
            float sum = 0.0f;
            bool any = false;
            for (int i = 0; i < mmx::kRows; ++i)
            {
                const Target& U = q.mx.t[i];
                if (!U.on() || U.id != T.id) continue;
                const mmx::RowCfg& ci = q.mx.c[i];
                int tr2, in2;
                if (!mxResolve(U, mxIsRowSrc(ci.src) ? mxRowOf(ci.src) : ctx, tr2, in2) || tr2 != tr || in2 != in) continue;
                done |= 1u << i;
                bool h, hv;
                const float x = mxX(ci.src, ctx, h);
                if (!h) continue;
                const float v = mxX(ci.via, ctx, hv);
                any = true;
                sum += mmx::rowOut(ci, x, v);
            }
            if (!any) continue;
            const int iv = (int)std::lround((sum < 0.0f ? 0.0f : (sum > 1.0f ? 1.0f : sum)) * kValMax);
            if (now) sendParam(nowP_, tr, in, T.id, iv);
            else queueResolved(t, tr, in, T.id, iv);
        }
    }
    void queueResolved(double t, int track, int inst, int id, int val)
    {
        if (evN_ >= kMaxEv) return;
        int i = evN_;
        while (i > 0 && evq_[i - 1].t > t) { evq_[i] = evq_[i - 1]; --i; }
        Ev& e = evq_[i];
        e = Ev();
        e.t = t; e.type = 3; e.track = (int8_t)track; e.inst = (int16_t)inst; e.id = (int16_t)id;
        e.val = (uint16_t)std::max(0, std::min(kValMax, val));
        ++evN_;
    }
    void sendParam(double t, int track, int inst, int id, int val)
    {
        prRing_.push(track, inst, id, val);
        sendPending_ = true;   // the end of the block wakes the MIDI thread (one post per block)
#ifdef PERCSEQ_TEST
        testParams_.push_back({t, track, inst, id, val});
#else
        (void)t;
#endif
    }
    bool emitDue(double p)
    {
        nowP_ = p;
        int k = 0;
        while (k < evN_ && evq_[k].t <= p + 1e-9) { emit(evq_[k]); ++k; }
        if (k == 0) return false;
        for (int i = k; i < evN_; ++i) evq_[i - k] = evq_[i];
        evN_ -= k;
        return true;
    }
    void emit(const Ev& e)
    {
        const uint8_t ch = (uint8_t)(std::max(1, std::min(16, getInt(kOutCh))) - 1);
        if (e.type == 0)
        {
            // the same note from two rows: the second note-on comes after a note-off
            if (noteCnt_[e.a] > 0) sendNow((uint8_t)(0x80 | ch), e.a, 0);
            ++noteCnt_[e.a];
            sendNow((uint8_t)(0x90 | ch), e.a, e.b);
#ifdef PERCSEQ_TEST
            testEmits_.push_back({e.t, nowP_, 0, e.a, e.b});
#endif
        }
        else if (e.type == 1)
        {
            if (noteCnt_[e.a] > 0 && --noteCnt_[e.a] == 0) sendNow((uint8_t)(0x80 | ch), e.a, 0);
#ifdef PERCSEQ_TEST
            testEmits_.push_back({e.t, nowP_, 1, e.a, 0});
#endif
        }
        else if (e.type == 3)
        {
            sendParam(e.t, e.track, e.inst, e.id, e.val);
        }
        else
        {
            sendNow((uint8_t)(0xB0 | ch), e.a, e.b);
#ifdef PERCSEQ_TEST
            testEmits_.push_back({e.t, nowP_, 2, e.a, e.b});
#endif
        }
    }
    // all sounding notes off and the queue emptied (stop, jump, switch)
    void flushOutput()
    {
        const uint8_t ch = (uint8_t)(std::max(1, std::min(16, getInt(kOutCh))) - 1);
        for (int n = 0; n < 128; ++n)
            if (noteCnt_[n] > 0) { sendNow((uint8_t)(0x80 | ch), (uint8_t)n, 0); noteCnt_[n] = 0; }
        evN_ = 0;
        for (int& n : rowNote_) n = -1;
    }
    void sendNow(uint8_t a, uint8_t b, uint8_t c) { ring_.push(a, b, c, 0); }
    // on stop: reversed pads back to forward, CCs back to their rest value
    void restCCs()
    {
        const uint8_t ch = (uint8_t)(std::max(1, std::min(16, getInt(kOutCh))) - 1);
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = playRow(r);
            // direct-params: reversed pads back to forward, the CC-op target and the lanes to their rest values
            if (revState_[r] == 127) { if (mxUses(r, 12)) emitSrc(r, 12, 0, nowP_, true); revState_[r] = 0; }
            if (ccState_[r] >= 0) { if (mxUses(r, 13)) emitSrc(r, 13, w.ccRestV, nowP_, true); ccState_[r] = -1; }
            for (int l = 0; l < kParamLanes; ++l)
            {
                if (mxUses(r, l) && laneSent_[r][l] >= 0) emitSrc(r, l, w.lane[l].rest, nowP_, true);
                lnIdx_[r][l] = -1;
                laneSent_[r][l] = -1;   // the first lane step after a stop always sends
            }
        }
        (void)ch;
    }


    // SND NEXT: the row whose next hit starts first from now (forward, inside its play range;
    // directions, jumps and chance are not looked at)
    static int nextRowThunk(void* u) { return static_cast<PercSeq*>(u)->nextRow(); }
    int nextRow() const
    {
        int best = -1;
        double bestQ = 1e18;
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = playRow(r);
            if (w.count == 0) continue;
            const double pos = engines_[r].posSteps;
            // review PS-12: the range the engine plays, capped by the bit's Max Steps (a hit after the cap never plays)
            const int cap = model_->seqs[engSeq_].maxSteps;
            const int lo = std::max(0, playStart(w, cap)), hi = std::max(lo, playEnd(w, cap));
            const double span = hi - lo + 1;
            double bestD = 1e18;
            for (int i = 0; i < w.count; ++i)
            {
                const double st = w.hits[i].st;
                if (st < lo - kEps || st >= hi + 1 - kEps) continue;
                double d = st - pos;
                if (d <= 1e-4) d += span;
                bestD = std::min(bestD, d);
            }
            if (bestD < 1e17 && bestD * stepQ(r) < bestQ) { bestQ = bestD * stepQ(r); best = r; }
        }
        return best;
    }

    // ---- edits ------------------------------------------------------------------------------------
    void pollEdits()
    {
        // review PS-4: the Lock / Lane names follow the selected row and the edited bit (they changed only with ASSIGN)
        if (selRow_ != asSeenRow_ || edSeq_ != asSeenSeq_) assignStatus();
        if (gMode_ == 0 && refStale()) syncRef();   // 12d: the reference is always the first selected hit
        for (int i = kFirstEdit; i <= kLastEdit; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
#ifdef PERCSEQ_TRACE
            psqtrace::put(psqtrace::K_MARK, 1, i, psqtrace::nowNs());
#endif
            onEdit(i, plainOf(i, v));
            snapChoice(i, v);
            closeList(i);
#ifdef PERCSEQ_TRACE
            { float after = getNormalised(i); uint32_t bits; std::memcpy(&bits, &after, 4);
              const uint64_t t = psqtrace::nowNs(); psqtrace::put(psqtrace::K_MARK, 2, i, t);
              (void)bits; }
#endif
        }
        for (int i = kLane0; i < kClearAll + 1; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
            snapChoice(i, v);
            closeList(i);
        }
        for (int i = kPagePrev; i <= kSelRowNext; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
        }
        for (int i = kAsSlot; i <= kAsPopulate; ++i)   // direct-params: ASSIGN
        {
            if (i == kAsText) continue;
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
        }
        takeLearn();
        if (rowsDirty_) { rowsDirty_ = false; cacheRows(); }
        for (int i = kLock4; i < kLock4 + 4; ++i)   // direct-params: locks 5-8
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
        }
        for (int i = kRMode; i <= kLnRest; ++i)   // 1.3: RATE, LOCK and LANE settings
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
            snapChoice(i, v);
            closeList(i);
        }
        for (int i = kMaxSt; i <= kRestartRate; ++i)   // 2026-11-25: Max Steps, Restart, Restart Rate
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
            snapChoice(i, v);
            closeList(i);
        }
        for (int i = kLnStep; i <= kLnValue; ++i)   // 2026-11-24: LANE drawing knobs
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
        }
        for (int i = kLnPrev; i <= kLnNext; ++i)   // 2026-11-25: < > of Lane Step (one step, then off)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            if (v < 0.5f) continue;
            const int cur = (int)std::lround(plainOf(kLnStep, getNormalised(kLnStep)));
            onEdit(kLnStep, (float)std::max(1, std::min(kMaxSteps, cur + (i == kLnNext ? 1 : -1))));
            echo(i, 0);
        }
        for (int i = kOn0; i < kOn0 + kRows; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            ed().rows[i - kOn0].on = v >= 0.5f;   // the playing rows follow in process()
            savedDirty_ = true;
            viewDirty_ = true;
        }
        if (clearArmed_ && msNow() - clearArmMs_ > 3000) { clearArmed_ = false; echo(kClearAll, 0); }   // not confirmed: disarm
        // COPY, PASTE, CLEAR (user 2026-12-15) and the bit buttons of the BITS page
        for (int i = kSeqCopy; i <= kSeqClear; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            seqButton(i, v >= 0.5f);
        }
        {
            const float v = getNormalised(kBitPick);
            if (v != lastSeen_[kBitPick])
            {
                lastSeen_[kBitPick] = v;
                const int k = (int)std::lround(param(kBitPick).toPlain(v)) - 1;
                if (k >= 0 && k < kSeqs) bitButton(k);
                echo(kBitPick, 0);
            }
        }
        if (pasteTo_ >= 0) doPaste();
        // the flash goes out 1 s after it was set or first seen (also one that came back with a project)
        if (getInt(kBitFlash) != 0)
        {
            const double t = msNow();
            if (bitFlashMs_ < 0) bitFlashMs_ = t;
            else if (t - bitFlashMs_ >= 1000.0) { echo(kBitFlash, 0); bitFlashMs_ = -1; }
        }
        else bitFlashMs_ = -1;
        // 2026-11-26 (user): COPY takes the selected hit (lit for 150 ms); PASTE arms (stays lit) when a hit
        // was copied; a second press disarms it; the next roll touch pastes (onPress)
        {
            float v = getNormalised(kHitCopy);
            if (v != lastSeen_[kHitCopy])
            {
                lastSeen_[kHitCopy] = v;
                if (v >= 0.5f) actCopy();   // selection phase: the selection, or the lead hit
            }
            if (getNormalised(kHitCopy) >= 0.5f && msNow() - copyLitMs_ > 150) echo(kHitCopy, 0);
            v = getNormalised(kHitPaste);
            if (v != lastSeen_[kHitPaste])
            {
                lastSeen_[kHitPaste] = v;
                if (v >= 0.5f && !g_hitClipHas.load()) echo(kHitPaste, 0);   // nothing copied yet: does nothing
            }
        }
        // selection phase: ALL (a switch: lit while every hit is selected), DEL, UNDO, DUP (momentary)
        for (int i = kSelAll; i <= kSelDup; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            if (i == kSelAll) { actAll(); computed_[kSelAll] = -1; viewDirty_ = true; continue; }   // the next refresh writes its state back   // either way: refreshView sets it to the real state
            if (v < 0.5f) continue;
            if (i == kSelDel) actDel();
            else if (i == kSelUndo) doUndo();
            else actDup();
            echo(i, 0);
            viewDirty_ = true;
        }
        pollTouch(0, kRollTX); pollTouch(1, kRulTX); pollTouch(2, kLabTX); pollTouch(3, kVelTX); pollTouch(4, kFreeTX);
        pollList(0, kLtTX); pollList(1, kLpTX); listBars(); panelPass();   // 2026-11-28: the ASSIGN lists, the panel
        mxPrePass(); mxHelperPass(mxPanelOpen()); mxPass();   // the MATRIX page (user 2026-12-17; common/matrix_ui.inc)
    }

    // 1.1: a Q-Link writes values between two choices (measured on the MPC One G2: steps of 1/128 for
    // Op 1, which has 32 choices), and the MPC then showed a name one choice away from the one
    // percSeq used. After the edit, write the exact value of the choice percSeq took, so both show
    // the same name. (Only if the edit itself did not write the parameter.)
    void snapChoice(int i, float before)
    {
        const int n = (int)param(i).choices.size();
        if (n < 2 || getNormalised(i) != before) return;
        echo(i, (float)choiceAt(i));
    }

    // 1.1: a pick in a drawn list (or a Q-Link turn of its parameter) closes the open list
    static bool isListParam(int i)
    {
        if (i == kEntryLen || i == kRRate || i == kRRatio || i == kLnRate || i == kLnRatio || i == kRestartRate) return true;
        return i >= kLane0 && i < kPool0 && ((i - kLane0) % 4 == 0 || (i - kLane0) % 4 == 2);
    }
    void closeList(int i) { if (isListParam(i) && getInt(kListOpen) != 0) echo(kListOpen, 0); }

    void textNotify(int i) { notify_[i].store(true, std::memory_order_release); notifyPending_ = true; }

    // Value texts: report a text field only when what it shows changed (1.1: each redraw reported
    // all 7, measured offline: about 7 of the 10 reports per velocity-lane drag update).
    void updateTexts()
    {
        Row& s = row();
        Hit* h = selHit();
        auto put = [&](std::atomic<int>& a, int v) { return a.exchange(v) != v ? 1 : 0; };   // int: every field is updated
        const int was = tSel_.load();
        const bool selCh = put(tSel_, h ? sel_ + 1 : 0) | put(tCount_, h ? hrow().count : s.count);
        if (selCh) textNotify(kHitSel);
        if ((was == 0) != (h == nullptr))   // 12d: the "-" texts come and go
            for (int j = 0; j < kNumAll; ++j) if (isHitControl(j)) textNotify(j);
        for (int l = 0; l < kLanes; ++l)
        {
            int eff = 0;
            if (h)
            {
                const Cell& c = h->ch[l];
                const Unit u = opInfo(c.op).unit;
                if (u == U_GATE) eff = c.amt;
                else if (u != U_NONE) eff = (int)std::lround(opValueIn(c, playSteps(s, ed().maxSteps), playStart(s, ed().maxSteps), playEnd(s, ed().maxSteps)));   // 2026-11-25: as the engine (Max Steps)
            }
            const bool ch = put(tChOp_[l], h ? h->ch[l].op : 0) | put(tChProb_[l], h ? (int)std::lround(h->ch[l].prob * 100) : 0)
                          | put(tChAmt_[l], eff);
            if (ch || selCh) textNotify(kChanceText0 + l);
        }
        if (put(tView0_, viewStart_) | put(tZoom_, (int)zoom()) | put(tPages_, pages())) textNotify(kViewText);
        for (int r = 0; r < kRows; ++r) if (put(tRowNote_[r], ed().rows[r].note)) { textNotify(kLabText0 + r); textNotify(kNoteText0 + r); }
    }

    void setRT(int i, float norm)
    {
        if (getNormalised(i) == norm) return;
        setNormalised(i, norm);
        lastSeen_[i] = norm;
        notify_[i].store(true, std::memory_order_release);
        notifyPending_ = true;
    }
    void echo(int i, float plain) { setRT(i, param(i).toNormalised(plain)); }
    // Display parameters: written when the computed value changes (see scalaSeq).
    void setDisp(int i, float norm)
    {
        if (computed_[i] == norm && (primeOnly_ || trustRestored_ || getNormalised(i) == norm)) return;
        computed_[i] = norm;
        if (primeOnly_ || getNormalised(i) == norm) return;
        setNormalised(i, norm);
        lastSeen_[i] = norm;
        notify_[i].store(true, std::memory_order_release);
        notifyPending_ = true;
    }

    void syncLaneOps()
    {
        Hit* h = selHit();
        for (int l = 0; l < kLanes; ++l) laneOp_[l].store(h ? h->ch[l].op : 0);
    }

    // the knobs show the selected hit
    void echoHit()
    {
        viewDirty_ = true;
        Hit* h = selHit();
        if (!h) { for (int l = 0; l < kLanes; ++l) laneOp_[l].store(0); echoKnobs(); echoLaneKnobs(); return; }   // 12d: the texts show "-"
        for (int k = 0; k < kLocks; ++k) echo(lockParam(k), (float)h->lock[k]);   // direct-params: 8 locks
        echo(kVel, h->v * 100); echo(kRatch, h->r); echo(kFade, h->fd); echo(kDuty, h->d);
        for (int l = 0; l < kLanes; ++l)
        {
            const Cell& c = h->ch[l];
            laneOp_[l].store(c.op);
            echo(kLane0 + l * 4, choiceOfOp(c.op)); echo(kLane0 + l * 4 + 1, c.prob * 100);
            echo(kLane0 + l * 4 + 2, c.ptn); echo(kLane0 + l * 4 + 3, c.amt);
        }
        echoKnobs();
        echoLaneKnobs();
    }
    void echoKnobs()
    {
        echo(kSequence, (float)(edSeq_ + 1));
        echo(kViewStart, (float)(page() + 1));
        echo(kSelRow, (float)(selRow_ + 1));
        Hit* h = selHit();
        if (!h) return;
        echo(kHitRow, (float)(refRow_ + 1));
        const float q = snapQ();
        const float base = h->st - h->nd / 96.0f;   // the Move position
        echo(kHitSel, (float)(sel_ + 1));
        echo(kMove, (float)std::lround(base / q));
        echo(kLen, (float)std::max(1L, std::lround(h->len / q)));
        echo(kNudge, (float)h->nd);
    }
    // 2026-11-24: the LANE drawing knobs follow the shown lane: CC lane = cursor step and its value,
    // VEL = the selected hit and its VEL (0-127 on the knob, shown in %)
    void echoLaneKnobs()
    {
        const int ls = choiceAt(kLaneSel);
        tLnMode_.store(ls);
        if (ls > 0)
        {
            const ParamLane& L = row().lane[ls - 1];
            int& c = lnCur_[selRow_][ls - 1];
            c = std::max(0, std::min((int)L.steps - 1, c));
            tLnStep_.store(c + 1); tLnVal_.store(L.val[c]);
            echo(kLnStep, (float)(c + 1)); echo(kLnValue, (float)L.val[c]);
        }
        else
        {
            Hit* h = selHit();
            tLnStep_.store(h ? sel_ + 1 : 0);
            tSel_.store(h ? sel_ + 1 : 0); tCount_.store(h ? hrow().count : row().count);   // the text of Lane Step reads these
            tLnVal_.store(h ? (int)std::lround(h->v * 100) : 0);
            if (h) { echo(kLnStep, (float)(sel_ + 1)); echo(kLnValue, std::round(h->v * kValMax)); }
        }
        // texts and the cursor marker only when something changed (display traffic, see knownIssues)
        const long long key = (((long long)ls * 1000 + tLnStep_.load()) * 1000 + tLnVal_.load()) * 1000 + row().count;
        if (lnKey_ != key) { lnKey_ = key; textNotify(kLnStep); textNotify(kLnValue); viewDirty_ = true; }
    }
    // the ROW page shows the selected row
    void echoRow()
    {
        const Row& w = row();
        echo(kRNote, (float)w.note); echo(kRVel, w.vel); echo(kRRate, (float)w.rate); echo(kRSteps, (float)w.steps);
        echo(kRStart, (float)(w.rStart + 1)); echo(kREnd, (float)(w.rEnd + 1)); echo(kRDir, (float)w.dir);
        echo(kRSwing, w.swing); echo(kCCRest, std::round(w.ccRestV * 127.0f / kValMax));
        echo(kSelRow, (float)(selRow_ + 1));
        echo(kRMode, (float)w.mode); echo(kRRatio, (float)w.ratio); echo(kRFine, (float)w.fine); textNotify(kRFine);   // 1.3
        echoLane();
        echoLaneKnobs();
        echo(kCursor, cursor_);
        for (int r = 0; r < kRows; ++r) echo(kOn0 + r, ed().rows[r].on ? 1.0f : 0.0f);   // 1.1: the edited sequence's rows
        echo(kMaxSt, (float)ed().maxSteps); echo(kRestart, ed().restart ? 1.0f : 0.0f);   // 2026-11-25
        if (tCap_.exchange(ed().maxSteps) != ed().maxSteps) textNotify(kRSteps);
        echo(kRestartRate, (float)ed().restartRate);
        viewDirty_ = true;
    }
    // 1.3: the LANE settings show the shown CC lane of the selected row
    void echoLane()
    {
        const int ls = choiceAt(kLaneSel);
        if (ls <= 0) return;
        const ParamLane& L = row().lane[ls - 1];
        echo(kLnSteps, (float)L.steps); echo(kLnRate, (float)L.rate);
        echo(kLnMode, (float)L.mode); echo(kLnRatio, (float)L.ratio); echo(kLnFine, (float)L.fine);
        echo(kLnDir, (float)L.dir); echo(kLnRest, (float)L.rest);
        textNotify(kLnFine);
    }
    void selectRow(int r)
    {
        r = std::max(0, std::min(kRows - 1, r));
        if (r != selRow_) selRow_ = r;   // 12d: the selection and the hit controls stay
        echoRow();
        echoHit();
        echoAssign();
    }

    // ===== direct-params: ASSIGN ===================================================================
    // ---- MATRIX (user 2026-12-17): slot k of pad row r (0-3 lanes, 4-11 locks, 12 REV, 13 CC) is a source; its
    // target is the target of the matrix row with that source: "R5 L1" first, else the All rows source ("All L1").
    // ASSIGN makes the row if missing (the first free row: no SOURCE, no target); -1 when all 32 are taken.
    int mxFind(int r, int k, bool make)
    {
        MxRows& m = ed().mx;
        const int sr = mxSrcRow(r, k), sa = mxSrcAll(k);
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == sr) return j;
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == sa) return j;
        if (!make) return -1;
        for (int j = 0; j < mmx::kRows; ++j)
            if (m.c[j].src == 0 && !m.t[j].on()) { m.c[j] = mmx::RowCfg(); m.c[j].src = (uint8_t)sr; m.t[j] = Target(); rowsDirty_ = true; return j; }
        return -1;
    }
    // the target of slot k of pad row r (an empty target when it has no matrix row)
    // a row with no target, at its defaults, whose source is the edited slot's own: free again (ASSIGN made it)
    void mxFreeIfBare()
    {
        if (asMx_ < 0) return;
        MxRows& m = ed().mx;
        mmx::RowCfg d;
        const mmx::RowCfg& c = m.c[asMx_];
        const int s0 = c.src;
        if (m.t[asMx_].on() || !(s0 == mxSrcRow(selRow_, choiceAt(kAsSlot)) || s0 == mxSrcAll(choiceAt(kAsSlot)))) return;
        if (c.via || c.shp || c.bip || c.amt != d.amt || c.mn != d.mn || c.mx != d.mx || c.vamt != d.vamt || c.samt != d.samt) return;
        m.c[asMx_] = mmx::RowCfg();
        if (!asMxPinned_) asMx_ = -1;
        rowsDirty_ = true; savedDirty_ = true;
    }
    bool mxFull() { const MxRows& m = ed().mx; for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == 0 && !m.t[j].on()) return false; return true; }
    Target slotTgt(int r, int k) { const int j = mxFind(r, k, false); return j >= 0 ? ed().mx.t[j] : Target(); }
    // the matrix row the ASSIGN panel / sub-page edits: pinned by the MATRIX page, else the selected row's slot
    int asMx_ = -1;
    std::atomic<int> asMxShown_{-1};   // asMx_ for the title (formatValue)
    bool asMxPinned_ = false;
    Target noTarget_;
    void asMxFollow() { if (!asMxPinned_) asMx_ = mxFind(selRow_, choiceAt(kAsSlot), false); }
    Target& asTgt(bool make)
    {
        asMxFollow();
        if (asMx_ < 0 && make && !asMxPinned_) asMx_ = mxFind(selRow_, choiceAt(kAsSlot), true);
        if (asMx_ < 0) { noTarget_ = Target(); return noTarget_; }
        return ed().mx.t[asMx_];
    }
    static int ownKnobOf(int inst) { return inst == 257 ? 128 : (inst == 256 ? 129 : std::max(0, std::min(127, inst))); }
    static int instOfKnob(int t) { return t >= fxt::kKnobFirst ? -1 : t == 128 ? 257 : (t == 129 ? 256 : std::max(0, std::min(127, t))); }
    // ===== layers (user 2026-11-29; LAYER knob user 2026-12-16) =================================================
    // Drum and keygroup tracks: TARGET picks the pad / keygroup (or Prog), LAYER the list: 0 the pad's / keygroup's own
    // parameters, 1-8 layer n's, 9 all layers (a target id | kAllLayers writes its parameter on all 8 layers). Layer
    // families ("Layer n Level" for n = 1..8) come from paramBridge's full registry (API 3, param_name), built once on
    // the worker thread; the lists need API 6 (param_flags).
    static constexpr int kAllLayers = 0x4000;
    std::array<int8_t, 4096> layerOf_{};                 // 0 = not a layer parameter, else its layer 1..8
    std::array<int16_t, 4096> famOf_{};                  // family index, -1 = none
    std::vector<std::array<int16_t, 8>> fams_;           // ids of a family for layers 1..8 (0 = missing)
    std::vector<std::string> famNames_;                  // a family's name without "Layer n " (the LAYER lists)
    std::atomic<bool> layersReady_{false};
    void buildLayers()   // worker thread, once
    {
        if (layersReady_.load() || !pb_ || pb_->version < 3) return;
        famOf_.fill(-1);
        std::vector<std::string> keys;
        for (int id = 0; id < 4096; ++id)
        {
            char nm[96] = {0};
            int n = 0, pos = 0;
            if (pb_->param_name(id, nm, sizeof nm, nullptr, nullptr) != 0) continue;
            if (std::sscanf(nm, "Layer %d %n", &n, &pos) != 1 || n < 1 || n > 8 || pos <= 0) continue;
            const std::string key = nm + pos;
            int f = -1;
            for (int k = 0; k < (int)keys.size(); ++k) if (keys[k] == key) { f = k; break; }
            if (f < 0) { f = (int)keys.size(); keys.push_back(key); fams_.push_back({}); famNames_.push_back(key); }
            if (fams_[f][n - 1] == 0) fams_[f][n - 1] = (int16_t)id;   // a name the registry has twice: the first id
            layerOf_[id] = (int8_t)n;
            famOf_[id] = (int16_t)f;
        }
        layersReady_.store(true, std::memory_order_release);
    }
    int layerOfId(int id) const { id &= kAllLayers - 1; return layersReady_.load(std::memory_order_acquire) && id >= 0 && id < 4096 ? layerOf_[id] : 0; }
    int layerId(int id, int layer) const   // the same parameter on layer 1..8 (0 = none)
    {
        id &= kAllLayers - 1;
        if (!layersReady_.load(std::memory_order_acquire) || id < 0 || id >= 4096 || famOf_[id] < 0) return 0;
        return fams_[famOf_[id]][layer - 1];
    }
    // one parameter value to paramBridge (MIDI thread); All Layers: the same value on every layer of the family
    void pbSend(int pt, int pi, int pid, int pv)
    {
        if (!pb_) return;
        if (pid & kAllLayers) { for (int n = 1; n <= 8; ++n) if (const int lid = layerId(pid, n)) pb_->set(pt, pi, lid, pv / (float)kValMax); }   // user 2026-11-29
        else pb_->set(pt, fx_.pb(pi), pid, pv / (float)kValMax);
    }
    bool trackIs(int track, const char* ty) const   // under asMutex_ or from the audio thread with a copy: see callers
    {
        return trackType_[std::max(1, std::min(64, track)) - 1] == ty;
    }
    bool browsedKeygroup() const { std::lock_guard<std::mutex> l(asMutex_); return trackIs(asTrackKnob_, "keygroup"); }
    // the LAYER step of a target: 0 pad / keygroup (or Prog), 1-8 layer n, 9 all layers
    int layerStepOf(const Target& t) const
    {
        if (t.inst == 257 || fxt::isCode(t.inst)) return 0;
        if (t.id & kAllLayers) return 9;
        return layerOfId(t.id);
    }
    bool layersOk() const { return pb_ && pb_->version >= 6 && pb_->param_flags; }
    // LAYER shown on drum and keygroup tracks while TARGET is a pad / keygroup (audio thread)
    void layerShow()
    {
        bool on;
        { std::lock_guard<std::mutex> l(asMutex_); const int tr = getInt(kAsTrack); on = trackIs(tr, "drum") || trackIs(tr, "keygroup"); }
        on = on && layersOk() && getInt(kAsTarget) < 128;
        setDisp(kLayerOn, on ? 1.0f : 0.0f);
        textNotify(kAsLayer);
    }
    // LAYER turned (audio thread): the list follows; a slot on a layer parameter of the browsed pad / keygroup moves to
    // that layer (as the keygroup Target did, user 2026-11-29); a Row Pad slot too while its drum track is browsed
    // (user 2026-12-16: as Fixed)
    void layerEdit()
    {
        textNotify(kAsLayer);
        { std::lock_guard<std::mutex> l(asMutex_); asLayerKnob_ = getInt(kAsLayer); }
        listsNotify();
        Target& t = asTgt(false);
        const int L = getInt(kAsLayer);
        if (!t.on() || L == 0 || layerOfId(t.id) == 0) return;
        if (t.mode == 1 && (keys_.trackOf(t.track) != getInt(kAsTrack) || t.inst != instOfKnob(getInt(kAsTarget)))) return;
        if (t.mode == 2 && getInt(kAsTrack) != getInt(kDrumTrack)) return;
        const int base = t.id & (kAllLayers - 1);
        const int nid = L == 9 ? (layerId(base, 1) ? (layerId(base, 1) | kAllLayers) : 0) : layerId(base, L);
        if (nid == 0 || nid == t.id) return;
        t.id = (int16_t)nid;
        markRow(selRow_); savedDirty_ = true; rowsDirty_ = true;
        assignStatus();
    }
    // user 2026-11-28: a target as text, "2 Warpline: Status" (under asMutex_; slotMirror_ holds the shown targets)
    std::string targetName(const Target& t, bool actual = false) const   // review PB-15: t.track is a key unless actual
    {
        if (!t.on()) return "-";
        const int tn = actual ? t.track : keys_.trackOf(t.track);
        std::string pn;
        if (fxt::isCode(t.inst)) pn = insertParam(tn, t.inst, t.id);
        else if (t.inst == 256)
        {
            const int ti = tn - 1, k = t.id - 4096;
            if (ti >= 0 && ti < (int)plugNamesAll_.size() && k >= 0 && k < (int)plugNamesAll_[ti].size() && !plugNamesAll_[ti][k].empty()) pn = plugNamesAll_[ti][k];
            else pn = std::to_string(k);
        }
        else
        {
            const int pid = t.id & (kAllLayers - 1);
            pn = "id " + std::to_string(pid);
            // review PS-1: the name comes from the cache the worker fills (paramBridge may block up to about 1 s; this runs
            // under asMutex_, which the audio thread also takes); a missing name is asked for and shown when it arrives
            if (pid >= 0 && pid < kPnMax)
            {
                if (pnState_[pid].load(std::memory_order_acquire) == 2) { if (!pnName_[pid].empty()) pn = pnName_[pid]; }
                else if (pb_) { uint8_t z = 0; if (pnState_[pid].compare_exchange_strong(z, 1)) pnAny_.store(true, std::memory_order_release); }
            }
            int ln = 0, pos = 0;
            if ((t.id & kAllLayers) && std::sscanf(pn.c_str(), "Layer %d %n", &ln, &pos) == 1 && pos > 0) pn = "All Layers " + pn.substr(pos);   // user 2026-11-29
        }
        if (t.mode == 2) return "Row Pad: " + pn;
        if (!actual && keys_.gone(t.track)) return tkey::goneLine(keys_, t.track) + ": " + pn;   // review PB-15
        if (fxt::isCode(t.inst)) return insertWhere(actual ? -1 : t.track, tn, t.inst) + ": " + pn;
        const int ti = std::max(1, std::min(64, tn)) - 1;
        std::string where = std::to_string(tn) + (trackText_[ti].empty() ? std::string() : " " + trackText_[ti]);
        if (t.inst == 257) where += " Prog";
        else if (t.inst < 128 && trackType_[ti] == "keygroup") where += " KG " + std::to_string(t.inst + 1);   // user 2026-11-29
        else if (t.inst < 128) { char b[8]; std::snprintf(b, sizeof b, " %c%02d", 'A' + t.inst / 16, t.inst % 16 + 1); where += b; }
        return where + ": " + pn;
    }
    Target slotMirror_[14];   // the selected row's / edited sequence's slot targets, for the name texts (under asMutex_)
    // review PS-1: paramBridge names by id (worker fills them outside the lock, then stores them under asMutex_)
    static constexpr int kPnMax = 4096;
    std::string pnName_[kPnMax];                 // under asMutex_
    mutable std::atomic<uint8_t> pnState_[kPnMax] = {};  // 0 unknown, 1 asked for, 2 known (pnName_ set)
    mutable std::atomic<bool> pnAny_{false};
    // worker: the asked-for names
    void nameWork()
    {
        if (!pb_ || !pnAny_.exchange(false, std::memory_order_acq_rel)) return;
        bool any = false;
        for (int pid = 0; pid < kPnMax; ++pid)
        {
            if (pnState_[pid].load(std::memory_order_acquire) != 1) continue;
            std::string pn;
            char nb[96] = {0};
            if (pb_->version >= 3 && pb_->param_name(pid, nb, sizeof nb, nullptr, nullptr) == 0) pn = nb;   // 2026-11-29: full registry
            else
                for (int i = 0; i < pb_->param_table_count(); ++i)
                {
                    int id = 0; const char* nm = nullptr;
                    pb_->param_table_entry(i, &id, &nm, nullptr, nullptr);
                    if (id == pid) { if (nm && !std::strchr(nm, '%')) pn = nm; break; }
                }
            { std::lock_guard<std::mutex> l(asMutex_); pnName_[pid] = pn; }
            pnState_[pid].store(2, std::memory_order_release);
            any = true;
        }
        if (!any) return;
        { std::lock_guard<std::mutex> l(asMutex_); if (asStatusT_.on()) asStatus_ = targetName(asStatusT_); }
        nameTexts();
    }
    void nameTexts()   // every text that shows a target name
    {
        for (int k = 0; k < 8; ++k) textNotify(kLockName0 + k);
        textNotify(kLaneName); textNotify(kAsText); textNotify(kAsTitle);
        for (int r = 0; r < mmx::kRowsShown; ++r) { textNotify(mxr(r, rLine1)); textNotify(mxr(r, rLine2)); }
    }
    // review PS-1 / PS-4: the audio thread hands the shown targets and the status to the worker (a sequence counter,
    // one writer): no lock, no string and no paramBridge call on the audio thread
    struct AsReq { Target t; Target slots[14]; Target mx[mmx::kRows]; uint8_t kind = 0; };
    AsReq asReq_;                          // written by the audio thread only
    std::atomic<uint32_t> asReqSeq_{0};    // odd while asReq_ is written
    uint32_t asReqDone_ = 0;               // worker
    int asSeenRow_ = -1, asSeenSeq_ = -1;  // audio thread: the row / bit the names were posted for
    void postAsReq(const Target& t, uint8_t kind)
    {
        const uint32_t q = asReqSeq_.load(std::memory_order_relaxed);
        asReqSeq_.store(q + 1, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);
        asReq_.t = t; asReq_.kind = kind;
        for (int k = 0; k < 14; ++k) asReq_.slots[k] = slotTgt(selRow_, k);
        for (int j = 0; j < mmx::kRows; ++j) asReq_.mx[j] = ed().mx.t[j];
        asReqSeq_.store(q + 2, std::memory_order_release);
        asSeenRow_ = selRow_; asSeenSeq_ = edSeq_;
        wake_.post();
    }
    void asReqWork()   // worker
    {
        AsReq r;
        uint32_t a, b;
        do
        {
            a = asReqSeq_.load(std::memory_order_acquire);
            if (a == asReqDone_ || (a & 1)) return;
            r = asReq_;
            std::atomic_thread_fence(std::memory_order_acquire);
            b = asReqSeq_.load(std::memory_order_relaxed);
        } while (a != b);
        asReqDone_ = a;
        static const char* const kKind[4] = {"paramBridge not loaded", "LEARN: move a parameter", "MATRIX full (32 rows)", "no target"};
        {
            std::lock_guard<std::mutex> l(asMutex_);
            for (int k = 0; k < 14; ++k) slotMirror_[k] = r.slots[k];
            for (int j = 0; j < mmx::kRows; ++j) mxMirror_[j] = r.mx[j];
            asStatus_ = r.kind < 4 ? kKind[r.kind] : targetName(r.t);   // user 2026-11-29: the same name as under ASSIGN
            asStatusT_ = r.kind == 4 ? r.t : Target();   // a name that arrives later rebuilds it (nameWork)
        }
        nameTexts();
    }
    int lastLaneSel_ = -1;
    // ===== direct-params: the Track and Param lists of the ASSIGN page (user, 2026-11-29) =========
    static constexpr int kTrRows = kTrRowsShown, kPrRows = kPrRowsV;   // 2026-11-28: rows on the page (34 px); TRACK 4 (2026-12-16)
    // the Param list's entries for the current Target (under asMutex_): table indices or plugin indices
    // 2026-11-28 (user): the picked track's type when it has no measured parameters (keygroup, MIDI, CV, audio)
    std::string unmeasuredType() const
    {
        if (asTargetKnob_ >= fxt::kKnobFirst) return std::string();   // an insert effect has a list on every track
        const std::string& ty = trackType_[std::max(1, std::min(64, asTrackKnob_)) - 1];
        if (ty == "keygroup" && layersOk()) return std::string();   // user 2026-12-16: keygroups get lists (API 6)
        if (ty == "cv") return std::string();   // user 2026-12-28: CV Out 1-8
        return ty.empty() || ty == "drum" || ty == "plugin" ? std::string() : ty;
    }
    // the PARAM list (user 2026-12-16): built on the worker thread for the browsed track, TARGET, LAYER and search
    // text, read under asMutex_ by the rows, a PARAM touch and the Param knob text. id < 0: a row that is not a target.
    struct PrE { int id; std::string name; };
    std::vector<PrE> prList_;                 // under asMutex_
    int prOwn_ = -1;                          // under asMutex_: the learned target on a CV track prList_ was built for (-1 none)
    int prKey_[4] = {-1, -1, -1, -1};         // under asMutex_: TARGET, track, LAYER, search count prList_ was built for
    std::atomic<bool> prNoMatch_{false};      // the search matched nothing (the audio thread shows "no match")
    // the slot's target on the browsed track, if that is a CV track (the PARAM list shows it when it is not a CV Out)
    int cvOwn() const   // under asMutex_
    {
        const int trk = std::max(1, std::min(64, asTrackKnob_));
        if (trackType_[trk - 1] != "cv" || !sigOn_.load() || sigMode_.load() != 1 || sigTrack_.load() != trk || sigInst_.load() != PB_INST_PROG) return -1;
        return sigId_.load();
    }
    void buildList(std::vector<PrE>& out, bool& noMatch, int* key, int own)   // worker thread; key: what it was built for
    {
        out.clear();
        noMatch = false;
        int tgt, L;
        std::string ty, search;
        std::vector<std::string> pn;
        std::vector<uint8_t> fl;
        bool special;
        {
            std::lock_guard<std::mutex> l(asMutex_);
            tgt = asTargetKnob_; L = asLayerKnob_; search = asSearch_;
            key[0] = tgt; key[1] = asTrackKnob_; key[2] = L; key[3] = (int)searchGen_;
            const int ti = std::max(1, std::min(64, asTrackKnob_)) - 1;
            ty = trackType_[ti];
            special = !unmeasuredType().empty();
            if (const fxt::Insert* x = insertAt(ti + 1, tgt)) { pn = x->params; fl = x->autom; }
            else if (ti < (int)plugNamesAll_.size()) pn = plugNamesAll_[ti];
            if (tgt < fxt::kKnobFirst && ti < (int)plugAutoAll_.size()) fl = plugAutoAll_[ti];
        }
        if (special) return;
        const int inst = instOfKnob(tgt);
        if (tgt >= fxt::kKnobFirst)   // an insert effect: its parameters that can be automated
        {
            for (int i = 0; i < (int)pn.size(); ++i) if (i >= (int)fl.size() || fl[(size_t)i]) out.push_back({PB_PLUG_ID_BASE + i, pn[(size_t)i]});
            if (out.empty()) out.push_back({-1, "no targets"});
        }
        else if (inst == 256)
        {
            const int n = !pn.empty() ? (int)pn.size() : 256;
            for (int i = 0; i < n; ++i)
                if (fl.empty() || i >= (int)fl.size() || fl[i])   // only automatable parameters (user 2026-12-11)
                    out.push_back({4096 + i, i < (int)pn.size() && !pn[i].empty() ? std::to_string(i) + " " + pn[i] : std::to_string(i)});
            if (out.empty() && !fl.empty()) out.push_back({-1, "no targets"});   // user 2026-12-11: none automatable
        }
        else if (pb_ && (ty == "drum" || ty == "keygroup") && inst < 128 && layersOk())
        {
            buildLayers();
            if (L <= 0)   // the pad's / keygroup's own parameters: today's pad list + the instrument parameters
                for (int id = 0; id < 4096; ++id)
                {
                    const int f = pb_->param_flags(id);
                    if (f < 0) continue;
                    const bool padList = (f & PB_PF_LISTED) && id >= 512 && id <= 553;
                    if (pbl::safeLists(pb_) ? (!pbl::ok(pb_, ty.c_str(), inst, id) || (f & PB_PF_LAYER))   // API 9: the safe lists (2026-12-20)
                        : (!padList && !((f & PB_PF_INSTRUMENT) && !(f & PB_PF_LAYER)))) continue;
                    char nm[96] = {0};
                    pb_->param_name(id, nm, sizeof nm, nullptr, nullptr);
                    out.push_back({id, nm[0] && !std::strchr(nm, '%') ? std::string(nm) : "id " + std::to_string(id)});
                }
            else
                for (size_t f = 0; f < fams_.size(); ++f)
                {
                    const int id = L >= 9 ? fams_[f][0] : fams_[f][std::min(8, L) - 1];
                    if (id && pbl::ok(pb_, ty.c_str(), inst, id)) out.push_back({L >= 9 ? (id | kAllLayers) : id, famNames_[f]});
                }
        }
        else if (ty == "cv")   // user 2026-12-28
            pbl::cvList(pb_, own, [&](int id, const std::string& n) { out.push_back({id, n}); });
        else if (pb_ && inst == PB_INST_PROG && (ty == "drum" || ty == "keygroup") && pbl::safeLists(pb_))   // API 9 (2026-12-20)
            pbl::progList(pb_, ty.c_str(), [&](int id, const std::string& n) { out.push_back({id, n}); });
        else if (pb_)
            for (int i = 0; i < pb_->param_table_count(); ++i)
            {
                int id = 0; const char* nm = nullptr;
                pb_->param_table_entry(i, &id, &nm, nullptr, nullptr);
                const bool padId = id >= 512 && id <= 553;
                if (inst < 128 ? !padId : padId) continue;
                out.push_back({id, nm && !std::strchr(nm, '%') ? std::string(nm) : "id " + std::to_string(id)});   // '%': an unnamed MPC parameter
            }
        if (search.empty()) return;   // the search keeps the targets whose name contains the text, any case
        std::vector<PrE> k;
        for (const PrE& x : out) if (x.id >= 0 && skbd::matches(x.name, search)) k.push_back(x);
        noMatch = k.empty();
        out.swap(k);
    }
    std::string trackRowText(int r) const
    {
        const int t = trScroll_.load() + r;   // 0-based track
        if (populatedTracks_ <= 0) return r == 0 ? "touch POPULATE" : "";
        if (t >= populatedTracks_) return "";
        return trackLabel(trackAtRow(t));   // user 2026-11-28: the pick is amber, no ">"
    }
    std::string paramRowText(int r) const
    {
        const std::string ut = unmeasuredType();
        if (ut == "keygroup")   // user 2026-11-29: LEARN-only tracks: the slot's parameter here, or a hint
        {
            if (r != 0) return "";
            if (!(sigOn_.load() && sigMode_.load() == 1 && sigTrack_.load() == asTrackKnob_)) return "use LEARN";
            Target t;
            t.mode = 1; t.track = (int8_t)sigTrack_.load(); t.inst = (int16_t)sigInst_.load(); t.id = (int16_t)sigId_.load();
            std::string nm = targetName(t, true);   // t holds today's track number
            const size_t p = nm.find(": ");
            nm = p == std::string::npos ? nm : nm.substr(p + 2);
            return t.inst < 128 ? "KG " + std::to_string(t.inst + 1) + ": " + nm : nm;
        }
        if (!ut.empty()) return r == 0 ? (ut == "empty" ? "empty" : "TODO") : "";   // user 2026-11-28
        const int k = prScroll_.load() + r;   // shown entry: 0 = [none], k = prList_[k - 1]
        if (k == 0) return "[none]";
        if (k - 1 >= (int)prList_.size()) return "";
        return prList_[k - 1].name;
    }
    void listsNotify()
    {
        notify_[kTrQS].store(true); notify_[kPrQS].store(true); notify_[kPrPage].store(true);
        for (int r = 0; r < kTrRows; ++r) notify_[trRowIdx(r)].store(true);
        for (int r = 0; r < kPrRows; ++r) notify_[prRowIdx(r)].store(true);
        notifyPending_ = true;
    }
    // ===== 2026-11-28 (user): finger-scrolled lists (audio thread) =================================
    // One touch pad per list (ResetOnGestureEnd: the MPC resets X, then Y, when the finger lifts). Under half a
    // row of movement = a tap: it picks the row under the finger. More = a drag: the list moves in whole rows.
    static constexpr float kLstPitch = 56, kLstPadB = 16;   // 34 px rows   // row pitch; the pad runs 16 px below the last row
    static float listPadH(int rows) { return rows * kLstPitch - 4 + kLstPadB; }
    static int trRowIdx(int r) { return r < 6 ? kTrRow0 + r : kTrRowX0 + (r - 6); }
    static int prRowIdx(int r) { return r < 10 ? kPrRow0 + r : kPrRowX0 + (r - 10); }
    struct ListTouch { bool down = false, moved = false; float y0 = 0; int s0 = 0; };
    ListTouch lt_[2];
    std::atomic<int> trCount_{0}, prCount_{0};   // entries in the lists (the worker sets them)
    int barScroll_[2] = {-1, -1}, barCount_[2] = {-1, -1};
    void pollList(int l, int px)
    {
        const float x = getNormalised(px), y = getNormalised(px + 1);
        if (x == lastSeen_[px] && y == lastSeen_[px + 1]) return;
        lastSeen_[px] = x; lastSeen_[px + 1] = y;
        ListTouch& tc = lt_[l];
        const bool rest = (x == 0.0f && y == 0.0f), half = (x == 0.0f || y == 0.0f);
        const int rows = l == 0 ? kTrRows : kPrRows;
        const float ph = listPadH(rows);
        std::atomic<int>& sc = l == 0 ? trScroll_ : prScroll_;
        if (!tc.down)
        {
            if (rest || half) return;   // the second value of a press has not arrived yet
            tc = ListTouch();
            tc.down = true; tc.y0 = ph - padPx(y, ph); tc.s0 = sc.load();
            return;
        }
        if (rest)
        {
            tc.down = false;
            if (!tc.moved)
            {
                const int r = (int)std::floor(tc.y0 / kLstPitch);
                if (r >= 0 && r < rows) { if (l == 0) pickTrack(r); else pickParam(r); }
            }
            return;
        }
        if (half) return;   // the lift has begun
        const float d = tc.y0 - (ph - padPx(y, ph));   // > 0: the finger moved up
        if (std::fabs(d) >= (kLstPitch - 4) * 0.5f) tc.moved = true;   // half a row (22 px)
        if (!tc.moved) return;
        const int count = (l == 0 ? trCount_ : prCount_).load();
        const int s = std::max(0, std::min(std::max(0, count - rows), tc.s0 + (int)(d / kLstPitch)));
        if (s != sc.load()) { sc.store(s); listsNotify(); }
    }
    // the position bar of each list: length = visible rows / entries, place = the scroll position; built from
    // pieces 1, 2, 4 .. 512 px high (x 1 = shown, 0 = parked off the screen; y 1 - top / list height)
    int markTr_[2] = {-2, -2}, markPr_[2] = {-2, -2};   // the last (scroll, pick) the amber rows were set for
    void listMarks()
    {
        const int ts = trScroll_.load(), th = trCount_.load() > 0 ? rowOfTrack(getInt(kAsTrack)) : -1;
        if (ts != markTr_[0] || th != markTr_[1])
        {
            markTr_[0] = ts; markTr_[1] = th;
            for (int r = 0; r < kTrRows; ++r) setDisp(kTrSel0 + r, ts + r == th ? 1.0f : 0.0f);
        }
        const int ps = prScroll_.load(), ph = prHi_.load();
        if (ps != markPr_[0] || ph != markPr_[1])
        {
            markPr_[0] = ps; markPr_[1] = ph;
            for (int r = 0; r < kPrRows; ++r) setDisp(kPrSel0 + r, ps + r == ph ? 1.0f : 0.0f);
        }
    }
    void listBars()
    {
        listMarks();
        for (int l = 0; l < 2; ++l)
        {
            const int rows = l == 0 ? kTrRows : kPrRows, base = l == 0 ? kTrBar0 : kPrBar0;
            const int count = (l == 0 ? trCount_ : prCount_).load(), s = (l == 0 ? trScroll_ : prScroll_).load();
            bool stray = false;   // a touch moved a piece (marker pads are touchable): put it back
            for (int p = 0; p < 2 * kBarPieces && !stray; ++p) stray = computed_[base + p] >= 0 && getNormalised(base + p) != computed_[base + p];
            if (s == barScroll_[l] && count == barCount_[l] && !stray) continue;
            barScroll_[l] = s; barCount_[l] = count;
            const float H = rows * kLstPitch - 4;
            int len = 0, top = 0;
            if (count > 0)
            {
                len = std::max(6, (int)std::lround(H * std::min(rows, count) / count));
                top = std::max(0, std::min((int)H - len, (int)std::lround(H * s / count)));
            }
            int off = top;
            for (int p = kBarPieces - 1; p >= 0; --p)
            {
                const bool on = ((len >> p) & 1) != 0;
                setDisp(base + 2 * p, on ? 1.0f : 0.0f);
                setDisp(base + 2 * p + 1, on ? 1.0f - off / H : 0.0f);
                if (on) off += 1 << p;
            }
        }
    }
    void pickTrack(int r)
    {
        const int t = trScroll_.load() + r;
        int n, tr;
        { std::lock_guard<std::mutex> l(asMutex_); n = populatedTracks_; tr = trackAtRow(t); }
        if (t < n)   // user 2026-11-28: a TRACK touch only browses
        {
            targetForTrack(tr);
            echo(kAsTrack, (float)tr);
            browseSync();
        }
        listsNotify();
    }
    // the browse state for the lists (the knobs) -> the cache the lists and the worker read
    void browseSync()
    {
        syncTarget();
        { std::lock_guard<std::mutex> l(asMutex_); asTargetKnob_ = getInt(kAsTarget); asTrackKnob_ = getInt(kAsTrack); asLayerKnob_ = getInt(kAsLayer); }
        listsNotify();
    }
#include "../../common/seq_inserts.inc"
    // user 2026-11-28: a PARAM touch assigns ([none] clears the slot; Mode Off becomes Fixed)
    void pickParam(int r)
    {
        const int k = prScroll_.load() + r;
        bool special;
        int id = -1;
        {
            std::lock_guard<std::mutex> l(asMutex_);
            special = !unmeasuredType().empty();
            // a list built for an earlier browse (the worker has not caught up): no pick
            const bool fresh = prKey_[0] == asTargetKnob_ && prKey_[1] == asTrackKnob_ && prKey_[2] == asLayerKnob_ && prKey_[3] == (int)searchGen_;
            if (fresh && k >= 1 && k - 1 < (int)prList_.size()) id = prList_[k - 1].id;
        }
        if (special) return;
        if (k == 0) { echo(kAsMode, 0); applyAssign(); return; }
        if (id < 0) return;   // past the end, or a row that is not a target ("no targets")
        asPickId_ = id;
        echo(kAsParam, (float)(k - 1));
        if (choiceAt(kAsMode) == 0) echo(kAsMode, 1);
        else if (choiceAt(kAsMode) == 2 && getInt(kAsTarget) >= 128) echo(kAsMode, 1);   // user 2026-12-16: Row Pad needs a pad parameter; a plugin / Prog one makes the slot Fixed
        applyAssign();
    }
    // user 2026-11-28: Mode Off clears the slot; Fixed / Row Pad change only an assigned slot (an empty slot waits
    // for a PARAM touch)
    void applyMode(int m)
    {
        Target& t = asTgt(false);
        if (m == 0) { t = Target(); mxFreeIfBare(); }
        else if (!t.on()) { assignStatus(); return; }
        else if (m == 2 && t.mode != 2) { t.mode = 2; t.inst = 0; }
        else if (m == 1 && t.mode == 2)
        {
            t.mode = 1; t.track = (int8_t)getInt(kDrumTrack);
            t.inst = (int16_t)std::max(0, std::min(127, row().note - getInt(kPadNote)));
        }
        markRow(selRow_); savedDirty_ = true; rowsDirty_ = true;
        assignStatus();
        listsNotify();
    }
    // 2026-11-28 round 3: the Q-Link scroll knobs, REV / CC, the assign panel (audio thread)
    bool asInit_ = false;
    // ---- the PARAM list search (user 2026-12-16; common/search_kbd.h) -------------------------------------------
    void searchText()   // the text changed (audio thread): copy it for the worker and the texts; the list goes to the top
    {
        { std::lock_guard<std::mutex> l(asMutex_); asSearch_ = kbd_.text; ++searchGen_; }   // capacity reserved: no allocation
        setDisp(kSrEmpty, kbd_.text.empty() ? 1.0f : 0.0f);
        textNotify(kSrText);
        prScroll_.store(0);
        listsNotify();
        wake_.post();
    }
    void searchInit()   // after a load / reset: the keyboard closed, no text (the saved Search parameters are not kept)
    {
        kbd_.reset();
        kbd_.lastX = getNormalised(kKbdX); kbd_.lastY = getNormalised(kKbdY);   // a saved pad position is not a touch (as lastSeen_ for the lists)
        echo(kSrOpen, 0); echo(kSrEmpty, 1); echo(kKbdDig, 0); echo(kKbdLit, 0); echo(kSrNoMatch, 0);
        for (int i : {(int)kSrEmpty, (int)kKbdDig, (int)kKbdLit, (int)kSrNoMatch}) computed_[i] = getNormalised(i);   // setDisp's cache in step (else a later change can be skipped)
        prNoMatch_.store(false);
        { std::lock_guard<std::mutex> l(asMutex_); if (!asSearch_.empty()) { asSearch_.clear(); ++searchGen_; } }
    }
    void searchReset()   // the panel closed: the search is forgotten
    {
        const bool had = !kbd_.text.empty();
        kbd_.reset();
        echo(kSrOpen, 0);
        setDisp(kKbdLit, 0);
        setDisp(kKbdDig, 0);
        if (had) searchText();
    }
    void searchPass()
    {
        lastSeen_[kSrOpen] = getNormalised(kSrOpen);   // the field and DONE toggle it; nothing else to do
        bool lit = false;
        const size_t n0 = kbd_.text.size();   // every key that changes the text changes its length
        const bool ch = kbd_.touch(getNormalised(kKbdX), getNormalised(kKbdY), &lit);
        if (lit) setDisp(kKbdLit, param(kKbdLit).toNormalised((float)(kbd_.lit + 1)));
        if (ch) setDisp(kKbdDig, kbd_.digits ? 1.0f : 0.0f);
        if (kbd_.text.size() != n0) searchText();
        setDisp(kSrNoMatch, prNoMatch_.load() ? 1.0f : 0.0f);
        if (getNormalised(kAsLayer) != lastSeen_[kAsLayer]) { lastSeen_[kAsLayer] = getNormalised(kAsLayer); layerEdit(); }
    }
    void panelPass()
    {
        searchPass();
        if (popGenA_.load() != popGenSeen_) { popGenSeen_ = popGenA_.load(); browseSync(); }
        if (!asInit_)   // the CHANCE ASSIGN sub-page edits REV / CC; the panel starts closed
        {
            asInit_ = true;
            echo(kAsOpen, 0);
            echo(kAsSlot, (float)(12 + choiceAt(kAsOp)));
            echoAssign();
        }
        {   // user 2026-11-28: the assigned slots (amber ASSIGN, the pad marks)
            auto& w = row();
            (void)w;
            for (int k = 0; k < 8; ++k) setDisp(kLockOn0 + k, slotTgt(selRow_, 4 + k).on() ? 1.0f : 0.0f);
            const int ls = choiceAt(kLaneSel);
            setDisp(kLaneOn, ls > 0 && slotTgt(selRow_, ls - 1).on() ? 1.0f : 0.0f);
            for (int k = 0; k < 4; ++k) setDisp(kLaneMark0 + k, slotTgt(selRow_, k).on() ? 1.0f : 0.0f);
            for (int k = 0; k < 2; ++k) setDisp(kOpMark0 + k, slotTgt(selRow_, 12 + k).on() ? 1.0f : 0.0f);
            if (ls != lastLaneSel_) { lastLaneSel_ = ls; textNotify(kLaneName); }
        }
        // the PARAM and TRACK list Q-Links: one row per click; Param Page one page (the shown rows) per click
        if (const int n = knobTurn(trK_, kTrQS)) scrollList(false, n);
        if (const int n = knobTurn(prK_, kPrQS)) scrollList(true, n);
        if (const int n = knobTurn(pgK_, kPrPage)) scrollList(true, n * kPrRows);
        for (int i = kTrQS; i < kLockName0; ++i)
        {
            if (i == kAsTitle || i == kAsHint || i == kTrQS || i == kPrQS) continue;
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            if (i == kAsOp) { echo(kAsSlot, (float)(12 + choiceAt(kAsOp))); echoAssign(); }
            else if (i == kAsOpen)
            {
                if (choiceAt(kAsOpen) == 0) { asMxPinned_ = false; echo(kAsSlot, (float)(12 + choiceAt(kAsOp))); echoAssign(); searchReset(); }   // user 2026-12-16: closing forgets the search
                textNotify(kAsTitle); textNotify(kAsHint);
            }
            else if (v >= 0.5f)   // Lane Assign, Lock Assign 1-8
            {
                echo(i, 0);
                int slot;
                if (i == kLaneAs) { const int ls = choiceAt(kLaneSel); if (ls <= 0) continue; slot = ls - 1; }
                else slot = 4 + (i - kLockAs0);
                echo(kAsSlot, (float)slot);
                asMxPinned_ = false;
                asMx_ = mxFind(selRow_, slot, false);   // MATRIX: the slot's row; a pick or LEARN makes it if missing
                if (asMx_ >= 0) asMxPinned_ = true;
                echoAssign();
                echo(kAsOpen, 1);
                searchReset();   // user 2026-12-16: a panel opens with an empty search
                textNotify(kAsTitle); textNotify(kAsHint);
            }
        }
    }
    // the old pick buttons and UP / DOWN (2026-11-28: not on the page any more; they do nothing)

    void echoAssign()
    {
        const Target t = asTgt(false);
        echo(kAsMode, (float)t.mode);
        if (t.on())
        {
            if (t.mode == 1) echo(kAsTrack, (float)std::max(1, keys_.trackOf(t.track)));   // review PB-15
            echo(kAsTarget, (float)(t.mode == 2 ? 0 : targetKnobOf(t.inst)));
            echo(kAsLayer, (float)layerStepOf(t));   // user 2026-12-16
            asPickId_ = t.id;
            int pos = 0;
            { std::lock_guard<std::mutex> l(asMutex_); for (int k2 = 0; k2 < (int)prList_.size(); ++k2) if (prList_[k2].id == t.id) { pos = k2; break; } }
            echo(kAsParam, (float)pos);
        }
        syncTarget();
        { std::lock_guard<std::mutex> l(asMutex_); asTargetKnob_ = getInt(kAsTarget); asTrackKnob_ = getInt(kAsTrack); asLayerKnob_ = getInt(kAsLayer); }
        listsNotify();
        assignStatus();
    }
    // the slot's target from the Mode, Track, Target and Param knobs
    void applyAssign()
    {
        const int mode = choiceAt(kAsMode);
        const int inst = mode == 0 ? 0 : pickInst();
        if (inst < 0) return;   // the insert has no effect any more
        Target& t = asTgt(mode != 0);   // MATRIX: a pick makes the slot's row if missing; [none] makes nothing
        if (mode == 0) { t = Target(); mxFreeIfBare(); }
        else
        {
            t.mode = (uint8_t)mode;
            t.track = (int8_t)(mode == 2 ? getInt(kAsTrack) : keys_.keyFast(getInt(kAsTrack)));   // review PB-15: a key
            t.inst = (int16_t)(mode == 2 ? 0 : inst);
            t.id = (int16_t)asPickId_;   // user 2026-12-16: the picked entry's id (a layer parameter, All Layers too)
        }
        { std::lock_guard<std::mutex> l(asMutex_); asTargetKnob_ = getInt(kAsTarget); asTrackKnob_ = getInt(kAsTrack); asLayerKnob_ = getInt(kAsLayer); }
        listsNotify();
        markRow(selRow_); savedDirty_ = true; rowsDirty_ = true;
        assignStatus();
    }
    void assignStatus()
    {
        const Target t = asTgt(false);
        asMxShown_.store(asMx_);
        sigOn_.store(t.on()); sigMode_.store(t.mode); sigInst_.store(t.inst); sigId_.store(t.id);
        sigTrack_.store(t.mode == 2 ? getInt(kDrumTrack) : keys_.trackOf(t.track));
        sigGen_.fetch_add(1);
        textNotify(kAsTitle); textNotify(kAsHint);
        // the status: ASSIGN cannot make a row when the MATRIX is full (user 2026-12-17); the texts are built on the worker
        const uint8_t kind = !pb_ ? 0 : asArmed_.load() ? 1 : (asMx_ < 0 && mxFull()) ? 2 : !t.on() ? 3 : 4;
        postAsReq(t, kind);
    }
    // LEARN result from the worker thread (audio thread)
    void takeLearn()
    {
        if (!learnReady_.load(std::memory_order_acquire)) return;
        learnReady_.store(false);
        const int tr = learnTrack_.load(), in = learnInst_.load(), id = learnId_.load();
        Target& t = asTgt(true);
        if (t.mode == 2 && in >= 0 && in < 128) t.id = (int16_t)id;   // row pad: only the parameter
        else { t.mode = 1; t.track = (int8_t)keys_.keyFast(tr); t.inst = (int16_t)in; t.id = (int16_t)id; }   // review PB-15: a key
        markRow(selRow_); savedDirty_ = true; rowsDirty_ = true;
        echo(kAsLearn, 0);
        echoAssign();
    }

    // keep the selected hit on screen
    void keepVisible()
    {
        Hit* h = selHit();
        if (!h) return;
        setPage((int)std::floor((h->st + kEps) / zoom()));
    }
    // 1.1: the view shows whole pages of Steps/Page steps, up to the longest row
    int pages() const { return std::max(1, (maxSteps() + (int)zoom() - 1) / (int)zoom()); }
    void setPage(int pg)
    {
        pg = std::max(0, std::min(pages() - 1, pg));
        const int vs = pg * (int)zoom();
        if (vs != viewStart_) { viewStart_ = vs; viewDirty_ = true; }
        echo(kViewStart, (float)(pg + 1));
    }
    int page() const { return viewStart_ / std::max(1, (int)zoom()); }

    // move hit i of the selected row to start st (keeps the list sorted); returns its new index
    int moveHit(int r, int i, float st)   // hit i of row r to start st (keeps the row sorted); its new index
    {
        Row& s = rowOf(r);
        Hit moved = s.hits[i];
        moved.st = st;
        s.remove(i);
        return s.insert(moved);
    }
    // move the selected hit to row r (same start; length clipped to that row); false if it does not fit
    // COPY takes the edited sequence (all its data), one touch. PASTE and CLEAR are modes (user 2026-12-15): a touch
    // switches one on (lit) and the other off, another touch ends it; while one is on, a bit button puts the copy / a
    // new sequence into its bit without a switch (bitButton).
    void seqButton(int i, bool on)
    {
        if (i == kSeqCopy)
        {
            if (!on) return;
            if (g_clipMutex.try_lock()) { g_clip = ed(); g_clipHas = true; g_clipMutex.unlock(); }
            echo(kSeqCopy, 0);
            return;
        }
        if (on) echo(i == kSeqPaste ? kSeqClear : kSeqPaste, 0);
    }
    // a bit button: in PASTE / CLEAR mode the bit gets the copy / a new sequence (no switch, the playback goes on);
    // otherwise it selects the bit as the Bit knob does (edited at once, playing from the next bar line)
    void bitButton(int k)
    {
        if (getBool(kSeqPaste)) { pasteTo_ = k; doPaste(); }
        else if (getBool(kSeqClear)) { putSeq(k, kEmptySeq); flash(k, false); }   // review PS-3 / SS-3: no stack copy
        else selectSequence(k);
    }
    void doPaste()
    {
        if (!g_clipMutex.try_lock()) return;   // another instance is copying: try again in the next block
        const int k = pasteTo_;
        pasteTo_ = -1;
        if (!g_clipHas || k < 0 || k >= kSeqs) { g_clipMutex.unlock(); return; }
        putSeq(k, g_clip);   // review PS-3 / SS-3: straight into the model (a Sequence copy on the stack was 20-82 kB)
        g_clipMutex.unlock();
        flash(k, true);
    }
    // the tapped tile flashes (user 2026-12-16): lime after a paste, red after a clear, for 1 s
    void flash(int k, bool paste) { echo(kBitFlash, (float)(paste ? k + 1 : k + 1 + kSeqs)); bitFlashMs_ = msNow(); }
    // bit k gets new data: the edited bit as a paste did before (selection and UNDO end); the playing bit sounds
    // at once; any other bit only keeps the data (and is saved with the project)
    void putSeq(int k, const Sequence& c)
    {
        model_->seqs[k] = c;
        savedSeqs_ |= 1u << k;
        if (k == edSeq_) afterSeqChange();
        else if (k == engSeq_)
            for (int r = 0; r < kRows; ++r) buildTables(model_->seqs[engSeq_].rows[r], tab(tIdx_, r), model_->seqs[engSeq_].maxSteps);
    }
    // direct-params: the SEND buttons of 1.3 (MIDI Learn helpers) do nothing; the parameters stay for old projects
    void afterSeqChange()
    {
        clearSel();   // selection phase: a sequence paste or clear ends the selection and the UNDO history
        dropUndo();
        for (int r = 0; r < kRows; ++r) markRow(r);
        sel_ = -1;
        echoRow();
        echoHit();
        setPage(page());
        savedDirty_ = true;
        viewDirty_ = true;
    }

    // 1.2: the < > step buttons. Each stops at the ends. Move and Row skip places where the hit does not fit
    // and go to the next free one in that direction.
    void stepButton(int i)
    {
        Row& s = hrow();
        Hit* h = selHit();
        const int dir = (i == kHitNext || i == kRowNext || i == kMoveNext || i == kLenNext || i == kSelRowNext) ? 1 : -1;
        switch (i)
        {
            case kHitPrev: case kHitNext:
                stepHit(dir);
                break;
            case kRowPrev: case kRowNext:
                if (!h) break;
                if (group()) { onEdit(kHitRow, (float)(refRow_ + 1 + dir)); break; }   // selection phase: the group, one row
                for (int r = refRow_ + dir; r >= 0 && r < kRows; r += dir)
                    if (moveToRow(r, h->st)) { echoRow(); echoHit(); preview(); break; }
                break;
            case kMovePrev: case kMoveNext:
            {
                if (!h) break;
                const float q = snapQ();
                const float nd = h->nd / 96.0f;
                const long b = std::lround((h->st - nd) / q);
                if (group()) { onEdit(kMove, (float)(b + dir)); break; }   // selection phase: the group, one snap step
                for (long c = b + dir; ; c += dir)
                {
                    const float st = c * q + nd;
                    if (st < -kEps || st + h->len > s.steps + kEps) break;   // the row start or end
                    if (s.fits(std::max(0.0f, st), h->len, sel_)) { onEdit(kMove, (float)c); break; }
                }
                break;
            }
            case kLenPrev: case kLenNext:
                if (h) onEdit(kLen, (float)(std::max(1L, std::lround(h->len / snapQ())) + dir));
                break;
            case kSelRowPrev: case kSelRowNext:   // 1.3: RATE and LOCK: select the row (stops at rows 1 and 16)
                selectRow(selRow_ + dir); keepVisible();
                break;
            default: break;
        }
    }

    // hit fi of row fr to row r (same start; length clipped to that row); the new index, -1 if it does not fit
    int hitToRow(int fr, int fi, int r, float st)
    {
        if (r == fr) return -1;
        Row& from = rowOf(fr);
        if (fi < 0 || fi >= from.count) return -1;
        Row& to = rowOf(r);
        if (st >= to.steps - kEps) return -1;
        const float len = std::min(from.hits[fi].len, to.steps - st);
        if (len < kMinLen || !to.fits(st, len, -1) || to.full()) return -1;   // kept hits count too
        Hit moved = from.hits[fi];
        moved.st = st; moved.len = len;
        from.remove(fi);
        markRow(fr);
        const int idx = to.insert(moved);
        markRow(r);
        return idx;
    }
    // the one selected hit to row r; Sel Row follows it
    bool moveToRow(int r, float st)
    {
        if (!selHit() || hitToRow(refRow_, sel_, r, st) < 0) return false;
        refresh();
        return true;
    }
    // 12d: the Hit knob and Hit < >: the next / previous hit alone, from the first selected; with nothing selected, or
    // with Sel Row set by hand to another row (user): > the first hit of Sel Row, < the last one
    void stepHit(int dir)
    {
        if (selHit() && refRow_ == selRow_) { selectAlone(refRow_, std::max(0, std::min(hrow().count - 1, sel_ + dir))); keepVisible(); return; }
        const int c = row().count;
        if (c > 0) { selectAlone(selRow_, dir > 0 ? 0 : c - 1); keepVisible(); }
    }

    static bool isHitKnob(int i)
    {
        return i == kHitRow || i == kMove || i == kLen || i == kNudge || i == kVel || i == kRatch || i == kFade || i == kDuty;
    }
    // 12d: the controls that show the first selected hit ("-" when nothing is selected)
    static bool isHitControl(int i)
    {
        return isHitKnob(i) || i == kHitSel || (i >= kLane0 && i < kPool0) || (i >= kLock0 && i < kLock0 + 4) || (i >= kLock4 && i < kLock4 + 4);
    }
    // edits that UNDO records too (user, during the build): chance and lock edits of hits (merged per knob like the hit
    // knobs), DELETE, Clear Note and Clear All (one step each)
    static bool isUndoEdit(int i)
    {
        return isHitKnob(i) || (i >= kLane0 && i < kPool0) || (i >= kLock0 && i < kLock0 + 4) || (i >= kLock4 && i < kLock4 + 4)
            || i == kLnValue || i == kDelete || i == kClearNote || i == kClearAll;   // review PAR-2: Lane Value (as scalaSeq)
    }
    static bool isViewEdit(int i)   // selecting and viewing: no edit (UNDO merging goes on)
    {
        return i == kHitSel || i == kViewStart || i == kZoom || i == kSnap || i == kFollow || i == kListOpen || i == kPagePrev
            || i == kPageNext || i == kHitPrev || i == kHitNext || i == kSelRow || i == kSelRowPrev || i == kSelRowNext
            || i == kLaneSel || i == kLnStep;   // review PAR-2 (as scalaSeq)
    }
    void onEdit(int i, float v)
    {
        if (i == kDelete || i == kClearNote || i == kClearAll) undoKnob_ = -1;   // one step per press
        if (isUndoEdit(i)) knobUndoBefore(i);
        else if (!isViewEdit(i)) undoKnob_ = -1;
        onEditInner(i, v);
        if (isUndoEdit(i)) knobUndoAfter();
        if (i == kDelete || i == kClearNote || i == kClearAll) { undoOpen_ = false; undoKnob_ = -1; }
    }
    bool group() { return selCount() > 1; }   // 12d: from 2 selected hits the group rules apply
    void onEditInner(int i, float v)
    {
        trustRestored_ = false;
        Row& s = row();     // the Sel Row settings
        Row& hs = hrow();   // the row of the first selected hit
        Hit* h = selHit();
        const int iv = (int)std::lround(v);
        const bool grp = isHitKnob(i) && h && group();   // selection phase: relative on every selected hit
        if (grp && i != kHitRow && i != kMove && i != kLen && i != kNudge)
        {
            if (i == kVel) { const float d = v / 100 - h->v; forSel([&](Hit& x, Row&, int) { x.v = std::max(0.0f, std::min(1.0f, x.v + d)); }, -1, -1); }
            if (i == kRatch) { const int d = iv - h->r; forSel([&](Hit& x, Row&, int) { x.r = (int8_t)std::max(1, std::min(8, x.r + d)); }, -1, -1); }
            if (i == kFade) { const int d = iv - h->fd; forSel([&](Hit& x, Row&, int) { x.fd = (int8_t)std::max(-50, std::min(50, x.fd + d)); }, -1, -1); }
            if (i == kDuty) { const float d = v - h->d; forSel([&](Hit& x, Row&, int) { x.d = std::max(0.05f, std::min(0.95f, x.d + d)); }, -1, -1); }
            echoHit();
            return;
        }
        if (grp)
        {
            const float q = snapQ();
            if (i == kHitRow)
            {
                const int dRow = std::max(0, std::min(kRows - 1, iv - 1)) - refRow_;
                if (dRow != 0 && groupFits(0, dRow, refRow_, sel_, refRow_, h->st)) { groupMove(0, dRow, false); preview(); }
            }
            else if (i == kMove)
            {
                const float st = std::max(0.0f, iv * q + h->nd / 96.0f);
                if (std::fabs(st - h->st) > kEps && groupFits(st - h->st, 0, refRow_, sel_, refRow_, h->st)) groupMove(st - h->st, 0, false);
                keepVisible();
            }
            else if (i == kLen)
            {
                const float len = std::max(kMinLen, std::min(iv * q, hs.maxLen(h->st, sel_)));
                if (std::fabs(len - h->len) > kEps) groupLen(len - h->len, -1, -1);
            }
            else if (i == kNudge)
            {
                const int d = std::max(-96, std::min(96, iv)) - h->nd;
                bool ok = d != 0;
                forSel([&](Hit& x, Row&, int) { if (x.nd + d < -96 || x.nd + d > 96) ok = false; }, -1, -1);
                if (ok && groupFits(d / 96.0f, 0, refRow_, sel_, refRow_, h->st))
                {
                    groupMove(d / 96.0f, 0, false);
                    forSel([&](Hit& x, Row&, int) { x.nd = (int16_t)(x.nd + d); }, -1, -1);
                }
            }
            echoRow();
            echoHit();
            return;
        }
        switch (i)
        {
            case kSequence: setEdSeq(std::max(0, std::min(kSeqs - 1, iv - 1))); break;
            case kSelRow: selectRow(iv - 1); keepVisible(); break;
            // direct-params: ASSIGN
            case kAsSlot: echoAssign(); break;
            case kAsPopulate:   // user 2026-11-29: fetch the track texts and plugin parameter names now
                if (iv && pb_) { populateReq_.store(true); wake_.post(); }
                echo(kAsPopulate, 0);
                break;
            case kAsTrack: targetForTrack(iv); browseSync(); break;   // user 2026-11-28: browse only
            case kAsTarget: browseSync(); break;   // user 2026-12-16: keygroups as pads; LAYER moves a slot's layer
            case kAsParam: browseSync(); break;
            case kAsMode: applyMode(iv); break;
            case kAsLearn:
                if (iv && pb_) { asArmed_.store(true); wake_.post(); }
                else { asArmed_.store(false); echo(kAsLearn, 0); }
                assignStatus();
                break;
            case kAsAll:
                if (iv)
                {
                    // MATRIX (user 2026-12-17): ALL ROWS = the row's source becomes the All rows source of the slot
                    const int k = choiceAt(kAsSlot);
                    asMxFollow();
                    if (asMx_ >= 0 && mxIsRowSrc(ed().mx.c[asMx_].src)) ed().mx.c[asMx_].src = (uint8_t)mxSrcAll(mxSlotOf(ed().mx.c[asMx_].src));
                    else if (asMx_ < 0) { const int j = mxFind(selRow_, k, true); if (j >= 0) ed().mx.c[j].src = (uint8_t)mxSrcAll(k); }
                    for (int r = 0; r < kRows; ++r) markRow(r);
                    savedDirty_ = true; rowsDirty_ = true;
                    echo(kAsAll, 0);
                    assignStatus();
                }
                break;
            case kHitRow:
                if (h && iv - 1 != refRow_ && moveToRow(std::max(0, std::min(kRows - 1, iv - 1)), h->st)) { echoRow(); echoHit(); preview(); }
                else if (h) echo(kHitRow, (float)(refRow_ + 1));   // it does not fit there
                break;
            case kRNote: s.note = std::max(0, std::min(127, iv)); viewDirty_ = true; savedDirty_ = true; break;
            case kRVel: s.vel = std::max(0.0f, std::min(100.0f, v)); savedDirty_ = true; break;
            // choices: the parameter is written back on the exact choice, so it always equals the row's value
            case kRRate: s.rate = std::max(0, std::min(kNumRates - 1, iv)); echo(kRRate, (float)s.rate); savedDirty_ = true; break;
            case kRDir: s.dir = std::max(0, std::min(2, iv)); echo(kRDir, (float)s.dir); savedDirty_ = true; break;
            case kCCRest: s.ccRest = std::max(0, std::min(127, iv)); s.ccRestV = valOf127(s.ccRest); markRow(selRow_); savedDirty_ = true; break;   // direct-params: the CC op's rest value
            case kRSteps:
            {
                // 2026-11-22 (user): a Range End at the last step follows Steps (16 -> 1 -> 16 gives 16 again);
                // a Range End inside the steps stays, and is clipped only when Steps goes below it
                const bool endAtLast = s.rEnd >= s.steps - 1;
                // 2026-11-22 (user): hits outside the new Steps are kept, not deleted (common/kept_hits.h)
                s.setSteps(std::max(1, std::min(kMaxSteps, iv)), keptScratch_);
                for (int k = s.count; k < s.count + s.kept; ++k) { if (isSel(s.hits[k])) selChanged_ = true; setSel(s.hits[k], false); }   // selection phase: kept hits are not selected
                if (endAtLast) s.rEnd = s.steps - 1;
            }
                refresh();
                echo(kRStart, s.rStart + 1); echo(kREnd, s.rEnd + 1);
                markRow(selRow_); echoHit();
                break;
            case kRStart: s.rStart = std::max(0, std::min(s.steps - 1, iv - 1)); s.rEnd = std::max(s.rEnd, s.rStart);
                echo(kREnd, s.rEnd + 1); markRow(selRow_); break;
            case kREnd: s.rEnd = std::max(0, std::min(s.steps - 1, iv - 1)); s.rStart = std::min(s.rStart, s.rEnd);
                echo(kRStart, s.rStart + 1); markRow(selRow_); break;
            case kRSwing: s.swing = std::max(50.0f, std::min(75.0f, v)); markRow(selRow_); break;
            case kSnap: echoHit(); break;
            case kPadNote:
                if (!padNoteOk(iv)) { const int nv = iv > padNote_ ? kPadHighMin : kPadLowMax; echo(kPadNote, (float)nv); padNote_ = nv; }
                else padNote_ = iv;
                viewDirty_ = true;
                break;
            case kOutCh: flushOutput(); break;   // notes on the old channel end
            case kGroup: case kStepEntry: viewDirty_ = true; break;
            case kZoom: setPage(viewStart_ / (int)zoom()); keepVisible(); viewDirty_ = true; break;
            case kHitSel:
            {   // 12d: the hit there alone; nothing selected (or Sel Row by hand elsewhere): up = first, down = last
                const int prev = hitSelPrev_;
                hitSelPrev_ = iv;
                if (h && refRow_ == selRow_) { if (iv - 1 != sel_) { selectAlone(refRow_, std::max(0, std::min(hs.count - 1, iv - 1))); keepVisible(); } else echoHit(); }
                else if (iv != prev) stepHit(iv > prev ? 1 : -1);
                break;
            }
            case kMove:
                if (h)
                {
                    // 1.1: the Move position is on a snap line; Nudge stays as it is
                    const float q = snapQ();
                    const float st = std::max(0.0f, std::min((float)hs.steps - h->len, iv * q + h->nd / 96.0f));   // end stops at the row end
                    if (std::fabs(st - h->st) > kEps && hs.fits(st, h->len, sel_)) { sel_ = moveHit(refRow_, sel_, st); markRow(refRow_); }
                    echoHit();
                    keepVisible();
                }
                break;
            case kLen:
                if (h)
                {
                    const float q = snapQ();
                    const float len = std::max(kMinLen, std::min(iv * q, hs.maxLen(h->st, sel_)));
                    if (std::fabs(len - h->len) > kEps) { h->len = len; markRow(refRow_); }
                    echo(kLen, (float)std::max(1L, std::lround(h->len / q)));
                }
                break;
            case kNudge:
                if (h)
                {
                    // 1.1: -96..96 (one step either way) from the hit's Move position, whatever Snap is
                    const float base = h->st - h->nd / 96.0f;
                    const int nd = std::max(-96, std::min(96, iv));
                    const float st = base + nd / 96.0f;
                    if (st >= -kEps && st + h->len <= hs.steps + kEps && hs.fits(std::max(0.0f, st), h->len, sel_))
                    {
                        if (std::fabs(st - h->st) > kEps) sel_ = moveHit(refRow_, sel_, std::max(0.0f, st));
                        hrow().hits[sel_].nd = (int16_t)nd;
                        markRow(refRow_);
                    }
                    echo(kNudge, (float)hrow().hits[sel_].nd);
                }
                break;
            case kViewStart: setPage(iv - 1); break;
            case kPagePrev: case kPageNext:
                if (v >= 0.5f) { setPage(page() + (i == kPageNext ? 1 : -1)); echo(i, 0); }
                break;
            case kFollow: case kListOpen: break;
            // 2026-11-25 (user): the edited sequence's Max Steps (every row plays again from new tables), Restart
            case kMaxSt:
                ed().maxSteps = std::max(1, std::min(kMaxSteps, iv));
                if (tCap_.exchange(ed().maxSteps) != ed().maxSteps) textNotify(kRSteps);
                for (int r = 0; r < kRows; ++r) markRow(r);
                savedDirty_ = true; viewDirty_ = true;
                break;
            case kRestart: ed().restart = v >= 0.5f; savedDirty_ = true; break;
            case kRestartRate: ed().restartRate = std::max(0, std::min(kNumRates - 1, iv)); echo(kRestartRate, (float)ed().restartRate); savedDirty_ = true; break;
            // 1.3: rate mode of the selected row
            case kRMode: s.mode = std::max(0, std::min(1, iv)); echo(kRMode, (float)s.mode); savedDirty_ = true; break;
            case kRRatio: s.ratio = std::max(0, std::min(kNumRatios - 1, iv)); echo(kRRatio, (float)s.ratio); savedDirty_ = true; textNotify(kRFine); break;
            case kRFine: s.fine = std::max(-10, std::min(10, iv)); savedDirty_ = true; textNotify(kRFine); break;
            // 1.3: locks of the selected hit, lock CCs of the selected row
            case kLock0: case kLock0 + 1: case kLock0 + 2: case kLock0 + 3:
            case kLock4: case kLock4 + 1: case kLock4 + 2: case kLock4 + 3:
            {
                const int k = i < kLock4 ? i - kLock0 : 4 + (i - kLock4);
                if (h)
                {
                    h->lock[k] = (int16_t)std::max(-1, std::min(kValMax, iv)); markRow(refRow_);
                    if (group()) { const int16_t lv = h->lock[k]; forSel([&](Hit& x, Row&, int) { x.lock[k] = lv; }, refRow_, sel_); }   // user: all selected
                }
                break;
            }
            // 1.3: LANE
            case kLaneSel: echo(kLaneSel, (float)choiceAt(kLaneSel)); echoLane(); echoLaneKnobs(); viewDirty_ = true; break;
            // 2026-11-24: LANE drawing knobs
            case kLnStep:
            {
                const int ls = choiceAt(kLaneSel);
                if (ls > 0) lnCur_[selRow_][ls - 1] = std::max(0, std::min((int)row().lane[ls - 1].steps - 1, iv - 1));
                else if (s.count > 0) { selectAlone(selRow_, std::max(0, std::min(s.count - 1, iv - 1))); keepVisible(); }   // 12d: alone
                echoLaneKnobs();
                break;
            }
            case kLnValue:
            {
                const int ls = choiceAt(kLaneSel);
                if (ls > 0) { row().lane[ls - 1].val[lnCur_[selRow_][ls - 1]] = (uint16_t)std::max(0, std::min(kValMax, iv)); savedDirty_ = true; }
                else if (h)   // 12d: every selected hit by the same amount
                {
                    const float d = std::max(0.01f, std::min(1.0f, iv / (float)kValMax)) - h->v;
                    forSel([&](Hit& x, Row&, int) { x.v = std::max(0.01f, std::min(1.0f, x.v + d)); }, -1, -1);
                    echo(kVel, h->v * 100);
                }
                echoLaneKnobs();
                break;
            }
            case kLnSteps: case kLnRate: case kLnMode: case kLnRatio: case kLnFine: case kLnDir: case kLnRest:
            {
                const int ls = choiceAt(kLaneSel);
                if (ls <= 0) break;   // VEL has no settings
                ParamLane& L = s.lane[ls - 1];
                switch (i)
                {
                    case kLnSteps: L.steps = (uint8_t)std::max(1, std::min(kMaxSteps, iv)); viewDirty_ = true; break;
                    case kLnRate: L.rate = (uint8_t)std::max(0, std::min(kNumRates - 1, iv)); break;
                    case kLnMode: L.mode = (uint8_t)std::max(0, std::min(1, iv)); break;
                    case kLnRatio: L.ratio = (uint8_t)std::max(0, std::min(kNumRatios - 1, iv)); textNotify(kLnFine); break;
                    case kLnFine: L.fine = (int8_t)std::max(-10, std::min(10, iv)); textNotify(kLnFine); break;
                    case kLnDir: L.dir = (uint8_t)std::max(0, std::min(2, iv)); break;
                    case kLnRest: L.rest = (uint16_t)std::max(0, std::min(kValMax, iv)); break;
                }
                savedDirty_ = true;
                break;
            }
            case kHitPrev: case kHitNext: case kRowPrev: case kRowNext:
            case kMovePrev: case kMoveNext: case kLenPrev: case kLenNext: case kSelRowPrev: case kSelRowNext:
                if (v >= 0.5f) { stepButton(i); echo(i, 0); }
                break;
            case kVel: if (h) { h->v = v / 100; markRow(refRow_); } break;
            case kRatch: if (h) { h->r = (int8_t)iv; markRow(refRow_); } break;
            case kFade: if (h) { h->fd = (int8_t)iv; markRow(refRow_); } break;
            case kDuty: if (h) { h->d = v; markRow(refRow_); } break;
            case kCursor: cursor_ = std::max(0.0f, std::min((float)maxSteps() - snapQ(), snapTo(v))); viewDirty_ = true; break;
            case kClearNote:
                if (v >= 0.5f)
                {
                    if (h)
                    {
                        if (group()) forSel([&](Hit& x, Row&, int) { for (Cell& c : x.ch) clearCell(c); }, -1, -1);   // user: all selected
                        else for (Cell& c : h->ch) clearCell(c);
                        markRow(refRow_);
                    }
                    echo(kClearNote, 0);
                    echoHit();
                }
                break;
            case kClearAll:
                if (v >= 0.5f) { clearArmed_ = true; clearArmMs_ = msNow(); }   // armed: the switch stays lit
                else if (clearArmed_)
                {
                    clearArmed_ = false;   // second touch within 3 s: clear every chance op of the sequence
                    for (int r = 0; r < kRows; ++r)
                    {
                        Row& w = rowOf(r);
                        for (int k = 0; k < w.count; ++k) for (Cell& c : w.hits[k].ch) clearCell(c);   // keeps the selection
                        markRow(r);
                    }
                    echoHit();
                }
                break;
            case kDelete:
                if (v >= 0.5f) { deleteSelected(); echo(kDelete, 0); }
                break;
            default:
                if (i >= kLane0 && i < kPool0 && h)
                {
                    const int l = (i - kLane0) / 4, f = (i - kLane0) % 4;
                    Cell& c = h->ch[l];
                    if (f == 0)
                    {
                        c.op = (uint8_t)opOfChoice(iv);
                        c.amt = (uint8_t)opInfo(c.op).def;
                        laneOp_[l].store(c.op);
                        echo(kLane0 + l * 4 + 3, c.amt);
                    }
                    else if (f == 1) c.prob = v / 100;
                    else if (f == 2) c.ptn = (uint8_t)std::max(0, std::min(kNumPtns - 1, iv));
                    else
                    {
                        const OpInfo& o = opInfo(c.op);
                        const bool poolZero = c.op == O_SNDRP || c.op == O_SNDRM || c.op == O_SNDR;
                        const int lo = poolZero ? 0 : o.lo;
                        const int a = std::max(lo, std::min(o.hi, iv));
                        c.amt = (uint8_t)a;
                        if (a != iv) echo(i, a);
                    }
                    if (group()) { const Cell src = c; forSel([&](Hit& x, Row&, int) { copyCell(x.ch[l], src); }, refRow_, sel_); }   // user: the lane on all selected
                    markRow(refRow_);
                }
                else if (i >= kPool0 && i < kPool0 + kRows)
                {
                    model_->pool[i - kPool0] = v >= 0.5f;
                    pool_.set(model_->pool);
                    savedDirty_ = true;
                }
                break;
        }
    }

    void deleteSelected()   // 12d: every selected hit (the UNDO step is opened by onEdit)
    {
        for (int r = 0; r < kRows; ++r)
        {
            Row& w = rowOf(r);
            bool any = false;
            for (int i = w.count - 1; i >= 0; --i) if (isSel(w.hits[i])) { w.remove(i); any = true; selChanged_ = true; }
            if (any) markRow(r);
        }
        savedDirty_ = true;
        syncRef();
    }

    // a short preview of the selected hit's row (touch and knob edits)
    void preview(int r = -1, int i = -1)   // the reference hit, or hit i of row r
    {
        if (r < 0) { r = refRow_; i = sel_; }
        const Row& w = rowOf(r);
        if (i < 0 || i >= w.count) return;
        const uint8_t ch = (uint8_t)(std::max(1, std::min(16, getInt(kOutCh))) - 1);
        if (previewNote_ >= 0) sendNow((uint8_t)(0x80 | ch), (uint8_t)previewNote_, 0);
        previewNote_ = w.note;
        sendNow((uint8_t)(0x90 | ch), (uint8_t)previewNote_, (uint8_t)velByte(w.hits[i].v * w.vel / 100.0f));
        previewOffMs_ = msNow() + 200;
        previewSent_ = true;
    }

    struct HitList { int count = 0, kept = 0, steps = kMaxSteps; Hit hits[kMaxHits]; };
    struct UndoSnap { HitList rows[kRows]; };
    struct GHit { int r = 0; Hit h; };
    // ===== audio thread: selection, UNDO, group edits (selection phase, user 2026-12-05) ===========
    int tool() const { return choiceAt(kTool); }
    int selCount()
    {
        int n = 0;
        for (int r = 0; r < kRows; ++r) { const Row& w = rowOf(r); for (int i = 0; i < w.count; ++i) n += isSel(w.hits[i]) ? 1 : 0; }
        return n;
    }
    int hitCount() { int n = 0; for (int r = 0; r < kRows; ++r) n += rowOf(r).count; return n; }
    static void clearSelIn(Sequence& q)
    {
        for (Row& w : q.rows) for (int i = 0; i < w.count + w.kept; ++i) setSel(w.hits[i], false);
    }
    void clearSel() { clearSelIn(ed()); selChanged_ = true; viewDirty_ = true; }
    void selectAll() { for (int r = 0; r < kRows; ++r) { Row& w = rowOf(r); for (int i = 0; i < w.count; ++i) setSel(w.hits[i], true); } selChanged_ = true; viewDirty_ = true; }
    // UNDO: one step = the hit lists of the edited sequence before an edit. beginUndo() copies them into the open
    // step; endUndo() keeps it only when the hits changed (the selection flag does not count).
    static bool hitEq(const Hit& a, const Hit& b)
    {
        return std::fabs(a.st - b.st) < kEps && std::fabs(a.len - b.len) < kEps && Row::sameButLen(a, b);
    }
    void snapInto(UndoSnap& u)
    {
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = rowOf(r);
            HitList& L = u.rows[r];
            L.count = w.count; L.kept = w.kept; L.steps = w.steps;
            std::memcpy(L.hits, w.hits, sizeof(Hit) * (size_t)(w.count + w.kept));
        }
    }
    void beginUndo() { snapInto(undo_[kUndo]); undoOpen_ = true; }
    bool undoChanged()
    {
        const UndoSnap& u = undo_[kUndo];
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = rowOf(r);
            const HitList& L = u.rows[r];
            if (L.count != w.count || L.kept != w.kept) return true;
            for (int i = 0; i < w.count + w.kept; ++i) if (!hitEq(L.hits[i], w.hits[i])) return true;
        }
        return false;
    }
    void endUndo()
    {
        if (!undoOpen_ || !undoChanged()) return;
        undoOpen_ = false;
        undoTop_ = (undoTop_ + 1) % kUndo;
        undo_[undoTop_] = undo_[kUndo];
        undoN_ = std::min(kUndo, undoN_ + 1);
    }
    void dropUndo() { undoN_ = 0; undoOpen_ = false; undoKnob_ = -1; }
    void restoreSnap(const UndoSnap& u)
    {
        int before[kRows];
        for (int r = 0; r < kRows; ++r) { before[r] = 0; const Row& w = rowOf(r); for (int i = 0; i < w.count; ++i) before[r] += isSel(w.hits[i]) ? 1 : 0; }
        for (int r = 0; r < kRows; ++r)
        {
            Row& w = rowOf(r);
            const HitList& L = u.rows[r];
            // the hits at full length (with the Steps of the snapshot), split again for the current Steps: Steps may
            // have changed since (it is not an UNDO step), and no active hit may lie outside Steps
            const int n = keephits::logical(L.hits, L.count, L.kept, L.steps, kMinLen, kEps, Row::sameButLen, keptScratch_);
            w.fromList(keptScratch_, n);
            markRow(r);
        }
        for (int r = 0; r < kRows; ++r)   // the selected hits changed (not only moved): Sel Row follows
        {
            int n = 0;
            const Row& w = rowOf(r);
            for (int i = 0; i < w.count; ++i) n += isSel(w.hits[i]) ? 1 : 0;
            if (n != before[r]) selChanged_ = true;
        }
        savedDirty_ = true;
        syncRef();   // 12d: the selection as it was before the step
    }
    void doUndo()
    {
        undoOpen_ = false; undoKnob_ = -1;
        if (undoN_ <= 0) return;
        restoreSnap(undo_[undoTop_]);
        undoTop_ = (undoTop_ + kUndo - 1) % kUndo;
        --undoN_;
    }
    // a knob edit of hits: one UNDO step per knob, merged while the same knob keeps turning
    void knobUndoBefore(int i) { if (i != undoKnob_) { undoKnob_ = i; beginUndo(); } }
    void knobUndoAfter() { if (undoOpen_) endUndo(); }

    // the hits the header actions take: the selection (12d: nothing selected = nothing)
    int collect()
    {
        int n = 0;
        for (int r = 0; r < kRows; ++r) { const Row& w = rowOf(r); for (int i = 0; i < w.count; ++i) if (isSel(w.hits[i])) { gScratch_[n].r = r; gScratch_[n].h = w.hits[i]; ++n; } }
        return n;
    }
    // does the selection fit dSt steps later and dRow rows up? Only unselected hits are in the way (the selected
    // ones move together). Hit gi of row gr (the dragged hit) counts at (lr, lst), its place before the drag.
    bool groupFits(float dSt, int dRow, int gr, int gi, int lr, float lst)
    {
        int moved[kRows] = {}, in[kRows] = {};
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = rowOf(r);
            for (int i = 0; i < w.count; ++i)
            {
                if (!isSel(w.hits[i])) continue;
                const bool lead = r == gr && i == gi;
                const int fr = lead ? lr : r;
                const float st = (lead ? lst : w.hits[i].st) + dSt;
                const int tr = fr + dRow;
                if (tr < 0 || tr >= kRows) return false;
                const Row& t = rowOf(tr);
                const float len = w.hits[i].len;
                if (st < -kEps || st + len > t.steps + kEps) return false;
                for (int k = 0; k < t.count; ++k)
                {
                    const Hit& o = t.hits[k];
                    if (isSel(o)) continue;
                    if (st < o.st + o.len - kEps && o.st < st + len - kEps) return false;
                }
                ++moved[fr]; ++in[tr];
            }
        }
        for (int r = 0; r < kRows; ++r) if (rowOf(r).count + rowOf(r).kept - moved[r] + in[r] > kMaxHits) return false;
        return true;
    }
    // move every selected hit dSt steps and dRow rows (check groupFits first). With nd0 the Nudge of hit gi of row
    // gr (the dragged hit) is set to 0 (a touch move).
    void groupMove(float dSt, int dRow, bool nd0, int gr = -1, int gi = -1)
    {
        int n = 0, lead = -1;
        for (int r = 0; r < kRows; ++r)
        {
            Row& w = rowOf(r);
            for (int i = w.count - 1; i >= 0; --i)
                if (isSel(w.hits[i]))
                {
                    if (r == gr && i == gi) lead = n;
                    gScratch_[n].r = r; gScratch_[n].h = w.hits[i]; ++n;
                    w.remove(i);
                    markRow(r);
                }
        }
        for (int k = 0; k < n; ++k)
        {
            Hit h = gScratch_[k].h;
            h.st = std::max(0.0f, h.st + dSt);
            if (k == lead && nd0) h.nd = 0;
            const int tr = gScratch_[k].r + dRow;
            rowOf(tr).insert(h);
            markRow(tr);
        }
        savedDirty_ = true;
        refresh();
    }
    // relative changes of the selected hits (knobs and the length drag). f(hit, row) changes one hit; hit si of row
    // sr was already changed (-1 = none).
    template <class F> void forSel(F f, int sr, int si)
    {
        for (int r = 0; r < kRows; ++r)
        {
            Row& w = rowOf(r);
            bool any = false;
            for (int i = 0; i < w.count; ++i)
            {
                if (!isSel(w.hits[i]) || (r == sr && i == si)) continue;
                f(w.hits[i], w, i);
                any = true;
            }
            if (any) markRow(r);
        }
        savedDirty_ = true;
    }
    void groupLen(float dLen, int sr, int si)
    {
        forSel([&](Hit& h, Row& w, int i) { h.len = std::max(std::min(minLen(), w.maxLen(h.st, i)), std::min(w.maxLen(h.st, i), h.len + dLen)); }, sr, si);
    }
    // a hit of row r removed (keeps the lead index right)
    void removeHit(int r, int i)
    {
        Row& w = rowOf(r);
        if (isSel(w.hits[i])) selChanged_ = true;
        w.remove(i);
        markRow(r);
        refresh();
        savedDirty_ = true;
    }
    // place the hits of gScratch_[0..n) dSt later in their rows (PASTE, DUP): hits that do not fit are left out, a
    // hit at the row end is shortened. The placed hits become the selection. Returns how many.
    int placeHits(int n, float dSt)
    {
        int placed = 0;
        bool cleared = false;
        for (int k = 0; k < n; ++k)
        {
            Row& w = rowOf(gScratch_[k].r);
            Hit h = gScratch_[k].h;
            h.st = h.st + dSt;
            if (h.st < -kEps || h.st >= w.steps - kEps || w.hitAt(h.st) >= 0) continue;
            h.st = std::max(0.0f, h.st);
            const float room = w.maxLen(h.st, -1);
            if (room < kMinLen || w.full()) continue;
            h.len = std::min(h.len, room);
            if (!cleared) { clearSel(); cleared = true; }
            setSel(h, true);
            if (w.insert(h) < 0) continue;
            markRow(gScratch_[k].r);
            ++placed;
        }
        if (placed > 0)
        {
            savedDirty_ = true;
            syncRef();
            preview();
        }
        return placed;
    }
    // header actions
    void actCopy()
    {
        const int n = collect();
        if (n == 0 || !g_hitClipMutex.try_lock()) { echo(kHitCopy, 0); return; }
        g_hitClip.n = n;
        for (int k = 0; k < n; ++k) { g_hitClip.row[k] = (int8_t)gScratch_[k].r; g_hitClip.h[k] = gScratch_[k].h; setSel(g_hitClip.h[k], false); }
        g_hitClipHas.store(true);
        g_hitClipMutex.unlock();
        copyLitMs_ = msNow();
    }
    // PASTE at the roll position pos: the earliest copied hit's Move position on the snap line under the finger
    // (exact while FREE is held); two or more hits keep their rows and their distance to each other, one hit goes to
    // the tapped row (user, during the build). Returns false when nothing was placed (PASTE stays armed).
    bool pasteAt(float pos, int tapRow)
    {
        if (!g_hitClipMutex.try_lock()) return false;
        const int n = g_hitClip.n;
        for (int k = 0; k < n; ++k) { gScratch_[k].r = g_hitClip.row[k]; gScratch_[k].h = g_hitClip.h[k]; }
        g_hitClipMutex.unlock();
        if (n <= 0) return false;
        if (n == 1) gScratch_[0].r = tapRow;
        int f = 0;
        for (int k = 1; k < n; ++k) if (gScratch_[k].h.st < gScratch_[f].h.st) f = k;
        const float first = gScratch_[f].h.st;
        const float dSt = snapOrFree(pos) + gScratch_[f].h.nd / 96.0f - first;
        beginUndo();
        const int placed = placeHits(n, dSt);
        endUndo();
        return placed > 0;
    }
    void actDup()
    {
        const int n = collect();
        if (n == 0) return;
        float a = 1e9f, b = -1e9f;
        for (int k = 0; k < n; ++k) { a = std::min(a, gScratch_[k].h.st); b = std::max(b, gScratch_[k].h.st + gScratch_[k].h.len); }
        undoKnob_ = -1;
        beginUndo();
        placeHits(n, b - a);
        endUndo();
    }
    void actDel()
    {
        undoKnob_ = -1;
        beginUndo();
        for (int r = 0; r < kRows; ++r) { Row& w = rowOf(r); for (int i = w.count - 1; i >= 0; --i) if (isSel(w.hits[i])) removeHit(r, i); }
        endUndo();
        syncRef();
    }
    void actAll()
    {
        const int n = hitCount();
        if (n > 0 && selCount() == n) clearSel();
        else selectAll();
        syncRef();
    }

    // the hit of row r near roll px fx: inside its body or less than tolPx() from it (the nearest); -1 = none.
    // The tolerance is kTolPx, at most half a step (user: an empty step next to a hit can always be drawn in)
    float tolPx() const { return std::min(kTolPx, kGW / zoom() * 0.5f); }
    int hitNear(int r, float fx)
    {
        const Row& s = rowOf(r);
        const float tol = tolPx();
        int best = -1;
        float bd = tol + 1;
        for (int i = 0; i < s.count; ++i)
        {
            const Hit& h = s.hits[i];
            const float a = pxOfPos(h.st), b = std::max(pxOfPos(h.st + h.len), a + 12);
            const float d = fx < a ? a - fx : fx > b ? fx - b : 0;
            if ((d == 0 || d < tol) && d < bd) { bd = d; best = i; }
        }
        return best;
    }
    // ERASE: the hits of row r whose body the finger passed between px x0 and x1 (the press: kTolPx around it)
    void eraseSpan(int r, float x0, float x1, float tol)
    {
        Row& s = rowOf(r);
        const float lo = std::min(x0, x1) - tol, hi = std::max(x0, x1) + tol;
        for (int i = s.count - 1; i >= 0; --i)
        {
            const float a = pxOfPos(s.hits[i].st), b = std::max(pxOfPos(s.hits[i].st + s.hits[i].len), a + 12);
            if (a <= hi && b >= lo) removeHit(r, i);
        }
        echoHit();
    }
    // box: the selection is the hits whose start (x) and row centre (y) are in the box (it replaces the old one)
    void boxSelect()
    {
        selChanged_ = true;
        const float x0 = std::min(gBox_[0], gBox_[2]), x1 = std::max(gBox_[0], gBox_[2]);
        const float y0 = std::min(gBox_[1], gBox_[3]), y1 = std::max(gBox_[1], gBox_[3]);
        for (int r = 0; r < kRows; ++r)
        {
            Row& w = rowOf(r);
            const float cy = rowCentre(r);
            for (int i = 0; i < w.count; ++i)
            {
                // user 2026-12-06: a hit is in the box when any part of its body is inside it (so a hit at the
                // page's first step can be taken); the body as drawn (its real length)
                const float a = pxOfPos(w.hits[i].st), b = pxOfPos(w.hits[i].st + w.hits[i].len);
                setSel(w.hits[i], cy >= y0 && cy <= y1 && a <= x1 && b >= x0 && b > 0 && a < kGW);
            }
        }
        viewDirty_ = true;
    }
    // C9: cancel the roll gesture: its edits are taken back (the open UNDO step holds the hits before the press)
    void cancelGesture()
    {
        if (undoOpen_ && gMode_ != 0) { restoreSnap(undo_[kUndo]); undoOpen_ = false; }
        gMode_ = 0; gGroup_ = false;
        viewDirty_ = true;
    }

    // ===== audio thread: touch =====================================================================
    double msNow() const { return sampleCount_ * 1000.0 / std::max(1.0, sampleRate()); }

    void pollTouch(int t, int px)
    {
        const float x = getNormalised(px), y = getNormalised(px + 1);
        if (x == lastSeen_[px] && y == lastSeen_[px + 1]) return;
        lastSeen_[px] = x; lastSeen_[px + 1] = y;
        Touch& tc = touch_[t];
        const bool rest = (x == 0.0f && y == 0.0f), half = (x == 0.0f || y == 0.0f);
        if (!tc.down)
        {
            if (rest || half) return;   // the second value of a press has not arrived yet
            tc = Touch();
            tc.down = true; tc.x = tc.x0 = x; tc.y = tc.y0 = y; tc.t0 = msNow();
            // selection phase (C9): a press right after a release is a second finger lifting: ignore the gesture
            if (t == 0 && tc.t0 - lastRollUpMs_ < kRepressMs) { tc.cancelled = true; return; }
            onPress(t, tc);
            return;
        }
        if (rest)
        {
            tc.down = false;
            if (t == 0) lastRollUpMs_ = msNow();
            if (!tc.cancelled) onRelease(t, tc);
            return;
        }
        if (half) return;   // the lift has begun
        if (tc.cancelled) return;
        // selection phase (C9): one finger moves at most ~17 px between two reports; two fingers in the pad jump
        if (t == 0 && (std::fabs(x - tc.x) * kGW > kJumpPx || std::fabs(y - tc.y) * kGH > kJumpPx))
        {
            tc.cancelled = true;
            cancelGesture();
            return;
        }
        tc.x = x; tc.y = y;
        onDrag(t, tc);
    }

    // pad value -> pixels (the touch puck is 2 px: centre = 1 + v * (pad - 2))
    static float padPx(float v, float pad) { return 1.0f + v * (pad - 2.0f); }
    float rollX(const Touch& t, bool start = false) const { return padPx(start ? t.x0 : t.x, kGW); }
    float rollYUp(const Touch& t, bool start = false) const { return padPx(start ? t.y0 : t.y, kGH); }   // from the bottom
    float posOfPx(float px) const { return viewStart_ + px / kGW * zoom(); }
    float pxOfPos(float pos) const { return (pos - viewStart_) / zoom() * kGW; }
    bool freeHeld() const { return touch_[4].down; }
    float touchQ() const { const float q = snapQ(); return q * (kGW / zoom()) >= kMinLinePx ? q : 1.0f; }
    float snapOrFree(float pos) const { const float q = touchQ(); return freeHeld() ? std::round(pos * 96.0f) / 96.0f : std::round(pos / q) * q; }
    float minLen() const { return freeHeld() ? kMinLen : touchQ(); }
    static int rowAtY(float yUp) { return std::max(0, std::min(kRows - 1, (int)std::floor(yUp / kRowH))); }

    void onPress(int t, Touch& tc)
    {
        trustRestored_ = false;
        if (t == 4) { setDisp(kFreeLit, xPark(0, kFreeW, true)); return; }
        if (t == 1) { gView0_ = viewStart_; gZoom0_ = (int)zoom(); gAxis_ = 0; gFlipped_ = false; return; }
        if (t == 2)   // 1.1: a row label switches the row on or off (the playing rows follow in process())
        {
            const int r = rowAtY(padPx(tc.y, kGH));
            ed().rows[r].on = !ed().rows[r].on;
            echo(kOn0 + r, ed().rows[r].on ? 1.0f : 0.0f);
            savedDirty_ = true;
            viewDirty_ = true;
            return;
        }
        if (t == 3 && choiceAt(kLaneSel) > 0) { gLnLast_ = -1; drawLane(tc); return; }   // 1.3: CC lane
        if (t == 3)
        {
            // the velocity bar of the selected row nearest to the finger (within 14 px)
            Row& s = row();
            const float fx = padPx(tc.x, kLW);   // lane px
            int best = -1;
            float bd = 14;
            for (int i = 0; i < s.count; ++i)
            {
                const float d = std::fabs(pxOfPos(s.hits[i].st) * kLK + kVelW * 0.5f - fx);
                if (s.hits[i].st >= viewStart_ - kEps && s.hits[i].st < viewStart_ + zoom() - kEps && d < bd) { bd = d; best = i; }
            }
            gVelHit_ = best;
            undoKnob_ = -1;
            if (best >= 0) { beginUndo(); selectAlone(selRow_, best); setVelFromTouch(tc); echoHit(); }   // one UNDO step; 12d: it alone selected
            return;
        }
        // the roll
        const float fx = rollX(tc), pos = posOfPx(fx);
        const int r = rowAtY(rollYUp(tc));
        Row& s = rowOf(r);
        undoKnob_ = -1;
        gGroup_ = false;
        if (getNormalised(kHitPaste) >= 0.5f)   // 2026-11-26; selection phase: the copied hits
        {
            gMode_ = 0;
            if (pasteAt(pos, r)) { echo(kHitPaste, 0); lastSeen_[kHitPaste] = getNormalised(kHitPaste); }
            return;
        }
        const int tl = tool();
        beginUndo();
        if (tl == 2)   // ERASE: the hit under the finger (with the tap tolerance); a drag erases what it passes
        {
            gMode_ = 5; gEraseRow_ = r; gEraseX_ = fx;
            const int i = hitNear(r, fx);
            if (i >= 0) { removeHit(r, i); echoHit(); }
            return;
        }
        const int hit = hitNear(r, fx);
        if (hit >= 0)
        {
            const Hit& h = s.hits[hit];
            const float a = pxOfPos(h.st), b = pxOfPos(h.st + h.len);
            const float edge = std::max(12.0f, std::min(24.0f, (b - a) / 3));
            gMode_ = (fx >= b - edge && b - a >= 12) ? 3 : 2;   // 3 length, 2 move
            gWasSel_ = isSel(h);
            gGroup_ = gWasSel_ && selCount() > 1;   // a selected hit moves (or lengthens) the whole selection
            gRow_ = r; gIdx_ = hit;   // 12d: the pressed hit
            gOrig_ = h;
            gOrigRow_ = r;
            if (tl == 0 && !gWasSel_) selectAlone(r, hit);   // DRAW: an unselected hit alone is selected at the press (user)
            preview(r, hit);
            return;
        }
        if (tl == 1)   // SELECT on an empty place: a box (a tap without a drag clears the selection)
        {
            gMode_ = 4;
            gBox_[0] = gBox_[2] = fx; gBox_[1] = gBox_[3] = rollYUp(tc);
            return;
        }
        // DRAW on an empty place: a new hit on the nearest snap line (or exactly, while FREE is held)
        float st = std::max(0.0f, snapOrFree(pos));
        st = std::max(st, s.minStart(st + kEps, -1));   // not inside a hit
        if (st >= s.steps - kEps || s.maxLen(st, -1) < kMinLen) { gMode_ = 0; return; }
        const float elen = kEntryLens[std::max(0, std::min(8, choiceAt(kEntryLen)))];
        Hit nh;
        const float room = s.maxLen(st, -1);
        nh.st = st; nh.len = std::min(minLen(), room);   // a tap gets Entry Len at release
        gEntryLen_ = std::min(elen, room);
        const int idx = s.insert(nh);
        if (idx < 0) { gMode_ = 0; return; }
        gRow_ = r; gIdx_ = idx;
        gMode_ = 1;
        gAnchor_ = st;
        gOrig_ = nh;
        gOrigRow_ = r;
        markRow(r);
        selectAlone(r, idx);   // 12d: the new hit alone is selected (Sel Row follows)
        preview();
    }

    void onDrag(int t, Touch& tc)
    {
        if (t == 4 || t == 2) return;
        if (t == 1)
        {
            const float dx = (tc.x - tc.x0) * (kGW - 2), dyDown = -(tc.y - tc.y0) * (kRulerPadH - 2);
            if (gAxis_ == 0)
            {
                if (std::fabs(dx) < kDragPx && std::fabs(dyDown) < kDragPx) return;
                gAxis_ = std::fabs(dx) >= std::fabs(dyDown) ? 1 : 2;
            }
            if (gAxis_ == 1)
            {
                // 1.1: a swipe flips one page (finger to the left = the next page), once per swipe
                if (!gFlipped_ && std::fabs(dx) >= kSwipePx) { setPage(gView0_ / (int)zoom() + (dx < 0 ? 1 : -1)); gFlipped_ = true; }
            }
            else
            {
                int c0 = 0;
                while (c0 < kZoomN - 1 && (8 << c0) < gZoom0_) ++c0;
                const int cls = std::max(0, std::min(kZoomN - 1, c0 + (int)std::lround(dyDown / kZoomPx)));
                const int z = 8 << cls;
                if (z != (int)zoom())
                {
                    const float fx0 = padPx(tc.x0, kGW);
                    const float anchor = gView0_ + fx0 / kGW * gZoom0_;   // the step under the finger stays
                    echo(kZoom, (float)cls);
                    setPage((int)std::floor(anchor / z));   // the page that holds the step under the finger
                    viewDirty_ = true;
                }
            }
            return;
        }
        if (t == 3) { if (choiceAt(kLaneSel) > 0) drawLane(tc); else if (gVelHit_ >= 0) setVelFromTouch(tc); return; }
        // the roll
        if (gMode_ == 4)   // SELECT: the box follows the finger; the hits in it are the selection
        {
            gBox_[2] = rollX(tc); gBox_[3] = rollYUp(tc);
            const float dx = (tc.x - tc.x0) * (kGW - 2), dy = (tc.y - tc.y0) * (kGH - 2);
            if (!tc.dragged && std::fabs(dx) < kDragPx && std::fabs(dy) < kDragPx) return;
            tc.dragged = true;
            boxSelect();
            return;
        }
        if (gMode_ == 5)   // ERASE: every hit of the press row that the finger passes
        {
            const float fx = rollX(tc);
            eraseSpan(gEraseRow_, gEraseX_, fx, 0);
            gEraseX_ = fx;
            return;
        }
        Row& s = rowOf(gRow_);
        if (gMode_ == 0 || gIdx_ < 0 || gIdx_ >= s.count) return;
        if (!tc.dragged)
        {
            const float dx = (tc.x - tc.x0) * (kGW - 2), dy = (tc.y - tc.y0) * (kGH - 2);
            if (std::fabs(dx) < kDragPx && std::fabs(dy) < kDragPx) return;
            tc.dragged = true;
        }
        const float pos = posOfPx(rollX(tc));
        Hit& h = s.hits[gIdx_];
        if (gMode_ == 1)   // drawing: the press point stays one end
        {
            const float cur = std::max(0.0f, std::min((float)s.steps, snapOrFree(pos)));
            const float ml = minLen();
            float st, len;
            if (cur >= gAnchor_) { st = gAnchor_; len = std::max(ml, cur - gAnchor_); }
            else
            {
                st = std::max(cur, s.minStart(gAnchor_, gIdx_));   // leftwards: stop at the hit before
                len = std::max(std::min(ml, s.maxLen(st, gIdx_)), gAnchor_ - st);
            }
            len = std::min(len, s.maxLen(st, gIdx_));   // rightwards: stop at the next hit
            const float oldSt = h.st;
            if (std::fabs(st - oldSt) > kEps) { gIdx_ = moveHit(gRow_, gIdx_, st); refresh(); };
            Hit& m = s.hits[gIdx_];
            if (std::fabs(len - m.len) > kEps || std::fabs(st - oldSt) > kEps) { m.len = len; markRow(gRow_); echoHit(); }
        }
        else if (gMode_ == 2 && gGroup_)   // selection phase: the whole selection, as a ghost (only the lead follows)
        {
            const float d = (rollX(tc) - rollX(tc, true)) / kGW * zoom();
            const int dRow = std::max(-gOrigRow_, std::min(kRows - 1 - gOrigRow_, rowAtY(rollYUp(tc)) - rowAtY(rollYUp(tc, true))));
            float st = freeHeld() ? std::round((gOrig_.st + d) * 96.0f) / 96.0f : snapOrFree(gOrig_.st + d);
            st = std::max(0.0f, st);
            const float dSt = st - gOrig_.st;
            if (!groupFits(dSt, dRow, gRow_, gIdx_, gOrigRow_, gOrig_.st)) return;   // the group stays where it last fitted
            const int toRow = gOrigRow_ + dRow;
            if (toRow == gRow_ && std::fabs(st - h.st) < kEps) return;
            Hit lead = h;
            lead.st = st; lead.nd = 0;
            rowOf(gRow_).remove(gIdx_);
            markRow(gRow_);
            const bool newRow = toRow != gRow_;
            if (newRow) gRow_ = toRow;
            gIdx_ = rowOf(gRow_).insert(lead);
            refresh();
            markRow(gRow_);
            echoHit();
            if (newRow) preview(gRow_, gIdx_);
        }
        else if (gMode_ == 2)   // move in time and to other rows
        {
            const float d = (rollX(tc) - rollX(tc, true)) / kGW * zoom();
            const int toRow = std::max(0, std::min(kRows - 1, gOrigRow_ + rowAtY(rollYUp(tc)) - rowAtY(rollYUp(tc, true))));
            Row& to = rowOf(toRow);
            float st = freeHeld() ? std::round((gOrig_.st + d) * 96.0f) / 96.0f : snapOrFree(gOrig_.st + d);
            st = std::max(0.0f, std::min((float)to.steps - h.len, st));   // its end stops at the row end
            if (toRow != gRow_)
            {
                const float len = std::min(h.len, to.steps - st);
                if (st < 0 || len < kMinLen || !to.fits(st, len, -1)) return;   // stays where it last fitted
                { const int ni = hitToRow(gRow_, gIdx_, toRow, st); if (ni >= 0) { gRow_ = toRow; gIdx_ = ni; rowOf(gRow_).hits[gIdx_].nd = 0; refresh(); echoHit(); preview(gRow_, gIdx_); } }   // a touch move: no Nudge
                return;
            }
            if (!s.fits(st, std::min(h.len, s.steps - st), gIdx_)) return;
            if (std::fabs(st - h.st) > kEps) { { gIdx_ = moveHit(gRow_, gIdx_, st); refresh(); }; rowOf(gRow_).hits[gIdx_].nd = 0; markRow(gRow_); echoHit(); }
        }
        else if (gMode_ == 3)   // length from the right end (with a selection: the others follow on release)
        {
            const float end = std::max(h.st + std::min(minLen(), s.maxLen(h.st, gIdx_)),
                                       std::min(h.st + s.maxLen(h.st, gIdx_), snapOrFree(pos)));
            const float len = end - h.st;
            if (std::fabs(len - h.len) > kEps) { h.len = len; markRow(gRow_); echoHit(); }
        }
    }

    void onRelease(int t, Touch& tc)
    {
        if (t == 4) { setDisp(kFreeLit, 1.0f); return; }   // parked off the right edge of the screen
        if (t == 3 && gVelHit_ >= 0) { endUndo(); undoOpen_ = false; return; }   // selection phase: the VEL lane drag
        if (t != 0) return;
        const int tl = tool();
        if (!tc.dragged && gMode_ == 1 && gIdx_ >= 0 && gIdx_ < rowOf(gRow_).count)
        {
            rowOf(gRow_).hits[gIdx_].len = gEntryLen_;   // a tap on an empty place: a hit of Entry Len
            markRow(gRow_);
            echoHit();
        }
        if (gMode_ == 4)   // SELECT: a tap on an empty place clears the selection
        {
            if (!tc.dragged) clearSel();
            viewDirty_ = true;
        }
        if (!tc.dragged && (gMode_ == 2 || gMode_ == 3) && gIdx_ >= 0 && gIdx_ < rowOf(gRow_).count)   // a tap on a hit
        {
            Hit& h = rowOf(gRow_).hits[gIdx_];
            if (tl == 1) { setSel(h, !gWasSel_); selChanged_ = true; }   // SELECT: add it or take it out
            else if (!gWasSel_) { clearSel(); setSel(rowOf(gRow_).hits[gIdx_], true); }   // DRAW: it alone is selected
            viewDirty_ = true;
        }
        if (tc.dragged && gGroup_ && gIdx_ >= 0 && gIdx_ < rowOf(gRow_).count)   // the rest of the selection follows the lead
        {
            if (gMode_ == 2)
            {
                const Hit lead = rowOf(gRow_).hits[gIdx_];
                const float dSt = lead.st - gOrig_.st;
                const int dRow = gRow_ - gOrigRow_;
                // back to the lead's place before the drag, then all together
                rowOf(gRow_).remove(gIdx_);
                markRow(gRow_);
                Hit o = lead; o.st = gOrig_.st;
                gRow_ = gOrigRow_;
                gIdx_ = rowOf(gRow_).insert(o);
                if (groupFits(dSt, dRow, gRow_, gIdx_, gOrigRow_, gOrig_.st)) groupMove(dSt, dRow, true, gRow_, gIdx_);
                echoHit();
            }
            else if (gMode_ == 3) { groupLen(rowOf(gRow_).hits[gIdx_].len - gOrig_.len, gRow_, gIdx_); echoHit(); }
        }
        if (gMode_ != 0) endUndo();
        undoOpen_ = false;
        gMode_ = 0;
        gGroup_ = false;
        viewDirty_ = true;
        syncRef();   // 12d: the shown hit is the first selected; Sel Row follows it
    }

    // 1.3: a finger on a CC lane sets the bar under it to the finger height; a sweep fills the bars between
    void drawLane(const Touch& tc)
    {
        const int ls = choiceAt(kLaneSel);
        if (ls <= 0) return;
        ParamLane& L = row().lane[ls - 1];
        const int step = (int)std::floor(posOfPx(padPx(tc.x, kLW) / kLK));
        const int v = (int)std::lround(std::max(0.0f, std::min(1.0f, padPx(tc.y, kVelH) / kVelH)) * (float)kValMax);
        if (step < 0 || step >= L.steps) return;
        if (gLnLast_ >= 0 && gLnLast_ != step)
        {
            const int a = gLnLast_, va = L.val[a], d = step > a ? 1 : -1;
            for (int k = a + d; k != step; k += d)
                L.val[k] = (uint16_t)std::lround(va + (v - va) * (double)(k - a) / (step - a));
        }
        L.val[step] = (uint16_t)v;
        gLnLast_ = step;
        lnCur_[selRow_][ls - 1] = step;   // 2026-11-24: a touch sets the cursor
        echoLaneKnobs();
        viewDirty_ = true;
        savedDirty_ = true;
    }
    void setVelFromTouch(const Touch& tc)
    {
        Row& s = row();
        if (gVelHit_ < 0 || gVelHit_ >= s.count) return;
        const float v = std::max(0.01f, std::min(1.0f, padPx(tc.y, kVelH) / kVelH));
        if (std::fabs(v - s.hits[gVelHit_].v) > 1e-4f) { s.hits[gVelHit_].v = v; markRow(selRow_); echo(kVel, v * 100); echoLaneKnobs(); }
    }

    // ===== audio thread: keys (step entry, preview) ================================================
    // Pads 1-16 (Pad 1 Note .. +15) are rows 1-16.
    void onKey(int key, int vel)
    {
        trustRestored_ = false;
        echo(kLastKey, (float)key);
        const int r = key - padNote_;
        if (r < 0 || r >= kRows) return;
        const uint8_t ch = (uint8_t)(std::max(1, std::min(16, getInt(kOutCh))) - 1);
        const int note = rowOf(r).note;
        if (keyNote_[key] >= 0) offKey(key);
        sendNow((uint8_t)(0x90 | ch), (uint8_t)note, (uint8_t)std::max(1, std::min(127, vel)));
        keyNote_[key] = note;
        if (!getBool(kStepEntry)) return;
        if (r != selRow_) { selRow_ = r; echoRow(); }   // the pad's row, also when no hit is placed (user)
        Row& s = rowOf(r);
        const float elen = kEntryLens[std::max(0, std::min(8, choiceAt(kEntryLen)))];
        if (cursor_ < s.steps - kEps)
        {
            int at = -1;
            for (int i = 0; i < s.count; ++i) if (std::fabs(s.hits[i].st - cursor_) < kEps) at = i;
            if (at >= 0) selectAlone(r, at);   // 12d: it alone is selected (Sel Row follows)
            else
            {
                const float room = s.maxLen(cursor_, -1);
                if (room >= kMinLen && s.minStart(cursor_ + kEps, -1) <= cursor_ + kEps)
                {
                    Hit nh;
                    nh.st = cursor_; nh.len = std::max(kMinLen, std::min(elen, room)); nh.v = vel / 127.0f;
                    undoKnob_ = -1;
                    beginUndo();   // selection phase: each Step Entry note is an UNDO step
                    const int idx = s.insert(nh);
                    if (idx >= 0) selectAlone(r, idx);   // 12d: the new hit alone is selected
                    endUndo();
                    undoOpen_ = false;
                }
            }
            markRow(r);
        }
        cursor_ += elen;
        if (cursor_ >= maxSteps() - kEps) cursor_ = 0;
        echo(kCursor, cursor_);
        echoHit();
        keepVisible();
    }

    void offKey(int key)
    {
        if (key < 0 || key > 127 || keyNote_[key] < 0) return;
        const uint8_t ch = (uint8_t)(std::max(1, std::min(16, getInt(kOutCh))) - 1);
        sendNow((uint8_t)(0x80 | ch), (uint8_t)keyNote_[key], 0);
        keyNote_[key] = -1;
    }

    void allNotesOff()
    {
        flushOutput();
        for (int& k : keyNote_) k = -1;
        for (int r = 0; r < kRows; ++r) { revState_[r] = 0; ccState_[r] = -1; }
    }

    // ===== display geometry ========================================================================
    static float rowCentre(int r) { return (r + 0.5f) * kRowH; }   // from the bottom
    static float padPos(float centre, float size, float pad)
    {
        return std::max(0.0f, std::min(1.0f, (centre - size * 0.5f) / (pad - size)));
    }
    static float xPark(float left, float, bool show)
    {
        return show ? std::max(0.0f, std::min(1.0f, (left + kOFF) / (kOFF + kGW))) : 0.0f;
    }
    // 2026-11-25: the same for a marker on the LANE page lane (left in lane px, 0 .. kLW)
    static float xParkLane(float left, bool show)
    {
        return show ? std::max(0.0f, std::min(1.0f, (left + kOFF) / (kOFF + kLW))) : 0.0f;
    }

    // marks of hit h drawn from a to b (px): ratchet gaps and the chance ring (x-park values).
    void hitMarks(const Hit& h, float a, float b, bool startShown, float* out) const
    {
        for (int k = 0; k < kGaps; ++k)
        {
            const bool show = k < h.r - 1;
            const float gx = pxOfPos(h.st + h.len * (k + 1) / std::max(1, (int)h.r)) - kGapW * 0.5f;
            out[k] = xPark(gx, kGapW, show && gx > a && gx < b - kGapW);
        }
        bool chance = false;
        for (int l = 0; l < kLanes; ++l) chance = chance || h.ch[l].op != 0;
        out[kGaps] = xPark(a + 6, kBadgeW, chance && startShown && b - (a + 6) >= kBadgeW);
    }

    void refreshView()
    {
        Sequence& sq = ed();
        const float q = snapQ(), z = zoom(), v0 = (float)viewStart_, stepPx = kGW / z;
        const float wide = kGW + kPARK;
        auto lineX = [&](float pos, float w) {
            const float f = (pos - v0) / z;
            return (f >= -kEps && f <= 1 + kEps) ? padPos(f * kGW, w, wide) : 1.0f;
        };
        {
            int k = 0;
            for (int m = viewStart_; m <= v0 + z + kEps && k < kStepLines; ++m) setDisp(kStepLine0 + k++, lineX((float)m, 1));
            for (; k < kStepLines; ++k) setDisp(kStepLine0 + k, 1.0f);
            k = 0;
            const int div = (int)std::lround(1.0f / q);
            if (div > 1 && q * stepPx >= kMinLinePx)
                for (int m = (int)std::ceil(v0 / q - kEps); m * q <= v0 + z + kEps && k < kSnapLines; ++m)
                    if (m % div != 0) setDisp(kSnapLine0 + k++, lineX(m * q, 1));
            for (; k < kSnapLines; ++k) setDisp(kSnapLine0 + k, 1.0f);
            const int g = getInt(kGroup);
            k = 0;
            if (g > 0)
                for (int m = (int)std::ceil(v0 / g - kEps); m * g <= v0 + z + kEps && k < kGrpLines; ++m)
                    setDisp(kGrpLine0 + k++, lineX((float)(m * g), 2));
            for (; k < kGrpLines; ++k) setDisp(kGrpLine0 + k, 1.0f);
            int every = 1;
            if (stepPx < kNumMinPx)
            {
                if (g > 0 && g * stepPx >= kNumMinPx) every = g;
                else { every = 2; while (every * stepPx < kNumMinPx && every < 64) every *= 2; }
            }
            for (int m = 0; m < kNums; ++m)
            {
                const bool show = m >= viewStart_ && m < v0 + z - kEps && m % every == 0;
                setDisp(kNumX0 + m, xPark(pxOfPos((float)m) + 3, kNumW, show));
            }
        }
        for (int r = 0; r < kRows; ++r)
        {
            const int st = playSteps(sq.rows[r], sq.maxSteps);   // 2026-11-25: where the row ends under Max Steps
            setDisp(kEndX0 + r, st < v0 + z - kEps && st >= v0 - kEps ? lineX((float)st, 3) : 1.0f);
            // 2026-11-25 (user): the shade from the row's end to the right edge (value = left edge / roll width;
            // 1 = after the roll, clipped by its container)
            setDisp(kShadeX0 + r, std::max(0.0f, std::min(1.0f, pxOfPos((float)st) / kGW)));
        }
        setDisp(kCursorX, getBool(kStepEntry) && cursor_ >= v0 - kEps && cursor_ < v0 + z - kEps
                              ? padPos(pxOfPos(cursor_) + 6.5f, 13, wide) : 1.0f);

        auto bodyPieces = [&](int base, float a, float b, bool show, int pieces = kPieces) {   // pieces k at base + k
            const float ra = std::round(a);
            int len = show ? std::max(1, (int)std::lround(b) - (int)ra) : 0;
            float x = ra;
            for (int k = pieces - 1; k >= 0; --k)
            {
                const int w = 1 << k;
                if (len >= w) { setDisp(base + k, xPark(x, (float)w, true)); x += w; len -= w; }
                else setDisp(base + k, 0.0f);
            }
        };
        // 2026-11-25: each shown hit keeps its drawing slot from the last refresh (same row and start), so
        // that an edit changes the parameters of one slot only. Before, slots went in row order and one
        // new hit moved every later hit to the next slot: up to ~200 reports, sent over ~7 passes of
        // kMaxNotify, and the frames between showed bars in wrong places (phantom hits, user 2026-11-25).
        int nShow = 0, selJ = -1;
        bool more = false;
        int showRow[kShown], showIdx[kShown], slotOf[kShown];
        for (int r = 0; r < kRows; ++r)
        {
            const Row& w = sq.rows[r];
            for (int i = 0; i < w.count; ++i)
            {
                const Hit& h = w.hits[i];
                if (std::min(kGW, pxOfPos(h.st + h.len)) <= 0 || std::max(0.0f, pxOfPos(h.st)) >= kGW) continue;
                if (nShow >= kShown) { more = true; continue; }
                showRow[nShow] = r; showIdx[nShow] = i; slotOf[nShow] = -1; ++nShow;
            }
        }
        {
            bool taken[kShown] = {};
            // 1. the same row and start as before
            for (int n = 0; n < nShow; ++n)
            {
                const float st = sq.rows[showRow[n]].hits[showIdx[n]].st;
                for (int j = 0; j < kShown; ++j)
                    if (!taken[j] && slotUsed_[j] && slotRow_[j] == showRow[n] && std::fabs(slotSt_[j] - st) < kEps)
                    { slotOf[n] = j; taken[j] = true; break; }
            }
            // 2. a moved hit: a freed slot, of the same row first (nearest start), else of any row; 3. an empty slot
            for (int n = 0; n < nShow; ++n)
            {
                if (slotOf[n] >= 0) continue;
                const float st = sq.rows[showRow[n]].hits[showIdx[n]].st;
                int best = -1, bestKind = 9;
                float bestD = 0;
                for (int j = 0; j < kShown; ++j)
                {
                    if (taken[j]) continue;
                    const int kind = !slotUsed_[j] ? 2 : slotRow_[j] == showRow[n] ? 0 : 1;
                    const float d = std::fabs(slotSt_[j] - st);
                    if (kind < bestKind || (kind == bestKind && kind == 0 && d < bestD)) { best = j; bestKind = kind; bestD = d; }
                }
                slotOf[n] = best;   // always found: nShow <= kShown
                taken[best] = true;
            }
            for (int j = 0; j < kShown; ++j) slotUsed_[j] = false;
            for (int n = 0; n < nShow; ++n)
            {
                const int j = slotOf[n];
                slotUsed_[j] = true; slotRow_[j] = showRow[n]; slotSt_[j] = sq.rows[showRow[n]].hits[showIdx[n]].st;
            }
        }
        for (int n = 0; n < nShow; ++n)
        {
            const int r = showRow[n], i = showIdx[n], j = slotOf[n];
            {
                const Hit& h = sq.rows[r].hits[i];
                const float a = std::max(0.0f, pxOfPos(h.st)), b = std::min(kGW, pxOfPos(h.st + h.len));
                const bool startShown = h.st >= v0 - kEps;
                setDisp(kHitY0 + j, padPos(rowCentre(r), kNoteH, kGH));
                bodyPieces(kPieceX0 + j * kPieces, a, b, true);
                setDisp(kNotchX0 + j, xPark(a, kNotchW, startShown));
                float marks[kGaps + 1];
                hitMarks(h, a, b, startShown, marks);
                for (int k = 0; k < kGaps; ++k) setDisp(kGapX0 + j * kGaps + k, marks[k]);
                setDisp(kChanceX0 + j, marks[kGaps]);
                setDisp(kVelX0 + j, xParkLane(a * kLK, startShown && r == selRow_));
                setDisp(kVelY0 + j, h.v);
                setDisp(kMarkX0 + j, xPark(a - 4, (float)kMarkW, isSel(h) && startShown));   // selection phase: the bracket
                if (r == refRow_ && i == sel_) selJ = j;
            }
        }
        if (tMore_.exchange(more) != more) textNotify(kMoreText);
        for (int j = 0; j < kShown; ++j)
        {
            if (slotUsed_[j]) continue;
            bodyPieces(kPieceX0 + j * kPieces, 0, 0, false);
            setDisp(kNotchX0 + j, 0.0f);
            for (int k = 0; k < kGaps; ++k) setDisp(kGapX0 + j * kGaps + k, 0.0f);
            setDisp(kChanceX0 + j, 0.0f); setDisp(kVelX0 + j, 0.0f);
            setDisp(kMarkX0 + j, 0.0f);
        }
        // selection phase: the box corners (user: the press corner and the finger corner, arms pointing at each other)
        // while a box is drawn, ALL lit while every hit of the sequence is selected, "SEL n"
        {
            const bool box = gMode_ == 4 && (gBox_[0] != gBox_[2] || gBox_[1] != gBox_[3]);
            for (int k = 0; k < 2; ++k)
            {
                const float x = gBox_[2 * k], y = gBox_[2 * k + 1];               // this corner (roll px, y from the bottom)
                const float ox = gBox_[2 - 2 * k], oy = gBox_[3 - 2 * k];         // the other corner
                const bool right = ox >= x, upw = oy >= y;                         // where the arms point
                const int b = kBoxX0 + 4 * k;
                setDisp(b + 0, xPark(right ? x : x - kArmL, kArmL, box));                  // horizontal arm
                setDisp(b + 1, padPos(upw ? y + kArmT * 0.5f : y - kArmT * 0.5f, kArmT, kGH));
                setDisp(b + 2, xPark(right ? x : x - kArmT, kArmT, box));                  // vertical arm
                setDisp(b + 3, padPos(upw ? y + kArmL * 0.5f : y - kArmL * 0.5f, kArmL, kGH));
            }
            const int n = selCount(), all = hitCount();
            setDisp(kSelAll, n > 0 && n == all ? 1.0f : 0.0f);
            if (tSelN_.exchange(n) != n) textNotify(kSelText);
            setDisp(kSelText, n > 0 ? 1.0f : 0.0f);   // its value: the x of the ruler-coloured box behind the text (0 = parked)
        }
        // the selected hit again, in its own colour, on top
        Hit* sh = selHit();
        if (selJ >= 0 && sh)
        {
            const float a = std::max(0.0f, pxOfPos(sh->st)), b = std::min(kGW, pxOfPos(sh->st + sh->len));
            const bool startShown = sh->st >= v0 - kEps;
            setDisp(kSelY, computed_[kHitY0 + selJ]);
            bodyPieces(kSelPieceX0, a, b, true);
            setDisp(kSelNotchX, xPark(a, kNotchW, startShown));
            setDisp(kSelVelX, computed_[kVelX0 + selJ]);
            setDisp(kSelVelY, sh->v);
            float marks[kGaps + 1];
            hitMarks(*sh, a, b, startShown, marks);
            for (int k = 0; k < kGaps; ++k) setDisp(kSelGapX0 + k, 0.0f);   // 2026-11-25: the ratchet hits show the ratchets
            setDisp(kSelChanceX, marks[kGaps]);
            // 2026-11-25 (user): the ratchet hits, as in the Max roll: ratchet hit k starts at k / RATCH of the hit and
            // is DUTY of a ratchet hit long (the whole hit with RATCH 1); its brightness step follows its velocity
            // (VEL x FADE, as the engine), opacity 0.15 + 0.85 x velocity, the nearest of kHitOpacity
            const float A = pxOfPos(sh->st), B = pxOfPos(sh->st + sh->len);
            const int hits = std::max(1, std::min(8, (int)sh->r));
            const float hw = (B - A) / hits, duty = hits > 1 ? sh->d : 1.0f;
            for (int k = 0; k < 8; ++k)
            {
                float x0 = A + k * hw, x1 = x0 + std::max(1.0f, hw * duty);
                x0 = std::max(x0, a); x1 = std::min(x1, b);
                const bool show = k < hits && x1 > x0;
                float hv = sh->v;
                if (hits > 1 && sh->fd != 0)
                {
                    const float hn = (float)k / (hits - 1);
                    const float fm = std::pow(0.01f, std::abs((float)sh->fd) / 50.0f);
                    hv = sh->v * (sh->fd < 0 ? std::pow(fm, 1 - hn) : std::pow(fm, hn));
                }
                const float o = 0.15f + 0.85f * hv;
                int lv = 0;
                for (int l = 1; l < kHitLevels; ++l)
                    if (std::fabs(kHitOpacity[l] - o) < std::fabs(kHitOpacity[lv] - o)) lv = l;
                for (int l = 0; l < kHitLevels; ++l)
                    bodyPieces(kRHitX0 + l * kHitSet + hitOffset(k), x0, x1, show && l == lv, hitPieces(k));
            }
        }
        else
        {
            bodyPieces(kSelPieceX0, 0, 0, false);
            setDisp(kSelNotchX, 0.0f);
            setDisp(kSelVelX, 0.0f);
            for (int k = 0; k < kGaps; ++k) setDisp(kSelGapX0 + k, 0.0f);
            setDisp(kSelChanceX, 0.0f);
            for (int l = 0; l < kHitLevels; ++l)
                for (int k = 0; k < 8; ++k) bodyPieces(kRHitX0 + l * kHitSet + hitOffset(k), 0, 0, false, hitPieces(k));
        }
        // 1.3: LANE: the bars of the shown CC lane on this page (0 = no bar)
        {
            const int ls = choiceAt(kLaneSel);
            const ParamLane* L = ls > 0 ? &row().lane[ls - 1] : nullptr;
            for (int j = 0; j < kMaxSteps; ++j)
            {
                const int step = viewStart_ + j;
                setDisp(kLnBarY0 + j, (L && j < (int)z && step < L->steps) ? L->val[step] / (float)kValMax : 0.0f);
            }
            // 2026-11-24: the cursor of the CC lane: a see-through column as wide as the step, behind the bars
            const int cs = L ? lnCur_[selRow_][ls - 1] : -1;
            const bool cshow = L && cs >= viewStart_ && cs < viewStart_ + zoom() - kEps && cs < L->steps;
            for (int k = 0; k < kZoomN; ++k)
                setDisp(kLnCurX0 + k, xParkLane(pxOfPos((float)cs) * kLK, cshow && k == zoomClass()));
            // 2026-11-25 (user): the shade after Max Steps (CC lane: its played length; VEL: the row's)
            const int lend = L ? std::min((int)L->steps, std::max(1, sq.maxSteps)) : playSteps(row(), sq.maxSteps);
            setDisp(kLnShadeX, std::max(0.0f, std::min(1.0f, pxOfPos((float)lend) / kGW)));
        }
        setDisp(kLineY, 0.5f);
        updateTexts();
    }

    // ===== MIDI thread and worker ==================================================================
    void midiLoop()
    {
#if defined(__linux__)
        sched_param sp{};
        sp.sched_priority = 40;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);   // ignored if not permitted
#endif
        alsa_.open(clientName_, "MIDI Out");
        while (!quit_.load())
        {
            wakeMidi_.waitMs(50);
            uint8_t m[3];
            int64_t t;
            int n = 0;
            while (ring_.pop(m, t)) { deliver(m); ++n; }
            if (n) alsa_.flush();
            int pt, pi, pid, pv;
            while (prRing_.pop(pt, pi, pid, pv)) pbSend(pt, pi, pid, pv);   // direct-params
        }
        uint8_t m[3];
        int64_t t;
        while (ring_.pop(m, t)) deliver(m);
        for (int c = 0; c < 16; ++c) { const uint8_t off[3] = {(uint8_t)(0xB0 | c), 123, 0}; deliver(off); }
        alsa_.flush();
        alsa_.close();
    }

    static constexpr int kDisplayMs = 50;   // as scalaSeq 2.4.1
    tkey::Table keys_;      // review PB-15: target track keys (worker refreshes; the audio / MIDI threads read)
    // review PB-15 (worker): tracks were renumbered: the per-number caches of POPULATE are read again; a track whose
    // type or plugin changed at its number gets its parameter names and automatable flags read again (user 2026-12-20)
    void retrackCaches()
    {
        if (!pb_) return;
        const int n = std::min(64, pb_->track_count());
        if (n <= 0) return;
        std::array<std::string, 64> tt, ty64;
        std::array<fxt::TrackInserts, 64> fxIn;
        std::vector<int> fxList;
        for (int i = 0; i < n; ++i)
        {
            char ty[16] = {0}, pn[64] = {0};
            if (pb_->track_info(i + 1, ty, sizeof ty, pn, sizeof pn) != 0) continue;
            tt[i] = pn[0] ? std::string(pn) : std::string(ty);
            ty64[i] = std::strcmp(ty, "plugin") == 0 && std::strcmp(pn, "(empty)") == 0 ? std::string("empty") : std::string(ty);
        }
        const int rows = fetchInserts(n, tt, ty64, fxIn, fxList);
        std::vector<int> changed;
        {
            std::lock_guard<std::mutex> l(asMutex_);
            for (int i = 0; i < 64; ++i)
                if (!tt[i].empty() && !(tt[i] == trackText_[i] && ty64[i] == trackType_[i])) changed.push_back(i);
        }
        // the names of the changed tracks, read without the lock (paramBridge may block), as POPULATE does
        std::vector<std::vector<std::string>> names(changed.size());
        std::vector<std::vector<uint8_t>> autoFl(changed.size());
        for (size_t c = 0; c < changed.size(); ++c)
        {
            const int t = changed[c] + 1;
            const int np = pb_->plug_param_count(t);
            for (int k = 0; k < np && k < 4096; ++k) { char nm[64] = {0}; pb_->plug_param_name(t, k, nm, sizeof nm); names[c].emplace_back(nm); }
            if (pb_->version >= 4)
                for (int k = 0; k < np && k < 4096; ++k) autoFl[c].push_back(pb_->plug_param_automatable(t, k) != 0 ? 1 : 0);
        }
        {
            std::lock_guard<std::mutex> l(asMutex_);
            for (size_t c = 0; c < changed.size(); ++c)
            {
                const int i = changed[c];
                trackText_[i] = tt[i]; trackType_[i] = ty64[i];
                if (i < (int)plugNamesAll_.size()) plugNamesAll_[i].swap(names[c]);
                if (i < (int)plugAutoAll_.size()) plugAutoAll_[i].swap(autoFl[c]);
            }
            if (populatedTracks_ > 0) { populatedTracks_ = rows; storeInserts(fxIn, fxList); ++populateGen_; }
        }
        popGenA_.fetch_add(1);
        for (int r = 0; r < kTrRows; ++r) notify_[trRowIdx(r)].store(true);
    }
    uint32_t keysGen_ = 0, listGen_ = 0;   // worker
    bool fxMoved_ = false;                 // worker
    void workerLoop()
    {
        auto lastNotify = std::chrono::steady_clock::now();
        while (!quit_.load())
        {
            wake_.waitMs(kNotifyMs);
            seqBus_.tick();   // seqSwitch: the bus and this seq's time stamp
#ifdef PERCSEQ_TEST
            if (testHoldNotify.load()) continue;
#endif
            notifyPass();
            const auto now = std::chrono::steady_clock::now();
            if (now - lastNotify < std::chrono::milliseconds(kDisplayMs)) continue;
            lastNotify = now;
            if (pb_) keys_.refresh(pb_, std::chrono::duration<double>(now.time_since_epoch()).count());   // review PB-15
            if (keys_.listGen() != listGen_) { listGen_ = keys_.listGen(); retrackCaches(); }   // review PB-15: the track list changed
            if (keys_.gen() != keysGen_) { keysGen_ = keys_.gen(); { std::lock_guard<std::mutex> l(asMutex_); if (asStatusT_.on()) asStatus_ = targetName(asStatusT_); } nameTexts(); fxMoved_ = true; }
            if (pb_ && fxWatch(std::chrono::duration<double>(now.time_since_epoch()).count(), fxMoved_)) nameTexts();   // insert effects gone or back
            fxMoved_ = false;
            asReqWork();
            nameWork();
            assignWork();
            listWork();
        }
        if (pb_ && watching_) pb_->watch_end();
    }
    // 2026-11-28 (worker thread): the entry counts, the highlighted PARAM entry and the scroll of the lists
    // (user round 3: after a browse change PARAM shows the slot's parameter at the top if it is on that track,
    // else the top of the list). Works only when something changed.
    int lwTgt_ = -1, lwTrk_ = -1, lwPop_ = -1, lwLayer_ = -1;
    unsigned lwGen_ = ~0u, lwSig_ = ~0u, lwSearch_ = ~0u, populateGen_ = 0;
    std::atomic<int> sigOn_{0}, sigMode_{0}, sigTrack_{0}, sigInst_{0}, sigId_{0}, prHi_{-1};
    std::atomic<unsigned> sigGen_{0};
    void listWork()
    {
        int tgt, trk, pop, lay;
        unsigned gen, sgen;
        { std::lock_guard<std::mutex> l(asMutex_); tgt = asTargetKnob_; trk = asTrackKnob_; pop = populatedTracks_; gen = populateGen_; lay = asLayerKnob_; sgen = searchGen_; }
        const unsigned sg = sigGen_.load();
        if (tgt == lwTgt_ && trk == lwTrk_ && pop == lwPop_ && gen == lwGen_ && sg == lwSig_ && lay == lwLayer_ && sgen == lwSearch_) return;
        const bool browsed = tgt != lwTgt_ || trk != lwTrk_ || pop != lwPop_ || gen != lwGen_ || lay != lwLayer_;
        const bool searched = sgen != lwSearch_;
        int own, had;
        { std::lock_guard<std::mutex> l(asMutex_); own = cvOwn(); had = prOwn_; }
        const bool rebuild = browsed || searched || own != had;
        lwTgt_ = tgt; lwTrk_ = trk; lwPop_ = pop; lwGen_ = gen; lwSig_ = sg; lwLayer_ = lay; lwSearch_ = sgen;
        if (rebuild)   // the list: only when what it shows changed (user 2026-12-16)
        {
            std::vector<PrE> e;
            bool nm = false;
            int key[4];
            buildList(e, nm, key, own);
            { std::lock_guard<std::mutex> l(asMutex_); prList_.swap(e); prOwn_ = own; for (int k = 0; k < 4; ++k) prKey_[k] = key[k]; }
            prNoMatch_.store(nm);
        }
        bool special;
        int n;
        { std::lock_guard<std::mutex> l(asMutex_); special = !unmeasuredType().empty(); n = (int)prList_.size(); }
        const int count = special ? 1 : n + 1;   // + [none]
        int hi = special ? -1 : 0;
        if (special && sigOn_.load() && sigMode_.load() == 1 && sigTrack_.load() == trk)   // user 2026-11-29: the LEARN-only row amber
        {
            std::lock_guard<std::mutex> l(asMutex_);
            const std::string& ty = trackType_[std::max(1, std::min(64, trk)) - 1];
            if (ty == "keygroup") hi = 0;
        }
        const int sInst = sigInst_.load(), sMode = sigMode_.load();
        const bool instOk = sMode == 2 ? tgt < 128 : browsedIs(tgt, trk, sInst);
        if (!special && sigOn_.load() && sigTrack_.load() == trk && instOk)
        {
            std::lock_guard<std::mutex> l(asMutex_);
            for (int k = 0; k < (int)prList_.size(); ++k) if (prList_[k].id == sigId_.load()) { hi = k + 1; break; }
        }
        trCount_.store(pop); prCount_.store(count); prHi_.store(hi);
        auto clampS = [](int s, int rows, int n) { return std::max(0, std::min(std::max(0, n - rows), s)); };
        int ps = prScroll_.load();
        if (searched) ps = 0;   // user 2026-12-16: a search shows the top of what matches
        else if (browsed) ps = hi > 0 ? hi : 0;   // the slot's parameter at the top, or the top of the list
        else if (hi >= 0) { if (hi < ps) ps = hi; else if (hi >= ps + kPrRows) ps = hi - kPrRows + 1; }
        prScroll_.store(clampS(ps, kPrRows, count));
        int ts = trScroll_.load(), t = rowOfTrack(trk);
        if (t >= 0 && t < pop) { if (t < ts) ts = t; else if (t >= ts + kTrRows) ts = t - kTrRows + 1; }
        trScroll_.store(clampS(ts, kTrRows, pop));
        for (int r = 0; r < kTrRows; ++r) notify_[trRowIdx(r)].store(true);
        for (int r = 0; r < kPrRows; ++r) notify_[prRowIdx(r)].store(true);
        notify_[kTrQS].store(true); notify_[kPrQS].store(true); notify_[kPrPage].store(true);
    }
    // direct-params (worker thread): LEARN polling and the name caches of the ASSIGN page
    void assignWork()
    {
        if (!pb_) return;
        buildLayers();   // user 2026-11-29: layer families for the keygroup Target (once)
        if (asArmed_.load())
        {
            if (!watching_) { pb_->watch_begin(); watching_ = true; }
            else
            {
                int tr = 0, in = 0, id = 0;
                float v = 0;
                const int rc = pb_->watch_poll(&tr, &in, &id, &v);
                if (rc == -1) pb_->watch_begin();
                else if (rc == 1)
                {
                    char ty[16] = {0}, pn[64] = {0};
                    const bool isFx = PB_INST_IS_INSERT(in);
                    if (pb_->track_info(tr, ty, sizeof ty, pn, sizeof pn) != 0 && fxt::api(pb_)) pb_->track_any(tr, ty, sizeof ty, pn, sizeof pn, nullptr);   // a return ...
                    if (isFx) in = tr <= 64 ? learnedInsert(tr, in) : -1;
                    if (!(isFx && in < 0) && !(in == 256 && std::strcmp(pn, "percSeq") == 0))   // our own knobs echo: not a move
                    {
                        if (tr >= 1 && tr <= 64)   // 2026-11-29: the learned track's type and text, also without POPULATE
                        {
                            std::lock_guard<std::mutex> l(asMutex_);
                            trackType_[tr - 1] = ty;   // review PB-15: also a stale entry (tracks renumbered since POPULATE)
                            trackText_[tr - 1] = pn[0] ? std::string(pn) : std::string(ty);
                        }
                        learnTrack_.store(tr); learnInst_.store(in); learnId_.store(id);
                        learnReady_.store(true, std::memory_order_release);
                        asArmed_.store(false);
                        pb_->watch_end(); watching_ = false;
                    }
                }
            }
        }
        else if (watching_) { pb_->watch_end(); watching_ = false; }
        // the knob texts: only when POPULATE was pressed (user, 2026-11-29: no fetch on a timer)
        if (!populateReq_.exchange(false)) return;
        const int n = pb_->track_count();
        std::array<std::string, 64> tt, ty64;
        std::vector<std::vector<std::string>> names(64);
        std::vector<std::vector<uint8_t>> autoFl(64);   // API 4: 1 = automatable; empty = unknown (show all)
        int plugTracks = 0;
        for (int i = 0; i < 64; ++i)
        {
            if (i >= n) { tt[i] = "-"; continue; }
            char ty[16] = {0}, pn[64] = {0};
            pb_->track_info(i + 1, ty, sizeof ty, pn, sizeof pn);
            tt[i] = pn[0] ? std::string(pn) : std::string(ty);   // user 2026-11-28: number + name (no "plugin")
            ty64[i] = std::strcmp(ty, "plugin") == 0 && std::strcmp(pn, "(empty)") == 0 ? std::string("empty") : std::string(ty);
            const int np = pb_->plug_param_count(i + 1);
            if (np > 0) ++plugTracks;
            for (int k = 0; k < np && k < 4096; ++k) { char nm[64] = {0}; pb_->plug_param_name(i + 1, k, nm, sizeof nm); names[i].emplace_back(nm); }
            if (pb_->version >= 4)   // only automatable parameters are targets (user 2026-12-11); -1 (unknown) counts as yes
                for (int k = 0; k < np && k < 4096; ++k) autoFl[i].push_back(pb_->plug_param_automatable(i + 1, k) != 0 ? 1 : 0);
        }
        std::array<fxt::TrackInserts, 64> fxIn;
        std::vector<int> fxList;
        const int rows = fetchInserts(n, tt, ty64, fxIn, fxList);
        char st[64];
        std::snprintf(st, sizeof st, "populated: %d tracks, %d plugins", n, plugTracks);
        { std::lock_guard<std::mutex> l(asMutex_); trackText_ = tt; trackType_ = ty64; plugNamesAll_.swap(names); plugAutoAll_.swap(autoFl); asStatus_ = st; asStatusT_ = Target(); populatedTracks_ = rows; storeInserts(fxIn, fxList); ++populateGen_; }
        popGenA_.fetch_add(1);   // user 2026-11-29: the audio thread re-checks Target (track types are known now)
        for (int r = 0; r < kTrRows; ++r) notify_[trRowIdx(r)].store(true);
        for (int r = 0; r < kPrRows; ++r) notify_[prRowIdx(r)].store(true);
        notify_[kAsText].store(true);
        for (int k = 0; k < 8; ++k) notify_[kLockName0 + k].store(true);
        notify_[kLaneName].store(true);
        notify_[kAsTrack].store(true); notify_[kAsParam].store(true);
    }
    // At most kMaxNotify reports to the host for each pass, round-robin from where the last pass
    // stopped; the rest go out in the next passes. Every report is an audioMasterAutomate, which the
    // MPC answers with a setParameter (Open MPC NOTES 2026-10-08); about 1,000 of them per second
    // made audio blocks late on the MPC One G2 (scalaSeq trace, 2026-11-21). Open MPC plugins also
    // bound their reports per pass (docs/SDK-PORTING.md). Measured on the MPC One G2 (gestureSeq, 2026-12-06):
    // each report costs the MPC's real-time audio thread about 70 us, so even 30 in one pass make a late block
    // (clicks). The reports trickle out: every kNotifyMs at most kMaxNotify (about 600 per second).
    static constexpr int kNotifyMs = 10, kMaxNotify = 6;
    int notifyPass()
    {
        int sent = 0, i = notifyCursor_;
        for (int k = 0; k < kNumAll && sent < kMaxNotify; ++k, i = (i + 1) % kNumAll)
            if (notify_[i].load(std::memory_order_relaxed) && notify_[i].exchange(false, std::memory_order_acquire))   /* review DM-14 / PS-8 / GS-8: read first, write only a set flag */
            {
                notifyHostParameterChanged(i);
#ifdef PERCSEQ_TEST
                testSent.push_back(i);
#endif
                ++sent;
            }
        notifyCursor_ = i;
        return sent;
    }
    int notifyCursor_ = 0;
#ifdef PERCSEQ_TEST
public:
    std::atomic<bool> testHoldNotify{false};   // the worker sends no reports (the test runs notifyPass)
    std::vector<int> testSent;                 // the parameters that notifyPass reported
    int testPending() const { int n = 0; for (int i = 0; i < kNumAll; ++i) n += notify_[i].load() ? 1 : 0; return n; }
    int testNotifyPass() { return notifyPass(); }
    void testSetCursor(int c) { notifyCursor_ = c; }
private:
#endif

    void deliver(const uint8_t* m)
    {
        alsa_.send(m);
#ifdef PERCSEQ_TEST
        std::lock_guard<std::mutex> l(testMutex_);
        testLog_.push_back({m[0], m[1], m[2]});
#endif
    }

    // ----- state ----------------------------------------------------------------------------------
    std::unique_ptr<Model> model_, saved_, staging_;
    std::unique_ptr<Tables[]> tables_;   // [2][kRows]: the playing set and the next sequence
    std::atomic<int> stState_{0};   // review PS-11: staging_ 0 idle, 1 being written (UI), 2 ready, 3 swapped in (audio)
    std::mutex savedMutex_;
    bool savedDirty_ = false, savedAll_ = true, viewDirty_ = true;
    uint32_t dirtyRows_ = 0;

    Pool pool_;
    SoundCtx sctx_;
    Engine engines_[kRows];
    double anchor_[kRows] = {}, invLoop_[kRows] = {}, ahead_[kRows] = {};
    bool empty_[kRows] = {};
    bool laneOn_[kRows] = {};                      // 2026-11-25: a CC lane of the row is on (cacheRows)
    bool anySndNext_ = false;                      // 2026-11-25: a hit of the playing sequence uses SND NEXT
    bool skip_[kRows] = {};                        // 2026-11-25: the row ticks once at the block end (idle)
#ifdef PERCSEQ_TEST
public:
    bool testNoSkip = false;                       // the per-sample path for every row (differential test)
    long testSkips = 0;                            // row-blocks ticked once (idle)
private:
#endif
    double laneSq_[kRows][kParamLanes] = {};          // 2026-11-25: its step length in quarter notes (cacheRows)
    bool rowLive_[kRows] = {}, rowPend_[kRows] = {}, rowStarted_[kRows] = {};   // 1.1: row on/off while playing
    int tIdx_ = 0, edSeq_ = 0, engSeq_ = 0, selRow_ = 0, sel_ = -1, viewStart_ = 0;
    int refRow_ = 0;         // 12d: the row of the first selected hit (with sel_)
    bool selChanged_ = false;   // 12d: the selected hits changed since the last refresh (Sel Row follows)
    int gRow_ = 0, gIdx_ = -1;   // 12d: the hit a roll gesture holds (the pressed or drawn hit)
    int hitSelPrev_ = 0;     // 12d: the Hit knob before a turn (nothing selected: up = first hit, down = last)
    // 2026-11-25: the drawing slots of the shown hits (refreshView): in use, row, start
    std::atomic<int> tCap_{7};   // 2026-11-25: Max Steps of the edited sequence, for the Steps text (UI thread)
    bool slotUsed_[kShown] = {};
    int slotRow_[kShown] = {};
    float slotSt_[kShown] = {};
    bool pendSwitch_ = false, wasPlaying_ = false;
    static constexpr int kMaxSeqEv = 16;
    struct SeqEv { int at = 0, seq = 0; };
    SeqEv seqEv_[kMaxSeqEv];
    int seqEvN_ = 0, padNote_ = 37;
    seqbus::Client seqBus_;   // seqSwitch
    float cursor_ = 0;
    double expectPpq_ = 0, barQ_ = 4.0, nowP_ = 0, lastP_ = 0;

    // output: timed queue, notes per row, CC states per sound row, note counts
    static constexpr int kMaxEv = 1024;
    Ev evq_[kMaxEv];
    int evN_ = 0;
    int rowNote_[kRows] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int curSound_[kRows] = {};
    float curVel_[kRows] = {};
    int revState_[kRows] = {};
    // 1.3: CC lanes and locks
    static constexpr long kNoStep = -2147483647L;
    double lnAnchor_[kRows] = {};
    long lnN_[kRows][kParamLanes];
    double lnLo_[kRows][kParamLanes] = {}, lnHi_[kRows][kParamLanes] = {}, lnSqC_[kRows][kParamLanes] = {};   // review PS-7: where lnN_ holds
    int lnIdx_[kRows][kParamLanes];
    int laneSent_[kRows][kParamLanes];   // direct-params: last value each lane set (-1 = none since stop)
    uint32_t rng_ = 0x9e3779b9u;
    int gLnLast_ = -1;
    int ccState_[kRows] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int noteCnt_[128] = {};
    // playheads: step changes wait for the song to reach them (the engines run ahead)
    static constexpr int kFifo = 16;
    struct StepFifo { double t[kFifo] = {}; int step[kFifo] = {}; int head = 0, n = 0; };
    StepFifo stepFifo_[kRows];
    int lastStep_[kRows] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int dispStep_[kRows] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};

    float lastSeen_[kNumAll];
    float computed_[kNumAll];
    bool primeOnly_ = false;
    bool trustRestored_ = false;
    int stagingView_[4] = {0, 0, 0, 0};
    std::atomic<int> tSel_{0}, tCount_{0}, tView0_{0}, tZoom_{16}, tPages_{1};
    std::atomic<int> tLnMode_{0}, tLnStep_{1}, tLnVal_{0};   // 2026-11-24: LANE knob texts
    long long lnKey_ = -1;   // 2026-11-24: the last LANE knob state that was shown
    int lnCur_[kRows][kParamLanes] = {};   // 2026-11-24: the cursor step of each row's CC lanes (not saved)
    std::atomic<bool> tMore_{false};
    std::atomic<int> tKept_{0};   // 2026-11-22: kept hits of the selected row
    std::atomic<int> tChOp_[kLanes] = {}, tChProb_[kLanes] = {}, tChAmt_[kLanes] = {};
    std::atomic<int> tRowNote_[kRows] = {};
    bool clearArmed_ = false;
    int pasteTo_ = -1;          // PASTE mode: the bit that waits for the copy (the clipboard was busy)
    uint32_t savedSeqs_ = 0;    // bits (other than the edited one) to copy for project saving
    double bitFlashMs_ = -1;   // when the paste / clear flash was set or first seen; -1 none
    double clearArmMs_ = 0;
    std::atomic<bool> notify_[kNumAll];
    // 2026-11-22: scratch lists for kept hits: Steps changes (audio thread), save and load (UI thread)
    Hit keptScratch_[kMaxHits], saveList_[kMaxHits], loadList_[kMaxHits];
    bool notifyPending_ = false;
    bool sendPending_ = false;
    uint64_t phLast_ = 0;   // review PS-6: the sample count of the last playhead update   // review PS-5: a paramBridge change waits in prRing_ for the MIDI thread

    int keyNote_[128];
    uint64_t sampleCount_ = 0;
    int previewNote_ = -1;
    double previewOffMs_ = 0;
    bool previewSent_ = false;

    // touch gestures: 0 roll, 1 ruler, 2 labels, 3 velocity lane, 4 FREE
    Touch touch_[5];
    int gMode_ = 0;           // roll: 0 none, 1 draw, 2 move, 3 length, 4 box (SELECT), 5 erase
    float gAnchor_ = 0, gEntryLen_ = 1;
    Hit gOrig_;
    int gOrigRow_ = 0;
    double copyLitMs_ = -1e9;   // 2026-11-26: COPY lit since
    int gView0_ = 0, gZoom0_ = 16, gAxis_ = 0, gVelHit_ = -1;
    bool gFlipped_ = false;
    // selection phase: UNDO (copies of the hit lists of the edited sequence; index kUndo = the open step), the group
    // scratch, the gesture state
    std::unique_ptr<UndoSnap[]> undo_;
    std::unique_ptr<GHit[]> gScratch_;
    int undoTop_ = 0, undoN_ = 0, undoKnob_ = -1;
    bool undoOpen_ = false;
    bool gGroup_ = false, gWasSel_ = false;   // the pressed hit: moves the selection; it was selected at the press
    int gEraseRow_ = 0;
    float gEraseX_ = 0;
    float gBox_[4] = {0, 0, 0, 0};            // box: press x, y and finger x, y (roll px, y from the bottom)
    double lastRollUpMs_ = -1e9;
    std::atomic<int> tSelN_{0};

    std::atomic<int> laneOp_[kLanes] = {};

    rt::TimedRing ring_;
    // direct-params: parameter changes from the audio thread to the MIDI thread, which hands them to paramBridge
    class ParamRing
    {
    public:
        bool push(int t, int i, int id, int v)
        {
            const uint32_t h = head_.load(std::memory_order_relaxed);
            if (h - tail_.load(std::memory_order_acquire) >= kSize) return false;
            M& m = buf_[h & (kSize - 1)];
            m.t = (int16_t)t; m.i = (int16_t)i; m.id = (int16_t)id; m.v = (uint16_t)v;
            head_.store(h + 1, std::memory_order_release);
            return true;
        }
        bool pop(int& t, int& i, int& id, int& v)
        {
            const uint32_t tl = tail_.load(std::memory_order_relaxed);
            if (tl == head_.load(std::memory_order_acquire)) return false;
            const M& m = buf_[tl & (kSize - 1)];
            t = m.t; i = m.i; id = m.id; v = m.v;
            tail_.store(tl + 1, std::memory_order_release);
            return true;
        }
    private:
        struct M { int16_t t, i, id; uint16_t v; };
        static constexpr uint32_t kSize = 2048;
        M buf_[kSize];
        std::atomic<uint32_t> head_{0}, tail_{0};
    };
    ParamRing prRing_;
    // direct-params: ASSIGN state
    mutable std::mutex asMutex_;
    std::array<std::string, 64> trackText_;
    std::atomic<unsigned> popGenA_{0};
    unsigned popGenSeen_ = 0;
    std::array<std::string, 64> trackType_;   // POPULATE: drum, plugin, keygroup, midi, cv, audio
    int lastDrumTgt_[16] = {};   // per slot: the last pad / Prog target before a plugin track was picked
    std::vector<std::vector<std::string>> plugNamesAll_;   // plugin parameter names per track (POPULATE)
    std::vector<std::vector<uint8_t>> plugAutoAll_;         // per track: 1 = automatable (POPULATE, API 4); empty = show all
    std::atomic<bool> populateReq_{false};
    std::string asStatus_;
    Target asStatusT_;   // under asMutex_: the target asStatus_ names (review PS-1: rebuilt when its name arrives)
    int asTargetKnob_ = 0, asTrackKnob_ = 1, asLayerKnob_ = 0, populatedTracks_ = 0;
    int asPickId_ = 0;            // the PARAM entry a touch picked (audio thread; applyAssign)
    std::string asSearch_;        // the search text (under asMutex_; reserved, no allocation on the audio thread)
    unsigned searchGen_ = 0;      // under asMutex_: counts search text changes
    skbd::Keyboard kbd_;          // the search keyboard (audio thread)
    std::atomic<int> trScroll_{0}, prScroll_{0};
    std::atomic<bool> asArmed_{false}, learnReady_{false};
    std::atomic<int> learnTrack_{0}, learnInst_{0}, learnId_{0};
    bool watching_ = false, rowsDirty_ = false;
    const PbApi* pb_ = nullptr;      // paramBridge (NULL: not loaded)
    double bpm_ = 120.0;
    rt::Wakeup wake_;
    alsa::Output alsa_;
    char clientName_[48] = {};
    islot::Slot slot_;   // review PS-14 / MPE-7: the instance number, given back after the destructor
    std::atomic<bool> quit_{false};
    std::thread worker_, midiThread_;
    rt::Wakeup wakeMidi_;

#ifdef PERCSEQ_TEST
public:
    std::mutex testMutex_;
    std::vector<std::array<uint8_t, 3>> testLog_;
    struct TestEmit { double t, at; int type, a, b; };
    struct TestParam { double t; int track, inst, id, val; };
    void testSetPb(const PbApi* a) { pb_ = a; }   // direct-params: a fake paramBridge
    tkey::Table& testKeys() { return keys_; }      // review PB-15
    void testRetrack() { retrackCaches(); }
    void testPopulated(int n) { std::lock_guard<std::mutex> l(asMutex_); plugNamesAll_.assign(64, {}); plugAutoAll_.assign(64, {}); populatedTracks_ = n; }
    std::vector<std::string> testPlugNames(int t) { std::lock_guard<std::mutex> l(asMutex_); return t >= 1 && t <= (int)plugNamesAll_.size() ? plugNamesAll_[(size_t)t - 1] : std::vector<std::string>(); }
    std::string testTrackText(int t) { std::lock_guard<std::mutex> l(asMutex_); return trackText_[(size_t)t - 1]; }
    void testLearn(int t, int in, int id) { learnTrack_.store(t); learnInst_.store(in); learnId_.store(id); learnReady_.store(true, std::memory_order_release); }
    Target testAsTgt() { return asTgt(false); }
    std::string testTargetName(const Target& t) { std::lock_guard<std::mutex> l(asMutex_); return targetName(t); }
    int testTrRows() { std::lock_guard<std::mutex> l(asMutex_); return populatedTracks_; }   // insert effects (2026-12-26)
    std::string testTrRow(int row) { std::lock_guard<std::mutex> l(asMutex_); return trackLabel(trackAtRow(row)); }
    void testPickParam(int k) { prScroll_.store(0); pickParam(k); }
    std::vector<std::string> testPrNames() { std::lock_guard<std::mutex> l(asMutex_); std::vector<std::string> v; for (auto& e : prList_) v.push_back(e.name); return v; }   // CV list (2026-12-28)
    std::string testPrLit() { const int h = prHi_.load(); if (h == 0) return "[none]"; std::lock_guard<std::mutex> l(asMutex_); return h > 0 && h <= (int)prList_.size() ? prList_[(size_t)h - 1].name : "-"; }
    void testPbSend(int t, int in, int id, int v) { pbSend(t, in, id, v); }   // 2026-11-29: All Layers
    std::vector<TestParam> testParams_;   // direct-params: parameter changes (time, resolved target, 0..1000)
    std::vector<TestEmit> testEmits_;   // emitted queue events (audio thread, test build only)
    struct TestStep { double t; int row, step; };
    std::vector<TestStep> testSteps_;
    Model& testModel() { return *model_; }
    // MATRIX (user 2026-12-17): the target of slot k of pad row r in sequence sq (its "Rr" matrix row, made if missing)
    int testNextRow() const { return nextRow(); }   // review PS-12
    std::mutex& testSavedMutex() { return savedMutex_; }   // review PS-9 / SS-9
    Target& testSlot(int sq, int r, int k)
    {
        MxRows& m = model_->seqs[sq].mx;
        const int sr = mxSrcRow(r, k);
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == sr) return m.t[j];
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == 0 && !m.t[j].on()) { m.c[j] = mmx::RowCfg(); m.c[j].src = (uint8_t)sr; m.t[j] = Target(); return m.t[j]; }
        static Target none;
        return none;
    }
    int testMxOf(int sq, int r, int k)   // the matrix row of slot k of pad row r, or -1
    {
        const MxRows& m = model_->seqs[sq].mx;
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == mxSrcRow(r, k)) return j;
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == mxSrcAll(k)) return j;
        return -1;
    }
    Target testSlotGet(int sq, int r, int k)   // read only: the row's own source first, then the All rows source
    {
        const MxRows& m = model_->seqs[sq].mx;
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == mxSrcRow(r, k)) return m.t[j];
        for (int j = 0; j < mmx::kRows; ++j) if (m.c[j].src == mxSrcAll(k)) return m.t[j];
        return Target();
    }
    int testSel() const { return sel_; }
    int testSelRow() const { return selRow_; }
    Hit* testScratch() { return keptScratch_; }
    float testCursor() const { return cursor_; }
    int testViewStart() const { return viewStart_; }
    int testEdSeq() const { return edSeq_; }
    int testEngSeq() const { return engSeq_; }
    int testDispStep(int r) const { return dispStep_[r]; }
    float testComputed(int i) const { return computed_[i]; }
    void testSaveAll() { savedAll_ = true; }
    int testChoice(int i) const { return choiceAt(i); }
#endif
};

#ifdef PERCSEQ_TRACE
PSQ_TRACE_ENTRY(PercSeq)
#else
MPC_PLUGIN_ENTRY(PercSeq)
#endif
