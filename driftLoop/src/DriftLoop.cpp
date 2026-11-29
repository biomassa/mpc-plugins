// driftLoop - a free-running (not tempo-synced) 4-voice looper instrument for the MPC, by blackdingus.
//
// Loosely based on the Max patch oual_qroccss (Philip Meyer, 2024, after an anonymous 2007 original).
// Decisions: see PLAN.md. MVP = barebones player (no live input, no effects yet).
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

#include <bungee/Bungee.h>   // Bungee Basic (MPL-2.0), third_party/bungee: the Stretch mode
#include "DriftFx.h"          // per-voice effects (user 2026-11-29)

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <map>
#include <sys/stat.h>

namespace {

constexpr int kVoices = 4;
constexpr int kCols = 240;            // waveform columns (skin: 5 px each)
constexpr int kLevels = 40;           // heights per column film strip (per colour)
constexpr int kListRows = 10;         // rows of the sample list panel
constexpr float kMinLoopSec = 0.050f; // user: shortest loop 50 ms
constexpr float kGateSec = 0.010f;    // gate fade (no click on pad on/off)
constexpr int kEnvPts = 16;           // user: envelope with 2-16 breakpoints
constexpr int kEnvCols = 150;         // envelope page columns (skin: 8 px each)
constexpr int kEnvLevels = 80;        // heights per envelope column film strip
const float kEnvRates[7] = {0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};   // envelope cycles per loop

// per-voice field order (the same for the mirrors)
enum VField { fStart = 0, fLen, fSpeed, fLevel, fPan, fRand, fSnap, fDir, fSample, fMode, fEntry, kVF };
// per-voice effect fields (user 2026-11-29, PLAN.md "Effects"); the same order for the mirrors
// resonator fields (user 2026-11-29, PLAN.md "Resonator"); Reso Width shows Width (Stereo) or Balance (Mono)
enum ResField { rOn = 0, rModel, rPitch, rStruct, rBright, rDamp, rPos, rWidth, rMix, rOut, rBal, kRF };
enum FxField
{
    xFiltOn = 0, xMorph, xCutoff, xReso, xFDrive,
    xDriveOn, xDrive, xDType, xDTone, xDirtMix,
    xCrushOn, xCrush, xDither, xSrrOn, xSrr, xJitter,
    xAmOn, xAmDepth, xAmRate, xAmShape, xAmTrack,
    xDlyOn, xDTime, xDFb, xDlyTone, xDMix, xWow, xFlutter, xSat, xPing,
    xDWidth,   // user 2026-11-29 (after the first MPC test)
    kFXF
};

enum ParamIndex
{
    kMaster = 0,       // parameter 0: harmless (the host nudges it on load)
    kFocus,            // focused voice 1-4 (the last touched pad or marker)
    kTuning,           // index into Content/Scales
    kLearn,            // LEARN: the next 4 notes become the notes of voices 1-4 (user 2026-11-29)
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
    kStopKills = kWave0 + kCols,           // SETUP: Stop (all notes off) switches the voices off (user: default Off)
    kNote0,                                // SETUP: the note of voice 1-4 (measured pads 1-4 on a plugin track: 72 74 76 77)
    kXfade = kNote0 + kVoices,             // crossfade at loop wraps and ping-pong turns, all voices (user: 0-200 ms, 20)
    kEnv0,                                 // per voice: envelope block (see ef*)
    kEnvSync0 = kEnv0 + kVoices * (2 + 2 * kEnvPts + 3 + kEnvCols),   // per voice: Loop / Free (user 2026-11-29)
    kEnvTime0 = kEnvSync0 + kVoices,       // per voice: Free time per envelope pass, 0.05-30 s
    kListQ = kEnvTime0 + kVoices,          // Q-Link 10: opens the sample list / scrolls it (user 2026-11-29)
    kAtt0,                                 // per voice: pad attack 0-10 s (user 2026-11-29, default 100 ms)
    kRel0 = kAtt0 + kVoices,               // per voice: pad release 0-10 s (default 500 ms)
    kPEnv0 = kRel0 + kVoices,              // per voice: PAN envelope block (= amp block + sync + time) (user 2026-11-29)
    kPStereo0 = kPEnv0 + kVoices * (2 + 2 * kEnvPts + 3 + kEnvCols + 2),   // display: the voice's sample is stereo
    kRT0 = kPStereo0 + kVoices,            // per envelope and voice: RATE (Loop) / TIME (Free) on one knob (index e * 4 + v)
    kListTitle = kRT0 + 2 * kVoices,       // display: the list panel's folder (text)
    kGNote0,                               // SETUP: gesture pad note of voice 1-4 (measured pads 5-8: 79 81 83 84)
    kGState0 = kGNote0 + kVoices,          // display: gesture state of voice 1-4 (Off / Rec / Play)
    kClear0 = kGState0 + kVoices,          // ENV / PAN pages: CLEAR (a tap resets the shape), index e * 4 + v
    // Stretch mode (user 2026-11-29, Bungee): appended, so the indices above stay the same
    kFStretch = kClear0 + 2 * kVoices,     // mirror: the focused voice's Stretch (VARI / STRETCH)
    kFTime,                                // mirror: the focused voice's Time
    kStr0,                                 // per voice: Stretch, Pitch, Time (index kStr0 + v * 3 + k)
    kHdrSpd = kStr0 + 3 * kVoices,         // display: PLAY header speed text (bumped when the text changes)
    // AMP ENV / PAN ENV pages (user 2026-11-29: two pages for the focused voice instead of ENV1-4 / PAN1-4): a
    // mirror block per envelope (e = 0 amp, 1 pan), see mBase; then the focused voice's Pad Attack / Release
    kMEnv0,
    kMAtt = kMEnv0 + 2 * (2 + 2 * kEnvPts + 3 + kEnvCols + 5),
    kMRel,
    // effects (user 2026-11-29): mirrors of the focused voice (not automatable), then voices 1-4
    kFx0,
    kFxV0 = kFx0 + kFXF,
    // PLAY header reset buttons (user 2026-11-29): taps (1 = pressed) and "at 1x" displays of the focused voice
    kRstSpeed = kFxV0 + kVoices * kFXF, kRstPitch, kRstTime,
    kAt1Speed, kAt1Pitch, kAt1Time,
    // resonator (Rings, user 2026-11-29): mirrors of the focused voice (not automatable), then voices 1-4
    kRes0,
    kResV0 = kRes0 + 11,
    kNumParams = kResV0 + kVoices * 11
};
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
// Time knob (user 2026-11-29): 0..1, centre = 1x; left half 0..1x linear (0 = Freeze), right half 1x..4x, equal
// travel per doubling
inline double timeOf(float p) { return p <= 0.5f ? 2.0 * std::max(0.0f, p) : std::pow(4.0, 2.0 * std::min(1.0f, p) - 1.0); }

inline int vp(int v, int f) { return kVoice0 + v * kVF + f; }
// envelope block of voice v: count, rate, x[16], y[16], playhead, touch x, touch y, columns[150]
constexpr int kEnvBlock = 2 + 2 * kEnvPts + 3 + kEnvCols;
inline int ep(int v) { return kEnv0 + v * kEnvBlock; }
[[maybe_unused]] inline int eCount(int v) { return ep(v); }
[[maybe_unused]] inline int eRate(int v) { return ep(v) + 1; }
[[maybe_unused]] inline int eX(int v, int k) { return ep(v) + 2 + k; }
[[maybe_unused]] inline int eY(int v, int k) { return ep(v) + 2 + kEnvPts + k; }
inline int eHead(int v) { return ep(v) + 2 + 2 * kEnvPts; }
[[maybe_unused]] inline int eTX(int v) { return eHead(v) + 1; }
[[maybe_unused]] inline int eTY(int v) { return eHead(v) + 2; }
[[maybe_unused]] inline int eCol(int v, int c) { return eHead(v) + 3 + c; }
// generic: envelope e (0 = amp, 1 = pan) of voice v
constexpr int kPEnvBlock = kEnvBlock + 2;
inline int eBase(int e, int v) { return e == 0 ? ep(v) : kPEnv0 + v * kPEnvBlock; }
inline int gCount(int e, int v) { return eBase(e, v); }
inline int gRate(int e, int v) { return eBase(e, v) + 1; }
inline int gX(int e, int v, int k) { return eBase(e, v) + 2 + k; }
inline int gY(int e, int v, int k) { return eBase(e, v) + 2 + kEnvPts + k; }
inline int gHead(int e, int v) { return eBase(e, v) + 2 + 2 * kEnvPts; }
inline int gTX(int e, int v) { return gHead(e, v) + 1; }
inline int gTY(int e, int v) { return gHead(e, v) + 2; }
inline int gCol(int e, int v, int c) { return gHead(e, v) + 3 + c; }
inline int gSync(int e, int v) { return e == 0 ? kEnvSync0 + v : eBase(e, v) + kEnvBlock; }
inline int gTime(int e, int v) { return e == 0 ? kEnvTime0 + v : eBase(e, v) + kEnvBlock + 1; }
inline int mp(int f) { return kMirror0 + f; }
inline int xm(int f) { return kFx0 + f; }                    // effect mirror
inline int xv(int v, int f) { return kFxV0 + v * kFXF + f; }   // effect parameter of voice v
inline int rm(int f) { return kRes0 + f; }                     // resonator mirror
inline int rv(int v, int f) { return kResV0 + v * kRF + f; }    // resonator parameter of voice v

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
struct Sample
{
    std::string name;
    std::vector<float> l, r;     // r empty = mono
    double rate = 44100.0;
    int frames = 0;
    std::vector<float> peak;     // max |x| per block of kPeakBlock frames (for the waveform)
    static constexpr int kPeakBlock = 256;
    inline float at(const std::vector<float>& ch, double pos) const
    {
        if (pos < 0.0 || pos >= frames - 1) return 0.0f;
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
        // ---- content: scales; samples load when a voice picks them (user 2026-11-29: folder browser) ----
        const std::vector<FileEntry> builtIn = listContent("Samples", ".wav");
        scales_ = listContent("Scales", ".scl");

        // ---- parameters (order = ParamIndex; ids never change) ----
        addParam(mpc::floatParam("master", "Master", -60, 6, 0, "dB", 1));
        addParam(mpc::choiceParam("focus", "Voice", {"1", "2", "3", "4"}, 0));
        std::vector<std::string> scaleNames;
        int defScale = 0;
        for (size_t i = 0; i < scales_.size(); ++i) { scaleNames.push_back(scales_[i].name); if (scales_[i].name == "12-edo") defScale = (int)i; }
        if (scaleNames.size() < 2) { scaleNames.push_back("12-EDO (built in)"); if (scaleNames.size() < 2) scaleNames.push_back("-"); }
        addParam(mpc::choiceParam("tuning", "Tuning", scaleNames, defScale));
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
        const int defNotes[kVoices] = {72, 74, 76, 77};   // user 2026-11-29: as measured on the plugin track's pads 1-4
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
            for (int c = 0; c < kEnvCols; ++c) addDisp(mpc::intParam((id + "c" + std::to_string(c)).c_str(), (nm + "C" + std::to_string(c)).c_str(), 0, kEnvLevels - 1, kEnvLevels - 1));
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
            for (int c = 0; c < kEnvCols; ++c) addDisp(mpc::intParam((id + "c" + std::to_string(c)).c_str(), (nm + "C" + std::to_string(c)).c_str(), 0, kEnvLevels - 1, kEnvLevels / 2));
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
        const int defG[kVoices] = {79, 81, 83, 84};   // user 2026-11-29: as measured on the second pad row
        for (int v = 0; v < kVoices; ++v)
            addParam(mpc::intParam(("gnote" + std::to_string(v + 1)).c_str(), ("G" + std::to_string(v + 1) + " Note").c_str(), 0, 127, defG[v]));
        for (int v = 0; v < kVoices; ++v)
            addDisp(mpc::choiceParam(("gst" + std::to_string(v + 1)).c_str(), ("G" + std::to_string(v + 1) + " State").c_str(), {"Off", "Rec", "Play"}, 0));
        for (int e = 0; e < 2; ++e)
            for (int v = 0; v < kVoices; ++v)
                addDisp(mpc::choiceParam(((e ? "pclr" : "eclr") + std::to_string(v + 1)).c_str(), ((e ? "P" : "E") + std::to_string(v + 1) + " Clear").c_str(), {"Off", "On"}, 0));
        // Stretch mode (user 2026-11-29): per voice VARI / STRETCH; Pitch +-2400 c (Stretch; was +-1200, user: "it's not a hifi
        // machine"), Time 0..4x (1x = centre)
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
        // PLAY header reset buttons (user 2026-11-29): a tap glides Speed / Pitch / Time of the focused voice back over 1 s
        addDisp(mpc::choiceParam("rstspd", "Reset Speed", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("rstpitch", "Reset Pitch", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("rsttime", "Reset Time", {"Off", "On"}, 0));
        addDisp(mpc::choiceParam("at1spd", "At 1x Speed", {"Off", "On"}, 1));
        addDisp(mpc::choiceParam("at1pitch", "At 1x Pitch", {"Off", "On"}, 1));
        addDisp(mpc::choiceParam("at1time", "At 1x Time", {"Off", "On"}, 1));
        static_assert(kRF == 11, "kRes0 block size");
        addResoParams("r", "", -1);   // resonator mirrors: plain names on FX 1
        for (int v = 0; v < kVoices; ++v) addResoParams(("v" + std::to_string(v + 1) + "r").c_str(), ("V" + std::to_string(v + 1) + " ").c_str(), v);
        if (numParams() != kNumParams) std::abort();

        for (int i = 0; i < kNumParams; ++i) seen_[i] = getNormalised(i);
        // a new instance: voices 1-4 get the plugin's samples 1-4 (constructor: file I/O allowed here)
        for (int v = 0; v < kVoices && v < (int)builtIn.size(); ++v) assignVoice(v, "content:" + builtIn[(size_t)v].name + ".wav", false);
        browseTo(builtIn.empty() ? std::string() : mpc::contentPath("Samples"));
        loadScale(getInt(kTuning));
        allocStretch();
        for (dfx::Voice& fx : fx_) fx.alloc(44100.0);   // the delay lines (prepare re-allocates for another rate)
        for (int v = 0; v < kVoices; ++v) { str_[v].mode = getInt(sStretch(v)); str_[v].mix = (float)str_[v].mode; }
        worker_ = std::thread([this] { workerLoop(); });
    }

    ~DriftLoop() override
    {
        quit_.store(true);
        if (worker_.joinable()) worker_.join();
    }

    // ------------------------------------------------------------------------------------------------
    // audio
    // ------------------------------------------------------------------------------------------------
    void prepare(double sr, int) override
    {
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
        const bool learning = getInt(kLearn) == 1;
        int vnote[kVoices];
        for (int v = 0; v < kVoices; ++v) vnote[v] = getInt(kNote0 + v);
        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            if (chSel > 0 && ev.channel() != chSel - 1) continue;
            if (ev.isAllNotesOff()) { if (getInt(kStopKills) == 1) for (Voice& vo : voices_) vo.gate = false; continue; }
            if (!ev.isNoteOn() && !ev.isNoteOff()) continue;
            if (learning)   // LEARN: the worker assigns the note to the next voice; pads do not play meanwhile
            {
                if (ev.isNoteOn()) learnNote_.store(ev.note() + 1);
                continue;
            }
            int v = -1;
            for (int k = 0; k < kVoices; ++k) if (vnote[k] == ev.note()) { v = k; break; }
            if (v < 0)
            {
                // gesture pads (user 2026-11-29): press / release go to the worker (recording, playback, double tap)
                for (int k = 0; k < kVoices; ++k)
                    if (getInt(kGNote0 + k) == ev.note())
                    {
                        const uint32_t w = gestW_.load(std::memory_order_relaxed);
                        gestEv_[w & (kGestEv - 1)] = (int8_t)(ev.isNoteOn() ? k + 1 : -(k + 1));
                        gestW_.store(w + 1, std::memory_order_release);
                        break;
                    }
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

        // project load (user 2026-11-29): voices that were playing start again (Latch only; a Hold pad is not held)
        if (const int rg = restoreGates_.exchange(0); rg & 0x100)
            for (int v = 0; v < kVoices; ++v)
                if ((rg >> v) & 1 && getInt(vp(v, fMode)) == 0 && !voices_[v].gate) { gateOn(v); voices_[v].gate = true; }
        blocks_.fetch_add(1, std::memory_order_relaxed);
        const float master = get(kMaster) <= -59.9f ? 0.0f : mpc::dsp::dbToGain(get(kMaster));
        const SnapTable* snap = snap_.load(std::memory_order_acquire);
        startsLeft_ = 1;
        ++blockNo_;
        for (int off = 0; off < n; off += kMaxN)
        {
            const int m = std::min(kMaxN, n - off);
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
        if (!envTouchParam && index != kFTouchX && index != kFTouchY && index != kWTouchX && index != kWTouchY && index != kLTouchX && index != kLTouchY) return;
        const uint32_t w = ringW_.load(std::memory_order_relaxed);
        ring_[w & (kRing - 1)] = {index, plain};
        ringW_.store(w + 1, std::memory_order_release);
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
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
                    const float c = plain;
                    std::snprintf(b, sizeof b, "%+.1fc x%.3f", c, std::pow(2.0, c / 1200.0)); out = b; return true;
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
        if (index >= kRes0 && index < kNumParams)   // resonator (user 2026-11-29)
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
            out = e.kind == 0 ? std::string("..") : e.kind == 1 ? e.name + "/" : displayName(e.path);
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

    // effect value texts (user 2026-11-29): '1.20 kHz', '350 ms', '8.0 bit', '11.0 kHz', '25%', Morph 'LP 100%',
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
    // Reso Pitch text (user 2026-11-29): 'C3 +12c' (C4 = 60)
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
    // Reso Balance (Mono) text (user 2026-11-29): 'Odd 70%' / 'Even 70%' / 'Equal'
    static std::string balText(float p)
    {
        const int q = (int)std::lround(p);
        if (q == 50) return "Equal";
        char b[24];
        if (q < 50) std::snprintf(b, sizeof b, "Odd %d%%", 100 - q);
        else std::snprintf(b, sizeof b, "Even %d%%", q);
        return b;
    }
    // user 2026-11-29: the Speed knob is called Pitch while the focused voice is in STRETCH
    bool formatName(int index, std::string& out) override
    {
        if (index == mp(fSpeed) && getInt(sStretch(focus())) == 1) { out = "Pitch"; return true; }
        return false;
    }
    static std::string timeText(float p)   // user: "0.50x", "Freeze" at 0
    {
        const double t = timeOf(p);
        if (t <= 0.0) return "Freeze";
        char b[32]; std::snprintf(b, sizeof b, "%.2fx", t);
        return b;
    }
    // PLAY header (user 2026-11-29): VARI as before ("+386.3c x1.250"); STRETCH "+386.3c  T 0.50x"
    std::string headerText(int v) const
    {
        char b[64];
        if (getInt(sStretch(v)) == 1)
        {
            std::snprintf(b, sizeof b, "%+.1fc  T %s", get(sPitch(v)), timeText(get(sTime(v))).c_str());
            return b;
        }
        const float c = get(vp(v, fSpeed));
        std::snprintf(b, sizeof b, "%+.1fc x%.3f", c, std::pow(2.0, c / 1200.0));
        return b;
    }

    void saveExtraState(std::vector<uint8_t>& out) override
    {
        // version 5 (user 2026-11-29): version 4 + one byte at the end: bit v = voice v was playing (restored on load)
        // version 4: the sample path of each voice ("content:<file>" = the plugin's own Content/Samples), then the
        // gestures (playing ones; per voice: u16 count, u8 flags (1 = speed, 2 = time), then count x (u16 pan,
        // u16 level [, u16 speed] [, u16 time])). Version 3 = the same with flags 0 / 1 only.
        loadedAt_.store(nowMs());   // a save: the display stays still for a moment (the host may restore this state next)
        out.push_back(5);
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
    }

    void loadExtraState(const uint8_t* d, size_t n) override
    {
        if (n < 1 || d[0] < 1 || d[0] > 5) return;
        restoredAt_.store(nowMs()); loadedAt_.store(nowMs());   // hold the worker from the start of the load (not after the parse)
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
                g.hasSpeed = hs;
                g.hasTime = ht;
                g.state = c >= 2 ? 2 : 0;
                g.t0 = nowMs();
            }
        }
        // version 5: the voices that were playing; the audio thread switches them on (Latch voices only)
        restoreGates_.store(d[0] >= 5 && p < n ? (0x100 | d[p]) : 0);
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
        info.version = 200;   // 0.2.0
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        info.tailSamples = 0;
        return info;
    }

    void addVoiceParams(const char* idp, const char* np, int v)
    {
        const std::string i = idp, n = np;
        const float defLevel = 0.0f;   // user 2026-11-29: new voices at the bottom of the field (silent)
        const float defPans[kVoices] = {-21.0f, -7.0f, 7.0f, 21.0f};   // side by side in the middle
        const int defSample = 0;   // the Sample parameter only refreshes the name text (the path is in the state)
        addParam(mpc::floatParam((i + "start").c_str(), (n + "Start").c_str(), 0, 1, 0, "", 4));
        addParam(mpc::floatParam((i + "len").c_str(), (n + "Length").c_str(), 0, 1, 1, "", 4));
        addParam(mpc::floatParam((i + "speed").c_str(), (n + "Speed").c_str(), -2400, 2400, 0, "c", 1));
        // Level = field height 0..1, gain = level^2 (user 2026-11-29: fader law; middle = -12 dB). Was -60..0 dB
        // (id "level"); new id so old values are not read as heights.
        addParam(mpc::floatParam((i + "gain").c_str(), (n + "Level").c_str(), 0, 1, defLevel, "", 3));
        addParam(mpc::floatParam((i + "pan").c_str(), (n + "Pan").c_str(), -100, 100, v < 0 ? 0.0f : defPans[v], "", 0));
        addParam(mpc::floatParam((i + "rand").c_str(), (n + "Rand Pos").c_str(), 0, 100, 0, "%", 0));
        addParam(mpc::choiceParam((i + "snap").c_str(), (n + "Snap").c_str(), {"Off", "On"}, 0));
        addParam(mpc::choiceParam((i + "dir").c_str(), (n + "Direction").c_str(), {"Fwd", "Rev", "Ping"}, 0));
        addParam(mpc::intParam((i + "sample").c_str(), (n + "Sample").c_str(), 0, 127, defSample));
        addParam(mpc::choiceParam((i + "mode").c_str(), (n + "Pad").c_str(), {"Latch", "Hold"}, 0));
        addParam(mpc::choiceParam((i + "entry").c_str(), (n + "Re-entry").c_str(), {"Ghost", "Restart"}, 0));
        if (v < 0)   // mirrors: not automatable (user 2026-11-29: automation lives on the V1-V4 parameters)
            for (int k = numParams() - kVF; k < numParams(); ++k) params_[(size_t)k].automatable = false;
    }
    void addDisp(mpc::Param p) { p.automatable = false; addParam(p); }
    // resonator (user 2026-11-29): names, ranges and defaults in PLAN.md "Resonator" (Rings' defaults; Off)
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
    // effects (user 2026-11-29): names, ranges and defaults in PLAN.md "Effects"; defaults = no effect, all Off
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
        add(mpc::logParam((i + "amrate").c_str(), (n + "AM Rate").c_str(), 0.1f, 12000, 12, "Hz", 2));   // user: default 12 Hz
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
        const int nb = (s.frames + Sample::kPeakBlock - 1) / Sample::kPeakBlock;
        s.peak.assign((size_t)nb, 0.0f);
        for (int i = 0; i < s.frames; ++i)
        {
            float a = std::fabs(s.l[(size_t)i]);
            if (!s.r.empty()) a = std::max(a, std::fabs(s.r[(size_t)i]));
            float& p = s.peak[(size_t)(i / Sample::kPeakBlock)];
            if (a > p) p = a;
        }
    }

    int focus() const { return std::max(0, std::min(kVoices - 1, getInt(kFocus))); }
    // the voice's sample (audio thread: read once per block; the worker frees a sample only after the audio thread
    // has started 2 more blocks, see retire())
    const Sample* sampleOf(int v) const { return (v < 0 || v >= kVoices) ? nullptr : vsmp_[v].load(std::memory_order_acquire); }

    // loop bounds of voice v in frames (Start keeps the length: start is limited to 1 - length)
    void loopFrames(int v, const Sample& s, double& a, double& b) const
    {
        const double minLen = std::min((double)s.frames, kMinLoopSec * s.rate);
        double len = std::max(minLen, (double)get(vp(v, fLen)) * s.frames);
        len = std::min(len, (double)s.frames);
        double st = (double)get(vp(v, fStart)) * s.frames;
        st = std::max(0.0, std::min(st, s.frames - len));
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
    };
    Voice voices_[kVoices];

    float rnd(Voice& vo)   // 0..1
    {
        vo.rng ^= vo.rng << 13; vo.rng ^= vo.rng >> 17; vo.rng ^= vo.rng << 5;
        return (vo.rng & 0xFFFFFF) / 16777216.0f;
    }

    void jitter(Voice& vo, int v, const Sample& s, double a, double b, double& oa, double& ob)
    {
        const float amt = get(vp(v, fRand)) * 0.01f;
        oa = a; ob = b;
        if (amt <= 0.0f) return;
        const double L = b - a;
        oa = a + (rnd(vo) * 2.0f - 1.0f) * amt * L;   // user: start and end jitter separately, 100 % = +- loop length
        ob = b + (rnd(vo) * 2.0f - 1.0f) * amt * L;
        const double minLen = std::min((double)s.frames, kMinLoopSec * s.rate);
        oa = std::max(0.0, std::min(oa, (double)s.frames - minLen));
        ob = std::max(oa + minLen, std::min(ob, (double)s.frames));
    }

    void gateOn(int v)
    {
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
        const double minLen = std::min((double)s.frames, kMinLoopSec * s.rate);
        for (int i = 0; i < n; ++i)
        {
            vo.pos += ratio * vo.dir;
            if (dmode == 2)
            {
                if (vo.pos >= vo.b)
                {
                    vo.pos = vo.b - (vo.pos - vo.b); vo.dir = -1;
                    double na, nb; jitter(vo, v, s, a, b, na, nb);
                    vo.a = std::max(0.0, std::min(na, vo.pos - minLen * 0.5));
                    if (vo.pos < vo.a) vo.pos = vo.a;
                }
                else if (vo.pos < vo.a)
                {
                    vo.pos = vo.a + (vo.a - vo.pos); vo.dir = 1; ++vo.cycles;
                    double na, nb; jitter(vo, v, s, a, b, na, nb);
                    vo.b = std::min((double)s.frames, std::max(nb, vo.pos + minLen * 0.5));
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
    // frame into gainL / gainR (=); level, pan and master come after the effects (user 2026-11-29)
    void renderVoice(int v, float* outL, float* outR, float* gainL, float* gainR, int n, const SnapTable* snap, const float* pg, bool silent)
    {
        Voice& vo = voices_[v];
        const Sample* s = sampleOf(v);
        if (s != vo.smp) { vo.smp = s; vo.init = false; }
        if (!s) { vo.gain = 0.0f; vo.ramp = 0.0f; playing_[v].store(false); return; }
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
        if (!vo.fading && (std::fabs(vo.a - a) > 0.5 || std::fabs(vo.b - b) > 0.5) && get(vp(v, fRand)) <= 0.0f) { vo.a = a; vo.b = b; }
        if (dmode != 2) vo.dir = dmode == 1 ? -1 : 1;
        if (vo.pos < vo.a || vo.pos >= vo.b) { vo.pos = vo.dir > 0 ? vo.a : vo.b - 1; vo.fading = false; }

        const float cents = snapCents(get(vp(v, fSpeed)), getInt(vp(v, fSnap)) == 1 ? snap : nullptr);
        const double target = std::pow(2.0, cents / 1200.0) * (s->rate / sr_);
        const double r0 = vo.ratio, r1 = target;
        vo.ratio = target;
        const float lvy = get(vp(v, fLevel));
        const float lvlT = lvy * lvy;   // fader law
        const float pan = get(vp(v, fPan)) * 0.01f;
        const float th = (pan + 1.0f) * 0.25f * 3.14159265f;
        const float pLT = std::cos(th), pRT = std::sin(th);
        const float l0 = vo.lvl, pl0 = vo.panL, pr0 = vo.panR;
        const bool stereo = !s->r.empty();
        const double xf = get(kXfade) * 0.001 * s->rate;   // crossfade length in sample frames (user: 0-200 ms)
        const float inv = 1.0f / (float)n;
        // envelopes of this voice (amp, pan): points (sorted by x) copied once per block
        EnvBlk eb[2];
        for (int e = 0; e < 2; ++e) loadEnv(e, v, eb[e]);
        const bool panEnv = !stereo;   // user 2026-11-29: the pan envelope is off for stereo samples
        float ephase = 0.0f, pphase = 0.0f;
        const float basePan = get(vp(v, fPan)) * 0.01f;

        // a silent voice (gate closed, release done): only the position moves on (Ghost needs it, user 2026-11-29: no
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
            float sl = s->at(s->l, vo.pos), sr = stereo ? s->at(s->r, vo.pos) : sl;
            float xl = 0, xr = 0, g0 = 1, g1 = 0, qfrac = 0;   // the incoming head of a crossfade, its gains, its loop position
            bool xin = false, qNext = false;                    // qNext: the incoming head is already in the next pass
            // crossfade INSIDE the loops (user 2026-11-29: the old pre-roll read silence before the sample start and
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
                    }
                    if (toEdge <= vo.fx && vo.fx > 1.0)
                    {
                        const double done = vo.fx - toEdge;   // 0 -> fx
                        double q;
                        if (dmode == 2) q = vo.dir > 0 ? vo.b - done : vo.a + done;
                        else q = vo.dir > 0 ? vo.na + done : vo.nb - done;
                        const float w = (float)(done / vo.fx);
                        xl = s->at(s->l, q); xr = stereo ? s->at(s->r, q) : xl;
                        g0 = std::sqrt(1.0f - w); g1 = std::sqrt(w);
                        xin = true;
                        // where the incoming head is in ITS pass (envelope phase), so each head gets its own envelope
                        // value and the envelope does not jump at the wrap (user 2026-11-29: clicks)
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
            const double minLen = std::min((double)s->frames, kMinLoopSec * s->rate);
            const double skip = vo.fading ? vo.fx : 0.0;   // the part already heard during the crossfade
            if (dmode == 2)
            {
                // jitter changes the far end only (new start at the end turn, new end at the start turn): no jump
                if (vo.pos >= vo.b)
                {
                    vo.pos = vo.b - skip - (vo.pos - vo.b); vo.dir = -1; vo.fading = false;
                    double na, nb; jitter(vo, v, *s, a, b, na, nb);
                    vo.a = std::max(0.0, std::min(na, vo.pos - minLen * 0.5));
                    if (vo.pos < vo.a) vo.pos = vo.a;
                }
                else if (vo.pos < vo.a)
                {
                    vo.pos = vo.a + skip + (vo.a - vo.pos); vo.dir = 1; vo.fading = false;
                    ++vo.cycles;   // one ping-pong cycle done
                    double na, nb; jitter(vo, v, *s, a, b, na, nb);
                    vo.b = std::min((double)s->frames, std::max(nb, vo.pos + minLen * 0.5));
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

    // ---- Stretch mode (user 2026-11-29: Bungee, per voice; pitch and time apart) ----
    // Method (chosen by measurement, research/stretch/out-wrap): Bungee reads a VIRTUAL signal, the loop engine above
    // (crossfade inside the loop, Rand Pos, ping-pong, amp envelope per head in Loop mode) run at the original rate
    // into a ring. The grain position only moves forward through that signal, so Bungee never sees a jump; loops at
    // the sample start do not dip (direct jumps dipped 9-16 dB there). Time = how fast the grains move (0 = Freeze),
    // Pitch = Bungee's pitch. The ring also keeps, per virtual frame, the loop position and the envelope phases, so the
    // playhead and the pan envelope follow what is heard.
    static constexpr int kMaxN = 1024;          // frames rendered per call (longer host blocks are split)
    static constexpr int kRingCap = 1 << 15;    // virtual signal ring (> Bungee's largest input chunk + a few hops)
    static constexpr int kFifoCap = 1 << 13;    // Bungee output FIFO
    static constexpr double kModeFade = 0.020;  // user: VARI <-> STRETCH crossfade, fixed 20 ms
    // pre-fill before a start: Bungee's input chunk is 4096 frames and reaches at most 2048 frames before the start
    // position (measured 2026-11-29, pitch +-1200 c, speed 0-4, 1 and 2 channels); was maxInputFrameCount (16385)
    static constexpr int kPrefill = 4096;
    // user 2026-11-29: at most one STRETCH start per block (measured on the MPC: 4 starts in one block = 87-95 % of a
    // 128-frame block); the other voices start in the next blocks
    int startsLeft_ = 1;
    struct StrVoice
    {
        // user 2026-11-29: a mono sample uses a mono stretcher (about half the work); st points to the one in use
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
    // Reso Pitch (user 2026-11-29): snap a note (C4 = 60) to the tuning's degrees, degree 0 on C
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
        const bool stereo = !s.r.empty();
        const double L = vo.b - vo.a;
        const double fx0 = std::min(xf, L * 0.5);
        float sl = s.at(s.l, vo.pos), sr = stereo ? s.at(s.r, vo.pos) : sl;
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
                }
                if (toEdge <= vo.fx && vo.fx > 1.0)
                {
                    const double done = vo.fx - toEdge;
                    double q;
                    if (dmode == 2) q = vo.dir > 0 ? vo.b - done : vo.a + done;
                    else q = vo.dir > 0 ? vo.na + done : vo.nb - done;
                    const float w = (float)(done / vo.fx);
                    xl = s.at(s.l, q); xr = stereo ? s.at(s.r, q) : xl;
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
        const double minLen = std::min((double)s.frames, kMinLoopSec * s.rate);
        const double skip = vo.fading ? vo.fx : 0.0;
        if (dmode == 2)
        {
            if (vo.pos >= vo.b)
            {
                vo.pos = vo.b - skip - (vo.pos - vo.b); vo.dir = -1; vo.fading = false;
                double na, nb; jitter(vo, v, s, a, b, na, nb);
                vo.a = std::max(0.0, std::min(na, vo.pos - minLen * 0.5));
                if (vo.pos < vo.a) vo.pos = vo.a;
            }
            else if (vo.pos < vo.a)
            {
                vo.pos = vo.a + skip + (vo.a - vo.pos); vo.dir = 1; vo.fading = false;
                ++vo.cycles;
                double na, nb; jitter(vo, v, s, a, b, na, nb);
                vo.b = std::min((double)s.frames, std::max(nb, vo.pos + minLen * 0.5));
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
        S.chans = s.r.empty() ? 1 : 2;
        S.st = S.chans == 1 ? S.st1.get() : S.st2.get();
        // Bungee looks back 2048 + 512 x Time / pitch ratio frames before the start (measured 2026-11-29, research/fx/
        // reach.cpp): 4096 frames cover Pitch >= 0 c; low Pitch with high Time needs more (Pitch -2400 c, Time 4x: 10240)
        const int need = (int)std::ceil(2048.0 + 512.0 * tm / std::max(0.25, pitch)) + 512;
        const int H = std::min(kRingCap / 2, std::max(kPrefill, need));
        const uint32_t c0 = S.sv.cycles;
        stepBack(S.sv, dmode, H * r);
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
        if (s != S.smp) { S.smp = s; sv.init = false; S.active = false; }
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
        if (!sv.fading && (std::fabs(sv.a - a) > 0.5 || std::fabs(sv.b - b) > 0.5) && get(vp(v, fRand)) <= 0.0f) { sv.a = a; sv.b = b; }
        if (dmode != 2) sv.dir = dmode == 1 ? -1 : 1;
        if (sv.pos < sv.a || sv.pos >= sv.b) { sv.pos = sv.dir > 0 ? sv.a : sv.b - 1; sv.fading = false; }

        const double r = s->rate / sr_;
        const double pitch = std::pow(2.0, snapCents(get(sPitch(v)), getInt(vp(v, fSnap)) == 1 ? snap : nullptr) / 1200.0);
        const double tm = timeOf(get(sTime(v)));
        EnvBlk eb[2];
        for (int e = 0; e < 2; ++e) loadEnv(e, v, eb[e]);
        const float lvy = get(vp(v, fLevel));
        const float lvlT = lvy * lvy;
        const float pan = get(vp(v, fPan)) * 0.01f;
        const float th = (pan + 1.0f) * 0.25f * 3.14159265f;
        const float pLT = std::cos(th), pRT = std::sin(th);
        const bool stereo = !s->r.empty();
        stereo_[v].store(stereo);
        if (silent)   // gate closed, release done: the virtual loop moves on at the Time rate; Bungee stops
        {
            ghostAdvance(sv, v, *s, a, b, dmode, n, r * tm, eb);
            S.active = false;
            S.lvl = lvlT; S.panL = S.panL2 = pLT; S.panR = S.panR2 = pRT; S.dPanL = S.dPanR = 0.0f;
            playing_[v].store(false);
            posFrames_[v].store(sv.pos);
            return;
        }
        const double xf = get(kXfade) * 0.001 * s->rate;
        if (!S.active) startStretch(S, v, *s, a, b, dmode, xf, eb, r, tm, pitch);
        S.req.speed = tm; S.req.pitch = pitch;   // from the next grain on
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
            // pad attack / release (user 2026-11-29): a ramp 0..1, heard as ramp^3 (exponential-like: even in loudness)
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

    // voice v: engines, then the effects, level / pan, delay and master into the output (user 2026-11-29)
    float srcL_[kMaxN] = {}, srcR_[kMaxN] = {}, gainL_[kMaxN] = {}, gainR_[kMaxN] = {}, gA_[2][kMaxN] = {}, gB_[2][kMaxN] = {};
    float lastGL_[kVoices] = {0.7071f, 0.7071f, 0.7071f, 0.7071f}, lastGR_[kVoices] = {0.7071f, 0.7071f, 0.7071f, 0.7071f};
    dfx::Voice fx_[kVoices];
    void renderAll(int v, float* outL, float* outR, int n, float master, const SnapTable* snap)
    {
        for (int i = 0; i < n; ++i) { srcL_[i] = srcR_[i] = 0.0f; gainL_[i] = lastGL_[v]; gainR_[i] = lastGR_[v]; }
        const bool active = renderEngines(v, n, snap);
        lastGL_[v] = gainL_[n - 1]; lastGR_[v] = gainR_[n - 1];
        const Sample* s = sampleOf(v);
        dfx::Settings st;
        fxSettings(v, st, snap);
        fx_[v].process(srcL_, srcR_, gainL_, gainR_, s && !s->r.empty(), active, n, st, sr_, master, outL, outR);
    }
    // the voice's effect parameters for this block (AM Track: rate x the voice's playback ratio; STRETCH = Pitch)
    void fxSettings(int v, dfx::Settings& st, const SnapTable* snap) const
    {
        for (int k = 0; k < 6; ++k)
        {
            static const int ons[6] = {xFiltOn, xDriveOn, xCrushOn, xSrrOn, xAmOn, xDlyOn};
            st.on[k] = getInt(xv(v, ons[k])) == 1;
        }
        st.morph = get(xv(v, xMorph)); st.cutoff = get(xv(v, xCutoff)); st.reso = get(xv(v, xReso)) * 0.01f;
        st.fdrive = get(xv(v, xFDrive)) * 0.01f;
        st.drive = get(xv(v, xDrive)) * 0.01f; st.dtype = getInt(xv(v, xDType)); st.dtone = get(xv(v, xDTone)) * 0.01f;
        st.dirtMix = get(xv(v, xDirtMix)) * 0.01f;
        st.crush = get(xv(v, xCrush)) * 0.01f; st.dither = get(xv(v, xDither)) * 0.01f;
        st.srr = get(xv(v, xSrr)); st.jitter = get(xv(v, xJitter)) * 0.01f;
        st.amDepth = get(xv(v, xAmDepth)) * 0.01f; st.amShape = getInt(xv(v, xAmShape));
        st.amRate = get(xv(v, xAmRate));
        if (getInt(xv(v, xAmTrack)) == 1 && st.on[dfx::kAm])
        {
            const float c = getInt(sStretch(v)) == 1 ? get(sPitch(v)) : get(vp(v, fSpeed));
            st.amRate *= (float)std::pow(2.0, snapCents(c, getInt(vp(v, fSnap)) == 1 ? snap : nullptr) / 1200.0);
        }
        st.dTime = get(xv(v, xDTime)); st.dFb = get(xv(v, xDFb)) * 0.01f; st.dTone = get(xv(v, xDlyTone)) * 0.01f;
        st.dMix = get(xv(v, xDMix)) * 0.01f;
        st.wow = get(xv(v, xWow)) * 0.01f; st.flutter = get(xv(v, xFlutter)) * 0.01f; st.sat = get(xv(v, xSat)) * 0.01f;
        st.ping = getInt(xv(v, xPing)) == 1;
        // resonator (user 2026-11-29)
        st.on[dfx::kReso] = getInt(rv(v, rOn)) == 1;
        st.rs.model = getInt(rv(v, rModel));
        st.rs.note = getInt(vp(v, fSnap)) == 1 ? snapNote(get(rv(v, rPitch)), snap) : get(rv(v, rPitch));
        st.rs.structure = get(rv(v, rStruct)) * 0.01f; st.rs.brightness = get(rv(v, rBright)) * 0.01f;
        st.rs.damping = get(rv(v, rDamp)) * 0.01f; st.rs.position = get(rv(v, rPos)) * 0.01f;
        st.rs.width = get(rv(v, rWidth)) * 0.01f; st.rs.balance = get(rv(v, rBal)) * 0.01f;
        st.rs.mono = getInt(rv(v, rOut)) == 1;
        st.resoMix = get(rv(v, rMix)) * 0.01f;
        st.dWidth = get(xv(v, xDWidth)) * 0.01f;
    }

    // ---- tuning (snap table) ----
    void loadScale(int idx)
    {
        std::string text;
        scala::Scale sc;
        bool ok = idx >= 0 && idx < (int)scales_.size() && mpc::readTextFile(scales_[(size_t)idx].path, text) && scala::parseScl(text, sc);
        if (!ok) scala::parseScl(kBuiltin12, sc);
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
    void setSpeedSlot(int v, float n) { showN(speedSlot(v), n); if (v == focus()) showN(mp(fSpeed), n); }
    void setTimeN(int v, float n) { showN(sTime(v), n); if (v == focus()) showN(kFTime, n); }
    // Reports to the host per pass: everything except the waveform columns, then at most kWaveReports columns
    // (rotating). Precaution after percSeq 1.0.0 (crackles with 51-252 reports per action; not proven to be the
    // cause): a full waveform redraw is spread over a few passes.
    static constexpr int kWaveReports = 60;
    int waveCursor_ = 0;
    static constexpr int kEnvReports = 90;   // envelope columns per pass (all 4 voices together), same precaution
    int envCursor_ = 0;
    static bool isEnvCol(int i)
    {
        if (i >= kEnv0 && i < kEnv0 + kVoices * kEnvBlock) return (i - kEnv0) % kEnvBlock >= 2 + 2 * kEnvPts + 3;
        if (i >= kPEnv0 && i < kPEnv0 + kVoices * kPEnvBlock) { const int o = (i - kPEnv0) % kPEnvBlock; return o >= 2 + 2 * kEnvPts + 3 && o < kEnvBlock; }
        for (int e = 0; e < 2; ++e) if (i >= mCol(e, 0) && i < mCol(e, 0) + kEnvCols) return true;
        return false;
    }
    void flush()
    {
        for (int i = 0; i < kNumParams; ++i)
            if (dirty_[i] && !(i >= kWave0 && i < kWave0 + kCols) && !isEnvCol(i)) { dirty_[i] = false; notifyHostParameterChanged(i); }
        int sent = 0;
        for (int k = 0; k < kCols && sent < kWaveReports; ++k)
        {
            const int i = kWave0 + (waveCursor_ + k) % kCols;
            if (dirty_[i]) { dirty_[i] = false; notifyHostParameterChanged(i); ++sent; waveCursor_ = (i - kWave0 + 1) % kCols; }
        }
        sent = 0;
        // the shown envelope columns (AMP ENV / PAN ENV mirrors) first, then the voices' own columns (not shown)
        for (int k = 0; k < 2 * kEnvCols && sent < kEnvReports; ++k)
        {
            const int i = mCol(k / kEnvCols, k % kEnvCols);
            if (dirty_[i]) { dirty_[i] = false; notifyHostParameterChanged(i); ++sent; }
        }
        const int total = 2 * kVoices * kEnvCols;
        for (int k = 0; k < total && sent < kEnvReports; ++k)
        {
            const int j = (envCursor_ + k) % total;
            const int i = gCol(j / (kVoices * kEnvCols), (j / kEnvCols) % kVoices, j % kEnvCols);
            if (dirty_[i]) { dirty_[i] = false; notifyHostParameterChanged(i); ++sent; envCursor_ = (j + 1) % total; }
        }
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
    // ---- gesture recorder (user 2026-11-29): pads 5-8. Hold = record the circle (pan, level) every 10 ms, whole hold,
    // max 60 s; release = loop playback; double tap (two presses within 350 ms) = clear. Saved in the project.
    static constexpr int kGestEv = 64, kGestMax = 6000;   // 60 s at 10 ms
    static constexpr double kGestStep = 10.0, kDoubleTap = 350.0;
    int8_t gestEv_[kGestEv] = {};
    std::atomic<uint32_t> gestW_{0};
    uint32_t gestR_ = 0;
    // state 0 off, 1 rec, 2 play; x, y = pan, level; sp = speed (user 2026-11-29: speed changes are part of a gesture;
    // hasSpeed = it changed during the recording, so only then does playback drive Speed)
    // tm = Time (user 2026-11-29: recorded too; hasTime = it changed). sp = the voice's Speed, or Pitch in STRETCH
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
        // user 2026-11-29: LEARN takes 8 pads: 4 voice pads, then 4 gesture pads
        if (learnStep_ < kVoices) show(kNote0 + learnStep_, (float)(n - 1));
        else show(kGNote0 + learnStep_ - kVoices, (float)(n - 1));
        show(kFocus, (float)(learnStep_ % kVoices));   // the voice being learned has the focus (ring)
        if (++learnStep_ >= 2 * kVoices) { learnStep_ = 0; show(kLearn, 0.0f); wasLearning_ = false; }
    }
    void syncMirrors()
    {
        const int pf = padFocus_.exchange(0);
        if (pf > 0) show(kFocus, (float)(pf - 1));
        const int f = focus();
        // Stretch (user 2026-11-29): the Speed mirror drives Speed (VARI) or Pitch (STRETCH: +-2400 c on the same knob
        // travel, so the normalised values are the same); Stretch and Time have their own mirrors
        const int mode = getInt(sStretch(f));
        const bool modeChanged = mode != mirMode_;
        // AMP ENV / PAN ENV (user 2026-11-29): the knobs and switches of the focused voice's envelopes
        int pm[kVF + 2 + 12 + kFXF + kRF], pv[kVF + 2 + 12 + kFXF + kRF];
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
        for (int k = 0; k < kFXF; ++k) { pm[np] = xm(k); pv[np++] = xv(f, k); }   // effects (user 2026-11-29)
        // resonator: the Reso Width knob drives Width (Stereo) or Balance (Mono), as Speed / Pitch (user 2026-11-29)
        const int rout = getInt(rv(f, rOut));
        const bool routChanged = rout != mirROut_;
        const int kWidthPair = np + rWidth;
        for (int k = 0; k < kRF; ++k) { pm[np] = rm(k); pv[np++] = (k == rWidth && rout == 1) ? rv(f, rBal) : rv(f, k); }
        for (int k = 0; k < np; ++k)
        {
            const int m = pm[k];
            const int vpi = pv[k];
            const float mn = getNormalised(m), vn = getNormalised(vpi);
            if (f != mirFocus_ || (k == fSpeed && modeChanged) || (k == kWidthPair && routChanged)) { showN(m, vn); seen_[vpi] = vn; continue; }
            // a reset glide on this value (user 2026-11-29: the glide finishes first): the knob is put back
            const bool gl = (m == mp(fSpeed) && gliding(mode == 1 ? 1 : 0, f)) || (m == kFTime && gliding(2, f));
            if (gl) { if (mn != vn) showN(m, vn); seen_[m] = getNormalised(m); seen_[vpi] = vn; continue; }
            if (mn != seen_[m]) { seen_[m] = mn; if (vn != mn) showN(vpi, mn); }   // the mirror was turned
            else if (vn != seen_[vpi]) { seen_[vpi] = vn; showN(m, vn); }          // the voice changed (automation)
        }
        mirFocus_ = f;
        mirMode_ = mode;
        mirROut_ = rout;
    }
    int mirMode_ = -1;
    int mirROut_ = -1;

    // ---- PLAY header reset buttons (user 2026-11-29): 1x (VARI Speed), P 1x (STRETCH Pitch), T 1x (STRETCH Time) ----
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
        else if ((k == 1) == str) showN(mp(fSpeed), n);   // the Speed mirror shows Pitch in STRETCH (same knob scale)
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
        loopFrames(f, *s, a, b);
        if (viewFrozen_ && viewFrozenFor_ == s) { v0 = frozenV0_; v1 = frozenV1_; return true; }   // during a waveform drag
        const double z = std::max(1.0f, get(kZoom));
        const double w = s->frames / z;
        double c = (a + b) * 0.5;
        v0 = std::max(0.0, std::min(c - w * 0.5, s->frames - w));
        v1 = v0 + w;
        return true;
    }

    // ---- touch gestures ----
    struct Touch { bool down = false; float x = 0, y = 0; int target = -1; float ox = 0, oy = 0; double t0 = 0; float sx = 0, sy = 0; bool moved = false; int s0 = 0; };
    Touch ft_, wt_, lt_, et_[2][kVoices], mt_[2];
    int mtVoice_[2] = {0, 0};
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
        auto mx = [&](int v) { return (get(vp(v, fPan)) + 100.0f) / 200.0f * (kFieldW - kMarker) + kMarker * 0.5f; };
        auto my = [&](int v) { return param(vp(v, fLevel)).toNormalised(get(vp(v, fLevel))) * (kFieldH - kMarker) + kMarker * 0.5f; };
        const float px = x * (kFieldW + 2 * kPadM) - kPadM, py = y * (kFieldH + 2 * kPadM) - kPadM;
        if (pressed)
        {
            int best = -1; float bd = 1e9f;
            for (int v = 0; v < kVoices; ++v)
            {
                if (gest_[v].state == 2) continue;   // under gesture control: ignored until cleared (user 2026-11-29)
                const float d = std::hypot(px - mx(v), py - my(v));
                if (d < bd) { bd = d; best = v; }
            }
            ft_.target = bd <= kMarker ? best : -1;   // within one marker size of its centre
            if (ft_.target >= 0) { ft_.ox = px - mx(best); ft_.oy = py - my(best); show(kFocus, (float)best); }
        }
        if (down && ft_.target >= 0)
        {
            const int v = ft_.target;
            const float cx = std::max(0.0f, std::min(1.0f, (px - ft_.ox - kMarker * 0.5f) / (kFieldW - kMarker)));
            const float cy = std::max(0.0f, std::min(1.0f, (py - ft_.oy - kMarker * 0.5f) / (kFieldH - kMarker)));
            setVoiceN(v, fPan, cx);
            setVoiceN(v, fLevel, cy);
        }
        if (!down) ft_.target = -1;
    }

    void waveTouch(float x, bool down, bool pressed)
    {
        const Sample* s; double v0, v1, a, b;
        if (!view(s, v0, v1, a, b)) return;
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
        const double N = s->frames;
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

    // ---- envelope pages (user 2026-11-29: like the MPC's envelope editor, with points added and removed) ----
    // e = 0: amp envelope (ENV pages), e = 1: pan envelope (PAN sub-pages, bipolar around the centre)
    static constexpr float kEnvW = 1200, kEnvH = 320, kEnvHit = 36;   // canvas (skin: ENV / PAN pages)
    int envTapK_[2][kVoices] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    double envTapT_[2][kVoices] = {};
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
                // double tap on an inner point removes it (user: tap empty = add, drag = move, double-tap = remove)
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
    // CLEAR (user 2026-11-29): the shape only (amp: flat at 100 %, pan: flat at the centre); timing stays
    void clearPass()
    {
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
            show(gCol(e, v, c), (float)std::lround(std::max(0.0f, std::min(1.0f, val)) * (kEnvLevels - 1)));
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
            if (e.kind == 2)
            {
                if (assignVoice(focus(), storedOf(e.path), true, true)) show(kListOpen, 0.0f);   // a pick closes the panel
            }
            else browseTo(e.path);
        }
    }

    // ---- folder browser (user 2026-11-29: all drives + the plugin's samples; load on pick, max 5 min, shared) ----
    struct BEntry { std::string name, path; int kind = 1; };   // kind 0 = up, 1 = folder (or drive), 2 = WAV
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
        s->frames = (int)s->l.size();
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
        vsecs_[v].store(s ? s->frames / s->rate : 0.0);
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
            int me = -1;   // AMP ENV / PAN ENV canvas: edits the voice that has the focus when the finger goes down
            for (int g = 0; g < 2; ++g) if (e.idx == mTX(g) || e.idx == mTY(g)) me = g;
            if (me >= 0)
            {
                Touch& m = mt_[me];
                if (e.idx == mTX(me)) m.x = e.v; else m.y = e.v;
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

    // ---- display ----
    int lastScale_ = -1;
    int lastListScroll_ = -1;

    void displayPass()
    {
        const int sc = getInt(kTuning);
        if (sc != lastScale_) { lastScale_ = sc; loadScale(sc); }
        for (int v = 0; v < kVoices; ++v) show(kOn0 + v, playing_[v].load() ? 1.0f : 0.0f);
        const int f = focus();
        {   // PLAY header speed text: the MPC re-reads a Value label only when the value changes
            const std::string h = headerText(f);
            if (h != lastHdr_) { lastHdr_ = h; bump(kHdrSpd); }
        }
        show(kFocusOn, playing_[f].load() ? 1.0f : 0.0f);

        const Sample* s; double v0, v1, a, b;
        if (view(s, v0, v1, a, b))
        {
            const double w = v1 - v0;
            auto vx = [&](double fr) { return (float)std::max(0.0, std::min(1.0, (fr - v0) / w)); };
            show(kMkStart, vx(a));
            show(kMkEnd, vx(b));
            // waveform columns: max |x| per column, colour of the focused voice
            for (int c = 0; c < kCols; ++c)
            {
                const double c0 = v0 + w * c / kCols, c1 = v0 + w * (c + 1) / kCols;
                float pk = 0.0f;
                const int i0 = (int)c0, i1 = std::max(i0 + 1, (int)c1);
                if (i1 - i0 >= 2 * Sample::kPeakBlock)
                {
                    for (int k = i0 / Sample::kPeakBlock; k <= (i1 - 1) / Sample::kPeakBlock && k < (int)s->peak.size(); ++k) pk = std::max(pk, s->peak[(size_t)k]);
                }
                else
                {
                    for (int k = std::max(0, i0); k < std::min(s->frames, i1); ++k)
                    {
                        float x = std::fabs(s->l[(size_t)k]);
                        if (!s->r.empty()) x = std::max(x, std::fabs(s->r[(size_t)k]));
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
            for (int c = 0; c < kEnvCols; ++c) show(mCol(e, c), (float)(f * kEnvLevels + getInt(gCol(e, f, c))));
            show(mStereo(e), stereo_[f].load() ? 1.0f : 0.0f);
        }

        // Sample List (Q-Link 10, user 2026-11-29): a turn opens the closed list; while it is open, it scrolls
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
        if (open && !listWasOpen_ && !curPath.empty())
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
    // playheads (PLAY waveform, ENV1-4, PAN1-4) at 15 per second, in their own pass (user 2026-11-29). Measured on the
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
        // user 2026-11-29: only the focused voice's ENV / PAN playheads move (measured: the 8 playheads were 240 of
        // about 270 updates per second)
        for (int e = 0; e < 2; ++e) show(mHead(e), e == 0 ? envPhase_[f].load() : panPhase_[f].load());
        auto send = [&](int i) { if (dirty_[i]) { dirty_[i] = false; notifyHostParameterChanged(i); } };
        send(kPlayhead);
        for (int e = 0; e < 2; ++e) send(mHead(e));
    }
    bool listWasOpen_ = false;
    std::string lastHdr_;
    bool statusShown_ = false;
    int lastListQ_ = -1;

    std::atomic<uint32_t> blocks_{0};

    void workerLoop()
    {
        workerId_ = std::this_thread::get_id();
        double lastNotify = 0;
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
            if (tl > 0) { loadedAt_.store(0); mirFocus_ = -1; for (int i = 0; i < kNumParams; ++i) seen_[i] = getNormalised(i); }
            stagedPass();
            freeRetired();
            touchPass();
            gesturePass();
            glidePass();
            clearPass();
            learnPass();
            syncMirrors();
            syncRateTime();
            const double t = nowMs();
            if (t >= nextHeads_)
            {
                nextHeads_ = (t - nextHeads_ > 200.0) ? t + kHeadsPeriod : nextHeads_ + kHeadsPeriod;
                headsPass();
            }
            if (t - lastNotify >= 30)
            {
                lastNotify = t;
                displayPass();
                flush();
            }
        }
    }

    // ---- members ----
    std::vector<FileEntry> scales_;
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
