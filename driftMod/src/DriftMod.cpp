// driftMod - a bank of 8 LFOs and 8 drawn envelopes that move MPC parameters through paramBridge.
// blackdingus, MIT licence.
//
// Signal flow (no audio: the two outputs stay silent):
//   MIDI notes (pads 1-8 = envelopes, pads 9-16 = LFOs, bank A) -> dm_engine.h Bank, once per audio block
//   -> 16 outputs (atomics) -> control thread every 10 ms: mix per target (centre + amounts), send changed values
//   through paramBridge (param_bridge_api.h), screen texts and pictures (at most 6 screen reports per 10 ms, as
//   gestureSeq), pad colours (as driftLoop).
// User decisions: ~/Dropbox/MPC/notes/mpc-plugins/driftmod-decisions.md.

#include "mpc_plugin.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include "../../common/finger_list.h"
#include "../../common/param_bridge_api.h"
#include "../../common/rt_util.h"
#include "../../common/keep_automation.h"   // automation targets (user 2026-12-12)
#include "../../common/seq_bus.h"           // seqSwitch: the sessions follow its commands (user 2026-12-12)
#include "dm_engine.h"
#include "dm_params.h"

using namespace dmp;

static const char kUid[] = "BxMb";

class DriftMod : public mpc::Plugin
{
public:
    static constexpr int kTickMs = 10, kMaxNotify = 6;   // control tick; screen reports per tick (gestureSeq)
    static constexpr int kAllLayers = 0x4000;             // a keygroup target that writes all 8 layers (as percSeq)
    static constexpr int kSlotsAll = dme::kAllSlots;      // 32: modulator m (env 0-7, lfo 8-15) x 2 slots

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "driftMod";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);   // must match plugin.json "uid"
        info.version = 100;   // 0.1.0.0
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        return info;
    }
    DriftMod() : mpc::Plugin(makeInfo())
    {
        addParams();
        for (float& v : lastSeen_) v = -1.0f;
        for (float& v : lastVal_) v = -1.0f;
        for (int i = 0; i < kN; ++i) { envStore_[i] = dme::EnvSet(); }
        publishEnvs();
        for (auto& ses : sessions_) ses = defaultSession();   // sessions 2-32 start at the default settings
        // no paramBridge call here: the control thread loads it (an audio thread must not)
        ctl_ = std::thread([this] { ctlLoop(); });
    }
    ~DriftMod() override
    {
        quit_.store(true);
        if (ctl_.joinable()) ctl_.join();
        seqBus_.close();
    }

    // ===== parameters ==============================================================================================
    void addDisp(mpc::Param p) { p.automatable = false; addParam(p); }
    void addParams()
    {
        static const char* spNames[kSPs] = {"PW", "Rough", "Pull", "Lorenz", "Roessler", "Logistic", "Change", "Henon",
                                            "Exp Curve", "Shark", "Decay", "Steps"};
        std::vector<std::string> divs, shapes;
        for (int i = 0; i < mshape::kDivs; ++i) divs.push_back(mshape::divName(i));
        for (int i = 0; i < mshape::kShapes; ++i) shapes.push_back(mshape::shapeName(i));
        auto id = [](const char* k, int i, const char* f) { return std::string(k) + std::to_string(i + 1) + f; };
        addDisp(mpc::floatParam("seen", "Seen", 0, 1, 0, "", 0));                                    // 0: harmless
        static const int defNote[16] = {72, 74, 76, 77, 79, 81, 83, 84, 86, 88, 89, 91, 93, 95, 96, 98};   // measured pads 1-16
        for (int i = 0; i < kN; ++i)
        {
            const std::string n = "L" + std::to_string(i + 1) + " ";
            addParam(mpc::logParam(id("l", i, "rate").c_str(), (n + "Rate").c_str(), 0.01f, 50.0f, 1.0f, "Hz", 2));
            addParam(mpc::choiceParam(id("l", i, "div").c_str(), (n + "Div").c_str(), divs, mshape::kDivDefault));
            addParam(mpc::boolParam(id("l", i, "sync").c_str(), (n + "Sync").c_str(), false));
            addParam(mpc::choiceParam(id("l", i, "shape").c_str(), (n + "Shape").c_str(), shapes, 0));
            for (int k = 0; k < kSPs; ++k)
                addParam(mpc::floatParam((id("l", i, "sp") + std::to_string(k)).c_str(), (n + spNames[k]).c_str(), 0, 1,
                                         mshape::paramSpec(spShape(k)).def, "", 3));
            addParam(mpc::floatParam(id("l", i, "phase").c_str(), (n + "Phase").c_str(), 0, 360, 0, "deg", 0));
            addParam(mpc::boolParam(id("l", i, "bip").c_str(), (n + "Bipolar").c_str(), true));
            addParam(mpc::choiceParam(id("l", i, "gate").c_str(), (n + "Gate").c_str(), {"PAD", "LATCH", "ALWAYS"}, 0));
            addParam(mpc::boolParam(id("l", i, "restart").c_str(), (n + "Restart").c_str(), false));
            addParam(mpc::boolParam(id("l", i, "reset").c_str(), (n + "Reset").c_str(), false));
            addParam(mpc::boolParam(id("l", i, "vel").c_str(), (n + "Vel").c_str(), false));
            addParam(mpc::floatParam(id("l", i, "onset").c_str(), (n + "Onset").c_str(), 0, 10, 0.10f, "s", 2, 0.4f));
            addParam(mpc::floatParam(id("l", i, "release").c_str(), (n + "Release").c_str(), 0, 10, 0.50f, "s", 2, 0.4f));
            addParam(mpc::floatParam(id("l", i, "amt1").c_str(), (n + "Amt 1").c_str(), -100, 100, 0, "%", 0));
            addParam(mpc::floatParam(id("l", i, "amt2").c_str(), (n + "Amt 2").c_str(), -100, 100, 0, "%", 0));
            addParam(mpc::intParam(id("l", i, "note").c_str(), (n + "Note").c_str(), 0, 127, defNote[8 + i]));
        }
        for (int i = 0; i < kN; ++i)
        {
            const std::string n = "E" + std::to_string(i + 1) + " ";
            addParam(mpc::logParam(id("e", i, "time").c_str(), (n + "Time").c_str(), 0.01f, 30.0f, 2.0f, "s", 2));
            addParam(mpc::choiceParam(id("e", i, "div").c_str(), (n + "Div").c_str(), divs, mshape::kDivDefault));
            addParam(mpc::boolParam(id("e", i, "sync").c_str(), (n + "Sync").c_str(), false));
            addParam(mpc::choiceParam(id("e", i, "mode").c_str(), (n + "Mode").c_str(), {"1-SHOT", "SUS", "LOOP"}, 0));
            addParam(mpc::intParam(id("e", i, "sus").c_str(), (n + "Sus Pt").c_str(), 2, kPts - 1, 2));
            addParam(mpc::boolParam(id("e", i, "bip").c_str(), (n + "Bipolar").c_str(), false));
            addParam(mpc::boolParam(id("e", i, "vel").c_str(), (n + "Vel").c_str(), false));
            addParam(mpc::floatParam(id("e", i, "amt1").c_str(), (n + "Amt 1").c_str(), -100, 100, 0, "%", 0));
            addParam(mpc::floatParam(id("e", i, "amt2").c_str(), (n + "Amt 2").c_str(), -100, 100, 0, "%", 0));
            addParam(mpc::intParam(id("e", i, "note").c_str(), (n + "Note").c_str(), 0, 127, defNote[i]));
        }
        // ---- UI (not automatable); the order follows dm_params.h UiField ----
        std::vector<std::string> sel;
        for (int i = 1; i <= kN; ++i) sel.push_back(std::to_string(i));
        addDisp(mpc::choiceParam("lsel", "LFO Sel", sel, 0));
        addDisp(mpc::choiceParam("esel", "ENV Sel", sel, 0));
        addDisp(mpc::floatParam("mrate", "Rate", 0, 1, 0.5f, "", 3));
        addDisp(mpc::choiceParam("mshape", "Shape", shapes, 0));
        addDisp(mpc::floatParam("msp", "Shape Param", 0, 1, 0.5f, "", 3));
        addDisp(mpc::floatParam("mspname", "SP Name", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("mphase", "Phase", 0, 360, 0, "deg", 0));
        addDisp(mpc::boolParam("msync", "Sync", false));
        addDisp(mpc::choiceParam("mgate", "Gate", {"PAD", "LATCH", "ALWAYS"}, 0));
        addDisp(mpc::boolParam("mrestart", "Restart", false));
        addDisp(mpc::boolParam("mreset", "Reset", false));
        addDisp(mpc::boolParam("mvel", "Vel", false));
        addDisp(mpc::floatParam("monset", "Onset", 0, 10, 0.10f, "s", 2, 0.4f));
        addDisp(mpc::floatParam("mrelease", "Release", 0, 10, 0.50f, "s", 2, 0.4f));
        addDisp(mpc::floatParam("mlamt1", "Amount 1", -100, 100, 0, "%", 0));
        addDisp(mpc::floatParam("mlamt2", "Amount 2", -100, 100, 0, "%", 0));
        addDisp(mpc::boolParam("mlbip", "Bipolar", true));
        for (int k = 0; k < 4; ++k) addDisp(mpc::floatParam(("lslot" + std::to_string(k)).c_str(), ("L Slot Text " + std::to_string(k + 1)).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("lassign1", "L Assign 1", false));
        addDisp(mpc::boolParam("lassign2", "L Assign 2", false));
        for (int c = 0; c < kLCols; ++c) addDisp(mpc::intParam(("lcol" + std::to_string(c)).c_str(), ("LP " + std::to_string(c)).c_str(), 0, 2 * kLLevels - 1, 0));
        addDisp(mpc::floatParam("mtime", "Time", 0, 1, 0.5f, "", 3));
        addDisp(mpc::boolParam("mesync", "E Sync", false));
        addDisp(mpc::choiceParam("mmode", "Mode", {"1-SHOT", "SUS", "LOOP"}, 0));
        addDisp(mpc::intParam("msus", "Sus Point", 2, kPts - 1, 2));
        addDisp(mpc::boolParam("mebip", "E Bipolar", false));
        addDisp(mpc::boolParam("mevel", "E Vel", false));
        addDisp(mpc::boolParam("mclear", "Clear", false));
        addDisp(mpc::floatParam("meamt1", "E Amount 1", -100, 100, 0, "%", 0));
        addDisp(mpc::floatParam("meamt2", "E Amount 2", -100, 100, 0, "%", 0));
        for (int k = 0; k < 4; ++k) addDisp(mpc::floatParam(("eslot" + std::to_string(k)).c_str(), ("E Slot Text " + std::to_string(k + 1)).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("eassign1", "E Assign 1", false));
        addDisp(mpc::boolParam("eassign2", "E Assign 2", false));
        addDisp(mpc::intParam("mcount", "Points", 2, kPts, 3));
        for (int k = 0; k < kPts; ++k) addDisp(mpc::floatParam(("mx" + std::to_string(k)).c_str(), ("X" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        for (int k = 0; k < kPts; ++k) addDisp(mpc::floatParam(("my" + std::to_string(k)).c_str(), ("Y" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("etx", "Touch X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("ety", "Touch Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("ehead", "Head", 0, 1, 0, "", 4));
        for (int c = 0; c < kECols; ++c) addDisp(mpc::intParam(("ecol" + std::to_string(c)).c_str(), ("EC " + std::to_string(c)).c_str(), 0, 2 * kELevels - 1, 0));
        for (int m = 0; m < 2 * kN; ++m) addDisp(mpc::boolParam(("ovlit" + std::to_string(m)).c_str(), ((m < kN ? "Ov E" : "Ov L") + std::to_string(m % kN + 1)).c_str(), false));
        for (int j = 0; j < kOvSlots; ++j) addDisp(mpc::floatParam(("ovtext" + std::to_string(j)).c_str(), ("Ov Text " + std::to_string(j + 1)).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::intParam("ovpick", "Ov Pick", 0, 2 * kN, 0));
        addDisp(mpc::boolParam("learn", "Learn", false));
        addDisp(mpc::floatParam("status", "Status", 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("asopen", "Assign Open", false));
        addDisp(mpc::floatParam("astitle", "Assign Title", 0, 1, 0, "", 0));
        addDisp(mpc::intParam("astarget", "Target", 0, 129, 128));
        addDisp(mpc::boolParam("aslearn", "As Learn", false));
        addDisp(mpc::boolParam("aspop", "Populate", false));
        addDisp(mpc::floatParam("ascentre", "Centre", 0, 1, 0.5f, "", 3));
        for (int r = 0; r < kTrRows; ++r) addDisp(mpc::floatParam(("trrow" + std::to_string(r)).c_str(), ("Track Row " + std::to_string(r + 1)).c_str(), 0, 1, 0, "", 0));
        for (int r = 0; r < kTrRows; ++r) addDisp(mpc::boolParam(("trsel" + std::to_string(r)).c_str(), ("Track Sel " + std::to_string(r + 1)).c_str(), false));
        addDisp(mpc::floatParam("trtx", "Track X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("trty", "Track Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("trqs", "Track", 0, 1, 0.5f, "", 2));
        for (int p = 0; p < kBar; ++p)
        {
            addDisp(mpc::floatParam(("trbx" + std::to_string(p)).c_str(), ("TBar X" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam(("trby" + std::to_string(p)).c_str(), ("TBar Y" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
        }
        for (int r = 0; r < kPrRows; ++r) addDisp(mpc::floatParam(("prrow" + std::to_string(r)).c_str(), ("Param Row " + std::to_string(r + 1)).c_str(), 0, 1, 0, "", 0));
        for (int r = 0; r < kPrRows; ++r) addDisp(mpc::boolParam(("prsel" + std::to_string(r)).c_str(), ("Param Sel " + std::to_string(r + 1)).c_str(), false));
        addDisp(mpc::floatParam("prtx", "Param X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("prty", "Param Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("prqs", "Param", 0, 1, 0.5f, "", 2));
        for (int p = 0; p < kBar; ++p)
        {
            addDisp(mpc::floatParam(("prbx" + std::to_string(p)).c_str(), ("PBar X" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam(("prby" + std::to_string(p)).c_str(), ("PBar Y" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
        }
        addDisp(mpc::intParam("listopen", "List Open", 0, 1, 0));
        addDisp(mpc::boolParam("targeton", "Target On", true));
        addDisp(mpc::boolParam("centreon", "Centre On", false));
        // CENTRE faders on the LFO / ENV pages (user 2026-12-12; appended, ids stable)
        for (const char* pg : {"l", "e"})
            for (int k = 1; k <= 2; ++k)
                addDisp(mpc::floatParam((std::string(pg) + "ctr" + std::to_string(k)).c_str(),
                                        (std::string(pg[0] == 'l' ? "L" : "E") + " Centre " + std::to_string(k)).c_str(), 0, 1, 0.5f, "", 3));
        for (const char* pg : {"l", "e"})
            for (int k = 1; k <= 2; ++k)
                for (const char* end : {"lo", "hi"})
                    addDisp(mpc::intParam((std::string(pg) + "band" + std::to_string(k) + end).c_str(),
                                          (std::string(pg[0] == 'l' ? "L" : "E") + " Band " + std::to_string(k) + (end[0] == 'l' ? " Lo" : " Hi")).c_str(),
                                          0, kBandW, 0));
        for (const char* pg : {"l", "e"})
            for (int k = 1; k <= 2; ++k)
                addDisp(mpc::boolParam((std::string(pg) + "ctron" + std::to_string(k)).c_str(),
                                       (std::string(pg[0] == 'l' ? "L" : "E") + " Ctr On " + std::to_string(k)).c_str(), false));
        // RUN / GATE (user 2026-12-12): the page mirrors, then the stored settings (automatable)
        addDisp(mpc::choiceParam("mrun", "Run", {"FREE", "PLAY"}, 0));
        addDisp(mpc::choiceParam("merun", "E Run", {"FREE", "PLAY"}, 0));
        addDisp(mpc::choiceParam("megate", "E Gate", {"PAD", "LATCH", "ALWAYS"}, 0));
        for (int i = 0; i < kN; ++i) addParam(mpc::choiceParam(id("l", i, "run").c_str(), ("L" + std::to_string(i + 1) + " Run").c_str(), {"FREE", "PLAY"}, 0));
        for (int i = 0; i < kN; ++i) addParam(mpc::choiceParam(id("e", i, "run").c_str(), ("E" + std::to_string(i + 1) + " Run").c_str(), {"FREE", "PLAY"}, 0));
        for (int i = 0; i < kN; ++i) addParam(mpc::choiceParam(id("e", i, "gate").c_str(), ("E" + std::to_string(i + 1) + " Gate").c_str(), {"PAD", "LATCH", "ALWAYS"}, 0));
        // SESSIONS (user 2026-12-12): the session (automatable), then the SESSION page's display parameters
        addParam(mpc::intParam("session", "Session", 1, kSessions, 1));
        addDisp(mpc::intParam("sescur", "Ses Cur", 0, kSessions - 1, 0));
        addDisp(mpc::intParam("seswait", "Ses Wait", 0, kSessions, 0));
        addDisp(mpc::intParam("sespick", "Ses Pick", 0, kSessions, 0));
        addDisp(mpc::boolParam("sescopy", "Ses Copy", false));
        addDisp(mpc::boolParam("sespaste", "Ses Paste", false));
        addDisp(mpc::boolParam("sesclear", "Ses Clear", false));
        // the pad-note settings of the LFOs and envelopes are setup, not automation targets (user 2026-12-12)
        for (mpc::Param& p : params_)
        {
            const std::string k = keepauto::pattern(p.name);
            if (k == "L# Note" || k == "E# Note") p.automatable = false;
        }
        if (numParams() != kNumParams) mpc::log("driftMod: parameter count %d != %d", numParams(), kNumParams);
    }

    // ===== audio thread ============================================================================================
    void prepare(double sr, int) override { sr_ = sr; }
    void reset() override
    {
        for (int i = 0; i < kN; ++i) { bank_.lfo[i].open = false; bank_.env[i].held = false; }
        bank_.reseed();   // new random seeds at every load (user 2026-12-10)
    }
    void readSets(dme::LfoSet* ls, dme::EnvSet* es, int* notes) const
    {
        for (int i = 0; i < kN; ++i)
        {
            dme::LfoSet& s = ls[i];
            s.rateHz = get(lp(i, lRate));
            s.div = getInt(lp(i, lDiv));
            s.sync = getBool(lp(i, lSync));
            s.shape = std::max(0, std::min(mshape::kShapes - 1, getInt(lp(i, lShape))));
            const int sl = spSlot(s.shape);
            s.sp = sl >= 0 ? get(lp(i, lSP0 + sl)) : 0.0f;
            s.phase = get(lp(i, lPhase)) / 360.0f;
            s.bipolar = getBool(lp(i, lBipolar));
            s.gate = getInt(lp(i, lGate));
            s.restart = getBool(lp(i, lRestart));
            s.reset = getBool(lp(i, lReset));
            s.vel = getBool(lp(i, lVel));
            s.onset = get(lp(i, lOnset));
            s.release = get(lp(i, lRelease));
            s.runPlay = getInt(lRunP(i)) == 1;
            notes[kN + i] = getInt(lp(i, lNote));
        }
        const int pub = envPub_.load(std::memory_order_acquire);
        envUse_.store(pub, std::memory_order_release);
        for (int i = 0; i < kN; ++i)
        {
            dme::EnvSet& s = es[i];
            s = envBuf_[pub][i];   // the points (control thread)
            s.timeSec = get(ep(i, eTime));
            s.div = getInt(ep(i, eDiv));
            s.sync = getBool(ep(i, eSync));
            s.mode = getInt(ep(i, eMode));
            s.sus = getInt(ep(i, eSus)) - 1;
            s.bipolar = getBool(ep(i, eBipolar));
            s.vel = getBool(ep(i, eVel));
            s.gate = getInt(eGateP(i));
            s.runPlay = getInt(eRunP(i)) == 1;
            notes[i] = getInt(ep(i, eNote));
        }
    }
    void process(mpc::ProcessContext& ctx) override
    {
        dme::LfoSet ls[kN];
        dme::EnvSet es[kN];
        int notes[2 * kN];
        readSets(ls, es, notes);
        const bool learning = getBool(up(uLearn));
        for (int e = 0; e < ctx.numMidiEvents; ++e)
        {
            const mpc::MidiEvent& ev = ctx.midi[e];
            if (ev.isAllNotesOff()) { bank_.allNotesOff(ls, es); padHeld_.store(0); continue; }
            if (!ev.isNoteOn() && !ev.isNoteOff()) continue;
            const bool on = ev.isNoteOn();
            if (on) padTouched_.store(1, std::memory_order_relaxed);
            if (learning) { if (on) learnRing_.push((uint8_t)ev.note(), 0, 0); continue; }   // LEARN: pads do not play
            bank_.note(ev.note(), ev.velocity(), on, notes, ls, es);
            uint32_t held = padHeld_.load(std::memory_order_relaxed);
            for (int m = 0; m < 2 * kN; ++m)
                if (notes[m] == ev.note()) held = on ? held | (1u << m) : held & ~(1u << m);
            padHeld_.store(held, std::memory_order_relaxed);
        }
        dme::TransportIn t;
        t.playing = ctx.transport.playing;
        t.ppqValid = ctx.transport.ppqValid;
        t.bpm = ctx.transport.tempoValid ? ctx.transport.bpm : 120.0;
        t.ppq = ctx.transport.ppqPos;
        t.barBeats = ctx.transport.timeSigDenominator > 0 ? 4.0 * ctx.transport.timeSigNumerator / ctx.transport.timeSigDenominator : 4.0;
        tempoGuess_.store((float)t.bpm, std::memory_order_relaxed);
        // SESSIONS: a seqSwitch command at its time; the knob / buttons at the next bar line (at once while stopped)
        {
            const double qps = t.bpm / 60.0 / (sr_ > 0 ? sr_ : 44100.0);
            int q = -1;
            if (seqBus_.block(t.playing, t.ppq, qps, ctx.numFrames, q) >= 0 && q >= 0 && q < kSessions)
            {
                applySes_.store(q, std::memory_order_release);
                reqSes_.store(-1, std::memory_order_release);
            }
            busWait_.store(seqBus_.follow.waiting ? seqBus_.follow.seq + 1 : 0, std::memory_order_release);
            int r = reqSes_.load(std::memory_order_acquire);
            if (r >= 0)
            {
                bool now = !t.playing || !t.ppqValid;
                if (!now)
                {
                    const double bq = t.barBeats > 0.0 ? t.barBeats : 4.0;
                    const double line = std::ceil(t.ppq / bq - 1e-9) * bq;   // the next bar line (or this one)
                    now = line < t.ppq + qps * ctx.numFrames;
                }
                const int want = r;
                if (now && reqSes_.compare_exchange_strong(r, -1)) applySes_.store(want, std::memory_order_release);
            }
        }
        bank_.tick(ctx.numFrames / (sr_ > 0 ? sr_ : 44100.0), t, ls, es);
        for (int i = 0; i < kN; ++i)
        {
            out_[i].store(bank_.env[i].out, std::memory_order_relaxed);
            out_[kN + i].store(bank_.lfo[i].out, std::memory_order_relaxed);
            envRun_[i].store(bank_.env[i].running(), std::memory_order_relaxed);
            envPh_[i].store((float)bank_.env[i].ph, std::memory_order_relaxed);
            lfoLevel_[i].store(bank_.lfo[i].level, std::memory_order_relaxed);
            lfoRaw_[i].store(bank_.lfo[i].core.value(ls[i].shape, ls[i].phase, ls[i].sp), std::memory_order_relaxed);
            lfoOpen_[i].store(bank_.lfo[i].gateOpen(ls[i]), std::memory_order_relaxed);
        }
        blocks_.fetch_add(1, std::memory_order_relaxed);
        // the outputs stay silent (the framework cleared them)
    }

    // ===== texts ===================================================================================================
    static std::string noteName(int n)   // MPC names: 60 = C3
    {
        static const char* nm[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        return std::to_string(n) + " " + nm[((n % 12) + 12) % 12] + std::to_string(n / 12 - 2);
    }
    // value texts with units (the MPC does not append the unit label, docs/host-contract.md)
    static std::string secs(float v) { char b[24]; std::snprintf(b, sizeof b, "%.2f s", v); return b; }
    static std::string pct(float v) { const int n = (int)std::lround(v); return (n > 0 ? "+" : "") + std::to_string(n) + " %"; }
    static std::string deg(float v) { return std::to_string((int)std::lround(v)) + "\xc2\xb0"; }
    bool formatValue(int index, float plain, std::string& out) override
    {
        if (index == kSeen) { seenAt_.store(nowMs(), std::memory_order_relaxed); out = " "; return true; }
        if (index >= kL0 && index < kE0)
        {
            const int f = (index - kL0) % kLS;
            if (f == lOnset || f == lRelease) { out = secs(plain); return true; }
            if (f == lAmt1 || f == lAmt2) { out = pct(plain); return true; }
            if (f == lPhase) { out = deg(plain); return true; }
        }
        if (index >= kE0 && index < kU0)
        {
            const int f = (index - kE0) % kES;
            if (f == eAmt1 || f == eAmt2) { out = pct(plain); return true; }
        }
        {
            const int u = index - kU0;
            if (u == uMOnset || u == uMRelease) { out = secs(plain); return true; }
            if (u == uMPhase) { out = deg(plain); return true; }
            if ((u == uMLAmt1 || u == uMLAmt2 || u == uMEAmt1 || u == uMEAmt2) && !getBool(up(uAsOpen))) { out = pct(plain); return true; }
        }
        if (index >= kL0 && index < kE0)
        {
            const int f = (index - kL0) % kLS;
            if (f == lNote) { out = noteName((int)std::lround(plain)); return true; }
            if (f >= lSP0 && f < lSP0 + kSPs) { out = spText(spShape(f - lSP0), plain); return true; }
            return false;
        }
        if (index >= kE0 && index < kU0)
        {
            const int f = (index - kE0) % kES;
            if (f == eNote) { out = noteName((int)std::lround(plain)); return true; }
            return false;
        }
        const int u = index - kU0;
        std::lock_guard<std::mutex> l(textM_);
        switch (u)
        {
            case uMLAmt1: case uMEAmt1: if (getBool(up(uAsOpen))) { out = trQsText_; return true; } return false;   // row 4 = TRACK
            case uMLAmt2: case uMEAmt2: if (getBool(up(uAsOpen))) { out = "-"; return true; } return false;   // row 4 knob 4 rests (CENTRE is on the page; user 2026-12-12)
            case uMRate: out = rateText(getInt(up(uMSync)) == 1, plain); return true;
            case uMTime: out = timeText(getInt(up(uMESync)) == 1, plain); return true;
            case uMSP: out = spText(getInt(up(uMShape)), plain); return true;
            case uMSPName: out = mshape::paramSpec(getInt(up(uMShape))).name; return true;
            case uMSus: out = std::to_string((int)std::lround(plain)); return true;
            case uStatus: out = statusText_; return true;
            case uAsTitle: out = titleText_; return true;
            case uAsTarget: out = targetKnobText_; return true;
            case uAsCentre: out = centreText_; return true;
            default: break;
        }
        if (u >= uLCtr0 && u < uLCtr0 + 4) { out = ctrText_[u - uLCtr0]; return true; }   // CENTRE faders: the target's own text
        if (u >= uLSlotT0 && u < uLSlotT0 + 4) { out = lSlotText_[u - uLSlotT0]; return true; }
        if (u >= uESlotT0 && u < uESlotT0 + 4) { out = eSlotText_[u - uESlotT0]; return true; }
        if (u >= uOvText0 && u < uOvText0 + kOvSlots) { out = ovText_[u - uOvText0]; return true; }
        if (u >= uTrRow0 && u < uTrRow0 + kTrRows) { out = trRowText_[u - uTrRow0]; return true; }
        if (u >= uPrRow0 && u < uPrRow0 + kPrRows) { out = prRowText_[u - uPrRow0]; return true; }
        if (u == uTrQS || u == uPrQS) { out = u == uTrQS ? trQsText_ : prQsText_; return true; }
        return false;
    }
    static std::string spText(int shape, float v)
    {
        const mshape::ParamSpec p = mshape::paramSpec(shape);
        if (p.kind == 0) return "-";
        const int n = mshape::paramShown(shape, v);
        if (p.kind == 3) return std::to_string(n);
        return (p.kind == 2 && n > 0 ? "+" : "") + std::to_string(n) + " %";
    }
    static float rateHzOf(float v) { return 0.01f * std::pow(5000.0f, std::max(0.0f, std::min(1.0f, v))); }    // 0.01..50 Hz
    static float timeSecOf(float v) { return 0.01f * std::pow(3000.0f, std::max(0.0f, std::min(1.0f, v))); }   // 0.01..30 s
    static int divOf(float v) { return std::max(0, std::min(mshape::kDivs - 1, (int)std::lround(v * (mshape::kDivs - 1)))); }
    static std::string rateText(bool sync, float v)
    {
        char b[32];
        if (sync) return mshape::divName(divOf(v));
        const float hz = rateHzOf(v);
        std::snprintf(b, sizeof b, hz < 1.0f ? "%.3f Hz" : (hz < 10.0f ? "%.2f Hz" : "%.1f Hz"), hz);
        return b;
    }
    static std::string timeText(bool sync, float v)
    {
        char b[32];
        if (sync) return mshape::divName(divOf(v));
        std::snprintf(b, sizeof b, "%.2f s", timeSecOf(v));
        return b;
    }

    // ===== state ===================================================================================================
    // Extra state (version 1): 32 slots (track, inst, id, centre, name lines), 8 envelopes' points.
    // Version 2 (user 2026-12-12) adds the sessions: count of values per session, the playing session, then for each of
    // the 32 sessions its values and its 8 envelopes' points (the playing session as the parameters are now).
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        std::array<Session, kSessions> ses;
        int cur;
        {
            std::lock_guard<std::mutex> ls(sesM_);
            ses = sessions_;
            cur = cur_;
        }
        ses[(size_t)cur] = capture();
        std::lock_guard<std::mutex> l(slotM_);
        out.push_back(2);
        auto put32 = [&](int32_t v) { for (int b = 0; b < 4; ++b) out.push_back((uint8_t)(v >> (8 * b))); };
        auto putF = [&](float f) { int32_t v; std::memcpy(&v, &f, 4); put32(v); };
        auto putS = [&](const std::string& s) { put32((int32_t)s.size()); out.insert(out.end(), s.begin(), s.end()); };
        for (int j = 0; j < kSlotsAll; ++j)
        {
            const Slot& s = slots_[j];
            put32(s.t.track); put32(s.t.inst); put32(s.t.id); putF(s.centre); putS(s.line1); putS(s.line2);
        }
        for (int i = 0; i < kN; ++i)
        {
            const dme::EnvSet& e = envStore_[i];
            put32(e.n);
            for (int k = 0; k < kPts; ++k) { putF(e.x[k]); putF(e.y[k]); }
        }
        put32((int32_t)sesIdx().size());
        put32(cur);
        for (const Session& x : ses)
        {
            for (size_t k = 0; k < sesIdx().size(); ++k) putF(k < x.v.size() ? x.v[k] : 0.0f);
            for (int i = 0; i < kN; ++i)
            {
                put32(x.env[i].n);
                for (int k = 0; k < kPts; ++k) { putF(x.env[i].x[k]); putF(x.env[i].y[k]); }
            }
        }
    }
    void loadExtraState(const uint8_t* d, size_t n) override
    {
        if (n < 1 || (d[0] != 1 && d[0] != 2)) return;   // unknown version: keep what we have
        size_t p = 1;
        bool ok = true;
        auto get32 = [&]() -> int32_t { if (p + 4 > n) { ok = false; return 0; } int32_t v = 0; for (int b = 0; b < 4; ++b) v |= (int32_t)d[p + b] << (8 * b); p += 4; return v; };
        auto getF = [&]() { int32_t v = get32(); float f; std::memcpy(&f, &v, 4); return std::isfinite(f) ? f : 0.0f; };
        auto getS = [&]() { const int32_t len = get32(); if (len < 0 || p + (size_t)len > n) { ok = false; return std::string(); } std::string s((const char*)d + p, (size_t)len); p += (size_t)len; return s; };
        std::array<Slot, kSlotsAll> sl;
        std::array<dme::EnvSet, kN> es;
        for (int j = 0; j < kSlotsAll && ok; ++j)
        {
            Slot& s = sl[j];
            s.t.track = get32(); s.t.inst = get32(); s.t.id = get32(); s.centre = std::max(0.0f, std::min(1.0f, getF()));
            s.line1 = getS(); s.line2 = getS();
        }
        for (int i = 0; i < kN && ok; ++i)
        {
            dme::EnvSet& e = es[i];
            e.n = std::max(2, std::min(kPts, (int)get32()));
            for (int k = 0; k < kPts; ++k) { e.x[k] = std::max(0.0f, std::min(1.0f, getF())); e.y[k] = std::max(0.0f, std::min(1.0f, getF())); }
            e.x[0] = 0.0f; e.x[e.n - 1] = 1.0f;
            for (int k = 1; k < e.n; ++k) e.x[k] = std::max(e.x[k - 1], e.x[k]);
        }
        if (!ok) return;
        // version 2: the sessions (a version 1 project: session 1 = its settings, 2-32 default; user 2026-12-12)
        std::array<Session, kSessions> ses;
        int cur = 0;
        bool hasSes = false;
        if (d[0] == 2)
        {
            const int nv = get32();
            cur = get32();
            const size_t mine = sesIdx().size();
            for (int q = 0; q < kSessions && ok; ++q)
            {
                Session& x = ses[(size_t)q];
                x = defaultSession();
                for (int k = 0; k < nv && ok; ++k) { const float f = std::max(0.0f, std::min(1.0f, getF())); if ((size_t)k < mine) x.v[(size_t)k] = f; }
                for (int i = 0; i < kN && ok; ++i)
                {
                    Pts& e = x.env[i];
                    e.n = std::max(2, std::min(kPts, (int)get32()));
                    for (int k = 0; k < kPts; ++k) { e.x[k] = std::max(0.0f, std::min(1.0f, getF())); e.y[k] = std::max(0.0f, std::min(1.0f, getF())); }
                    e.x[0] = 0.0f; e.x[e.n - 1] = 1.0f;
                    for (int k = 1; k < e.n; ++k) e.x[k] = std::max(e.x[k - 1], e.x[k]);
                }
            }
            if (!ok) return;
            hasSes = cur >= 0 && cur < kSessions;
        }
        {
            std::lock_guard<std::mutex> l2(sesM_);
            stagedSes_ = ses; stagedCur_ = cur; stagedHasSes_ = hasSes;
        }
        std::lock_guard<std::mutex> l(slotM_);
        stagedSlots_ = sl; stagedEnvs_ = es;
        staged_.store(true, std::memory_order_release);   // the control thread applies it
    }

private:
#include "dm_control.inc"

    seqbus::Client seqBus_;   // seqSwitch (common/seq_bus.h)
    // ---- audio-thread state and the hand-over to the control thread ----
    dme::Bank bank_;
    double sr_ = 44100.0;
    std::atomic<float> out_[2 * kN], lfoLevel_[kN], lfoRaw_[kN], envPh_[kN];
    std::atomic<bool> envRun_[kN];
    std::atomic<uint32_t> padHeld_{0};
    std::atomic<int> padTouched_{0};
    std::atomic<uint64_t> blocks_{0};
    rt::MsgRing learnRing_;
    // envelope points: the control thread writes envStore_ and publishes a copy (3 buffers, as gestureSeq's tables)
    dme::EnvSet envStore_[kN];
    dme::EnvSet envBuf_[3][kN];
    std::atomic<int> envPub_{0};
    mutable std::atomic<int> envUse_{0};
    void publishEnvs()
    {
        const int pub = envPub_.load(), use = envUse_.load();
        int s = 0;
        while (s == pub || s == use) ++s;
        for (int i = 0; i < kN; ++i) envBuf_[s][i] = envStore_[i];
        envPub_.store(s, std::memory_order_release);
    }
    std::atomic<bool> quit_{false};
    std::thread ctl_;
};

MPC_PLUGIN_ENTRY(DriftMod)
