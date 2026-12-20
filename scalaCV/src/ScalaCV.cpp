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
//   process() (audio): MIDI -> Voices, then wakes the sender when a note moved or a gate step waits. Never calls
//   paramBridge.
//   sender (own thread): the CV values (paramBridge set()), pitch and velocity before gates (review CV-4).
//   checker (own thread, review CV-2): the track check (up to 128 track_info calls, which may block about 1 s), the
//   paramBridge load (tried again each check until it loads, CV-7) and the host notifications (Found / Status
//   readouts, list panel closing).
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
constexpr int kScanMax = 128;   // AUTO scans tracks 1..128 (review CV-1: Found must hold all of them)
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
        addParam(mpc::intParam("found", "Found", 0, kScanMax + 1, 0));   // review CV-1: AUTO finds tracks up to kScanMax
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
        checker_ = std::thread([this] { checkLoop(); });
        sender_ = std::thread([this] { run(); });
    }

    ~ScalaCV() override
    {
        quit_.store(true);
        wake_.post();
        checkWake_.post();
        if (sender_.joinable()) sender_.join();
        if (checker_.joinable()) checker_.join();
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
        bool moved = false;
        for (int e = 0; e < ctx.numMidiEvents; ++e) {
            const mpc::MidiEvent& ev = ctx.midi[e];
            moved = true;
            if (ev.isNoteOn()) voices_.noteOn(ev.channel(), ev.note(), ev.velocity());
            else if (ev.isNoteOff()) voices_.noteOff(ev.channel(), ev.note());
            else if (ev.isPitchBend()) voices_.pitchBend(ev.channel(), ev.pitchBend());
            else if (ev.isAllNotesOff()) voices_.allOff();
        }
        blocks_.fetch_add(1, std::memory_order_relaxed);
        // review CV-5: the sender runs only when a note moved or a gate step waits for this block
        if (wantBlocks_.load(std::memory_order_relaxed) && (moved || needBlock_.load(std::memory_order_relaxed))) {
#ifdef SCALACV_TEST
            testPosts_.fetch_add(1);
#endif
            wake_.post();
        }
    }

    void parameterChanged(int index, float) override
    {
        if ((index >= kCv1 && index < kCv1 + scv::kOutputs) || index == kCvTrack) {
            if (getInt(kListOpen) != 0) closeList();   // a pick in a list panel closes it
            if (index == kCvTrack) checkWake_.post();
            wake_.post();
        } else if (index == kFound || index == kStatus) {
            recheckReadouts_.store(true);              // the host wrote a readout: write it back
            checkWake_.post();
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
        info.version = 1200;   // 1.2.0 = plugin.json (user 2026-12-19)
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
        checkWake_.post();
    }

    // sender thread: a readout value (plugin-owned parameter) -> the host
    // review CV-1: compared with the value the parameter can hold (a value outside its range was written again for ever)
    void publish(int index, int value)
    {
        const mpc::Param& pr = param(index);
        value = (int)std::lround(pr.toPlain(pr.toNormalised((float)value)));
        if (getInt(index) == value) return;
#ifdef SCALACV_TEST
        testPubs_.fetch_add(1);
#endif
        set(index, (float)value);
        notifyHostParameterChanged(index);
    }

    // checker thread (review CV-2): the track check, the paramBridge load and the readouts
    void checkLoop()
    {
        using clock = std::chrono::steady_clock;
        const PbApi* pb = nullptr;
        int checkedFor = -1, status = kStBlank;
        auto nextCheck = clock::now();
        while (!quit_.load()) {
            const int want = getInt(kCvTrack);
            if (clock::now() >= nextCheck || want != checkedFor) {
                if (!pb) pb = loadBridge();   // review CV-7: tried again at each check until it loads
                if (pb) pb_.store(pb, std::memory_order_release);
                // the track list: paramBridge may take up to about 1 s here after a project change
                int f = 0;
                if (pb) {
                    if (want > 0) { if (isCvTrack(pb, want)) f = want; }
                    else {
                        const int n = pb->track_count();
                        for (int t = 1; t <= n && t <= kScanMax; ++t) if (isCvTrack(pb, t)) { f = t; break; }
                    }
                }
                if (f != found_.load(std::memory_order_relaxed)) {
                    found_.store(f, std::memory_order_release);
                    trackGen_.fetch_add(1, std::memory_order_release);   // the sender sends every output afresh
                    wake_.post();
                }
                status = !pb ? kStNoBridge : f ? kStOk : kStNoTrack;
                wantBlocks_.store(f > 0);
                checkedFor = want;
                nextCheck = clock::now() + kTrackCheck;
                recheckReadouts_.store(true);
            }
            if (recheckReadouts_.exchange(false)) {
                const int f = found_.load(std::memory_order_relaxed);
                publish(kFound, pb ? (f ? f + 1 : 1) : 0);
                publish(kStatus, status);
            }
            if (notifyList_.exchange(false)) notifyHostParameterChanged(kListOpen);
            checkWake_.wait_until(nextCheck);
        }
    }

    // sender thread: the CV values
    void run()
    {
        using clock = std::chrono::steady_clock;
        float last[scv::kOutputs];
        int choice[scv::kOutputs];
        for (float& v : last) v = -1.0f;
        for (int& c : choice) c = -1;
        scv::GateSend gates[scv::kVoices], trial[scv::kVoices];
        float gateVal[scv::kVoices] = {};
        bool gatePending[scv::kVoices] = {};
        unsigned seenBlocks = blocks_.load(), gen = trackGen_.load();
        int found = 0;
        const PbApi* pb = nullptr;
        while (!quit_.load()) {
            found = found_.load(std::memory_order_acquire);
            pb = pb_.load(std::memory_order_acquire);
            const unsigned g = trackGen_.load(std::memory_order_acquire);
            if (g != gen) { gen = g; for (float& v : last) v = -1.0f; }   // another track: send every output afresh
            if (found > 0 && pb) {
                const bool mono = getInt(kVoicesP) == 0;
                const int base = getInt(kBase), range = getInt(kBendRange), gv = getInt(kGateVel);
                scv::VoiceSnap snap[scv::kVoices];
                for (int v = 0; v < scv::kVoices; ++v) snap[v] = voices_.out[v].snap();   // review CV-9
                // the gates move on only once per audio block, so a retrigger low lasts one block at the jack.
                // Review CV-3: a gate step is kept (trial) until all its outputs took it
                for (int v = 0; v < scv::kVoices; ++v)   // between steps a held gate follows Gate -> Vel at once
                    if (!gatePending[v]) gateVal[v] = gates[v].level(gv == scv::kOff ? 1.0f : scv::curve(gv, snap[v].vel));
                const unsigned b = blocks_.load(std::memory_order_relaxed);
                if (b != seenBlocks) {
                    seenBlocks = b;
                    for (int v = 0; v < scv::kVoices; ++v) {
                        if (gatePending[v]) continue;
                        const float high = gv == scv::kOff ? 1.0f : scv::curve(gv, snap[v].vel);
                        trial[v] = gates[v];
                        gateVal[v] = trial[v].round(snap[v], high);
                        gatePending[v] = true;
                    }
                }
                bool gateOk[scv::kVoices];
                for (bool& k : gateOk) k = true;
                // review CV-4: pitch and velocity first, then the gates (a note's pitch is queued before its gate)
                for (int pass = 0; pass < 2; ++pass)
                    for (int o = 0; o < scv::kOutputs; ++o) {
                        const int ch = getInt(kCv1 + o);
                        if (ch != choice[o]) { choice[o] = ch; last[o] = -1.0f; }   // review CV-3: a new source sends afresh
                        int v, kind;
                        if (!scv::choiceVoice(ch, v, kind)) continue;   // OFF: the jack keeps its value
                        if (mono && v > 0) continue;                    // Mono: Voice 2-4 send nothing
                        if ((kind == scv::kGate) != (pass == 1)) continue;
                        float val;
                        if (kind == scv::kGate) val = gateVal[v];
                        else {
                            const int note = snap[v].note;
                            if (note < 0) continue;   // never played
                            val = kind == scv::kPitch
                                ? scv::pitchValue(note, voices_.bend[snap[v].chan & 15].load(), base, range)
                                : scv::curve(gv == scv::kOff ? scv::kLin : gv, snap[v].vel);
                        }
                        if (last[o] >= 0.0f && (kind == scv::kGate ? val == last[o] : std::fabs(val - last[o]) < scv::kMinStep))
                            continue;
                        if (pb->set(found, PB_INST_PROG, kCvOutFirstId + o, val)) last[o] = val;
                        else if (kind == scv::kGate) gateOk[v] = false;   // queue full: this gate step again next round
                    }
                bool need = false;
                for (int v = 0; v < scv::kVoices; ++v) {
                    if (gatePending[v] && gateOk[v]) { gates[v] = trial[v]; gatePending[v] = false; }
                    need |= gatePending[v] || gates[v].busy();
                }
                needBlock_.store(need, std::memory_order_relaxed);
            }
            // a note, a pending gate step, a setting change or a new track; at most 1 s
            wake_.wait_until(clock::now() + kTrackCheck);
        }
        // review CV-3: closing: the gates this plugin drives go low (a held gate would stay high at the jack)
        if (found > 0 && pb) {
            const bool mono = getInt(kVoicesP) == 0;
            for (int o = 0; o < scv::kOutputs; ++o) {
                int v, kind;
                if (scv::choiceVoice(getInt(kCv1 + o), v, kind) && kind == scv::kGate && !(mono && v > 0) && last[o] != 0.0f)
                    pb->set(found, PB_INST_PROG, kCvOutFirstId + o, 0.0f);
            }
        }
    }

    scv::Voices voices_;
    scv::Wake wake_, checkWake_;
    std::thread sender_, checker_;
    std::atomic<bool> quit_{false}, wantBlocks_{false}, recheckReadouts_{true}, notifyList_{false}, needBlock_{false};
    std::atomic<unsigned> blocks_{0}, trackGen_{0};
    std::atomic<int> found_{0};                    // checker -> sender
    std::atomic<const PbApi*> pb_{nullptr};

#ifdef SCALACV_TEST
public:
    std::atomic<int> testPubs_{0};   // review CV-1: readout writes
    std::atomic<int> testPosts_{0};  // review CV-5: sender wakes from process()
    scv::Voices& voicesForTest() { return voices_; }
#endif
};

MPC_PLUGIN_ENTRY(ScalaCV)
