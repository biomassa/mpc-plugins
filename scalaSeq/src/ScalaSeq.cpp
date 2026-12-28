// scalaSeq - an MPC instrument plugin by blackdingus
//
// A monophonic pitch and gate sequencer for Scala tunings: a port of dingus.pitchGateSeq
// (Max: pgRoll.js editor + gen~ engine). It makes no sound. It plays its notes as MIDI through
// its own ALSA port ("scalaSeq MIDI Out"): the nearest 12-TET note plus a pitch bend, each new
// note on the next of its output channels, so keygroup and OPx-4 tracks play them in tune.
//
// Signal flow
//   MPC song position -> loop phase -> Engine::tick() per sample (gate, velocity, pitch, step)
//     -> MIDI: note on at a gate rise, note off at a fall, pitch bend for glides
//     -> lock-free queue -> MIDI thread (real-time priority) -> ALSA sequencer port
//   Pads / keys on this track: step entry at the cursor (when Step Entry is on) and preview.
//
// The SEQ page (2.0) is a piano roll drawn from XYPad markers that the plugin places through
// display parameters. Touch comes from invisible XYPads whose handles use ResetOnGestureEnd:
// the MPC returns both values to 0 when the finger lifts, so press, drag and release are exact.
//   roll:   press-drag on empty = draw a note; on a note: body = move, right third = length;
//           double tap = delete
//   ruler:  drag sideways = scroll, up/down = zoom (Steps/Page)
//   labels: drag up/down = scroll the rows
//   lane:   drag a velocity bar = velocity
//   FREE:   while held (second finger), drags do not snap
//
// Threads
//   audio thread: owns the 32 sequences, applies knob and touch edits, runs the engine, computes
//                 the display values.
//   MIDI thread:  sends the queued MIDI to ALSA.
//   worker:       loads scale files and tells the host which display values changed.
//   UI thread:    project save / load (a copy made by the audio thread; applied in reset()).

#include "mpc_plugin.h"
#ifdef SCALASEQ_TRACE
#include "trace.h"
#endif
#include "seq_engine.h"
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
#include "../../common/scale_files.h"   // the shared tuning folder /storage/Scales (3.2.0)
#include "../../common/finger_list.h"   // the SCALE list in the pop-up panel (3.2.0)
#include "../../common/rel_knob.h"   // Q-Links that step: the clicks of a turn

#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#if defined(__linux__)
  #include <pthread.h>
  #include <sched.h>
#endif

namespace {

using namespace seq;

constexpr int kRows = 16;
constexpr int kShown = 32;          // notes drawn exactly on one screen
constexpr int kPieces = 11;         // bar pieces of 1, 2, 4 ... 1024 px
constexpr int kGaps = 7;            // ratchet gaps per note (8 ratchets)
// 2026-11-25: ratchet hits of the selected note: 4 brightness steps x 8 hits; pieces of hit k
constexpr int kHitLevels = 4, kHitSet = 73;
constexpr int hitPieces(int k) { return k == 0 ? 10 : 9; }
constexpr int hitOffset(int k) { return k == 0 ? 0 : 10 + (k - 1) * 9; }
const float kHitOpacity[kHitLevels] = {0.30f, 0.55f, 0.80f, 1.0f};
constexpr int kStepLines = 65, kSnapLines = 89, kGrpLines = 65, kNums = 64;

constexpr int kTrRowsN = 11, kPrRowsN = 11, kBarPieces = 10;   // 2026-11-28 (user): list rows; position bar pieces
constexpr int kTrRowsV = 10, kPrRowsV = 10;   // 2026-11-28 (user): rows on the page at 34 px (the parameters above stay)
constexpr int kTrRowsShown = 4;   // user 2026-12-16: TRACK shows 4 rows (LAYER under it); Track Sel 5-10 stay, unused

enum ParamIndex
{
    // SETUP
    kVelocity = 0, kSteps, kRangeStart, kRangeEnd, kSwing, kRate, kDirection, kSnap,
    kScale, kRoot, kRootTune, kFirstCh, kVoices, kBendUp, kBendDown, kCurve, kPtnMode,
    kGroup, kZoom, kPadNote,
    // NOTE (knobs)
    kNoteSel, kDeg, kPeriod, kMove, kLen, kNudge, kVel, kGlide, kRatch, kFade, kDuty,
    kCursor, kEntryLen, kStepEntry, kDelete,
    // VIEW (knobs)
    kViewLow, kViewStart, kSequence,
    // CHANCE: 4 lanes x (op, prob, ptn, amount)
    kLane0,
    // MASK
    kMask0 = kLane0 + 4 * kLanes,
    // texts (written by the plugin)
    kLastKey = kMask0 + 31, kDegText, kViewText, kFreeLit,
    // touch surfaces (ResetOnGestureEnd: 0, 0 = no finger)
    kRollTX, kRollTY, kRulTX, kRulTY, kLabTX, kLabTY, kVelTX, kVelTY, kFreeTX, kFreeTY,
    // display markers (written by the plugin)
    kLineY, kPlayX, kCursorX, kEndX,
    kRowLine0, kPerLine0 = kRowLine0 + 17, kLab0 = kPerLine0 + 3,
    kStepLine0 = kLab0 + 31 * 3, kSnapLine0 = kStepLine0 + kStepLines, kGrpLine0 = kSnapLine0 + kSnapLines,
    kNumX0 = kGrpLine0 + kGrpLines,
    kNoteY0 = kNumX0 + kNums, kPieceX0 = kNoteY0 + kShown, kNotchX0 = kPieceX0 + kShown * kPieces,
    kGapX0 = kNotchX0 + kShown, kGlideX0 = kGapX0 + kShown * kGaps, kChanceX0 = kGlideX0 + kShown,
    kSelY = kChanceX0 + kShown, kSelPieceX0, kSelNotchX = kSelPieceX0 + kPieces,
    kVelX0, kVelY0 = kVelX0 + kShown, kSelVelX = kVelY0 + kShown, kSelVelY,
    // 2.3: chance lanes of the selected note as text (SEQ page), clear switches (SETUP page) (review SS-16: MIDI Delay removed)
    kChanceText0, kClearNote = kChanceText0 + kLanes, kClearAll,
    // 2.3.1: the selected note's marks, drawn above its highlight
    kSelGapX0, kSelGlideX = kSelGapX0 + kGaps, kSelChanceX,
    // 2.6: which drawn list is open (0 = none): Entry Len, Op 1-4, PTN 1-4, Rate, Scale
    kListOpen,
    // 2.7: momentary < > buttons of the step controls on the NOTE page (Note, Move, Length)
    kNotePrev, kNoteNext, kMovePrev, kMoveNext, kLenPrev, kLenNext,
    // 2.8: RATE: rate mode of the edited sequence; LOCK: the selected note's locks, the sequence's lock CCs
    kRMode, kRRatio, kRFine, kLock0,
    // 2.8: LANE: which lane is shown (VEL, CC 1, CC 2) and the shown CC lane of the edited sequence
    kLaneSel = kLock0 + 4, kLnSteps,   // review SS-16: Lock CC 1-4, Lane CC removed
    kLnRate, kLnMode, kLnRatio, kLnFine, kLnDir, kLnRest,
    // 2.8: LANE display: the lane's current step (a line) and a thin bar at each step of the view
    kLnPlayX, kLnBarX0, kLnBarY0 = kLnBarX0 + kMaxSteps,
    // 2.8: copy, paste and clear (BITS page, user 2026-12-15: COPY one touch; PASTE and CLEAR modes)
    kSeqCopy = kLnBarY0 + kMaxSteps, kSeqPaste, kSeqClear,
    // 2026-11-22: "+N kept" (notes outside Steps), at the right end of the ruler
    kKeptText = kSeqClear + 1,   // review SS-16: the SEND buttons are removed
    // 2026-11-24: LANE drawing knobs (CC lane: step and value; VEL: note and VEL) and the lane cursor marker
    kLnStep, kLnValue, kLnCurX,
    // 2026-11-25: < > of the Lane Step control (LANE page, column 1)
    kLnPrev, kLnNext,
    // 2026-11-25 (user): the selected note's ratchet hits on the roll, as in the Max roll: one marker set per
    // brightness step (kHitLevels) and hit (8); hit 1 has 10 pieces (up to 1023 px), hits 2-8 have 9
    kHitX0,
    // 2026-11-26 (user): SEQ header COPY (the selected note) and PASTE (armed; the next roll touch places it)
    kNoteCopy = kHitX0 + 4 * 73, kNotePaste,
    // direct-params: locks 5-8 of the selected note, the paramBridge status text
    kLock4, kPbStatus = kLock4 + 4,
    // direct-params: ASSIGN page: which slot of the edited sequence, its mode and target, LEARN, the status text
    kAsSlot, kAsMode, kAsTrack, kAsTarget, kAsParam, kAsLearn, kAsText, kAsPopulate,
    // direct-params (user 2026-11-29): the Track and Param lists: row texts, row touches, page buttons
    kTrRow0, kPrRow0 = kTrRow0 + 6,
    // 2026-11-28 (user): finger-scrolled lists (review SS-16: the old pick and UP / DOWN parameters are removed): the
    // touch pads, the rows beyond 6 / 10, the position bar pieces (x, y of each)
    kLtTX = kPrRow0 + 10, kLtTY, kLpTX, kLpTY,
    kTrRowX0, kPrRowX0 = kTrRowX0 + (kTrRowsN - 6), kTrBar0 = kPrRowX0 + (kPrRowsN - 10),
    kPrBar0 = kTrBar0 + 2 * kBarPieces,
    // 2026-11-28 round 3 (user): the picked rows (amber), the Q-Link scroll knobs, the assign panel, REV / CC
    kTrSel0 = kPrBar0 + 2 * kBarPieces, kPrSel0 = kTrSel0 + kTrRowsV, kTrQS = kPrSel0 + kPrRowsV, kPrQS,
    kAsOpen, kAsTitle, kAsOp, kLaneAs, kLockAs0, kParRest = kLockAs0 + 8, kAsHint,
    // user 2026-11-28: assigned slots: lock / lane target names, amber ASSIGN, the pad marks
    kLockName0, kLaneName = kLockName0 + 8, kLockOn0, kLaneOn = kLockOn0 + 8, kLaneMark0, kOpMark0 = kLaneMark0 + 4,
    // user 2026-11-29 (parity with percSeq): Target hidden (always Plug) while the browsed track is a plugin track
    kTgtOn = kOpMark0 + 2,
    // selection phase (user 2026-12-05): the roll tool (DRAW / SELECT / ERASE), the header actions ALL, DEL, UNDO, DUP
    // (COPY and PASTE are Copy Note / Paste Note), "SEL n", a bracket per drawn note, the box corners (x, y of each arm)
    kTool, kSelAll, kSelDel, kSelUndo, kSelDup, kSelText,
    kMarkX0, kBoxX0 = kMarkX0 + kShown,
    // 3.2.0 (user 2026-12-06): the SCALE list in the OUTPUT pop-up: the name in use (the Scale cell), the rows (text),
    // the picked row, the touch pad (ResetOnGestureEnd) and the position bar (common/finger_list.h)
    kScName = kBoxX0 + 8,
    kScRow0,
    kScSel0 = kScRow0 + 8,
    kScTX = kScSel0 + 8, kScTY,
    kScBar0,
    kPrPage = kScBar0 + 2 * flist::kBarPieces,   // user 2026-12-12: PARAM list scroll by a page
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
    kNumParams = kMxFirst         // the parameters before the MATRIX block
};
constexpr int kMx0 = kMxFirst;
#include "../../common/mod_matrix_params.h"
constexpr int kMxHelp0 = kMx0 + kMxCore;   // the MATRIX Q-Links' helpers
constexpr int kNumAll = kMxHelp0 + kMxHelpN;   // every parameter
constexpr int kScRows = 8;   // rows of the SCALE list (user 2026-12-06)
constexpr int kFirstEdit = kSteps, kLastEdit = kSequence;
// direct-params: parameter index of lock k (0-3 kept from 2.8, 4-7 appended)
constexpr int lockParam(int k) { return k < 4 ? kLock0 + k : kLock4 + (k - 4); }
// 2.5: MIDI notes 60-91 on this track select sequences 1-32 (fixed). The 16 pad rows (Pad 1 Note
// .. +15) must not overlap them, so Pad 1 Note cannot be 45-91.
constexpr int kSeqNote0 = 60;
constexpr int kPadLowMax = kSeqNote0 - kRows, kPadHighMin = kSeqNote0 + kSeqs;   // 44 and 92
inline bool padNoteOk(int v) { return v <= kPadLowMax || v >= kPadHighMin; }

// ---- SEQ page geometry in pixels (must match skin/make_skin.py) -------------------------------
constexpr float kGW = 880, kGH = 540;            // the roll (2.8: + the old velocity lane, was 476)
constexpr float kPARK = 40;                      // masked strip right of the roll (parked lines)
constexpr float kPARKT = 44;                     // labels / row lines park above the roll (masked)
constexpr float kOFF = 1100;                     // x-parked markers: pad starts kOFF px left of the roll
constexpr float kNoteH = 24;
constexpr float kNotchW = 4, kGapW = 2, kBadgeW = 16, kNumW = 40, kVelW = 5, kVelH = 250, kFreeW = 272;   // 2.8: kVelH = the LANE page lane height
// 2026-11-25 (user): the LANE page lane starts at Q-Link column 2 and runs to the right edge (918 px). It shows
// the SEQ view (View Start, Steps/Page) like the roll; lane x = roll x * kLK.
constexpr float kLW = 918, kLK = kLW / kGW;
constexpr float kRulerPadH = 2628;               // ruler touch pad height (tall, so drags have room)
constexpr float kMinLinePx = 10;                 // snap lines closer than this are hidden
constexpr float kNumMinPx = 30;                  // ruler numbers at least this far apart
constexpr float kDragPx = 6;                     // a touch that moves less is a tap
// selection phase (user 2026-12-05, measured with touchProbe 1.2): a tap takes a note at its pitch within tolPx() of its
// body; a jump of more than kJumpPx between two reports, or a press less than kRepressMs after a release, is a second
// finger (C9): the gesture is cancelled
constexpr float kTolPx = 21, kJumpPx = 40;
constexpr double kRepressMs = 15;
constexpr int kUndo = 8;                                  // UNDO steps
constexpr float kMarkW = 19, kArmL = 22, kArmT = 4;       // the bracket; the box corner arms
constexpr float kZoomPx = 12;                    // ruler: px of vertical drag for one step of zoom
const float kRateQ[8] = {0.125f, 1.0f / 6, 0.25f, 1.0f / 3, 0.5f, 1.0f, 2.0f, 4.0f};
const int kSnapDiv[6] = {1, 2, 3, 4, 6, 8};
const float kEntryLens[9] = {0.125f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f};
const char* kBuiltin12 = "! built-in\n12-EDO\n12\n100.\n200.\n300.\n400.\n500.\n600.\n700.\n800.\n900.\n1000.\n1100.\n2/1\n";

struct Model
{
    Sequence seqs[kSeqs];
    bool mask[kMaxMask];
    Model() { for (bool& m : mask) m = true; }
};

// One touch surface: the two ResetOnGestureEnd values. Both 0 = no finger. On lift the MPC
// resets x first, then y: one value at 0 = the lift has begun (ignored).
struct Touch
{
    bool down = false, dragged = false;
    bool cancelled = false;  // C9: a second finger; nothing happens until the lift
    float x = 0, y = 0;      // last position (0..1)
    float x0 = 0, y0 = 0;    // press position
    double t0 = 0;
};

std::atomic<uint64_t> g_instances{0};   // review PS-14 / MPE-7: the numbers in use (common/instance_slot.h)
// 2.8: the copied sequence, shared by all scalaSeq instances (lost when the MPC app restarts)
Sequence g_clip;
const Sequence kEmptySeq{};   // review PS-3 / SS-3: CLEAR copies from here (not from a temporary on the audio thread's stack)
// 2026-11-26 (user): the copied note (SEQ header COPY) and its Nudge (start minus its Snap line), shared by
// all scalaSeq instances
// selection phase: the copied notes (the selection, or the selected note); off = the earliest note's start minus its
// Snap line (its Nudge)
struct NoteClip { int n = 0; float off = 0; Note h[kMaxNotes]; };
NoteClip g_noteClip;
std::atomic<bool> g_noteClipHas{false};
std::mutex g_noteClipMutex;
bool g_clipHas = false;
std::mutex g_clipMutex;

} // namespace

class ScalaSeq : public mpc::Plugin
{
public:
    ScalaSeq() : mpc::Plugin(makeInfo()), model_(new Model), saved_(new Model), staging_(new Model),
                 tables_(new Tables[2]), undo_(new UndoSnap[kUndo + 1]), gScratch_(new Note[kMaxNotes])
    {
        // 3.2.0: the scales come from the shared folder, the built-in 12-EDO first (common/scale_files.h)
        scales_ = scales::scaleList(rt::sharedScalesDir());
        scL_.rows = kScRows; scL_.count = (int)scales_.size();
        auto num = [](const char* a, int i) { return std::string(a) + std::to_string(i + 1); };

        // SETUP
        addParam(mpc::floatParam ("velocity",  "Velocity",   1, 200, 100, "%", 0));
        addParam(mpc::intParam   ("steps",     "Steps",      1, kMaxSteps, 16));
        addParam(mpc::intParam   ("rstart",    "Range Start", 1, kMaxSteps, 1));
        addParam(mpc::intParam   ("rend",      "Range End",  1, kMaxSteps, 16));
        addParam(mpc::floatParam ("swing",     "Swing",      50, 75, 50, "%", 0));
        addParam(mpc::choiceParam("rate",      "Rate",       {"1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4", "1/2", "1 bar"}, 2));
        addParam(mpc::choiceParam("direction", "Direction",  {"Fwd", "Rev", "Rnd"}, 0));
        addParam(mpc::choiceParam("snap",      "Snap",       {"1", "1/2", "1/3", "1/4", "1/6", "1/8"}, 3));
        addParam(mpc::intParam   ("scale",     "Scale",      1, scales::kMaxEntries, 1));   // list entry (1 = 12-EDO), 3.2.0
        addParam(mpc::intParam   ("root",      "Root",       0, 127, 60));
        addParam(mpc::floatParam ("roottune",  "Root Tune",  -100, 100, 0, "ct", 1));
        addParam(mpc::intParam   ("firstch",   "Out Ch",     1, 16, 1));
        addParam(mpc::intParam   ("voices",    "Voices",     1, 16, 4));
        addParam(mpc::intParam   ("bendup",    "Bend Up",    1, 24, 24, "st"));
        addParam(mpc::intParam   ("benddown",  "Bend Down",  1, 24, 24, "st"));
        addParam(mpc::choiceParam("curve",     "Curve",      {"Sym", "OPx-4"}, 0));
        addParam(mpc::choiceParam("ptnmode",   "PTN Count",  {"Loops", "Bars"}, 0));
        addParam(mpc::intParam   ("group",     "Group",      0, 64, 0));
        addParam(mpc::intParam   ("zoom",      "Steps/Page", 1, kMaxSteps, 16));
        addParam(mpc::intParam   ("padnote",   "Pad 1 Note", 0, 127, 37));
        // NOTE: knobs with 64 values or fewer (the MPC gives a knob about 128 positions)
        addParam(mpc::intParam   ("note",      "Note",       1, 64, 1));
        addParam(mpc::intParam   ("degree",    "Degree",     0, 63, 0));   // spread over the degrees of the scale mask
        addParam(mpc::intParam   ("period",    "Period",     -4, 4, 0));
        addParam(mpc::intParam   ("move",      "Move",       0, 63, 0));   // snap steps
        addParam(mpc::intParam   ("length",    "Length",     1, 64, 1));   // snap steps
        addParam(mpc::intParam   ("nudge",     "Nudge",      -32, 31, 0)); // 1/96 step
        addParam(mpc::floatParam ("vel",       "VEL",        0, 100, 100, "%", 0));
        addParam(mpc::floatParam ("glide",     "GLIDE",      0, 1, 0, "st", 2));
        addParam(mpc::intParam   ("ratch",     "RATCH",      1, 8, 1));
        addParam(mpc::intParam   ("fade",      "FADE",       -50, 50, 0));
        addParam(mpc::floatParam ("duty",      "DUTY",       0.05f, 0.95f, 0.5f, "", 2));
        addParam(mpc::floatParam ("cursor",    "Cursor",     0, kMaxSteps, 0, "st", 2));
        addParam(mpc::choiceParam("entrylen",  "Entry Len",  {"1/8", "1/4", "1/2", "3/4", "1", "1.5", "2", "3", "4"}, 4));
        addParam(mpc::boolParam  ("stepentry", "Step Entry", false));
        addParam(mpc::boolParam  ("delete",    "Delete",     false));
        // VIEW
        addParam(mpc::intParam   ("viewlow",   "View Low",   -32, 31, 0));
        addParam(mpc::intParam   ("viewstart", "View Start", 1, kMaxSteps, 1));
        addParam(mpc::intParam   ("sequence",  "Bit",        1, kSeqs, 1));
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
            addParam(mpc::intParam(("amt" + n).c_str(), ("Amount " + n).c_str(), 0, 127, 0));   // 2026-11-28 (user): 0-127, as percSeq
        }
        // MASK
        for (int d = 0; d < 31; ++d)
            addParam(mpc::boolParam(("mask" + std::to_string(d)).c_str(), ("Deg " + std::to_string(d)).c_str(), true));
        // texts
        addParam(mpc::intParam   ("lastkey",   "Last Note",  0, 127, 0));
        addParam(mpc::floatParam ("degtext",   "Deg Text",   0, 1, 0, "", 3));
        addParam(mpc::floatParam ("viewtext",  "View Text",  0, 1, 0, "", 3));
        addParam(mpc::floatParam ("freelit",   "Free Lit",   0, 1, 1, "", 4));   // 1 = parked off the right edge
        // touch surfaces
        const char* tn[5] = {"roll", "ruler", "labels", "lane", "free"};
        for (int t = 0; t < 5; ++t)
        {
            addParam(mpc::floatParam((std::string(tn[t]) + "tx").c_str(), (std::string("Touch ") + tn[t] + " X").c_str(), 0, 1, 0, "", 4));
            addParam(mpc::floatParam((std::string(tn[t]) + "ty").c_str(), (std::string("Touch ") + tn[t] + " Y").c_str(), 0, 1, 0, "", 4));
        }
        // display markers
        auto disp = [&](const std::string& id, const std::string& name, float def) { addParam(mpc::floatParam(id.c_str(), name.c_str(), 0, 1, def, "", 4)); };
        disp("liney", "Line Y", 0.5f);
        disp("playx", "Play X", 1); disp("cursorx", "Cursor X", 1); disp("endx", "End X", 1);
        for (int i = 0; i < 17; ++i) disp(num("rowline", i), num("Row Line ", i), 1);
        for (int i = 0; i < 3; ++i) disp(num("perline", i), num("Per Line ", i), 1);
        for (int d = 0; d < 31; ++d)
            for (int k = 0; k < 3; ++k)
                disp("lab" + std::to_string(d) + "_" + std::to_string(k + 1), "Lab " + std::to_string(d) + "." + std::to_string(k + 1), 1);
        for (int i = 0; i < kStepLines; ++i) disp(num("stepline", i), num("Step Line ", i), 1);
        for (int i = 0; i < kSnapLines; ++i) disp(num("snapline", i), num("Snap Line ", i), 1);
        for (int i = 0; i < kGrpLines; ++i) disp(num("grpline", i), num("Grp Line ", i), 1);
        for (int i = 0; i < kNums; ++i) disp(num("numx", i), num("Num X ", i), 0);
        for (int j = 0; j < kShown; ++j) disp(num("notey", j), num("Note Y ", j), 0);
        for (int j = 0; j < kShown; ++j)
            for (int k = 0; k < kPieces; ++k) disp("piece" + std::to_string(j + 1) + "_" + std::to_string(k), "Piece " + std::to_string(j + 1) + "." + std::to_string(k), 0);
        for (int j = 0; j < kShown; ++j) disp(num("notchx", j), num("Notch X ", j), 0);
        for (int j = 0; j < kShown; ++j)
            for (int k = 0; k < kGaps; ++k) disp("gap" + std::to_string(j + 1) + "_" + std::to_string(k + 1), "Gap " + std::to_string(j + 1) + "." + std::to_string(k + 1), 0);
        for (int j = 0; j < kShown; ++j) disp(num("glidex", j), num("Glide X ", j), 0);
        for (int j = 0; j < kShown; ++j) disp(num("chancex", j), num("Chance X ", j), 0);
        disp("sely", "Sel Y", 0);
        for (int k = 0; k < kPieces; ++k) disp("selpiece" + std::to_string(k), "Sel Piece " + std::to_string(k), 0);
        disp("selnotchx", "Sel Notch X", 0);
        for (int j = 0; j < kShown; ++j) disp(num("velx", j), num("Vel X ", j), 0);
        for (int j = 0; j < kShown; ++j) disp(num("vely", j), num("Vel Y ", j), 0);
        disp("selvelx", "Sel Vel X", 0); disp("selvely", "Sel Vel Y", 0);
        // 2.1: MIDI goes out scheduled at the exact time of its sample, plus this delay
        for (int l = 0; l < kLanes; ++l) disp(num("chancetext", l), num("Chance ", l), 0);
        addParam(mpc::boolParam  ("clearnote", "Clear Ops",  false));   // clears the chance lanes of the selected note
        addParam(mpc::boolParam  ("clearall",  "Clear All Ops", false));   // 1st touch arms, 2nd touch within 3 s clears all
        for (int k = 0; k < kGaps; ++k) disp("selgap" + std::to_string(k + 1), "Sel Gap " + std::to_string(k + 1), 0);
        disp("selglidex", "Sel Glide X", 0); disp("selchancex", "Sel Chance X", 0);
        addParam(mpc::intParam   ("listopen",  "List Open",  0, 14, 0));   // 2.8: + Ratio, Lane Rate, Lane Ratio
        // 2.7: momentary step buttons (the plugin sets them back to off); appended, so old projects keep their indices
        addParam(mpc::boolParam  ("noteprev",  "Note Prev",  false));
        addParam(mpc::boolParam  ("notenext",  "Note Next",  false));
        addParam(mpc::boolParam  ("moveprev",  "Move Prev",  false));
        addParam(mpc::boolParam  ("movenext",  "Move Next",  false));
        addParam(mpc::boolParam  ("lenprev",   "Len Prev",   false));
        addParam(mpc::boolParam  ("lennext",   "Len Next",   false));
        // 2.8 (appended)
        {
            std::vector<std::string> ratios, mrates{"1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4", "1/2", "1 bar"};
            for (int k = 0; k < kNumRatios; ++k) ratios.push_back(ratioNames()[k]);
            auto nm = [](const char* a, int k) { return std::string(a) + std::to_string(k + 1); };
            addParam(mpc::choiceParam("rmode",     "Rate Mode",  {"Musical", "Ratio"}, 0));
            addParam(mpc::choiceParam("rratio",    "Ratio",      ratios, kDefRatio));
            addParam(mpc::intParam   ("rfine",     "Fine",       -10, 10, 0));
            for (int k = 0; k < 4; ++k) addParam(mpc::intParam(nm("lock", k).c_str(), nm("Lock ", k).c_str(), -1, kValMax, -1));
            addParam(mpc::choiceParam("lanesel",   "Lane",       {"VEL", "L1", "L2", "L3", "L4"}, 0));
            addParam(mpc::intParam   ("lnsteps",   "Lane Steps", 1, kMaxSteps, 16));
            addParam(mpc::choiceParam("lnrate",    "Lane Rate",  mrates, kDefLaneRate));
            addParam(mpc::choiceParam("lnmode",    "Lane Mode",  {"Musical", "Ratio"}, 0));
            addParam(mpc::choiceParam("lnratio",   "Lane Ratio", ratios, kDefRatio));
            addParam(mpc::intParam   ("lnfine",    "Lane Fine",  -10, 10, 0));
            addParam(mpc::choiceParam("lndir",     "Lane Dir",   {"Fwd", "Rev", "Rnd"}, 0));
            addParam(mpc::intParam   ("lnrest",    "Rest",       0, kValMax, 500));
            addParam(mpc::floatParam ("lnplayx",   "Lane Play X", 0, 1, 1, "", 4));
            for (int k = 0; k < kMaxSteps; ++k) addParam(mpc::floatParam(nm("lnbarx", k).c_str(), nm("Lane Bar X ", k).c_str(), 0, 1, 0, "", 4));
            for (int k = 0; k < kMaxSteps; ++k) addParam(mpc::floatParam(nm("lnbary", k).c_str(), nm("Lane Bar Y ", k).c_str(), 0, 1, 0, "", 4));
            addParam(mpc::boolParam  ("seqcopy",   "Copy",       false));
            addParam(mpc::boolParam  ("seqpaste",  "Paste",      false));
            addParam(mpc::boolParam  ("seqclear",  "Clear Bit",  false));
            addParam(mpc::floatParam ("kepttext",  "Kept Text",  0, 1, 0, "", 4));
            // 2026-11-24: LANE drawing knobs and the cursor marker
            addParam(mpc::intParam   ("lnstep",    "Lane Step",  1, kMaxSteps, 1));
            addParam(mpc::intParam   ("lnvalue",   "Lane Value", 0, kValMax, 500));
            addParam(mpc::floatParam ("lncurx",    "Lane Cur X", 0, 1, 0, "", 4));
            addParam(mpc::boolParam  ("lnprev",    "Lane Prev",  false));   // 2026-11-25: < > of Lane Step
            addParam(mpc::boolParam  ("lnnext",    "Lane Next",  false));
            // 2026-11-25: ratchet hits of the selected note (x-park values of the pieces)
            for (int l = 0; l < kHitLevels; ++l)
                for (int k = 0; k < 8; ++k)
                    for (int pc = 0; pc < hitPieces(k); ++pc)
                    {
                        const std::string sfx = std::to_string(l + 1) + "." + std::to_string(k + 1) + "." + std::to_string(pc);
                        addParam(mpc::floatParam(("hitx" + sfx).c_str(), ("Hit X " + sfx).c_str(), 0, 1, 0, "", 4));
                    }
        addParam(mpc::boolParam  ("notecopy",  "Copy Note",  false));
        addParam(mpc::boolParam  ("notepaste", "Paste Note", false));
        for (int k = 4; k < kLocks; ++k) addParam(mpc::intParam(nm("lock", k).c_str(), nm("Lock ", k).c_str(), -1, kValMax, -1));
        disp("pbstatus", "paramBridge", 0);
        addParam(mpc::choiceParam("asslot",   "Slot",       {"L1", "L2", "L3", "L4", "Lock 1", "Lock 2", "Lock 3", "Lock 4",
                                                             "Lock 5", "Lock 6", "Lock 7", "Lock 8", "PARAM", "P MAX", "15", "16",
                                                             "17", "18", "19", "20", "21", "22", "23", "24", "25", "26", "27", "28",
                                                             "29", "30", "31", "32"}, 0));   // = the MATRIX row (user 2026-12-17)
        addParam(mpc::choiceParam("asmode",   "Mode",       {"Off", "Fixed"}, 0));
        addParam(mpc::intParam   ("astrack",  "Track",      1, 64, 1));
        addParam(mpc::intParam   ("astarget", "Target",     0, 133, 0));
        addParam(mpc::intParam   ("asparam",  "Param",      0, 4095, 0));
        addParam(mpc::boolParam  ("aslearn",  "Learn",      false));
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
        addParam(mpc::choiceParam("asop",     "As Op",      {"PARAM", "P MAX"}, 0));
        addParam(mpc::boolParam  ("laneas",   "Lane Assign", false));
        for (int k = 0; k < 8; ++k) addParam(mpc::boolParam(num("lockas", k).c_str(), num("Lock Assign ", k).c_str(), false));
        addParam(mpc::intParam   ("parrest",  "Param Rest", 0, 127, 64));   // user 2026-11-28: PARAM op rest (per sequence)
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
        addParam(mpc::boolParam  ("selall",   "All",        false));   // lit while every note is selected
        addParam(mpc::boolParam  ("seldel",   "Del",        false));   // momentary
        addParam(mpc::boolParam  ("selundo",  "Undo",       false));   // momentary
        addParam(mpc::boolParam  ("seldup",   "Dup",        false));   // momentary
        disp("seltext", "Sel Text", 0);
        for (int j = 0; j < kShown; ++j) disp(num("markx", j), num("Mark X ", j), 0);
        for (int k = 0; k < 2; ++k)
            for (const char* a : {"hx", "hy", "vx", "vy"}) disp("box" + std::to_string(k + 1) + a, "Box " + std::to_string(k + 1) + " " + a, 0);
        }
        // 3.2.0: the SCALE list
        disp("scname", "Scale Name", 0);
        for (int r = 0; r < kScRows; ++r) disp(num("scrow", r), num("Scale Row ", r), 0);
        for (int r = 0; r < kScRows; ++r) addParam(mpc::choiceParam(num("scsel", r).c_str(), num("Scale Sel ", r).c_str(), {"Off", "On"}, 0));
        disp("sctx", "Scale Touch X", 0);
        disp("scty", "Scale Touch Y", 0);
        for (int k = 0; k < flist::kBarPieces; ++k)
        {
            disp("scbarx" + std::to_string(k), "Scale Bar X" + std::to_string(k), 0);
            disp("scbary" + std::to_string(k), "Scale Bar Y" + std::to_string(k), 0);
        }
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
        // automation targets: the Q-Link controls without navigation and note editing (user 2026-12-12);
        // screen markers, touch pads, buttons and texts are not automatable
        keepauto::apply(params_, {
            "Velocity", "Steps", "Range Start", "Range End", "Swing", "Rate", "Direction", "Scale", "Root",
            "Root Tune", "Out Ch", "Voices", "Bend Up", "Bend Down", "Curve", "PTN Count", "Group", "Pad # Note",
            "Bit", "Op #", "Prob #", "PTN #", "Amount #", "Deg #", "Rate Mode", "Ratio", "Fine", "Lock #",
            "Lane Steps", "Lane Rate", "Lane Mode", "Lane Ratio", "Lane Fine", "Lane Dir", "Rest", "Param Rest",
        });

        if (numParams() != kNumAll) std::abort();   // the index layout and the parameter list must match
        for (auto& f : notify_) f.store(false);
        for (int l = 0; l < kParamLanes; ++l) { lnN_[l] = kNoStep; lnIdx_[l] = -1; laneSent_[l] = -1; }
        asSearch_.reserve(skbd::kMaxText + 8); kbd_.text.reserve(skbd::kMaxText + 8);   // the search: no allocation later
        pb_ = pb_load();   // direct-params: paramBridge, loaded by the plugin itself (NULL: lanes and locks set nothing)
        for (int i = 0; i < kNumAll; ++i) { lastSeen_[i] = getNormalised(i); computed_[i] = -1; }
        for (int& k : keyCh_) k = -1;

        loadScale(0, nullptr);   // the built-in 12-EDO, before the first block (a project's state may replace it)
        appliedScale_ = -1;
        tuning_.sc = &scaleSlots_[scalePub_.load()];
        scaleInUse_.store(scalePub_.load());
        applyRoot();
        rebuildAll();
        refreshView();
        *saved_ = *model_;   // 2026-11-25: here, not as a full copy on the first audio block
        savedAll_ = false; savedDirty_ = true;
        const int n = slot_.take(g_instances);
        if (n == 0) std::snprintf(clientName_, sizeof clientName_, "scalaSeq");
        else        std::snprintf(clientName_, sizeof clientName_, "scalaSeq %d", n + 1);
        midiThread_ = std::thread([this] { midiLoop(); });
        worker_ = std::thread([this] { workerLoop(); });
    }

    ~ScalaSeq() override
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
        dlN_ = 0; dlHead_ = 0; engHigh_ = false;   // review PAR-5: no queued engine output
        bool loaded20 = false;   // a project state saved by 2.0 (its display values match this layout)
        int ready = 2;
        if (stState_.compare_exchange_strong(ready, 3))   // review SS-12: take a finished load (a pointer swap, no copy)
        {
            std::swap(model_, staging_);
            stState_.store(0);
            for (int d = 0; d < kMaxMask; ++d) tuning_.mask[d] = model_->mask[d];
            edSeq_ = engSeq_ = std::max(0, std::min(kSeqs - 1, stagingView_[0]));
            sel_ = stagingView_[1]; viewStart_ = stagingView_[2]; viewLow_ = stagingView_[3];
            savedDirty_ = true;   // 2026-11-25: saved_ got the whole model in loadExtraState (UI thread); this
                                  // copies the edited sequence and the mask / pool again (small)
            for (Sequence& q : model_->seqs) clearSelIn(q);   // selection phase: the selection is not loaded
            dropUndo();
            loaded20 = true;
        }
        allNotesOff();
        engine_.reset();
        engine_.restart();
        // take the knob values as the host restored them; the touch surfaces are at rest
        for (int i = 0; i < kNumAll; ++i) lastSeen_[i] = getNormalised(i);
        for (Touch& t : touch_) t = Touch();
        if (edSeq_ != engSeq_) { engSeq_ = edSeq_; pendSwap_ = false; }
        sel_ = firstSel();   // 12d: the selection is not loaded, so after a load nothing is selected
        noteSelPrev_ = (int)std::lround(get(kNoteSel));
        viewLow_ = std::max(-kCenter, std::min(kPitchN - kRows - kCenter, viewLow_));
        viewStart_ = std::max(0, std::min(ed().steps - 1, viewStart_));
        cursor_ = std::max(0.0f, std::min((float)ed().steps, get(kCursor)));
        // 2.5: a Pad 1 Note from an older project that overlaps the sequence notes moves up
        echo(kListOpen, 0);
        searchInit();   // the PARAM list search (user 2026-12-16)
        mxAfterLoad();   // MATRIX: the picker closed, restored touch values are no touch (2026-12-17)
        trK_.seed(getNormalised(kTrQS)); prK_.seed(getNormalised(kPrQS)); pgK_.seed(getNormalised(kPrPage));   // loaded knob values are no turn
        mxStepTries_ = 0;
        for (int i = kNotePrev; i <= kLenNext; ++i) echo(i, 0);   // momentary buttons start off
        echo(kSeqCopy, 0);   // PASTE and CLEAR modes come back as saved (user 2026-12-15)
        echo(kBitPick, 0);
        for (int i = kSelDel; i <= kSelDup; ++i) echo(i, 0);   // selection phase: momentary
        padNote_ = getInt(kPadNote);
        if (!padNoteOk(padNote_)) { padNote_ = kPadHighMin; echo(kPadNote, (float)padNote_); }
        seqEvN_ = 0;
        anchorQ_ = 0;
        applyRoot();
        rebuildAll();
        syncLaneOps();
        echoNote();
        // After a 2.0 state the restored display values stay (remember what they stand for). After
        // anything else (a 1.x project restores some display parameters of an older layout, or no
        // state at all) every display value is written again.
        if (loaded20)
        {
            primeOnly_ = true;
            refreshView();
            primeOnly_ = false;
            trustRestored_ = true;
            // selection phase: a project saved with a selection or a box restores their marks; nothing is
            // selected after a load, so these are written as computed (the x values only: a parked x hides the picture)
            for (int i = kMarkX0; i < kSrOpen; ++i)   // not the search / LAYER (2026-12-16)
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
#ifdef SCALASEQ_TRACE
        // Notice test (trace build only): with nobody touching the screen, move the row view one
        // row up and down every 50 ms, through the same path as a label drag. Schedule from the
        // first block: 20 s quiet, 20 s moving, 20 s quiet, 20 s moving, then quiet. A trace
        // record of kind 5 marks each phase (op = phase number).
        {
            const double t = sampleCount_ / (ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0);
            const int phase = t < 20 ? 0 : t < 40 ? 1 : t < 60 ? 2 : t < 80 ? 3 : 4;
            if (phase != testPhase_) { testPhase_ = phase; ssqtrace::put(ssqtrace::K_MARK, phase, 0, ssqtrace::nowNs()); }
            const long tick = (long)(t / 0.05);
            if ((phase == 1 || phase == 3) && tick != testTick_)
            {
                testTick_ = tick;
                const int vl = viewLow_ + ((tick & 1) ? 1 : -1);
                viewLow_ = vl; viewDirty_ = true; echo(kViewLow, (float)std::max(-32, std::min(31, vl)));
            }
        }
#endif
        {
            const int64_t now = rt::monoNs();
            sclock_.update(now, sampleCount_, ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0);
        }
        curSample_ = sampleCount_;
        // scale loaded by the worker
        const int sp = scalePub_.load();
        if (sp != scaleInUse_.load(std::memory_order_relaxed)) { scaleInUse_.store(sp, std::memory_order_release); tuning_.sc = &scaleSlots_[sp]; rebuildAll(); echoKnobs(); viewDirty_ = true; }
        knobDt_ = (float)(ctx.numFrames / (ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0));
        pollEdits();
        if (previewCh_ >= 0 && msNow() >= previewOffMs_) { stopNote(previewCh_); previewCh_ = -1; sent = true; }
        if (previewSent_) { previewSent_ = false; sent = true; }
        if (sendPending_) { sendPending_ = false; sent = true; }   // 2.8: a SEND

        // MIDI in: step entry and preview
        for (int i = 0; i < ctx.numMidiEvents; ++i)
        {
            const mpc::MidiEvent& e = ctx.midi[i];
            if (e.isNoteOn() && isSeqNote(e.note()))
            {
                // 2.5: a sequence note. Stopped: select it now. Playing: switch at its sample.
                echo(kLastKey, (float)e.note());
                if (!(ctx.transport.valid && ctx.transport.playing && ctx.transport.ppqValid)) selectSequence(e.note() - kSeqNote0);
                else if (seqEvN_ < kMaxSeqEv) { seqEv_[seqEvN_].at = std::max(0, std::min(ctx.numFrames - 1, e.sampleOffset)); seqEv_[seqEvN_].seq = e.note() - kSeqNote0; ++seqEvN_; }
            }
            else if (e.isNoteOff() && isSeqNote(e.note())) {}   // ignored
            else if (e.isNoteOn()) { onKey(e.note(), e.velocity()); sent = true; }
            else if (e.isNoteOff()) { offKey(e.note()); sent = true; }
            else if (e.isAllNotesOff()) { for (int k = 0; k < 128; ++k) offKey(k); sent = true; }
        }
        if (modelDirty_) { rebuildCurrent(); modelDirty_ = false; savedDirty_ = true; viewDirty_ = true; }

        // transport -> loop phase
        const mpc::Transport& tr = ctx.transport;
        const bool playing = tr.valid && tr.playing && tr.ppqValid;
        const double sr = ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0;
        const double bpm = (tr.tempoValid && tr.bpm > 1) ? tr.bpm : 120.0;
        const double qps = bpm / 60.0 / sr;   // quarter notes per sample
        leadN_ = std::max(0, std::min(kDl - 1, (int)std::lround(kLeadMs / 1000.0 * sr)));   // review PAR-5
        // The MPC reports the song position rounded to small ticks (about +-0.0007 quarter from block
        // to block). Following it directly makes the phase step back a little at block starts, and
        // at a step boundary the engine then counts the same boundary twice. So the plugin runs its
        // own steady clock and follows the MPC only slowly (forward only); a jump (start, loop,
        // locate) restarts the engine at the new position.
        const bool jump = !wasPlaying_ || std::fabs(tr.ppqPos - expectPpq_) > 0.05;
        const double base = jump ? tr.ppqPos : expectPpq_ + std::max(0.0, 0.05 * (tr.ppqPos - expectPpq_));
        if (playing && jump)
        {
            engine_.restart();
            anchorQ_ = 0;   // 2.5: a jump goes back to the song grid
            lnAnchor_ = 0;
            for (int l = 0; l < kParamLanes; ++l) { lnN_[l] = kNoStep; lnIdx_[l] = -1; laneSent_[l] = -1; }
        }
        if (!playing && wasPlaying_) { dlN_ = 0; noteOffActive(); restLanes(); sent = true; }   // review PAR-5: queued output dropped
        wasPlaying_ = playing;
        engine_.dir = choiceAt(kDirection);
        engine_.ptnBars = choiceAt(kPtnMode) == 1;
        const double barQ = tr.timeSigDenominator > 0 ? 4.0 * tr.timeSigNumerator / tr.timeSigDenominator : 4.0;
        engine_.barCount = (int)std::floor(tr.ppqPos / barQ);
        const double stepQ = kRateQ[std::max(0, std::min(7, choiceAt(kRate)))];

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
            int ev = 0;
            // 2026-11-25 (performance): 1 / loop length of the playing sequence, computed again only when the
            // tables or the playing sequence change (a sequence note, swapNow); the phase is then a multiply and a
            // floor, as in percSeq (was std::fmod and ratioOf for every sample)
            int cT = -1, cS = -1;
            double invLoop = 1;
            for (int i = 0; i < ctx.numFrames; ++i)
            {
                // 2.5: sequence notes switch at their sample and start the sequence there
                while (ev < seqEvN_ && seqEv_[ev].at <= i)
                {
                    const Sequence& nq = model_->seqs[seqEv_[ev].seq];
                    startSequenceAt(seqEv_[ev].seq, base + i * qps, nq.mode == 1 ? stepQ / ratioOf(nq.ratio, nq.fine) : stepQ);
                    ++ev;
                }
                const Tables& T = tables_[tIdx_];
                if (tIdx_ != cT || engSeq_ != cS)
                {
                    cT = tIdx_; cS = engSeq_;
                    const Sequence& ps = model_->seqs[engSeq_];   // 2.8: ratio mode of the playing sequence
                    const double sQ = ps.mode == 1 ? stepQ / ratioOf(ps.ratio, ps.fine) : stepQ;
                    invLoop = 1.0 / (sQ * std::max(1, T.steps));
                }
                // review PAR-5 (user 2026-12-19, as percSeq): the engine runs kLeadMs ahead; a note's locks and PARAM / P MAX
                // values go out at once (so they lead), the note itself from the delay line at its own sample
                double ph = (base + (i + leadN_) * qps - anchorQ_) * invLoop;
                ph -= std::floor(ph);
                if (ph >= 1) ph = 0;
                // user 2026-12-15: the Bit knob / a bit button: the new bit starts at the next bar line at its Range
                // Start (was: at the loop end)
                if (pendSwap_ && !(jump && i == 0))
                {
                    const double p = base + i * qps;
                    if (std::floor(p / barQ) > std::floor((p - qps) / barQ))
                    {
                        const Sequence& nq = model_->seqs[edSeq_];
                        startSequenceAt(edSeq_, std::floor(p / barQ) * barQ, nq.mode == 1 ? stepQ / ratioOf(nq.ratio, nq.fine) : stepQ);
                        cT = -1;   // the loop length of the new bit
                        --i;       // this sample again, with the new bit's tables
                        continue;
                    }
                }
                EngineOut o = engine_.tick(ph, true, T, sr);
                curSample_ = sampleCount_ + (uint64_t)i;
                if (tickLanes(base + i * qps)) sent = true;   // 2.8: lanes on time (a lock now leads, as in percSeq)
                if (o.restarted)
                {
                    // the step of a restart is "now": what waits in the delay line belongs to the old timeline (its times
                    // are after now) and is dropped; this output goes out at once, its locks without a lead (percSeq too)
                    dlN_ = 0;
                    engHigh_ = outHigh_;
                    if (sendEarly(o)) sent = true;
                    if (applyOut(o)) sent = true;
                }
                else
                {
                    if (sendEarly(o)) sent = true;
                    if (dlN_ < kDl) { Delayed& d = dl_[(dlHead_ + dlN_) % kDl]; d.due = curSample_ + (uint64_t)leadN_; d.o = o; ++dlN_; }
                }
                while (dlN_ > 0 && dl_[dlHead_].due <= curSample_)
                {
                    if (applyOut(dl_[dlHead_].o)) sent = true;
                    dlHead_ = (dlHead_ + 1) % kDl; --dlN_;
                }
                playPos_ = ph * std::max(1, T.steps);
            }
            expectPpq_ = base + ctx.numFrames * qps;
        }
        else
        {
            playStep_ = -1;
            if (pendSwap_) swapNow();
        }
        seqEvN_ = 0;
        // BITS page (user 2026-12-15): amber = the playing bit; blue = the bit that waits for the bar line (the Bit
        // knob or a bit button), else a seqSwitch command that waits (NEXT BAR)
        echo(kBitCur, (float)engSeq_);
        echo(kBitWait, pendSwap_ ? (float)(edSeq_ + 1) : seqBus_.follow.waiting ? (float)(seqBus_.follow.seq + 1) : 0.0f);
        sampleCount_ += (uint64_t)std::max(0, ctx.numFrames);
        if (viewDirty_) { refreshView(); viewDirty_ = false; }
        {
            const float f = (playStep_ - (float)viewStart_) / zoom();
            setDisp(kPlayX, (playStep_ >= 0 && f >= 0 && f < 1) ? padPos(f * kGW, 2, kGW + kPARK) : 1.0f);
            // 2.8: LANE: the shown CC lane's current step (a line, as the SEQ playhead)
            const int ls = choiceAt(kLaneSel);
            const int st = (playing && ls > 0) ? lnIdx_[ls - 1] : -1;
            const float g = (st - (float)viewStart_) / zoom();
            setDisp(kLnPlayX, (st >= 0 && g >= 0 && g < 1) ? padPos(g * kLW, 2, kLW + kPARK) : 1.0f);
        }
        {   // 2026-11-22: "+N kept" of the edited sequence
            const int k = ed().keptOutside();
            if (tKept_.exchange(k) != k) textNotify(kKeptText);
        }
        // review SS-5: only MIDI or a paramBridge send wakes the MIDI thread (screen changes go out from the worker)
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
                for (int d = 0; d < kMaxMask; ++d) saved_->mask[d] = tuning_.mask[d];
                savedMutex_.unlock();
                savedDirty_ = savedAll_ = false;
            }
            else savedMutex_.unlock();
        }
        if (sent) { wakeMidi_.post(); notifyPending_ = false; }
    }

    void parameterChanged(int index, float) override
    {
        if (index == kScale) { scaleDirty_.store(true); wake_.post(); }
        if (index == kScTX || index == kScTY) { scTouch_.store(true); wake_.post(); }   // 3.2.0: the SCALE list
    }

    // the text of a chance lane's Amount (as the Amount knob shows it)
    static std::string amountText(int op, int v)
    {
        char b[32];
        switch (opInfo(op).unit)
        {
            case U_NONE: return "-";
            case U_GATE: std::snprintf(b, sizeof b, "%s st", gateName(v)); break;
            case U_DEG: if (v == 0) return "period"; std::snprintf(b, sizeof b, "%d deg", v); break;
            case U_X: std::snprintf(b, sizeof b, "x%d", v); break;
            case U_REP: std::snprintf(b, sizeof b, "+%d", v); break;
            case U_RND: std::snprintf(b, sizeof b, "+-%d", v); break;
            case U_PCT: std::snprintf(b, sizeof b, "%d%%", v); break;
            case U_CC: std::snprintf(b, sizeof b, "val %d", v); break;
            case U_TO: std::snprintf(b, sizeof b, "step %d", v); break;
            default: std::snprintf(b, sizeof b, "%d", v); break;
        }
        return b;
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        if (index >= kMxHelp0) { const int c = mxHelpControl(index - kMxHelp0); return mxText(c - kMx0, getInt(c), out); }   // the text of the control it turns
        if (index >= kMx0) return mxText(index - kMx0, (int)std::lround(plain), out);   // MATRIX (user 2026-12-17)
        if (index == kScale || index == kScName) { std::lock_guard<std::mutex> l(scaleMutex_); out = scaleName_; return true; }
        if (index >= kScRow0 && index < kScRow0 + kScRows)
        {
            std::lock_guard<std::mutex> l(scListMutex_);
            const int e = scL_.scroll + index - kScRow0;
            out = e >= 0 && e < (int)scales_.size() ? scales_[(size_t)e].name : std::string();
            return true;
        }
        char b[32];
        const int v = (int)std::lround(plain);
        auto degTxt = [&](int rel) {
            const int n = std::max(1, dispSize_.load());
            const int d = ((rel % n) + n) % n, p = (int)std::floor((double)rel / n);
            std::snprintf(b, sizeof b, "%d (%+d)", d, p);
            return std::string(b);
        };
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
                out = "MOD " + std::to_string(std::max(0, std::min(31, choiceAt(kAsSlot))) + 1) + " TARGET";
                return true;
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
        if (tSel_.load() == 0 && isNoteControl(index)) { out = "-"; return true; }   // 12d: nothing selected
        switch (index)
        {
            case kPbStatus: out = pb_ ? "paramBridge loaded" : "paramBridge not loaded"; return true;
            case kNoteSel:
                if (tSel_.load() == 0) out = "-";
                else { std::snprintf(b, sizeof b, "%d/%d", tSel_.load(), dispCount_.load()); out = b; }
                return true;
            case kDeg:
            {
                if (tSel_.load() == 0) { out = "-"; return true; }
                const int n = std::max(1, dispSize_.load());
                int list[kPitchN], m = 0;
                for (int d = 0; d < n && m < kPitchN; ++d)
                    if (d >= kMaxMask || dispMask_[d].load(std::memory_order_relaxed)) list[m++] = d;
                if (m == 0) list[m++] = 0;
                std::snprintf(b, sizeof b, "%d", list[std::max(0, std::min(m - 1, v * m / 64))]);
                out = b;
                return true;
            }
            case kDegText: out = tSel_.load() == 0 ? std::string("-") : degTxt(tDeg_.load()); return true;
            case kLnStep:   // VEL lane: the selected note (as Note); CC lane: the cursor step
                if (tLnMode_.load() > 0) { std::snprintf(b, sizeof b, "%d", tLnStep_.load()); out = b; }
                else if (tSel_.load() == 0) out = "-";
                else { std::snprintf(b, sizeof b, "%d/%d", tSel_.load(), dispCount_.load()); out = b; }
                return true;
            case kLnValue:  // VEL lane: VEL of the selected note (%); CC lane: the value at the cursor
                if (tLnMode_.load() == 0 && tSel_.load() == 0) out = "-";
                else { std::snprintf(b, sizeof b, "%d", tLnVal_.load()); out = b; }
                return true;
            case kSelText:   // selection phase: "SEL n" while notes are selected
                if (tSelN_.load() > 0) { std::snprintf(b, sizeof b, "SEL %d", tSelN_.load()); out = b; }
                else out = "";
                return true;
            case kKeptText:   // "+N kept" wins over "more" (review PAR-6: as percSeq)
                if (tKept_.load() > 0) { std::snprintf(b, sizeof b, "+%d kept", tKept_.load()); out = b; } else out = tMore_.load() ? "more" : "";
                return true;
            case kViewText: std::snprintf(b, sizeof b, "%d-%d", tView0_.load() + 1, tView0_.load() + tZoom_.load()); out = b; return true;
            case kPeriod: case kNudge: std::snprintf(b, sizeof b, v == 0 ? "0" : "%+d", v); out = b; return true;
            // 2.8
            case kLock0: case kLock0 + 1: case kLock0 + 2: case kLock0 + 3:
            case kLock4: case kLock4 + 1: case kLock4 + 2: case kLock4 + 3:
                if (v < 0) out = "off"; else { std::snprintf(b, sizeof b, "%d", v); out = b; }
                return true;
            case kRFine: case kLnFine:   // the sum of Ratio and Fine
                std::snprintf(b, sizeof b, "%.2f", ratioOf(choiceAt(index == kRFine ? kRRatio : kLnRatio), v));
                out = b;
                return true;
            case kMove: case kLen:
            {
                const float q = 1.0f / kSnapDiv[std::max(0, std::min(5, choiceAt(kSnap)))];
                std::snprintf(b, sizeof b, "%g", std::round(v * q * 1000) / 1000); out = b; return true;
            }
            case kViewLow: out = degTxt(v); return true;
            case kZoom: std::snprintf(b, sizeof b, "%d st", v); out = b; return true;
            case kChanceText0: case kChanceText0 + 1: case kChanceText0 + 2: case kChanceText0 + 3:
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
            case kGroup: if (v == 0) out = "off"; else { std::snprintf(b, sizeof b, "%d st", v); out = b; } return true;
            case kRoot:
            {
                static const char* nm[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
                std::snprintf(b, sizeof b, "%s%d (%d)", nm[((v % 12) + 12) % 12], v / 12 - 1, v); out = b; return true;
            }
            default: break;
        }
        if (index >= kLane0 && index < kMask0 && (index - kLane0) % 4 == 3)
        {
            out = amountText(laneOp_[(index - kLane0) / 4].load(std::memory_order_relaxed), v);
            return true;
        }
        return false;
    }

    // Project state (format SSQ4, 2.0.0): the 32 sequences, the scale mask and the scale file.
    // Projects saved by 1.x (SSQ1-SSQ3) are not loaded.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        auto put32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) out.push_back((uint8_t)(x >> (8 * i))); };
        auto putStr = [&](const std::string& s) { put32((uint32_t)s.size()); out.insert(out.end(), s.begin(), s.end()); };
        out.insert(out.end(), {'S', 'S', 'Q', '7'});   // direct-params: + targets, 8 locks and 4 lanes 0..1000; 7: PARAM / P MAX
        {
            std::lock_guard<std::mutex> l(scaleMutex_);
            putStr(scaleName_); putStr(scaleText_);
        }
        put32((uint32_t)edSeq_); put32((uint32_t)sel_); put32((uint32_t)viewStart_); put32((uint32_t)viewLow_);
        std::lock_guard<std::mutex> l(savedMutex_);
        for (int d = 0; d < kMaxMask; ++d) out.push_back(saved_->mask[d] ? 1 : 0);
        for (int s = 0; s < kSeqs; ++s)
        {
            const Sequence& q = saved_->seqs[s];
            put32((uint32_t)q.steps); put32((uint32_t)q.rStart); put32((uint32_t)q.rEnd);
            uint32_t sw; std::memcpy(&sw, &q.swing, 4); put32(sw);
            put32((uint32_t)q.mode); put32((uint32_t)q.ratio); put32((uint32_t)q.fine);
            auto put16 = [&](uint16_t x) { out.push_back((uint8_t)x); out.push_back((uint8_t)(x >> 8)); };
            auto putT = [&](const Target& t) { const uint8_t* bb = reinterpret_cast<const uint8_t*>(&t); out.insert(out.end(), bb, bb + sizeof(Target)); };
            for (const Target& t : q.lockTgt) putT(t);
            for (const ParamLane& L : q.lane)
            {
                putT(L.tgt);
                out.insert(out.end(), {L.steps, L.rate, L.mode, L.ratio, L.dir, (uint8_t)L.fine});
                put16(L.rest);
                for (uint16_t v : L.val) put16(v);
            }
            putT(q.parTgt); putT(q.maxTgt); out.push_back(q.parRest);   // SSQ7
            // 2026-11-22: all notes at full length, also the kept ones (the load splits them again)
            const int n = q.logical(saveList_);
            put32((uint32_t)n);
            const uint8_t* p = reinterpret_cast<const uint8_t*>(saveList_);
            out.insert(out.end(), p, p + sizeof(Note) * (size_t)n);
        }
        // 3.2.0: a trailer (older versions stop before it): "SCL1" + the SCALE list's scroll
        out.insert(out.end(), {'S', 'C', 'L', '1'});
        int sc;
        { std::lock_guard<std::mutex> ls(scListMutex_); sc = scL_.scroll; }
        put32((uint32_t)sc);
        // MATRIX (user 2026-12-17): "MXS1" + per sequence its 32 rows' settings and the targets of rows 15-32
        out.insert(out.end(), {'M', 'X', 'S', '1'});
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

    void loadExtraState(const uint8_t* data, size_t size) override
    {
        // review SS-12: staging_ belongs to this thread while the state is 1; a load waits while the audio thread swaps
        // (3), and a damaged chunk (an early return) leaves no load to take
        for (int e = stState_.load(); ; e = stState_.load())
        {
            if (e == 3) { std::this_thread::yield(); continue; }
            if (stState_.compare_exchange_weak(e, 1)) break;
        }
        struct Guard { std::atomic<int>& st; bool done = false; ~Guard() { if (!done) st.store(0); } } guard{stState_};
        size_t pos = 0;
        auto get32 = [&](uint32_t& x) { if (pos + 4 > size) return false; x = 0; for (int i = 0; i < 4; ++i) x |= (uint32_t)data[pos + i] << (8 * i); pos += 4; return true; };
        auto getStr = [&](std::string& s) { uint32_t n; if (!get32(n) || pos + n > size) return false; s.assign((const char*)data + pos, n); pos += n; return true; };
        if (size < 4 || (std::memcmp(data, "SSQ4", 4) != 0 && std::memcmp(data, "SSQ5", 4) != 0 && std::memcmp(data, "SSQ6", 4) != 0
                          && std::memcmp(data, "SSQ7", 4) != 0))
        {
            // a project saved with 1.x: its notes are not loaded, and its parameter values (some ids
            // are the same, with other meanings) are set back to the defaults
            for (int i = 0; i < numParams(); ++i) setNormalised(i, param(i).toNormalised(param(i).def));
            return;
        }
        const bool v5 = data[3] >= '5', v6 = data[3] >= '6', v7 = data[3] >= '7';
        pos = 4;
        std::string name, text;
        if (!getStr(name) || !getStr(text)) return;
        int view[4] = {0, 0, 0, 0};
        for (int& x : view) { uint32_t u; if (!get32(u)) return; x = (int)u; }
        if (pos + kMaxMask > size) return;
        Model& m = *staging_;
        for (int d = 0; d < kMaxMask; ++d) m.mask[d] = data[pos++] != 0;
        for (int s = 0; s < kSeqs; ++s)
        {
            Sequence& q = m.seqs[s];
            q.mx = MxRows();   // MATRIX: defaults unless the MXS1 trailer has the rows
            uint32_t st, rs, re, sw, cnt;
            if (!get32(st) || !get32(rs) || !get32(re) || !get32(sw)) return;
            Sequence fresh;   // 2.8 settings of SSQ4 projects: defaults
            q.mode = fresh.mode; q.ratio = fresh.ratio; q.fine = fresh.fine;
            for (Target& t : q.lockTgt) t = Target();
            for (int l = 0; l < kParamLanes; ++l) q.lane[l] = ParamLane();
            q.parTgt = Target(); q.maxTgt = Target(); q.parRest = 64;
            if (v5)
            {
                uint32_t md, ra, fi;
                if (!get32(md) || !get32(ra) || !get32(fi)) return;
                q.mode = std::max(0, std::min(1, (int)md)); q.ratio = std::max(0, std::min(kNumRatios - 1, (int)ra));
                q.fine = std::max(-10, std::min(10, (int)(int32_t)fi));
                if (v6)
                {
                    auto get16 = [&](uint16_t& x) { if (pos + 2 > size) return false; x = (uint16_t)(data[pos] | (data[pos + 1] << 8)); pos += 2; return true; };
                    auto getT = [&](Target& t)
                    {
                        if (pos + sizeof(Target) > size) return false;
                        std::memcpy(&t, data + pos, sizeof(Target));
                        pos += sizeof(Target);
                        if (t.mode != 1) t = Target();
                        else { t.inst = (int16_t)(fxt::isCode(t.inst) ? (int)t.inst : std::max(0, std::min(257, (int)t.inst))); if (t.track < 0) t.track = 0; }   // review PAR-9: as percSeq
                        return true;
                    };
                    for (Target& t : q.lockTgt) if (!getT(t)) return;
                    for (ParamLane& L : q.lane)
                    {
                        if (!getT(L.tgt) || pos + 6 > size) return;
                        const uint8_t* b = data + pos;
                        L.steps = (uint8_t)std::max(1, std::min(kMaxSteps, (int)b[0]));
                        L.rate = (uint8_t)std::min(kNumMusRates - 1, (int)b[1]); L.mode = (uint8_t)std::min(1, (int)b[2]);
                        L.ratio = (uint8_t)std::min(kNumRatios - 1, (int)b[3]); L.dir = (uint8_t)std::min(2, (int)b[4]);
                        L.fine = (int8_t)std::max(-10, std::min(10, (int)(int8_t)b[5]));
                        pos += 6;
                        if (!get16(L.rest)) return;
                        L.rest = std::min<uint16_t>(kValMax, L.rest);
                        for (uint16_t& v : L.val) { if (!get16(v)) return; v = std::min<uint16_t>(kValMax, v); }
                    }
                    if (v7)
                    {
                        if (!getT(q.parTgt) || !getT(q.maxTgt) || pos + 1 > size) return;
                        q.parRest = (uint8_t)std::min(127, (int)data[pos++]);
                    }
                }
                else
                {
                    // SSQ5: 4 lock CCs (dropped), 2 CC lanes (values scaled to 0..1000, CC numbers dropped)
                    if (pos + 4 + kCcLanes * (8 + kMaxSteps) > size) return;
                    pos += 4;
                    for (int l = 0; l < kCcLanes; ++l)
                    {
                        const uint8_t* b = data + pos;
                        ParamLane& L = q.lane[l];
                        L.steps = (uint8_t)std::max(1, std::min(kMaxSteps, (int)b[1]));
                        L.rate = (uint8_t)std::min(kNumMusRates - 1, (int)b[2]); L.mode = (uint8_t)std::min(1, (int)b[3]);
                        L.ratio = (uint8_t)std::min(kNumRatios - 1, (int)b[4]); L.dir = (uint8_t)std::min(2, (int)b[5]);
                        L.rest = valOf127(b[6]); L.fine = (int8_t)std::max(-10, std::min(10, (int)(int8_t)b[7]));
                        for (int k = 0; k < kMaxSteps; ++k) L.val[k] = valOf127(b[8 + k]);
                        pos += 8 + kMaxSteps;
                    }
                }
            }
            if (!get32(cnt)) return;
            const size_t nsz = v6 ? sizeof(Note) : (v5 ? sizeof(NoteV5) : sizeof(NoteV4));
            if (cnt > (uint32_t)kMaxNotes || pos + nsz * cnt > size) return;
            q.steps = std::max(1, std::min(kMaxSteps, (int)st));
            // review PS-18 / PAR-9: the play range inside the sequence and the swing in 50..75 %, as percSeq (a damaged chunk)
            q.rStart = std::max(0, std::min(q.steps - 1, (int)(int32_t)rs)); q.rEnd = std::max(q.rStart, std::min(q.steps - 1, (int)(int32_t)re));
            { float f; std::memcpy(&f, &sw, 4); q.swing = std::isfinite(f) ? std::max(50.0f, std::min(75.0f, f)) : 50.0f; }
            q.count = (int)cnt; q.kept = 0;
            if (v6) std::memcpy(q.notes, data + pos, sizeof(Note) * cnt);
            else
                for (uint32_t i = 0; i < cnt; ++i)
                {
                    Note& nn = q.notes[i];
                    nn = Note();
                    if (v5)   // SSQ5: 4 locks 0..127
                    {
                        NoteV5 o;
                        std::memcpy(&o, data + pos + i * sizeof(NoteV5), sizeof(NoteV5));
                        nn.st = o.st; nn.len = o.len; nn.pitch = o.pitch; nn.r = o.r; nn.fd = o.fd; nn.v = o.v; nn.gl = o.gl; nn.d = o.d;
                        std::memcpy(nn.ch, o.ch, sizeof nn.ch);
                        for (int k = 0; k < 4; ++k) nn.lock[k] = o.lock[k] < 0 ? (int16_t)-1 : (int16_t)valOf127(o.lock[k]);
                    }
                    else      // SSQ4: no locks
                    {
                        NoteV4 o;
                        std::memcpy(&o, data + pos + i * sizeof(NoteV4), sizeof(NoteV4));
                        nn.st = o.st; nn.len = o.len; nn.pitch = o.pitch; nn.r = o.r; nn.fd = o.fd; nn.v = o.v; nn.gl = o.gl; nn.d = o.d;
                        std::memcpy(nn.ch, o.ch, sizeof nn.ch);
                    }
                }
            for (uint32_t i = 0; i < cnt; ++i) for (int16_t& lk : q.notes[i].lock) lk = lk < 0 ? (int16_t)-1 : (int16_t)std::min<int>(kValMax, lk);
            pos += nsz * cnt;
            // 2026-11-22: the saved list has all notes at full length: split it (notes outside Steps are kept)
            std::memcpy(loadList_, q.notes, sizeof(Note) * cnt);
            q.fromList(loadList_, (int)cnt);
        }
        if (pos + 8 <= size && std::memcmp(data + pos, "SCL1", 4) == 0)   // 3.2.0 trailer: the SCALE list's scroll
        {
            pos += 4;
            uint32_t u;
            if (get32(u)) scRestoreScroll_.store((int)std::min<uint32_t>(u, scales::kMaxEntries));
        }
        if (pos + 4 <= size && std::memcmp(data + pos, "MXS1", 4) == 0)   // MATRIX rows (user 2026-12-17)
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
                    for (float& x : f) { uint32_t u = 0; get32(u); std::memcpy(&x, &u, 4); }
                    auto c01 = [](float x) { return std::isfinite(x) ? std::max(0.0f, std::min(1.0f, x)) : 0.0f; };
                    c.amt = std::isfinite(f[0]) ? std::max(-1.0f, std::min(1.0f, f[0])) : 1.0f;
                    c.mn = c01(f[1]); c.mx = c01(f[2]); c.vamt = c01(f[3]); c.samt = c01(f[4]);
                }
                if (!ok || pos + sizeof rows.t > size) break;
                std::memcpy(rows.t, data + pos, sizeof rows.t);
                pos += sizeof rows.t;
                for (Target& t : rows.t)   // review PAR-9: as the other targets (mode, layer, track)
                    if (t.mode != 1) t = Target();
                    else { t.inst = (int16_t)(fxt::isCode(t.inst) ? (int)t.inst : std::max(0, std::min(257, (int)t.inst))); if (t.track < 0) t.track = 0; }
                m.seqs[s].mx = rows;
            }
        }
        {
            std::lock_guard<std::mutex> l(scaleMutex_);
            embedName_ = name; embedText_ = text;
            appliedScale_ = scales::entryOfStep(getInt(kScale), (int)scales_.size());   // keep the embedded scale, not what the knob points to now
        }

        {   // review PB-15: the track key table ("TKY1"; missing: keys are track numbers)
            size_t kp = pos + 4;
            if (!(pos + 4 <= size && std::memcmp(data + pos, "TKY1", 4) == 0 && keys_.load(data, size, kp))) keys_.clear();
            if (!fx_.load(data, size, kp)) fx_.clear();
        }
        for (int k = 0; k < 4; ++k) stagingView_[k] = view[k];
        embedPending_.store(true);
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
        info.name = "scalaSeq";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC('B', 'y', 'Z', 'q');
        info.version = 3500;   // plugin.json (review PS-15 / GS-13; user 2026-12-19)
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        info.tailSamples = 1;
        return info;
    }

    // ===== audio thread: model and edits ==========================================================
    Sequence& ed() { return model_->seqs[edSeq_]; }
    // 12d (user 2026-12-06, "selected means affected"): sel_ is the first (earliest) selected note, -1 = none.
    // The note controls show it and change every selected note.
    Note* selNote() { Sequence& s = ed(); return (sel_ >= 0 && sel_ < s.count) ? &s.notes[sel_] : nullptr; }
    int firstSel() { const Sequence& s = ed(); for (int i = 0; i < s.count; ++i) if (isSel(s.notes[i])) return i; return -1; }
    void syncRef() { sel_ = firstSel(); viewDirty_ = true; echoNote(); }
    void selectAlone(int i)
    {
        Sequence& s = ed();
        for (int k = 0; k < s.count + s.kept; ++k) setSel(s.notes[k], false);
        if (i >= 0 && i < s.count) setSel(s.notes[i], true);
        syncRef();
    }
    // A choice parameter as the MPC shows it. A Q-Link can leave a value between two choices
    // (measured: Entry Len 0.6171875 = choice 4.94); the MPC shows the lower choice, while the
    // framework's getInt rounds to the nearest. Reading it rounded down keeps sound and screen equal.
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
    float zoom() const { return (float)std::max(1, std::min(kMaxSteps, getInt(kZoom))); }

    void applyRoot() { tuning_.rootPitch = getInt(kRoot) + get(kRootTune) / 100.0; }

    void rebuildAll()
    {
        buildTables(model_->seqs[engSeq_], tuning_, tables_[tIdx_]);
        if (pendSwap_) buildTables(model_->seqs[edSeq_], tuning_, tables_[1 - tIdx_]);
        dispSize_.store(tuning_.size());
        for (int d = 0; d < kMaxMask; ++d) dispMask_[d].store(tuning_.mask[d], std::memory_order_relaxed);
    }
    void rebuildCurrent()
    {
        if (edSeq_ == engSeq_) buildTables(ed(), tuning_, tables_[tIdx_]);
        else buildTables(ed(), tuning_, tables_[1 - tIdx_]);
    }
    // the edited sequence (the Sequence knob); the playing one follows at the next bar line (user 2026-12-15)
    void setEdSeq(int q)
    {
        if (q == edSeq_) return;
        clearSelIn(ed());   // selection phase: the selection and the UNDO history belong to the edited sequence
        dropUndo();
        if (savedDirty_) savedSeqs_ |= 1u << edSeq_;   // review PS-9 / SS-9: the old bit's last edit still goes to the saved copy
        edSeq_ = q;
        sel_ = -1;
        if (edSeq_ != engSeq_) { pendSwap_ = true; buildTables(ed(), tuning_, tables_[1 - tIdx_]); }
        else pendSwap_ = false;
        echoSequence();
    }
    static bool isSeqNote(int n) { return n >= kSeqNote0 && n < kSeqNote0 + kSeqs; }
    // 2.5: a sequence note while stopped: the screen and the Sequence knob switch now
    void selectSequence(int q)
    {
        setEdSeq(q);
        echo(kSequence, (float)(edSeq_ + 1));
    }
    // 2.5: a sequence note while playing, at the song position ppq: switch now and start the
    // sequence at its Range Start (the engine starts at the step the phase points to)
    void startSequenceAt(int q, double ppq, double stepQ)
    {
        selectSequence(q);
        if (pendSwap_) swapNow(); else engine_.restart();
        const Tables& T = tables_[tIdx_];
        const int n = std::max(1, std::min(kMaxSteps, T.steps));
        const int lo = std::max(0, std::min(n - 1, T.rs));
        // the unswung position where step lo begins (the engine swings pairs of steps)
        const double msw = std::max(50.0f, std::min(75.0f, T.swing)) / 100.0;
        const double pos0 = ((lo & 1) && lo < n) ? (lo - 1) + 2 * msw : (double)lo;
        anchorQ_ = ppq - (pos0 + 1e-6) * stepQ;
        lnAnchor_ = ppq;   // 2.8: the lanes start at their step 1
        for (int l = 0; l < kParamLanes; ++l) { lnN_[l] = kNoStep; lnIdx_[l] = -1; laneSent_[l] = -1; }
        for (bool& h : mxSh_) h = false;   // MATRIX: the sources start again
    }
    void swapNow()
    {
        if (!pendSwap_) return;
        tIdx_ = 1 - tIdx_;
        engSeq_ = edSeq_;
        pendSwap_ = false;
        engine_.restart();
        mxUsedOf(model_->seqs[engSeq_]);   // review SS-2: the new bit's MATRIX mask (the switch can be inside a block)
    }

    // knob changes (compared with what we wrote ourselves) and the touch surfaces
    void pollEdits()
    {
        if (edSeq_ != asSeenSeq_) assignStatus();   // review SS-1: the names follow the edited bit (cheap now: a hand-over)
        if (gMode_ == 0 && firstSel() != sel_) syncRef();   // 12d: the reference is always the first selected note
        for (int i = kFirstEdit; i <= kLastEdit; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
            snapChoice(i, v);
            closeList(i);
        }
        for (int i : {(int)kClearNote, (int)kClearAll})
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
        for (int i = kLock4; i < kLock4 + 4; ++i)   // direct-params: locks 5-8
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
        }
        for (int i = kRMode; i <= kLnRest; ++i)   // 2.8: RATE, LOCK and LANE settings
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
        for (int i = kNotePrev; i <= kLenNext; ++i)   // 2.7: step buttons
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            if (v >= 0.5f) { stepButton(i); echo(i, 0); }
        }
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
        // 2026-11-26 (user): COPY takes the selected note (lit for 150 ms); PASTE arms (stays lit) when a note
        // was copied; a second press disarms it; the next roll touch pastes (onPress)
        {
            float v = getNormalised(kNoteCopy);
            if (v != lastSeen_[kNoteCopy])
            {
                lastSeen_[kNoteCopy] = v;
                if (v >= 0.5f) actCopy();   // selection phase: the selection, or the selected note
            }
            if (getNormalised(kNoteCopy) >= 0.5f && msNow() - copyLitMs_ > 150) echo(kNoteCopy, 0);
            v = getNormalised(kNotePaste);
            if (v != lastSeen_[kNotePaste])
            {
                lastSeen_[kNotePaste] = v;
                if (v >= 0.5f && !g_noteClipHas.load()) echo(kNotePaste, 0);   // nothing copied yet: does nothing
            }
        }
        // selection phase: ALL (a switch: lit while every note is selected), DEL, UNDO, DUP (momentary)
        for (int i = kSelAll; i <= kSelDup; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            if (i == kSelAll) { actAll(); computed_[kSelAll] = -1; viewDirty_ = true; continue; }   // the next refresh writes its state back
            if (v < 0.5f) continue;
            if (i == kSelDel) actDel();
            else if (i == kSelUndo) doUndo();
            else actDup();
            echo(i, 0);
            viewDirty_ = true;
        }
        if (clearArmed_ && msNow() - clearArmMs_ > 3000) { clearArmed_ = false; echo(kClearAll, 0); }   // not confirmed: disarm
        for (int i = kLane0; i < kMask0 + 31; ++i)
        {
            const float v = getNormalised(i);
            if (v == lastSeen_[i]) continue;
            lastSeen_[i] = v;
            onEdit(i, plainOf(i, v));
            snapChoice(i, v);
            closeList(i);
        }
        pollTouch(0, kRollTX); pollTouch(1, kRulTX); pollTouch(2, kLabTX); pollTouch(3, kVelTX); pollTouch(4, kFreeTX);
        pollList(0, kLtTX); pollList(1, kLpTX); listBars(); scaleMarks(); panelPass();   // 2026-11-28: the ASSIGN lists, the panel
        mxPrePass(); mxHelperPass(mxPanelOpen()); mxPass();   // the MATRIX page (user 2026-12-17; common/matrix_ui.inc)
    }

    // the degrees of the period that are in the scale mask (the Degree knob is spread over them)
    int maskedDegrees(int* out) const
    {
        int m = 0;
        for (int d = 0; d < tuning_.size() && m < kPitchN; ++d)
            if (d >= kMaxMask || tuning_.mask[d]) out[m++] = d;
        if (m == 0) out[m++] = 0;
        return m;
    }
    long degKey_ = -1;
    // 2026-11-25: the drawing slots of the shown notes (refreshView): in use, pitch, start
    bool slotUsed_[kShown] = {};
    int slotPitch_[kShown] = {};
    float slotSt_[kShown] = {};   // 2026-11-25: the note the Degree knob was last set for (echoKnobs)
    float degreeKnob(const Note& n) const
    {
        int list[kPitchN];
        const int m = maskedDegrees(list), d = tuning_.degreeOf(n.pitch);
        int k = 0;
        while (k < m - 1 && list[k] < d) ++k;
        return (float)std::min(63, (int)std::floor((k + 0.5f) / m * 64));   // the knob value (0-63) of degree k
    }

    // A value text that depends on other state: tell the host to redraw it.
    void textNotify(int i) { notify_[i].store(true, std::memory_order_release); notifyPending_ = true; }

    // 2.6 (as percSeq 1.1): a Q-Link writes values between two choices (measured on the MPC One G2 with
    // percSeq: steps of 1/128), and the MPC then showed a name one choice away from the one the plugin
    // used. After an edit, write back the exact value of the choice taken.
    void snapChoice(int i, float before)
    {
        const int n = (int)param(i).choices.size();
        if (n < 2 || getNormalised(i) != before) return;
        echo(i, (float)choiceAt(i));
    }
    // 2.6: a pick in a drawn list (or a Q-Link turn of its parameter) closes the open list
    static bool isListParam(int i)
    {
        if (i == kEntryLen || i == kRate || i == kScale || i == kRRatio || i == kLnRate || i == kLnRatio) return true;
        return i >= kLane0 && i < kMask0 && ((i - kLane0) % 4 == 0 || (i - kLane0) % 4 == 2);
    }
    void closeList(int i) { if (isListParam(i) && getInt(kListOpen) != 0) echo(kListOpen, 0); }

    // review PAR-1: only the texts whose values changed are reported (as percSeq; it reported 8 texts on every redraw)
    int tScale_ = -1;
    void updateTexts()
    {
        Sequence& s = ed();
        Note* n = selNote();
        auto put = [&](std::atomic<int>& a, int v) { return a.exchange(v) != v ? 1 : 0; };
        const int was = tSel_.load();
        const bool selCh = put(tSel_, n ? sel_ + 1 : 0) | put(dispCount_, s.count);
        if (selCh) textNotify(kNoteSel);
        if ((was == 0) != (n == nullptr))   // 12d: the "-" texts come and go
            for (int j = 0; j < kNumAll; ++j) if (isNoteControl(j)) textNotify(j);
        for (int l = 0; l < kLanes; ++l)
        {
            // the amount the engine uses (0 = the op's default; clamped to the sequence), as opValue
            int eff = 0;
            if (n)
            {
                const Cell& c = n->ch[l];
                const Unit u = opInfo(c.op).unit;
                if (u == U_GATE || (u == U_DEG && c.amt == 0)) eff = c.amt;   // gate: an index; degrees 0 = "period"
                else if (u != U_NONE) eff = (int)std::lround(opValue(c, s, tuning_, sel_));
            }
            const bool ch = put(tChOp_[l], n ? n->ch[l].op : 0) | put(tChProb_[l], n ? (int)std::lround(n->ch[l].prob * 100) : 0)
                          | put(tChAmt_[l], eff);
            if (ch || selCh) textNotify(kChanceText0 + l);
        }
        const int sc = scaleInUse_.load(std::memory_order_relaxed);   // the degree text names the scale's degree
        if (put(tDeg_, n ? n->pitch - kCenter : 0) || selCh || sc != tScale_) { tScale_ = sc; textNotify(kDeg); textNotify(kDegText); }
        if (put(tView0_, viewStart_) | put(tZoom_, (int)zoom())) textNotify(kViewText);
    }

    // Write a parameter value now (audio thread: an atomic store). The worker later tells the
    // host to redraw it.
    void setRT(int i, float norm)
    {
        if (getNormalised(i) == norm) return;
        setNormalised(i, norm);
        lastSeen_[i] = norm;
        notify_[i].store(true, std::memory_order_release);
        notifyPending_ = true;
    }
    void echo(int i, float plain) { setRT(i, param(i).toNormalised(plain)); }
    // Display parameters: written when the computed value changes (values restored from a
    // project stay until the display really changes).
    void setDisp(int i, float norm)
    {
        // also repairs values moved from outside, except right after a project load (the restored
        // values stay until the first edit; the host simulator writes random display values)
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
        Note* n = selNote();
        for (int l = 0; l < kLanes; ++l) laneOp_[l].store(n ? n->ch[l].op : 0);
        dispCount_.store(ed().count);
    }

    // the knobs show the selected note
    void echoNote()
    {
        viewDirty_ = true;
        Sequence& s = ed();
        dispCount_.store(s.count);
        Note* n = selNote();
        if (!n) { for (int l = 0; l < kLanes; ++l) laneOp_[l].store(0); echoKnobs(); echoLaneKnobs(); return; }   // 12d: the note knobs keep their values, the texts show "-"
        for (int k = 0; k < kLocks; ++k) echo(lockParam(k), (float)n->lock[k]);   // direct-params: 8 locks
        echo(kVel, n->v * 100); echo(kGlide, n->gl); echo(kRatch, n->r); echo(kFade, n->fd); echo(kDuty, n->d);
        for (int l = 0; l < kLanes; ++l)
        {
            const Cell& c = n->ch[l];
            laneOp_[l].store(c.op);
            echo(kLane0 + l * 4, choiceOfOp(c.op)); echo(kLane0 + l * 4 + 1, c.prob * 100);
            echo(kLane0 + l * 4 + 2, c.ptn); echo(kLane0 + l * 4 + 3, c.amt);
        }
        echoKnobs();
        echoLaneKnobs();
    }
    // 2026-11-24: the LANE drawing knobs follow the shown lane: CC lane = cursor step and its value,
    // VEL = the selected note and its VEL (0-127 on the knob, shown in %)
    void echoLaneKnobs()
    {
        const int ls = choiceAt(kLaneSel);
        tLnMode_.store(ls);
        if (ls > 0)
        {
            const ParamLane& L = ed().lane[ls - 1];
            int& c = lnCur_[ls - 1];
            c = std::max(0, std::min((int)L.steps - 1, c));
            tLnStep_.store(c + 1); tLnVal_.store(L.val[c]);
            echo(kLnStep, (float)(c + 1)); echo(kLnValue, (float)L.val[c]);
        }
        else
        {
            Note* n = selNote();
            tLnStep_.store(n ? sel_ + 1 : 0);
            tSel_.store(n ? sel_ + 1 : 0); dispCount_.store(ed().count);   // the text of Lane Step reads these
            tLnVal_.store(n ? (int)std::lround(n->v * 100) : 0);
            if (n) { echo(kLnStep, (float)(sel_ + 1)); echo(kLnValue, std::round(n->v * kValMax)); }
        }
        // texts and the cursor marker only when something changed (display traffic, see knownIssues)
        const long long key = (((long long)ls * 1000 + tLnStep_.load()) * 1000 + tLnVal_.load()) * 1000 + ed().count;
        if (lnKey_ != key) { lnKey_ = key; textNotify(kLnStep); textNotify(kLnValue); viewDirty_ = true; }
    }
    void echoKnobs()
    {
        echo(kSequence, (float)(edSeq_ + 1));
        echo(kViewLow, (float)std::max(-32, std::min(31, viewLow_)));
        echo(kViewStart, (float)(viewStart_ + 1));
        Note* n = selNote();
        if (!n) return;
        const float q = snapQ();
        const float grid = std::round(n->st / q) * q;
        echo(kNoteSel, (float)(sel_ + 1));
        // 2026-11-25 (user): Degree turns like a normal knob. A Q-Link writes 1/128 of the range at a time
        // (measured on the MPC), less than one degree band; a write back to the band middle after each
        // write kept the degree from changing. So the knob is set only when it points to another degree.
        {
            int list[kPitchN];
            const int m = maskedDegrees(list);
            const int at = std::max(0, std::min(m - 1, (int)std::lround(get(kDeg)) * m / 64));
            const float mid = degreeKnob(*n);
            const long key = (long)edSeq_ * 1024 + sel_;   // another note: the knob goes to the middle of its degree
            if (key != degKey_ || at != std::max(0, std::min(m - 1, (int)mid * m / 64))) echo(kDeg, mid);
            degKey_ = key;
        }
        echo(kPeriod, (float)tuning_.periodOf(n->pitch));
        echo(kMove, (float)std::lround(grid / q));
        echo(kLen, (float)std::max(1L, std::lround(n->len / q)));
        echo(kNudge, (float)std::lround((n->st - grid) * 96.0f));
    }

    // keep the selected note on screen
    void keepVisible()
    {
        Note* n = selNote();
        if (!n) return;
        const float z = zoom();
        if (n->st < viewStart_ - kEps || n->st >= viewStart_ + z - kEps)
        {
            viewStart_ = std::max(0, std::min(ed().steps - 1, (int)std::floor(n->st) - (int)(z / 4)));
            viewDirty_ = true;
        }
        const int rel = n->pitch - kCenter;
        if (rel < viewLow_ || rel >= viewLow_ + kRows)
        {
            viewLow_ = std::max(-kCenter, std::min(kPitchN - kRows - kCenter, rel - kRows / 2));
            viewDirty_ = true;
        }
    }

    // 2.8: the LANE settings show the shown CC lane of the edited sequence
    void echoLane()
    {
        const int ls = choiceAt(kLaneSel);
        if (ls <= 0) return;
        const ParamLane& L = ed().lane[ls - 1];
        echo(kLnSteps, (float)L.steps); echo(kLnRate, (float)L.rate);
        echo(kLnMode, (float)L.mode); echo(kLnRatio, (float)L.ratio); echo(kLnFine, (float)L.fine);
        echo(kLnDir, (float)L.dir); echo(kLnRest, (float)L.rest);
        textNotify(kLnFine);
    }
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
        else setEdSeq(k);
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
        else if (k == engSeq_) buildTables(model_->seqs[engSeq_], tuning_, tables_[tIdx_]);
    }
    void afterSeqChange()
    {
        clearSel();   // selection phase: a sequence paste or clear ends the selection and the UNDO history
        dropUndo();
        sel_ = -1;
        modelDirty_ = true;
        savedDirty_ = true;
        echoSequence();
    }
    // ===== direct-params: ASSIGN ===================================================================
    // slot k of sequence q: 0-3 lanes, 4-11 locks
    // the target of MATRIX row k (0-31): rows 1-14 are the slots (user 2026-12-17)
    static Target& slotTarget(Sequence& q, int k) { return k < 4 ? q.lane[k].tgt : k < 12 ? q.lockTgt[k - 4] : k == 12 ? q.parTgt : k == 13 ? q.maxTgt : q.mx.t[k - kMxSlots]; }
    static const Target& rowTarget(const Sequence& q, int k) { return slotTarget(const_cast<Sequence&>(q), k); }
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
    // that layer (as the keygroup Target did, user 2026-11-29)
    void layerEdit()
    {
        textNotify(kAsLayer);
        { std::lock_guard<std::mutex> l(asMutex_); asLayerKnob_ = getInt(kAsLayer); }
        listsNotify();
        Target& t = slotTarget(ed(), choiceAt(kAsSlot));
        const int L = getInt(kAsLayer);
        if (!t.on() || L == 0 || layerOfId(t.id) == 0) return;
        if (t.mode == 1 && (keys_.trackOf(t.track) != getInt(kAsTrack) || t.inst != instOfKnob(getInt(kAsTarget)))) return;
        const int base = t.id & (kAllLayers - 1);
        const int nid = L == 9 ? (layerId(base, 1) ? (layerId(base, 1) | kAllLayers) : 0) : layerId(base, L);
        if (nid == 0 || nid == t.id) return;
        t.id = (int16_t)nid;
        modelDirty_ = true;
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
            // review SS-1: the name comes from the cache the worker fills (paramBridge may block up to about 1 s; this runs
            // under asMutex_, which the audio thread also takes); a missing name is asked for and shown when it arrives
            if (pid >= 0 && pid < kPnMax)
            {
                if (pnState_[pid].load(std::memory_order_acquire) == 2) { if (!pnName_[pid].empty()) pn = pnName_[pid]; }
                else if (pb_) { uint8_t z = 0; if (pnState_[pid].compare_exchange_strong(z, 1)) pnAny_.store(true, std::memory_order_release); }
            }
            int ln = 0, pos = 0;
            if ((t.id & kAllLayers) && std::sscanf(pn.c_str(), "Layer %d %n", &ln, &pos) == 1 && pos > 0) pn = "All Layers " + pn.substr(pos);   // user 2026-11-29
        }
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
    // review SS-1: paramBridge names by id (worker fills them outside the lock, then stores them under asMutex_)
    static constexpr int kPnMax = 4096;
    std::string pnName_[kPnMax];                         // under asMutex_
    mutable std::atomic<uint8_t> pnState_[kPnMax] = {};  // 0 unknown, 1 asked for, 2 known (pnName_ set)
    mutable std::atomic<bool> pnAny_{false};
    void nameWork()   // worker: the asked-for names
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
    // review SS-1: the audio thread hands the shown targets and the status to the worker (a sequence counter, one
    // writer): no lock, no string and no paramBridge call on the audio thread
    struct AsReq { Target t; Target mx[mmx::kRows]; uint8_t kind = 0; };   // rows 1-14 are the slots
    AsReq asReq_;
    std::atomic<uint32_t> asReqSeq_{0};
    uint32_t asReqDone_ = 0;
    int asSeenSeq_ = -1;
    void postAsReq(const Target& t, uint8_t kind)
    {
        const uint32_t q = asReqSeq_.load(std::memory_order_relaxed);
        asReqSeq_.store(q + 1, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);
        asReq_.t = t; asReq_.kind = kind;
        for (int j = 0; j < mmx::kRows; ++j) asReq_.mx[j] = slotTarget(ed(), j);
        asReqSeq_.store(q + 2, std::memory_order_release);
        asSeenSeq_ = edSeq_;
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
        static const char* const kKind[3] = {"paramBridge not loaded", "LEARN: move a parameter", "no target"};
        {
            std::lock_guard<std::mutex> l(asMutex_);
            for (int k = 0; k < 14; ++k) slotMirror_[k] = r.mx[k];
            for (int j = 0; j < mmx::kRows; ++j) mxMirror_[j] = r.mx[j];
            asStatus_ = r.kind < 3 ? kKind[r.kind] : targetName(r.t);   // user 2026-11-29: the same name as under ASSIGN
            asStatusT_ = r.kind == 3 ? r.t : Target();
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
            std::string nm = targetName(t, true);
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
    // 3.2.0: the SCALE list's row lights and position bar, from the worker's scroll and lit entry (audio thread, as the
    // ASSIGN lists: setDisp keeps the values a project restored until the first edit)
    void scaleMarks()
    {
        flist::List L;
        L.rows = kScRows; L.count = (int)scales_.size(); L.scroll = scScrollA_.load(std::memory_order_relaxed);
        const int lit = scLitA_.load(std::memory_order_relaxed);
        for (int r = 0; r < kScRows; ++r) setDisp(kScSel0 + r, L.scroll + r == lit ? 1.0f : 0.0f);
        float bx[flist::kBarPieces], by[flist::kBarPieces];
        L.bar(bx, by);
        for (int k = 0; k < flist::kBarPieces; ++k) { setDisp(kScBar0 + 2 * k, bx[k]); setDisp(kScBar0 + 2 * k + 1, by[k]); }
    }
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
        applyAssign();
    }
    // user 2026-11-28: Mode Off clears the slot; Fixed / Row Pad change only an assigned slot (an empty slot waits
    // for a PARAM touch)
    void applyMode(int m)
    {
        Target& t = slotTarget(ed(), choiceAt(kAsSlot));
        if (m == 0) t = Target();
        else { assignStatus(); return; }   // scalaSeq: Fixed only; an empty slot waits for a PARAM touch
        modelDirty_ = true;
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
            auto& w = ed();
            for (int k = 0; k < 8; ++k) setDisp(kLockOn0 + k, slotTarget(w, 4 + k).on() ? 1.0f : 0.0f);
            const int ls = choiceAt(kLaneSel);
            setDisp(kLaneOn, ls > 0 && slotTarget(w, ls - 1).on() ? 1.0f : 0.0f);
            for (int k = 0; k < 4; ++k) setDisp(kLaneMark0 + k, slotTarget(w, k).on() ? 1.0f : 0.0f);
            for (int k = 0; k < 2; ++k) setDisp(kOpMark0 + k, slotTarget(w, 12 + k).on() ? 1.0f : 0.0f);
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
                if (choiceAt(kAsOpen) == 0) { echo(kAsSlot, (float)(12 + choiceAt(kAsOp))); echoAssign(); searchReset(); }   // user 2026-12-16: closing forgets the search
                textNotify(kAsTitle); textNotify(kAsHint);
            }
            else if (i == kParRest) { ed().parRest = (uint8_t)std::max(0, std::min(127, getInt(kParRest))); modelDirty_ = true; }
            else if (v >= 0.5f)   // Lane Assign, Lock Assign 1-8
            {
                echo(i, 0);
                int slot;
                if (i == kLaneAs) { const int ls = choiceAt(kLaneSel); if (ls <= 0) continue; slot = ls - 1; }
                else slot = 4 + (i - kLockAs0);
                echo(kAsSlot, (float)slot);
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
        const Target& t = slotTarget(ed(), choiceAt(kAsSlot));
        echo(kAsMode, (float)t.mode);
        if (t.on())
        {
            echo(kAsTrack, (float)std::max(1, keys_.trackOf(t.track)));   // review PB-15
            echo(kAsTarget, (float)targetKnobOf(t.inst));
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
    void applyAssign()
    {
        const int inst = choiceAt(kAsMode) == 0 ? 0 : pickInst();
        if (inst < 0) return;   // the insert has no effect any more
        Target& t = slotTarget(ed(), choiceAt(kAsSlot));
        if (choiceAt(kAsMode) == 0) t = Target();
        else
        {
            t.mode = 1; t.track = (int8_t)keys_.keyFast(getInt(kAsTrack)); t.inst = (int16_t)inst; t.id = (int16_t)asPickId_;   // review PB-15: track = a key; user 2026-12-16: the picked entry's id (a layer parameter, All Layers too)
        }
        { std::lock_guard<std::mutex> l(asMutex_); asTargetKnob_ = getInt(kAsTarget); asTrackKnob_ = getInt(kAsTrack); asLayerKnob_ = getInt(kAsLayer); }
        listsNotify();
        modelDirty_ = true;
        assignStatus();
    }
    void assignStatus()
    {
        const Target& t = slotTarget(ed(), choiceAt(kAsSlot));
        sigOn_.store(t.on()); sigMode_.store(t.mode); sigInst_.store(t.inst); sigId_.store(t.id);
        sigTrack_.store(keys_.trackOf(t.track));
        sigGen_.fetch_add(1);
        textNotify(kAsTitle); textNotify(kAsHint);
        postAsReq(t, !pb_ ? 0 : asArmed_.load() ? 1 : !t.on() ? 2 : 3);   // the texts are built on the worker
    }
    void takeLearn()
    {
        if (!learnReady_.load(std::memory_order_acquire)) return;
        learnReady_.store(false);
        Target& t = slotTarget(ed(), choiceAt(kAsSlot));
        t.mode = 1; t.track = (int8_t)keys_.keyFast(learnTrack_.load()); t.inst = (int16_t)learnInst_.load(); t.id = (int16_t)learnId_.load();
        modelDirty_ = true;
        echo(kAsLearn, 0);
        echoAssign();
    }

    void echoSequence()
    {
        Sequence& s = ed();
        echoAssign();   // direct-params
        echo(kParRest, (float)s.parRest);   // 2026-11-28
        echo(kSteps, s.steps); echo(kRangeStart, s.rStart + 1); echo(kRangeEnd, s.rEnd + 1); echo(kSwing, s.swing);
        echo(kRMode, (float)s.mode); echo(kRRatio, (float)s.ratio); echo(kRFine, (float)s.fine); textNotify(kRFine);   // 2.8
        echoLane();
        echo(kCursor, cursor_);
        for (int d = 0; d < 31; ++d) echo(kMask0 + d, tuning_.mask[d] ? 1.0f : 0.0f);
        sel_ = firstSel();
        viewStart_ = std::min(viewStart_, s.steps - 1);
        echoNote();
        keepVisible();
    }

    // move note i to start st (keeps the list sorted); returns its new index
    // 2.7: the < > step buttons. Each stops at the ends. Move skips places where the note does not fit
    // and goes to the next free one in that direction.
    void stepButton(int i)
    {
        Sequence& s = ed();
        Note* n = selNote();
        const int dir = (i == kNoteNext || i == kMoveNext || i == kLenNext) ? 1 : -1;
        switch (i)
        {
            case kNotePrev: case kNoteNext:
                // 12d: the next / previous note alone, from the first selected; nothing selected: > first, < last
                if (s.count > 0) { selectAlone(n ? std::max(0, std::min(s.count - 1, sel_ + dir)) : (dir > 0 ? 0 : s.count - 1)); keepVisible(); }
                break;
            case kMovePrev: case kMoveNext:
            {
                if (!n) break;
                const float q = snapQ();
                const float grid = std::round(n->st / q) * q, off = n->st - grid;
                const long b = std::lround(grid / q);
                if (group()) { onEdit(kMove, (float)(b + dir)); break; }   // selection phase: the group, one snap step
                for (long c = b + dir; ; c += dir)
                {
                    const float st = c * q + off;
                    if (st < -kEps || st + n->len > s.steps + kEps) break;   // the sequence start or end
                    if (s.fitsPitch(std::max(0.0f, st), n->len, n->pitch, sel_)) { onEdit(kMove, (float)c); break; }
                }
                break;
            }
            case kLenPrev: case kLenNext:
                if (n) onEdit(kLen, (float)(std::max(1L, std::lround(n->len / snapQ())) + dir));
                break;
            default: break;
        }
    }

    int moveNote(int i, float st)
    {
        Sequence& s = ed();
        Note moved = s.notes[i];
        moved.st = st;
        s.remove(i);
        return s.insert(moved);
    }

    static bool isNoteKnob(int i)
    {
        return i == kDeg || i == kPeriod || i == kMove || i == kLen || i == kNudge || i == kVel || i == kGlide || i == kRatch
            || i == kFade || i == kDuty;
    }
    // 12d: the controls that show the first selected note ("-" when nothing is selected)
    static bool isNoteControl(int i)
    {
        return isNoteKnob(i) || i == kNoteSel || i == kDegText || (i >= kLane0 && i < kMask0) || (i >= kLock0 && i < kLock0 + 4)
            || (i >= kLock4 && i < kLock4 + 4);
    }
    // edits that UNDO records too (user, during the build): chance and lock edits of notes and the VEL lane value
    // (merged per knob like the note knobs), DELETE, Clear Note and Clear All (one step each)
    static bool isUndoEdit(int i)
    {
        return isNoteKnob(i) || (i >= kLane0 && i < kMask0) || (i >= kLock0 && i < kLock0 + 4) || (i >= kLock4 && i < kLock4 + 4)
            || i == kLnValue || i == kDelete || i == kClearNote || i == kClearAll;
    }
    static bool isViewEdit(int i)   // selecting and viewing: no edit (UNDO merging goes on)
    {
        return i == kNoteSel || i == kViewStart || i == kViewLow || i == kZoom || i == kSnap || i == kListOpen || i == kNotePrev
            || i == kNoteNext || i == kLaneSel || i == kLnStep;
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
    void onEditInner(int i, float v)
    {
        trustRestored_ = false;
        Sequence& s = ed();
        Note* n = selNote();
        const int iv = (int)std::lround(v);
        if (isNoteKnob(i) && n && group())   // selection phase: relative on every selected note (user: all relative)
        {
            const float q = snapQ();
            switch (i)
            {
                case kVel: { const float d = v / 100 - n->v; forSel([&](Note& x, int) { x.v = std::max(0.0f, std::min(1.0f, x.v + d)); }, -1); break; }
                case kGlide: { const float d = v - n->gl; forSel([&](Note& x, int) { x.gl = std::max(0.0f, std::min(1.0f, x.gl + d)); }, -1); break; }
                case kRatch: { const int d = iv - n->r; forSel([&](Note& x, int) { x.r = (int8_t)std::max(1, std::min(8, x.r + d)); }, -1); break; }
                case kFade: { const int d = iv - n->fd; forSel([&](Note& x, int) { x.fd = (int8_t)std::max(-50, std::min(50, x.fd + d)); }, -1); break; }
                case kDuty: { const float d = v - n->d; forSel([&](Note& x, int) { x.d = std::max(0.05f, std::min(0.95f, x.d + d)); }, -1); break; }
                case kDeg:
                {
                    int list[kPitchN];
                    const int m = maskedDegrees(list);
                    const int knew = std::max(0, std::min(m - 1, iv * m / 64));
                    int kold = 0;
                    for (int j = 0; j < m; ++j) if (list[j] <= tuning_.degreeOf(n->pitch)) kold = j;
                    if (!groupMaskShift(knew - kold)) echoKnobs();
                    keepVisible();
                    break;
                }
                case kPeriod:
                {
                    const int dp = (iv - tuning_.periodOf(n->pitch)) * tuning_.size();
                    if (dp != 0 && groupFits(0, dp, sel_, n->st, n->pitch)) { groupMove(0, dp); keepVisible(); }
                    else echoKnobs();
                    break;
                }
                case kMove:
                {
                    const float grid = std::round(n->st / q) * q, off = n->st - grid;
                    const float st = std::max(0.0f, iv * q + off);
                    if (std::fabs(st - n->st) > kEps && groupFits(st - n->st, 0, sel_, n->st, n->pitch)) groupMove(st - n->st, 0);
                    keepVisible();
                    break;
                }
                case kLen:
                {
                    const float len = std::max(kMinLen, std::min(iv * q, s.maxLenPitch(n->st, n->pitch, sel_)));
                    if (std::fabs(len - n->len) > kEps) groupLen(len - n->len, -1);
                    break;
                }
                case kNudge:
                {
                    const int half = std::max(0, std::min(31, (int)std::lround(q * 48.0f) - 1));   // inside half a snap step
                    const float grid = std::round(n->st / q) * q;
                    const float st = std::max(0.0f, grid + std::max(-half, std::min(half, iv)) / 96.0f);
                    const float d = st - n->st;
                    bool ok = std::fabs(d) > kEps;
                    forSel([&](Note& x, int) {   // all or nothing: every note stays inside half a snap step of its line
                        const float g = std::round(x.st / q) * q;
                        if (std::fabs((x.st + d - g) * 96.0f) > half + 0.5f) ok = false;
                    }, -1);
                    if (ok && groupFits(d, 0, sel_, n->st, n->pitch)) groupMove(d, 0);
                    break;
                }
                default: break;
            }
            echoNote();
            return;
        }
        switch (i)
        {
            case kSequence: setEdSeq(std::max(0, std::min(kSeqs - 1, iv - 1))); break;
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
            // 2.8: rate mode, locks, lock CCs and lanes of the edited sequence
            case kRMode: s.mode = std::max(0, std::min(1, iv)); echo(kRMode, (float)s.mode); modelDirty_ = true; break;
            case kRRatio: s.ratio = std::max(0, std::min(kNumRatios - 1, iv)); echo(kRRatio, (float)s.ratio); modelDirty_ = true; textNotify(kRFine); break;
            case kRFine: s.fine = std::max(-10, std::min(10, iv)); modelDirty_ = true; textNotify(kRFine); break;
            case kLock0: case kLock0 + 1: case kLock0 + 2: case kLock0 + 3:
            case kLock4: case kLock4 + 1: case kLock4 + 2: case kLock4 + 3:
            {
                const int k = i < kLock4 ? i - kLock0 : 4 + (i - kLock4);
                if (n)
                {
                    n->lock[k] = (int16_t)std::max(-1, std::min(kValMax, iv)); modelDirty_ = true;
                    if (group()) { const int16_t lv = n->lock[k]; forSel([&](Note& x, int) { x.lock[k] = lv; }, sel_); }   // user: all selected
                }
                break;
            }
            case kLaneSel: echo(kLaneSel, (float)choiceAt(kLaneSel)); echoLane(); echoLaneKnobs(); viewDirty_ = true; break;
            // 2026-11-24: LANE drawing knobs
            case kLnStep:
            {
                const int ls = choiceAt(kLaneSel);
                if (ls > 0) lnCur_[ls - 1] = std::max(0, std::min((int)s.lane[ls - 1].steps - 1, iv - 1));
                else if (s.count > 0) { selectAlone(std::max(0, std::min(s.count - 1, iv - 1))); keepVisible(); }   // 12d: alone
                echoLaneKnobs();
                break;
            }
            case kLnValue:
            {
                const int ls = choiceAt(kLaneSel);
                if (ls > 0) { s.lane[ls - 1].val[lnCur_[ls - 1]] = (uint16_t)std::max(0, std::min(kValMax, iv)); savedDirty_ = true; }
                else if (n)   // 12d: every selected note by the same amount
                {
                    const float d = std::max(0.01f, std::min(1.0f, iv / (float)kValMax)) - n->v;
                    forSel([&](Note& x, int) { x.v = std::max(0.01f, std::min(1.0f, x.v + d)); }, -1);
                    echo(kVel, n->v * 100);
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
                    case kLnRate: L.rate = (uint8_t)std::max(0, std::min(kNumMusRates - 1, iv)); break;
                    case kLnMode: L.mode = (uint8_t)std::max(0, std::min(1, iv)); break;
                    case kLnRatio: L.ratio = (uint8_t)std::max(0, std::min(kNumRatios - 1, iv)); textNotify(kLnFine); break;
                    case kLnFine: L.fine = (int8_t)std::max(-10, std::min(10, iv)); textNotify(kLnFine); break;
                    case kLnDir: L.dir = (uint8_t)std::max(0, std::min(2, iv)); break;
                    case kLnRest: L.rest = (uint16_t)std::max(0, std::min(kValMax, iv)); break;
                }
                modelDirty_ = true;
                break;
            }
            case kSteps:
            {
                // 2026-11-22 (user): a Range End at the last step follows Steps (16 -> 1 -> 16 gives 16 again);
                // a Range End inside the steps stays, and is clipped only when Steps goes below it
                const bool endAtLast = s.rEnd >= s.steps - 1;
                // 2026-11-22 (user): notes outside the new Steps are kept, not deleted (common/kept_hits.h)
                s.setSteps(std::max(1, std::min(kMaxSteps, iv)), keptScratch_);
                for (int k = s.count; k < s.count + s.kept; ++k) setSel(s.notes[k], false);   // selection phase: kept notes are not selected
                if (endAtLast) s.rEnd = s.steps - 1;
            }
                cursor_ = std::min(cursor_, (float)s.steps - snapQ());
                viewStart_ = std::min(viewStart_, s.steps - 1);
                echo(kRangeStart, s.rStart + 1); echo(kRangeEnd, s.rEnd + 1);
                modelDirty_ = true; echoNote();
                break;
            case kRangeStart: s.rStart = std::max(0, std::min(s.steps - 1, iv - 1)); s.rEnd = std::max(s.rEnd, s.rStart);
                echo(kRangeEnd, s.rEnd + 1); modelDirty_ = true; break;
            case kRangeEnd: s.rEnd = std::max(0, std::min(s.steps - 1, iv - 1)); s.rStart = std::min(s.rStart, s.rEnd);
                echo(kRangeStart, s.rStart + 1); modelDirty_ = true; break;
            case kSwing: s.swing = std::max(50.0f, std::min(75.0f, v)); modelDirty_ = true; break;
            case kRoot: case kRootTune: applyRoot(); modelDirty_ = true; break;
            case kSnap: echoNote(); break;
            case kPadNote:
                // 2.5: jump over 45-91 (the sequence notes) in the direction of the turn
                if (!padNoteOk(iv)) { const int nv = iv > padNote_ ? kPadHighMin : kPadLowMax; echo(kPadNote, (float)nv); padNote_ = nv; }
                else padNote_ = iv;
                viewDirty_ = true;
                break;
            case kGroup: case kStepEntry: viewDirty_ = true; break;
            case kZoom: keepVisible(); viewDirty_ = true; break;
            case kNoteSel:   // 12d: the note there alone; nothing selected: up = the first note, down = the last
            {
                const int prev = noteSelPrev_;
                noteSelPrev_ = iv;
                if (s.count <= 0) break;
                if (n) { if (iv - 1 != sel_) selectAlone(std::max(0, std::min(s.count - 1, iv - 1))); else echoNote(); }
                else if (iv != prev) selectAlone(iv > prev ? 0 : s.count - 1);
                keepVisible();
                break;
            }
            case kDeg:
                if (n)
                {
                    int list[kPitchN];
                    const int m = maskedDegrees(list);
                    const int d = list[std::max(0, std::min(m - 1, iv * m / 64))];
                    const int p = std::max(0, std::min(kPitchN - 1, kCenter + tuning_.periodOf(n->pitch) * tuning_.size() + d));
                    if (p != n->pitch && s.fitsPitch(n->st, n->len, p, sel_)) { n->pitch = (int16_t)p; modelDirty_ = true; keepVisible(); }
                    else echoKnobs();
                }
                break;
            case kPeriod:
                if (n)
                {
                    const int p = std::max(0, std::min(kPitchN - 1, kCenter + iv * tuning_.size() + tuning_.degreeOf(n->pitch)));
                    if (p != n->pitch && s.fitsPitch(n->st, n->len, p, sel_)) { n->pitch = (int16_t)p; modelDirty_ = true; keepVisible(); }
                    else echoKnobs();
                }
                break;
            case kMove:
                if (n)
                {
                    const float q = snapQ();
                    const float grid = std::round(n->st / q) * q, off = n->st - grid;
                    const float st = std::max(0.0f, std::min((float)s.steps - n->len, iv * q + off));   // end stops at the sequence end
                    if (std::fabs(st - n->st) > kEps && s.fitsPitch(st, n->len, n->pitch, sel_))
                    {
                        sel_ = moveNote(sel_, st);
                        modelDirty_ = true;
                    }
                    echoNote();
                    keepVisible();
                }
                break;
            case kLen:
                if (n)
                {
                    const float q = snapQ();
                    const float len = std::max(kMinLen, std::min(iv * q, s.maxLenPitch(n->st, n->pitch, sel_)));
                    if (std::fabs(len - n->len) > kEps) { n->len = len; modelDirty_ = true; }
                    echo(kLen, (float)std::max(1L, std::lround(n->len / q)));
                }
                break;
            case kNudge:
                if (n)
                {
                    const float q = snapQ();
                    const int half = std::max(0, std::min(31, (int)std::lround(q * 48.0f) - 1));   // inside half a snap step
                    const int nd = std::max(-half, std::min(half, iv));
                    const float grid = std::round(n->st / q) * q;
                    const float st = std::max(0.0f, grid + nd / 96.0f);
                    if (std::fabs(st - n->st) > kEps && s.fitsPitch(st, n->len, n->pitch, sel_)) { sel_ = moveNote(sel_, st); modelDirty_ = true; }
                    echo(kNudge, (float)std::lround((ed().notes[sel_].st - grid) * 96.0f));
                }
                break;
            case kViewLow: viewLow_ = std::max(-kCenter, std::min(kPitchN - kRows - kCenter, iv)); viewDirty_ = true; break;
            case kViewStart: viewStart_ = std::max(0, std::min(s.steps - 1, iv - 1)); viewDirty_ = true; break;
            case kVel: if (n) { n->v = v / 100; modelDirty_ = true; } break;
            case kGlide: if (n) { n->gl = v; modelDirty_ = true; } break;
            case kRatch: if (n) { n->r = (int8_t)iv; modelDirty_ = true; } break;
            case kFade: if (n) { n->fd = (int8_t)iv; modelDirty_ = true; } break;
            case kDuty: if (n) { n->d = v; modelDirty_ = true; } break;
            case kCursor: cursor_ = std::max(0.0f, std::min((float)s.steps - snapQ(), snapTo(v))); viewDirty_ = true; break;
            case kClearNote:
                if (v >= 0.5f)
                {
                    if (n)
                    {
                        if (group()) forSel([&](Note& x, int) { for (Cell& c : x.ch) clearCell(c); }, -1);   // user: all selected
                        else for (Cell& c : n->ch) clearCell(c);
                        modelDirty_ = true;
                    }
                    echo(kClearNote, 0);
                    echoNote();
                }
                break;
            case kClearAll:
                if (v >= 0.5f) { clearArmed_ = true; clearArmMs_ = msNow(); }   // armed: the switch stays lit
                else if (clearArmed_)
                {
                    clearArmed_ = false;   // second touch within 3 s: clear every chance op of the sequence
                    for (int k = 0; k < s.count; ++k) for (Cell& c : s.notes[k].ch) clearCell(c);   // keeps the selection
                    modelDirty_ = true;
                    echoNote();
                }
                break;
            case kDelete:
                if (v >= 0.5f)
                {
                    deleteSelected();
                    echo(kDelete, 0);
                }
                break;
            default:
                if (i >= kLane0 && i < kMask0 && n)
                {
                    const int l = (i - kLane0) / 4, f = (i - kLane0) % 4;
                    Cell& c = n->ch[l];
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
                        const int lo = o.unit == U_DEG ? 0 : o.lo;
                        const int a = std::max(lo, std::min(o.hi, iv));
                        c.amt = (uint8_t)a;
                        if (a != iv) echo(i, a);
                    }
                    if (group()) { const Cell src = c; forSel([&](Note& x, int) { copyCell(x.ch[l], src); }, sel_); }   // user: the lead's lane on all
                    modelDirty_ = true;
                }
                else if (i >= kMask0 && i < kMask0 + 31)
                {
                    const int d = i - kMask0;
                    tuning_.mask[d] = v >= 0.5f;
                    int on = 0;
                    for (int k = 0; k < tuning_.size() && k < kMaxMask; ++k) on += tuning_.mask[k] ? 1 : 0;
                    if (on == 0) { tuning_.mask[d] = true; echo(i, 1); }
                    for (int k = 0; k < kMaxMask; ++k) model_->mask[k] = tuning_.mask[k];
                    rebuildAll();
                    echoKnobs();
                    modelDirty_ = true;
                }
                break;
        }
    }

    void deleteSelected()   // 12d: every selected note (the UNDO step is opened by onEdit)
    {
        Sequence& s = ed();
        for (int i = s.count - 1; i >= 0; --i) if (isSel(s.notes[i])) s.remove(i);
        modelDirty_ = true;
        syncRef();
    }

    // a short preview of the selected note (touch and knob edits)
    void preview(int idx = -2)   // the reference note, or note idx
    {
        Sequence& s = ed();
        if (idx == -2) idx = sel_;
        Note* n = (idx >= 0 && idx < s.count) ? &s.notes[idx] : nullptr;
        if (!n) return;
        if (previewCh_ >= 0) stopNote(previewCh_);
        previewCh_ = startNote((float)tuning_.midiOf(n->pitch), n->v);
        previewOffMs_ = msNow() + 200;
        previewSent_ = true;
    }

    // ===== audio thread: selection, UNDO, group edits (selection phase, user 2026-12-05) ===========
    struct NoteList { int count = 0, kept = 0, steps = kMaxSteps; Note notes[kMaxNotes]; };
    using UndoSnap = NoteList;
    int tool() const { return choiceAt(kTool); }
    int selCount() { const Sequence& s = ed(); int n = 0; for (int i = 0; i < s.count; ++i) n += isSel(s.notes[i]) ? 1 : 0; return n; }
    static void clearSelIn(Sequence& q) { for (int i = 0; i < q.count + q.kept; ++i) setSel(q.notes[i], false); }
    void clearSel() { clearSelIn(ed()); viewDirty_ = true; }
    void selectAll() { Sequence& s = ed(); for (int i = 0; i < s.count; ++i) setSel(s.notes[i], true); viewDirty_ = true; }
    bool group() { return selCount() > 1; }   // 12d: from 2 selected notes the group rules apply

    // UNDO: one step = the note list of the edited sequence before an edit. beginUndo() copies it into the open step;
    // endUndo() keeps it only when the notes changed (the selection flag does not count).
    static bool noteEq(const Note& a, const Note& b)
    {
        return std::fabs(a.st - b.st) < kEps && std::fabs(a.len - b.len) < kEps && Sequence::sameButLen(a, b);
    }
    void snapInto(UndoSnap& u)
    {
        const Sequence& s = ed();
        u.count = s.count; u.kept = s.kept; u.steps = s.steps;
        std::memcpy(u.notes, s.notes, sizeof(Note) * (size_t)(s.count + s.kept));
    }
    void beginUndo() { snapInto(undo_[kUndo]); undoOpen_ = true; }
    bool undoChanged()
    {
        const UndoSnap& u = undo_[kUndo];
        const Sequence& s = ed();
        if (u.count != s.count || u.kept != s.kept) return true;
        for (int i = 0; i < s.count + s.kept; ++i) if (!noteEq(u.notes[i], s.notes[i])) return true;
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
        // the notes at full length (with the Steps of the snapshot), split again for the current Steps: Steps may
        // have changed since (it is not an UNDO step), and no active note may lie outside Steps
        Sequence& s = ed();
        const int n = keephits::logical(u.notes, u.count, u.kept, u.steps, kMinLen, kEps, Sequence::sameButLen, keptScratch_);
        s.fromList(keptScratch_, n);
        modelDirty_ = true;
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
    // a knob edit of notes: one UNDO step per knob, merged while the same knob keeps turning
    void knobUndoBefore(int i) { if (i != undoKnob_) { undoKnob_ = i; beginUndo(); } }
    void knobUndoAfter() { if (undoOpen_) endUndo(); }

    // the notes the header actions take: the selection (12d: nothing selected = nothing)
    int collect()
    {
        const Sequence& s = ed();
        int n = 0;
        for (int i = 0; i < s.count; ++i) if (isSel(s.notes[i])) gScratch_[n++] = s.notes[i];
        return n;
    }
    // does the selection fit dSt steps later and dPitch pitches up? Only unselected notes are in the way (the selected
    // ones move together). Note `li` (the dragged note; -1 = none) counts at (lst, lpitch), its place before the drag.
    bool groupFits(float dSt, int dPitch, int li, float lst, int lpitch)
    {
        const Sequence& s = ed();
        for (int i = 0; i < s.count; ++i)
        {
            if (!isSel(s.notes[i])) continue;
            const bool lead = i == li;
            const float st = (lead ? lst : s.notes[i].st) + dSt, len = s.notes[i].len;
            const int p = (lead ? lpitch : s.notes[i].pitch) + dPitch;
            if (p < 0 || p >= kPitchN || st < -kEps || st + len > s.steps + kEps) return false;
            for (int k = 0; k < s.count; ++k)
            {
                const Note& o = s.notes[k];
                if (isSel(o) || o.pitch != p) continue;
                if (st < o.st + o.len - kEps && o.st < st + len - kEps) return false;
            }
        }
        return true;
    }
    // move every selected note dSt steps and dPitch pitches (check groupFits first)
    void groupMove(float dSt, int dPitch)
    {
        Sequence& s = ed();
        int n = 0;
        for (int i = s.count - 1; i >= 0; --i)
            if (isSel(s.notes[i]))
            {
                gScratch_[n++] = s.notes[i];
                s.remove(i);
            }
        for (int k = 0; k < n; ++k)
        {
            Note h = gScratch_[k];
            h.st = std::max(0.0f, h.st + dSt);
            h.pitch = (int16_t)(h.pitch + dPitch);
            s.insert(h);
        }
        modelDirty_ = true;
        sel_ = firstSel();
    }
    // relative changes of the selected notes (knobs and the length drag); note `skip` was already changed (-1 = none)
    template <class F> void forSel(F f, int skip)
    {
        Sequence& s = ed();
        for (int i = 0; i < s.count; ++i)
            if (isSel(s.notes[i]) && i != skip) f(s.notes[i], i);
        modelDirty_ = true;
    }
    void groupLen(float dLen, int skip)
    {
        Sequence& s = ed();
        forSel([&](Note& h, int i) {
            const float room = s.maxLenPitch(h.st, h.pitch, i);
            h.len = std::max(std::min(minLen(), room), std::min(room, h.len + dLen));
        }, skip);
    }
    // the pitch d scale-mask degrees from pitch p (an off-mask pitch keeps its distance to the mask degree below it);
    // -1 = outside the pitch range
    int maskShift(int p, int d)
    {
        int list[kPitchN];
        const int m = maskedDegrees(list), n = tuning_.size();
        int per = tuning_.periodOf(p), dg = tuning_.degreeOf(p), k = -1;
        for (int j = 0; j < m; ++j) if (list[j] <= dg) k = j;
        int off;
        if (k < 0) { k = m - 1; --per; off = dg + n - list[k]; }
        else off = dg - list[k];
        int nk = k + d;
        per += (int)std::floor((double)nk / m);
        nk = ((nk % m) + m) % m;
        const int q = kCenter + per * n + list[nk] + off;
        return q >= 0 && q < kPitchN ? q : -1;
    }
    // the selected notes moved d mask degrees (all or nothing)
    bool groupMaskShift(int d)
    {
        Sequence& s = ed();
        if (d == 0) return false;
        int np[kMaxNotes];
        for (int i = 0; i < s.count; ++i)
        {
            if (!isSel(s.notes[i])) continue;
            np[i] = maskShift(s.notes[i].pitch, d);
            if (np[i] < 0) return false;
            for (int k = 0; k < s.count; ++k)
            {
                const Note& o = s.notes[k];
                if (isSel(o) || o.pitch != np[i]) continue;
                if (s.notes[i].st < o.st + o.len - kEps && o.st < s.notes[i].st + s.notes[i].len - kEps) return false;
            }
        }
        for (int i = 0; i < s.count; ++i)   // two selected notes cannot land on one pitch at once: a mask shift keeps their order
            if (isSel(s.notes[i])) s.notes[i].pitch = (int16_t)np[i];
        modelDirty_ = true;
        return true;
    }
    // a note removed (the reference follows)
    void removeNote(int i)
    {
        ed().remove(i);
        sel_ = firstSel();
        modelDirty_ = true;
    }
    // place the notes of gScratch_[0..n) dSt later (PASTE, DUP): notes without room are left out, a note that runs into
    // the next note of its pitch or the sequence end is shortened. The placed notes become the selection. Returns how
    // many.
    int placeNotes(int n, float dSt)
    {
        Sequence& s = ed();
        int placed = 0;
        bool cleared = false;
        for (int k = 0; k < n; ++k)
        {
            Note h = gScratch_[k];
            h.st = h.st + dSt;
            if (h.st < -kEps || h.st >= s.steps - kEps) continue;
            h.st = std::max(0.0f, h.st);
            bool inside = false;
            for (int i = 0; i < s.count; ++i)
                if (s.notes[i].pitch == h.pitch && h.st >= s.notes[i].st - kEps && h.st < s.notes[i].st + s.notes[i].len - kEps) inside = true;
            const float room = s.maxLenPitch(h.st, h.pitch, -1);
            if (inside || room < kMinLen || s.full()) continue;
            h.len = std::min(h.len, room);
            if (!cleared) { clearSel(); cleared = true; }
            setSel(h, true);
            if (s.insert(h) < 0) continue;
            ++placed;
        }
        if (placed > 0)
        {
            modelDirty_ = true;
            syncRef();
            preview();
        }
        return placed;
    }
    // header actions
    void actCopy()
    {
        const int n = collect();
        if (n == 0 || !g_noteClipMutex.try_lock()) { echo(kNoteCopy, 0); return; }
        const float q = snapQ();
        float first = gScratch_[0].st;
        for (int k = 1; k < n; ++k) first = std::min(first, gScratch_[k].st);
        g_noteClip.n = n;
        g_noteClip.off = first - std::round(first / q) * q;
        for (int k = 0; k < n; ++k) { g_noteClip.h[k] = gScratch_[k]; setSel(g_noteClip.h[k], false); }
        g_noteClipHas.store(true);
        g_noteClipMutex.unlock();
        copyLitMs_ = msNow();
    }
    // PASTE at the roll position pos: the earliest copied note on the Snap line under the finger (exact while FREE is
    // held) plus its Nudge. Two or more notes keep their pitches and their distance to each other; one note goes to the
    // tapped pitch (user, during the build). Returns false when nothing was placed (PASTE stays armed).
    bool pasteAt(float pos, int tapPitch)
    {
        if (!g_noteClipMutex.try_lock()) return false;
        const int n = g_noteClip.n;
        const float off = g_noteClip.off;
        for (int k = 0; k < n; ++k) gScratch_[k] = g_noteClip.h[k];
        g_noteClipMutex.unlock();
        if (n <= 0) return false;
        if (n == 1) gScratch_[0].pitch = (int16_t)tapPitch;
        float first = gScratch_[0].st;
        for (int k = 1; k < n; ++k) first = std::min(first, gScratch_[k].st);
        const float dSt = std::max(0.0f, snapOrFree(pos) + off) - first;
        beginUndo();
        const int placed = placeNotes(n, dSt);
        endUndo();
        return placed > 0;
    }
    void actDup()
    {
        const int n = collect();
        if (n == 0) return;
        float a = 1e9f, b = -1e9f;
        for (int k = 0; k < n; ++k) { a = std::min(a, gScratch_[k].st); b = std::max(b, gScratch_[k].st + gScratch_[k].len); }
        undoKnob_ = -1;
        beginUndo();
        placeNotes(n, b - a);
        endUndo();
    }
    void actDel()
    {
        Sequence& s = ed();
        undoKnob_ = -1;
        beginUndo();
        for (int i = s.count - 1; i >= 0; --i) if (isSel(s.notes[i])) removeNote(i);
        endUndo();
        syncRef();
    }
    void actAll()   // ALL: every note of the edited sequence; again (all selected): none
    {
        const Sequence& s = ed();
        if (s.count > 0 && selCount() == s.count) clearSel();
        else selectAll();
        syncRef();
    }
    // the note at pitch p near roll px fx: inside its body or less than tolPx() from it (the nearest); -1 = none.
    // The tolerance is kTolPx, at most half a step (user: an empty step next to a note can always be drawn in)
    float tolPx() const { return std::min(kTolPx, kGW / zoom() * 0.5f); }
    int noteNear(int p, float fx)
    {
        const Sequence& s = ed();
        const float tol = tolPx();
        int best = -1;
        float bd = tol + 1;
        for (int i = s.count - 1; i >= 0; --i)   // the later note is drawn on top
        {
            const Note& n = s.notes[i];
            if (n.pitch != p) continue;
            const float a = pxOfPos(n.st), b = std::max(pxOfPos(n.st + n.len), a + 12);
            const float d = fx < a ? a - fx : fx > b ? fx - b : 0;
            if ((d == 0 || d < tol) && d < bd) { bd = d; best = i; }
        }
        return best;
    }
    // ERASE: the notes at pitch p whose body the finger passed between px x0 and x1
    void eraseSpan(int p, float x0, float x1, float tol)
    {
        Sequence& s = ed();
        const float lo = std::min(x0, x1) - tol, hi = std::max(x0, x1) + tol;
        for (int i = s.count - 1; i >= 0; --i)
        {
            if (s.notes[i].pitch != p) continue;
            const float a = pxOfPos(s.notes[i].st), b = std::max(pxOfPos(s.notes[i].st + s.notes[i].len), a + 12);
            if (a <= hi && b >= lo) removeNote(i);
        }
        echoNote();
    }
    float rowMid(int r) const { return (rowY_[r] + rowY_[r + 1]) * 0.5f * kGH; }   // from the bottom
    // box: the selection is the shown notes whose start (x) and row centre (y) are in the box (it replaces the old one)
    void boxSelect()
    {
        const float x0 = std::min(gBox_[0], gBox_[2]), x1 = std::max(gBox_[0], gBox_[2]);
        const float y0 = std::min(gBox_[1], gBox_[3]), y1 = std::max(gBox_[1], gBox_[3]);
        Sequence& s = ed();
        for (int i = 0; i < s.count; ++i)
        {
            const int r = s.notes[i].pitch - (kCenter + viewLow_);
            // user 2026-12-06: a note is in the box when any part of its body is inside it (so a note at the page's
            // first step can be taken); the body as drawn (its real length)
            const float a = pxOfPos(s.notes[i].st), b = pxOfPos(s.notes[i].st + s.notes[i].len);
            const bool in = r >= 0 && r < kRows && rowMid(r) >= y0 && rowMid(r) <= y1 && a <= x1 && b >= x0 && b > 0 && a < kGW;
            setSel(s.notes[i], in);
        }
        viewDirty_ = true;
    }
    // C9: cancel the roll gesture: its edits are taken back (the open UNDO step holds the notes before the press)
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
    // touch edits snap to the finest lines on screen: the Snap lines, or whole steps when the Snap
    // lines are hidden (closer than kMinLinePx)
    float touchQ() const { const float q = snapQ(); return q * (kGW / zoom()) >= kMinLinePx ? q : 1.0f; }
    float snapOrFree(float pos) const { const float q = touchQ(); return freeHeld() ? std::round(pos * 96.0f) / 96.0f : std::round(pos / q) * q; }
    float minLen() const { return freeHeld() ? kMinLen : touchQ(); }
    int rowPitch(float yUp) const { return std::max(0, std::min(kPitchN - 1, kCenter + viewLow_ + rowAtY(yUp / kGH))); }

    void onPress(int t, Touch& tc)
    {
        trustRestored_ = false;
        Sequence& s = ed();
        if (t == 4) { setDisp(kFreeLit, xPark(0, kFreeW, true)); return; }
        if (t == 1) { gView0_ = viewStart_; gZoom0_ = (int)zoom(); gAxis_ = 0; return; }
        if (t == 2) { gLow0_ = viewLow_; return; }
        if (t == 3 && choiceAt(kLaneSel) > 0) { gLnLast_ = -1; drawLane(tc); return; }   // 2.8: CC lane
        if (t == 3)
        {
            // the velocity bar nearest to the finger (within 14 px)
            const float fx = padPx(tc.x, kLW);   // lane px
            int best = -1;
            float bd = 14;
            for (int i = 0; i < s.count; ++i)
            {
                const float d = std::fabs(pxOfPos(s.notes[i].st) * kLK + kVelW * 0.5f - fx);
                if (s.notes[i].st >= viewStart_ - kEps && s.notes[i].st < viewStart_ + zoom() - kEps && d < bd) { bd = d; best = i; }
            }
            gVelNote_ = best;
            undoKnob_ = -1;
            if (best >= 0) { beginUndo(); selectAlone(best); setVelFromTouch(tc); echoNote(); }   // one UNDO step; 12d: it alone selected
            return;
        }
        // the roll
        const float fx = rollX(tc), pos = posOfPx(fx);
        const int pitch = rowPitch(rollYUp(tc));
        undoKnob_ = -1;
        gGroup_ = false;
        if (getNormalised(kNotePaste) >= 0.5f)   // 2026-11-26; selection phase: the copied notes
        {
            gMode_ = 0;
            if (pasteAt(pos, pitch)) { echo(kNotePaste, 0); lastSeen_[kNotePaste] = getNormalised(kNotePaste); }
            return;
        }
        const int tl = tool();
        beginUndo();
        if (tl == 2)   // ERASE: the note under the finger (with the tap tolerance); a drag erases what it passes
        {
            gMode_ = 5; gErasePitch_ = pitch; gEraseX_ = fx;
            const int i = noteNear(pitch, fx);
            if (i >= 0) { removeNote(i); echoNote(); }
            return;
        }
        const int hit = noteNear(pitch, fx);
        if (hit >= 0)
        {
            const Note& n = s.notes[hit];
            const float a = pxOfPos(n.st), b = pxOfPos(n.st + n.len);
            const float edge = std::max(12.0f, std::min(24.0f, (b - a) / 3));
            gMode_ = (fx >= b - edge && b - a >= 12) ? 3 : 2;   // 3 length, 2 move
            gWasSel_ = isSel(n);
            gGroup_ = gWasSel_ && selCount() > 1;   // a selected note moves (or lengthens) the whole selection
            gIdx_ = hit;   // 12d: the pressed note
            gOrig_ = n;
            if (tl == 0 && !gWasSel_) selectAlone(hit);   // DRAW: an unselected note alone is selected at the press (user)
            preview(hit);
            return;
        }
        if (tl == 1)   // SELECT on an empty place: a box (a tap without a drag clears the selection)
        {
            gMode_ = 4;
            gBox_[0] = gBox_[2] = fx; gBox_[1] = gBox_[3] = rollYUp(tc);
            return;
        }
        // DRAW on an empty place: a new note on the nearest snap line (or exactly, while FREE is held)
        float st = std::max(0.0f, snapOrFree(pos));
        st = std::max(st, s.minStartPitch(st + kEps, pitch, -1));   // not inside a same-pitch note
        if (st >= s.steps - kEps || s.maxLenPitch(st, pitch, -1) < kMinLen) { gMode_ = 0; return; }
        const float elen = kEntryLens[std::max(0, std::min(8, choiceAt(kEntryLen)))];
        Note nt;
        const float room = s.maxLenPitch(st, pitch, -1);
        nt.st = st; nt.len = std::min(minLen(), room); nt.pitch = (int16_t)pitch;   // a tap gets Entry Len at release
        gEntryLen_ = std::min(elen, room);
        const int idx = s.insert(nt);
        if (idx < 0) { gMode_ = 0; return; }
        gIdx_ = idx;
        gMode_ = 1;
        gAnchor_ = st;
        gOrig_ = nt;
        modelDirty_ = true;
        selectAlone(idx);   // 12d: the new note alone is selected
        preview();
    }

    void onDrag(int t, Touch& tc)
    {
        Sequence& s = ed();
        if (t == 4) return;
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
                const float stepPx = kGW / gZoom0_;
                const int vs = std::max(0, std::min(s.steps - 1, gView0_ - (int)std::lround(dx / stepPx)));
                if (vs != viewStart_) { viewStart_ = vs; viewDirty_ = true; echo(kViewStart, (float)(vs + 1)); }
            }
            else
            {
                const int z = std::max(1, std::min(kMaxSteps, gZoom0_ + (int)std::lround(dyDown / kZoomPx)));
                if (z != (int)zoom())
                {
                    const float fx0 = padPx(tc.x0, kGW);
                    const float anchor = gView0_ + fx0 / kGW * gZoom0_;   // the step under the finger stays
                    echo(kZoom, (float)z);
                    viewStart_ = std::max(0, std::min(s.steps - 1, (int)std::lround(anchor - fx0 / kGW * z)));
                    echo(kViewStart, (float)(viewStart_ + 1));
                    viewDirty_ = true;
                }
            }
            return;
        }
        if (t == 2)
        {
            const float dyDown = -(tc.y - tc.y0) * (kGH - 2);
            const int vl = std::max(-kCenter, std::min(kPitchN - kRows - kCenter, gLow0_ + (int)std::lround(dyDown / (kGH / kRows))));
            if (vl != viewLow_) { viewLow_ = vl; viewDirty_ = true; echo(kViewLow, (float)std::max(-32, std::min(31, vl))); }
            return;
        }
        if (t == 3) { if (choiceAt(kLaneSel) > 0) drawLane(tc); else if (gVelNote_ >= 0) setVelFromTouch(tc); return; }
        // the roll
        if (gMode_ == 4)   // SELECT: the box follows the finger; the notes in it are the selection
        {
            gBox_[2] = rollX(tc); gBox_[3] = rollYUp(tc);
            const float dx = (tc.x - tc.x0) * (kGW - 2), dy = (tc.y - tc.y0) * (kGH - 2);
            if (!tc.dragged && std::fabs(dx) < kDragPx && std::fabs(dy) < kDragPx) return;
            tc.dragged = true;
            boxSelect();
            return;
        }
        if (gMode_ == 5)   // ERASE: every note at the press pitch that the finger passes
        {
            const float fx = rollX(tc);
            eraseSpan(gErasePitch_, gEraseX_, fx, 0);
            gEraseX_ = fx;
            return;
        }
        if (gMode_ == 0 || gIdx_ < 0 || gIdx_ >= s.count) return;
        if (!tc.dragged)
        {
            const float dx = (tc.x - tc.x0) * (kGW - 2), dy = (tc.y - tc.y0) * (kGH - 2);
            if (std::fabs(dx) < kDragPx && std::fabs(dy) < kDragPx) return;
            tc.dragged = true;
        }
        if (gMode_ == 2 && gGroup_)   // selection phase: the whole selection, as a ghost (only the lead follows)
        {
            const float d = (rollX(tc) - rollX(tc, true)) / kGW * zoom();
            const int dp = rowAtY(rollYUp(tc) / kGH) - rowAtY(rollYUp(tc, true) / kGH);
            float st = freeHeld() ? std::round((gOrig_.st + d) * 96.0f) / 96.0f : snapOrFree(gOrig_.st + d);
            st = std::max(0.0f, st);
            if (!groupFits(st - gOrig_.st, dp, gIdx_, gOrig_.st, gOrig_.pitch)) return;   // the group stays where it last fitted
            Note& n = s.notes[gIdx_];
            const int p = gOrig_.pitch + dp;
            if (p == n.pitch && std::fabs(st - n.st) < kEps) return;
            const bool pitchChanged = p != n.pitch;
            n.pitch = (int16_t)p;
            if (std::fabs(st - n.st) > kEps) { gIdx_ = moveNote(gIdx_, st); sel_ = firstSel(); }
            modelDirty_ = true;
            echoNote();
            if (pitchChanged) preview();
            return;
        }
        const float pos = posOfPx(rollX(tc));
        Note& n = s.notes[gIdx_];
        if (gMode_ == 1)   // drawing: the press point stays one end
        {
            const float cur = std::max(0.0f, std::min((float)s.steps, snapOrFree(pos)));
            const float ml = minLen();
            float st, len;
            if (cur >= gAnchor_) { st = gAnchor_; len = std::max(ml, cur - gAnchor_); }
            else
            {
                // leftwards: stop at the end of the same-pitch note before
                st = std::max(cur, s.minStartPitch(gAnchor_, n.pitch, gIdx_));
                len = std::max(std::min(ml, s.maxLenPitch(st, n.pitch, gIdx_)), gAnchor_ - st);
            }
            len = std::min(len, s.maxLenPitch(st, n.pitch, gIdx_));   // rightwards: stop at the next same-pitch note
            if (std::fabs(st - n.st) > kEps) { gIdx_ = moveNote(gIdx_, st); sel_ = firstSel(); }
            Note& m = s.notes[gIdx_];
            if (std::fabs(len - m.len) > kEps || std::fabs(st - n.st) > kEps) { m.len = len; modelDirty_ = true; echoNote(); }
        }
        else if (gMode_ == 2)   // move in time and pitch
        {
            const float d = (rollX(tc) - rollX(tc, true)) / kGW * zoom();
            float st;
            if (freeHeld()) st = std::round((gOrig_.st + d) * 96.0f) / 96.0f;
            else
            {
                st = snapOrFree(gOrig_.st + d);   // the start lands on the nearest visible snap line
            }
            st = std::max(0.0f, std::min((float)s.steps - n.len, st));   // its end stops at the sequence end
            const int dr = rowAtY(rollYUp(tc) / kGH) - rowAtY(rollYUp(tc, true) / kGH);
            const int pitch = std::max(0, std::min(kPitchN - 1, gOrig_.pitch + dr));
            if (!s.fitsPitch(st, std::min(n.len, s.steps - st), pitch, gIdx_)) return;   // stays where it last fitted
            const bool pitchChanged = pitch != n.pitch;
            if (std::fabs(st - n.st) > kEps) { gIdx_ = moveNote(gIdx_, st); sel_ = firstSel(); }
            Note& m = s.notes[gIdx_];
            if (pitchChanged) m.pitch = (int16_t)pitch;
            if (pitchChanged || std::fabs(st - n.st) > kEps) { modelDirty_ = true; echoNote(); }
            if (pitchChanged) preview();
        }
        else if (gMode_ == 3)   // length from the right end
        {
            const float end = std::max(n.st + std::min(minLen(), s.maxLenPitch(n.st, n.pitch, gIdx_)),
                                       std::min(n.st + s.maxLenPitch(n.st, n.pitch, gIdx_), snapOrFree(pos)));
            const float len = end - n.st;
            if (std::fabs(len - n.len) > kEps) { n.len = len; modelDirty_ = true; echoNote(); }
        }
    }

    void onRelease(int t, Touch& tc)
    {
        if (t == 4) { setDisp(kFreeLit, 1.0f); return; }   // parked off the right edge of the screen
        if (t == 3 && gVelNote_ >= 0) { endUndo(); undoOpen_ = false; return; }   // selection phase: the VEL lane drag
        if (t != 0) return;
        const int tl = tool();
        Sequence& s = ed();
        if (!tc.dragged && gMode_ == 1 && gIdx_ >= 0 && gIdx_ < s.count)
        {
            s.notes[gIdx_].len = gEntryLen_;   // a tap on an empty place: a note of Entry Len
            modelDirty_ = true;
            echoNote();
        }
        if (gMode_ == 4)   // SELECT: a tap on an empty place clears the selection
        {
            if (!tc.dragged) clearSel();
            viewDirty_ = true;
        }
        if (!tc.dragged && (gMode_ == 2 || gMode_ == 3) && gIdx_ >= 0 && gIdx_ < s.count)   // a tap on a note
        {
            Note& n = s.notes[gIdx_];
            if (tl == 1) setSel(n, !gWasSel_);   // SELECT: add it or take it out
            else if (!gWasSel_) { clearSel(); setSel(s.notes[gIdx_], true); }   // DRAW: it alone is selected
            viewDirty_ = true;
        }
        if (tc.dragged && gGroup_ && gIdx_ >= 0 && gIdx_ < s.count)   // the rest of the selection follows the dragged note
        {
            if (gMode_ == 2)
            {
                const Note lead = s.notes[gIdx_];
                const float dSt = lead.st - gOrig_.st;
                const int dp = lead.pitch - gOrig_.pitch;
                // back to the lead's place before the drag, then all together
                s.notes[gIdx_].pitch = gOrig_.pitch;
                { gIdx_ = moveNote(gIdx_, gOrig_.st); sel_ = firstSel(); }
                if (groupFits(dSt, dp, gIdx_, gOrig_.st, gOrig_.pitch)) groupMove(dSt, dp);
                echoNote();
            }
            else if (gMode_ == 3) { groupLen(s.notes[gIdx_].len - gOrig_.len, gIdx_); echoNote(); }
        }
        if (gMode_ != 0) endUndo();
        undoOpen_ = false;
        gMode_ = 0;
        gGroup_ = false;
        viewDirty_ = true;
        syncRef();   // 12d: the shown note is the first selected
    }

    // 2.8: a finger on a CC lane sets the step under it to the finger height; a sweep fills the steps between
    void drawLane(const Touch& tc)
    {
        const int ls = choiceAt(kLaneSel);
        if (ls <= 0) return;
        ParamLane& L = ed().lane[ls - 1];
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
        lnCur_[ls - 1] = step;   // 2026-11-24: a touch sets the cursor
        echoLaneKnobs();
        viewDirty_ = true;
        savedDirty_ = true;
    }
    void setVelFromTouch(const Touch& tc)
    {
        Sequence& s = ed();
        if (gVelNote_ < 0 || gVelNote_ >= s.count) return;
        const float v = std::max(0.01f, std::min(1.0f, padPx(tc.y, kVelH) / kVelH));
        if (std::fabs(v - s.notes[gVelNote_].v) > 1e-4f) { s.notes[gVelNote_].v = v; modelDirty_ = true; echo(kVel, v * 100); echoLaneKnobs(); }
    }

    // ===== audio thread: keys (step entry, preview) ================================================
    // Pads 1-16 (Pad 1 Note .. +15) are the 16 visible rows, pad 1 = the bottom row.
    int keyToPitch(int key) const
    {
        const int row = key - getInt(kPadNote);
        if (row < 0 || row >= kRows) return -1;
        return std::max(0, std::min(kPitchN - 1, kCenter + viewLow_ + row));
    }

    void onKey(int key, int vel)
    {
        trustRestored_ = false;
        echo(kLastKey, (float)key);
        const int p = keyToPitch(key);
        if (p < 0) return;
        if (keyCh_[key] >= 0) offKey(key);
        keyCh_[key] = startNote((float)tuning_.midiOf(p), vel / 127.0f);
        if (!getBool(kStepEntry)) return;
        Sequence& s = ed();
        const float elen = kEntryLens[std::max(0, std::min(8, choiceAt(kEntryLen)))];
        undoKnob_ = -1;
        beginUndo();   // selection phase: each Step Entry note is an UNDO step
        int at = -1;
        for (int i = 0; i < s.count; ++i) if (std::fabs(s.notes[i].st - cursor_) < kEps) at = i;
        if (at >= 0)
        {
            const float room = s.maxLenPitch(cursor_, p, at);
            if (room >= kMinLen && s.minStartPitch(cursor_ + kEps, p, at) <= cursor_ + kEps)
            {
                s.notes[at].pitch = (int16_t)p;
                s.notes[at].len = std::max(kMinLen, std::min(elen, room));
            }
            selectAlone(at);   // 12d: it alone is selected
        }
        else
        {
            // a new note; not inside a same-pitch note, and it stops at the next one
            const float room = s.maxLenPitch(cursor_, p, -1);
            if (room >= kMinLen && s.minStartPitch(cursor_ + kEps, p, -1) <= cursor_ + kEps)
            {
                Note nt;
                nt.st = cursor_; nt.len = std::max(kMinLen, std::min(elen, room)); nt.pitch = (int16_t)p; nt.v = vel / 127.0f;
                const int idx = s.insert(nt);
                if (idx >= 0) selectAlone(idx);   // 12d: the new note alone is selected
            }
        }
        endUndo();
        undoOpen_ = false;
        cursor_ += elen;
        if (cursor_ >= s.steps - kEps) cursor_ = 0;
        echo(kCursor, cursor_);
        modelDirty_ = true;
        echoNote();
        keepVisible();
    }

    void offKey(int key)
    {
        if (key < 0 || key > 127 || keyCh_[key] < 0) return;
        stopNote(keyCh_[key]);
        keyCh_[key] = -1;
    }

    // ===== audio thread: MIDI out ==================================================================
    struct Chan { bool on = false; int note = 0; float ref = 0; int bend = 0x7FFFFFFF; uint32_t started = 0, released = 0; };

    int pickChannel()
    {
        const int first = getInt(kFirstCh) - 1;
        const int count = std::max(1, std::min(getInt(kVoices), 16 - first));
        int best = -1, oldest = first;
        for (int c = first; c < first + count; ++c)
        {
            if (!chans_[c].on) { if (best < 0 || chans_[c].released < chans_[best].released) best = c; }
            else if (chans_[c].started < chans_[oldest].started) oldest = c;
        }
        if (best >= 0) return best;
        stopNote(oldest);
        return oldest;
    }

    int bendFor(float cents) const
    {
        return scala::bendValue(cents, getInt(kBendUp), getInt(kBendDown),
                                choiceAt(kCurve) == 1 ? scala::BendCurve::Opx4 : scala::BendCurve::Symmetric);
    }
    bool inBendRange(float semis) const { return semis <= getInt(kBendUp) && semis >= -getInt(kBendDown); }

    // force: send even if the channel already has this bend (before every note-on: a synth that
    // takes all channels has one bend for all of them; measured 2026-11-21: skipped bends left
    // notes at another channel's pitch)
    void sendBend(int c, int b, bool force = false)
    {
        if (b == chans_[c].bend && !force) return;
        const int v = b + 8192;
        ring_.push((uint8_t)(0xE0 | c), (uint8_t)(v & 0x7F), (uint8_t)(v >> 7), outTime());
        chans_[c].bend = b;
    }

    int startNote(float pitch, float vel01)
    {
        const int c = pickChannel();
        const int n12 = std::max(0, std::min(127, (int)std::lround(pitch)));
        sendBend(c, bendFor((pitch - n12) * 100.0f), true);
        int v = (int)std::lround(vel01 * 127.0f * get(kVelocity) / 100.0f);
        v = v < 1 ? 1 : (v > 127 ? 127 : v);
        ring_.push((uint8_t)(0x90 | c), (uint8_t)n12, (uint8_t)v, outTime());
        Chan& ch = chans_[c];
        ch.on = true; ch.note = n12; ch.ref = (float)n12; ch.started = ++clock_;
        return c;
    }

    void stopNote(int c)
    {
        if (c < 0 || c > 15 || !chans_[c].on) return;
        ring_.push((uint8_t)(0x80 | c), (uint8_t)chans_[c].note, 0, outTime());
        chans_[c].on = false;
        chans_[c].released = ++clock_;
    }

    // the delivery time of a message made now: the steady time of the current sample
    int64_t outTime() const { return sclock_.timeOf(curSample_); }   // review SS-16: MIDI Delay removed (the MIDI thread sends at once)

    // engine output -> MIDI; returns true if something was queued
    int ccChannel() const { return std::max(0, std::min(15, getInt(kFirstCh) - 1)); }
    void sendCC(int cc, int v) { ring_.push((uint8_t)(0xB0 | ccChannel()), (uint8_t)cc, (uint8_t)v, outTime()); }
    // direct-params: a parameter change to paramBridge (through the MIDI thread)
    void sendParam(const Target& tg, int val)
    {
        const int tr = keys_.trackOf(tg.track);   // review PB-15: the key's track today (0 = gone: nothing sent)
        if (!tg.on() || tr < 1) return;
        val = std::max(0, std::min(kValMax, val));
        prRing_.push(tr, tg.inst, tg.id, val);
        sendPending_ = true;
#ifdef SCALASEQ_TEST
        testParams_.push_back({tr, tg.inst, tg.id, val, curSample_});
#endif
    }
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
        assignStatus();   // review SS-1: the row targets go to the worker with the names (was a lock on the audio thread)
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
            const Target& t = rowTarget(q, j);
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
    void mxSetCfg(int row, const mmx::RowCfg& c) { ed().mx.c[row] = c; modelDirty_ = true; }
    bool mxTargetOn(int row) { return slotTarget(ed(), row).on(); }
    bool mxTarget(int row, std::string& l1, std::string& l2)   // formatValue's thread
    {
        std::lock_guard<std::mutex> l(asMutex_);
        const Target t = mxMirror_[std::max(0, std::min(mmx::kRows - 1, row))];
        if (!t.on()) return false;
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
    static const char* mxSrcName(int v)
    {
        static const char* n[kMxSources] = {"None", "Lane 1", "Lane 2", "Lane 3", "Lane 4", "Lock 1", "Lock 2", "Lock 3", "Lock 4",
                                            "Lock 5", "Lock 6", "Lock 7", "Lock 8", "PARAM", "P MAX"};
        return n[std::max(0, std::min(kMxSources - 1, v))];
    }
    // the SOURCE tree (user 2026-12-17): None | Lanes (Lane 1-4) | Locks (Lock 1-8) | Ops (PARAM, P MAX)
    int mxSrcItems(int group, MxPkItem* it, int)
    {
        int n = 0;
        if (group == 0) { it[n++] = {0, 0, "None"}; it[n++] = {-1, 1, "Lanes"}; it[n++] = {-1, 2, "Locks"}; it[n++] = {-1, 3, "Ops"}; return n; }
        const int lo = group == 1 ? kSrcLane1 : (group == 2 ? kSrcLock1 : kSrcParam), hi = group == 1 ? kSrcLock1 - 1 : (group == 2 ? kSrcParam - 1 : kSrcPmax);
        for (int v = lo; v <= hi; ++v) it[n++] = {v, 0, mxSrcName(v)};
        return n;
    }
    static int mxSrcGroupOf(int v) { return v <= 0 ? 0 : (v < kSrcLock1 ? 1 : (v < kSrcParam ? 2 : 3)); }
    static const char* mxSrcGroupTitle(int g) { static const char* t[4] = {"", "LANES", "LOCKS", "OPS"}; return t[g & 3]; }
    void mxOpenPanel(int row)
    {
        echo(kAsSlot, (float)row);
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
        if (!slotTarget(ed(), row).on()) return;
        if (choiceAt(kAsSlot) != row) { echo(kAsSlot, (float)row); echoAssign(); }
        mxStepDir_ = (mxStepTries_ > 0 && mxStepRow_ == row ? mxStepDir_ : 0) + dir;   // clicks while the list is on its way add up
        mxStepRow_ = row; mxStepTries_ = 400;
        mxStepPending();
    }
    void mxStepPending()
    {
        --mxStepTries_;
        Target& t = slotTarget(ed(), mxStepRow_);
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
        modelDirty_ = true;
        echoAssign();
    }

    // ---- MATRIX (user 2026-12-17): a lane step, a lock or an op is a source value; every row that uses it sends the
    // sum of its target's rows (from 0: the values stay absolute; a row at its defaults sends the value itself, as the
    // slots did). Audio thread, at the event: no allocation, no lock; 32 rows.
    float mxSv_[kMxSources] = {};     // the sources' last values 0..1 (since the start)
    bool mxSh_[kMxSources] = {};      // the source has a value since the start
    uint32_t mxUsed_ = 0;             // bit s: a row with a target uses source s (SOURCE or VIA); per block
    static bool sameTarget(const Target& a, const Target& b) { return a.mode == b.mode && a.track == b.track && a.inst == b.inst && a.id == b.id; }
    void mxUsedOf(const Sequence& q)
    {
        uint32_t m = 0;
        for (int j = 0; j < mmx::kRows; ++j)
            if (rowTarget(q, j).on()) m |= (1u << q.mx.c[j].src) | (1u << q.mx.c[j].via);
        mxUsed_ = m & ~1u;
    }
    bool mxUses(int src) const { return (mxUsed_ >> src) & 1u; }
    void emitSrc(const Sequence& q, int src, int val)
    {
        mxSv_[src] = (float)val / (float)kValMax; mxSh_[src] = true;
        uint32_t done = 0;
        for (int j = 0; j < mmx::kRows; ++j)
        {
            const mmx::RowCfg& c = q.mx.c[j];
            if ((c.src != src && c.via != src) || (done >> j & 1u)) continue;
            const Target& t = rowTarget(q, j);
            if (!t.on()) continue;
            float sum = 0.0f;
            bool any = false;
            for (int k = 0; k < mmx::kRows; ++k)
            {
                if (!sameTarget(rowTarget(q, k), t)) continue;
                done |= 1u << k;
                const mmx::RowCfg& ck = q.mx.c[k];
                if (!ck.src || !mxSh_[ck.src]) continue;
                any = true;
                sum += mmx::rowOut(ck, mxSv_[ck.src], mxSv_[ck.via]);
            }
            if (any) sendParam(t, (int)std::lround((sum < 0.0f ? 0.0f : (sum > 1.0f ? 1.0f : sum)) * kValMax));
        }
    }
    // the note's locks (always sent, so they win over a lane)
    void sendLocks(int ni)
    {
        const Sequence& q = model_->seqs[engSeq_];
        if (ni < 0 || ni >= q.count) return;
        for (int k = 0; k < kLocks; ++k)
            if (q.notes[ni].lock[k] >= 0 && mxUses(kSrcLock1 + k)) emitSrc(q, kSrcLock1 + k, q.notes[ni].lock[k]);
    }
    // 2026-11-28 (user): PARAM sets its target to Amount (Rest after a note without it); P MAX sets its target to
    // 1000 (0 after a note without it); as percSeq CC / SMP REV. Sent only when the value changes.
    int parState_ = -1, maxState_ = 0;
    void sendOps(const EngineOut& o)
    {
        const Sequence& q = model_->seqs[engSeq_];
        if (o.pmax && maxState_ != 1) { if (mxUses(kSrcPmax)) emitSrc(q, kSrcPmax, kValMax); maxState_ = 1; }
        else if (!o.pmax && maxState_ == 1) { if (mxUses(kSrcPmax)) emitSrc(q, kSrcPmax, 0); maxState_ = 0; }
        if (o.param >= 0) { if (parState_ != o.param) { if (mxUses(kSrcParam)) emitSrc(q, kSrcParam, valOf127(o.param)); parState_ = o.param; } }
        else if (parState_ >= 0) { if (mxUses(kSrcParam)) emitSrc(q, kSrcParam, valOf127(q.parRest)); parState_ = -1; }
    }
    // the lanes at song position p: a new step sets its value when it differs from the last one set
    bool tickLanes(double p)
    {
        const Sequence& q = model_->seqs[engSeq_];
        bool sent = false;
        for (int l = 0; l < kParamLanes; ++l)
        {
            const ParamLane& L = q.lane[l];
            if (!mxUses(kSrcLane1 + l)) { lnIdx_[l] = -1; continue; }   // MATRIX: no row uses this lane
            // review SS-7: the step length again only when Rate / Mode / Ratio / Fine change, and no division inside the
            // range where the step number cannot change (narrower than the step by a margin far above the rounding
            // error: near a boundary the floor below still decides, as before)
            const int key = L.rate | L.mode << 8 | L.ratio << 16 | (uint8_t)L.fine << 24;
            if (key != lnRateKey_[l])
            {
                lnRateKey_[l] = key;
                lnSq_[l] = (double)kRateQ[std::max(0, std::min(kNumMusRates - 1, (int)L.rate))] / (L.mode == 1 ? ratioOf(L.ratio, L.fine) : 1.0);
                lnHi_[l] = -1e300;   // the range below is for the old length
            }
            const double sq = lnSq_[l];
            if (lnN_[l] != kNoStep && p >= lnLo_[l] && p < lnHi_[l]) continue;
            const long nn = (long)std::floor((p - lnAnchor_) / sq + 1e-9);
            lnLo_[l] = lnAnchor_ + ((double)nn - 1e-9 + 1e-6) * sq;
            lnHi_[l] = lnAnchor_ + ((double)nn + 1.0 - 1e-9 - 1e-6) * sq;
            if (nn == lnN_[l]) continue;
            lnN_[l] = nn;
            const int steps = std::max(1, (int)L.steps);
            const int mm = (int)(((nn % steps) + steps) % steps);
            int idx = mm;
            if (L.dir == 1) idx = steps - 1 - mm;
            else if (L.dir == 2) { rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5; idx = (int)(rng_ % (uint32_t)steps); }
            lnIdx_[l] = idx;
            if (laneSent_[l] != L.val[idx]) { emitSrc(q, kSrcLane1 + l, L.val[idx]); laneSent_[l] = L.val[idx]; sent = true; }
        }
        return sent;
    }
    // at stop: the lanes set their Rest value; the first lane step after a start always sets
    void restLanes()
    {
        const Sequence& q = model_->seqs[engSeq_];
        for (int l = 0; l < kParamLanes; ++l)
        {
            if (mxUses(kSrcLane1 + l) && laneSent_[l] >= 0) emitSrc(q, kSrcLane1 + l, q.lane[l].rest);
            laneSent_[l] = -1;
        }
        for (int& x : lnIdx_) x = -1;
        if (maxState_ == 1 && mxUses(kSrcPmax)) emitSrc(q, kSrcPmax, 0);   // 2026-11-28: the ops' targets rest at stop
        if (parState_ >= 0 && mxUses(kSrcParam)) emitSrc(q, kSrcParam, valOf127(q.parRest));
        maxState_ = 0; parState_ = -1;
    }

    // review PAR-5: a note start's locks and PARAM / P MAX values, at engine time (kLeadMs before the note)
    bool sendEarly(const EngineOut& o)
    {
        const bool high = o.gate > 0, starts = high && !engHigh_;
        engHigh_ = high;
        if (!starts) return false;
        sendLocks(o.note);   // 2.8
        sendOps(o);          // 2026-11-28: PARAM, P MAX
        return true;
    }
    // an engine output at its own sample (from the delay line): the MIDI, the shown step
    bool applyOut(const EngineOut& o)
    {
#ifdef SCALASEQ_TEST
        if (o.step != playStep_) testSteps_.push_back({(int64_t)curSample_, o.step, engSeq_});
#endif
        playStep_ = o.step;
        return toMidi(o);
    }
    bool toMidi(const EngineOut& o)
    {
        bool sent = false;
        const bool high = o.gate > 0;
        if (high && !outHigh_)
        {
#ifdef SCALASEQ_TEST
            testNoteOns_.push_back(curSample_);   // review PAR-5
#endif
            outCh_ = startNote(o.pitch, o.vel);
            lastPitch_ = o.pitch; lastBendAt_ = curSample_;   // review SS-4: the per-sample counter
            sent = true;
        }
        else if (!high && outHigh_)
        {
            stopNote(outCh_);
            outCh_ = -1;
            sent = true;
        }
        else if (high && outCh_ >= 0 && std::fabs(o.pitch - lastPitch_) > 0.0005f && curSample_ - lastBendAt_ >= 64)
        {
            const float semis = o.pitch - chans_[outCh_].ref;
            if (inBendRange(semis)) sendBend(outCh_, bendFor(semis * 100.0f));
            else { stopNote(outCh_); outCh_ = startNote(o.pitch, o.vel); }
            lastPitch_ = o.pitch; lastBendAt_ = curSample_;
            sent = true;
        }
        outHigh_ = high;
        return sent;
    }

    void noteOffActive()
    {
        if (outCh_ >= 0) stopNote(outCh_);
        outCh_ = -1;
        outHigh_ = false;
    }

    void allNotesOff()
    {
        for (int c = 0; c < 16; ++c) stopNote(c);
        for (int& k : keyCh_) k = -1;
        outCh_ = -1;
        outHigh_ = false;
    }

    // ===== display geometry ========================================================================
    // rowY_[r] = bottom of visible row r as a fraction of the roll height (0 = bottom); rowY_[16] = 1.
    double centsOf(int idx) const { return tuning_.periodOf(idx) * tuning_.period() + tuning_.cents(tuning_.degreeOf(idx)); }
    void computeRows()
    {
        const int low = kCenter + viewLow_;
        const double c0 = centsOf(low), span = std::max(1e-6, centsOf(low + kRows) - c0);
        for (int r = 0; r <= kRows; ++r) rowY_[r] = (float)((centsOf(low + r) - c0) / span);
    }
    int rowAtY(float y) const
    {
        for (int r = 0; r < kRows; ++r) if (y < rowY_[r + 1]) return r;
        return kRows - 1;
    }
    // The MPC keeps an XYPad picture inside its pad: value v puts the picture's centre at
    // size / 2 + v * (pad - size). padPos turns a wanted centre (pixels from the pad's left or
    // bottom edge) into that value.
    static float padPos(float centre, float size, float pad)
    {
        return std::max(0.0f, std::min(1.0f, (centre - size * 0.5f) / (pad - size)));
    }
    // x-parked markers: the pad starts kOFF px left of the roll and is kOFF + kGW + w wide, so the
    // picture's left edge is roll left + v * (kOFF + kGW) - kOFF. v = 0 puts it off the screen.
    static float xPark(float left, float, bool show)
    {
        return show ? std::max(0.0f, std::min(1.0f, (left + kOFF) / (kOFF + kGW))) : 0.0f;
    }
    // 2026-11-25: the same for a marker on the LANE page lane (left in lane px, 0 .. kLW)
    static float xParkLane(float left, bool show)
    {
        return show ? std::max(0.0f, std::min(1.0f, (left + kOFF) / (kOFF + kLW))) : 0.0f;
    }

    // marks of note n drawn from a to b (px): ratchet gaps, glide ramp, chance ring (x-park values).
    // The ring shows for any chance operation that is set (also at 0 %).
    void noteMarks(const Note& n, float a, float b, bool startShown, float* out) const
    {
        for (int k = 0; k < kGaps; ++k)
        {
            const bool show = k < n.r - 1;
            const float gx = pxOfPos(n.st + n.len * (k + 1) / std::max(1, (int)n.r)) - kGapW * 0.5f;
            out[k] = xPark(gx, kGapW, show && gx > a && gx < b - kGapW);
        }
        bool chance = false;
        for (int l = 0; l < kLanes; ++l) chance = chance || n.ch[l].op != 0;
        const bool glide = n.gl > 0;
        out[kGaps] = xPark(a + 6, kBadgeW, glide && startShown && b - a >= 6 + kBadgeW);
        const float cx = a + (glide ? 6 + kBadgeW + 2 : 6);
        out[kGaps + 1] = xPark(cx, kBadgeW, chance && startShown && b - cx >= kBadgeW);
    }

    // ===== audio thread -> worker: the piano roll ==================================================
    void refreshView()
    {
        Sequence& s = ed();
        computeRows();
        const float q = snapQ(), z = zoom(), v0 = (float)viewStart_, stepPx = kGW / z;
        const float rowPad = kGH + kPARKT;   // row lines / labels: parked at the top (under the ruler)
        auto rowCentre = [&](int r) { return (rowY_[r] + rowY_[r + 1]) * 0.5f * kGH; };   // from the bottom
        // rows: lines, period lines, degree labels
        int copies[31] = {0};
        float labY[31][3];
        for (auto& a : labY) for (float& x : a) x = 1.0f;
        int periods = 0;
        float perY[3] = {1, 1, 1};
        for (int r = 0; r < kRows; ++r)
        {
            const int idx = std::max(0, std::min(kPitchN - 1, kCenter + viewLow_ + r));
            const int d = tuning_.degreeOf(idx);
            if (d < 31 && copies[d] < 3) labY[d][copies[d]++] = padPos(rowCentre(r), 17, rowPad);
            if (d == 0 && periods < 3) perY[periods++] = padPos(rowY_[r] * kGH, 2, rowPad);
        }
        for (int i = 0; i <= kRows; ++i) setDisp(kRowLine0 + i, padPos(rowY_[i] * kGH, 1, rowPad));
        for (int i = 0; i < 3; ++i) setDisp(kPerLine0 + i, perY[i]);
        for (int d = 0; d < 31; ++d)
            for (int k = 0; k < 3; ++k) setDisp(kLab0 + d * 3 + k, labY[d][k]);

        // vertical lines (pad = roll + the parking strip at the right)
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
            // ruler numbers: every step if there is room, else at Group lines, else every 2nd, 4th ...
            int every = 1;
            if (stepPx < kNumMinPx)
            {
                if (g > 0 && g * stepPx >= kNumMinPx) every = g;
                else { every = 2; while (every * stepPx < kNumMinPx && every < 64) every *= 2; }
            }
            for (int m = 0; m < kNums; ++m)
            {
                const bool show = m >= viewStart_ && m < v0 + z - kEps && m < s.steps && m % every == 0;
                setDisp(kNumX0 + m, xPark(pxOfPos((float)m) + 3, kNumW, show));
            }
        }
        setDisp(kEndX, s.steps < v0 + z - kEps ? lineX((float)s.steps, 3) : 1.0f);
        setDisp(kCursorX, getBool(kStepEntry) && cursor_ >= v0 - kEps && cursor_ < v0 + z - kEps
                              ? padPos(pxOfPos(cursor_) + 6.5f, 13, wide) : 1.0f);

        // notes: exact bodies from binary pieces, notch, ratchet gaps, glide and chance badges,
        // velocity bars. The later note is drawn on top.
        // whole pixels: the MPC places each piece on a whole pixel, and the pictures are 1 px wider
        // than their step (each piece overlaps the next), so no gap opens between pieces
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
        // 2026-11-25 (as percSeq): each shown note keeps its drawing slot from the last refresh (same pitch
        // and start), so that an edit changes the parameters of one slot only. Before, slots went in note
        // order and one new note moved every later note to the next slot.
        int nShow = 0, selJ = -1;
        bool more = false;   // review PAR-6 (user 2026-12-19, as percSeq): notes in view that cannot be drawn: "more"
        int showIdx[kShown], slotOf[kShown];
        for (int i = 0; i < s.count; ++i)
        {
            const Note& n = s.notes[i];
            const int r = n.pitch - (kCenter + viewLow_);
            if (r < 0 || r >= kRows || std::min(kGW, pxOfPos(n.st + n.len)) <= 0 || std::max(0.0f, pxOfPos(n.st)) >= kGW) continue;
            if (nShow >= kShown) { more = true; break; }
            showIdx[nShow] = i; slotOf[nShow] = -1; ++nShow;
        }
        if (tMore_.exchange(more) != more) textNotify(kKeptText);
        {
            bool taken[kShown] = {};
            // 1. the same pitch and start as before
            for (int k = 0; k < nShow; ++k)
            {
                const Note& n = s.notes[showIdx[k]];
                for (int j = 0; j < kShown; ++j)
                    if (!taken[j] && slotUsed_[j] && slotPitch_[j] == n.pitch && std::fabs(slotSt_[j] - n.st) < kEps)
                    { slotOf[k] = j; taken[j] = true; break; }
            }
            // 2. a moved note: a freed slot (nearest start), else an empty slot
            for (int k = 0; k < nShow; ++k)
            {
                if (slotOf[k] >= 0) continue;
                const float st = s.notes[showIdx[k]].st;
                int best = -1, bestKind = 9;
                float bestD = 0;
                for (int j = 0; j < kShown; ++j)
                {
                    if (taken[j]) continue;
                    const int kind = slotUsed_[j] ? 0 : 1;
                    const float d = std::fabs(slotSt_[j] - st);
                    if (kind < bestKind || (kind == bestKind && kind == 0 && d < bestD)) { best = j; bestKind = kind; bestD = d; }
                }
                slotOf[k] = best;   // always found: nShow <= kShown
                taken[best] = true;
            }
            for (int j = 0; j < kShown; ++j) slotUsed_[j] = false;
            for (int k = 0; k < nShow; ++k)
            {
                const int j = slotOf[k];
                slotUsed_[j] = true; slotPitch_[j] = s.notes[showIdx[k]].pitch; slotSt_[j] = s.notes[showIdx[k]].st;
            }
        }
        for (int k = 0; k < nShow; ++k)
        {
            const int i = showIdx[k], j = slotOf[k];
            const Note& n = s.notes[i];
            const int r = n.pitch - (kCenter + viewLow_);
            const float a = std::max(0.0f, pxOfPos(n.st)), b = std::min(kGW, pxOfPos(n.st + n.len));
            const bool startShown = n.st >= v0 - kEps;
            setDisp(kNoteY0 + j, padPos(rowCentre(r), kNoteH, kGH));
            bodyPieces(kPieceX0 + j * kPieces, a, b, true);
            setDisp(kNotchX0 + j, xPark(a, kNotchW, startShown));
            float marks[kGaps + 2];
            noteMarks(n, a, b, startShown, marks);
            for (int k = 0; k < kGaps; ++k) setDisp(kGapX0 + j * kGaps + k, marks[k]);
            setDisp(kGlideX0 + j, marks[kGaps]);
            setDisp(kChanceX0 + j, marks[kGaps + 1]);
            setDisp(kVelX0 + j, xParkLane(a * kLK, startShown));
            setDisp(kVelY0 + j, n.v);
            setDisp(kMarkX0 + j, xPark(a - 4, kMarkW, isSel(n) && startShown));   // selection phase: the bracket
            if (i == sel_) selJ = j;
        }
        for (int j = 0; j < kShown; ++j)
        {
            if (slotUsed_[j]) continue;
            bodyPieces(kPieceX0 + j * kPieces, 0, 0, false);
            setDisp(kNotchX0 + j, 0.0f);
            for (int k = 0; k < kGaps; ++k) setDisp(kGapX0 + j * kGaps + k, 0.0f);
            setDisp(kGlideX0 + j, 0.0f); setDisp(kChanceX0 + j, 0.0f); setDisp(kVelX0 + j, 0.0f);
            setDisp(kMarkX0 + j, 0.0f);
        }
        // selection phase: the box corners (user: the press corner and the finger corner, arms pointing at each other)
        // while a box is drawn, ALL lit while every note is selected, "SEL n" and the box behind it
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
            const int nSel = selCount();
            setDisp(kSelAll, nSel > 0 && nSel == s.count ? 1.0f : 0.0f);
            if (tSelN_.exchange(nSel) != nSel) textNotify(kSelText);
            setDisp(kSelText, nSel > 0 ? 1.0f : 0.0f);   // its value: the x of the ruler-coloured box behind the text (0 = parked)
        }
        // the selected note again, in its own colour, on top
        if (selJ >= 0)
        {
            const Note& n = s.notes[sel_];
            const float a = std::max(0.0f, pxOfPos(n.st)), b = std::min(kGW, pxOfPos(n.st + n.len));
            setDisp(kSelY, computed_[kNoteY0 + selJ]);
            bodyPieces(kSelPieceX0, a, b, true);
            setDisp(kSelNotchX, xPark(a, kNotchW, n.st >= v0 - kEps));
            setDisp(kSelVelX, computed_[kVelX0 + selJ]);
            setDisp(kSelVelY, n.v);
            float marks[kGaps + 2];
            noteMarks(n, a, b, n.st >= v0 - kEps, marks);
            for (int k = 0; k < kGaps; ++k) setDisp(kSelGapX0 + k, 0.0f);   // 2026-11-25: the hits show the ratchets
            setDisp(kSelGlideX, marks[kGaps]);
            setDisp(kSelChanceX, marks[kGaps + 1]);
            // 2026-11-25 (user): the ratchet hits, as in the Max roll: hit k starts at k / RATCH of the note and is
            // DUTY of a hit long (the whole note with RATCH 1); its brightness step follows its velocity
            // (VEL x FADE, as the engine), opacity 0.15 + 0.85 x velocity, the nearest of kHitOpacity
            const float A = pxOfPos(n.st), B = pxOfPos(n.st + n.len);
            const int hits = std::max(1, std::min(8, (int)n.r));
            const float hw = (B - A) / hits, duty = hits > 1 ? n.d : 1.0f;
            for (int k = 0; k < 8; ++k)
            {
                float x0 = A + k * hw, x1 = x0 + std::max(1.0f, hw * duty);
                x0 = std::max(x0, a); x1 = std::min(x1, b);
                const bool show = k < hits && x1 > x0;
                float hv = n.v;
                if (hits > 1 && n.fd != 0)
                {
                    const float hn = (float)k / (hits - 1);
                    const float fm = std::pow(0.01f, std::abs((float)n.fd) / 50.0f);
                    hv = n.v * (n.fd < 0 ? std::pow(fm, 1 - hn) : std::pow(fm, hn));
                }
                const float o = 0.15f + 0.85f * hv;
                int lv = 0;
                for (int l = 1; l < kHitLevels; ++l)
                    if (std::fabs(kHitOpacity[l] - o) < std::fabs(kHitOpacity[lv] - o)) lv = l;
                for (int l = 0; l < kHitLevels; ++l)
                    bodyPieces(kHitX0 + l * kHitSet + hitOffset(k), x0, x1, show && l == lv, hitPieces(k));
            }
        }
        else
        {
            bodyPieces(kSelPieceX0, 0, 0, false);
            setDisp(kSelNotchX, 0.0f);
            setDisp(kSelVelX, 0.0f);
            for (int k = 0; k < kGaps; ++k) setDisp(kSelGapX0 + k, 0.0f);
            setDisp(kSelGlideX, 0.0f);
            setDisp(kSelChanceX, 0.0f);
            for (int l = 0; l < kHitLevels; ++l)
                for (int k = 0; k < 8; ++k) bodyPieces(kHitX0 + l * kHitSet + hitOffset(k), 0, 0, false, hitPieces(k));
        }
        // 2.8: LANE: a thin bar at each step of the view of the shown CC lane (height = value)
        {
            const int ls = choiceAt(kLaneSel);
            const ParamLane* L = ls > 0 ? &ed().lane[ls - 1] : nullptr;
            for (int j = 0; j < kMaxSteps; ++j)
            {
                const int step = viewStart_ + j;
                const bool show = L && step < L->steps && step < viewStart_ + zoom() - kEps;
                setDisp(kLnBarX0 + j, xParkLane(pxOfPos((float)step) * kLK, show));
                setDisp(kLnBarY0 + j, show ? L->val[step] / (float)kValMax : 0.0f);
            }
            // 2026-11-24: the cursor of the CC lane, 13 px wide, centred on the bar of its step
            const int cs = L ? lnCur_[ls - 1] : -1;
            const bool cshow = L && cs >= viewStart_ && cs < viewStart_ + zoom() - kEps && cs < L->steps;
            setDisp(kLnCurX, xParkLane(pxOfPos((float)cs) * kLK + kVelW * 0.5f - 6.5f, cshow));
        }
        setDisp(kLineY, 0.5f);
        updateTexts();
    }

    // ===== worker thread ==========================================================================
    void loadScale(int idx, const std::string* embeddedText)
    {
        std::string text, name;
        if (embeddedText) { text = *embeddedText; name = embedName_; }
        else if (idx > 0 && idx < (int)scales_.size() && mpc::readTextFile(scales_[(size_t)idx].path, text)) name = scales_[(size_t)idx].name;
        else { text = kBuiltin12; name = scales::builtin12Name(); }   // entry 0 (also a file that cannot be read)
        const int pub = scalePub_.load(), use = scaleInUse_.load(std::memory_order_acquire);
        int slot = 0;
        while (slot == pub || slot == use) ++slot;
        if (!scala::parseScl(text, scaleSlots_[slot])) { scala::parseScl(kBuiltin12, scaleSlots_[slot]); text = kBuiltin12; name = "12-EDO"; }
        {
            std::lock_guard<std::mutex> l(scaleMutex_);
            scaleName_ = name; scaleText_ = text;
            // 3.2.0: the lit row: the entry in use (a project's scale: its name in the list, or none)
            scLit_ = embeddedText ? scales::find(scales_, name) : (name == scales::builtin12Name() && idx != 0 ? -1 : idx);
        }
        scalePub_.store(slot);
        textNotify(kScale); textNotify(kScName);
        scShow_ = scDirty_ = true;
    }

    // 3.2.0: the SCALE knob is the list entry 1-64; past the last entry it goes back to the last one. A tap on a
    // row picks that entry (the knob moves; the audio thread then closes the panel as for any pick). Worker thread.
    void setScaleKnob(int step)
    {
        setNormalised(kScale, param(kScale).toNormalised((float)step));   // the audio thread sees the change (pick closes the panel)
        textNotify(kScale);
    }
    void scaleListPass()
    {
        if (scTouch_.exchange(false))
        {
            bool scrolled = false;
            int pick;
            {
                std::lock_guard<std::mutex> l(scListMutex_);
                pick = scL_.touch(getNormalised(kScTX), getNormalised(kScTY), &scrolled);
            }
            if (scrolled) scDirty_ = true;
            if (pick >= 0)
            {
                { std::lock_guard<std::mutex> l(scaleMutex_); appliedScale_ = -2; }   // a pick always loads the file
                setScaleKnob(pick + 1);
            }
        }
        if (!scDirty_) return;
        scDirty_ = false;
        int lit;
        { std::lock_guard<std::mutex> l(scaleMutex_); lit = scLit_; }
        int sc;
        {
            std::lock_guard<std::mutex> l(scListMutex_);
            if (scShow_ && lit >= 0) scL_.show(lit);
            scShow_ = false;
            scL_.clampScroll();
            sc = scL_.scroll;
        }
        if (sc != scShown_) { scShown_ = sc; for (int r = 0; r < kScRows; ++r) textNotify(kScRow0 + r); }
        scScrollA_.store(sc, std::memory_order_relaxed);   // the audio thread writes the lights and the bar (scaleMarks)
        scLitA_.store(lit, std::memory_order_relaxed);
    }

    // MIDI thread: only sends the queued messages to ALSA. Real-time priority (if the system
    // allows it), woken by the audio thread, so notes are not delayed by display work.
    void midiLoop()
    {
#if defined(__linux__)
        sched_param sp{};
        sp.sched_priority = 40;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);   // ignored if not permitted
#endif
        alsa_.open(clientName_, "MIDI Out");
        // 2.1.1: scheduled output (alsa_.startQueue) is off: measured on the MPC One G2 it was worse
        // (20.9 ms spread, and a pitch bend could arrive after its note-on). Direct output, as 2.0.
        while (!quit_.load())
        {
            wakeMidi_.waitMs(50);
            uint8_t m[3];
            int64_t t;
            int n = 0;
            while (ring_.pop(m, t))
            {
                deliver(m, 0);
                ++n;
            }
            if (n) alsa_.flush();
            int pt, pi, pid, pv;
            while (prRing_.pop(pt, pi, pid, pv)) pbSend(pt, pi, pid, pv);   // direct-params
        }
        uint8_t m[3];
        int64_t t;
        while (ring_.pop(m, t)) deliver(m, 0);
        for (int c = 0; c < 16; ++c) { const uint8_t off[3] = {(uint8_t)(0xB0 | c), 123, 0}; deliver(off, 0); }
        alsa_.flush();
        alsa_.close();
    }

    // Display thread: loads scales and tells the host which values changed, every kDisplayMs at
    // most. 2.4.1: 50 ms (was 16 ms). Measured on the MPC One G2: while the roll is dragged, the MPC's
    // screen thread used 30-56 % of a core and its audio thread twice its normal load, and the
    // audio crackled. Fewer updates mean fewer redraws.
    static constexpr int kDisplayMs = 50;
    // Measured on the MPC One G2 (gestureSeq, 2026-12-06): each reported change costs the MPC's real-time audio
    // thread about 70 us, so a burst of reports in one pass nearly empties its audio buffer (clicks). The reports
    // trickle out instead: every kNotifyMs at most kMaxNotify (about 600 per second), round robin.
    static constexpr int kNotifyMs = 10, kMaxNotify = 6;
    int notifyCursor_ = 0;
    int notifyPass()
    {
        int sent = 0, i = notifyCursor_ % kNumAll;
        for (int k = 0; k < kNumAll && sent < kMaxNotify; ++k, i = (i + 1) % kNumAll)
            if (notify_[i].load(std::memory_order_relaxed) && notify_[i].exchange(false, std::memory_order_acquire))   /* review DM-14 / PS-8 / GS-8: read first, write only a set flag */ { notifyHostParameterChanged(i); ++sent; }
        notifyCursor_ = i;
        return sent;
    }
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
            scaleListPass();
            if (embedPending_.exchange(false))
            {
                std::string t;
                { std::lock_guard<std::mutex> l(scaleMutex_); t = embedText_; }
                loadScale(-1, &t);
                int lit;
                { std::lock_guard<std::mutex> l(scaleMutex_); lit = scLit_; }
                const int sv = scRestoreScroll_.exchange(-1);
                if (sv >= 0)   // 3.2.0: the SCALE list scrolls as saved
                {
                    std::lock_guard<std::mutex> l(scListMutex_);
                    scL_.scroll = sv;
                    scL_.clampScroll();
                    scShow_ = false;
                }
                if (lit >= 0 && getInt(kScale) != lit + 1)   // the knob follows a project's scale (3.2.0)
                {
                    { std::lock_guard<std::mutex> l(scaleMutex_); appliedScale_ = lit; }
                    setScaleKnob(lit + 1);
                }
            }
            if (scaleDirty_.exchange(false))
            {
                const int si = scales::entryOfStep(getInt(kScale), (int)scales_.size());
                if (getInt(kScale) != si + 1) setScaleKnob(si + 1);   // past the last entry: back to the last one
                bool skip;
                { std::lock_guard<std::mutex> l(scaleMutex_); skip = (si == appliedScale_); appliedScale_ = -1; }
                if (!skip) loadScale(si, nullptr);
            }
            scaleListPass();
#ifdef SCALASEQ_TEST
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
                    if (!(isFx && in < 0) && !(in == 256 && std::strcmp(pn, "scalaSeq") == 0))   // our own knobs echo: not a move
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


    // relNs: how long after now the message is due (<= 0: at once)
    void deliver(const uint8_t* m, int64_t relNs)
    {
        alsa_.sendIn(m, relNs);
#ifdef SCALASEQ_TEST
        std::lock_guard<std::mutex> l(testMutex_);
        testLog_.push_back({m[0], m[1], m[2]});
        testRel_.push_back(relNs);
#endif
    }

    // ----- state ----------------------------------------------------------------------------------
    std::unique_ptr<Model> model_, saved_, staging_;
    std::unique_ptr<Tables[]> tables_;
    std::atomic<int> stState_{0};   // review SS-12: staging_ 0 idle, 1 being written (UI), 2 ready, 3 swapped in (audio)
    std::mutex savedMutex_;
    bool savedDirty_ = false, savedAll_ = true, modelDirty_ = false, viewDirty_ = true;

    std::vector<scales::Entry> scales_;   // 3.2.0: the built-in 12-EDO, then /storage/Scales (constant after construction)
    std::mutex scListMutex_;               // scL_ (worker writes, the host reads the row texts)
    flist::List scL_;
    int scLit_ = 0;                        // scaleMutex_: the entry in use, -1: a project's scale that is not in the list
    bool scDirty_ = true, scShow_ = true;  // worker only
    int scShown_ = -1;                     // worker only: the scroll the row texts were reported for
    std::atomic<bool> scTouch_{false};
    std::atomic<int> scRestoreScroll_{-1}; // a state load: the SCALE list's saved scroll (3.2.0 trailer)
    std::atomic<int> scScrollA_{0}, scLitA_{0};   // worker -> audio thread (scaleMarks)
    scala::Scale scaleSlots_[3];
    std::atomic<int> scalePub_{0};
    std::atomic<int> scaleInUse_{0};   // review SS-11: the worker reads it to pick a free slot (was a plain int)
    std::mutex scaleMutex_;
    std::string scaleName_, scaleText_, embedName_, embedText_;
    int appliedScale_ = -1;
    std::atomic<bool> scaleDirty_{false}, embedPending_{false};

    Tuning tuning_;
    Engine engine_;
    int tIdx_ = 0, edSeq_ = 0, engSeq_ = 0, sel_ = -1, viewStart_ = 0, viewLow_ = 0;
    int gIdx_ = -1;          // 12d: the note a roll gesture holds (the pressed or drawn note)
    int noteSelPrev_ = 0;    // 12d: the Note knob before a turn (nothing selected: up = first note, down = last)
#ifdef SCALASEQ_TRACE
    int testPhase_ = -1;
    long testTick_ = -1;
#endif
    bool pendSwap_ = false, wasPlaying_ = false;
    // 2.5: sequence notes of the current block (playing), the song position where the playing
    // sequence started (0 = the song grid), the accepted Pad 1 Note
    static constexpr int kMaxSeqEv = 16;
    struct SeqEv { int at = 0, seq = 0; };
    SeqEv seqEv_[kMaxSeqEv];
    int seqEvN_ = 0, padNote_ = 37;
    seqbus::Client seqBus_;   // seqSwitch
    double anchorQ_ = 0;
    // 2.8: CC lanes and locks
    static constexpr long kNoStep = -2147483647L;
    double lnAnchor_ = 0;
    long lnN_[kParamLanes];
    int lnRateKey_[kParamLanes] = {-1, -1, -1, -1}; double lnSq_[kParamLanes] = {}, lnLo_[kParamLanes] = {}, lnHi_[kParamLanes] = {};   // review SS-7
    int lnIdx_[kParamLanes];
    int laneSent_[kParamLanes];   // direct-params: last value each lane set (-1 = none since stop)
    uint32_t rng_ = 0x9e3779b9u;
    int gLnLast_ = -1;
    float cursor_ = 0;
    double expectPpq_ = 0, playPos_ = 0;
    int playStep_ = -1;

    float lastSeen_[kNumAll];
    float computed_[kNumAll];   // display parameters: the last value the plugin computed
    bool primeOnly_ = false;
    bool trustRestored_ = false;   // after a 2.x load: no repair of restored display values until the first edit
    int stagingView_[4] = {0, 0, 0, 0};
    // value texts (written by the audio thread, read by formatValue)
    std::atomic<int> tSel_{0}, tDeg_{0}, tView0_{0}, tZoom_{16};
    std::atomic<int> tKept_{0};   // 2026-11-22: kept notes of the edited sequence
    std::atomic<bool> tMore_{false};   // review PAR-6: notes in view beyond the drawn ones
    std::atomic<int> tLnMode_{0}, tLnStep_{1}, tLnVal_{0};   // 2026-11-24: LANE knob texts
    long long lnKey_ = -1;   // 2026-11-24: the last LANE knob state that was shown
    int lnCur_[kParamLanes] = {0, 0};   // 2026-11-24: the cursor step of each CC lane (not saved)
    std::atomic<int> tChOp_[kLanes] = {}, tChProb_[kLanes] = {}, tChAmt_[kLanes] = {};
    bool clearArmed_ = false;
    int pasteTo_ = -1;          // PASTE mode: the bit that waits for the copy (the clipboard was busy)
    uint32_t savedSeqs_ = 0;    // bits (other than the edited one) to copy for project saving
    double bitFlashMs_ = -1;   // when the paste / clear flash was set or first seen; -1 none
    bool sendPending_ = false;
    // review PAR-5: the run-ahead (as percSeq kLeadMs): lead in samples, the engine outputs waiting for their sample
    static constexpr double kLeadMs = 3.0;
    static constexpr int kDl = 1024;   // > 3 ms at 192 kHz (576)
    struct Delayed { uint64_t due = 0; EngineOut o; };
    Delayed dl_[kDl];
    int dlHead_ = 0, dlN_ = 0, leadN_ = 0;
    bool engHigh_ = false;   // the gate as the engine saw it (sendEarly), ahead of outHigh_
    double clearArmMs_ = 0;
    float rowY_[kRows + 1] = {};
    std::atomic<bool> notify_[kNumAll];
    // 2026-11-22: scratch lists for kept notes: Steps changes (audio thread), save and load (UI thread)
    Note keptScratch_[kMaxNotes], saveList_[kMaxNotes], loadList_[kMaxNotes];
    bool notifyPending_ = false;

    Chan chans_[16];
    uint32_t clock_ = 0;
    int keyCh_[128];
    int outCh_ = -1;
    bool outHigh_ = false;
    float lastPitch_ = 0;
    uint64_t sampleCount_ = 0, lastBendAt_ = 0;
    int previewCh_ = -1;
    double previewOffMs_ = 0;
    bool previewSent_ = false;

    // touch gestures: 0 roll, 1 ruler, 2 labels, 3 velocity lane, 4 FREE
    Touch touch_[5];
    int gMode_ = 0;           // roll: 0 none, 1 draw, 2 move, 3 length, 4 box, 5 erase
    float gAnchor_ = 0, gEntryLen_ = 1;
    Note gOrig_;
    // selection phase
    std::unique_ptr<UndoSnap[]> undo_;         // kUndo steps (a ring) + the open step at index kUndo
    std::unique_ptr<Note[]> gScratch_;         // kMaxNotes notes
    int undoTop_ = 0, undoN_ = 0, undoKnob_ = -1;
    bool undoOpen_ = false;
    bool gGroup_ = false, gWasSel_ = false;    // a drag of a selected note with others selected: the group moves
    int gErasePitch_ = 0;
    float gEraseX_ = 0;
    float gBox_[4] = {0, 0, 0, 0};             // box: press x, y and finger x, y (roll px, y from the bottom)
    double lastRollUpMs_ = -1e9;               // C9: the last release on the roll
    std::atomic<int> tSelN_{0};
    double copyLitMs_ = -1e9;   // 2026-11-26: COPY lit since
    int gView0_ = 0, gZoom0_ = 16, gAxis_ = 0, gLow0_ = 0, gVelNote_ = -1;

    std::atomic<int> dispSize_{12}, dispCount_{0};
    std::atomic<bool> dispMask_[kMaxMask];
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
            M& x = buf_[h & (kSize - 1)];
            x.t = (int16_t)t; x.i = (int16_t)i; x.id = (int16_t)id; x.v = (uint16_t)v;
            head_.store(h + 1, std::memory_order_release);
            return true;
        }
        bool pop(int& t, int& i, int& id, int& v)
        {
            const uint32_t tl = tail_.load(std::memory_order_relaxed);
            if (tl == head_.load(std::memory_order_acquire)) return false;
            const M& x = buf_[tl & (kSize - 1)];
            t = x.t; i = x.i; id = x.id; v = x.v;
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
    int lastDrumTgt_[32] = {};   // per slot: the last pad / Prog target before a plugin track was picked
    std::vector<std::vector<std::string>> plugNamesAll_;   // plugin parameter names per track (POPULATE)
    std::vector<std::vector<uint8_t>> plugAutoAll_;         // per track: 1 = automatable (POPULATE, API 4); empty = show all
    std::atomic<bool> populateReq_{false};
    std::string asStatus_;
    Target asStatusT_;   // under asMutex_: the target asStatus_ names (review SS-1: rebuilt when its name arrives)
    int asTargetKnob_ = 0, asTrackKnob_ = 1, asLayerKnob_ = 0, populatedTracks_ = 0;
    int asPickId_ = 0;            // the PARAM entry a touch picked (audio thread; applyAssign)
    std::string asSearch_;        // the search text (under asMutex_; reserved, no allocation on the audio thread)
    unsigned searchGen_ = 0;      // under asMutex_: counts search text changes
    skbd::Keyboard kbd_;          // the search keyboard (audio thread)
    std::atomic<int> trScroll_{0}, prScroll_{0};
    std::atomic<bool> asArmed_{false}, learnReady_{false};
    std::atomic<int> learnTrack_{0}, learnInst_{0}, learnId_{0};
    bool watching_ = false;
    const PbApi* pb_ = nullptr;      // paramBridge (NULL: not loaded)
    rt::SampleClock sclock_;
    uint64_t curSample_ = 0;
    rt::Wakeup wake_;
    alsa::Output alsa_;
    char clientName_[48] = {};
    islot::Slot slot_;   // review PS-14 / MPE-7: the instance number, given back after the destructor
    std::atomic<bool> quit_{false};
    std::thread worker_, midiThread_;
    rt::Wakeup wakeMidi_;

#ifdef SCALASEQ_TEST
public:
    struct TestParam { int track, inst, id, val; uint64_t at = 0; };   // at: the sample (review SS-7 test)
    void testSetPb(const PbApi* a) { pb_ = a; }   // direct-params: a fake paramBridge
    tkey::Table& testKeys() { return keys_; }      // review PB-15
    void testRetrack() { retrackCaches(); }
    void testPopulated(int n) { std::lock_guard<std::mutex> l(asMutex_); plugNamesAll_.assign(64, {}); plugAutoAll_.assign(64, {}); populatedTracks_ = n; }
    std::vector<std::string> testPlugNames(int t) { std::lock_guard<std::mutex> l(asMutex_); return t >= 1 && t <= (int)plugNamesAll_.size() ? plugNamesAll_[(size_t)t - 1] : std::vector<std::string>(); }
    std::string testTrackText(int t) { std::lock_guard<std::mutex> l(asMutex_); return trackText_[(size_t)t - 1]; }
    int testSlotTrack() { return slotTarget(ed(), choiceAt(kAsSlot)).track; }
    void testLearn(int t, int in, int id) { learnTrack_.store(t); learnInst_.store(in); learnId_.store(id); learnReady_.store(true, std::memory_order_release); }
    std::string testTargetName(const Target& t) { std::lock_guard<std::mutex> l(asMutex_); return targetName(t); }
    int testTrRows() { std::lock_guard<std::mutex> l(asMutex_); return populatedTracks_; }   // insert effects (2026-12-26)
    std::string testTrRow(int row) { std::lock_guard<std::mutex> l(asMutex_); return trackLabel(trackAtRow(row)); }
    void testPickParam(int k) { prScroll_.store(0); pickParam(k); }
    std::vector<std::string> testPrNames() { std::lock_guard<std::mutex> l(asMutex_); std::vector<std::string> v; for (auto& e : prList_) v.push_back(e.name); return v; }   // CV list (2026-12-28)
    std::string testPrLit() { const int h = prHi_.load(); if (h == 0) return "[none]"; std::lock_guard<std::mutex> l(asMutex_); return h > 0 && h <= (int)prList_.size() ? prList_[(size_t)h - 1].name : "-"; }
    void testPbSend(int t, int in, int id, int v) { pbSend(t, in, id, v); }   // 2026-11-29: All Layers
    std::vector<TestParam> testParams_;   // direct-params: parameter changes (resolved target, 0..1000)
    std::mutex testMutex_;
    std::vector<std::array<uint8_t, 3>> testLog_;
    std::vector<int64_t> testRel_;
    Model& testModel() { return *model_; }
    std::mutex& testSavedMutex() { return savedMutex_; }   // review PS-9 / SS-9
    void testSaveAll() { savedAll_ = true; }
    int testSel() const { return sel_; }
    std::atomic<bool> testHoldNotify{false};   // 2026-11-25: the worker sends no reports (the test counts them)
    int testTakePending() { int n = 0; for (int i = 0; i < kNumAll; ++i) n += notify_[i].exchange(false) ? 1 : 0; return n; }
    float testCursor() const { return cursor_; }
    int testViewLow() const { return viewLow_; }
    int testViewStart() const { return viewStart_; }
    int testChoice(int i) const { return choiceAt(i); }
    struct TestStep { int64_t sample; int step, seq; };
    std::vector<TestStep> testSteps_;   // 2.5: each step change while playing (audio thread, test build only)
    int testEdSeq() const { return edSeq_; }
    uint64_t testSampleNow() const { return sampleCount_; }   // review PAR-5
    std::vector<uint64_t> testNoteOns_;   // review PAR-5: note-on samples
    int testLeadN() const { return leadN_; }
    int testEngSeq() const { return engSeq_; }
#endif
};

#ifdef SCALASEQ_TRACE
SSQ_TRACE_ENTRY(ScalaSeq)
#else
MPC_PLUGIN_ENTRY(ScalaSeq)
#endif
