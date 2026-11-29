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
    kNumParams = kClear0 + 2 * kVoices
};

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
struct SnapTable { std::vector<float> cents; };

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
        if (numParams() != kNumParams) std::abort();

        for (int i = 0; i < kNumParams; ++i) seen_[i] = getNormalised(i);
        // a new instance: voices 1-4 get the plugin's samples 1-4 (constructor: file I/O allowed here)
        for (int v = 0; v < kVoices && v < (int)builtIn.size(); ++v) assignVoice(v, "content:" + builtIn[(size_t)v].name + ".wav", false);
        browseTo(builtIn.empty() ? std::string() : mpc::contentPath("Samples"));
        loadScale(getInt(kTuning));
        worker_ = std::thread([this] { workerLoop(); });
    }

    ~DriftLoop() override
    {
        quit_.store(true);
        if (worker_.joinable()) worker_.join();
        if (log_) std::fclose(log_);
    }

    // ------------------------------------------------------------------------------------------------
    // audio
    // ------------------------------------------------------------------------------------------------
    void prepare(double sr, int) override
    {
        sr_ = sr > 0 ? sr : 44100.0;
        gateStep_ = (float)(1.0 / (kGateSec * sr_));
    }

    void reset() override
    {
        for (Voice& vo : voices_) { vo.gate = false; vo.gain = 0.0f; vo.ramp = 0.0f; vo.init = false; }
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
            {   // diagnostic log (2026-11-29: pads gave no sound on the MPC)
                const uint32_t w = midiW_.load(std::memory_order_relaxed);
                midiLog_[w & (kMidiLog - 1)] = {ev.data[0], ev.data[1], ev.data[2]};
                midiW_.store(w + 1, std::memory_order_release);
            }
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

        blocks_.fetch_add(1, std::memory_order_relaxed);
        const float master = get(kMaster) <= -59.9f ? 0.0f : mpc::dsp::dbToGain(get(kMaster));
        const SnapTable* snap = snap_.load(std::memory_order_acquire);
        for (int v = 0; v < kVoices; ++v) renderVoice(v, outL, outR, n, master, snap);
    }

    // host thread: touch values into a ring (worker does the work)
    void parameterChanged(int index, float plain) override
    {
        // a burst of parameter writes from another thread = a state restore (the framework sets every parameter,
        // then calls loadExtraState): the worker holds still meanwhile (see workerLoop)
        if (std::this_thread::get_id() != workerId_) foreign_.fetch_add(1, std::memory_order_relaxed);
        bool envTouchParam = false;
        for (int e = 0; e < 2; ++e) for (int v = 0; v < kVoices; ++v) if (index == gTX(e, v) || index == gTY(e, v)) envTouchParam = true;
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
                    std::snprintf(b, sizeof b, "%+.1fc x%.3f", plain, std::pow(2.0, plain / 1200.0)); out = b; return true;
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
        if (index == kMaster && plain <= -59.9f) { out = "-inf dB"; return true; }
        if (index == kZoom) { std::snprintf(b, sizeof b, "x%.1f", plain); out = b; return true; }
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

    void saveExtraState(std::vector<uint8_t>& out) override
    {
        // version 3: the sample path of each voice ("content:<file>" = the plugin's own Content/Samples), then the
        // gestures (playing ones; per voice: u16 count, u8 has speed, then count x (u16 pan, u16 level [, u16 speed]))
        loadedAt_.store(nowMs());   // a save: the display stays still for a moment (the host may restore this state next)
        out.push_back(3);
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
            out.push_back((uint8_t)(c & 0xFF)); out.push_back((uint8_t)(c >> 8));
            out.push_back(hs ? 1 : 0);
            auto u16 = [&](float f) { const uint16_t a = (uint16_t)std::lround(std::max(0.0f, std::min(1.0f, f)) * 65535.0f); out.push_back((uint8_t)(a & 0xFF)); out.push_back((uint8_t)(a >> 8)); };
            for (size_t i = 0; i < c; ++i) { u16(g.x[i]); u16(g.y[i]); if (hs) u16(g.sp[i]); }
        }
    }

    void loadExtraState(const uint8_t* d, size_t n) override
    {
        if (n < 1 || d[0] < 1 || d[0] > 3) return;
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
                const bool hs = d[p++] != 0;
                const size_t per = hs ? 6 : 4;
                if (p + c * per > n) break;
                Gesture& g = gest_[v];
                g.x.resize(c); g.y.resize(c); g.sp.assign(hs ? c : 0, 0.0f);
                auto rd = [&](size_t q) { return (d[q] | (d[q + 1] << 8)) / 65535.0f; };
                for (size_t i = 0; i < c; ++i, p += per)
                {
                    g.x[i] = rd(p); g.y[i] = rd(p + 2);
                    if (hs) g.sp[i] = rd(p + 4);
                }
                g.hasSpeed = hs;
                g.state = c >= 2 ? 2 : 0;
                g.t0 = nowMs();
            }
        }
        {
            std::lock_guard<std::mutex> l(stageM_);
            for (int v = 0; v < kVoices; ++v) stagedPaths_[v] = staged[v];
        }
        stagedPending_.store(true);   // the worker loads the files
        loadedAt_.store(nowMs());     // the worker holds still for a moment, then takes the mirrors from the voices
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "driftLoop";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC('B', 'x', 'D', 'l');
        info.version = 100;   // 0.1.0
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

    void renderVoice(int v, float* outL, float* outR, int n, float master, const SnapTable* snap)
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

        float cents = get(vp(v, fSpeed));
        if (getInt(vp(v, fSnap)) == 1 && snap && !snap->cents.empty())
        {
            const auto& c = snap->cents;
            auto it = std::lower_bound(c.begin(), c.end(), cents);
            float best = it == c.end() ? c.back() : *it;
            if (it != c.begin() && std::fabs(*(it - 1) - cents) < std::fabs(best - cents)) best = *(it - 1);
            cents = best;
        }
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
        const float attS = get(kAtt0 + v), relS = get(kRel0 + v);
        const float attStep = attS <= 0.0005f ? 1.0f : (float)(1.0 / (attS * sr_));
        const float relStep = relS <= 0.0005f ? 1.0f : (float)(1.0 / (relS * sr_));
        // envelopes of this voice (amp, pan): points (sorted by x) copied once per block
        EnvBlk eb[2];
        for (int e = 0; e < 2; ++e) loadEnv(e, v, eb[e]);
        const bool panEnv = !stereo;   // user 2026-11-29: the pan envelope is off for stereo samples
        float ephase = 0.0f, pphase = 0.0f;
        const float basePan = get(vp(v, fPan)) * 0.01f;

        // a silent voice (gate closed, release done): only the position moves on (Ghost needs it, user 2026-11-29: no
        // audio work while off). Same wraps, Rand Pos and envelope phases as below, no sample reads, fades or gains.
        if (!vo.gate && vo.ramp <= 0.0f)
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
            // pad attack / release (user 2026-11-29): a ramp 0..1, heard as ramp^3 (exponential-like: even in loudness)
            if (vo.gate) { vo.ramp += attStep; if (vo.ramp > 1.0f) vo.ramp = 1.0f; }
            else { vo.ramp -= relStep; if (vo.ramp < 0.0f) vo.ramp = 0.0f; }
            vo.gain = vo.ramp * vo.ramp * vo.ramp;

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
            const float g = vo.gain * lv * master * (xin ? 1.0f : env);   // in a crossfade the heads carry their envelopes
            outL[i] += sl * g * gl;
            if (outR) outR[i] += sr * g * gr;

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
    struct Gesture { int state = 0; std::vector<float> x, y, sp; bool hasSpeed = false; double t0 = 0, lastPress = -1e9; };
    Gesture gest_[kVoices];
    std::mutex gestM_;   // the data (worker writes, state save reads)
    void gesturePass()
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
                if (now - g.lastPress < kDoubleTap) { g.state = 0; g.x.clear(); g.y.clear(); g.sp.clear(); g.lastPress = -1e9; }   // clear
                else { g.state = 1; g.x.clear(); g.y.clear(); g.sp.clear(); g.t0 = now; g.lastPress = now; }
            }
            else if (g.state == 1)   // release while recording: play it back (a gesture needs 2 points or more)
            {
                std::lock_guard<std::mutex> l(gestM_);
                g.state = g.x.size() >= 2 ? 2 : 0;
                g.hasSpeed = false;
                for (float v2 : g.sp) if (std::fabs(v2 - g.sp.front()) > 1e-6f) { g.hasSpeed = true; break; }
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
                    g.sp.push_back(getNormalised(vp(v, fSpeed)));
                }
            }
            else if (g.state == 2 && g.x.size() >= 2)
            {
                const double pos = std::fmod((now - g.t0) / kGestStep, (double)g.x.size());
                const size_t i0 = (size_t)pos, i1 = (i0 + 1) % g.x.size();
                const float f = (float)(pos - (double)i0);
                setVoiceN(v, fPan, g.x[i0] + (g.x[i1] - g.x[i0]) * f);
                setVoiceN(v, fLevel, g.y[i0] + (g.y[i1] - g.y[i0]) * f);
                if (g.hasSpeed && g.sp.size() == g.x.size()) setVoiceN(v, fSpeed, g.sp[i0] + (g.sp[i1] - g.sp[i0]) * f);
            }
            show(kGState0 + v, (float)g.state);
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
        for (int k = 0; k < kVF; ++k)
        {
            const int m = mp(k), vpi = vp(f, k);
            const float mn = getNormalised(m), vn = getNormalised(vpi);
            if (f != mirFocus_) { showN(m, vn); seen_[vpi] = vn; continue; }
            if (mn != seen_[m]) { seen_[m] = mn; if (vn != mn) showN(vpi, mn); }   // the mirror was turned
            else if (vn != seen_[vpi]) { seen_[vpi] = vn; showN(m, vn); }          // the voice changed (automation)
        }
        mirFocus_ = f;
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
    Touch ft_, wt_, lt_, et_[2][kVoices];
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
        show(gHead(e, v), e == 0 ? envPhase_[v].load() : panPhase_[v].load());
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
        show(kFocusOn, playing_[f].load() ? 1.0f : 0.0f);

        const Sample* s; double v0, v1, a, b;
        if (view(s, v0, v1, a, b))
        {
            const double w = v1 - v0;
            auto vx = [&](double fr) { return (float)std::max(0.0, std::min(1.0, (fr - v0) / w)); };
            show(kMkStart, vx(a));
            show(kMkEnd, vx(b));
            show(kPlayhead, vx(posFrames_[f].load()));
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
            show(kPlayhead, 0.0f);
            for (int c = 0; c < kCols; ++c) show(kWave0 + c, (float)(f * kLevels));
        }

        for (int e = 0; e < 2; ++e) for (int v = 0; v < kVoices; ++v) envDisplay(e, v);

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
    bool listWasOpen_ = false;
    bool statusShown_ = false;
    int lastListQ_ = -1;

    struct MidiRec { uint8_t a, b, c; };
    static constexpr uint32_t kMidiLog = 256;
    MidiRec midiLog_[kMidiLog];
    std::atomic<uint32_t> midiW_{0};
    uint32_t midiR_ = 0;
    std::atomic<uint32_t> blocks_{0};
    FILE* log_ = nullptr;
    double lastLogState_ = 0;
    void logPass(double t)
    {
        if (!log_) return;
        const uint32_t w = midiW_.load(std::memory_order_acquire);
        for (; midiR_ != w; ++midiR_)
        {
            const MidiRec& m = midiLog_[midiR_ & (kMidiLog - 1)];
            std::fprintf(log_, "%.3f midi %02x %d %d\n", t / 1000.0, m.a, m.b, m.c);
        }
        if (t - lastLogState_ >= 1000)
        {
            lastLogState_ = t;
            std::fprintf(log_, "%.3f state blocks=%u note1=%d ch=%d gates=%d%d%d%d samples=%d\n", t / 1000.0, blocks_.load(),
                         getInt(kNote0), getInt(kMidiCh), (int)playing_[0].load(), (int)playing_[1].load(),
                         (int)playing_[2].load(), (int)playing_[3].load(), (int)cache_.size());
        }
        std::fflush(log_);
    }

    void workerLoop()
    {
        workerId_ = std::this_thread::get_id();
        log_ = std::fopen("/tmp/driftloop.log", "w");
        double lastNotify = 0;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (foreign_.exchange(0, std::memory_order_relaxed) > 40) loadedAt_.store(nowMs());
            const double tl = loadedAt_.load();
            if (tl > 0 && nowMs() - tl < 300.0)   // a state save / load: the display and the mirrors hold still
            {
                mirFocus_ = -1;
                gesturePass();   // gesture pads never wait (a recording keeps its timing); touches are handled after the hold
                continue;
            }
            if (tl > 0) { loadedAt_.store(0); mirFocus_ = -1; for (int i = 0; i < kNumParams; ++i) seen_[i] = getNormalised(i); }
            stagedPass();
            freeRetired();
            touchPass();
            gesturePass();
            clearPass();
            learnPass();
            syncMirrors();
            syncRateTime();
            const double t = nowMs();
            logPass(t);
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
