// driftMod - a bank of 4 LFOs, 4 drawn envelopes and 8 MSEGs that move MPC parameters through paramBridge.
// blackdingus, MIT licence.
//
// Signal flow (no audio: the two outputs stay silent):
//   MIDI notes (pads 1-8 = MSEGs, 9-12 = envelopes, 13-16 = LFOs, bank A) -> dm_engine.h Bank, once per audio block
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
#include "../../common/search_kbd.h"     // the ASSIGN panel search (user 2026-12-16)
#include "../../common/param_bridge_api.h"
#include "../../common/rt_util.h"
#include "../../common/keep_automation.h"   // automation targets (user 2026-12-12)
#include "../../common/seq_bus.h"           // seqSwitch: the sessions follow its commands (user 2026-12-12)
#include "dm_engine.h"
#include "dm_params.h"
#include "dm_matrix.h"   // the MATRIX rows (user 2026-12-16/17)

using namespace dmp;

static const char kUid[] = "BxMb";

class DriftMod : public mpc::Plugin
{
public:
    static constexpr int kTickMs = 10, kMaxNotify = 6;   // control tick; screen reports per tick (gestureSeq)
    static constexpr int kAllLayers = 0x4000;             // a keygroup target that writes all 8 layers (as percSeq)
    static constexpr int kSlotsAll = dme::kAllSlots;      // 32: modulator m (MSEG 0-7, ENV 8-11, LFO 12-15) x 2 slots

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "driftMod";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);   // must match plugin.json "uid"
        info.version = 200;   // 0.2.0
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
        for (int i = 0; i < kEnv; ++i) { envStore_[i] = dme::EnvSet(); }
        for (int m = 0; m < kM; ++m) msStore_[m] = mseg::flat(false);   // MSEGs start UNIPOLAR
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
        for (int i = 0; i < kL; ++i)   // LFO 1-4: pads 13-16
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
            addParam(mpc::intParam(id("l", i, "note").c_str(), (n + "Note").c_str(), 0, 127, defNote[kEnv + i]));
        }
        for (int i = 0; i < kEnv; ++i)   // MSEG 1-8 (pads 1-8), ENV 1-4 (pads 9-12)
        {
            const char* k = i < kM ? "m" : "e";
            const int no = i < kM ? i : i - kM;
            const std::string n = std::string(i < kM ? "M" : "E") + std::to_string(no + 1) + " ";
            addParam(mpc::logParam(id(k, no, "time").c_str(), (n + "Time").c_str(), 0.01f, 30.0f, 2.0f, "s", 2));
            addParam(mpc::choiceParam(id(k, no, "div").c_str(), (n + "Div").c_str(), divs, mshape::kDivDefault));
            addParam(mpc::boolParam(id(k, no, "sync").c_str(), (n + "Sync").c_str(), false));
            addParam(mpc::choiceParam(id(k, no, "mode").c_str(), (n + "Mode").c_str(), {"ONE", "SUS", "LOOP"}, 0));
            addParam(mpc::intParam(id(k, no, "sus").c_str(), (n + "Sus Pt").c_str(), 2, kPts - 1, 2));
            addParam(mpc::boolParam(id(k, no, "bip").c_str(), (n + "Bipolar").c_str(), false));
            addParam(mpc::boolParam(id(k, no, "vel").c_str(), (n + "Vel").c_str(), false));
            addParam(mpc::floatParam(id(k, no, "amt1").c_str(), (n + "Amt 1").c_str(), -100, 100, 0, "%", 0));
            addParam(mpc::floatParam(id(k, no, "amt2").c_str(), (n + "Amt 2").c_str(), -100, 100, 0, "%", 0));
            addParam(mpc::intParam(id(k, no, "note").c_str(), (n + "Note").c_str(), 0, 127, defNote[i]));
        }
        // ---- UI (not automatable); the order follows dm_params.h UiField ----
        std::vector<std::string> sel4, sel8;
        for (int i = 1; i <= kM; ++i) { sel8.push_back(std::to_string(i)); if (i <= kL) sel4.push_back(std::to_string(i)); }
        addDisp(mpc::choiceParam("lsel", "LFO Sel", sel4, 0));
        addDisp(mpc::choiceParam("esel", "ENV Sel", sel4, 0));
        addDisp(mpc::choiceParam("msel", "MSEG Sel", sel8, 0));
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
        addDisp(mpc::boolParam("ladd", "L Add", false));
        for (int c = 0; c < kLCols; ++c) addDisp(mpc::intParam(("lcol" + std::to_string(c)).c_str(), ("LP " + std::to_string(c)).c_str(), 0, 2 * kLLevels - 1, 0));
        addDisp(mpc::floatParam("mtime", "Time", 0, 1, 0.5f, "", 3));
        addDisp(mpc::boolParam("mesync", "E Sync", false));
        addDisp(mpc::choiceParam("mmode", "Mode", {"ONE", "SUS", "LOOP"}, 0));
        addDisp(mpc::intParam("msus", "Sus Point", 2, kPts - 1, 2));
        addDisp(mpc::boolParam("mebip", "E Bipolar", false));
        addDisp(mpc::boolParam("mevel", "E Vel", false));
        addDisp(mpc::boolParam("mclear", "Clear", false));
        addDisp(mpc::floatParam("meamt1", "E Amount 1", -100, 100, 0, "%", 0));
        addDisp(mpc::floatParam("meamt2", "E Amount 2", -100, 100, 0, "%", 0));
        for (int k = 0; k < 4; ++k) addDisp(mpc::floatParam(("eslot" + std::to_string(k)).c_str(), ("E Slot Text " + std::to_string(k + 1)).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("eadd", "E Add", false));
        addDisp(mpc::intParam("mcount", "Points", 2, kPts, 3));
        for (int k = 0; k < kPts; ++k) addDisp(mpc::floatParam(("mx" + std::to_string(k)).c_str(), ("X" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        for (int k = 0; k < kPts; ++k) addDisp(mpc::floatParam(("my" + std::to_string(k)).c_str(), ("Y" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("etx", "Touch X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("ety", "Touch Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("ehead", "Head", 0, 1, 0, "", 4));
        for (int c = 0; c < kECols; ++c) addDisp(mpc::intParam(("ecol" + std::to_string(c)).c_str(), ("EC " + std::to_string(c)).c_str(), 0, 2 * kELevels - 1, 0));
        for (int m = 0; m < kMods; ++m)   // M1-M8, E1-E4, L1-L4
            addDisp(mpc::boolParam(("ovlit" + std::to_string(m)).c_str(), ("Ov " + modName(m)).c_str(), false));
        for (int j = 0; j < kOvSlots; ++j) addDisp(mpc::floatParam(("ovtext" + std::to_string(j)).c_str(), ("Ov Text " + std::to_string(j + 1)).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::intParam("ovpick", "Ov Pick", 0, kMods, 0));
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
        // the MSEG page's mirrors (the shown MSEG; user 2026-12-13), in the order of dm_params.h uSTime ... uSGate
        addDisp(mpc::floatParam("stime", "M Time", 0, 1, 0.5f, "", 3));
        addDisp(mpc::boolParam("ssync", "M Sync", false));
        addDisp(mpc::choiceParam("smode", "M Mode", {"ONE", "SUS", "LOOP"}, 0));
        addDisp(mpc::intParam("ssus", "M Sus", 2, kPts - 1, 2));
        addDisp(mpc::boolParam("sbip", "M Bipolar", false));
        addDisp(mpc::boolParam("svel", "M Vel", false));
        addDisp(mpc::floatParam("samt1", "M Amount 1", -100, 100, 0, "%", 0));
        addDisp(mpc::floatParam("samt2", "M Amount 2", -100, 100, 0, "%", 0));
        for (int k = 0; k < 4; ++k) addDisp(mpc::floatParam(("sslot" + std::to_string(k)).c_str(), ("M Slot Text " + std::to_string(k + 1)).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("sadd", "M Add", false));
        for (int k = 1; k <= 2; ++k) addDisp(mpc::floatParam(("sctr" + std::to_string(k)).c_str(), ("M Centre " + std::to_string(k)).c_str(), 0, 1, 0.5f, "", 3));
        for (int k = 1; k <= 2; ++k)
            for (const char* end : {"lo", "hi"})
                addDisp(mpc::intParam(("sband" + std::to_string(k) + end).c_str(), ("M Band " + std::to_string(k) + (end[0] == 'l' ? " Lo" : " Hi")).c_str(), 0, kBandW, 0));
        for (int k = 1; k <= 2; ++k) addDisp(mpc::boolParam(("sctron" + std::to_string(k)).c_str(), ("M Ctr On " + std::to_string(k)).c_str(), false));
        addDisp(mpc::choiceParam("srun", "M Run", {"FREE", "PLAY"}, 0));
        addDisp(mpc::choiceParam("sgate", "M Gate", {"PAD", "LATCH", "ALWAYS"}, 0));
        // RUN / GATE settings (automatable): L1-L4 RUN, then RUN and GATE of M1-M8, E1-E4
        for (int i = 0; i < kL; ++i) addParam(mpc::choiceParam(id("l", i, "run").c_str(), ("L" + std::to_string(i + 1) + " Run").c_str(), {"FREE", "PLAY"}, 0));
        for (int i = 0; i < kEnv; ++i) addParam(mpc::choiceParam(id(i < kM ? "m" : "e", i < kM ? i : i - kM, "run").c_str(), (modName(i) + " Run").c_str(), {"FREE", "PLAY"}, 0));
        for (int i = 0; i < kEnv; ++i) addParam(mpc::choiceParam(id(i < kM ? "m" : "e", i < kM ? i : i - kM, "gate").c_str(), (modName(i) + " Gate").c_str(), {"PAD", "LATCH", "ALWAYS"}, 0));
        // SESSIONS (user 2026-12-12): the session (automatable), then the SESSION page's display parameters
        addParam(mpc::intParam("session", "Bit", 1, kSessions, 1));
        addDisp(mpc::intParam("sescur", "Ses Cur", 0, kSessions - 1, 0));
        addDisp(mpc::intParam("seswait", "Ses Wait", 0, kSessions, 0));
        addDisp(mpc::intParam("sespick", "Ses Pick", 0, kSessions, 0));
        addDisp(mpc::boolParam("sescopy", "Ses Copy", false));
        addDisp(mpc::boolParam("sespaste", "Ses Paste", false));
        addDisp(mpc::boolParam("sesclear", "Ses Clear", false));
        // MSEG (user 2026-12-13): the MSEG page's editor
        for (int c = 0; c < kMsCols; ++c) addDisp(mpc::intParam(("mshi" + std::to_string(c)).c_str(), ("MH " + std::to_string(c)).c_str(), 0, 2 * (kMsLevels + 1) - 1, kMsLevels));
        for (int c = 0; c < kMsCols; ++c) addDisp(mpc::intParam(("mslo" + std::to_string(c)).c_str(), ("MLo " + std::to_string(c)).c_str(), 0, kMsLevels, kMsLevels));
        for (int k = 0; k < kMsMax; ++k) addDisp(mpc::floatParam(("msx" + std::to_string(k)).c_str(), ("MsX " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        for (int k = 0; k < kMsMax; ++k) addDisp(mpc::floatParam(("msy" + std::to_string(k)).c_str(), ("MsY " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        for (int k = 0; k < kMsMax; ++k) addDisp(mpc::intParam(("mss" + std::to_string(k)).c_str(), ("MsS " + std::to_string(k)).c_str(), 0, mseg::kShapes - 1, 1));
        addDisp(mpc::intParam("mscount", "Ms Count", 0, kMsMax, 1));
        addDisp(mpc::intParam("mssel", "Ms Sel", 0, kMsMax, 0));
        addDisp(mpc::floatParam("msselx", "Ms Sel X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mssely", "Ms Sel Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mstx", "Ms Touch X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("msty", "Ms Touch Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mshead", "Ms Head", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("msvalue", "Value", -100, 100, 0, "%", 1));
        addDisp(mpc::choiceParam("msshape", "Ms Shape", {"JUMP", "LIN", "EXP", "LOG"}, 1));
        addDisp(mpc::floatParam("mspos", "Position", 0, 1, 0, "", 4));
        addDisp(mpc::intParam("msmark", "Mark", 1, kMsMax, 1));
        addDisp(mpc::boolParam("msdel", "Ms Delete", false));
        addDisp(mpc::boolParam("msclr", "Ms Clear", false));
        addDisp(mpc::floatParam("mscounttext", "Ms Count Text", 0, 1, 0, "", 0));
        addDisp(mpc::choiceParam("mssnap", "Snap", {"OFF", "1/4", "1/8", "1/16", "1/32"}, mseg::kSnapDefault));
        addDisp(mpc::boolParam("msedit", "Ms Edit", false));
        static const char* const qn[4] = {"Time / Value", "Mode / Shape", "Sync / Position", "Sus / Mark"};   // bank-1 Q-Link helpers (msQPass)
        for (int q = 0; q < 4; ++q) addDisp(mpc::floatParam(("msq" + std::to_string(q + 1)).c_str(), qn[q], 0, 1, 0.5f, "", 3));   // centred (user 2026-12-18)
        addDisp(mpc::intParam("bitflash", "Bit Flash", 0, 2 * kSessions, 0));   // paste / clear feedback (user 2026-12-16)
        // the PARAM list search (user 2026-12-16)
        addDisp(mpc::boolParam("sropen", "Search Open", false));
        addDisp(mpc::floatParam("kbdx", "Kbd X", 0, 1, 0));
        addDisp(mpc::floatParam("kbdy", "Kbd Y", 0, 1, 0));
        addDisp(mpc::intParam("kbdlit", "Kbd Lit", 0, skbd::keyCount(), 0));
        addDisp(mpc::boolParam("kbddig", "Kbd Digits", false));
        addDisp(mpc::floatParam("srtext", "Search Text", 0, 1, 0));
        addDisp(mpc::boolParam("srempty", "Search Empty", true));
        addDisp(mpc::boolParam("srnone", "Search No Match", false));
        addDisp(mpc::intParam("aslayer", "Layer", 0, 9, 0));          // LAYER (user 2026-12-16)
        addDisp(mpc::boolParam("layeron", "Layer On", false));
        // MATRIX (user 2026-12-16/17; dm_params.h MxField): the shown page, its 4 rows (mirrors), the picker, the lines
        addDisp(mpc::intParam("mxpage", "Mx Page", 0, dmx::kPages - 1, 0));
        for (int r = 0; r < dmx::kRowsShown; ++r)
        {
            const std::string k = "mx" + std::to_string(r + 1), n = "Mx" + std::to_string(r + 1) + " ";
            // the names are the column headers (the knob overlay and the Q-Link display show them; the four shown rows
            // share them, the Q frame and the focus show the row; skin/make_skin.py finds these by position)
            addDisp(mpc::intParam((k + "src").c_str(), "SOURCE", 0, dmx::kSources - 1, 0));
            addDisp(mpc::intParam((k + "amt").c_str(), "AMT", -100, 100, 100));
            addDisp(mpc::boolParam((k + "dir").c_str(), "DIR", false));
            addDisp(mpc::intParam((k + "min").c_str(), "MIN", 0, 100, 0));
            addDisp(mpc::intParam((k + "max").c_str(), "MAX", 0, 100, 100));
            addDisp(mpc::intParam((k + "via").c_str(), "VIA SOURCE", 0, dmx::kSources - 1, 0));
            addDisp(mpc::intParam((k + "vamt").c_str(), "VIA AMT", 0, 100, 100));
            addDisp(mpc::intParam((k + "shp").c_str(), "SHAPER", 0, dmx::kShapers - 1, 0));
            addDisp(mpc::intParam((k + "samt").c_str(), "SHAPER AMT", 0, 100, 100));
            addDisp(mpc::floatParam((k + "tstep").c_str(), "TARGET", 0, 1, 0.5f, "", 2));
            for (const char* o : {"osrc", "otgt", "ovia", "oshp"}) addDisp(mpc::boolParam((k + o).c_str(), (n + o).c_str(), false));
            addDisp(mpc::floatParam((k + "line1").c_str(), (n + "Line 1").c_str(), 0, 1, 0, "", 0));
            addDisp(mpc::floatParam((k + "line2").c_str(), (n + "Line 2").c_str(), 0, 1, 0, "", 0));
            addDisp(mpc::boolParam((k + "tgton").c_str(), (n + "Tgt On").c_str(), false));
        }
        addDisp(mpc::intParam("mxpkopen", "Pk Open", 0, 3, 0));
        addDisp(mpc::floatParam("mxpktitle", "Pk Title", 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("mxpkbackon", "Pk Back On", false));
        addDisp(mpc::boolParam("mxpkback", "Pk Back", false));
        for (int r = 0; r < kMxPkRows; ++r) addDisp(mpc::floatParam(("mxpkrow" + std::to_string(r)).c_str(), ("Pk Row " + std::to_string(r + 1)).c_str(), 0, 1, 0, "", 0));
        for (int r = 0; r < kMxPkRows; ++r) addDisp(mpc::boolParam(("mxpksel" + std::to_string(r)).c_str(), ("Pk Sel " + std::to_string(r + 1)).c_str(), false));
        for (int r = 0; r < kMxPkRows; ++r) addDisp(mpc::boolParam(("mxpkarrow" + std::to_string(r)).c_str(), ("Pk Arrow " + std::to_string(r + 1)).c_str(), false));
        for (int r = 0; r < kMxPkRows; ++r) addDisp(mpc::boolParam(("mxpktick" + std::to_string(r)).c_str(), ("Pk Tick " + std::to_string(r + 1)).c_str(), false));
        addDisp(mpc::floatParam("mxpktx", "Pk X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mxpkty", "Pk Y", 0, 1, 0, "", 4));
        for (int p = 0; p < kBar; ++p)
        {
            addDisp(mpc::floatParam(("mxpkbx" + std::to_string(p)).c_str(), ("PkBar X" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam(("mxpkby" + std::to_string(p)).c_str(), ("PkBar Y" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
        }
        for (int k = 0; k < 8; ++k) addDisp(mpc::boolParam(("mxpgu" + std::to_string(k + 1)).c_str(), ("Pg Used " + std::to_string(k + 1)).c_str(), false));   // user 2026-12-18
        for (int k = 0; k < 4; ++k) addDisp(mpc::boolParam(("mxrwu" + std::to_string(k + 1)).c_str(), ("Row Used " + std::to_string(k + 1)).c_str(), false));
        for (const char* n : {"mxlinel", "mxlinee", "mxlinem"}) addDisp(mpc::floatParam(n, n, 0, 1, 0, "", 0));
        for (const char* pg : {"L", "E", "M"})   // the MATRIX row lists (user 2026-12-18): touch pad, position bar
        {
            const std::string b = std::string(pg) + " Rows ";
            addDisp(mpc::floatParam((b + "X").c_str(), (b + "X").c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam((b + "Y").c_str(), (b + "Y").c_str(), 0, 1, 0, "", 4));
            for (int k = 0; k < kBar; ++k)
            {
                addDisp(mpc::floatParam((b + "Bar X" + std::to_string(k)).c_str(), (b + "Bar X" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
                addDisp(mpc::floatParam((b + "Bar Y" + std::to_string(k)).c_str(), (b + "Bar Y" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
            }
        }
        // centred Q-Link helpers (user 2026-12-18): the names of the controls they turn (the MPC shows them)
        {
            static const char* const en[4] = {"Mode", "Time", "E Sync", "Sus Point"};
            for (int k = 0; k < 4; ++k) addDisp(mpc::floatParam(("qhe" + std::to_string(k + 1)).c_str(), en[k], 0, 1, 0.5f, "", 3));
            static const char* const ln[9] = {"Rate", "Shape", "Shape Param", "Phase", "Sync", "Gate", "Restart", "Vel", "Release"};
            for (int k = 0; k < 9; ++k) addDisp(mpc::floatParam(("qhl" + std::to_string(k + 1)).c_str(), ln[k], 0, 1, 0.5f, "", 3));
            static const char* const sn[2] = {"M Vel", "M Run"};
            for (int k = 0; k < 2; ++k) addDisp(mpc::floatParam(("qhs" + std::to_string(k + 1)).c_str(), sn[k], 0, 1, 0.5f, "", 3));
            static const char* const xn[3] = {"SOURCE", "AMT", "VIA AMT"};
            for (int k = 0; k < 12; ++k) addDisp(mpc::floatParam(("qhx" + std::to_string(k + 1)).c_str(), xn[k % 3], 0, 1, 0.5f, "", 3));
        }
        // the pad-note settings of the LFOs and envelopes are setup, not automation targets (user 2026-12-12)
        for (mpc::Param& p : params_)
        {
            const std::string k = keepauto::pattern(p.name);
            if (k == "L# Note" || k == "E# Note" || k == "M# Note") p.automatable = false;
            // AMOUNT 1 / 2 are replaced by the MATRIX rows' AMT (user 2026-12-17): kept in place, inert
            if (k == "L# Amt #" || k == "E# Amt #" || k == "M# Amt #") p.automatable = false;
        }
        if (numParams() != kNumParams) mpc::log("driftMod: parameter count %d != %d", numParams(), kNumParams);
    }

    // ===== audio thread ============================================================================================
    void prepare(double sr, int) override { sr_ = sr; }
    void reset() override
    {
        for (int i = 0; i < kL; ++i) bank_.lfo[i].open = false;
        for (int i = 0; i < kEnv; ++i) bank_.env[i].held = false;
        bank_.reseed();   // new random seeds at every load (user 2026-12-10)
    }
    void readSets(dme::LfoSet* ls, dme::EnvSet* es, int* notes) const
    {
        for (int i = 0; i < kL; ++i)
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
            notes[kEnv + i] = getInt(lp(i, lNote));
        }
        const int pub = envPub_.load(std::memory_order_acquire);
        envUse_.store(pub, std::memory_order_release);
        for (int i = 0; i < kEnv; ++i)   // MSEG 1-8 (the marks), ENV 1-4 (the drawn points); published by the control thread
        {
            dme::EnvSet& s = es[i];
            s = envBuf_[pub][i];
            s.timeSec = get(ep(i, eTime));
            s.div = getInt(ep(i, eDiv));
            s.sync = getBool(ep(i, eSync));
            s.mode = getInt(ep(i, eMode));
            s.sus = getInt(ep(i, eSus)) - 1;
            s.bipolar = getBool(ep(i, eBipolar));
            s.vel = getBool(ep(i, eVel));
            s.gate = getInt(eGateP(i));
            s.runPlay = getInt(eRunP(i)) == 1;
            s.mseg = i < kM;
            if (s.mseg) s.mk = msBuf_[pub][i];
            notes[i] = getInt(ep(i, eNote));
        }
    }
    void process(mpc::ProcessContext& ctx) override
    {
        dme::LfoSet ls[kL];
        dme::EnvSet es[kEnv];
        int notes[kMods];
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
            for (int m = 0; m < kMods; ++m)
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
        for (int i = 0; i < kEnv; ++i)
        {
            out_[i].store(bank_.env[i].out, std::memory_order_relaxed);
            envRun_[i].store(bank_.env[i].running(), std::memory_order_relaxed);
            envPh_[i].store((float)bank_.env[i].ph, std::memory_order_relaxed);
        }
        for (int i = 0; i < kL; ++i)
        {
            out_[kEnv + i].store(bank_.lfo[i].out, std::memory_order_relaxed);
            lfoPh_[i].store((float)dme::Lfo::frac(bank_.lfo[i].core.ph + ls[i].phase), std::memory_order_relaxed);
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
        if (index == kSrText) { std::lock_guard<std::mutex> l(textM_); out = srText_; return true; }
        if (index == kAsLayer) { std::lock_guard<std::mutex> l(textM_); out = layerText_; return true; }
        if (index >= kQh0)   // a centred Q-Link helper: the text of the control it turns
        {
            const int t = qhControl(index);
            const float pl = param(t).toPlain(getNormalised(t));
            if (!formatValue(t, pl, out)) out = param(t).display(pl);
            return true;
        }
        if (index >= kMx0) return mxText(index - kMx0, (int)std::lround(plain), out) || mxTextExtra(index - kMx0, out);   // MATRIX (user 2026-12-16/17)
        if (index >= kMs0 && editor_.text(index, out)) return true;   // the MSEG editor's texts (user 2026-12-13)
        if (index >= ms(msQ0) && index < ms(msQ0) + 4)   // a bank-1 helper: the text of the control it turns now
        {
            const int t = msQTarget(index - ms(msQ0));
            const float pl = param(t).toPlain(getNormalised(t));
            if (!formatValue(t, pl, out)) out = param(t).display(pl);
            return true;
        }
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
            if ((u == uMLAmt1 || u == uMLAmt2 || u == uMEAmt1 || u == uMEAmt2 || u == uSAmt1 || u == uSAmt2) && !getBool(up(uAsOpen))) { out = pct(plain); return true; }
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
            case uMLAmt1: case uMEAmt1: case uSAmt1: if (getBool(up(uAsOpen))) { out = trQsText_; return true; } return false;   // row 4 = TRACK
            case uMLAmt2: case uMEAmt2: case uSAmt2: if (getBool(up(uAsOpen))) { out = "-"; return true; } return false;   // row 4 knob 4 rests (CENTRE is on the page; user 2026-12-12)
            case uMRate: out = rateText(getInt(up(uMSync)) == 1, plain); return true;
            case uMTime: out = timeText(getInt(up(uMESync)) == 1, plain); return true;
            case uSTime: out = timeText(getInt(up(uSSync)) == 1, plain); return true;
            case uMSP: out = spText(getInt(up(uMShape)), plain); return true;
            case uMSPName: out = mshape::paramSpec(getInt(up(uMShape))).name; return true;
            case uMSus: case uSSus: out = std::to_string((int)std::lround(plain)); return true;
            case uStatus: out = statusText_; return true;
            case uAsTitle: out = titleText_; return true;
            case uAsTarget: out = targetKnobText_; return true;
            case uAsCentre: out = centreText_; return true;
            default: break;
        }
        if (u >= uLCtr0 && u < uLCtr0 + 4) { out = ctrText_[u - uLCtr0]; return true; }   // CENTRE faders: the target's own text
        if (u >= uSCtr0 && u < uSCtr0 + 2) { out = ctrText_[4 + u - uSCtr0]; return true; }
        if (u >= uLSlotT0 && u < uLSlotT0 + 4) { out = lSlotText_[u - uLSlotT0]; return true; }
        if (u >= uESlotT0 && u < uESlotT0 + 4) { out = eSlotText_[u - uESlotT0]; return true; }
        if (u >= uSSlotT0 && u < uSSlotT0 + 4) { out = sSlotText_[u - uSSlotT0]; return true; }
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
    // Extra state, version 4 (the split, user 2026-12-13; older versions are not read: no projects to keep yet):
    // 32 slots (track, inst, id, centre, name lines); the 4 drawn envelopes' points; the bits: count of values per bit,
    // the playing bit, then for each of the 32 bits its values, its 4 envelopes' points and its 8 MSEGs' marks; then the
    // 8 MSEGs' marks now.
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
        out.push_back(5);   // 5: the MATRIX row settings (user 2026-12-17)
        auto put32 = [&](int32_t v) { for (int b = 0; b < 4; ++b) out.push_back((uint8_t)(v >> (8 * b))); };
        auto putF = [&](float f) { int32_t v; std::memcpy(&v, &f, 4); put32(v); };
        auto putS = [&](const std::string& s) { put32((int32_t)s.size()); out.insert(out.end(), s.begin(), s.end()); };
        auto putMs = [&](const mseg::Marks& m) { put32(m.n); for (int k = 0; k < mseg::kMax; ++k) { putF(m.m[k].x); putF(m.m[k].y); put32(m.m[k].shape); } };
        for (int j = 0; j < kSlotsAll; ++j)
        {
            const Slot& s = slots_[j];
            put32(s.t.track); put32(s.t.inst); put32(s.t.id); putF(s.centre); putS(s.line1); putS(s.line2);
            const dmx::RowCfg& c = s.c;
            put32(c.src); put32(c.via); put32(c.shp); put32(c.bip ? 1 : 0); putF(c.amt); putF(c.mn); putF(c.mx); putF(c.vamt); putF(c.samt);
        }
        for (int e = 0; e < kE; ++e)
        {
            const dme::EnvSet& x = envStore_[envOfE(e)];
            put32(x.n);
            for (int k = 0; k < kPts; ++k) { putF(x.x[k]); putF(x.y[k]); }
        }
        put32((int32_t)sesIdx().size());
        put32(cur);
        for (const Session& x : ses)
        {
            for (size_t k = 0; k < sesIdx().size(); ++k) putF(k < x.v.size() ? x.v[k] : 0.0f);
            for (int e = 0; e < kE; ++e)
            {
                put32(x.env[e].n);
                for (int k = 0; k < kPts; ++k) { putF(x.env[e].x[k]); putF(x.env[e].y[k]); }
            }
            for (int m = 0; m < kM; ++m) putMs(x.ms[m]);
        }
        for (int m = 0; m < kM; ++m) putMs(msStore_[m]);
    }
    void loadExtraState(const uint8_t* d, size_t n) override
    {
        if (n < 1 || (d[0] != 4 && d[0] != 5)) return;   // another version: keep what we have (4: before the MATRIX)
        const bool rowsIn = d[0] >= 5;
        size_t p = 1;
        bool ok = true;
        auto get32 = [&]() -> int32_t { if (p + 4 > n) { ok = false; return 0; } int32_t v = 0; for (int b = 0; b < 4; ++b) v |= (int32_t)d[p + b] << (8 * b); p += 4; return v; };
        auto getF = [&]() { int32_t v = get32(); float f; std::memcpy(&f, &v, 4); return std::isfinite(f) ? f : 0.0f; };
        auto getS = [&]() { const int32_t len = get32(); if (len < 0 || p + (size_t)len > n) { ok = false; return std::string(); } std::string s((const char*)d + p, (size_t)len); p += (size_t)len; return s; };
        auto getPts = [&](int& cnt, float* x, float* y) {
            cnt = std::max(2, std::min(kPts, (int)get32()));
            for (int k = 0; k < kPts; ++k) { x[k] = std::max(0.0f, std::min(1.0f, getF())); y[k] = std::max(0.0f, std::min(1.0f, getF())); }
            x[0] = 0.0f; x[cnt - 1] = 1.0f;
            for (int k = 1; k < cnt; ++k) x[k] = std::max(x[k - 1], x[k]);
        };
        auto getMs = [&](mseg::Marks& m) {
            m.n = get32();
            for (int k = 0; k < mseg::kMax; ++k) { m.m[k].x = getF(); m.m[k].y = getF(); m.m[k].shape = get32(); }
            mseg::tidy(m);
        };
        std::array<Slot, kSlotsAll> sl;
        std::array<dme::EnvSet, kEnv> es;
        for (int j = 0; j < kSlotsAll && ok; ++j)
        {
            Slot& s = sl[j];
            s.t.track = get32(); s.t.inst = get32(); s.t.id = get32(); s.centre = std::max(0.0f, std::min(1.0f, getF()));
            s.line1 = getS(); s.line2 = getS();
            if (rowsIn)
            {
                auto u8 = [&](int v, int hi) { return (uint8_t)std::max(0, std::min(hi, v)); };
                auto c01 = [&](float v) { return std::max(0.0f, std::min(1.0f, v)); };
                dmx::RowCfg& c = s.c;
                c.src = u8(get32(), dmx::kSources - 1); c.via = u8(get32(), dmx::kSources - 1); c.shp = u8(get32(), dmx::kShapers - 1);
                c.bip = get32() != 0; c.amt = std::max(-1.0f, std::min(1.0f, getF())); c.mn = c01(getF()); c.mx = c01(getF());
                c.vamt = c01(getF()); c.samt = c01(getF());
            }
        }
        for (int e = 0; e < kE && ok; ++e) { dme::EnvSet& x = es[(size_t)envOfE(e)]; getPts(x.n, x.x, x.y); }
        if (!ok) return;
        std::array<Session, kSessions> ses;
        const int nv = get32();
        const int cur = get32();
        const size_t mine = sesIdx().size();
        for (int q = 0; q < kSessions && ok; ++q)
        {
            Session& x = ses[(size_t)q];
            x = defaultSession();
            for (int k = 0; k < nv && ok; ++k) { const float f = std::max(0.0f, std::min(1.0f, getF())); if ((size_t)k < mine) x.v[(size_t)k] = f; }
            for (int e = 0; e < kE && ok; ++e) getPts(x.env[e].n, x.env[e].x, x.env[e].y);
            for (int m = 0; m < kM && ok; ++m) getMs(x.ms[m]);
        }
        std::array<mseg::Marks, kM> msNow;
        for (int m = 0; m < kM && ok; ++m) getMs(msNow[(size_t)m]);
        if (!ok) return;
        {
            std::lock_guard<std::mutex> l2(sesM_);
            stagedSes_ = ses; stagedCur_ = cur; stagedHasSes_ = cur >= 0 && cur < kSessions;
        }
        std::lock_guard<std::mutex> l(slotM_);
        stagedSlots_ = sl; stagedEnvs_ = es; stagedMs_ = msNow;
        staged_.store(true, std::memory_order_release);   // the control thread applies it
    }

private:
#include "dm_control.inc"
#include "dm_matrix_ui.inc"   // the MATRIX page (user 2026-12-16/17)

    seqbus::Client seqBus_;   // seqSwitch (common/seq_bus.h)
    // ---- audio-thread state and the hand-over to the control thread ----
    dme::Bank bank_;
    double sr_ = 44100.0;
    std::atomic<float> out_[kMods], lfoLevel_[kL], lfoRaw_[kL], envPh_[kEnv], lfoPh_[kL];
    std::atomic<bool> envRun_[kEnv];
    std::atomic<uint32_t> padHeld_{0};
    std::atomic<int> padTouched_{0};
    std::atomic<uint64_t> blocks_{0};
    rt::MsgRing learnRing_;
    // envelope points: the control thread writes envStore_ and publishes a copy (3 buffers, as gestureSeq's tables)
    dme::EnvSet envStore_[kEnv];   // the drawn points of ENV 1-4 (items 8-11); items 0-7 (MSEGs) use msStore_
    dme::EnvSet envBuf_[3][kEnv];
    // MSEG marks (user 2026-12-13): MSEG 1-8; published with the envelope points
    mseg::Marks msStore_[kM];
    mseg::Marks msBuf_[3][kM];
    std::atomic<int> envPub_{0};
    mutable std::atomic<int> envUse_{0};
    void publishEnvs()
    {
        const int pub = envPub_.load(), use = envUse_.load();
        int s = 0;
        while (s == pub || s == use) ++s;
        for (int i = 0; i < kEnv; ++i) envBuf_[s][i] = envStore_[i];
        for (int m = 0; m < kM; ++m) msBuf_[s][m] = msStore_[m];
        envPub_.store(s, std::memory_order_release);
    }
    std::atomic<bool> quit_{false};
    std::thread ctl_;
};

MPC_PLUGIN_ENTRY(DriftMod)
