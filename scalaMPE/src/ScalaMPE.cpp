// scalaMPE - an MPC instrument plugin by blackdingus
//
// What it does
//   A silent instrument for a LinnStrument in channel-per-note (MPE) mode. Input Direct (default, 0.2.0): it reads the
//   LinnStrument itself through its own ALSA sequencer input (the real release velocity arrives this way; the MPC
//   track input gives 64); from the track it takes only the MPC's All Notes Off. Input Track: put it on a track whose
//   MIDI input is the LinnStrument (channel All, MIDI Monitor In), as in 0.1.0. It folds the per-note channels (2-16) onto 1-4 voices and
//   sends each voice out of its own ALSA MIDI port ("scalaMPE MIDI Out") on channel 1..4, as the nearest 12-TET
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
#include "../../common/search_kbd.h"   // the PARAM list search (user 2026-12-16)
#include "../../common/mod_matrix.h"   // the MATRIX rows (user 2026-12-17)
#include "linn_lights.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstring>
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
    // 0.3.0 (user 2026-12-06): the names in use, shown by the Scale and Mapping cells (the knobs are list entries 1-64)
    kScName = kRAsName0 + 2, kMpName,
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

} // namespace

class ScalaMPE : public mpc::Plugin
{
public:
    ScalaMPE() : mpc::Plugin(makeInfo())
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
        disp("scname", "Scale Name");                                             // 0.3.0
        disp("mpname", "Mapping Name");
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
        // automation targets: the Q-Link controls (user 2026-12-12); the assign panel, the lists, the touch
        // pads and the texts are not automatable
        keepauto::apply(params_, {
            "Velocity", "Root", "Root Tune", "Bend Up", "Bend Down", "Curve", "Voices", "First Track", "Scale",
            "Mapping", "X# Min", "Y# Min", "Z# Min", "F#.# Min", "X# Max", "Y# Max", "Z# Max", "F#.# Max",
            "R# Min", "R# Max", "F# CC", "Smooth", "Pattern", "Primes", "Harm", "Subharm", "Bottom-Left",
            "Row Offset", "Input",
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

        pb_ = pb_load();
        const int n = slot_.take(g_instances);
        if (n == 0) std::snprintf(clientName_, sizeof clientName_, "scalaMPE");
        else        std::snprintf(clientName_, sizeof clientName_, "scalaMPE %d", n + 1);
        midiThread_ = std::thread([this] { midiLoop(); });
#ifndef SCALAMPE_TEST
        inThread_ = std::thread([this] { inLoop(); });
        ctlThread_ = std::thread([this] { ctlLoop(); });   // the tests call ctlTick() themselves
        sendThread_ = std::thread([this] { sendLoop(); });   // review MPE-6 / DM-2: the modulation on its own thread
        linnThread_ = std::thread([this] { linnLoop(); });
#endif
    }

    ~ScalaMPE() override
    {
        quit_.store(true);
        wake_.post();
        cv_.post();
        if (midiThread_.joinable()) midiThread_.join();
        if (ctlThread_.joinable()) ctlThread_.join();
        if (sendThread_.joinable()) sendThread_.join();
        if (linnThread_.joinable()) linnThread_.join();
        if (inThread_.joinable()) inThread_.join();
    }

    void prepare(double, int) override {}

    // Audio thread, after resume or a state load: release every voice.
    void reset() override
    {
        for (int v = 0; v < kMaxVoices; ++v) if (voices_[v].active) releaseVoice(v);
        for (InCh& c : in_) c = InCh();
        wake_.post();
    }

    void process(mpc::ProcessContext& ctx) override
    {
        const dcv::BlockEnd cvEnd{cv_};
        // Outputs are already zeroed: this plugin makes no sound.
        const MpeTable& t = acquireTable();
        const int count = std::max(1, std::min(kMaxVoices, getInt(kVoices)));
        bool sent = false;
        // fewer voices: release the ones above
        for (int v = count; v < kMaxVoices; ++v) if (voices_[v].active) { releaseVoice(v); sent = true; }
        // a new table: the held voices follow it
        if (&t != lastTable_)
        {
            lastTable_ = &t;
            for (int v = 0; v < count; ++v) if (voices_[v].active) { sendBend(v, bendFor(t, v)); sent = true; }
        }
        const float velScale = get(kVelocity) * 0.01f;
        const bool direct = getInt(kInput) == 0;
        // Input changed: the held notes' note-offs would come from the other input, so release them now
        if (direct != lastDirect_)
        {
            lastDirect_ = direct;
            for (int v = 0; v < kMaxVoices; ++v) if (voices_[v].active) { releaseVoice(v); sent = true; }
            for (InCh& c : in_) c = InCh();
        }
        // the track: everything (Track), or only the MPC's All Notes Off (Direct; user 2026-12-05)
        for (int i = 0; i < ctx.numMidiEvents; ++i)
        {
            const mpc::MidiEvent& e = ctx.midi[i];
            const int type = e.data[0] & 0xF0;
            if (direct && !(type == 0xB0 && (e.data[1] == 120 || e.data[1] == 123))) continue;
            sent |= handle(t, e.data, false, velScale, count);
        }
        // the direct input (queued by the input thread); in Track mode it is emptied and dropped
        uint8_t m[3];
        while (inRing_.pop(m)) if (direct) sent |= handle(t, m, true, velScale, count);
        if (sent) wake_.post();
    }

    // One MIDI message from the LinnStrument (or the MPC's All Notes Off). direct: from the ALSA input, so a note-off
    // carries the real release velocity. Returns true if something was queued for the output.
    bool handle(const MpeTable& t, const uint8_t* d, bool direct, float velScale, int count)
    {
        bool sent = false;
        {
            const int type = d[0] & 0xF0, ch = d[0] & 0x0F;
            if (type == 0x90 && d[2] > 0) { noteOn(t, ch, d[1], d[2], velScale, count); sent = true; }
            else if (type == 0x80 || type == 0x90)
            {
                const int v = in_[ch].voice;
                if (v >= 0 && voices_[v].key == d[1])
                {
                    // release velocity (Direct only, user 2026-12-05): to the note-off and the R source (held)
                    const int rv = direct && type == 0x80 ? d[2] : 0;
                    if (direct)
                    {
                        srcR_[v].store(rv / 127.0f, std::memory_order_relaxed);
                        srcRSeen_[v].store(true, std::memory_order_release);
                        lastLift_.store(v, std::memory_order_release);
                    }
                    releaseVoice(v, rv, direct && type == 0x80);
                    sent = true;
                }
            }
            else if (type == 0xE0)
            {
                in_[ch].bend = (d[1] | (d[2] << 7)) - 8192;
                const int v = in_[ch].voice;
                if (v >= 0)
                {
                    sendBend(v, bendFor(t, v));
                    srcX_[v].store(std::max(0.0f, std::min(1.0f, (pads(in_[ch].bend) + kSlidePads) / (2 * kSlidePads))), std::memory_order_relaxed);
                    sent = true;
                }
            }
            else if (type == 0xD0)
            {
                in_[ch].at = d[1];
                const int v = in_[ch].voice;
                if (v >= 0) { sendAt(v, in_[ch].at); srcZ_[v].store(in_[ch].at / 127.0f, std::memory_order_relaxed); sent = true; }
            }
            else if (type == 0xB0)
            {
                const int cc = d[1], val = d[2];
                if (cc == 120 || cc == 123)
                {
                    for (int v = 0; v < kMaxVoices; ++v) if (voices_[v].active) releaseVoice(v);
                    for (int v = 0; v < count; ++v) ring_.push((uint8_t)(0xB0 | v), 123, 0);
                    sent = true;
                }
                else if (cc == 74 && ch != 0)
                {
                    in_[ch].cc74 = val;
                    const int v = in_[ch].voice;
                    if (v >= 0) { sendCC74(v, val); srcY_[v].store(val / 127.0f, std::memory_order_relaxed); sent = true; }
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
                    const int out = getInt(kOutCC0 + cc - 1);
                    if (out >= 0) for (int v = 0; v < count; ++v) ring_.push((uint8_t)(0xB0 | v), (uint8_t)out, (uint8_t)val);
                    fader_[cc - 1].store(val / 127.0f, std::memory_order_relaxed);
                    faderSeen_[cc - 1].store(true, std::memory_order_relaxed);
                    sent = true;
                }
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
        if (parked_.load())   // user 2026-12-12: saved while the assign panel is open: the real Min / Max of the parked knobs
        {
            for (int j = 0; j < kParkSlots; ++j) { put32(out, (uint32_t)parkMin_[j].load()); put32(out, (uint32_t)parkMax_[j].load()); }
            out.insert(out.end(), {'P', 'R', 'K', '1'});
        }
    }

    void loadExtraState(const uint8_t* data, size_t size) override
    {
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
        int inCh = -1, key = -1, note = 0;
        int bend = INT_MIN, cc74 = -1, at = -1;   // last sent (INT_MIN / -1: unknown)
        uint32_t started = 0, released = 0;
    };
    struct InCh { int bend = 0, cc74 = 64, at = 0, voice = -1; };

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "scalaMPE";
        info.vendor       = "blackdingus";   // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);
        info.version      = 600;   // 0.6.0 = plugin.json (review MPE-13; user 2026-12-19)
        info.isInstrument = true;
        info.numInputs    = 0;
        info.numOutputs   = 2;
        info.tailSamples  = 1;               // silent
        return info;
    }
    static constexpr char kUid[5] = "BxSm";

    static std::string id(int s) { return std::to_string(s + 1); }
    void disp(const char* idv, const char* name) { addParam(mpc::floatParam(idv, name, 0.0f, 1.0f, 0.0f, "", 2)); }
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
    // a free voice released longest ago; all held: the one started longest ago (user, 2026-12-01)
    int pickVoice(int count) const
    {
        int best = -1, oldest = 0;
        for (int v = 0; v < count; ++v)
        {
            if (!voices_[v].active) { if (best < 0 || voices_[v].released < voices_[best].released) best = v; }
            else if (voices_[v].started < voices_[oldest].started) oldest = v;
        }
        return best >= 0 ? best : oldest;
    }
    void noteOn(const MpeTable& t, int ch, int key, int vel, float velScale, int count)
    {
        if (in_[ch].voice >= 0) releaseVoice(in_[ch].voice);
        const int note = t.note[key];
        if (note < 0) return;
        const int v = pickVoice(count);
        if (voices_[v].active) releaseVoice(v);   // steal
        Voice& w = voices_[v];
        w.active = true; w.inCh = ch; w.key = key; w.note = note; w.started = ++clock_;
        in_[ch].voice = v;
        sendBend(v, bendFor(t, v));
        sendCC74(v, in_[ch].cc74);
        sendAt(v, in_[ch].at);
        srcX_[v].store(std::max(0.0f, std::min(1.0f, (pads(in_[ch].bend) + kSlidePads) / (2 * kSlidePads))), std::memory_order_relaxed);
        srcY_[v].store(in_[ch].cc74 / 127.0f, std::memory_order_relaxed);
        srcZ_[v].store(in_[ch].at / 127.0f, std::memory_order_relaxed);
        srcV_[v].store(vel / 127.0f, std::memory_order_relaxed);   // MATRIX sources Velocity and Note (user 2026-12-17)
        srcN_[v].store(key / 127.0f, std::memory_order_relaxed);
        srcSeen_[v].store(true, std::memory_order_relaxed);
        lastVoice_.store(v, std::memory_order_release);
        int ov = (int)std::lround(vel * velScale);
        ov = ov < 1 ? 1 : (ov > 127 ? 127 : ov);
        ring_.push((uint8_t)(0x90 | v), (uint8_t)note, (uint8_t)ov);
    }
    // lifted: vel is the real release velocity of a finger (not a stolen or stopped note), so it can also go out as CC 119
    void releaseVoice(int v, int vel = 0, bool lifted = false)
    {
        Voice& w = voices_[v];
        if (!w.active) return;
        if (lifted && getInt(kRelCC)) ring_.push((uint8_t)(0xB0 | v), kRelCCNumber, (uint8_t)vel);
        ring_.push((uint8_t)(0x80 | v), (uint8_t)w.note, (uint8_t)vel);
        w.active = false;
        w.released = ++clock_;
        if (w.inCh >= 0 && in_[w.inCh].voice == v) in_[w.inCh].voice = -1;
        w.inCh = -1;
    }
    void sendBend(int v, int bend)
    {
        if (bend == voices_[v].bend) return;
        const int x = bend + 8192;
        ring_.push((uint8_t)(0xE0 | v), (uint8_t)(x & 0x7F), (uint8_t)(x >> 7));
        voices_[v].bend = bend;
    }
    void sendCC74(int v, int val)
    {
        if (val == voices_[v].cc74) return;
        ring_.push((uint8_t)(0xB0 | v), 74, (uint8_t)val);
        voices_[v].cc74 = val;
    }
    void sendAt(int v, int val)
    {
        if (val == voices_[v].at) return;
        ring_.push((uint8_t)(0xD0 | v), (uint8_t)val, 0);
        voices_[v].at = val;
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
            while (ring_.pop(m)) { deliver(m); ++n; }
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
#ifdef SCALAMPE_TEST
        std::lock_guard<std::mutex> l(testMutex_);
        testLinn_.push_back({m[0], m[1], m[2]});
#endif
    }
    void deliver(const uint8_t* m)
    {
        alsa_.send(m);
#ifdef SCALAMPE_TEST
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
            while (in.read(m)) inRing_.push(m[0], m[1], m[2]);
            in.wait(20);   // wakes as soon as the LinnStrument sends; 20 ms at most, for quit and the device search
        }
        in.close();
    }

    // ===== control thread =======================================================================
    static constexpr int kTickMs = 10, kNotifyTicks = 5, kMaxNotify = 30;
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
        if (dirty_.exchange(false)) rebuild();
        uiPass();
#ifdef SCALAMPE_TEST
        if (pb_) bridgePass();   // the tests drive the sends here; otherwise sendLoop does
#endif
        if (tick % 5 == 0) { learnPass(); fetchPass(); }
        fxWatch(tick);   // insert effects: gone or back (user 2026-12-26)
        listPass();   // the PARAM list for voice 1's track, TARGET, LAYER and the search (user 2026-12-16)
        refreshTexts();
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
        int sent = 0, i = notifyCursor_;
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
        if (in == PB_INST_PLUG && std::strcmp(pn, "scalaMPE") == 0) return;   // our own knobs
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
#ifdef SCALAMPE_TEST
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
    InCh in_[16];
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
    int nr_[3] = {0, 0, 0};
    int nrOpen_ = 0;   // audio thread: 0 none, 1 after CC 99, 2 after 98 (CC 6 is NRPN data), 3 after 6 (waits for 38)                                   // audio thread: NRPN reply being received
    bool dark_[25] = {};                                      // LinnStrument thread: fader columns left dark
    std::vector<int> lastSplit_;
    std::atomic<int> fadersShown_{0};
    bool legendDirty_ = true;
    std::mutex linnTextMutex_;
    std::string legend1_, legend2_, lightStatus_, configStatus_;
    std::thread linnThread_;
    // direct input (0.2.0): input thread -> audio thread
    rt::MsgRing inRing_;
    std::atomic<bool> inConnected_{false};
    std::thread inThread_;
    rt::Wakeup wake_;
    alsa::Output alsa_;
    char clientName_[48] = {};
    islot::Slot slot_;   // review PS-14 / MPE-7: the instance number, given back after the destructor
    std::thread midiThread_, ctlThread_, sendThread_;

#ifdef SCALAMPE_TEST
public:
    std::mutex testMutex_;
    std::vector<std::array<uint8_t, 3>> testLog_, testLinn_;
    struct TestSet { int track, id; float value; };
    std::vector<TestSet> testSets_;
    const MpeTable& tableForTest() { return tables_[published_.load()]; }
    void testLinnJob(int job) { linnClient_.store(99); if (job == 1) jobSend(); else if (job == 3) jobConfig(); }
    void testQuit() { quit_.store(true); }   // review MPE-3: as the destructor's first step
    unsigned testEntriesBuilds() const { return entriesBuilds_; }   // review MPE-6
    void testListReq() { listReq_ = true; }
    int testReply(int prm) { return replyVal_[prm].load(); }
    void testPattern(int col[8][25], int rows[8]) { buildPattern(col, rows); }
    void testLegend() { updateLegend(); }
    void testSetBridge(const PbApi* api) { pb_ = api; tracksReq_ = true; }
    // the direct input: a message as the input thread queues it; the connection state the status shows
    void testDirect(uint8_t a, uint8_t b, uint8_t c) { inRing_.push(a, b, c); }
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
                         kTestSrOpen = kSrOpen, kTestKbdX = kKbdX, kTestKbdDig = kKbdDig, kTestSrText = kSrText, kTestSrEmpty = kSrEmpty, kTestSrNoMatch = kSrNoMatch,
                         kTestAsTarget = kAsTarget, kTestTgtOn = kTgtOn, kTestAsLayer = kAsLayer, kTestLayerOn = kLayerOn;
#endif
};

MPC_PLUGIN_ENTRY(ScalaMPE)
