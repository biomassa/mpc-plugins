// scalaCV - an MPC instrument plugin by blackdingus
//
// MIT licence, see LICENSE in the repository root.
//
// What it does
//   A silent instrument that turns the notes on its track (note + pitch bend, as scalaSeq, percSeq and Scala Retuner
//   send them through their MIDI ports) into pitch, gate and velocity voltages on the MPC's 8 CV outputs.
//   Pitch keeps the pitch bend, so Scala tunings reach the jacks exactly (an MPC CV track ignores pitch bend).
//
// Signal flow
//   MIDI in (this track) -> Voices (cv_logic.h, audio thread: held notes, bend per channel)
//     -> atomics -> sender thread (once after each audio block) -> paramBridge set() of "CV Out n" on a CV track's
//     program -> the MPC writes the jacks (once per audio block, measured: 2.9 ms at 128 frames).
//   The audio outputs stay silent.
//
// The CV track: "CV Out 1" .. "CV Out 8" are parameters of a CV track's program (MPC parameter ids 1417-1424,
// value 0..1 = 0..5 V at the jack, measured on an MPC One G2). paramBridge (/data/mpc-addins/paramBridge) sets them.
// CV Track: Auto (the first CV track of the project) or a track number, checked once per second.
//
// Threads
//   process() (audio): MIDI -> Voices, then wakes the sender. Never calls paramBridge.
//   sender (own thread, started in the constructor): paramBridge calls, the track check, and the host notifications
//   (Found / Status readouts, list panel closing).
//   An output sends a value only when it moved 1 mV or more (pitch, velocity) or changed (gate). OFF outputs, and
//   outputs of Voice 2-4 in Mono, send nothing: the jack keeps its last value (seq lanes may drive it).
//
// Parameters (ids are permanent; append new ones at the end)
//   0      Found       readout: the CV track in use (written by the plugin; parameter 0 is nudged by the host)
//   1..8   CV 1..CV 8  OFF, V1 PITCH, V1 GATE, V1 VEL, V2 PITCH ... V4 VEL
//   9      Voices      MONO / CHAN
//   10     Base Note   the note that gives 0 V (MPC names: 36 = C1)
//   11     Bend Range  semitones of a full pitch bend (must equal the sender's range)
//   12     Gate -> Vel OFF (gate 5 V) / LIN / LOG / EXP (gate scaled by velocity)
//   13     CV Track    AUTO, 1..32
//   14     Status      readout: OK / NO PARAMBRIDGE / NO CV TRACK
//   15     List Open   UI only: which list panel is open (0 = none, 1-8 = CV n, 9 = CV Track)

#include "mpc_plugin.h"
#include "cv_logic.h"
#include "cv_wake.h"
#include "../../common/param_bridge_api.h"
#include "../../common/keep_automation.h"   // automation targets (user 2026-12-12)

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef SCALACV_TEST
const PbApi* scvTestBridge();   // tests/test_scalacv.cpp
#endif

namespace {

enum ParamIndex {
    kFound = 0,
    kCv1,
    kVoicesP = kCv1 + scv::kOutputs,
    kBase,
    kBendRange,
    kGateVel,
    kCvTrack,
    kStatus,
    kListOpen,
    kNumParams
};

constexpr int kMaxTrack = 32;
constexpr int kNumLists = scv::kOutputs + 1;   // CV 1-8 SOURCE, CV TRACK
constexpr int kCvOutFirstId = 1417;            // "CV Out 1" .. "CV Out 8"
constexpr auto kTrackCheck = std::chrono::seconds(1);

// Found readout: 0 = blank (not checked yet), 1 = NONE, 2.. = TRACK n-1
// Status readout: 0 = blank, 1 = OK, 2 = NO PARAMBRIDGE, 3 = NO CV TRACK
enum { kStBlank = 0, kStOk, kStNoBridge, kStNoTrack };

#ifdef SCALACV_TEST
inline const PbApi* loadBridge() { return scvTestBridge(); }
#else
inline const PbApi* loadBridge() { return pb_load(); }
#endif

bool isCvTrack(const PbApi* pb, int t)
{
    char type[16] = {}, plug[8] = {};
    return pb->track_info(t, type, sizeof type, plug, sizeof plug) == 0 && !std::strcmp(type, "cv");
}

} // namespace

class ScalaCV : public mpc::Plugin
{
public:
    ScalaCV() : mpc::Plugin(makeInfo())
    {
        addParam(mpc::intParam("found", "Found", 0, kMaxTrack + 1, 0));
        std::vector<std::string> outs;
        for (int c = 0; c < scv::kChoices; ++c) outs.push_back(scv::choiceName(c));
        for (int o = 0; o < scv::kOutputs; ++o) {
            static const char* ids[scv::kOutputs] = {"cv1", "cv2", "cv3", "cv4", "cv5", "cv6", "cv7", "cv8"};
            static const char* names[scv::kOutputs] = {"CV 1", "CV 2", "CV 3", "CV 4", "CV 5", "CV 6", "CV 7", "CV 8"};
            addParam(mpc::choiceParam(ids[o], names[o], outs, o == 0 ? 1 : o == 4 ? 2 : 0));   // CV 1 = V1 PITCH, CV 5 = V1 GATE
        }
        addParam(mpc::choiceParam("voices", "Voices", {"MONO", "CHAN"}, 0));
        addParam(mpc::intParam("base", "Base Note", 0, 127, 36));
        addParam(mpc::intParam("bendrange", "Bend Range", 1, 48, 24));
        addParam(mpc::choiceParam("gatevel", "Gate -> Vel", {"OFF", "LIN", "LOG", "EXP"}, 0));
        std::vector<std::string> tracks = {"AUTO"};
        for (int t = 1; t <= kMaxTrack; ++t) tracks.push_back(std::to_string(t));
        addParam(mpc::choiceParam("cvtrack", "CV Track", tracks, 0));
        addParam(mpc::intParam("status", "Status", 0, 3, 0));
        addParam(mpc::intParam("listopen", "List Open", 0, kNumLists, 0));
        // automation targets (user 2026-12-12): Found, Status and List Open are screen parameters
        keepauto::apply(params_, {"CV #", "Voices", "Base Note", "Bend Range", "Gate -> Vel", "CV Track"});
        sender_ = std::thread([this] { run(); });
    }

    ~ScalaCV() override
    {
        quit_.store(true);
        wake_.post();
        if (sender_.joinable()) sender_.join();
    }

    void reset() override
    {
        voices_.allOff();
        // a restored project may have a list panel open: close it (the sender tells the host)
        if (getInt(kListOpen) != 0) closeList();
    }

    void process(mpc::ProcessContext& ctx) override
    {
        voices_.setMono(getInt(kVoicesP) == 0);
        for (int e = 0; e < ctx.numMidiEvents; ++e) {
            const mpc::MidiEvent& ev = ctx.midi[e];
            if (ev.isNoteOn()) voices_.noteOn(ev.channel(), ev.note(), ev.velocity());
            else if (ev.isNoteOff()) voices_.noteOff(ev.channel(), ev.note());
            else if (ev.isPitchBend()) voices_.pitchBend(ev.channel(), ev.pitchBend());
            else if (ev.isAllNotesOff()) voices_.allOff();
        }
        blocks_.fetch_add(1, std::memory_order_relaxed);
        if (wantBlocks_.load(std::memory_order_relaxed)) wake_.post();
    }

    void parameterChanged(int index, float) override
    {
        if ((index >= kCv1 && index < kCv1 + scv::kOutputs) || index == kCvTrack) {
            if (getInt(kListOpen) != 0) closeList();   // a pick in a list panel closes it
            wake_.post();
        } else if (index == kFound || index == kStatus) {
            recheckReadouts_.store(true);              // the host wrote a readout: write it back
            wake_.post();
        } else if (index != kListOpen) {
            wake_.post();
        }
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        const int v = (int)std::lround(plain);
        switch (index) {
        case kFound: out = v <= 0 ? "" : v == 1 ? "NONE" : "TRACK " + std::to_string(v - 1); return true;
        case kStatus: {
            static const char* s[4] = {"", "OK", "NO PARAMBRIDGE", "NO CV TRACK"};
            out = s[v < 0 ? 0 : v > 3 ? 3 : v];
            return true;
        }
        case kBase: out = scv::noteName(v); return true;
        case kBendRange: out = "\xC2\xB1" + std::to_string(v); return true;   // "±24"
        default: return false;
        }
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "scalaCV";
        info.vendor = "blackdingus";   // must match plugin.json "manufacturer"
        info.uniqueId = MPC_FOURCC('B', 'x', 'C', 'v');   // must match plugin.json "uid"
        info.version = 1000;           // 1.0.0.0
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        info.tailSamples = 1;
        return info;
    }

    void closeList()
    {
        setNormalised(kListOpen, 0.0f);
        notifyList_.store(true);
        wake_.post();
    }

    // sender thread: a readout value (plugin-owned parameter) -> the host
    void publish(int index, int value)
    {
        if (getInt(index) == value) return;
        set(index, (float)value);
        notifyHostParameterChanged(index);
    }

    void run()
    {
        using clock = std::chrono::steady_clock;
        const PbApi* pb = nullptr;
        bool triedLoad = false;
        float last[scv::kOutputs];
        for (float& v : last) v = -1.0f;
        scv::GateSend gates[scv::kVoices];
        float gateVal[scv::kVoices] = {};
        unsigned seenBlocks = blocks_.load();
        int checkedFor = -1, found = 0, status = kStBlank;
        auto nextCheck = clock::now();
        while (!quit_.load()) {
            const int want = getInt(kCvTrack);
            if (clock::now() >= nextCheck || want != checkedFor) {
                // the track list: paramBridge may take up to about 1 s here after a project change
                if (!triedLoad) { pb = loadBridge(); triedLoad = true; }
                int f = 0;
                if (pb) {
                    if (want > 0) { if (isCvTrack(pb, want)) f = want; }
                    else {
                        const int n = pb->track_count();
                        for (int t = 1; t <= n && t <= 128; ++t) if (isCvTrack(pb, t)) { f = t; break; }
                    }
                }
                if (f != found) for (float& v : last) v = -1.0f;   // another track: send every output afresh
                found = f;
                status = !pb ? kStNoBridge : f ? kStOk : kStNoTrack;
                wantBlocks_.store(f > 0);
                checkedFor = want;
                nextCheck = clock::now() + kTrackCheck;
                recheckReadouts_.store(true);
            }
            if (recheckReadouts_.exchange(false)) {
                publish(kFound, pb ? (found ? found + 1 : 1) : 0);
                publish(kStatus, status);
            }
            if (notifyList_.exchange(false)) notifyHostParameterChanged(kListOpen);

            if (found > 0) {
                const bool mono = getInt(kVoicesP) == 0;
                const int base = getInt(kBase), range = getInt(kBendRange), gv = getInt(kGateVel);
                // the gates move on only once per audio block, so a retrigger low lasts one block at the jack
                const unsigned b = blocks_.load(std::memory_order_relaxed);
                if (b != seenBlocks) {
                    seenBlocks = b;
                    for (int v = 0; v < scv::kVoices; ++v) {
                        const float high = gv == scv::kOff ? 1.0f : scv::curve(gv, voices_.out[v].vel.load());
                        gateVal[v] = gates[v].round(voices_.out[v], high);
                    }
                }
                for (int o = 0; o < scv::kOutputs; ++o) {
                    int v, kind;
                    if (!scv::choiceVoice(getInt(kCv1 + o), v, kind)) continue;   // OFF: the jack keeps its value
                    if (mono && v > 0) continue;                                  // Mono: Voice 2-4 send nothing
                    const scv::VoiceOut& vo = voices_.out[v];
                    float val;
                    if (kind == scv::kGate) val = gateVal[v];
                    else {
                        const int note = vo.note.load();
                        if (note < 0) continue;   // never played
                        val = kind == scv::kPitch
                            ? scv::pitchValue(note, voices_.bend[vo.chan.load() & 15].load(), base, range)
                            : scv::curve(gv == scv::kOff ? scv::kLin : gv, vo.vel.load());
                    }
                    if (last[o] >= 0.0f && (kind == scv::kGate ? val == last[o] : std::fabs(val - last[o]) < scv::kMinStep))
                        continue;
                    if (pb->set(found, PB_INST_PROG, kCvOutFirstId + o, val)) last[o] = val;   // queue full: next round
                }
            }
            // the next audio block (only while a CV track is found), a setting change or the next track check
            wake_.wait_until(nextCheck);
        }
    }

    scv::Voices voices_;
    scv::Wake wake_;
    std::thread sender_;
    std::atomic<bool> quit_{false}, wantBlocks_{false}, recheckReadouts_{true}, notifyList_{false};
    std::atomic<unsigned> blocks_{0};

#ifdef SCALACV_TEST
public:
    scv::Voices& voicesForTest() { return voices_; }
#endif
};

MPC_PLUGIN_ENTRY(ScalaCV)
