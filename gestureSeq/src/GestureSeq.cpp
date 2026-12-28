// gestureSeq - an MPC instrument plugin by blackdingus
//
// gestureSeq = scalaMPE 0.2.0 (everything below "What it does", unchanged: same parameters, same ids, same order) plus a
// gesture recorder (parameters appended at the end):
//   REC records what is played on the LinnStrument (notes with their pitch bend, pressure and CC 74 relative to the
//   note start, and the faders) as played, until REC is pressed again; the punch-out sets the length (whole steps,
//   1-1024). DUB adds to the sequence while it loops. 32 sequences; Rate as scalaSeq; times are kept in steps.
//   Loop notes go through the same path as live notes (retuning, voices, paramBridge sources); live wins voices.
//   Data: gesture_store.h. Threads: the audio thread records into a preallocated take buffer and plays from the
//   published store; the control thread merges closed take segments, keeps UNDO, and publishes new sequence
//   versions (three store slots; a replaced version is freed when no loop note reads it).
//   Loop events go out directly at block time, as scalaSeq (scheduled ALSA output was worse, measured on the G2).
//
// What it does (scalaMPE)
//   A silent instrument for a LinnStrument in channel-per-note (MPE) mode. Input Direct (default, 0.2.0): it reads the
//   LinnStrument itself through its own ALSA sequencer input (the real release velocity arrives this way; the MPC
//   track input gives 64); from the track it takes only the MPC's All Notes Off. Input Track: put it on a track whose
//   MIDI input is the LinnStrument (channel All, MIDI Monitor In), as in 0.1.0. It folds the per-note channels (2-16) onto 1-4 voices and
//   sends each voice out of its own ALSA MIDI port ("gestureSeq MIDI Out") on channel 1..4, as the nearest 12-TET
//   note + pitch bend in a Scala tuning. The target tracks (keygroups, OPx-4 ...) listen to that port, one channel
//   each. X (the pitch bend of a note's channel) is read in pads: one pad = one scale step, so a slide lands on
//   the pitch of the pad it ends on. Y (CC 74) and Z (channel pressure) go out on the voice's channel; the
//   faders (CC 1-8 on channel 1) go to every voice channel.
//   With paramBridge (an add-in for the MPC app, /data/mpc-addins/paramBridge) X, Y, Z and the faders can also drive
//   parameters of the voice tracks (tracks First Track .. First Track + Voices - 1): one assignment sets the same
//   parameter on every voice track, and voice n's expression moves it on voice n's track.
//
// Signal flow
//   MIDI in (Direct: ALSA input thread -> lock-free queue -> process(); Track: this track) -> per input channel: last bend / CC 74 / pressure (the LinnStrument sends them just
//   before the note-on; the MPC passes them on in order, measured 2026-12-01)
//   -> voice allocation (free voice idle longest; all held: the oldest is stolen)
//   -> pitch of (key + slide in pads), interpolated through the scale -> bend from the voice's 12-TET note,
//      clamped to Bend Up / Down, with the target's bend curve
//   -> lock-free queue -> MIDI thread -> ALSA port -> target tracks
//   Release velocity (Direct only) -> the voice's note-off and the R source (written at note-off, held).
//   Expression sources -> control thread (every 10 ms, so at most 100 writes per second per target) -> paramBridge.
//
// CPU
//   process() does no per-sample work. Per MIDI event: a table lookup and a linear interpolation.
//   Scale files are read and the table is built on the control thread; the audio thread switches a pointer.
//
// Threads
//   audio:   process(); MIDI only.
//   MIDI:    sends the queued messages to ALSA; sleeps on a semaphore.
//   input:   Direct: connects to the LinnStrument's sequencer port, polls it every 1 ms, queues its messages.
//   control: every 10 ms: table rebuild, the touch lists and buttons, paramBridge writes, LEARN, name fetches,
//            and the reports of changed display parameters to the host (at most 30 every 50 ms).
//
// Parameters: see the enum. Ids are permanent; append new ones at the end.

#include "mpc_plugin.h"
#include "../../common/instance_slot.h"
#include "../../common/scala.h"
#include "../../common/alsa_out.h"
#include "../../common/alsa_in.h"
#include "../../common/rt_util.h"
#include "../../common/direct_cv.h"   // CV Out targets after every audio block (user 2026-12-28)
#include "../../common/keep_automation.h"   // automation targets (user 2026-12-12)
#include "../../common/finger_list.h"
#include "../../common/rel_knob.h"   // Q-Links that step: the clicks of a turn
#include "../../common/scale_files.h"   // 0.3.0: the lists (built-in 12-EDO / Linear first)
#include "../../common/param_bridge_api.h"
#include "../../common/pb_lists.h"   // the targets paramBridge allows (API 9, 2026-12-20)
#include "../../common/insert_targets.h"   // insert effects as targets (user 2026-12-26)
#include "../../common/seq_bus.h"
#include "../../common/search_kbd.h"   // the PARAM list search (user 2026-12-16)
#include "../../common/mod_matrix.h"   // the MATRIX rows (user 2026-12-17)
#include "linn_lights.h"
#include "gesture_store.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kMaxVoices = 4;
constexpr int kSlots = 24;                 // X1 X2 Y1 Y2 Z1 Z2, F1.1 F1.2 .. F8.1 F8.2, R1 R2 (0.2.0)
constexpr int kOldSlots = 22;              // slots 0-21: their parameters are contiguous blocks (0.1.0)
constexpr int kScRows = 7, kMpRows = 2, kPrRows = 9;    // rows on the screen (34 px rows)
constexpr int kBar = flist::kBarPieces;
constexpr float kSlidePads = 24.0f;        // the LinnStrument's Bend Range (user, 2026-12-01: fixed 24)
constexpr int kValMax = 1000;              // Min / Max scale
constexpr int kLoopSlots = 8;              // gestureSeq: loop notes sounding at once (each has its own channel state)
constexpr int kInSlots = 16 + kLoopSlots + 1;  // input channels 0-15, the loop slots, the SEQ page's preview
constexpr int kPrevIn = kInSlots - 1;
constexpr double kRateQ[8] = {0.125, 1.0 / 6, 0.25, 1.0 / 3, 0.5, 1.0, 2.0, 4.0};   // quarter notes per step (scalaSeq)
constexpr int kSegRing = 256;              // closed take segments waiting for the control thread
constexpr int kMaxItems = 1024;            // MIDI messages handled per block

enum ParamIndex
{
    kVelocity = 0, kRoot, kRootTune, kBendUp, kBendDown, kCurve, kVoices, kFirstTrack,
    kScaleQS, kMapQS, kStatus,
    kScRow0, kScSel0 = kScRow0 + kScRows, kScTX = kScSel0 + kScRows, kScTY, kScBar0,
    kMpRow0 = kScBar0 + 2 * kBar, kMpSel0 = kMpRow0 + kMpRows, kMpTX = kMpSel0 + kMpRows, kMpTY, kMpBar0,
    kMin0 = kMpBar0 + 2 * kBar, kMax0 = kMin0 + kOldSlots, kAsBtn0 = kMax0 + kOldSlots, kAsOn0 = kAsBtn0 + kOldSlots,
    kAsName0 = kAsOn0 + kOldSlots,
    kAsOpen = kAsName0 + kOldSlots, kAsTitle, kLearn, kPopulate, kAsText,
    kPrRow0, kPrSel0 = kPrRow0 + kPrRows, kPrTX = kPrSel0 + kPrRows, kPrTY, kPrBar0, kPrQS = kPrBar0 + 2 * kBar,
    kOutCC0,                      // F1 CC .. F8 CC: the CC each fader sends (-1 = Off); user 2026-12-01
    kStatus2 = kOutCC0 + 8,       // the second status line: the names of the voice tracks (user 2026-12-01: two lines)
    kUnlink,                      // assign panel: UNLINK clears the slot's target (user 2026-12-01)
    kSmooth,                      // glide of the paramBridge targets, 0 (Off) - 50 ms (user 2026-12-01)
    // LinnStrument lights and setup (user 2026-12-02; patterns ported from linn.lights.js)
    kPattern,                     // root ji kite factors steps consonance harmonics
    kPrimes,                      // ji / kite / factors: highest prime 3 5 7 11 13
    kHarm,                        // harmonics: 1-16 / 16-32
    kSubharm,                     // harmonics: also the subharmonics
    kBottomLeft,                  // MIDI note of the bottom-left pad, -1 = Auto (root on row 4, column 1)
    kRowOffset,                   // pads between rows, in scale steps
    kLightSend, kLightDefault,    // SEND (layout + lights), DEFAULT (the LinnStrument's own lights)
    kLegend1, kLegend2, kLightStatus,
    kSendConfig, kConfigStatus,   // SETUP: SEND CONFIG (the global settings), its status
    kFaders,                      // SETUP: FADERS on/off (shows the state read from the LinnStrument)
    // 0.2.0 (user 2026-12-05)
    kInput,                       // Direct (own ALSA input, real release velocity) / Track (the track's MIDI input)
    kRMin0, kRMax0 = kRMin0 + 2, kRAsBtn0 = kRMax0 + 2, kRAsOn0 = kRAsBtn0 + 2, kRAsName0 = kRAsOn0 + 2,   // R1, R2
    // gestureSeq 0.1.0 (user 2026-12-06): the recorder
    kSequence = kRAsName0 + 2,    // 1-32: the sequence (the playing one follows at the next bar line, user 2026-12-15; a sequence note: at once)
    kSteps,                       // the length of the edited sequence (REC sets it at the punch-out)
    kZoom,                        // Steps/Page (the SEQ page)
    kRate,                        // step size, as scalaSeq
    kRec, kDub, kPlay, kStop,     // transport buttons (Rec / Dub lit while recording or armed)
    kSnap,                        // Free / Snap: recorded note starts go to the nearest step
    kUndo,                        // 8 steps; while recording: discards the take
    kSeqStatus,                   // the recorder's status line
    // the SEQ page (user 2026-12-06, plan sections 10 and 15)
    // the note knobs show the first selected note and move every selected note by the same amount (no lead note)
    kNoteSel,                     // Note: a note on the page alone (1-64, time order)
    kDeg,                         // Deg: the pad key (0-127; unmapped keys skipped)
    kMove,                        // Move: the step on the page (1-64), whole steps, offsets kept
    kProb,                        // PROB: 0-20 (x 5 %)
    kPage,                        // Page: View Start / Steps/Page + 1
    kNudge,                       // Nudge: the offset from the note's nearest step, -48..48 (1/96 step), no wrap
    kViewLow,                     // the lowest row shown (index in the list of mapped keys)
    kTool,                        // SELECT / ERASE
    kAll, kCopy, kPaste, kDel, kDup, kPagePrev, kPageNext,   // SEQ header buttons (UNDO is kUndo)
    kSeqCopy, kSeqPaste, kSeqClear,                          // BITS page (user 2026-12-15): COPY; PASTE and CLEAR modes
    kNoteText, kDegText, kPageText, kSelText, kMoreText, kStatusBox,
    kRecLook, kDubLook,           // 1 while recording (the full-colour background), else 0
    kTRollX, kTRollY, kTRulerX, kTRulerY, kTLabX, kTLabY,  // touch surfaces (ResetOnGestureEnd)
    kPlayX, kEndX,
    kRowLine0, kPerLine0 = kRowLine0 + 17, kStepLine0 = kPerLine0 + 4, kNumX0 = kStepLine0 + 65,
    kNoteY0 = kNumX0 + 64,                 // per drawn note: the row (notch and bracket)
    kLvY0 = kNoteY0 + 64,                  // per drawn note and PROB level: the row, or parked
    kPieceX0 = kLvY0 + 64 * 4,             // per drawn note: 10 body pieces
    kNotchX0 = kPieceX0 + 64 * 10, kMarkX0 = kNotchX0 + 64,
    kFirstY = kMarkX0 + 64, kFirstLvY0, kFirstPiece0 = kFirstLvY0 + 4, kFirstNotchX = kFirstPiece0 + 10,   // the first selected note (teal)
    kBoxX0, kOctLab0 = kBoxX0 + 8,         // the box corners; the row labels (see labSlot())
    kLabEnd = kOctLab0 + 15 * 16 + 15 + 76,   // 15 x 16 octave copies, 15 bold octaves, 76 degree copies
    kRecDim = kLabEnd, kDubDim,        // REC / DUB armed: the dim background (Rec Look / Dub Look: recording, full colour)
    kMpcJump,                          // SETUP (user 2026-12-06): Reset = an MPC loop-back / locate puts the loop on the song
                                       // grid; Ignore = the loop runs on from MPC Play (step 1) to Stop
    kPreview,                          // SETUP: On = a touched note on the SEQ page plays once with its gesture
    kBegTrim,                          // SEQ: On = at the REC punch-out the take starts at its first note (the loop goes on)
    kScName, kMpName,                  // 0.3.0 (user 2026-12-06): the names in use, shown by the Scale / Mapping cells
    // BITS page (user 2026-12-15): the playing bit (0-31), the waiting bit (0 none, 1-32), a bit button (0 none, 1-32)
    kBitCur, kBitWait, kBitPick,
    // paste / clear feedback (user 2026-12-16): 0 none, 1-32 bit n got the copy (lime), 33-64 bit n - 32 cleared (red), 1 s
    kBitFlash,
    // the PARAM list search (user 2026-12-16; common/search_kbd.h, common/search_skin.py): the keyboard open, its touch
    // pad, the lit key (0 none, key + 1), the digits row, the text, text empty, nothing matches
    kSrOpen, kKbdX, kKbdY, kKbdLit, kKbdDig, kSrText, kSrEmpty, kSrNoMatch,
    // TARGET (0-127 pad / keygroup, 128 Prog) and LAYER (0 pad / keygroup, 1-8 layer n, 9 all layers) of the PARAM
    // list, shown while voice 1's track is a drum / keygroup track (user 2026-12-16)
    kAsTarget, kTgtOn, kAsLayer, kLayerOn,
    // MATRIX (user 2026-12-17; common/mod_matrix_params.h): the page, its 4 shown rows, the SOURCE / VIA / SHAPER picker
    kMxFirst,
    kNumParams = kMxFirst   // the parameters before the MATRIX block
};
constexpr int kMx0 = kMxFirst;
#include "../../common/mod_matrix_params.h"
constexpr int kMxHelp0 = kMx0 + kMxCore;   // the MATRIX Q-Links' helpers
constexpr int kRelCC = kMxHelp0 + kMxHelpN;   // SETUP: REL CC 119, the release velocity also as a controller
constexpr int kOneTrk = kRelCC + 1;         // SETUP: MPEtoOneTrk, all voices play one MPE instrument on the track First Track
constexpr int kNumAll = kOneTrk + 1;   // every parameter
constexpr int kRelCCNumber = 119;   // the MPC gives a plugin track velocity 64 for every note-off, but it lets controllers through
constexpr int kRows = mmx::kRows;          // 32 rows: rows 1-24 are the slots X1 .. R2 (their Min / Max), 25-32 free
// SOURCE / VIA SOURCE (user 2026-12-17): None, the expressions, the note, the faders
enum MxSrc { sNone = 0, sBend, sSlide, sPress, sVel, sRel, sNote, sFader1, kSources = sFader1 + 8 };
// the source of slot s (its row starts with it)
inline int slotSource(int s) { return s < 2 ? sBend : s < 4 ? sSlide : s < 6 ? sPress : s < kOldSlots ? sFader1 + (s - 6) / 2 : sRel; }

// ---- SEQ page geometry in pixels (must match skin/make_skin.py) ----
constexpr int kShownN = 64, kPiecesN = 10, kLevels = 4, kRowsN = 16, kStepLinesN = 65, kNumsN = 64, kPerN = 4;
constexpr float kGW = 880, kGH = 540, kPARK = 40, kPARKT = 44, kOFF = 1100, kNoteH = 24, kNotchW = 4, kNumW = 40;
constexpr float kRulerPadH = 2628, kDragPx = 6, kTolPx = 21, kJumpPx = 40, kZoomPx = 12, kMarkW = 19, kArmL = 22, kArmT = 4;
constexpr double kRepressMs = 15;
// row labels "octave.degree": octave prefixes -2 .. 12 (15 values; 16 regular copies each, then 1 bold copy each),
// then the degree numbers 1 .. 31 (degree d has ceil(16 / d) copies; degree 1, the root, is bold)
constexpr int kOctMin = -2, kOctN = 15, kOctCopies = 16;   // 16: all 16 rows can be non-root rows of one octave
inline int degCopies(int d) { return (16 + d - 1) / d; }   // d = 1 .. 31
inline int degLab0(int d) { int b = kOctLab0 + kOctN * kOctCopies + kOctN; for (int k = 1; k < d; ++k) b += degCopies(k); return b; }

const char* kBuiltin12 = "! built-in\n12-EDO\n12\n100.\n200.\n300.\n400.\n500.\n600.\n700.\n800.\n900.\n1000.\n1100.\n2/1\n";

// the parameter of slot s in each per-slot block (R1 / R2 were appended in 0.2.0)
inline int minIdx(int s)    { return s < kOldSlots ? kMin0 + s    : kRMin0 + s - kOldSlots; }
inline int maxIdx(int s)    { return s < kOldSlots ? kMax0 + s    : kRMax0 + s - kOldSlots; }
inline int asBtnIdx(int s)  { return s < kOldSlots ? kAsBtn0 + s  : kRAsBtn0 + s - kOldSlots; }
inline int asOnIdx(int s)   { return s < kOldSlots ? kAsOn0 + s   : kRAsOn0 + s - kOldSlots; }
inline int asNameIdx(int s) { return s < kOldSlots ? kAsName0 + s : kRAsName0 + s - kOldSlots; }
// the slot of a parameter in one of the blocks, or -1
inline int slotOf(int i, int base0, int rBase0)
{
    if (i >= base0 && i < base0 + kOldSlots) return i - base0;
    if (i >= rBase0 && i < rBase0 + 2) return kOldSlots + i - rBase0;
    return -1;
}

std::string slotName(int s)
{
    if (s >= kOldSlots) return "R" + std::to_string(s - kOldSlots + 1);
    if (s < 6) { const char src[3] = {'X', 'Y', 'Z'}; return std::string(1, src[s / 2]) + std::to_string(s % 2 + 1); }
    const int f = (s - 6) / 2, t = (s - 6) % 2;
    return "F" + std::to_string(f + 1) + "." + std::to_string(t + 1);
}

// The pitch table: everything process() needs, built on the control thread.
struct MpeTable
{
    static constexpr int kExt = 24;          // keys -24 .. 151 for slides past the keyboard
    int8_t note[128];                         // 12-TET note to play, -1 = unmapped
    float pitch[128 + 2 * kExt];              // MIDI pitch of key k at [k + kExt], NAN = unmapped
    float avgStep = 1.0f;                     // semitones per key where a neighbour is unmapped
    float perSemiUp = 8192.0f / 24, perSemiDown = 8192.0f / 24;
    float rangeUp = 24, rangeDown = 24;
};

void buildMpeTable(const scala::Scale& s, const scala::Mapping& m, int up, int down, scala::BendCurve curve, MpeTable& t)
{
    t.rangeUp = (float)up; t.rangeDown = (float)down;
    t.perSemiUp = (curve == scala::BendCurve::Opx4 ? 8064.0f : 8192.0f) / (float)up;
    t.perSemiDown = 8192.0f / (float)down;
    double avg = 1.0;
    if (s.valid())
    {
        const int n = s.size();
        if (m.mapSize == 0) avg = s.cents[(size_t)n] / n / 100.0;
        else
        {
            const int oct = m.octaveDegree > 0 ? m.octaveDegree : n;
            const double octCents = scala::detail::floorDiv(oct, n) * s.cents[(size_t)n]
                                  + s.cents[(size_t)(oct - scala::detail::floorDiv(oct, n) * n)];
            avg = octCents / m.mapSize / 100.0;
        }
    }
    t.avgStep = (float)avg;
    for (int k = -MpeTable::kExt; k < 128 + MpeTable::kExt; ++k)
    {
        const double p = scala::keyPitch(s, m, k);
        t.pitch[k + MpeTable::kExt] = (float)p;
        if (k < 0 || k > 127) continue;
        t.note[k] = -1;
        if (std::isnan(p)) continue;
        const long n = std::lround(p);
        if (n >= 0 && n <= 127) t.note[k] = (int8_t)n;
    }
}

// Pitch of key + pads (pads may be fractional), linear between neighbouring keys. Audio thread: no
// transcendental functions.
inline float slidePitch(const MpeTable& t, int key, float pads)
{
    const float base = t.pitch[key + MpeTable::kExt];
    const float pos = (float)key + pads;
    const int i = (int)std::floor(pos);
    const float f = pos - (float)i;
    const int a = i + MpeTable::kExt;
    if (a < 0 || a + 1 >= 128 + 2 * MpeTable::kExt) return base + pads * t.avgStep;
    const float p0 = t.pitch[a], p1 = t.pitch[a + 1];
    if (std::isnan(p0) || std::isnan(p1)) return base + pads * t.avgStep;
    return p0 + (p1 - p0) * f;
}

// 14-bit bend (-8192..8191) for the voice's note: clamped to the target's range (user: clamp, no re-strike).
inline int bendOf(const MpeTable& t, int key, int note, float pads)
{
    float semis = slidePitch(t, key, pads) - (float)note;
    semis = std::max(-t.rangeDown, std::min(t.rangeUp, semis));
    const float v = semis >= 0.0f ? semis * t.perSemiUp : semis * t.perSemiDown;
    const int r = (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
    return r > 8191 ? 8191 : (r < -8192 ? -8192 : r);
}

std::atomic<uint64_t> g_instances{0};   // review PS-14 / MPE-7: the numbers in use (common/instance_slot.h)
// the SEQ page clipboards, shared by all gestureSeq instances (control threads only)
std::mutex g_gsClipMutex;
gs::NoteClip g_gsNoteClip;
float g_gsNoteClipOff = 0;
gs::SeqPtr g_gsSeqClip;

// gestureSeq: the sequences as the audio thread sees them (one of three slots, published by the control thread)
struct StoreSlot { gs::SeqPtr seq[gs::kSeqs]; };
// one MIDI message of this block (track or direct input), at its sample offset
struct Item { int off = 0; uint8_t m[3] = {0, 0, 0}; bool direct = false; };
// a loop note sounding in a loop slot (its own channel state in in_[16 + slot])
struct LoopNote { bool on = false; const gs::Seq* seq = nullptr; gs::Note n; uint32_t k = 0; };
// the SEQ page's preview note with its events (count: a new preview)
struct PrevSlot { gs::Note n; std::vector<gs::Ev> evs; uint32_t count = 0; };

} // namespace

class GestureSeq : public mpc::Plugin
{
public:
    GestureSeq() : mpc::Plugin(makeInfo())
    {
        addParam(mpc::floatParam ("velocity", "Velocity",  1.0f, 200.0f, 100.0f, "%", 0));
        addParam(mpc::intParam   ("root",     "Root",      0, 127, 60));
        addParam(mpc::floatParam ("roottune", "Root Tune", -100.0f, 100.0f, 0.0f, "ct", 1));
        addParam(mpc::intParam   ("bendup",   "Bend Up",   1, 24, 24, "st"));
        addParam(mpc::intParam   ("benddown", "Bend Down", 1, 24, 24, "st"));
        addParam(mpc::choiceParam("curve",    "Curve",     {"Symmetric", "OPx-4"}, 0));
        addParam(mpc::intParam   ("voices",   "Voices",    1, kMaxVoices, 3));
        addParam(mpc::intParam   ("firsttrack", "First Track", 1, 32, 2));
        addParam(mpc::intParam   ("scaleqs",  "Scale",     1, scales::kMaxEntries, 1));   // 0.3.0: list entry (1 = 12-EDO)
        addParam(mpc::intParam   ("mapqs",    "Mapping",   1, scales::kMaxEntries, 1));   // 0.3.0: list entry (1 = Linear)
        disp("status", "Status");
        listParams("sc", "Scale", kScRows);
        listParams("mp", "Mapping", kMpRows);
        slotParams(0, kOldSlots);
        addParam(mpc::choiceParam("asopen", "Assign Open", {"Off", "On"}, 0));
        disp("astitle", "Assign Title");
        addParam(mpc::boolParam("learn", "Learn", false));
        addParam(mpc::boolParam("populate", "Populate", false));
        disp("astext", "Assign");
        listParams("pr", "Param", kPrRows);
        addParam(mpc::floatParam("prqs", "Param Scroll", 0.0f, 1.0f, 0.5f, "", 2));
        for (int f = 0; f < 8; ++f) addParam(mpc::intParam(("outcc" + id(f)).c_str(), ("F" + id(f) + " CC").c_str(), -1, 119, f + 1));
        disp("status2", "Status 2");
        addParam(mpc::boolParam("unlink", "Unlink", false));
        addParam(mpc::intParam("smooth", "Smooth", 0, 50, 20, "ms"));   // default 20 ms: the smallest value that glides (user)
        addParam(mpc::choiceParam("pattern", "Pattern", {"root", "ji", "kite", "factors", "steps", "consonance", "harmonics"}, 1));
        addParam(mpc::choiceParam("primes", "Primes", {"3", "5", "7", "11", "13"}, 2));
        addParam(mpc::choiceParam("harm", "Harm", {"1-16", "16-32"}, 0));
        addParam(mpc::choiceParam("subharm", "Subharm", {"Off", "On"}, 1));
        addParam(mpc::intParam("bottomleft", "Bottom-Left", -1, 127, -1));
        addParam(mpc::intParam("rowoffset", "Row Offset", 1, 25, 5, "st"));
        addParam(mpc::boolParam("lightsend", "Send", false));
        addParam(mpc::boolParam("lightdefault", "Default", false));
        disp("legend1", "Legend 1");
        disp("legend2", "Legend 2");
        disp("lightstatus", "Lights");
        addParam(mpc::boolParam("sendconfig", "Send Config", false));
        disp("configstatus", "Config");
        addParam(mpc::choiceParam("faders", "Faders", {"Off", "On"}, 0));
        addParam(mpc::choiceParam("input", "Input", {"Direct", "Track"}, 0));   // 0.2.0
        slotParams(kOldSlots, kSlots);                                            // R1, R2 (0.2.0)
        // gestureSeq 0.1.0 (user 2026-12-06)
        addParam(mpc::intParam   ("sequence", "Bit",        1, gs::kSeqs, 1));
        addParam(mpc::intParam   ("steps",    "Steps",      1, gs::kMaxSteps, gs::kDefSteps));
        addParam(mpc::intParam   ("zoom",     "Steps/Page", 1, gs::kMaxSteps, 16));
        addParam(mpc::choiceParam("rate",     "Rate",       {"1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4", "1/2", "1 bar"}, 2));
        addParam(mpc::boolParam  ("rec",      "Rec",        false));
        addParam(mpc::boolParam  ("dub",      "Dub",        false));
        addParam(mpc::boolParam  ("play",     "Play",       true));
        addParam(mpc::boolParam  ("stop",     "Stop",       false));
        addParam(mpc::choiceParam("snap",     "Snap",       {"Free", "Snap"}, 0));
        addParam(mpc::boolParam  ("undo",     "Undo",       false));
        disp("seqstatus", "Seq Status");
        // the SEQ page (user 2026-12-06)
        addParam(mpc::intParam   ("note",     "Note",       1, 64, 1));
        addParam(mpc::intParam   ("deg",      "Deg",        0, 127, 60));
        addParam(mpc::intParam   ("move",     "Move",       1, 64, 1));
        addParam(mpc::intParam   ("prob",     "PROB",       0, 20, 20));
        addParam(mpc::intParam   ("page",     "Page",       1, gs::kMaxSteps, 1));
        addParam(mpc::intParam   ("nudge",    "Nudge",      -48, 48, 0));
        addParam(mpc::intParam   ("viewlow",  "View Low",   0, 127, 0));
        addParam(mpc::choiceParam("tool",     "Tool",       {"SELECT", "ERASE"}, 0));
        for (const char* b : {"All", "Copy", "Paste", "Del", "Dup", "Page Prev", "Page Next", "Copy Bit", "Paste Bit", "Clear Bit"})
        {
            std::string idn;
            for (const char* c = b; *c; ++c) if (*c != ' ') idn += (char)std::tolower((unsigned char)*c);
            addParam(mpc::boolParam(idn.c_str(), b, false));
        }
        for (const char* t : {"Note Text", "Deg Text", "Page Text", "Sel Text", "More Text", "Status Box"})
        {
            std::string idn;
            for (const char* c = t; *c; ++c) if (*c != ' ') idn += (char)std::tolower((unsigned char)*c);
            dispF(idn, t, 0);
        }
        dispF("reclook", "Rec Look", 0); dispF("dublook", "Dub Look", 0);
        for (const char* t : {"Roll", "Ruler", "Labels"})
        {
            dispF(std::string("t") + t + "x", std::string("Touch ") + t + " X", 0);
            dispF(std::string("t") + t + "y", std::string("Touch ") + t + " Y", 0);
        }
        dispF("playx", "Play X", 1); dispF("endx", "End X", 1);
        for (int i = 0; i < 17; ++i) dispF("rowline" + id(i), "Row Line " + id(i), 1);
        for (int i = 0; i < kPerN; ++i) dispF("perline" + id(i), "Per Line " + id(i), 1);
        for (int i = 0; i < kStepLinesN; ++i) dispF("stepline" + id(i), "Step Line " + id(i), 1);
        for (int i = 0; i < kNumsN; ++i) dispF("numx" + id(i), "Num X " + id(i), 0);
        for (int j = 0; j < kShownN; ++j) dispF("notey" + id(j), "Note Y " + id(j), 0);
        for (int j = 0; j < kShownN; ++j)
            for (int l = 0; l < kLevels; ++l) dispF("lvy" + id(j) + "_" + std::to_string(l), "Lv Y " + id(j) + "." + std::to_string(l), 1);
        for (int j = 0; j < kShownN; ++j)
            for (int k = 0; k < kPiecesN; ++k) dispF("piece" + id(j) + "_" + std::to_string(k), "Piece " + id(j) + "." + std::to_string(k), 0);
        for (int j = 0; j < kShownN; ++j) dispF("notchx" + id(j), "Notch X " + id(j), 0);
        for (int j = 0; j < kShownN; ++j) dispF("markx" + id(j), "Mark X " + id(j), 0);
        dispF("firsty", "First Y", 0);
        for (int l = 0; l < kLevels; ++l) dispF("firstlvy" + std::to_string(l), "First Lv Y " + std::to_string(l), 1);
        for (int k = 0; k < kPiecesN; ++k) dispF("firstpiece" + std::to_string(k), "First Piece " + std::to_string(k), 0);
        dispF("firstnotchx", "First Notch X", 0);
        for (int k = 0; k < 8; ++k) dispF("box" + std::to_string(k), "Box " + std::to_string(k), 0);
        for (int o = 0; o < kOctN; ++o)
            for (int c = 0; c < kOctCopies; ++c) dispF("oct" + std::to_string(o) + "_" + std::to_string(c), "Oct " + std::to_string(o) + "." + std::to_string(c), 1);
        for (int o = 0; o < kOctN; ++o) dispF("octb" + std::to_string(o), "Oct Bold " + std::to_string(o), 1);
        for (int d = 1; d <= 31; ++d)
            for (int c = 0; c < degCopies(d); ++c) dispF("deg" + std::to_string(d) + "_" + std::to_string(c), "Deg " + std::to_string(d) + "." + std::to_string(c), 1);
        dispF("recdim", "Rec Dim", 0); dispF("dubdim", "Dub Dim", 0);
        addParam(mpc::choiceParam("mpcjump", "MPC Jump", {"Reset", "Ignore"}, 0));
        addParam(mpc::choiceParam("preview", "Preview", {"Off", "On"}, 1));
        addParam(mpc::choiceParam("begtrim", "Beg Trim", {"Off", "On"}, 0));
        disp("scname", "Scale Name");     // 0.3.0
        disp("mpname", "Mapping Name");
        addParam(mpc::intParam   ("bitcur",   "Bit Cur",    0, gs::kSeqs - 1, 0));   // BITS page (user 2026-12-15)
        addParam(mpc::intParam   ("bitwait",  "Bit Wait",   0, gs::kSeqs, 0));
        addParam(mpc::intParam   ("bitpick",  "Bit Pick",   0, gs::kSeqs, 0));
        addParam(mpc::intParam   ("bitflash", "Bit Flash",  0, 2 * gs::kSeqs, 0));   // paste / clear feedback (user 2026-12-16)
        addParam(mpc::boolParam  ("sropen",   "Search Open", false));   // the PARAM list search (user 2026-12-16)
        addParam(mpc::floatParam ("kbdx",     "Kbd X", 0.0f, 1.0f, 0.0f, "", 4));
        addParam(mpc::floatParam ("kbdy",     "Kbd Y", 0.0f, 1.0f, 0.0f, "", 4));
        addParam(mpc::intParam   ("kbdlit",   "Kbd Lit",    0, skbd::keyCount(), 0));
        addParam(mpc::boolParam  ("kbddig",   "Kbd Digits", false));
        disp("srtext", "Search Text");
        addParam(mpc::boolParam  ("srempty",  "Search Empty", true));
        addParam(mpc::boolParam  ("srnone",   "Search No Match", false));
        addParam(mpc::intParam   ("astarget", "Target",     0, 133, 128));   // user 2026-12-16: starts on Prog
        addParam(mpc::boolParam  ("tgton",    "Target On",  false));
        addParam(mpc::intParam   ("aslayer",  "Layer",      0, 9, 0));
        addParam(mpc::boolParam  ("layeron",  "Layer On",   false));
        // MATRIX (user 2026-12-17): the shown page, its 4 rows as mirrors (named as the column headers: the knob overlay
        // and the Q-Link display show them), the picker. None is automatable (user: "the matrix stuff is not automatable")
        addParam(mpc::intParam("mxpage", "Mx Page", 0, mmx::kPages - 1, 0));
        for (int r = 0; r < mmx::kRowsShown; ++r)
        {
            const std::string k = "mx" + std::to_string(r + 1), n = "Mx" + std::to_string(r + 1) + " ";
            addParam(mpc::intParam((k + "src").c_str(), "SOURCE", 0, kSources - 1, 0));
            addParam(mpc::intParam((k + "amt").c_str(), "AMT", -100, 100, 100));
            addParam(mpc::boolParam((k + "dir").c_str(), "DIR", false));
            addParam(mpc::intParam((k + "min").c_str(), "MIN", 0, 100, 0));
            addParam(mpc::intParam((k + "max").c_str(), "MAX", 0, 100, 100));
            addParam(mpc::intParam((k + "via").c_str(), "VIA SOURCE", 0, kSources - 1, 0));
            addParam(mpc::intParam((k + "vamt").c_str(), "VIA AMT", 0, 100, 100));
            addParam(mpc::intParam((k + "shp").c_str(), "SHAPER", 0, mmx::kShapers - 1, 0));
            addParam(mpc::intParam((k + "samt").c_str(), "SHAPER AMT", 0, 100, 100));
            addParam(mpc::floatParam((k + "tstep").c_str(), "TARGET", 0, 1, 0.5f, "", 2));
            for (const char* o : {"osrc", "otgt", "ovia", "oshp"}) addParam(mpc::boolParam((k + o).c_str(), (n + o).c_str(), false));
            disp((k + "line1").c_str(), (n + "Line 1").c_str());
            disp((k + "line2").c_str(), (n + "Line 2").c_str());
            addParam(mpc::boolParam((k + "tgton").c_str(), (n + "Tgt On").c_str(), false));
        }
        addParam(mpc::intParam("mxpkopen", "Pk Open", 0, 3, 0));
        disp("mxpktitle", "Pk Title");
        addParam(mpc::boolParam("mxpkbackon", "Pk Back On", false));
        addParam(mpc::boolParam("mxpkback", "Pk Back", false));
        for (int r = 0; r < kMxPkRows; ++r) disp(("mxpkrow" + std::to_string(r)).c_str(), ("Pk Row " + std::to_string(r + 1)).c_str());
        for (int r = 0; r < kMxPkRows; ++r) addParam(mpc::boolParam(("mxpksel" + std::to_string(r)).c_str(), ("Pk Sel " + std::to_string(r + 1)).c_str(), false));
        for (int r = 0; r < kMxPkRows; ++r) addParam(mpc::boolParam(("mxpkarrow" + std::to_string(r)).c_str(), ("Pk Arrow " + std::to_string(r + 1)).c_str(), false));
        for (int r = 0; r < kMxPkRows; ++r) addParam(mpc::boolParam(("mxpktick" + std::to_string(r)).c_str(), ("Pk Tick " + std::to_string(r + 1)).c_str(), false));
        addParam(mpc::floatParam("mxpktx", "Pk X", 0, 1, 0, "", 4));
        addParam(mpc::floatParam("mxpkty", "Pk Y", 0, 1, 0, "", 4));
        for (int b = 0; b < kBar; ++b)
        {
            addParam(mpc::floatParam(("mxpkbx" + std::to_string(b)).c_str(), ("PkBar X" + std::to_string(b)).c_str(), 0, 1, 0, "", 4));
            addParam(mpc::floatParam(("mxpkby" + std::to_string(b)).c_str(), ("PkBar Y" + std::to_string(b)).c_str(), 0, 1, 0, "", 4));
        }
        for (int k = 0; k < 8; ++k) addParam(mpc::boolParam(("mxpgu" + std::to_string(k + 1)).c_str(), ("Pg Used " + std::to_string(k + 1)).c_str(), false));   // user 2026-12-18
        for (int k = 0; k < 4; ++k) addParam(mpc::boolParam(("mxrwu" + std::to_string(k + 1)).c_str(), ("Row Used " + std::to_string(k + 1)).c_str(), false));
        // the MATRIX Q-Links' helpers (common/mod_matrix_params.h): not automatable
        static const char* helpName[3] = {"SOURCE", "AMT", "VIA AMT"};
        for (int k = 0; k < kMxHelpN; ++k) addParam(mpc::floatParam(("qhx" + std::to_string(k + 1)).c_str(), helpName[k % 3], 0, 1, 0.5f, "", 3));
        addParam(mpc::choiceParam("relcc", "Rel CC 119", {"Off", "On"}, 1));
        addParam(mpc::choiceParam("onetrk", "MPEtoOneTrk", {"Off", "On"}, 1));
        for (int j = 0; j < kSlots; ++j) slots_[(size_t)j].c.src = (uint8_t)slotSource(j);   // rows 1-24: the slots' sources
        // automation targets: the Q-Link controls without navigation and note editing (user 2026-12-12);
        // screen markers, touch pads, buttons and texts are not automatable
        keepauto::apply(params_, {
            "Velocity", "Root", "Root Tune", "Bend Up", "Bend Down", "Curve", "Voices", "First Track", "Scale",
            "Mapping", "X# Min", "Y# Min", "Z# Min", "F#.# Min", "X# Max", "Y# Max", "Z# Max", "F#.# Max",
            "R# Min", "R# Max", "F# CC", "Smooth", "Pattern", "Primes", "Harm", "Subharm", "Bottom-Left",
            "Row Offset", "Input", "Bit", "Steps", "Rate",
        });

        for (auto& n : notify_) n.store(false);
        for (auto& r : replyVal_) r.store(-1);
        for (auto& g : replyGen_) g.store(0);
        for (bool& d : slotDirty_) d = true;
        for (float& c : computed_) c = -1.0f;
        for (float& c : lastSeen_) c = -1.0f;
        lastSeen_[kScaleQS] = getNormalised(kScaleQS); lastSeen_[kMapQS] = getNormalised(kMapQS);   // 0.3.0: no pick at start
        for (auto& sl : lastSent_) for (float& v : sl) v = -1.0f;
        for (auto& a : srcX_) a.store(0.5f);
        for (auto& a : srcY_) a.store(0.0f);
        for (auto& a : srcZ_) a.store(0.0f);
        for (auto& a : srcR_) a.store(0.0f);
        for (auto& a : srcV_) a.store(0.0f);
        for (auto& a : srcN_) a.store(0.0f);
        for (auto& a : srcRSeen_) a.store(false);
        for (auto& a : fader_) a.store(0.0f);
        for (auto& a : srcSeen_) a.store(false);
        for (auto& a : faderSeen_) a.store(false);

        // the shared scale folder (user, 2026-12-01); missing or empty: built-in 12-EDO only
        // 0.3.0: the built-in 12-EDO / Linear first, then the folder's files (common/scale_files.h)
        scales_ = scales::scaleList(rt::sharedScalesDir());
        maps_ = scales::mappingList(rt::sharedScalesDir());
        haveFolder_ = scales_.size() > 1;
        scaleName_ = scales::builtin12Name(); scaleText_ = kBuiltin12;
        rebuild();

        // gestureSeq: 32 empty sequences in every store slot, and the take buffer (allocated once)
        for (int q = 0; q < gs::kSeqs; ++q)
        {
            auto e = std::make_shared<gs::Seq>();
            e->uid = ++uidCounter_;
            master_[q] = e;
            for (StoreSlot& sl : stSlots_) sl.seq[q] = e;
        }
        storeUsed_.store(0);
        tNotes_.reset(new gs::TNote[gs::kTakeNotes]);
        tEvs_.reset(new gs::TEv[gs::kTakeEvs]);
        tFads_.reset(new gs::TFad[gs::kTakeFads]);
        for (int& o : openTake_) o = -1;
        for (float& b : btnSeen_) b = -1.0f;
        for (auto& h : hz_) h.store(nullptr);

        pb_ = pb_load();
        const int n = slot_.take(g_instances);
        if (n == 0) std::snprintf(clientName_, sizeof clientName_, "gestureSeq");
        else        std::snprintf(clientName_, sizeof clientName_, "gestureSeq %d", n + 1);
        midiThread_ = std::thread([this] { midiLoop(); });
#ifndef GESTURESEQ_TEST
        inThread_ = std::thread([this] { inLoop(); });
        ctlThread_ = std::thread([this] { ctlLoop(); });   // the tests call ctlTick() themselves
        sendThread_ = std::thread([this] { sendLoop(); });   // review MPE-6 / DM-2: the modulation on its own thread
        linnThread_ = std::thread([this] { linnLoop(); });
#endif
    }

    ~GestureSeq() override
    {
        quit_.store(true);
        wake_.post();
        cv_.post();
        if (midiThread_.joinable()) midiThread_.join();
        if (ctlThread_.joinable()) ctlThread_.join();
        if (sendThread_.joinable()) sendThread_.join();
        if (linnThread_.joinable()) linnThread_.join();
        if (inThread_.joinable()) inThread_.join();
        seqBus_.close();
    }

    void prepare(double, int) override {}

    // Audio thread, after resume or a state load: release every voice; a take being recorded is thrown away.
    void reset() override
    {
        if (recMode_) discardTake(0);
        armed_ = 0;
        btnInit_ = false;            // the buttons are read again (a loaded project brings its own values)
        seqBaseReq_.store(true);     // the SEQ page's buttons and knobs too (control thread)
        if (prevOn_) endPreview();
        releaseLoop();
        for (int v = 0; v < kMaxVoices; ++v) if (voices_[v].active) releaseVoice(v);
        for (InCh& c : in_) c = InCh();
        wake_.post();
    }

    void process(mpc::ProcessContext& ctx) override
    {
        const dcv::BlockEnd cvEnd{cv_};
        // Outputs are already zeroed: this plugin makes no sound.
        const MpeTable& t = acquireTable();
        curT_ = &t;
        count_ = std::max(1, std::min(kMaxVoices, getInt(kVoices)));
        sent_ = false;
        // fewer voices: release the ones above
        for (int v = count_; v < kMaxVoices; ++v) if (voices_[v].active) { releaseVoice(v); sent_ = true; }
        // a new table: the held voices follow it
        if (&t != lastTable_)
        {
            lastTable_ = &t;
            for (int v = 0; v < count_; ++v) if (voices_[v].active) { sendBend(v, bendFor(t, v)); sent_ = true; }
        }
        velScale_ = get(kVelocity) * 0.01f;
        const bool direct = getInt(kInput) == 0;
        // Input changed: the held notes' note-offs would come from the other input, so release them now
        if (direct != lastDirect_)
        {
            lastDirect_ = direct;
            for (int v = 0; v < kMaxVoices; ++v) if (voices_[v].active && voices_[v].inCh < 16) { releaseVoice(v); sent_ = true; }
            for (int c = 0; c < 16; ++c) in_[c] = InCh();
        }

        // ---- clock (as scalaSeq: own steady clock, follows the MPC slowly; a jump goes back to the song grid) ----
        const double sr = ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0;
        sr_ = sr;
        frames_ = std::max(0, ctx.numFrames);
#ifdef GESTURESEQ_TEST
        const int64_t now = testClock_ ? (int64_t)((double)sampleCount_ * 1e9 / sr) + 1000000000LL : rt::monoNs();
#else
        const int64_t now = rt::monoNs();
#endif
        sclock_.update(now, sampleCount_, sr);
        const mpc::Transport& tr = ctx.transport;
        const bool playing = tr.valid && tr.playing && tr.ppqValid;
        bpm_ = (tr.tempoValid && tr.bpm > 1) ? tr.bpm : 120.0;
        qps_ = bpm_ / 60.0 / sr;
        const int rate = std::max(0, std::min(7, getInt(kRate)));
        stepQ_ = kRateQ[rate];
        dU_ = qps_ / stepQ_;
        barQ_ = tr.timeSigDenominator > 0 ? 4.0 * tr.timeSigNumerator / tr.timeSigDenominator : 4.0;
        const bool jump = !wasPlaying_ || std::fabs(tr.ppqPos - expectPpq_) > 0.05;
        base_ = jump ? tr.ppqPos : expectPpq_ + std::max(0.0, 0.05 * (tr.ppqPos - expectPpq_));
        playing_ = playing;
        store_ = &acquireStore();
        if (!btnInit_) initButtons();

        // review GS-5: take this block's sequence (from the store slot held in stUse_) before a stop punches out; curSeq_
        // still pointed at the previous block's slot, which the control thread may have republished and freed
        if (!playing && wasPlaying_) { syncSeq(); transportStopped(); }
        syncSeq();
        const bool ignoreJumps = getInt(kMpcJump) == 1;
        if (playing && !wasPlaying_) transportStarted(ignoreJumps);
        else if (playing && jump && ignoreJumps)
        {
            anchorQ_ += tr.ppqPos - expectPpq_;   // Ignore: the loop runs on; the song position jumped under it
            if (rate != lastRate_) reposition(0, false);
        }
        else if (playing && (jump || rate != lastRate_))
        {
            // Reset: a jump back before the loop end cuts the sequence (user: status "MPC loop cut the sequence")
            if (jump && tr.ppqPos < expectPpq_ && len_ > 0 && recMode_ != gs::kRec && lastLp_ > 1e-3 && lastLp_ < len_ - 1e-3)
                stickyStatus_ = 5;
            reposition(0, jump);
        }
        if (playing && jump && pendSeq_ != eng_) pendBarQ_ = nextBarQ();   // a waiting switch: the bar line after the jump
        wasPlaying_ = playing;
        lastRate_ = rate;
        buttons();

        // ---- the MPC's track and the direct input, in time order ----
        int n = 0;
        {
            uint8_t m[3];
            int64_t tns;
            const int64_t t0 = sclock_.timeOf(sampleCount_);
            const int last = frames_ > 0 ? frames_ - 1 : 0;
            while (n < kMaxItems && inRing_.pop(m, tns))
            {
                if (!direct) continue;   // Track: the direct input is emptied and dropped
                const double off = std::floor((double)(tns - t0) * sr / 1e9);
                Item& it = items_[n++];
                it.off = (int)std::max(-1e6, std::min((double)last, off));
                it.m[0] = m[0]; it.m[1] = m[1]; it.m[2] = m[2]; it.direct = true;
            }
            for (int i = 0; i < ctx.numMidiEvents && n < kMaxItems; ++i)
            {
                const mpc::MidiEvent& e = ctx.midi[i];
                Item& it = items_[n++];
                it.off = std::max(0, std::min(last, e.sampleOffset));
                it.m[0] = e.data[0]; it.m[1] = e.data[1]; it.m[2] = e.data[2]; it.direct = false;
            }
            // seqSwitch (common/seq_bus.h): a command is a sequence note on channel 1 (the notes stay)
            {
                int q = -1;
                const int at = seqBus_.block(playing, base_, qps_, frames_, q);
                if (at >= 0 && q >= 0 && q < gs::kSeqs && n < kMaxItems)
                {
                    Item& it = items_[n++];
                    it.off = std::min(last, at);
                    it.m[0] = 0x90; it.m[1] = (uint8_t)(60 + q); it.m[2] = 127; it.direct = false;
                }
            }
            for (int i = 1; i < n; ++i)   // stable insertion sort by offset (both lists are already in order)
            {
                Item x = items_[i];
                int j = i - 1;
                while (j >= 0 && items_[j].off > x.off) { items_[j + 1] = items_[j]; --j; }
                items_[j + 1] = x;
            }
        }
        int cur = 0;
        for (int i = 0; i < n; ++i)
        {
            const Item& it = items_[i];
            if (playing && it.off > cur) { advance(cur, it.off); cur = it.off; }
            curOff_ = std::max(0, it.off);
            handleItem(it, direct);
        }
        if (playing) advance(cur, frames_);

        previewPass();
        expectPpq_ = base_ + frames_ * qps_;
        // the SEQ page: the playhead of the edited sequence (-1: none) and the REC / DUB looks
        playLp_.store(playing && eng_ == edSeqA_.load(std::memory_order_relaxed)
                          ? (float)(recMode_ == gs::kRec ? recPosAt(frames_) : (len_ > 0 ? lpAt(frames_) : -1.0)) : -1.0f,
                      std::memory_order_relaxed);
        recModeShown_.store(recMode_, std::memory_order_relaxed);
        armedShown_.store(armed_, std::memory_order_relaxed);
        // BITS page (user 2026-12-15): amber = the playing bit; blue = the bit that waits for the bar line (the Bit
        // knob or a bit button), else a seqSwitch command that waits (NEXT BAR)
        engA_.store(eng_, std::memory_order_relaxed);
        bitWaitA_.store(pendSeq_ != eng_ ? pendSeq_ + 1 : seqBus_.follow.waiting ? seqBus_.follow.seq + 1 : 0, std::memory_order_relaxed);
        recPos_ += frames_ * dU_;
        if (dropStop_) { dropStop_ = false; stickyStatus_ = 1; if (recMode_) punchOut(0); }   // review GS-7: as running out of room
        statusCode_.store(statusNow(), std::memory_order_relaxed);
        for (int s = 0; s < kLoopSlots; ++s) hz_[s].store(loop_[s].on ? loop_[s].seq : nullptr);
        sampleCount_ += (uint64_t)frames_;
        if (sent_) wake_.post();
    }

    // One message of the track or the direct input.
    void handleItem(const Item& it, bool direct)
    {
        const uint8_t* d = it.m;
        const int type = d[0] & 0xF0, ch = d[0] & 0x0F;
        if (!it.direct)
        {
            // sequence notes: track notes 60-91 on channel 1 (both Input modes; user 2026-12-06)
            if (ch == 0 && (type == 0x90 || type == 0x80) && d[1] >= 60 && d[1] <= 91)
            {
                if (type == 0x90 && d[2] > 0) seqNote(d[1] - 60, std::max(0, it.off));
                return;
            }
            // Direct: from the track only the MPC's All Notes Off (user 2026-12-05)
            if (direct && !(type == 0xB0 && (d[1] == 120 || d[1] == 123))) return;
        }
        sent_ |= handle(d, it.direct, it.off);
    }

    // One MIDI message from the LinnStrument (or the MPC's All Notes Off). direct: from the ALSA input, so a note-off
    // carries the real release velocity. off: its sample offset in this block (the recording position).
    // Returns true if something was queued for the output.
    bool handle(const uint8_t* d, bool direct, int off)
    {
        const MpeTable& t = *curT_;
        bool sent = false;
        const int type = d[0] & 0xF0, ch = d[0] & 0x0F;
        if (type == 0x90 && d[2] > 0)
        {
            recNoteOn(ch, d[1], d[2], off);
            noteOn(t, ch, d[1], d[2], true);
            sent = true;
        }
        else if (type == 0x80 || type == 0x90)
        {
            // release velocity (Direct only, user 2026-12-05): to the note-off and the R source (held)
            const int rv = direct && type == 0x80 ? d[2] : 0;
            recNoteOff(ch, d[1], rv, off);
            const int v = in_[ch].voice;
            if (v >= 0 && voices_[v].key == d[1])
            {
                if (direct)
                {
                    srcR_[v].store(rv / 127.0f, std::memory_order_relaxed);
                    srcRSeen_[v].store(true, std::memory_order_release); lastLift_.store(v, std::memory_order_release);
                }
                releaseVoice(v, rv, direct && type == 0x80);
                sent = true;
            }
        }
        else if (type == 0xE0)
        {
            recEv(ch, 0xE0, d[1], d[2], off);
            sent |= chanBend(t, ch, (d[1] | (d[2] << 7)) - 8192);
        }
        else if (type == 0xD0)
        {
            recEv(ch, 0xD0, d[1], 0, off);
            sent |= chanAt(ch, d[1]);
        }
        else if (type == 0xB0)
        {
            const int cc = d[1], val = d[2];
            if (cc == 120 || cc == 123)
            {
                releaseLoop();
                for (int v = 0; v < kMaxVoices; ++v) if (voices_[v].active) releaseVoice(v);
                for (int v = 0; v < count_; ++v) outMsg((uint8_t)(0xB0 | v), 123, 0);
                sent = true;
            }
            else if (cc == 74 && ch != 0)
            {
                recEv(ch, 0xB0, 74, (uint8_t)val, off);
                sent |= chanCC74(ch, val);
            }
            // a LinnStrument NRPN reply: CC 99, 98, 6, 38. Review GS-1 / MPE-1: CC 6 is NRPN data only inside an open reply
            // (after 99 and 98); otherwise it is fader 6 (the faders send CC 1-8 on channel 1)
            else if (ch == 0 && (cc == 99 || cc == 98 || cc == 38 || (cc == 6 && nrOpen_ == 2)))
            {
                if (cc == 99) { nr_[0] = val; nrOpen_ = 1; }
                else if (cc == 98) { nr_[1] = val; nrOpen_ = nrOpen_ == 1 ? 2 : 0; }
                else if (cc == 6) { nr_[2] = val; nrOpen_ = 3; }
                else if (nrOpen_ == 3)
                {
                    nrOpen_ = 0;
                    const int prm = (nr_[0] << 7) | nr_[1];
                    if (prm >= 0 && prm < kLinnParams)
                    {
                        replyVal_[prm].store((nr_[2] << 7) | val, std::memory_order_relaxed);
                        replyGen_[prm].fetch_add(1, std::memory_order_release);
                    }
                }
            }
            else if (ch == 0 && cc >= 1 && cc <= 8)   // the faders: to every voice channel, as F1 CC .. F8 CC (-1 = Off)
            {
                liveMute_[cc - 1] = true;             // user 2026-12-06: a live fader mutes its lane until the loop wraps
                recFader(cc - 1, val, off);
                applyFader(cc - 1, val);
                sent = true;
            }
        }
        return sent;
    }

    void parameterChanged(int index, float) override
    {
        if (index >= kRoot && index <= kCurve) dirty_.store(true);
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        if (index == kRelCC || index == kOneTrk) return false;
        if (index >= kMxHelp0) { const int c = mxHelpControl(index - kMxHelp0); return mxText(c - kMx0, getInt(c), out); }   // the text of the control it turns
        if (index >= kMx0) return mxText(index - kMx0, (int)std::lround(plain), out);   // MATRIX (user 2026-12-17)
        char b[48];
        if (index == kRoot)
        {
            static const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
            const int n = (int)std::lround(plain);
            std::snprintf(b, sizeof b, "%s%d (%d)", names[n % 12], n / 12 - 1, n);
            out = b; return true;
        }
        if (index == kFirstTrack || index == kVoices) { out = std::to_string((int)std::lround(plain)); return true; }
        if (index == kBottomLeft)
        {
            const int n = (int)std::lround(plain);
            if (n < 0) { out = "Auto"; return true; }
            static const char* nm[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
            std::snprintf(b, sizeof b, "%s%d (%d)", nm[n % 12], n / 12 - 1, n);
            out = b; return true;
        }
        if (index == kRowOffset) { out = std::to_string((int)std::lround(plain)) + " st"; return true; }
        if (index == kLegend1 || index == kLegend2 || index == kLightStatus || index == kConfigStatus)
        {
            std::lock_guard<std::mutex> l(linnTextMutex_);
            out = index == kLegend1 ? legend1_ : index == kLegend2 ? legend2_ : index == kLightStatus ? lightStatus_ : configStatus_;
            return true;
        }
        if (index == kSmooth)
        {
            const int ms = (int)std::lround(plain);
            out = ms <= 0 ? "Off" : std::to_string(ms) + " ms";
            return true;
        }
        if (index >= kOutCC0 && index < kOutCC0 + 8)
        {
            const int c = (int)std::lround(plain);
            out = c < 0 ? "Off" : std::to_string(c);
            return true;
        }
        if (index == kSeqStatus)
        {
            out = pageMsg_.load(std::memory_order_relaxed) ? "Memory full: not pasted" : statusText(statusCode_.load(std::memory_order_relaxed));   // user 2026-12-06
            return true;
        }
        // the SEQ page: the note knobs show "-" when nothing is selected
        if (index >= kNoteSel && index <= kNudge && index != kPage && !selAny_.load(std::memory_order_relaxed)) { out = "-"; return true; }
        if (index == kMove) { out = std::to_string((int)std::lround(plain)); return true; }
        if (index == kProb) { out = std::to_string((int)std::lround(plain) * 5) + "%"; return true; }
        if (index == kNudge) { const int v = (int)std::lround(plain); out = v == 0 ? "0" : (v > 0 ? "+" : "") + std::to_string(v); return true; }
        if (index == kPage || index == kNoteSel) { out = std::to_string((int)std::lround(plain)); return true; }
        if (index == kDeg || (index >= kNoteText && index <= kMoreText))
        {
            std::lock_guard<std::mutex> l(seqTextMutex_);
            if (index == kDeg) out = keyLab_[std::max(0, std::min(127, (int)std::lround(plain)))];
            else out = seqText_[index - kNoteText];
            return true;
        }
        std::lock_guard<std::mutex> l(textMutex_);
        if (index == kStatus) { out = status_; return true; }
        if (index == kStatus2) { out = status2_; return true; }
        if (index == kScaleQS || index == kScName) { out = scaleName_; return true; }   // 0.3.0: the name in use
        if (index == kMapQS || index == kMpName) { out = mapText_.empty() ? std::string("Linear") : mapName_; return true; }
        if (index == kPrQS)
        {
            const flist::List& L = pr_;
            out = std::to_string(std::min(L.count, L.scroll + 1)) + " / " + std::to_string(L.count);
            return true;
        }
        if (index >= kScRow0 && index < kScRow0 + kScRows) { out = scRowText_[index - kScRow0]; return true; }
        if (index >= kMpRow0 && index < kMpRow0 + kMpRows) { out = mpRowText_[index - kMpRow0]; return true; }
        if (index >= kPrRow0 && index < kPrRow0 + kPrRows) { out = prRowText_[index - kPrRow0]; return true; }
        if (const int s = slotOf(index, kMin0, kRMin0); s >= 0) { out = minText_[s]; return !out.empty(); }
        if (const int s = slotOf(index, kMax0, kRMax0); s >= 0) { out = maxText_[s]; return !out.empty(); }
        if (const int si = slotOf(index, kAsName0, kRAsName0); si >= 0)
        {
            const Slot& s = slots_[(size_t)si];
            out = s.on() ? s.name : "-";
            return true;
        }
        if (index == kAsTitle) { out = "MOD " + std::to_string(asSlot_ + 1) + " TARGET"; return true; }   // as the MPC (user 2026-12-17)
        if (index == kAsText) { out = asStatus_; return true; }
        if (index == kSrText) { out = srText_; return true; }   // user 2026-12-16 (textMutex_ is held from above)
        if (index == kAsTarget)
        {
            const int v = (int)std::lround(plain);
            const bool kg = voiceType_ == "keygroup";   // textMutex_ is held from above
            if (v >= fxt::kKnobFirst) { out = vFx_.knobText(v); if (out.empty()) out = "Insert " + std::to_string(v - fxt::kKnobFirst + 1); }
            else if (v >= 128) out = voiceType_ == "plugin" ? "Plug" : "Prog";
            else if (kg) out = "KG " + std::to_string(v + 1);
            else { std::snprintf(b, sizeof b, "%c%02d", 'A' + v / 16, v % 16 + 1); out = b; }
            return true;
        }
        if (index == kAsLayer)
        {
            const int v = (int)std::lround(plain);
            const bool kg = voiceType_ == "keygroup";
            out = v <= 0 ? (kg ? "Keygroup" : "Pad") : v >= 9 ? "All Layers" : "Layer " + std::to_string(v);
            return true;
        }
        return false;
    }

    // State: the scale and mapping texts (the project keeps its tuning when files change) and the slot targets.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        // review GS-14: each lock only as long as its part needs (the save held both while it wrote up to 262144 items)
        {
        std::lock_guard<std::mutex> l(textMutex_);
        out.insert(out.end(), {'S', 'M', 'P', '1'});
        for (const std::string* s : {&scaleName_, &scaleText_, &mapName_, &mapText_}) putStr(out, *s);
        out.push_back((uint8_t)kRows);
        for (const Slot& s : slots_) { put32(out, (uint32_t)s.inst); put32(out, (uint32_t)s.id); putStr(out, s.name); }
        out.insert(out.end(), {'M', 'X', 'R', '1'});   // MATRIX row settings (user 2026-12-17)
        for (const Slot& s : slots_)
        {
            const mmx::RowCfg& c = s.c;
            out.insert(out.end(), {c.src, c.via, c.shp, (uint8_t)(c.bip ? 1 : 0)});
            for (float f : {c.amt, c.mn, c.mx, c.vamt, c.samt}) { uint32_t u; std::memcpy(&u, &f, 4); put32(out, u); }
        }
        fx_.save(out);   // the insert effects (user 2026-12-26)
        }
        // gestureSeq: the 32 sequences. Under the lock only the pointers (a sequence is never changed in place: every edit
        // makes a new one), then written without the lock; a loaded project still waiting is copied
        gs::SeqPtr snap[gs::kSeqs];
        std::vector<gs::Seq> staged;
        {
            std::lock_guard<std::mutex> l2(storeMutex_);
            if (stagePending_) staged = staged_;
            for (int q = 0; q < gs::kSeqs; ++q) snap[q] = master_[q];
        }
        out.insert(out.end(), {'G', 'S', 'Q', '1'});
        put32(out, (uint32_t)gs::kSeqs);
        for (int q = 0; q < gs::kSeqs; ++q)
            gs::saveSeq(out, q < (int)staged.size() ? staged[(size_t)q] : *snap[q]);
        if (parked_.load())   // user 2026-12-12: saved while the assign panel is open: the real Min / Max of the parked knobs
        {
            for (int j = 0; j < kParkSlots; ++j) { put32(out, (uint32_t)parkMin_[j].load()); put32(out, (uint32_t)parkMax_[j].load()); }
            out.insert(out.end(), {'P', 'R', 'K', '1'});
        }
    }

    void loadExtraState(const uint8_t* data, size_t size) override
    {
        seqBaseReq_.store(true);   // the framework has just written the saved parameters: no touches on the SEQ page
        // user 2026-12-12: a state saved while the assign panel was open ends with the real Min / Max of the parked knobs
        {
            const size_t n = 8 * (size_t)kParkSlots + 4;
            const bool has = size >= n && std::memcmp(data + size - 4, "PRK1", 4) == 0;
            for (int j = 0; has && j < kParkSlots; ++j)
            {
                size_t p = size - n + (size_t)(8 * j);
                uint32_t a = 0, b = 0;
                get32(data, size, p, a); get32(data, size, p, b);
                loadMin_[j].store(std::min((int)a, kValMax)); loadMax_[j].store(std::min((int)b, kValMax));
            }
            parkLoad_.store(has ? 1 : 2);
        }
        if (size < 4 || std::memcmp(data, "SMP1", 4) != 0) return;
        size_t pos = 4;
        std::string parts[4];
        for (std::string& p : parts) if (!getStr(data, size, pos, p)) return;
        scala::Scale sc;
        if (!scala::parseScl(parts[1], sc)) return;
        std::array<Slot, kRows> sl;
        for (int j = 0; j < kSlots; ++j) sl[(size_t)j].c.src = (uint8_t)slotSource(j);
        if (pos < size)
        {
            const int n = data[pos++];
            for (int i = 0; i < n; ++i)
            {
                Slot s;
                uint32_t a = 0, b = 0;
                if (!get32(data, size, pos, a) || !get32(data, size, pos, b) || !getStr(data, size, pos, s.name)) return;
                s.inst = (int)a; s.id = (int)b;
                if (i < kRows) { s.c = sl[(size_t)i].c; sl[(size_t)i] = s; }
            }
            if (pos + 4 <= size && std::memcmp(data + pos, "MXR1", 4) == 0)   // the row settings (user 2026-12-17)
            {
                pos += 4;
                for (int i = 0; i < n && pos + 24 <= size; ++i)
                {
                    mmx::RowCfg c;
                    c.src = std::min<uint8_t>(data[pos], kSources - 1); c.via = std::min<uint8_t>(data[pos + 1], kSources - 1);
                    c.shp = std::min<uint8_t>(data[pos + 2], mmx::kShapers - 1); c.bip = data[pos + 3] != 0;
                    pos += 4;
                    float f[5];
                    for (float& x : f) { uint32_t u = 0; get32(data, size, pos, u); std::memcpy(&x, &u, 4); }
                    auto c01 = [](float x) { return std::isfinite(x) ? std::max(0.0f, std::min(1.0f, x)) : 0.0f; };
                    c.amt = std::isfinite(f[0]) ? std::max(-1.0f, std::min(1.0f, f[0])) : 1.0f;
                    c.mn = c01(f[1]); c.mx = c01(f[2]); c.vamt = c01(f[3]); c.samt = c01(f[4]);
                    if (i < kRows) sl[(size_t)i].c = c;
                }
            }
            if (!fx_.load(data, size, pos)) fx_.clear();   // the insert effects (user 2026-12-26)
        }
        // gestureSeq: the sequences (all or nothing: broken data keeps what the plugin has)
        std::vector<gs::Seq> seqs;
        if (pos + 8 <= size && std::memcmp(data + pos, "GSQ1", 4) == 0)
        {
            pos += 4;
            uint32_t n = 0;
            if (get32(data, size, pos, n) && n == (uint32_t)gs::kSeqs)
            {
                seqs.resize(n);
                for (gs::Seq& q : seqs) if (!gs::loadSeq(data, size, pos, q)) { seqs.clear(); break; }
            }
        }
        if (!seqs.empty())
        {
            std::lock_guard<std::mutex> l(storeMutex_);
            staged_ = std::move(seqs);
            stagePending_ = true;
        }
        {
            std::lock_guard<std::mutex> l(textMutex_);
            scaleName_ = parts[0]; scaleText_ = parts[1]; mapName_ = parts[2]; mapText_ = parts[3];
            slots_ = sl;
        }
        stateLoaded_.store(true);   // 0.3.0
        dirty_.store(true);
        slotsChanged_.store(true);
    }

private:
    struct Slot   // a MATRIX row (user 2026-12-17): rows 1-24 are the slots X1 .. R2
    {
        int inst = -1, id = -1;   // paramBridge address on each voice track; -1 = none
        std::string name;
        mmx::RowCfg c;            // the row's settings (rows 1-24: MIN / MAX are the slot's Min / Max parameters)
        bool on() const { return id >= 0; }
    };
    struct Voice
    {
        bool active = false;
        int inCh = -1, key = -1, note = 0, vel = 0;
        int bend = INT_MIN, cc74 = -1, at = -1;   // last sent (INT_MIN / -1: unknown)
        uint32_t started = 0, released = 0;
    };
    struct InCh { int bend = 0, cc74 = 64, at = 0, voice = -1; };

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "gestureSeq";
        info.vendor       = "blackdingus";   // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);
        info.version      = 600;   // 0.6.0 = plugin.json (review GS-13; user 2026-12-19)
        info.isInstrument = true;
        info.numInputs    = 0;
        info.numOutputs   = 2;
        info.tailSamples  = 1;               // silent
        return info;
    }
    static constexpr char kUid[5] = "BxGs";

    static std::string id(int s) { return std::to_string(s + 1); }
    void disp(const char* idv, const char* name) { addParam(mpc::floatParam(idv, name, 0.0f, 1.0f, 0.0f, "", 2)); }
    // SEQ page display values (marker positions: 4 decimals, as scalaSeq)
    void dispF(const std::string& idv, const std::string& name, float def) { addParam(mpc::floatParam(idv.c_str(), name.c_str(), 0.0f, 1.0f, def, "", 4)); }
    // the five per-slot blocks (Min, Max, Assign, On, Name) for slots a .. b-1 (0.1.0 ids unchanged)
    void slotParams(int a, int b)
    {
        for (int s = a; s < b; ++s) addParam(mpc::intParam(("min" + id(s)).c_str(), (slotName(s) + " Min").c_str(), 0, kValMax, 0));
        for (int s = a; s < b; ++s) addParam(mpc::intParam(("max" + id(s)).c_str(), (slotName(s) + " Max").c_str(), 0, kValMax, kValMax));
        for (int s = a; s < b; ++s) addParam(mpc::boolParam(("as" + id(s)).c_str(), (slotName(s) + " Assign").c_str(), false));
        for (int s = a; s < b; ++s) addParam(mpc::choiceParam(("ason" + id(s)).c_str(), (slotName(s) + " On").c_str(), {"Off", "On"}, 0));
        for (int s = a; s < b; ++s) disp(("asname" + id(s)).c_str(), (slotName(s) + " Name").c_str());
    }
    void listParams(const char* tag, const char* name, int rows)
    {
        const std::string t = tag, n = name;
        for (int r = 0; r < rows; ++r) disp((t + "row" + id(r)).c_str(), (n + " Row " + id(r)).c_str());
        for (int r = 0; r < rows; ++r) addParam(mpc::choiceParam((t + "sel" + id(r)).c_str(), (n + " Sel " + id(r)).c_str(), {"Off", "On"}, 0));
        disp((t + "tx").c_str(), (n + " Touch X").c_str());
        disp((t + "ty").c_str(), (n + " Touch Y").c_str());
        for (int p = 0; p < kBar; ++p)
        {
            disp((t + "barx" + std::to_string(p)).c_str(), (n + " Bar X" + std::to_string(p)).c_str());
            disp((t + "bary" + std::to_string(p)).c_str(), (n + " Bar Y" + std::to_string(p)).c_str());
        }
    }

    static void put32(std::vector<uint8_t>& o, uint32_t n) { for (int b = 0; b < 4; ++b) o.push_back((uint8_t)(n >> (8 * b))); }
    static void putStr(std::vector<uint8_t>& o, const std::string& s) { put32(o, (uint32_t)s.size()); o.insert(o.end(), s.begin(), s.end()); }
    static bool get32(const uint8_t* d, size_t n, size_t& pos, uint32_t& v)
    {
        if (pos + 4 > n) return false;
        v = 0;
        for (int b = 0; b < 4; ++b) v |= (uint32_t)d[pos + (size_t)b] << (8 * b);
        pos += 4;
        return true;
    }
    static bool getStr(const uint8_t* d, size_t n, size_t& pos, std::string& s)
    {
        uint32_t len = 0;
        if (!get32(d, n, pos, len) || pos + len > n) return false;
        s.assign((const char*)d + pos, len);
        pos += len;
        return true;
    }

    // ===== audio thread =========================================================================
    const MpeTable& acquireTable()
    {
        int idx;
        do { idx = published_.load(); inUse_.store(idx); } while (published_.load() != idx);
        return tables_[idx];
    }
    static float pads(int bend) { return (bend >= 0 ? bend / 8191.0f : bend / 8192.0f) * kSlidePads; }
    int bendFor(const MpeTable& t, int v) const
    {
        const Voice& w = voices_[v];
        return bendOf(t, w.key, w.note, w.inCh >= 0 ? pads(in_[w.inCh].bend) : 0.0f);
    }
    // a free voice released longest ago; all held: the one started longest ago (user, 2026-12-01).
    // gestureSeq (user 2026-12-06, live wins): a live note steals a loop voice first; a loop note never steals (-1).
    int pickVoice(int count, bool live) const
    {
        int best = -1, oldest = 0, oldestLoop = -1;
        for (int v = 0; v < count; ++v)
        {
            const Voice& w = voices_[v];
            if (!w.active) { if (best < 0 || w.released < voices_[best].released) best = v; continue; }
            if (w.started < voices_[oldest].started) oldest = v;
            if (w.inCh >= 16 && (oldestLoop < 0 || w.started < voices_[oldestLoop].started)) oldestLoop = v;
        }
        if (best >= 0) return best;
        if (!live) return -1;
        return oldestLoop >= 0 ? oldestLoop : oldest;
    }
    // slot: an input channel (0-15) or a loop slot (16 + s)
    void noteOn(const MpeTable& t, int slot, int key, int vel, bool live)
    {
        if (in_[slot].voice >= 0) releaseVoice(in_[slot].voice);
        const int note = t.note[key];
        if (note < 0) return;
        const int v = pickVoice(count_, live);
        if (v < 0) return;                         // a loop note with no free voice is dropped
        if (voices_[v].active) releaseVoice(v);   // steal
        Voice& w = voices_[v];
        w.active = true; w.inCh = slot; w.key = key; w.note = note; w.vel = vel; w.started = ++clock_;
        in_[slot].voice = v;
        const InCh& c = in_[slot];
        sendBend(v, bendFor(t, v));
        sendCC74(v, c.cc74);
        sendAt(v, c.at);
        srcX_[v].store(std::max(0.0f, std::min(1.0f, (pads(c.bend) + kSlidePads) / (2 * kSlidePads))), std::memory_order_relaxed);
        srcY_[v].store(c.cc74 / 127.0f, std::memory_order_relaxed);
        srcZ_[v].store(c.at / 127.0f, std::memory_order_relaxed);
        srcV_[v].store(vel / 127.0f, std::memory_order_relaxed);   // MATRIX sources Velocity and Note (user 2026-12-17)
        srcN_[v].store(key / 127.0f, std::memory_order_relaxed);
        srcSeen_[v].store(true, std::memory_order_relaxed);
        lastVoice_.store(v, std::memory_order_release);
        int ov = (int)std::lround(vel * velScale_);
        ov = ov < 1 ? 1 : (ov > 127 ? 127 : ov);
        outMsg((uint8_t)(0x90 | v), (uint8_t)note, (uint8_t)ov);
    }
    bool chanBend(const MpeTable& t, int slot, int bend)
    {
        in_[slot].bend = bend;
        const int v = in_[slot].voice;
        if (v < 0) return false;
        sendBend(v, bendFor(t, v));
        srcX_[v].store(std::max(0.0f, std::min(1.0f, (pads(bend) + kSlidePads) / (2 * kSlidePads))), std::memory_order_relaxed);
        return true;
    }
    bool chanAt(int slot, int val)
    {
        in_[slot].at = val;
        const int v = in_[slot].voice;
        if (v < 0) return false;
        sendAt(v, val);
        srcZ_[v].store(val / 127.0f, std::memory_order_relaxed);
        return true;
    }
    bool chanCC74(int slot, int val)
    {
        in_[slot].cc74 = val;
        const int v = in_[slot].voice;
        if (v < 0) return false;
        sendCC74(v, val);
        srcY_[v].store(val / 127.0f, std::memory_order_relaxed);
        return true;
    }
    // a fader value (live or from a lane): to every voice channel, as F1 CC .. F8 CC (-1 = Off)
    void applyFader(int f, int val)
    {
        const int out = getInt(kOutCC0 + f);
        if (out >= 0) for (int v = 0; v < count_; ++v) outMsg((uint8_t)(0xB0 | v), (uint8_t)out, (uint8_t)val);
        fader_[f].store(val / 127.0f, std::memory_order_relaxed);
        faderSeen_[f].store(true, std::memory_order_relaxed);
    }

    // lifted: vel is the real release velocity of a finger (not a stolen or stopped note), so it can also go out as CC 119
    void releaseVoice(int v, int vel = 0, bool lifted = false)
    {
        Voice& w = voices_[v];
        if (!w.active) return;
        if (lifted && getInt(kRelCC)) outMsg((uint8_t)(0xB0 | v), kRelCCNumber, (uint8_t)vel);
        outMsg((uint8_t)(0x80 | v), (uint8_t)w.note, (uint8_t)vel);
        w.active = false;
        w.released = ++clock_;
        if (w.inCh >= 0 && in_[w.inCh].voice == v) in_[w.inCh].voice = -1;
        w.inCh = -1;
    }
    void sendBend(int v, int bend)
    {
        if (bend == voices_[v].bend) return;
        const int x = bend + 8192;
        outMsg((uint8_t)(0xE0 | v), (uint8_t)(x & 0x7F), (uint8_t)(x >> 7));
        voices_[v].bend = bend;
    }
    void sendCC74(int v, int val)
    {
        if (val == voices_[v].cc74) return;
        outMsg((uint8_t)(0xB0 | v), 74, (uint8_t)val);
        voices_[v].cc74 = val;
    }
    void sendAt(int v, int val)
    {
        if (val == voices_[v].at) return;
        outMsg((uint8_t)(0xD0 | v), (uint8_t)val, 0);
        voices_[v].at = val;
    }

    // ===== the recorder (audio thread) ==========================================================
    // Position: U = (song position - anchor) / step size, in steps (as scalaSeq: a jump puts the anchor back to 0,
    // REC start and a sequence note set it). The loop position is U - pass * length. REC keeps its own running
    // counter (recPos_), so it records through an MPC loop or a locate (user 2026-12-06).
    const StoreSlot& acquireStore()
    {
        int idx;
        do { idx = stPub_.load(); stUse_.store(idx); } while (stPub_.load() != idx);
        return stSlots_[idx];
    }
    double ppqAt(int i) const { return base_ + i * qps_; }
    double uAt(int i) const { return (ppqAt(i) - anchorQ_) / stepQ_; }
    double lpAt(int i) const { return len_ > 0 ? uAt(i) - (double)passIdx_ * len_ : 0.0; }
    double recPosAt(int i) const { return recPos_ + i * dU_; }
    int seqParam() const { return std::max(0, std::min(gs::kSeqs - 1, getInt(kSequence) - 1)); }
    uint32_t rng() { uint32_t x = rngState_; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return rngState_ = x; }

    // a button or knob value written by the audio thread (the control thread reports it to the host)
    void echoA(int i, float plain)
    {
        const float n = param(i).toNormalised(plain);
        if (getNormalised(i) != n) setNormalised(i, n);
        btnSeen_[i - kSequence] = n;
        notify_[i].store(true, std::memory_order_release);
    }
    bool pressed(int i)
    {
        const float v = getNormalised(i);
        if (v == btnSeen_[i - kSequence]) return false;
        btnSeen_[i - kSequence] = v;
        return true;
    }
    void initButtons()
    {
        btnInit_ = true;
        for (int i = kSequence; i <= kUndo; ++i) btnSeen_[i - kSequence] = getNormalised(i);
        eng_ = pendSeq_ = seqParam();
        playOn_ = getBool(kPlay);
        armed_ = 0;
        for (int i : {(int)kRec, (int)kDub, (int)kStop, (int)kUndo}) if (getNormalised(i) != 0.0f) echoA(i, 0);
    }

    // the playing sequence: a new version (a merge, UNDO, a Steps change) or a new length
    void syncSeq()
    {
        const gs::Seq* S = store_->seq[eng_].get();
        if (pendTake_ && S->take >= pendTake_) { pendTake_ = 0; pendLen_ = 0; }
        silent_ = pendTake_ != 0;
        curEmpty_ = S->empty() && !silent_;
        const int len = recMode_ == gs::kRec ? 0 : (pendTake_ ? pendLen_ : S->steps);
        const bool newVer = S->uid != curUid_;
        curSeq_ = S;
        curUid_ = S->uid;
        if (len != len_)
        {
            len_ = len;
            if (playing_ && wasPlaying_) reposition(0, false);
            lastGen_ = S->gen;
        }
        else if (newVer)
        {
            if (playing_ && wasPlaying_ && len_ > 0) resync(lpAt(0), true);
            lastGen_ = S->gen;
        }
    }
    // the cursors at loop position lp. catchUp: notes of a new merge that should have started less than 50 ms ago
    // start now (the control thread merges a DUB pass just after the loop end).
    void resync(double lp, bool catchUp)
    {
        const gs::Seq* S = curSeq_;
        if (lp > 1e-9) afterWrap_ = false;   // a new position (not the loop start): the range starts there
        if (catchUp && playOn_ && !silent_)
        {
            const double win = 0.05 * bpm_ / 60.0 / stepQ_;
            for (const gs::Note& n : S->notes)
                if (n.gen > lastGen_ && (double)n.start < lp && (double)n.start >= lp - win) startLoopNote(S, n);
        }
        noteCur_ = (size_t)(std::lower_bound(S->notes.begin(), S->notes.end(), lp,
                       [](const gs::Note& n, double p) { return (double)n.start < p; }) - S->notes.begin());
        fadCur_ = (size_t)(std::lower_bound(S->fad.begin(), S->fad.end(), lp,
                       [](const gs::FaderEv& e, double p) { return (double)e.t < p; }) - S->fad.begin());
        lastGen_ = S->gen;
    }
    // the loop position changes (a jump, a Rate or length change). DUB: held notes are cut and go on as new notes.
    void reposition(int s, bool anchorZero)
    {
        const bool dub = recMode_ == gs::kDub;
        if (dub) closeSeg(false, lastLp_, false);
        if (anchorZero) { anchorQ_ = 0; jumped_ = true; }
        releaseLoop();
        passIdx_ = len_ > 0 ? (int64_t)std::floor(uAt(s) / len_) : 0;
        if (len_ > 0) resync(lpAt(s), false);
        if (dub) openSeg(gs::kDub, lpAt(s), true);
    }
    void transportStarted(bool ignoreJumps)
    {
        if (ignoreJumps) { anchorQ_ = ppqAt(0); jumped_ = true; reposition(0, false); }   // Ignore: step 1 at every Play
        else reposition(0, true);
        if (armed_ == gs::kRec) startRec(0);
        else if (armed_ == gs::kDub && len_ > 0 && lpAt(0) < 1e-3) startDub(0, false);
    }
    void transportStopped()
    {
        if (recMode_) punchOut(0);   // user 2026-12-06: the MPC's Stop punches out and keeps the take
        releaseLoop();
    }

    void setPlay(bool on)
    {
        if (getBool(kPlay) != on) echoA(kPlay, on ? 1.0f : 0.0f);
        if (on == playOn_) return;
        playOn_ = on;
        if (!on) releaseLoop();
        else if (playing_ && len_ > 0) resync(lpAt(0), false);
    }
    void buttons()
    {
        if (pressed(kSequence))
        {
            const int q = seqParam();
            pendSeq_ = q;
            pendBarQ_ = nextBarQ();
            if (!playing_) switchSeq(q, 0, false);
            else if (recMode_ == gs::kRec) punchOut(0);   // the switch waits for the bar line (DUB: punched out there)
        }
        if (pressed(kPlay)) setPlay(getBool(kPlay));
        if (pressed(kStop))
        {
            if (recMode_) punchOut(0);
            armed_ = 0; stickyStatus_ = 0;
            echoA(kStop, 0); echoA(kRec, 0); echoA(kDub, 0);
            setPlay(false);
        }
        if (pressed(kRec)) pressRec();
        if (pressed(kDub)) pressDub();
        if (pressed(kUndo))
        {
            echoA(kUndo, 0);
            if (recMode_) discardTake(0);   // user 2026-12-06: UNDO while recording discards the take
            else undoReq_.fetch_add(1, std::memory_order_release);
        }
    }
    void pressRec()
    {
        stickyStatus_ = 0;
        if (recMode_ == gs::kRec) { punchOut(0); return; }
        if (armed_ == gs::kRec) { armed_ = 0; echoA(kRec, 0); return; }
        if (playing_) { setPlay(true); startRec(0); takeHeld(0.0); return; }   // user 2026-12-06: at once (DUB punches out first), held notes in
        armed_ = gs::kRec;
        echoA(kRec, 1); echoA(kDub, 0);
        setPlay(true);
    }
    void pressDub()
    {
        stickyStatus_ = 0;
        if (recMode_ == gs::kDub) { punchOut(0); return; }
        if (armed_ == gs::kDub) { armed_ = 0; echoA(kDub, 0); return; }
        setPlay(true);
        if (recMode_ == gs::kRec) { punchOut(0); startDub(0, true); echoA(kRec, 0); return; }   // REC -> DUB at once
        if (playing_ && len_ > 0) { startDub(0, false); takeHeld(lpAt(0)); return; }   // user 2026-12-06: at once
        armed_ = gs::kDub;
        echoA(kDub, 1); echoA(kRec, 0);
    }
    int statusNow() const
    {
        if (stickyStatus_) return stickyStatus_;
        if (!playing_ && armed_ == gs::kRec) return 3;
        if (!playing_ && armed_ == gs::kDub) return 4;
        return 0;
    }

    // Samples [a, b) of this block while the MPC plays: the loop, its end, REC's maximum length, an armed REC start.
    void advance(int a, int b)
    {
        enum { kNone, kWrap, kMaxLen, kRecGo, kBar };
        while (a < b)
        {
            const double ua = uAt(a), ub = uAt(b);
            int cut = b, what = kNone;
            if (len_ > 0)
            {
                const double wrapU = (double)(passIdx_ + 1) * len_;
                if (ub >= wrapU)
                {
                    const int s = std::max(a, a + (int)std::ceil((wrapU - ua) / dU_ - 1e-9));
                    if (s < cut) { cut = s; what = kWrap; }
                }
            }
            if (recMode_ == gs::kRec)
            {
                const double need = gs::kMaxSteps - recPosAt(a);
                const int s = need <= 0 ? a : a + (int)std::ceil(need / dU_ - 1e-9);
                if (s < cut) { cut = s; what = kMaxLen; }
            }
            if (pendSeq_ != eng_)   // user 2026-12-15: the Bit knob / a bit button: the new bit starts at the bar line
            {                       // pendBarQ_ (fixed at the turn: a loop end on the same sample does not move it)
                const double pa = ppqAt(a);
                const int s = std::max(a, a + (int)std::ceil((pendBarQ_ - pa) / qps_ - 1e-9));
                if (s < cut) { cut = s; what = kBar; }
            }
            if (armed_ == gs::kRec && curEmpty_)   // REC into an empty sequence starts at the next step
            {
                const double g = std::ceil(ua - 1e-9);
                const int s = std::max(a, a + (int)std::ceil((g - ua) / dU_ - 1e-9));
                if (s < cut) { cut = s; what = kRecGo; }
            }
            if (len_ > 0 && recMode_ != gs::kRec)
            {
                // just after a wrap the range starts at 0: the wrap sample lies a fraction past it, and a note at
                // step 1 (start 0) must still play
                const double la = afterWrap_ ? 0.0 : ua - (double)passIdx_ * len_;
                const double lb = std::min((double)len_, what == kWrap ? (double)len_ : uAt(cut) - (double)passIdx_ * len_);
                if (lb > la) { playRange(la, lb); afterWrap_ = false; }
            }
            a = cut;
            if (what == kWrap) { ++passIdx_; atWrap(a); }
            else if (what == kMaxLen) { stickyStatus_ = 2; punchOut(a); }
            else if (what == kRecGo) startRec(a);
            else if (what == kBar) barSwitch(a);
        }
    }
    // user 2026-12-15: the bit switch at the bar line: REC / DUB punch out (the take stays in the old bit), the new
    // bit starts at step 1 there, and an armed REC / DUB starts with it
    void barSwitch(int s)
    {
        if (recMode_) punchOut(s);
        switchSeq(pendSeq_, s, true);
        afterWrap_ = true;
        if (armed_ == gs::kRec && !curEmpty_) startRec(s);
        else if (armed_ == gs::kDub) startDub(s, false);
    }
    // the loop between positions la and lb (steps)
    void playRange(double la, double lb)
    {
        const gs::Seq* S = curSeq_;
        const bool audible = playOn_ && !silent_;
        const std::vector<gs::Note>& N = S->notes;
        while (noteCur_ < N.size() && (double)N[noteCur_].start < lb)
        {
            const gs::Note& x = N[noteCur_++];
            if (audible && (double)x.start >= la - 1e-9) startLoopNote(S, x);
        }
        const std::vector<gs::FaderEv>& F = S->fad;
        while (fadCur_ < F.size() && (double)F[fadCur_].t < lb)
        {
            const gs::FaderEv& e = F[fadCur_++];
            const bool latched = recMode_ == gs::kDub && ((latchMask_ >> e.f) & 1);
            if (audible && !liveMute_[e.f] && !latched) { applyFader(e.f, e.val); sent_ = true; }
        }
        for (int s = 0; s < kLoopSlots; ++s) if (loop_[s].on) loopEvents(s, lb);
        lastLp_ = lb;
    }
    void atWrap(int s)
    {
        afterWrap_ = true;
        releaseLoop();   // user 2026-12-06: every sounding loop note ends at the loop end
        for (bool& m : liveMute_) m = false;
        noteCur_ = 0; fadCur_ = 0;
        lastLp_ = 0;
        if (recMode_ == gs::kDub) { closeSeg(false, (double)len_, false); openSeg(gs::kDub, 0.0, true); }   // (the bit switch: barSwitch)
        if (armed_ == gs::kRec && !curEmpty_) startRec(s);
        else if (armed_ == gs::kDub) startDub(s, false);
    }
    // atStart: the sequence starts at sample s (a sequence note); otherwise it follows the song grid (as scalaSeq)
    void switchSeq(int q, int s, bool atStart)
    {
        releaseLoop();
        eng_ = q;
        const gs::Seq* S = store_->seq[q].get();
        curSeq_ = S; curUid_ = S->uid;
        pendTake_ = 0; pendLen_ = 0; silent_ = false;
        curEmpty_ = S->empty();
        len_ = S->steps;
        if (atStart) anchorQ_ = ppqAt(s);
        passIdx_ = (int64_t)std::floor(uAt(s) / len_);
        resync(lpAt(s), false);
    }
    void seqNote(int q, int s)
    {
        if (q < 0 || q >= gs::kSeqs) return;
        if (recMode_) punchOut(s);   // user 2026-12-06: punch out first, the take stays in the old sequence
        pendSeq_ = q;
        echoA(kSequence, (float)(q + 1));
        if (playing_) switchSeq(q, s, true); else switchSeq(q, 0, false);
    }

    // ---- loop notes ----
    void startLoopNote(const gs::Seq* S, const gs::Note& n)
    {
        if (n.prob < 100 && (int)(rng() % 100u) >= n.prob) return;   // PROB: rolled on every pass
        int s = -1;
        for (int i = 0; i < kLoopSlots; ++i) if (!loop_[i].on) { s = i; break; }
        if (s < 0) return;
        LoopNote& L = loop_[s];
        L.on = true; L.seq = S; L.n = n; L.k = 0;
        InCh& c = in_[16 + s];
        c = InCh();
        c.bend = n.bend; c.cc74 = n.cc74; c.at = n.at;
        noteOn(*curT_, 16 + s, n.key, n.vel, false);
        sent_ = true;
    }
    void loopEvents(int s, double lb)
    {
        LoopNote& L = loop_[s];
        const gs::Ev* ev = L.seq->evs.data() + L.n.ev0;
        const int slot = 16 + s;
        while (L.k < L.n.evN && (double)L.n.start + ev[L.k].dt < lb)
        {
            const gs::Ev& e = ev[L.k++];
            if (e.st == 0xE0) chanBend(*curT_, slot, (e.d1 | (e.d2 << 7)) - 8192);
            else if (e.st == 0xD0) chanAt(slot, e.d1);
            else chanCC74(slot, e.d2);
            sent_ = true;
        }
        if ((double)L.n.start + L.n.len < lb) endLoopNote(s, L.n.lift);
    }
    void endLoopNote(int s, int lift, bool lifted = true)      // lifted: at its own end, not stopped
    {
        const int v = in_[16 + s].voice;
        if (v >= 0)
        {
            if (getInt(kInput) == 0)
            {
                srcR_[v].store(lift / 127.0f, std::memory_order_relaxed);
                srcRSeen_[v].store(true, std::memory_order_release); lastLift_.store(v, std::memory_order_release);
            }
            releaseVoice(v, lift, lifted && getInt(kInput) == 0);
        }
        loop_[s].on = false;
        loop_[s].seq = nullptr;
        in_[16 + s] = InCh();
        sent_ = true;
    }
    void releaseLoop() { for (int s = 0; s < kLoopSlots; ++s) if (loop_[s].on) endLoopNote(s, 0, false); }
    // the SEQ page's preview (user 2026-12-06): the touched note plays once with its whole gesture, on a free voice
    // (as a loop note: a live note may take its voice). Its time runs at the Rate also while the MPC is stopped.
    const PrevSlot& acquirePrev()
    {
        int idx;
        do { idx = prevPub_.load(); prevUse_.store(idx); } while (prevPub_.load() != idx);
        return prevSlots_[idx];
    }
    void endPreview()
    {
        const int v = in_[kPrevIn].voice;
        if (v >= 0) releaseVoice(v, prevLift_, getInt(kInput) == 0);
        in_[kPrevIn] = InCh();
        prevOn_ = false;
        sent_ = true;
    }
    void previewPass()
    {
        const PrevSlot& P = acquirePrev();
        if (P.count != prevSeen_)
        {
            prevSeen_ = P.count;
            if (prevOn_) endPreview();
            prevP_ = &P; prevLift_ = P.n.lift; prevPos_ = 0; prevK_ = 0; prevOn_ = true;
            InCh& c = in_[kPrevIn];
            c = InCh();
            c.bend = P.n.bend; c.cc74 = P.n.cc74; c.at = P.n.at;
            noteOn(*curT_, kPrevIn, P.n.key, P.n.vel, false);
            sent_ = true;
        }
        if (!prevOn_) return;
        prevPos_ += frames_ * dU_;
        const PrevSlot& Q = *prevP_;
        while (prevK_ < Q.evs.size() && Q.evs[prevK_].dt < prevPos_)
        {
            const gs::Ev& e = Q.evs[prevK_++];
            if (e.st == 0xE0) chanBend(*curT_, kPrevIn, (e.d1 | (e.d2 << 7)) - 8192);
            else if (e.st == 0xD0) chanAt(kPrevIn, e.d1);
            else chanCC74(kPrevIn, e.d2);
            sent_ = true;
        }
        if (Q.n.len < prevPos_ || in_[kPrevIn].voice < 0) endPreview();
    }

    // ---- recording ----
    void startRec(int s)
    {
        if (recMode_ == gs::kDub) punchOut(s);
        releaseLoop();
        armed_ = 0; recMode_ = gs::kRec; ++takeId_;
        anchorQ_ = ppqAt(s);         // the REC start is the loop start
        jumped_ = false;
        recPos_ = -s * dU_;          // recPosAt(s) = 0
        pendTake_ = takeId_; pendLen_ = 0; silent_ = true; len_ = 0; passIdx_ = 0;
        openSeg(gs::kRec, 0.0, false);
        stickyStatus_ = 0;
        echoA(kRec, 1);
    }
    void startDub(int s, bool cont)
    {
        recMode_ = gs::kDub; armed_ = 0; ++takeId_;
        latchMask_ = 0;
        openSeg(gs::kDub, lpAt(s), cont);
        stickyStatus_ = 0;
        echoA(kDub, 1);
    }
    // REC / DUB at once: the live notes held at the press go into the take from that point (user 2026-12-06)
    void takeHeld(double pos)
    {
        for (int c = 0; c < 16; ++c)
        {
            const int v = in_[c].voice;
            if (v >= 0 && voices_[v].active && voices_[v].inCh == c && openTake_[c] < 0) newTakeNote(c, voices_[v].key, voices_[v].vel, pos, false);
        }
    }
    // ends REC / DUB and keeps the take. REC: the length = the take rounded up to whole steps (1-1024).
    // BEG TRIM (REC only): the take starts at its first note; the length is the rest, rounded up to whole steps, and
    // the loop goes on from the same point.
    void punchOut(int s, double dubEnd = -1.0)
    {
        if (recMode_ == gs::kRec)
        {
            double rp = std::max(0.0, std::min((double)gs::kMaxSteps, recPosAt(s)));
            if (getInt(kBegTrim) == 1 && segOpen_ && tn_ > seg_.n0)
            {
                double o = rp;
                for (uint32_t k = seg_.n0; k < tn_; ++k)
                {
                    const gs::TNote& n = tNotes_[k];
                    o = std::min(o, n.snap ? (double)std::round(n.start) : (double)n.start);
                }
                if (o > 0)
                {
                    const float f = (float)o;
                    for (uint32_t k = seg_.n0; k < tn_; ++k)
                    {
                        gs::TNote& n = tNotes_[k];
                        n.start = std::max(0.0f, n.start - f);
                        n.end = std::max(n.start, n.end - f);
                    }
                    for (uint32_t k = seg_.e0; k < te_; ++k) tEvs_[k].t = std::max(0.0f, tEvs_[k].t - f);
                    for (uint32_t k = seg_.f0; k < tf_; ++k) tFads_[k].t -= f;   // fader moves before the first note: cut
                    rp -= o;
                }
            }
            const int L = std::max(1, std::min(gs::kMaxSteps, (int)std::ceil(rp - 1e-6)));
            seg_.len = (float)L;
            closeSeg(true, rp, false);
            recMode_ = 0;
            pendLen_ = L; len_ = L;
            if (!jumped_) anchorQ_ = ppqAt(s) - rp * stepQ_;   // the loop goes on from the punch-out position
            passIdx_ = (int64_t)std::floor(uAt(s) / L);
            resync(lpAt(s), false);
            echoA(kRec, 0);
        }
        else if (recMode_ == gs::kDub)
        {
            const double end = dubEnd >= 0 ? dubEnd : (playing_ ? lpAt(s) : lastLp_);
            closeSeg(true, std::max(segStart_, std::min((double)len_, end)), false);
            recMode_ = 0;
            echoA(kDub, 0);
        }
        latchMask_ = 0;
    }
    void discardTake(int s)
    {
        if (!recMode_) return;
        const bool rec = recMode_ == gs::kRec;
        closeSeg(true, rec ? recPosAt(s) : lastLp_, true);
        recMode_ = 0; latchMask_ = 0;
        if (rec)
        {
            pendTake_ = 0; pendLen_ = 0; silent_ = false;
            len_ = curSeq_ ? curSeq_->steps : gs::kDefSteps;
            if (playing_) { passIdx_ = (int64_t)std::floor(uAt(s) / len_); resync(lpAt(s), false); }
        }
        echoA(kRec, 0); echoA(kDub, 0);
    }
    // review GS-4: the take buffers are two-region rings. A segment's items are contiguous; the closed segments still
    // waiting for the control thread hold their ranges. takeLimit: where the open segment (from start) must stop, the
    // start of the first waiting range above it (the buffer end if none). It grows as the control thread merges.
    // (Before, the buffers started again only when nothing waited, which never happens during DUB.)
    static void segRange(const gs::Segment& g, int a, uint32_t& st, uint32_t& n)
    {
        if (a == 0) { st = g.n0; n = g.nN; } else if (a == 1) { st = g.e0; n = g.eN; } else { st = g.f0; n = g.fN; }
    }
    uint32_t takeLimit(int a, uint32_t start) const
    {
        uint32_t lim = a == 0 ? gs::kTakeNotes : a == 1 ? gs::kTakeEvs : gs::kTakeFads;
        const uint32_t head = segHead_.load(std::memory_order_relaxed);
        for (uint32_t i = segTail_.load(std::memory_order_acquire); i != head; ++i)
        {
            uint32_t st, n;
            segRange(segRing_[i % kSegRing], a, st, n);
            if (n > 0 && st >= start && st < lim) lim = st;
        }
        return lim;
    }
    // where the next segment starts in buffer a: after the last one, or at 0 when more room is there
    uint32_t takeStart(int a, uint32_t cur) const
    {
        const uint32_t lin = takeLimit(a, cur) - cur, wrap = takeLimit(a, 0);
        return wrap > lin ? 0 : cur;
    }
    void openSeg(int kind, double pos, bool cont)
    {
        tn_ = takeStart(0, tn_); te_ = takeStart(1, te_); tf_ = takeStart(2, tf_);   // review GS-4
        seg_ = gs::Segment();
        seg_.kind = kind; seg_.seq = eng_; seg_.take = takeId_; seg_.len = (float)len_;
        seg_.n0 = tn_; seg_.e0 = te_; seg_.f0 = tf_;
        seg_.latch = latchMask_;
        for (int f = 0; f < gs::kFaders; ++f) if ((latchMask_ >> f) & 1) seg_.latchFrom[f] = (float)pos;
        segStart_ = pos;
        segOpen_ = true;
        for (int& o : openTake_) o = -1;
        const int held = heldN_;
        heldN_ = 0;
        if (cont) for (int i = 0; i < held; ++i) newTakeNote(held_[i].ch, held_[i].key, held_[i].vel, pos, false);
    }
    void closeSeg(bool final, double endPos, bool discard)
    {
        if (!segOpen_) return;
        heldN_ = 0;
        for (int c = 0; c < 16; ++c)
        {
            const int k = openTake_[c];
            if (k < 0) continue;
            gs::TNote& n = tNotes_[(size_t)k];
            n.end = (float)std::max((double)n.start, endPos);
            n.open = 0;
            held_[heldN_++] = {c, n.key, n.vel};
            openTake_[c] = -1;
        }
        seg_.nN = tn_ - seg_.n0; seg_.eN = te_ - seg_.e0; seg_.fN = tf_ - seg_.f0;
        seg_.end = (float)endPos; seg_.final = final; seg_.discard = discard;
        if (seg_.kind == gs::kDub) seg_.len = (float)len_;
        // review GS-3: an empty DUB pass (nothing played, not the last, not discarded) is not merged: the merge copied the
        // whole bit and published it, so the audio thread rescanned every note and the SEQ page cancelled a drag
        const bool empty = seg_.nN == 0 && seg_.eN == 0 && seg_.fN == 0;
        const uint32_t h = segHead_.load(std::memory_order_relaxed);
        if (empty && seg_.kind == gs::kDub && !final && !discard) {}
        else if (h - segTail_.load(std::memory_order_acquire) < (uint32_t)kSegRing)
        {
            segRing_[h % kSegRing] = seg_;
            segHead_.store(h + 1, std::memory_order_release);
        }
        else { recorded_ -= (uint64_t)seg_.nN + seg_.eN + seg_.fN; dropStop_ = true; }   // review GS-7: a dropped segment gives its room back; recording stops next block with "Memory full" (user 2026-12-19)
        segOpen_ = false;
    }
    // where a live message at sample offset off lands in the take
    double recWhere(int off) const
    {
        if (recMode_ == gs::kRec) return std::max(segStart_, recPosAt(off));
        return std::max(segStart_, std::min(lpAt(off), (double)len_ - 1e-4));
    }
    // room for k more recorded items (D6: 256k shared); none: recording stops (punch-out, the take is kept)
    bool room(uint32_t k, bool phys)
    {
        const uint64_t pending = recorded_ - consumed_.load(std::memory_order_acquire);
        if (phys && (uint64_t)storeUsed_.load(std::memory_order_relaxed) + pending + k <= gs::kPool) return true;
        stickyStatus_ = 1;
        punchOut(curOff_);
        return false;
    }
    void newTakeNote(int ch, int key, int vel, double p, bool snap)
    {
        if (!room(1, tn_ < takeLimit(0, seg_.n0))) return;
        gs::TNote& n = tNotes_[tn_];
        n = gs::TNote();
        n.start = n.end = (float)p;
        n.ch = (uint8_t)ch; n.key = (uint8_t)key; n.vel = (uint8_t)vel;
        n.cc74 = (uint8_t)in_[ch].cc74; n.at = (uint8_t)in_[ch].at; n.bend = (int16_t)in_[ch].bend;
        n.snap = snap ? 1 : 0; n.open = 1;
        openTake_[ch] = (int)tn_++;
        ++recorded_;
    }
    void recNoteOn(int ch, int key, int vel, int off)
    {
        if (!recMode_) return;
        const double p = recWhere(off);
        if (openTake_[ch] >= 0) { gs::TNote& o = tNotes_[(size_t)openTake_[ch]]; o.end = (float)p; o.open = 0; openTake_[ch] = -1; }
        newTakeNote(ch, key, vel, p, getInt(kSnap) == 1);
    }
    void recNoteOff(int ch, int key, int lift, int off)
    {
        if (!recMode_) return;
        const int k = openTake_[ch];
        if (k < 0 || tNotes_[(size_t)k].key != key) return;
        gs::TNote& n = tNotes_[(size_t)k];
        n.end = (float)recWhere(off); n.lift = (uint8_t)lift; n.open = 0;
        openTake_[ch] = -1;
    }
    void recEv(int ch, uint8_t st, uint8_t d1, uint8_t d2, int off)
    {
        if (!recMode_ || openTake_[ch] < 0) return;
        if (!room(1, te_ < takeLimit(1, seg_.e0))) return;
        gs::TEv& e = tEvs_[te_++];
        e.t = (float)recWhere(off); e.note = (uint32_t)openTake_[ch]; e.st = st; e.d1 = d1; e.d2 = d2;
        ++recorded_;
    }
    void recFader(int f, int val, int off)
    {
        if (!recMode_) return;
        if (!room(1, tf_ < takeLimit(2, seg_.f0))) return;
        const double p = recWhere(off);
        gs::TFad& e = tFads_[tf_++];
        e.t = (float)p; e.f = (uint8_t)f; e.val = (uint8_t)val;
        ++recorded_;
        if (recMode_ == gs::kDub && !((latchMask_ >> f) & 1))   // user 2026-12-06: replace from the first move
        {
            latchMask_ |= (uint8_t)(1 << f);
            seg_.latch |= (uint8_t)(1 << f);
            seg_.latchFrom[f] = (float)p;
        }
    }

    // ===== the store (control thread) ===========================================================
    // The control thread owns the sequences (master_). Each change makes a new Seq, puts it into a store slot that the
    // audio thread does not use, and publishes it. A replaced Seq is freed only when no loop note still reads it.
    void publish()
    {
        const int pub = stPub_.load(), use = stUse_.load();
        int w = 0;
        while (w == pub || w == use) ++w;
        StoreSlot& sl = stSlots_[w];
        uint32_t used = 0;
        for (int q = 0; q < gs::kSeqs; ++q)
        {
            if (sl.seq[q] != master_[q]) { retired_.push_back(sl.seq[q]); sl.seq[q] = master_[q]; }
            used += master_[q]->used();
        }
        stPub_.store(w);
        storeUsed_.store(used, std::memory_order_relaxed);
        trimUndo(used);
    }
    // review GS-6 (user 2026-12-19): the UNDO copies count too: while the bits and the UNDO copies (each copy once, not
    // a current bit) do not fit the pool, the oldest UNDO step goes. Recording and edits check the bits only, so UNDO
    // never blocks them.
    uint32_t undoUsed_ = 0;
    void trimUndo(uint32_t used)
    {
        for (;;)
        {
            uint32_t u = 0;
            for (size_t k = 0; k < undo_.size(); ++k)
            {
                const gs::Seq* x = undo_[k].get();
                bool counted = false;
                for (int q = 0; q < gs::kSeqs && !counted; ++q) counted = master_[q].get() == x;
                for (size_t j = 0; j < k && !counted; ++j) counted = undo_[j].get() == x;
                if (!counted && x) u += x->used();
            }
            undoUsed_ = u;
            if ((uint64_t)used + u <= gs::kPool || undo_.empty()) return;
            undo_.erase(undo_.begin());
        }
    }
    void mergeSegment(const gs::Segment& g)
    {
        const int q = std::max(0, std::min(gs::kSeqs - 1, g.seq));
        if (g.take != preTakeId_) { preTakeId_ = g.take; preTake_ = master_[q]; }
        if (g.discard)
        {
            if (preTake_ && master_[q] != preTake_) { master_[q] = preTake_; publish(); stepsEchoReq_ = q == edSeq_; }
            return;
        }
        std::shared_ptr<gs::Seq> s;
        if (g.kind == gs::kRec)
        {
            s = std::make_shared<gs::Seq>();
            s->steps = std::max(1, std::min(gs::kMaxSteps, (int)std::lround(g.len)));
        }
        else s = std::make_shared<gs::Seq>(*master_[q]);
        gs::addSegment(*s, g, tNotes_.get(), tEvs_.get(), tFads_.get(), ++genCounter_);
        giveIds(*s);
        s->uid = ++uidCounter_;
        master_[q] = s;
        publish();
        if (g.final && q == edSeq_)   // one UNDO step per take (user 2026-12-06: 8 steps)
        {
            undo_.push_back(preTake_);
            if (undo_.size() > 8) undo_.erase(undo_.begin());
        }
        if (g.kind == gs::kRec && q == edSeq_) stepsEchoReq_ = true;
    }
    void storePass()
    {
        bool loaded = false;
        {
            std::lock_guard<std::mutex> l(storeMutex_);
            if (stagePending_)   // a loaded project
            {
                stagePending_ = false;
                loaded = true;
                for (int q = 0; q < gs::kSeqs && q < (int)staged_.size(); ++q)
                {
                    auto p = std::make_shared<gs::Seq>(std::move(staged_[(size_t)q]));
                    giveIds(*p);
                    p->uid = ++uidCounter_;
                    master_[q] = p;
                }
                staged_.clear();
                undo_.clear(); preTake_.reset(); preTakeId_ = 0;
                publish();
                stepsEchoReq_ = true;
                seqBaseReq_.store(true);   // the loaded knob and button values are no touches (seqPagePass runs next)
            }
            uint32_t tail = segTail_.load(std::memory_order_relaxed);
            const uint32_t head = segHead_.load(std::memory_order_acquire);
            while (tail != head)
            {
                const gs::Segment& g = segRing_[tail % kSegRing];
                mergeSegment(g);
                consumed_.fetch_add((uint64_t)g.nN + g.eN + g.fN, std::memory_order_release);
                segTail_.store(++tail, std::memory_order_release);
            }
            const int u = undoReq_.load(std::memory_order_acquire);
            while (undoSeen_ != u)
            {
                ++undoSeen_;
                if (undo_.empty()) continue;
                master_[edSeq_] = undo_.back();
                undo_.pop_back();
                publish();
                stepsEchoReq_ = true;
            }
            retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [this](const gs::SeqPtr& p) {
                for (const auto& h : hz_) if (h.load() == p.get()) return false;
                return true; }), retired_.end());
        }
        if (changed(kSequence))   // the edited sequence: its UNDO history is dropped (as scalaSeq)
        {
            edSeq_ = std::max(0, std::min(gs::kSeqs - 1, getInt(kSequence) - 1));
            edSeqA_.store(edSeq_, std::memory_order_relaxed);
            std::lock_guard<std::mutex> l(storeMutex_);
            undo_.clear();
            stepsEchoReq_ = true;
        }
        // the Steps knob sets the edited sequence's length; not on the first pass or a load (the sequence's own
        // length wins over the knob's value there, and is echoed below)
        const bool stepsMoved = changed(kSteps);
        if (stepsMoved && !loaded && storeInit_)
        {
            const int v = std::max(1, std::min(gs::kMaxSteps, getInt(kSteps)));
            std::lock_guard<std::mutex> l(storeMutex_);
            if (master_[edSeq_]->steps != v)
            {
                auto s = std::make_shared<gs::Seq>(*master_[edSeq_]);
                s->steps = v;
                s->uid = ++uidCounter_;
                master_[edSeq_] = s;
                publish();
            }
        }
        storeInit_ = true;
        if (stepsEchoReq_)
        {
            stepsEchoReq_ = false;
            int st;
            { std::lock_guard<std::mutex> l(storeMutex_); st = master_[edSeq_]->steps; }
            if (getInt(kSteps) != st) echo(kSteps, (float)st);
        }
        const int code = statusCode_.load(std::memory_order_relaxed);
        if (code != statusShown_) { statusShown_ = code; textNotify(kSeqStatus); }
    }
    static const char* statusText(int code)
    {
        switch (code)   // user 2026-12-06
        {
            case 1: return "Memory full: recording stopped";
            case 2: return "Max length: recording stopped";
            case 3: return "REC armed: starts with the MPC";
            case 4: return "DUB armed: starts with the MPC";
            case 5: return "MPC loop cut the bit";   // user 2026-12-06
            default: return "";
        }
    }

    // every message to the voices goes through here (audio thread)
    void outMsg(uint8_t a, uint8_t b, uint8_t c)
    {
        ring_.push(a, b, c);
#ifdef GESTURESEQ_TEST
        if (testOutOn_) testOut_.push_back({sampleCount_, {a, b, c}});
#endif
    }

    // ===== MIDI thread ==========================================================================
    void midiLoop()
    {
        alsa_.open(clientName_, "MIDI Out");
        while (!quit_.load())
        {
            wake_.waitMs(20);
            uint8_t m[3];
            int n = 0;
            while (ring_.pop(m))
            {
                deliver(m); ++n;
            }
            while (linnRing_.pop(m)) { deliverLinn(m); ++n; }
            if (n) alsa_.flush();
        }
        uint8_t m[3];
        while (ring_.pop(m)) deliver(m);
        for (int c = 0; c < kMaxVoices; ++c) { const uint8_t off[3] = {(uint8_t)(0xB0 | c), 123, 0}; deliver(off); }
        alsa_.flush();
        alsa_.close();
    }
    void deliverLinn(const uint8_t* m)
    {
        alsa_.sendTo(m, linnClient_.load(), 0);
#ifdef GESTURESEQ_TEST
        std::lock_guard<std::mutex> l(testMutex_);
        testLinn_.push_back({m[0], m[1], m[2]});
#endif
    }
    void deliver(const uint8_t* m)
    {
        alsa_.send(m);
#ifdef GESTURESEQ_TEST
        std::lock_guard<std::mutex> l(testMutex_);
        testLog_.push_back({m[0], m[1], m[2]});
#endif
    }

    // ===== input thread (Direct) =================================================================
    // Measured on the MPC (2026-12-05, mpeProbe): own ALSA input connected from the LinnStrument gets the same events as the
    // track input and the real release velocity. The thread waits in poll() and reads each event as soon as it arrives
    // (it polled every 1 ms before). Input Track: disconnected, sleeps.
    void inLoop()
    {
        alsa::Input in;
        char name[64];
        std::snprintf(name, sizeof name, "%s In", clientName_);
        const bool opened = in.open(name, "LinnStrument In");
        auto lastFind = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        while (!quit_.load())
        {
            if (!opened || getInt(kInput) != 0)
            {
                if (in.connectedClient() >= 0) in.disconnect();
                inConnected_.store(false);
                uint8_t m[3];
                while (opened && in.read(m)) {}
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now - lastFind >= std::chrono::milliseconds(500))
            {
                lastFind = now;
                const int client = alsa::Output::findClient("LinnStrument");
                if (client < 0) { if (in.connectedClient() >= 0) in.disconnect(); }
                else if (client != in.connectedClient()) { if (in.connectFrom(client, 0) < 0) in.disconnect(); }
                inConnected_.store(in.connectedClient() >= 0);
            }
            uint8_t m[3];
            while (in.read(m)) inRing_.push(m[0], m[1], m[2], rt::monoNs());
            in.wait(20);   // wakes as soon as the LinnStrument sends; 20 ms at most, for quit and the device search
        }
        in.close();
    }

    // ===== control thread =======================================================================
    // Measured on the MPC: each reported parameter change costs the MPC's real-time audio thread about 70 us, so a
    // burst of ~70 SEQ page changes nearly empties its audio buffer (clicks). The changes trickle out instead: every
    // control tick (10 ms) at most kMaxNotify (user: about 600 per second), round robin, so every value gets its turn.
    static constexpr int kTickMs = 10, kNotifyTicks = 1, kMaxNotify = 6;
    void ctlLoop()
    {
        int tick = 0;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(kTickMs));
            ctlTick(++tick);
        }
        if (pb_ && watching_) pb_->watch_end();
    }
    // review MPE-6 / DM-2 (user 2026-12-19: a second thread): the 100 Hz modulation goes out on its own thread, so the
    // control thread's blocking paramBridge calls (LEARN, the track and plugin lists, up to about 1 s) do not freeze it
    std::atomic<bool> resendAll_{false};   // every value goes out again (set by the control thread)
    // Direct CV (user 2026-12-28): while a row has a CV Out target (cv_.on), process() wakes this thread after every audio
    // block, and those rows go out then
    dcv::Pacer cv_;
    int64_t cvAt_ = 0;   // send thread: the last pass
    void sendLoop()
    {
        while (!quit_.load())
        {
            const bool tick = cv_.waitTick(kTickMs);
            const int64_t now = rt::monoNs();
            const float dt = cvAt_ ? (float)((double)(now - cvAt_) * 1e-6) : (float)kTickMs;
            if (!pb_ || (!tick && !cv_.on.load())) continue;
            cvAt_ = now;
            bridgePass(!tick, dt);
        }
    }
public:
    // one control step (public for the tests)
    void ctlTick(int tick)
    {
        seqBus_.tick();   // seqSwitch: the bus and this seq's time stamp
        if (dirty_.exchange(false)) rebuild();
        uiPass();
#ifdef GESTURESEQ_TEST
        if (pb_) bridgePass();   // the tests drive the sends here; otherwise sendLoop does
#endif
        if (tick % 5 == 0) { learnPass(); fetchPass(); }
        fxWatch(tick);   // insert effects: gone or back (user 2026-12-26)
        listPass();   // the PARAM list for voice 1's track, TARGET, LAYER and the search (user 2026-12-16)
        refreshTexts();
        storePass();
        seqPagePass();
        if (tick % kNotifyTicks == 0) notifyPass();
    }
private:
    // Reads nothing from disk: the texts are already in memory (picked on this thread or loaded with the project).
    void rebuild()
    {
        scala::Scale scale;
        scala::Mapping map;
        bool useKbm;
        {
            std::lock_guard<std::mutex> l(textMutex_);
            if (!scala::parseScl(scaleText_, scale)) scala::parseScl(kBuiltin12, scale);
            useKbm = !mapText_.empty() && scala::parseKbm(mapText_, map);
        }
        if (!useKbm) map = scala::linearMapping(getInt(kRoot), get(kRootTune));
        const auto curve = getInt(kCurve) == 1 ? scala::BendCurve::Opx4 : scala::BendCurve::Symmetric;
        const int pub = published_.load(), use = inUse_.load();
        int slot = 0;
        while (slot == pub || slot == use) ++slot;
        buildMpeTable(scale, map, getInt(kBendUp), getInt(kBendDown), curve, tables_[slot]);
        published_.store(slot);
        listsDirty_ = true;
        buildRows(scale, map);
    }

    // ---- display parameters (as percSeq: write only changes; report them in notifyPass) ----
    void setDisp(int i, float norm)
    {
        if (computed_[i] == norm && getNormalised(i) == norm) return;
        computed_[i] = norm;
        if (getNormalised(i) != norm) setNormalised(i, norm);
        lastSeen_[i] = norm;
        notify_[i].store(true, std::memory_order_release);
    }
    void echo(int i, float plain) { const float n = param(i).toNormalised(plain); setNormalised(i, n); lastSeen_[i] = n; notify_[i].store(true); }
    void textNotify(int i) { notify_[i].store(true, std::memory_order_release); }
    int notifyPass()
    {
        int sent = 0, i = notifyCursor_ % kNumAll;
        for (int k = 0; k < kNumAll && sent < kMaxNotify; ++k, i = (i + 1) % kNumAll)
            if (notify_[i].load(std::memory_order_relaxed) && notify_[i].exchange(false, std::memory_order_acquire))   /* review DM-14 / PS-8 / GS-8: read first, write only a set flag */ { notifyHostParameterChanged(i); ++sent; }
        notifyCursor_ = i;
        return sent;
    }
    bool changed(int i) { const float v = getNormalised(i); if (v == lastSeen_[i]) return false; lastSeen_[i] = v; return true; }

    // ---- the lists and buttons ----
    void uiPass()
    {
        // SCALE / MAPPING / PARAM: touches and Q-Link scroll knobs
        bool scroll = false;
        int pick = -1;
        {
            std::lock_guard<std::mutex> l(textMutex_);
            pick = sc_.touch(getNormalised(kScTX), getNormalised(kScTY), &scroll);
            if (scroll) listsDirty_ = true;
        }
        if (pick >= 0) pickScale(pick);
        {
            std::lock_guard<std::mutex> l(textMutex_);
            pick = mp_.touch(getNormalised(kMpTX), getNormalised(kMpTY), &scroll);
            if (scroll) listsDirty_ = true;
        }
        if (pick >= 0) pickMap(pick);
        if (getInt(kAsOpen) == 1)
        {
            {
                std::lock_guard<std::mutex> l(textMutex_);
                pick = pr_.touch(getNormalised(kPrTX), getNormalised(kPrTY), &scroll);
                if (scroll) listsDirty_ = true;
            }
            if (pick >= 0) pickParam(pick);
        }
        // 0.3.0: the Scale / Mapping knobs are list entries 1-64: a step picks; past the last entry back to the last one.
        // After a state load the project's names win: the restored knob values are taken as seen (the list refresh then
        // moves the knobs to the names' entries)
        if (stateLoaded_.exchange(false)) { lastSeen_[kScaleQS] = getNormalised(kScaleQS); lastSeen_[kMapQS] = getNormalised(kMapQS); searchInit(); mxAfterLoad(); prK_.seed(getNormalised(kPrQS)); }
        for (int qs : {kScaleQS, kMapQS})
            if (changed(qs))
            {
                const int n = qs == kScaleQS ? (int)scales_.size() : (int)maps_.size();
                const int e = scales::entryOfStep(getInt(qs), n);
                if (getInt(qs) != e + 1) echo(qs, (float)(e + 1));
                if (qs == kScaleQS) pickScale(e); else pickMap(e);
                listsDirty_ = true;
            }
        if (const int n = knobTurn(prK_, kPrQS)) scrollParam(n);
        // ASSIGN buttons: open the panel for that slot
        for (int s = 0; s < kSlots; ++s)
            if (changed(asBtnIdx(s)) && getNormalised(asBtnIdx(s)) >= 0.5f)
            {
                echo(asBtnIdx(s), 0);
                openPanel(s);
            }
        if (changed(kAsOpen) && getInt(kAsOpen) == 0) { learnArmed_ = false; echo(kLearn, 0); searchReset(); }   // user 2026-12-16: closing forgets the search
        searchPass();
        if (changed(kAsTarget)) { snapTarget(); listReq_ = true; prShowSlot_ = true; tgtShow(); }
        if (changed(kAsLayer)) layerEdit();
        setDisp(kSrNoMatch, prNoMatch_.load() ? 1.0f : 0.0f);
        if (changed(kLearn))
        {
            learnArmed_ = getInt(kLearn) == 1 && pb_ != nullptr;
            if (!pb_) echo(kLearn, 0);
            statusAssign();
        }
        if (changed(kPopulate) && getInt(kPopulate) == 1) { echo(kPopulate, 0); populateReq_ = true; }
        // LinnStrument buttons: the LinnStrument thread does the work
        if (changed(kLightSend) && getInt(kLightSend) == 1) { echo(kLightSend, 0); linnJob_.store(kJobSend); }
        if (changed(kLightDefault) && getInt(kLightDefault) == 1) { echo(kLightDefault, 0); linnJob_.store(kJobDefault); }
        if (changed(kSendConfig) && getInt(kSendConfig) == 1) { echo(kSendConfig, 0); linnJob_.store(kJobConfig); }
        if (fadersEcho_.exchange(false, std::memory_order_acq_rel) && getInt(kFaders) != fadersShown_.load())
            echo(kFaders, (float)fadersShown_.load());   // the LinnStrument's split read: no user touch
        if (changed(kFaders) && getInt(kFaders) != fadersShown_.load()) linnJob_.store(getInt(kFaders) == 1 ? kJobFadersOn : kJobFadersOff);
        for (int i : {kPattern, kPrimes, kHarm, kSubharm}) if (changed(i)) legendDirty_ = true;
        if (legendDirty_) { legendDirty_ = false; updateLegend(); }
        if (changed(kUnlink) && getInt(kUnlink) == 1)   // UNLINK: the slot has no target; Min / Max stay
        {
            echo(kUnlink, 0);
            learnArmed_ = false; echo(kLearn, 0);
            { std::lock_guard<std::mutex> l(textMutex_); Slot& z = slots_[(size_t)asSlot_]; z.inst = z.id = -1; z.name.clear(); }
            slotsChanged_.store(true);
            statusAssign();
        }
        for (int i : {(int)kFirstTrack, (int)kVoices, kOneTrk}) if (changed(i)) { tracksReq_ = true; fxDue_ = true; allSlotsDirty(); resendAll_.store(true, std::memory_order_release); }
        // user 2026-12-12: while the assign panel is open, knob 1 (Min) and knob 2 (Max) of the first slot of each row
        // (X1, Y1, Z1, R1, F1.1-F8.1) start in the middle and scroll the PARAM list: knob 1 one row, knob 2 one page per
        // click (common/rel_knob.h). The real Min / Max come back when the panel closes.
        if (const int pl = parkLoad_.exchange(0); pl == 1)   // a state saved while parked: its real values
        {
            for (int j = 0; j < kParkSlots; ++j) { parkMin_[j].store(loadMin_[j].load()); parkMax_[j].store(loadMax_[j].load()); }
            parked_.store(true);
            for (int s = 0; s < kSlots; s += 2) { parkK_[s].seed(getNormalised(minIdx(s))); parkK_[s + 1].seed(getNormalised(maxIdx(s))); }
        }
        else if (pl == 2) parked_.store(false);   // any other state: its values are the real ones
        const bool open = getInt(kAsOpen) == 1;
        if (open != parked_.load())
        {
            for (int j = 0; j < kParkSlots; ++j)
            {
                const int s = 2 * j;
                if (open) { parkMin_[j].store(getInt(minIdx(s))); parkMax_[j].store(getInt(maxIdx(s))); }
                if (open) { parkK_[s].centred(getNormalised(minIdx(s))); parkK_[s + 1].centred(getNormalised(maxIdx(s))); }
                echo(minIdx(s), (float)(open ? kParkMid : parkMin_[j].load()));
                echo(maxIdx(s), (float)(open ? kParkMid : parkMax_[j].load()));
                slotDirty_[s] = textsDirty_ = true;
            }
            parked_.store(open);
        }
        if (open)
            for (int s = 0; s < kSlots; s += 2)
                for (int k = 0; k < 2; ++k)
                {
                    const int i = k == 0 ? minIdx(s) : maxIdx(s);
                    const int n = knobTurn(parkK_[s + k], i);
                    lastSeen_[i] = getNormalised(i);   // not a turn of Min / Max
                    if (n) scrollParam(n * (k == 0 ? 1 : kPrRows));
                }
        bool mm = false;
        for (int s = 0; s < kSlots; ++s) { const bool a = changed(minIdx(s)), b = changed(maxIdx(s)); if (a || b) { slotDirty_[s] = textsDirty_ = true; mm = true; } }
        if (slotsChanged_.exchange(false)) { fxDue_ = true; allSlotsDirty(); listsDirty_ = true; resendAll_.store(true, std::memory_order_release); mm = true; }
        if (mm) rowsChanged();
        mxHelperPass(mxPanelOpen());
        mxPass();   // the MATRIX page (user 2026-12-17; common/matrix_ui.inc)
    }
    void openPanel(int s)
    {
        { std::lock_guard<std::mutex> l(textMutex_); asSlot_ = s; }
        echo(kAsOpen, 1);
        searchReset();   // user 2026-12-16: a panel opens with an empty search
        targetFromSlot();
        textNotify(kAsTitle);
        learnArmed_ = false; echo(kLearn, 0);
        statusAssign();
        listsDirty_ = true;
        prShowSlot_ = true;
    }
    void statusAssign()
    {
        std::lock_guard<std::mutex> l(textMutex_);
        const Slot& s = slots_[(size_t)asSlot_];
        if (!pb_) asStatus_ = "paramBridge not loaded";
        else if (learnArmed_) asStatus_ = "LEARN: move a parameter";
        else asStatus_ = s.on() ? s.name : "no target";
        textNotify(kAsText);
    }
    void pickScale(int e)
    {
        std::string name, text;
        {
            std::lock_guard<std::mutex> l(textMutex_);
            if (e == 0) { name = scales::builtin12Name(); text = kBuiltin12; }
            else if (e > 0 && e < (int)scales_.size()) { name = scales_[(size_t)e].name; if (!mpc::readTextFile(scales_[(size_t)e].path, text)) return; }
            else return;
        }
        scala::Scale s;
        if (!scala::parseScl(text, s)) return;
        { std::lock_guard<std::mutex> l(textMutex_); scaleName_ = name; scaleText_ = text; }
        echo(kRowOffset, (float)linn::defaultRowOffset(s.size()));   // user 2026-12-02: recomputed on a scale change
        rebuild();
        legendDirty_ = true;
    }
    void pickMap(int e)
    {
        std::string name, text;
        {
            std::lock_guard<std::mutex> l(textMutex_);
            if (e > 0 && e < (int)maps_.size()) { name = maps_[(size_t)e].name; if (!mpc::readTextFile(maps_[(size_t)e].path, text)) return; }
            else if (e != 0) return;
        }
        if (!text.empty()) { scala::Mapping m; if (!scala::parseKbm(text, m)) return; }
        { std::lock_guard<std::mutex> l(textMutex_); mapName_ = name; mapText_ = text; }
        rebuild();
    }
    // PARAM row e: 0 = [none] (clears the slot), else entry e - 1
    void pickParam(int e)
    {
        {
            std::lock_guard<std::mutex> l(textMutex_);
            Slot& s = slots_[(size_t)asSlot_];
            if (e == 0) { s.inst = s.id = -1; s.name.clear(); }   // [none]: the row keeps its settings
            else if (e - 1 < (int)prEntries_.size())
            {
                const PrEntry& p = prEntries_[(size_t)e - 1];
                if (p.id < 0) return;   // a hint row ("use LEARN")
                const int in = storeInst(p.inst, vFx_);
                if (in < 0 && p.inst >= 0) return;
                s.inst = in; s.id = p.id; s.name = layerName(p.id, p.name);   // "L2 Level" (user 2026-12-16)
            }
            else return;
        }
        listReq_ = true;   // a CV track: the row of a learned target goes when another is picked
        slotsChanged_.store(true);
        statusAssign();
    }

    // ---- paramBridge: the voice tracks ----
#include "../../common/voice_inserts.inc"
    // the tracks that get the targets: one per voice, or with MPEtoOneTrk First Track alone. Then a finger's rows follow the
    // last note played (its values stay after it is let go), and R the last note let go
    int voiceTracks() const { return getInt(kOneTrk) ? 1 : getInt(kVoices); }
    std::atomic<int> lastVoice_{0}, lastLift_{0};
    struct PrEntry { int inst = -1, id = -1; std::string name; };

    // ---- the PARAM list (user 2026-12-16): built on this (control) thread when voice 1's track, TARGET, LAYER or the
    // search text changed. Drum / keygroup tracks: TARGET Prog = the program parameters (as before); a pad / keygroup:
    // LAYER 0 its own parameters, 1-8 layer n's, 9 all layers at once (paramBridge API 6, as driftMod).
    static constexpr int kAllLayers = 0x4000;   // a target id | kAllLayers writes the parameter on all 8 layers
    bool listReq_ = false;
    std::string voiceType_;                      // voice 1's track type (under textMutex_)
    std::atomic<bool> prNoMatch_{false};
    bool layersOk() const { return pb_ && pb_->version >= 6 && pb_->param_flags; }
    void listPass()
    {
        if (!listReq_ || !pb_) return;
        listReq_ = false;
        std::vector<PrEntry> e;
        bool noMatch = false;
        buildEntries(e, noMatch, slotOwn(asSlot_));
        { std::lock_guard<std::mutex> l(textMutex_); prEntries_.swap(e); }
        prNoMatch_.store(noMatch);
        setDisp(kSrNoMatch, noMatch ? 1.0f : 0.0f);
        listsDirty_ = true;
    }
    // review MPE-6 / DM-3 (user 2026-12-19): the list is made again only when what it depends on changes (the first
    // track's type, plugin and parameter count, PAD / KG, LAYER, the search text, the layer table); a scroll step reuses
    // it. The two calls below keep it live (a plugin change shows at once); the costly part (4096 ids, every name) is
    // skipped when nothing changed.
    struct EntriesKey { unsigned fx = 0; int first = -1, tgt = -1, layer = -1, np = -2; bool layers = false; std::string ty, pn, search; int own = -1; };
    EntriesKey entriesKey_;
    std::vector<PrEntry> entriesCache_;
    bool entriesNoMatch_ = false, entriesValid_ = false;
    unsigned entriesBuilds_ = 0;   // how often the list was made (the tests read it)
    // own: a program-level target that LEARN gave the slot (the list of a CV track shows it when it is not a CV Out), else -1
    int slotOwn(int slot) { std::lock_guard<std::mutex> l(textMutex_); const Slot& s = slots_[(size_t)slot]; return s.on() && s.inst == PB_INST_PROG ? s.id : -1; }
    void buildEntries(std::vector<PrEntry>& e, bool& noMatch, int own)
    {
        EntriesKey k;
        k.first = getInt(kFirstTrack);
        fetchVoiceFx(false);   // an effect loaded or changed since POPULATE
        k.fx = vFxGen_;
        char ty[16] = {0}, pn[64] = {0};
        if (pb_->track_info(k.first, ty, sizeof ty, pn, sizeof pn) != 0) { e.clear(); entriesValid_ = false; return; }
        k.ty = ty; k.pn = pn;
        k.np = std::strcmp(ty, "plugin") == 0 ? pb_->plug_param_count(k.first) : -1;
        k.tgt = getInt(kAsTarget); k.layer = getInt(kAsLayer); k.layers = layersReady_.load(); k.search = kbd_.text;
        k.own = std::strcmp(ty, "cv") == 0 ? own : -1;
        const bool same = entriesValid_ && k.own == entriesKey_.own && k.fx == entriesKey_.fx && k.first == entriesKey_.first && k.tgt == entriesKey_.tgt && k.layer == entriesKey_.layer
                          && k.np == entriesKey_.np && k.layers == entriesKey_.layers && k.ty == entriesKey_.ty && k.pn == entriesKey_.pn
                          && k.search == entriesKey_.search;
        if (!same)
        {
            entriesCache_.clear(); entriesNoMatch_ = false;
            buildEntriesNow(entriesCache_, entriesNoMatch_, k.own);
            entriesKey_ = k; entriesValid_ = true; ++entriesBuilds_;
        }
        e = entriesCache_; noMatch = entriesNoMatch_;
    }
    void buildEntriesNow(std::vector<PrEntry>& e, bool& noMatch, int own)
    {
        const int first = getInt(kFirstTrack);
        char ty[16] = {0}, pn[64] = {0};
        if (pb_->track_info(first, ty, sizeof ty, pn, sizeof pn) != 0) return;
        const bool plug = std::strcmp(ty, "plugin") == 0, drumKg = std::strcmp(ty, "drum") == 0 || std::strcmp(ty, "keygroup") == 0;
        const int np = plug ? pb_->plug_param_count(first) : -1;
        const int tgt = getInt(kAsTarget), L = getInt(kAsLayer);
        const fxt::Insert* fxI = vFx_.at(tgt);
        if (tgt < fxt::kKnobFirst) fxI = nullptr;
        else if (!fxI) { e.push_back({-1, -1, "empty"}); return; }
        if (!fxI && plug && std::strcmp(pn, "(empty)") == 0) { e.push_back({-1, -1, "empty"}); return; }
        if (!fxI && plug && np < 0) { e.push_back({-1, -1, "built-in: use LEARN"}); return; }   // MPC built-in synth: no names (user 2026-12-01)
        if (fxI)   // an insert effect: its parameters that can be automated
        {
            for (int k = 0; k < (int)fxI->params.size(); ++k) if (fxI->autom[(size_t)k]) e.push_back({fxI->inst, PB_PLUG_ID_BASE + k, fxI->params[(size_t)k]});
            if (e.empty()) { e.push_back({-1, -1, "no targets"}); return; }
        }
        else if (np > 0)
        {
            for (int k = 0; k < np && k < 4096; ++k)
            {
                // only automatable parameters are targets (user 2026-12-11); API 3 or -1 (unknown): shown
                if (pb_->version >= 4 && pb_->plug_param_automatable(first, k) == 0) continue;
                char nm[64] = {0};
                pb_->plug_param_name(first, k, nm, sizeof nm);
                e.push_back({PB_INST_PLUG, PB_PLUG_ID_BASE + k, nm});
            }
            if (e.empty()) { e.push_back({-1, -1, "no targets"}); return; }   // user 2026-12-11: no automatable parameter
        }
        else if (drumKg && tgt < 128 && layersOk())
        {
            buildLayers();
            if (L <= 0)   // the pad's / keygroup's own parameters: the pad table ids + the instrument parameters
                for (int id = 0; id < 4096; ++id)
                {
                    const int f = pb_->param_flags(id);
                    if (f < 0) continue;
                    const bool padList = (f & PB_PF_LISTED) && id >= 512 && id <= 553;
                    if (pbl::safeLists(pb_) ? (!pbl::ok(pb_, ty, tgt, id) || (f & PB_PF_LAYER))   // API 9: the safe lists (2026-12-20)
                        : (!padList && !((f & PB_PF_INSTRUMENT) && !(f & PB_PF_LAYER)))) continue;
                    char nm[96] = {0};
                    pb_->param_name(id, nm, sizeof nm, nullptr, nullptr);
                    e.push_back({tgt, id, nm[0] && !std::strchr(nm, '%') ? std::string(nm) : "id " + std::to_string(id)});
                }
            else
                for (size_t f = 0; f < fams_.size(); ++f)
                {
                    const int id = L >= 9 ? fams_[f][0] : fams_[f][std::min(8, L) - 1];
                    if (id && pbl::ok(pb_, ty, tgt, id)) e.push_back({tgt, L >= 9 ? (id | kAllLayers) : id, famNames_[f]});
                }
        }
        else if (std::strcmp(ty, "cv") == 0)   // user 2026-12-28
            pbl::cvList(pb_, own, [&](int id, const std::string& n) { e.push_back({PB_INST_PROG, id, n}); });
        else if (drumKg && pbl::safeLists(pb_))   // Prog, API 9: paramBridge's program list (2026-12-20)
            pbl::progList(pb_, ty, [&](int id, const std::string& n) { e.push_back({PB_INST_PROG, id, n}); });
        else if (std::strcmp(ty, "drum") == 0 || (drumKg && layersOk()))   // Prog: the program parameters
            for (int i = 0; i < pb_->param_table_count(); ++i)
            {
                int pid = 0; const char* nm = nullptr;
                pb_->param_table_entry(i, &pid, &nm, nullptr, nullptr);
                if (pid >= 512 && pid <= 553) continue;   // pad parameters: not program-level
                e.push_back({PB_INST_PROG, pid, nm ? nm : std::to_string(pid)});
            }
        else { e.push_back({-1, -1, "use LEARN"}); return; }
        std::string search;
        { std::lock_guard<std::mutex> l(textMutex_); search = srText_; }
        if (search.empty()) return;   // the search keeps the targets whose name contains the text, any case
        std::vector<PrEntry> k;
        for (const PrEntry& x : e) if (x.id >= 0 && skbd::matches(x.name, search)) k.push_back(x);
        noMatch = k.empty();
        e.swap(k);
    }
    // TARGET and LAYER shown while voice 1's track is a drum / keygroup track (LAYER: TARGET not Prog)
    void tgtShow()
    {
        std::string ty;
        { std::lock_guard<std::mutex> l(textMutex_); ty = voiceType_; }
        const bool dk = ty == "drum" || ty == "keygroup";
        setDisp(kTgtOn, dk || vFx_.any() ? 1.0f : 0.0f);
        setDisp(kLayerOn, dk && getInt(kAsTarget) < 128 && layersOk() ? 1.0f : 0.0f);
        textNotify(kAsTarget); textNotify(kAsLayer);
    }
    // the panel opens: TARGET and LAYER show the slot's target (a pad / keygroup or Prog)
    void targetFromSlot()
    {
        Slot s;
        { std::lock_guard<std::mutex> l(textMutex_); s = slots_[(size_t)asSlot_]; }
        if (s.on() && s.inst >= 0 && s.inst < 128) { echo(kAsTarget, (float)s.inst); echo(kAsLayer, (float)layerStepOf(s.id)); }
        else if (s.on() && s.inst == PB_INST_PROG) echo(kAsTarget, 128);
        else if (s.on() && fxt::isCode(s.inst) && vFx_.at(targetKnobOf(s.inst))) echo(kAsTarget, (float)targetKnobOf(s.inst));
        else if (getInt(kAsTarget) >= fxt::kKnobFirst) echo(kAsTarget, 128);
        snapTarget();
        listReq_ = true;
        tgtShow();
    }
    // LAYER turned: the list follows; a slot on a layer parameter of this pad / keygroup moves to that layer
    void layerEdit()
    {
        listReq_ = true; prShowSlot_ = true;
        tgtShow();
        const int L = getInt(kAsLayer), tgt = getInt(kAsTarget);
        {
            std::lock_guard<std::mutex> l(textMutex_);
            Slot& s = slots_[(size_t)asSlot_];
            if (!s.on() || L == 0 || s.inst != tgt || layerOfId(s.id) == 0) return;
            const int base = s.id & (kAllLayers - 1);
            const int nid = L == 9 ? (layerId(base, 1) ? (layerId(base, 1) | kAllLayers) : 0) : layerId(base, L);
            if (nid == 0 || nid == s.id) return;
            const int f = famOf_[base];
            s.id = nid;
            s.name = layerName(nid, f >= 0 ? famNames_[(size_t)f] : s.name);
        }
        slotsChanged_.store(true);
        statusAssign();
    }
    // ---- layers: the "Layer n ..." families (one id per layer), from paramBridge's registry (as driftMod) ----
    std::array<int8_t, 4096> layerOf_{};
    std::array<int16_t, 4096> famOf_{};
    std::vector<std::array<int16_t, 8>> fams_;
    std::vector<std::string> famNames_;   // a family's name without "Layer n "
    std::atomic<bool> layersReady_{false};   // set after the table (the send thread reads it)
    int layerStepOf(int id) const { if (id & kAllLayers) return 9; return layerOfId(id); }
    std::string layerName(int id, const std::string& name) const   // "L2 Level", "All Layers Level", or the plain name
    {
        if (id & kAllLayers) return "All Layers " + name;
        const int n = layerOfId(id);
        return n ? "L" + std::to_string(n) + " " + name : name;
    }
    void buildLayers()
    {
        if (layersReady_ || !pb_ || pb_->version < 3) return;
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
            if (fams_[f][n - 1] == 0) fams_[f][n - 1] = (int16_t)id;
            layerOf_[id] = (int8_t)n;
            famOf_[id] = (int16_t)f;
        }
        layersReady_ = true;
    }
    int layerOfId(int id) const { id &= kAllLayers - 1; return layersReady_ && id >= 0 && id < 4096 ? layerOf_[id] : 0; }
    int layerId(int id, int layer) const
    {
        id &= kAllLayers - 1;
        if (!layersReady_ || id < 0 || id >= 4096 || famOf_[id] < 0) return 0;
        return fams_[famOf_[id]][layer - 1];
    }
    // ---- the PARAM list search (user 2026-12-16; common/search_kbd.h) ----
    skbd::Keyboard kbd_;
    std::string srText_;   // under textMutex_
    void searchText()
    {
        { std::lock_guard<std::mutex> l(textMutex_); srText_ = kbd_.text; pr_.scroll = 0; }
        setDisp(kSrEmpty, kbd_.text.empty() ? 1.0f : 0.0f);
        textNotify(kSrText);
        listReq_ = true;
    }
    void searchReset()   // the panel opens or closes: the search is forgotten
    {
        const bool had = !kbd_.text.empty();
        kbd_.reset();
        echo(kSrOpen, 0);
        setDisp(kKbdLit, 0); setDisp(kKbdDig, 0);
        if (had) searchText();
    }
    void searchInit()   // after a load: the keyboard closed, no text; a saved pad position is not a touch
    {
        kbd_.reset();
        kbd_.lastX = getNormalised(kKbdX); kbd_.lastY = getNormalised(kKbdY);
        echo(kSrOpen, 0);
        setDisp(kKbdLit, 0); setDisp(kKbdDig, 0); setDisp(kSrNoMatch, 0); setDisp(kSrEmpty, 1);
        prNoMatch_.store(false);
        bool had;
        { std::lock_guard<std::mutex> l(textMutex_); had = !srText_.empty(); srText_.clear(); }
        if (had) { textNotify(kSrText); listReq_ = true; }
    }
    void searchPass()
    {
        changed(kSrOpen);   // the field and DONE toggle it; nothing else to do
        bool lit = false;
        const size_t n0 = kbd_.text.size();   // every key that changes the text changes its length
        const bool ch = kbd_.touch(getNormalised(kKbdX), getNormalised(kKbdY), &lit);
        if (lit) setDisp(kKbdLit, param(kKbdLit).toNormalised((float)(kbd_.lit + 1)));
        if (ch) setDisp(kKbdDig, kbd_.digits ? 1.0f : 0.0f);
        if (kbd_.text.size() != n0) searchText();
    }
    void fetchPass()
    {
        if (!pb_) return;
        if (!tracksReq_ && !populateReq_) return;
        const bool full = populateReq_;
        tracksReq_ = false; populateReq_ = false;
        const int first = getInt(kFirstTrack), count = voiceTracks();
        std::array<std::string, kMaxVoices> names;
        for (int v = 0; v < count; ++v)
        {
            char ty[16] = {0}, pn[64] = {0};
            if (pb_->track_info(first + v, ty, sizeof ty, pn, sizeof pn) != 0) { names[(size_t)v] = "-"; continue; }
            names[(size_t)v] = pn[0] ? std::string(pn) : std::string(ty);
        }
        char ty[16] = {0}, pn[64] = {0};
        pb_->track_info(first, ty, sizeof ty, pn, sizeof pn);
        {
            std::lock_guard<std::mutex> l(textMutex_);
            trackNames_ = names;
            namesKnown_ = true;
            voiceType_ = ty;
            populated_ = true;
        }
        fetchVoiceFx(true);
        snapTarget();
        buildLayers();
        listReq_ = true;
        tgtShow();
        (void)full;
        listsDirty_ = true;
        allSlotsDirty();
    }
    void learnPass()
    {
        if (!pb_) return;
        if (!learnArmed_) { if (watching_) { pb_->watch_end(); watching_ = false; } return; }
        if (!watching_) { pb_->watch_begin(); watching_ = true; return; }
        int tr = 0, in = 0, pid = 0;
        float val = 0;
        const int rc = pb_->watch_poll(&tr, &in, &pid, &val);
        if (rc == -1) { pb_->watch_begin(); return; }
        if (rc != 1) return;
        char ty[16] = {0}, pn[64] = {0};
        pb_->track_info(tr, ty, sizeof ty, pn, sizeof pn);
        if (in == PB_INST_PLUG && std::strcmp(pn, "gestureSeq") == 0) return;   // our own knobs
        const int first = getInt(kFirstTrack), count = voiceTracks();
        if (tr < first || tr >= first + count) return;   // only the voice tracks
        char nm[64] = {0};
        if (in == PB_INST_PLUG) pb_->plug_param_name(tr, pid - PB_PLUG_ID_BASE, nm, sizeof nm);
        else if (PB_INST_IS_INSERT(in)) pb_->insert_param_name(tr, PB_INSERT_OF(in), pid - PB_PLUG_ID_BASE, nm, sizeof nm);
        else if (pb_->version >= 3) pb_->param_name(pid, nm, sizeof nm, nullptr, nullptr);
        const bool isFx = PB_INST_IS_INSERT(in);
        if (isFx)
        {
            if (tr > pb_->track_count()) return;   // a return or an output is not a voice track
            fxt::TrackInserts x;
            fxt::fetch(pb_, tr, x);
            in = storeInst(in, x);
            if (in < 0) return;
        }
        {
            std::lock_guard<std::mutex> l(textMutex_);
            Slot& s = slots_[(size_t)asSlot_];
            // built-in synths have no names in paramBridge: "Param <plugin parameter number>" (user 2026-12-01)
            s.inst = in; s.id = pid;
            s.name = nm[0] ? std::string(nm) : (in == PB_INST_PLUG || isFx ? "Param " + std::to_string(pid - PB_PLUG_ID_BASE) : std::to_string(pid));
            int ln = 0, pos = 0;
            if (in != PB_INST_PLUG && !isFx && std::sscanf(s.name.c_str(), "Layer %d %n", &ln, &pos) == 1 && pos > 0) s.name = layerName(pid, s.name.substr((size_t)pos));   // user 2026-12-16
        }
        learnArmed_ = false;
        echo(kLearn, 0);
        pb_->watch_end(); watching_ = false;
        slotsChanged_.store(true);
        statusAssign();
    }
    // ---- MATRIX (user 2026-12-17): the 32 rows in a compact form for the 10 ms pass, rebuilt when a row changed
    // (rowsGen_): no locks, no strings, no allocation per tick. lead: the first row on the same target; next: the next.
    struct RowRt { int inst = -1, id = -1; mmx::RowCfg c; int8_t lead = -1, next = -1; };
    std::array<RowRt, kRows> rt_;
    unsigned rtGen_ = 0;
    int minOf(int s) { return parked_.load() && s % 2 == 0 ? parkMin_[s / 2].load() : getInt(minIdx(s)); }
    int maxOf(int s) { return parked_.load() && s % 2 == 0 ? parkMax_[s / 2].load() : getInt(maxIdx(s)); }
    void rebuildRt()
    {
        rtGen_ = rowsGen_;
        std::array<Slot, kRows> sl;
        { std::lock_guard<std::mutex> l(textMutex_); sl = slots_; }
        for (int j = 0; j < kRows; ++j)
        {
            RowRt& r = rt_[(size_t)j];
            r.inst = sl[(size_t)j].inst; r.id = sl[(size_t)j].id; r.c = sl[(size_t)j].c; r.lead = r.next = -1;
            if (j < kSlots) { r.c.mn = minOf(j) / (float)kValMax; r.c.mx = maxOf(j) / (float)kValMax; }   // the slot's Min / Max
        }
        for (int j = 0; j < kRows; ++j)
        {
            RowRt& r = rt_[(size_t)j];
            if (r.id < 0 || r.lead >= 0) continue;
            r.lead = (int8_t)j;
            int last = j;
            for (int k = j + 1; k < kRows; ++k)
                if (rt_[(size_t)k].id == r.id && rt_[(size_t)k].inst == r.inst) { rt_[(size_t)k].lead = (int8_t)j; rt_[(size_t)last].next = (int8_t)k; last = k; }
        }
        bool cv = false;
        for (int j = 0; j < kRows; ++j) cv |= rt_[(size_t)j].lead == j && pbl::isCvOut(rt_[(size_t)j].inst, rt_[(size_t)j].id);
        cv_.on.store(cv, std::memory_order_release);
    }
    // At most one write per target per voice per tick (10 ms = 100 Hz, user 2026-12-01), only when the value changed and
    // a source of its rows has sent something since the plugin started. The rows on one target add up from 0 (the values
    // stay absolute: one row with AMT 100 sends Min + (Max - Min) x as before) and the sum is clamped to 0..1.
    // cvOnly: between two ticks, only the rows on CV Out targets; dtMs: the time since the last pass (their Smooth glide)
    void bridgePass(bool cvOnly = false, float dtMs = (float)kTickMs)
    {
        if (cvOnly && rtGen_ != rowsGen_.load()) return;   // the rows change: the next tick takes them
        if (resendAll_.exchange(false, std::memory_order_acquire)) for (auto& sl : lastSent_) for (float& v : sl) v = -1.0f;
        if (rtGen_ != rowsGen_.load()) rebuildRt();
        const int first = getInt(kFirstTrack), count = voiceTracks();
        const int smoothTicks = (getInt(kSmooth) + kTickMs - 1) / kTickMs;   // 10 ms -> 1 step ... 50 ms -> 5 steps
        const bool direct = getInt(kInput) == 0;
        float x[kSources] = {};
        bool seen[kSources] = {};
        for (int f = 0; f < 8; ++f)
        {
            x[sFader1 + f] = fader_[f].load(std::memory_order_relaxed);
            seen[sFader1 + f] = faderSeen_[f].load(std::memory_order_relaxed);
        }
        const bool one = getInt(kOneTrk) != 0;
        for (int v = 0; v < count; ++v)
        {
            const int u = one ? lastVoice_.load(std::memory_order_acquire) : v, ur = one ? lastLift_.load(std::memory_order_acquire) : v;   // the voices whose fingers these are
            const bool sv = srcSeen_[u].load(std::memory_order_relaxed);
            x[sBend] = srcX_[u].load(std::memory_order_relaxed); x[sSlide] = srcY_[u].load(std::memory_order_relaxed);
            x[sPress] = srcZ_[u].load(std::memory_order_relaxed); x[sVel] = srcV_[u].load(std::memory_order_relaxed);
            x[sNote] = srcN_[u].load(std::memory_order_relaxed);
            seen[sBend] = seen[sSlide] = seen[sPress] = seen[sVel] = seen[sNote] = sv;
            seen[sRel] = direct && srcRSeen_[ur].load(std::memory_order_acquire);   // R: Direct only
            x[sRel] = srcR_[ur].load(std::memory_order_relaxed);
            for (int j = 0; j < kRows; ++j)
            {
                const RowRt& lead = rt_[(size_t)j];
                if (lead.lead != j) continue;   // no target, or not the first row on it
                const bool cv = pbl::isCvOut(lead.inst, lead.id);
                if (cvOnly && !cv) continue;
                float sum = 0.0f;
                bool any = false;
                for (int k = j; k >= 0; k = rt_[(size_t)k].next)
                {
                    const mmx::RowCfg& c = rt_[(size_t)k].c;
                    if (!c.src || !seen[c.src]) continue;
                    any = true;
                    sum += mmx::rowOut(c, x[c.src], x[c.via]);
                }
                if (!any) continue;
                if (!fxMay(j, lead.inst, v)) { lastSent_[j][v] = -1.0f; glide_[j][v].left = 0; continue; }   // this voice's track has another effect
                const float target = sum < 0.0f ? 0.0f : (sum > 1.0f ? 1.0f : sum);
                // Smooth (user 2026-12-01): glide to each new value in 10 ms steps (one write per tick, as before)
                Glide& g = glide_[j][v];
                if (cv && lastSent_[j][v] >= 0.0f && smoothTicks > 1)   // the same glide time, in steps of an audio block
                {
                    if (target != g.target) { g.target = target; g.left = smoothTicks; g.ms = (float)(smoothTicks * kTickMs); }
                }
                else if (lastSent_[j][v] < 0.0f || smoothTicks <= 1) { g.left = 0; g.target = target; }
                else if (target != g.target)
                {
                    g.target = target;
                    g.left = smoothTicks;
                    g.step = (target - lastSent_[j][v]) / (float)smoothTicks;
                }
                float val = target;
                if (cv && g.left > 0)
                {
                    if (dtMs < g.ms) { val = lastSent_[j][v] + (g.target - lastSent_[j][v]) * dtMs / g.ms; g.ms -= dtMs; }
                    else g.left = 0;
                }
                else if (g.left > 0) { val = --g.left == 0 ? g.target : lastSent_[j][v] + g.step; }
                if (val == lastSent_[j][v] || (cv && dcv::tooSmall(val, lastSent_[j][v]))) continue;
                const int tid = lead.id;
                bool ok = false;
                // user 2026-12-16: all 8 layers. Review MPE-6: sent only when every layer took it (a full queue: all again next tick)
                if (tid & kAllLayers) { ok = true; bool anyL = false; for (int n = 1; n <= 8; ++n) if (const int lid = layerId(tid, n)) { anyL = true; ok = pb_->set(first + v, lead.inst, lid, val) && ok; } ok = ok && anyL; }
                else ok = pb_->set(first + v, fx_.pb(lead.inst), tid, val);
                if (ok) lastSent_[j][v] = val;
#ifdef GESTURESEQ_TEST
                { std::lock_guard<std::mutex> l(testMutex_); testSets_.push_back({first + v, tid, val}); }
#endif
            }
        }
    }

#include "../../common/matrix_ui.inc"
    // ---- MATRIX page (user 2026-12-17; common/matrix_ui.inc): the hooks ----
    void echoNorm(int i, float n) { setNormalised(i, n); lastSeen_[i] = n; notify_[i].store(true); }
    void setDispN(int i, float n) { setDisp(i, n); }
    void setText(std::string& f, const std::string& v, int idx)
    {
        { std::lock_guard<std::mutex> l(textMutex_); if (f == v) return; f = v; }
        textNotify(idx);
    }
    void rowsChanged() { ++rowsGen_; }
    mmx::RowCfg mxCfg(int row)
    {
        mmx::RowCfg c;
        { std::lock_guard<std::mutex> l(textMutex_); c = slots_[(size_t)row].c; }
        if (row < kSlots) { c.mn = minOf(row) / (float)kValMax; c.mx = maxOf(row) / (float)kValMax; }
        return c;
    }
    void mxSetCfg(int row, const mmx::RowCfg& c)
    {
        { std::lock_guard<std::mutex> l(textMutex_); slots_[(size_t)row].c = c; }
        if (row >= kSlots) return;
        // rows 1-24: MIN / MAX are the slot's Min / Max (0-1000, automatable): written only when the mirror moved them
        // (the mirrors have 0-100, so an untouched Min keeps its finer value)
        const int mn = (int)std::lround(c.mn * kValMax), mx = (int)std::lround(c.mx * kValMax);
        const bool park = parked_.load() && row % 2 == 0;
        if (std::abs(mn - minOf(row)) > kValMax / 200) { if (park) parkMin_[row / 2].store(mn); else echo(minIdx(row), (float)mn); }
        if (std::abs(mx - maxOf(row)) > kValMax / 200) { if (park) parkMax_[row / 2].store(mx); else echo(maxIdx(row), (float)mx); }
        slotDirty_[row] = textsDirty_ = true;
    }
    bool mxTargetOn(int row) { std::lock_guard<std::mutex> l(textMutex_); return slots_[(size_t)row].on(); }
    bool mxTarget(int row, std::string& l1, std::string& l2)
    {
        std::lock_guard<std::mutex> l(textMutex_);
        const Slot& s = slots_[(size_t)row];
        if (!s.on()) return false;
        char b[16];
        if (s.inst == PB_INST_PROG) l1 = "Prog";
        else if (s.inst == PB_INST_PLUG) l1 = "Plugin";
        else if (fxt::isCode(s.inst)) l1 = insertLine(row, s.inst);   // "vastFX" (user 2026-12-26)
        else if (voiceType_ == "keygroup") l1 = "KG " + std::to_string(s.inst + 1);
        else { std::snprintf(b, sizeof b, "%c%02d", 'A' + s.inst / 16, s.inst % 16 + 1); l1 = b; }
        l2 = s.name;
        return true;
    }
    static const char* mxSrcName(int v)
    {
        static const char* n[kSources] = {"None", "Bend X", "Slide Y", "Press Z", "Velocity", "Release R", "Note",
                                          "Fader 1", "Fader 2", "Fader 3", "Fader 4", "Fader 5", "Fader 6", "Fader 7", "Fader 8"};
        return n[std::max(0, std::min(kSources - 1, v))];
    }
    // the SOURCE tree (user 2026-12-17): None | Expression (Bend X, Slide Y, Press Z) | Note (Velocity, Release R, Note) |
    // Faders (Fader 1-8)
    int mxSrcItems(int group, MxPkItem* it, int)
    {
        int n = 0;
        if (group == 0) { it[n++] = {0, 0, "None"}; it[n++] = {-1, 1, "Expression"}; it[n++] = {-1, 2, "Note"}; it[n++] = {-1, 3, "Faders"}; return n; }
        const int lo = group == 1 ? sBend : (group == 2 ? sVel : sFader1), hi = group == 1 ? sPress : (group == 2 ? sNote : kSources - 1);
        for (int v = lo; v <= hi; ++v) it[n++] = {v, 0, mxSrcName(v)};
        return n;
    }
    static int mxSrcGroupOf(int v) { return v <= 0 ? 0 : (v <= sPress ? 1 : (v <= sNote ? 2 : 3)); }
    static const char* mxSrcGroupTitle(int g) { static const char* t[4] = {"", "EXPRESSION", "NOTE", "FADERS"}; return t[g & 3]; }
    void mxOpenPanel(int row) { openPanel(row); }
    bool mxPanelOpen() { return getInt(kAsOpen) == 1; }
    relk::Knob prK_, parkK_[kSlots];   // Param Scroll; the parked Min / Max knobs (slot s: s Min, s + 1 Max)
    float knobDt() const { return kTickMs * 0.001f; }
    int mxHelpIdx(int k) const { return kMxHelp0 + k; }
    void scrollParam(int rows)
    {
        { std::lock_guard<std::mutex> l(textMutex_); pr_.step(rows); }
        listsDirty_ = true;
    }
    // the panel is open: the row's Q-Links drive it (as driftMod, no TRACK list here): 13 PARAM one row, 14 PARAM one
    // page, 15 TARGET (pad / KG), 16 LAYER
    void mxPanelStep(int pos, int n)
    {
        if (pos < 2) scrollParam(n * (pos == 0 ? 1 : kPrRows));
        else if (pos == 2)
        {
            if (!getBool(kTgtOn)) return;
            echo(kAsTarget, (float)std::max(0, std::min(fxt::kKnobLast, getInt(kAsTarget) + n)));
            snapTarget();
            listReq_ = true; prShowSlot_ = true; tgtShow();
        }
        else if (getBool(kLayerOn)) { echo(kAsLayer, (float)std::max(0, std::min(9, getInt(kAsLayer) + n))); layerEdit(); }
    }
    // a mirror changed while the panel is open: the same, and the row keeps its values (the mirrors go back)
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
    // Q-Link 15: the next / previous parameter of the row's PARAM list (its pad / keygroup and layer kept)
    void mxStepTarget(int row, int dir)
    {
        Slot s;
        { std::lock_guard<std::mutex> l(textMutex_); s = slots_[(size_t)row]; }
        if (!s.on() || !pb_) return;
        const float kt = getNormalised(kAsTarget), kl = getNormalised(kAsLayer);
        echo(kAsTarget, (float)targetKnobOf(s.inst));
        echo(kAsLayer, (float)(s.inst >= 0 && s.inst < 128 ? layerStepOf(s.id) : 0));
        std::vector<PrEntry> e;
        bool nm = false;
        buildEntries(e, nm, slotOwn(row));
        int k = -1;
        for (int i = 0; i < (int)e.size(); ++i) if (e[(size_t)i].inst == fx_.pb(s.inst) && e[(size_t)i].id == s.id) { k = i; break; }
        int n = k;
        if (k >= 0) do n += dir; while (n >= 0 && n < (int)e.size() && e[(size_t)n].id < 0);
        if (k >= 0 && n >= 0 && n < (int)e.size())
        {
            { std::lock_guard<std::mutex> l(textMutex_); Slot& z = slots_[(size_t)row]; z.inst = fxt::isCode(s.inst) ? s.inst : e[(size_t)n].inst; z.id = e[(size_t)n].id; z.name = layerName(z.id, e[(size_t)n].name); }
            slotsChanged_.store(true);
        }
        echoNorm(kAsTarget, kt); echoNorm(kAsLayer, kl);
    }
    // ---- texts and list rows (control thread) ----
    void refreshTexts()
    {
        if (listsDirty_)
        {
            listsDirty_ = false;
            std::lock_guard<std::mutex> l(textMutex_);
            // SCALE
            sc_.rows = kScRows;
            sc_.count = (int)scales_.size();
            const int hiS = scales::find(scales_, scaleName_);   // -1: a project's scale that is not in the folder
            if (scaleNameShown_ != scaleName_)
            {
                scaleNameShown_ = scaleName_;
                sc_.show(hiS);
                textNotify(kScName); textNotify(kScaleQS);
                if (hiS >= 0 && getInt(kScaleQS) != hiS + 1) echo(kScaleQS, (float)(hiS + 1));   // the knob follows (no pick)
            }
            sc_.clampScroll();
            for (int r = 0; r < kScRows; ++r)
            {
                const int e = sc_.scroll + r;
                std::string t = e < (int)scales_.size() ? scales_[(size_t)e].name : "";
                if (t != scRowText_[r]) { scRowText_[r] = t; textNotify(kScRow0 + r); }
                setDisp(kScSel0 + r, e == hiS && e < sc_.count ? 1.0f : 0.0f);
            }
            // MAPPING
            mp_.rows = kMpRows;
            mp_.count = (int)maps_.size();
            const int hiM = mapText_.empty() ? 0 : scales::find(maps_, mapName_);
            const std::string mshown = mapText_.empty() ? std::string("Linear") : mapName_;
            if (mapNameShown_ != mshown)
            {
                mapNameShown_ = mshown;
                mp_.show(hiM);
                textNotify(kMpName); textNotify(kMapQS);
                if (hiM >= 0 && getInt(kMapQS) != hiM + 1) echo(kMapQS, (float)(hiM + 1));
            }
            mp_.clampScroll();
            for (int r = 0; r < kMpRows; ++r)
            {
                const int e = mp_.scroll + r;
                std::string t = e < (int)maps_.size() ? maps_[(size_t)e].name : "";
                if (t != mpRowText_[r]) { mpRowText_[r] = t; textNotify(kMpRow0 + r); }
                setDisp(kMpSel0 + r, e == hiM ? 1.0f : 0.0f);
            }
            // PARAM: [none] + the entries of voice 1's track
            pr_.rows = kPrRows;
            pr_.count = populated_ ? 1 + (int)prEntries_.size() : 1;
            const Slot& s = slots_[(size_t)asSlot_];
            int hiP = s.on() ? -1 : 0;
            for (int i = 0; i < (int)prEntries_.size() && s.on(); ++i)
                if (prEntries_[(size_t)i].id == s.id && prEntries_[(size_t)i].inst == fx_.pb(s.inst)) hiP = i + 1;
            if (prShowSlot_) { prShowSlot_ = false; pr_.scroll = hiP > 0 ? hiP : 0; }
            pr_.clampScroll();
            for (int r = 0; r < kPrRows; ++r)
            {
                const int e = pr_.scroll + r;
                std::string t;
                if (!populated_) t = e == 0 ? "touch POPULATE" : "";
                else t = e == 0 ? "[none]" : (e - 1 < (int)prEntries_.size() ? prEntries_[(size_t)e - 1].name : "");
                if (t != prRowText_[r]) { prRowText_[r] = t; textNotify(kPrRow0 + r); }
                setDisp(kPrSel0 + r, populated_ && e == hiP ? 1.0f : 0.0f);
            }
            float bx[kBar], by[kBar];
            for (int l = 0; l < 3; ++l)
            {
                const flist::List& L = l == 0 ? sc_ : (l == 1 ? mp_ : pr_);
                const int base = l == 0 ? kScBar0 : (l == 1 ? kMpBar0 : kPrBar0);
                L.bar(bx, by);
                for (int p = 0; p < kBar; ++p) { setDisp(base + 2 * p, bx[p]); setDisp(base + 2 * p + 1, by[p]); }
            }
            textNotify(kScaleQS); textNotify(kMapQS); textNotify(kPrQS);
        }
        // touched bar pieces go back (marker pads are touchable)
        for (int l = 0; l < 3; ++l)
        {
            const int base = l == 0 ? kScBar0 : (l == 1 ? kMpBar0 : kPrBar0);
            for (int p = 0; p < 2 * kBar; ++p)
                if (computed_[base + p] >= 0 && getNormalised(base + p) != computed_[base + p]) { listsDirty_ = true; computed_[base + p] = -1; }
        }
        if (textsDirty_)
        {
            textsDirty_ = false;
            std::array<Slot, kRows> sl;
            { std::lock_guard<std::mutex> l(textMutex_); sl = slots_; }
            const int first = getInt(kFirstTrack);
            for (int s = 0; s < kSlots; ++s)
            {
                if (!slotDirty_[s]) continue;   // only the slots whose Min, Max or target changed
                slotDirty_[s] = false;
                setDisp(asOnIdx(s), sl[(size_t)s].on() ? 1.0f : 0.0f);
                std::string mn, mx;
                if (sl[(size_t)s].on() && pb_)
                {
                    char b[64] = {0};
                    if (pb_->display(first, fx_.pb(sl[(size_t)s].inst), sl[(size_t)s].id & kAllLayers ? layerId(sl[(size_t)s].id, 1) : sl[(size_t)s].id, getInt(minIdx(s)) / (float)kValMax, b, sizeof b) == 0) mn = b;
                    b[0] = 0;
                    if (pb_->display(first, fx_.pb(sl[(size_t)s].inst), sl[(size_t)s].id & kAllLayers ? layerId(sl[(size_t)s].id, 1) : sl[(size_t)s].id, getInt(maxIdx(s)) / (float)kValMax, b, sizeof b) == 0) mx = b;
                }
                std::lock_guard<std::mutex> l(textMutex_);
                if (mn != minText_[s]) { minText_[s] = mn; textNotify(minIdx(s)); }
                if (mx != maxText_[s]) { maxText_[s] = mx; textNotify(maxIdx(s)); }
                textNotify(asNameIdx(s));
            }
            statusAssign();
        }
        // the status line (two lines: the framework sends at most 31 characters of value text)
        std::string st, st2;
        if (!haveFolder_) st = "No /storage/Scales: 12-EDO only";
        else if (!pb_) st = "paramBridge not loaded: MIDI only";
        else if (getInt(kInput) == 0 && !inConnected_.load()) st = "Direct: no LinnStrument";   // user 2026-12-05
        else
        {
            const int first = getInt(kFirstTrack), count = voiceTracks();
            st = getInt(kOneTrk) ? "All voices on track " + std::to_string(first)
               : count == 1 ? "Voices on track " + std::to_string(first)
                            : "Voices on tracks " + std::to_string(first) + "-" + std::to_string(first + count - 1);
            std::lock_guard<std::mutex> l(textMutex_);
            if (namesKnown_)
            {
                bool same = true;
                for (int v = 1; v < count; ++v) same = same && trackNames_[(size_t)v] == trackNames_[0];
                if (same && count > 1) st2 = trackNames_[0] + " x" + std::to_string(count);
                else for (int v = 0; v < count; ++v) st2 += (v ? ", " : "") + trackNames_[(size_t)v];
            }
        }
        std::lock_guard<std::mutex> l(textMutex_);
        if (st2 != status2_) { status2_ = st2; textNotify(kStatus2); }
        if (st != status_) { status_ = st; textNotify(kStatus); }
    }


    // ===== LinnStrument thread (user 2026-12-02; as linn.lights.js) ==============================
    // Messages go to the LinnStrument's own port (the sequencer client named "LinnStrument", port 0) through the MIDI
    // thread, 2 ms apart (as linnkit). Replies to queries (NRPN 299 = parameter) come back as NRPN on channel 1 through
    // this track's MIDI input (process() stores them in replyVal_).
    enum { kJobNone = 0, kJobSend, kJobDefault, kJobConfig, kJobFadersOn, kJobFadersOff };
    static constexpr int kSplitOn = 200, kSplitCur = 201, kSplitPoint = 202, kSpecial = 35, kRight = 100, kNoteLights = 247;
    static constexpr int kSlot = 2;
    // review MPE-3: once the plugin closes, nothing more is sent and nothing waits (a SEND of 600 messages held the
    // host's close for 1.2 s, SEND CONFIG for about 2 s)
    void linnOut(uint8_t a, uint8_t b, uint8_t c)
    {
        if (quit_.load(std::memory_order_relaxed)) return;
        linnRing_.push(a, b, c);
        wake_.post();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    void setNRPN(int prm, int value)
    {
        linnOut(0xB0, 99, (uint8_t)(prm >> 7)); linnOut(0xB0, 98, (uint8_t)(prm & 0x7F));
        linnOut(0xB0, 6, (uint8_t)(value >> 7)); linnOut(0xB0, 38, (uint8_t)(value & 0x7F));
        linnOut(0xB0, 101, 127); linnOut(0xB0, 100, 127);
    }
    // reads parameters (queries); false if any did not answer within timeoutMs
    bool linnRead(const std::vector<int>& prms, std::vector<int>& out, int timeoutMs = 600)
    {
        std::vector<unsigned> gen;
        for (int p : prms) gen.push_back(replyGen_[p].load(std::memory_order_acquire));
        for (int p : prms) setNRPN(299, p);
        out.assign(prms.size(), -1);
        for (int t = 0; t < timeoutMs && !quit_.load(); t += 10)
        {
            bool all = true;
            for (size_t i = 0; i < prms.size(); ++i)
            {
                if (replyGen_[prms[i]].load(std::memory_order_acquire) != gen[i]) out[i] = replyVal_[prms[i]].load(std::memory_order_relaxed);
                else all = false;
            }
            if (all) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
    void setLinnText(std::string& field, int idx, const std::string& t)
    {
        { std::lock_guard<std::mutex> l(linnTextMutex_); field = t; }
        textNotify(idx);
    }
    // the split values (on, current, point, left special, right special): dark columns and the FADERS state
    void applySplit(const std::vector<int>& v)
    {
        for (int c = 0; c < 25; ++c) dark_[c] = false;
        const int on = v[0], cur = v[1], sp = v[2];
        const bool lf = v[3] == 2, rf = v[4] == 2;
        if (on == 1 && sp >= 2 && sp <= 25)
        {
            if (lf) for (int c = 1; c < sp; ++c) dark_[c - 1] = true;
            if (rf) for (int c = sp; c <= 25; ++c) dark_[c - 1] = true;
        }
        else if (on == 0 && (cur == 1 ? rf : lf)) for (int c = 0; c < 25; ++c) dark_[c] = true;
        fadersShown_ = on == 1 && rf ? 1 : 0;
        fadersEcho_.store(true, std::memory_order_release);   // review MPE-5: the control thread echoes it (lastSeen_ is its own)
    }
    bool readSplit()
    {
        std::vector<int> v;
        const bool ok = linnRead({kSplitOn, kSplitCur, kSplitPoint, kSpecial, kSpecial + kRight}, v);
        if (ok) { applySplit(v); lastSplit_ = v; }
        else for (int c = 0; c < 25; ++c) dark_[c] = false;
        return ok;
    }
    // the colours of the 8 x 25 pads (row 0 nearest the player) for the current scale, mapping and settings
    void buildPattern(int col[8][25], int rows[8])
    {
        std::string st, mt;
        { std::lock_guard<std::mutex> l(textMutex_); st = scaleText_; mt = mapText_; }
        linn::Scl ls;
        scala::Scale sc;
        if (!linn::readScl(st, ls) || !scala::parseScl(st, sc)) { linn::readScl(kBuiltin12, ls); scala::parseScl(kBuiltin12, sc); }
        scala::Mapping map;
        const bool kbm = !mt.empty() && scala::parseKbm(mt, map);
        if (!kbm) map = scala::linearMapping(getInt(kRoot), get(kRootTune));
        const int limits[5] = {3, 5, 7, 11, 13};
        const std::vector<linn::Swatch> sw = linn::Painter(ls).swatches(getInt(kPattern), limits[std::max(0, std::min(4, getInt(kPrimes)))],
                                                                       getInt(kHarm) == 1, getInt(kSubharm) == 1);
        linn::rowStarts(getInt(kRowOffset), map.middleNote, getInt(kBottomLeft), rows);
        for (int r = 0; r < 8; ++r)
            for (int c = 0; c < 25; ++c)
            {
                const int note = rows[r] + c;
                int colour = linn::kOff;
                double cents = 0; int deg = 0;
                if (note >= 0 && note <= 127 && !dark_[c] && scala::keyCents(sc, map, note, cents, false, &deg) && deg >= 0 && deg < (int)sw.size())
                    colour = sw[(size_t)deg].colour;
                col[r][c] = colour;
            }
    }
    void paint(const int col[8][25])
    {
        for (int c = 1; c <= 25; ++c)
            for (int r = 0; r < 8; ++r) { linnOut(0xB0, 20, (uint8_t)c); linnOut(0xB0, 21, (uint8_t)r); linnOut(0xB0, 22, (uint8_t)col[r][c - 1]); }
    }
    // SEND (as linn.lights 'send'): MIDI setup of both splits, bend range, row layout, the pattern into slot 2, save
    void jobSend()
    {
        const bool split = readSplit();
        for (int base : {0, kRight})
        {
            setNRPN(base + 0, 1); setNRPN(base + 1, 1);
            for (int ch = 1; ch <= 16; ++ch) setNRPN(base + 1 + ch, ch == 1 ? 0 : 1);
            setNRPN(base + 20, 1); setNRPN(base + 24, 1); setNRPN(base + 39, 2); setNRPN(base + 25, 74);
            setNRPN(base + 27, 1); setNRPN(base + 28, 1);
        }
        setNRPN(19, 24); setNRPN(19 + kRight, 24);   // bend range 24 (scalaMPE reads X with 24 pads)
        int col[8][25], rows[8];
        buildPattern(col, rows);
        setNRPN(227, 13);                             // row offset: guitar tuning, the rows below
        for (int r = 0; r < 8; ++r) setNRPN(263 + r, std::max(0, std::min(127, rows[r])));
        setNRPN(kNoteLights, 9 + kSlot);
        paint(col);
        linnOut(0xB0, 23, kSlot);                     // saves the slot and all settings
        setLinnText(lightStatus_, kLightStatus, split ? "sent to LinnStrument" : "split not read: all lit");
    }
    void jobConfig()
    {
        std::string text;
        if (!mpc::readTextFile(mpc::contentPath("LinnStrument/linnstrument-globals.json"), text))
        { setLinnText(configStatus_, kConfigStatus, "settings file missing"); return; }
        int count = 0;
        size_t pos = 0;
        while ((pos = text.find("\"param\":", pos)) != std::string::npos)
        {
            const int prm = std::atoi(text.c_str() + pos + 8);
            const size_t vp = text.find("\"value\":", pos);
            if (vp == std::string::npos) break;
            const int val = std::atoi(text.c_str() + vp + 8);
            pos = vp + 8;
            if (prm < 200 || prm > 270 || prm == 234 || prm == 243 || prm == 245) continue;   // globals only, never these
            if (quit_.load(std::memory_order_relaxed)) return;   // review MPE-3
            setNRPN(prm, val);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            ++count;
        }
        linnOut(0xB0, 23, kSlot);   // save (re-saves light slot 2 and all settings)
        setLinnText(configStatus_, kConfigStatus, "sent " + std::to_string(count) + " settings, saved");
    }
    void jobFaders(bool on)
    {
        if (on) { setNRPN(kSplitOn, 1); setNRPN(kSpecial + kRight, 2); setNRPN(kRight + 1, 1); }
        else { setNRPN(kSpecial + kRight, 0); setNRPN(kSplitOn, 0); }
        for (int t = 0; t < 300 && !quit_.load(std::memory_order_relaxed); t += 10) std::this_thread::sleep_for(std::chrono::milliseconds(10));   // review MPE-3
        if (quit_.load(std::memory_order_relaxed)) return;
        if (!readSplit()) { setLinnText(configStatus_, kConfigStatus, "no answer from LinnStrument"); return; }
        setLinnText(configStatus_, kConfigStatus, fadersShown_.load() ? "faders on" : "faders off");
        std::vector<int> v;
        if (linnRead({kNoteLights}, v) && v[0] == 9 + kSlot)   // repaint so the fader columns are dark or lit
        {
            int col[8][25], rows[8];
            buildPattern(col, rows);
            paint(col);
            linnOut(0xB0, 23, kSlot);
        }
    }
    // about once a second: the split; on a change, repaint (unsaved) when slot 2 shows (as linn.lights' poll)
    void pollSplit()
    {
        std::vector<int> v;
        if (!linnRead({kSplitOn, kSplitCur, kSplitPoint, kSpecial, kSpecial + kRight, kNoteLights}, v)) return;
        const std::vector<int> sv(v.begin(), v.begin() + 5);
        if (sv == lastSplit_) return;
        lastSplit_ = sv;
        applySplit(sv);
        if (v[5] != 9 + kSlot) return;
        int col[8][25], rows[8];
        buildPattern(col, rows);
        paint(col);
    }
    void linnLoop()
    {
        auto lastPoll = std::chrono::steady_clock::now();
        auto lastFind = lastPoll - std::chrono::seconds(1);
        int client = -1;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            const int job = linnJob_.exchange(kJobNone);
            // review MPE-4: the client list is read every 500 ms, and at once for a job (it was read every 20 ms)
            const auto now = std::chrono::steady_clock::now();
            if (job != kJobNone || now - lastFind >= std::chrono::milliseconds(500))
            {
                lastFind = now;
                client = alsa::Output::findClient("LinnStrument");
                linnClient_.store(client);
            }
            if (client < 0)
            {
                if (job == kJobSend || job == kJobDefault) setLinnText(lightStatus_, kLightStatus, "LinnStrument not found");
                else if (job != kJobNone) setLinnText(configStatus_, kConfigStatus, "LinnStrument not found");
                continue;
            }
            switch (job)
            {
                case kJobSend: jobSend(); break;
                case kJobDefault: setNRPN(kNoteLights, 0); setLinnText(lightStatus_, kLightStatus, "LinnStrument lights on"); break;
                case kJobConfig: jobConfig(); break;
                case kJobFadersOn: jobFaders(true); break;
                case kJobFadersOff: jobFaders(false); break;
                default:
                    if (std::chrono::steady_clock::now() - lastPoll >= std::chrono::milliseconds(1000))
                    {
                        lastPoll = std::chrono::steady_clock::now();
                        pollSplit();
                    }
            }
        }
    }
    // the legend of the pattern on two lines of at most 31 characters (the framework's limit)
    void updateLegend()
    {
        const int limits[5] = {3, 5, 7, 11, 13};
        const std::string t = linn::Painter::legend(getInt(kPattern), limits[std::max(0, std::min(4, getInt(kPrimes)))],
                                                    getInt(kHarm) == 1, getInt(kSubharm) == 1);
        std::string a = t, b;
        if (t.size() > 31)
        {
            size_t cut = t.rfind(' ', 31);
            if (cut == std::string::npos || cut == 0) cut = 31;
            a = t.substr(0, cut);
            b = t.substr(cut + (t[cut] == ' ' ? 1 : 0));
            if (b.size() > 31) b = b.substr(0, 31);
        }
        if (!a.empty() && a.back() == ',') a.pop_back();
        setLinnText(legend1_, kLegend1, a);
        setLinnText(legend2_, kLegend2, b);
    }

    // ===== data =================================================================================
    // file lists (constant after construction)
    std::vector<scales::Entry> scales_, maps_;   // 0.3.0: entry 0 = the built-in 12-EDO / Linear
    bool haveFolder_ = false;
    // user 2026-12-12: the parked knobs (knob 1 / 2 of each row while the assign panel is open): their real Min / Max,
    // also written into a state saved meanwhile. parkLoad_: 1 = a loaded state was parked (loadMin_ / loadMax_), 2 = not
    static constexpr int kParkSlots = kSlots / 2, kParkMid = kValMax / 2;
    std::atomic<bool> parked_{false};
    std::atomic<int> parkLoad_{0};
    std::atomic<int> parkMin_[kParkSlots], parkMax_[kParkSlots], loadMin_[kParkSlots], loadMax_[kParkSlots];
    std::atomic<bool> stateLoaded_{false};   // 0.3.0: a state load: the restored knob values do not pick

    // tables: written by the control thread, read by the audio thread
    MpeTable tables_[3] = {};
    std::atomic<int> published_{0}, inUse_{0};
    std::atomic<bool> dirty_{false}, quit_{false}, slotsChanged_{false};
    const MpeTable* lastTable_ = nullptr;

    // audio-thread state
    Voice voices_[kMaxVoices];
    InCh in_[kInSlots];                                       // input channels 0-15, then the loop slots
    uint32_t clock_ = 0;
    bool lastDirect_ = true;                                  // the Input of the last block (Direct = default)

    // expression sources (audio thread -> control thread)
    std::atomic<float> srcX_[kMaxVoices], srcY_[kMaxVoices], srcZ_[kMaxVoices], fader_[8];
    std::atomic<bool> srcSeen_[kMaxVoices], faderSeen_[8];
    std::atomic<float> srcR_[kMaxVoices];                     // release velocity of the voice's last note-off (Direct)
    std::atomic<float> srcV_[kMaxVoices], srcN_[kMaxVoices];  // velocity and key of the voice's last note-on (MATRIX)
    std::atomic<bool> srcRSeen_[kMaxVoices];

    // shared texts and targets (textMutex_)
    std::mutex textMutex_;
    std::string scaleName_, scaleText_, mapName_, mapText_, scaleNameShown_ = "\x01", mapNameShown_ = "\x01";
    std::array<Slot, kRows> slots_;
    int asSlot_ = 0;   // the row the assign panel edits
    std::string status_, status2_, asStatus_;
    std::string scRowText_[kScRows], mpRowText_[kMpRows], prRowText_[kPrRows];
    std::string minText_[kSlots], maxText_[kSlots];
    std::array<std::string, kMaxVoices> trackNames_;
    bool namesKnown_ = false, populated_ = false;
    std::vector<PrEntry> prEntries_;
    flist::List sc_, mp_, pr_;

    // control-thread state
    float computed_[kNumAll], lastSeen_[kNumAll];
    float lastSent_[kRows][kMaxVoices];
    struct Glide { float target = -1.0f, step = 0.0f; int left = 0; float ms = 0.0f; };   // ms: a CV Out row's time left
    Glide glide_[kRows][kMaxVoices];
    std::atomic<bool> notify_[kNumAll];
    int notifyCursor_ = 0;
    bool listsDirty_ = true, textsDirty_ = true, prShowSlot_ = false;
    bool slotDirty_[kSlots];
    void allSlotsDirty() { for (bool& d : slotDirty_) d = true; textsDirty_ = true; }
    bool learnArmed_ = false, watching_ = false, populateReq_ = false, tracksReq_ = true;
    const PbApi* pb_ = nullptr;

    rt::MsgRing ring_;
    // LinnStrument (user 2026-12-02)
    static constexpr int kLinnParams = 300;
    rt::MsgRing linnRing_;                                    // LinnStrument thread -> MIDI thread
    std::atomic<int> linnClient_{-1}, linnJob_{0};
    std::atomic<int> replyVal_[kLinnParams];
    std::atomic<unsigned> replyGen_[kLinnParams];
    std::atomic<bool> fadersEcho_{false};   // review MPE-5: the LinnStrument thread asks the control thread for an echo
    int nr_[3] = {0, 0, 0};                                   // audio thread: NRPN reply being received
    int nrOpen_ = 0;   // audio thread: 0 none, 1 after CC 99, 2 after 98 (CC 6 is NRPN data), 3 after 6 (waits for 38)
    bool dark_[25] = {};                                      // LinnStrument thread: fader columns left dark
    std::vector<int> lastSplit_;
    std::atomic<int> fadersShown_{0};
    bool legendDirty_ = true;
    std::mutex linnTextMutex_;
    std::string legend1_, legend2_, lightStatus_, configStatus_;
    std::thread linnThread_;
    // direct input (0.2.0): input thread -> audio thread, with the arrival time (gestureSeq: the recording position)
    rt::TimedRing inRing_;
    std::atomic<bool> inConnected_{false};
    std::thread inThread_;
    rt::Wakeup wake_;
    alsa::Output alsa_;
    char clientName_[48] = {};
    islot::Slot slot_;   // review PS-14 / MPE-7: the instance number, given back after the destructor
    std::thread midiThread_, ctlThread_, sendThread_;
    seqbus::Client seqBus_;   // seqSwitch

    // ---- gestureSeq: the recorder ----
    // audio thread
    const MpeTable* curT_ = nullptr;
    int count_ = 1;
    float velScale_ = 1.0f;
    bool sent_ = false;
    double sr_ = 44100.0, bpm_ = 120.0, qps_ = 0, stepQ_ = 0.25, dU_ = 0, base_ = 0, expectPpq_ = 0, anchorQ_ = 0;
    double recPos_ = 0, lastLp_ = 0, segStart_ = 0;
    int frames_ = 0, lastRate_ = -1, curOff_ = 0;
    bool afterWrap_ = false;   // the next loop range starts at 0 (a note at step 1 plays after the wrap)
    bool playing_ = false, wasPlaying_ = false, playOn_ = true, silent_ = false, curEmpty_ = true, jumped_ = false;
    bool btnInit_ = false, segOpen_ = false;
    uint64_t sampleCount_ = 0;
    rt::SampleClock sclock_;
    const StoreSlot* store_ = nullptr;
    const gs::Seq* curSeq_ = nullptr;
    uint64_t curUid_ = 0;
    uint32_t lastGen_ = 0;
    int eng_ = 0, pendSeq_ = 0, len_ = 0, recMode_ = 0, armed_ = 0, pendLen_ = 0, stickyStatus_ = 0;
    int64_t passIdx_ = 0;
    uint32_t takeId_ = 0, pendTake_ = 0;
    size_t noteCur_ = 0, fadCur_ = 0;
    LoopNote loop_[kLoopSlots];
    bool liveMute_[gs::kFaders] = {};
    uint8_t latchMask_ = 0;
    float btnSeen_[kNumParams - kSequence];
    Item items_[kMaxItems];
    uint32_t rngState_ = 0x9E3779B9u;
    // the take buffer (audio thread writes; the control thread reads closed segments)
    std::unique_ptr<gs::TNote[]> tNotes_;
    std::unique_ptr<gs::TEv[]> tEvs_;
    std::unique_ptr<gs::TFad[]> tFads_;
    uint32_t tn_ = 0, te_ = 0, tf_ = 0;
    int openTake_[16];
    struct Held { int ch, key, vel; };
    Held held_[16];
    int heldN_ = 0;
    gs::Segment seg_;
    gs::Segment segRing_[kSegRing];
    std::atomic<uint32_t> segHead_{0}, segTail_{0};
    uint64_t recorded_ = 0;
    bool dropStop_ = false;   // review GS-7: a segment was dropped (ring full): stop recording at the end of the block
    std::atomic<uint64_t> consumed_{0};
    std::atomic<int> statusCode_{0}, undoReq_{0};
    std::atomic<const gs::Seq*> hz_[kLoopSlots];             // loop notes' sequences (hazards)
    // the store (control thread; storeMutex_ also for the UI thread's save / load)
    StoreSlot stSlots_[3];
    std::atomic<int> stPub_{0}, stUse_{0};
    std::atomic<uint32_t> storeUsed_{0};
    std::mutex storeMutex_;
    gs::SeqPtr master_[gs::kSeqs];
    std::vector<gs::SeqPtr> retired_, undo_;
    gs::SeqPtr preTake_;
    uint64_t uidCounter_ = 0;
    uint32_t genCounter_ = 0, preTakeId_ = 0;
    int edSeq_ = 0, undoSeen_ = 0, statusShown_ = -1;
    bool stepsEchoReq_ = true, storeInit_ = false;
    std::vector<gs::Seq> staged_;
    bool stagePending_ = false;
    // the SEQ page (control thread, seq_page.inc)
    struct STouch { bool down = false, cancelled = false, dragged = false; float x = 0, y = 0, x0 = 0, y0 = 0; double t0 = 0; };
    std::mutex seqTextMutex_;                 // seqText_ and keyLab_ (formatValue runs on the UI thread)
    std::string seqText_[5], keyLab_[128];
    int nRows_ = 0, rowKey_[128] = {}, keyRow_[128] = {};
    float keyCents_[128] = {}, lastStep_ = 100, rowY_[kRowsN + 1] = {};
    int16_t keyDeg_[128] = {}, keyOct_[128] = {};
    bool rowsInit_ = false, viewDirty_ = true, pasteArmed_ = false;
    STouch touch_[3];
    float tSeen_[6] = {};
    double ctlMs_ = 0, lastRollUpMs_ = -1e9;
    double bitFlashMs_ = -1;   // when the paste / clear flash was set or first seen (control thread); -1 none
    std::vector<uint32_t> sel_;               // the selected notes' ids, sorted
    uint32_t nextId_ = 0;
    int viewStart_ = 0, pageSeq_ = -1;
    uint64_t pageUid_ = 0;
    gs::SeqPtr gBase_;                        // the sequence before the gesture
    gs::Note gOrig_;
    int gMode_ = 0, gEraseRow_ = 0, gDRow_ = 0, gView0_ = 0, gZoom0_ = 1, gAxis_ = 0, gLow0_ = 0;   // gMode_: 2 note, 4 box, 5 erase
    bool gStepped_ = false, gWasSel_ = false, gGroup_ = false;
    float gDSt_ = 0, gEraseX_ = 0, gBox_[4] = {};
    bool slotUsed_[kShownN] = {};
    uint32_t slotId_[kShownN] = {};
    float labWant_[kLabEnd - kOctLab0];
    std::atomic<bool> selAny_{false}, pageMsg_{false};   // UI thread texts: something selected; the memory-full text
    double pageMsgMs_ = -1;
    int noteSelPrev_ = 1;
    uint32_t gHitId_ = 0;                     // the note under the finger
    std::atomic<bool> seqBaseReq_{true};      // read the SEQ page's buttons and knobs as they are (no touch)
    std::atomic<int> edSeqA_{0};              // edSeq_ for the audio thread (the playhead)
    std::atomic<float> playLp_{-1.0f};
    std::atomic<int> recModeShown_{0}, armedShown_{0};
    std::atomic<int> engA_{0}, bitWaitA_{0};   // BITS page: the playing bit, the waiting bit (0 none, 1-32)
    double barQ_ = 4.0;                       // quarters per bar (the bar-line switch)
    double pendBarQ_ = 0.0;                   // the song position of the bar line where the waiting bit starts
    double nextBarQ() const { return std::ceil(ppqAt(0) / barQ_ - 1e-9) * barQ_; }   // the next bar line (or this one)
    // the preview: 3 slots (control thread writes, audio thread plays)
    PrevSlot prevSlots_[3];
    std::atomic<int> prevPub_{0}, prevUse_{0};
    uint32_t prevCount_ = 0;
    // audio thread
    const PrevSlot* prevP_ = nullptr;
    uint32_t prevSeen_ = 0;
    size_t prevK_ = 0;
    double prevPos_ = 0;
    bool prevOn_ = false;
    int prevLift_ = 0;

#include "seq_page.inc"

#ifdef GESTURESEQ_TEST
public:
    std::mutex testMutex_;
    std::vector<std::array<uint8_t, 3>> testLog_, testLinn_;
    struct TestSet { int track, id; float value; };
    std::vector<TestSet> testSets_;
    const MpeTable& tableForTest() { return tables_[published_.load()]; }
    void testLinnJob(int job) { linnClient_.store(99); if (job == 1) jobSend(); else if (job == 3) jobConfig(); }
    int testReply(int prm) { return replyVal_[prm].load(); }
    void testPattern(int col[8][25], int rows[8]) { buildPattern(col, rows); }
    void testLegend() { updateLegend(); }
    void testSetBridge(const PbApi* api) { pb_ = api; tracksReq_ = true; }
    // the direct input: a message as the input thread queues it; the connection state the status shows
    void testDirect(uint8_t a, uint8_t b, uint8_t c) { inRing_.push(a, b, c, testClock_ ? testTimeOf(sampleCount_) : rt::monoNs()); }
    // gestureSeq: a steady test clock (sample n is at 1 s + n / rate), a direct message at a given sample
    bool testClock_ = false;
    struct TestOut { uint64_t block; std::array<uint8_t, 3> m; };
    bool testOutOn_ = false;
    std::vector<TestOut> testOut_;   // the audio thread's messages with their block's first sample
    int64_t testTimeOf(uint64_t sample) const { return (int64_t)((double)sample * 1e9 / sr_) + 1000000000LL; }
    void testDirectAt(uint8_t a, uint8_t b, uint8_t c, uint64_t sample) { inRing_.push(a, b, c, testTimeOf(sample) + 500); }
    uint64_t testSample() const { return sampleCount_; }
    void testStore() { storePass(); }
    gs::SeqPtr testSeq(int q) { std::lock_guard<std::mutex> l(storeMutex_); return master_[q]; }
    int testRecMode() const { return recMode_; }
    uint64_t testPending() const { return recorded_ - consumed_.load(); }   // review GS-7: recorded, not yet merged
    int testArmed() const { return armed_; }
    // the SEQ page
    void testPut(int q, gs::Seq v)
    {
        auto p = std::make_shared<gs::Seq>(std::move(v));
        giveIds(*p);
        p->uid = ++uidCounter_;
        std::lock_guard<std::mutex> l(storeMutex_);
        master_[q] = p;
        publish();
        if (q == edSeq_) stepsEchoReq_ = true;
    }
    std::vector<uint32_t> testSel() const { return sel_; }
    int testFirstSel() const { return firstSel(); }
    std::string testKeyLab(int k) { std::lock_guard<std::mutex> l(seqTextMutex_); return keyLab_[k]; }
    int testViewStart() const { return viewStart_; }
    int testRows() const { return nRows_; }
    int testViewLow() const { return viewLow(); }
    float testRowY(int r) const { return rowY_[r]; }
    size_t testUndoSize() const { return undo_.size(); }
    // review GS-6: a bit, an UNDO step and a publish, as the control thread does them
    void testSetSeq(int q, gs::SeqPtr p) { std::lock_guard<std::mutex> l(storeMutex_); master_[q] = std::move(p); }
    void testPushUndo(gs::SeqPtr p) { undo_.push_back(std::move(p)); }
    void testPublish() { std::lock_guard<std::mutex> l(storeMutex_); publish(); }
    const gs::Seq* testUndoAt(size_t k) { return undo_[k].get(); }
    bool testPasteArmed() const { return pasteArmed_; }
    float testPlayLp() const { return playLp_.load(); }
    void testScale(const std::string& text) { { std::lock_guard<std::mutex> l(textMutex_); scaleName_ = "t"; scaleText_ = text; } rebuild(); }
    int testRowOfKey(int key) const { return keyRow_[key]; }
    // shown row labels (value below 1): octave prefixes (regular + bold), degree numbers
    int testOctShown() const { int n = 0; for (int i = kOctLab0; i < degLab0(1); ++i) n += computed_[i] >= 0 && computed_[i] < 1 ? 1 : 0; return n; }
    int testDegShown() const { int n = 0; for (int i = degLab0(1); i < kLabEnd; ++i) n += computed_[i] >= 0 && computed_[i] < 1 ? 1 : 0; return n; }
    int testEng() const { return eng_; }
    double testLoopPos() const { return lastLp_; }
    void testDirectConnected(bool on) { inConnected_.store(on); }
    void testAssign(int s, int inst, int idv, const char* name)
    {
        { std::lock_guard<std::mutex> l(textMutex_); slots_[(size_t)s].inst = inst; slots_[(size_t)s].id = idv; slots_[(size_t)s].name = name; }
        slotsChanged_.store(true);
    }
    std::string testText(int i) { std::string s; formatValue(i, get(i), s); return s; }
    void testCvPass(float dt) { bridgePass(true, dt); }   // Direct CV (2026-12-28)
    bool testCvOn() const { return cv_.on.load(); }
    bool testCvPosted() const { return cv_.posted(); }
    void testPickParam(int e) { pickParam(e); }   // insert effects (2026-12-26)
    std::vector<std::string> testPrNames() { std::lock_guard<std::mutex> l(textMutex_); std::vector<std::string> v; for (auto& e : prEntries_) v.push_back(e.name); return v; }   // CV list (2026-12-28)
    std::string testPrLit() { for (int r = 0; r < kPrRows; ++r) if (getBool(kPrSel0 + r)) return testText(kPrRow0 + r); return "-"; }
    std::pair<int, int> testSlotTarget(int s) { std::lock_guard<std::mutex> l(textMutex_); const Slot& x = slots_[(size_t)s]; return x.on() ? std::make_pair(x.inst, x.id) : std::make_pair(-1, -1); }
    void testShowSlot() { prShowSlot_ = true; listReq_ = true; }
    static constexpr int kTestMin0 = kMin0, kTestMax0 = kMax0, kTestScTX = kScTX, kTestScRow0 = kScRow0,
                         kTestScSel0 = kScSel0, kTestStatus = kStatus, kTestAsBtn0 = kAsBtn0, kTestAsOpen = kAsOpen,
                         kTestPrTX = kPrTX, kTestPrRow0 = kPrRow0, kTestVoices = kVoices, kTestNum = kNumAll,
                         kTestLearn = kLearn, kTestAsOn0 = kAsOn0, kTestMpTX = kMpTX, kTestMpSel0 = kMpSel0, kTestAsName0 = kAsName0, kTestOutCC0 = kOutCC0, kTestStatus2 = kStatus2, kTestUnlink = kUnlink, kTestSmooth = kSmooth, kTestPattern = kPattern, kTestRowOffset = kRowOffset, kTestLegend1 = kLegend1, kTestInput = kInput, kTestRMin0 = kRMin0, kTestRMax0 = kRMax0, kTestRAsOn0 = kRAsOn0, kTestNumParams = kNumAll, kTestRelCC = kRelCC, kTestOneTrk = kOneTrk, kTestScName = kScName, kTestMpName = kMpName,
                         kTestSequence = kSequence, kTestSteps = kSteps, kTestRate = kRate, kTestRec = kRec, kTestDub = kDub, kTestPlay = kPlay, kTestStop = kStop, kTestSnap = kSnap, kTestUndo = kUndo, kTestSeqStatus = kSeqStatus, kTestMpcJump = kMpcJump, kTestPreview = kPreview, kTestBegTrim = kBegTrim,
                         kTestBitCur = kBitCur, kTestBitWait = kBitWait, kTestBitPick = kBitPick, kTestBitFlash = kBitFlash, kTestSeqCopy = kSeqCopy, kTestSeqPaste = kSeqPaste, kTestSeqClear = kSeqClear,
                         kTestSrOpen = kSrOpen, kTestKbdX = kKbdX, kTestKbdDig = kKbdDig, kTestSrText = kSrText, kTestSrEmpty = kSrEmpty, kTestSrNoMatch = kSrNoMatch,
                         kTestAsTarget = kAsTarget, kTestTgtOn = kTgtOn, kTestAsLayer = kAsLayer, kTestLayerOn = kLayerOn;
#endif
};

MPC_PLUGIN_ENTRY(GestureSeq)
