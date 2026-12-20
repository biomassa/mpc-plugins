// Scala Retuner - an MPC instrument plugin by blackdingus
//
// What it does
//   A silent instrument that retunes the notes played on its track to a Scala (.scl) scale,
//   optionally with a keyboard mapping (.kbm), and sends them out of its own ALSA MIDI port
//   ("Scala Retuner") as nearest 12-TET note + pitch bend. Other tracks (keygroups, OPx-4)
//   set MIDI Input Port = Scala Retuner and a MIDI channel, and play the retuned notes.
//
// Signal flow
//   MIDI in (this track) -> per-key lookup in a 128-entry RetuneTable (note + bend)
//     -> channel allocator (one note per channel, rotating over First Ch .. First Ch+Voices-1)
//     -> lock-free queue -> MIDI thread -> ALSA sequencer port -> target tracks
//   The audio outputs stay silent.
//
// CPU (the MPC is a slow ARM device)
//   * process() does no per-sample work at all: outputs are already zeroed by the framework.
//     Per note it does one table lookup and pushes 2 small messages into a ring buffer.
//   * All maths (log2/pow, Scala parsing, file reading) runs on the worker thread when a
//     parameter changes, into one of three tables; the audio thread just switches pointer.
//   * The MIDI thread sends the queued messages; the worker reads files and writes the display. Both sleep on a
//     semaphore and wake only when there is work (review SR-6: the roll scrolls only while it shows notes).
//     ALSA system calls never run on the audio thread.
//
// Parameters (ids are permanent; append new ones at the end)
//   0 Velocity  1..200 %  scales outgoing velocity (parameter 0 is nudged by the host: harmless)
//   1 Scale     entry 1-64 of the Scale list: the built-in 12-EDO, then the .scl files in /storage/Scales (1.3)
//   2 Mapping   entry 1-64 of the Mapping list: Linear, then the .kbm files in /storage/Scales (1.3)
//   3 Root      key where scale degree 0 sits (Linear mapping only)
//   4 Root Tune cents offset of the root from its 12-TET pitch (Linear mapping only)
//   5 Bend Up   semitones; must equal the target's pitch-bend range up (MPC Global Pitch Bend)
//   6 Bend Down semitones; must equal the target's range down
//   7 Curve     Symmetric (keygroups) / OPx-4 (up scaled by 8064, as measured on MPC 3.10.1)
//   8 First Ch  first output MIDI channel
//   9 Voices    number of output channels used in rotation (= polyphony)
//  10 In Bend   your bend wheel's range in scale steps: fully up = the pitch of the key that many
//               steps above; 0 = ignore the wheel
//  11..         display parameters for the ROLL page (1.2), written by the worker thread:
//               Grid X, Grid 1..31 (scale degree lines), Trace 1..8 (unused since review SR-5: stay 0),
//               Last Deg, Last Oct, Last Cents.
//               The plugin overwrites them; setting them by hand has no effect.
//  54..69       Col X 1..16: x position of each roll column (constant)
//  70..197      roll cells, column c (1 = oldest) x voice v: y position of the marker
//
// Forwarded to the output channels: pitch bend (added to each note's retuning bend), every CC
// (mod wheel, sustain, expression ...), channel aftertouch; polyphonic aftertouch goes to the
// channel of its note. Sustain keeps a pedal-held note's channel busy until the pedal is up.

#include "mpc_plugin.h"
#include "../../common/scala.h"
#include "../../common/alsa_out.h"
#include "../../common/rt_util.h"
#include "../../common/instance_slot.h"
#include "../../common/scale_files.h"   // the shared tuning folder /storage/Scales (1.3.0)
#include "../../common/finger_list.h"   // the SCALE / MAPPING lists (1.3.0)
#include "../../common/keep_automation.h"   // automation targets (user 2026-12-12)

#include <algorithm>
#include <cctype>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <thread>
#include <time.h>

#include <dirent.h>
#if defined(__linux__)
  #include <semaphore.h>
#endif

namespace {

enum ParamIndex
{
    kVelocity = 0,
    kScale,
    kMapping,
    kRoot,
    kRootTune,
    kBendUp,
    kBendDown,
    kCurve,
    kFirstCh,
    kVoices,
    kInBend,      // appended in 1.1: incoming pitch-bend range in scale steps
    // appended in 1.2: display parameters for the ROLL page
    kGridX,
    kGrid0,
    kTrace0 = kGrid0 + scala::RetuneTable::kMaxGrid,
    kLastDeg = kTrace0 + 8,
    kLastOct,
    kLastCents,
    // appended in 1.2: scrolling roll (16 columns x 8 voices of XYPad markers)
    kColX0,
    kCell0 = kColX0 + 16,
    // appended in 1.3: the SCALE and MAPPING lists (RETUNE page): the names in use (the Scale / Mapping cells), then per
    // list the rows (text), the picked row, the touch pad (ResetOnGestureEnd) and the position bar (common/finger_list.h)
    kScName = kCell0 + 16 * 8,
    kMpName,
    kScRow0,
    kScSel0 = kScRow0 + 7,
    kScTX = kScSel0 + 7, kScTY,
    kScBar0,
    kMpRow0 = kScBar0 + 2 * flist::kBarPieces,
    kMpSel0 = kMpRow0 + 2,
    kMpTX = kMpSel0 + 2, kMpTY,
    kMpBar0,
    kNumParams = kMpBar0 + 2 * flist::kBarPieces
};
constexpr int kScRows = 7, kMpRows = 2;   // rows on the screen (user 2026-12-06)

constexpr int kNumTraces = 8;
constexpr int kRollCols = 16;
// Roll cells: XYPad y position. The pad is taller than the visible roll by a masked strip at the
// bottom: y = kRollPark + pc * (1 - kRollPark). A silent cell is parked at y = 0, under the mask.
constexpr float kRollPark = 24.0f / (480.0f + 24.0f);
constexpr float kTraceFloor = 0.05f;   // trace value = floor + (1 - floor) * pitch class; 0 = silent

const char* kBuiltin12 = "! built-in\n12-EDO\n12\n100.\n200.\n300.\n400.\n500.\n600.\n700.\n800.\n900.\n1000.\n1100.\n2/1\n";


// review SR-3 / SR-10: rt::MsgRing (4096 entries) and rt::Wakeup (monotonic waits of any length) from common/rt_util.h

std::atomic<uint64_t> g_instances{0};   // review SR-4 (user 2026-12-19): the numbers in use (common/instance_slot.h)

} // namespace

class ScalaRetuner : public mpc::Plugin
{
public:
    ScalaRetuner() : mpc::Plugin(makeInfo())
    {
        // 1.3: the lists come from the shared folder: the built-in 12-EDO / Linear first (common/scale_files.h)
        scales_ = scales::scaleList(rt::sharedScalesDir());
        maps_ = scales::mappingList(rt::sharedScalesDir());
        scL_.rows = kScRows; scL_.count = (int)scales_.size();
        mpL_.rows = kMpRows; mpL_.count = (int)maps_.size();
        scaleName_ = scales::builtin12Name(); scaleText_ = kBuiltin12;

        addParam(mpc::floatParam ("velocity", "Velocity",  1.0f, 200.0f, 100.0f, "%", 0));
        addParam(mpc::intParam   ("scale",    "Scale",     1, scales::kMaxEntries, 1));   // list entry (1 = 12-EDO), 1.3
        addParam(mpc::intParam   ("mapping",  "Mapping",   1, scales::kMaxEntries, 1));   // list entry (1 = Linear), 1.3
        addParam(mpc::intParam   ("root",     "Root",      0, 127, 60));
        addParam(mpc::floatParam ("roottune", "Root Tune", -100.0f, 100.0f, 0.0f, "ct", 1));
        addParam(mpc::intParam   ("bendup",   "Bend Up",   1, 24, 24, "st"));
        addParam(mpc::intParam   ("benddown", "Bend Down", 1, 24, 24, "st"));
        addParam(mpc::choiceParam("curve",    "Curve",     {"Symmetric", "OPx-4"}, 0));
        addParam(mpc::intParam   ("firstch",  "First Ch",  1, 16, 1));
        addParam(mpc::intParam   ("voices",   "Voices",    1, 16, 4));
        addParam(mpc::intParam   ("inbend",   "In Bend",   0, 24, 2, "steps"));
        // 1.2: display parameters (ROLL page)
        addParam(mpc::floatParam ("gridx",    "Grid X",    0.0f, 1.0f, 0.5f, "", 2));
        for (int g = 0; g < scala::RetuneTable::kMaxGrid; ++g)
        {
            gridIds_[g] = "grid" + std::to_string(g + 1);
            gridNames_[g] = "Grid " + std::to_string(g + 1);
            addParam(mpc::floatParam(gridIds_[g].c_str(), gridNames_[g].c_str(), 0.0f, 1.0f, 0.0f, "", 3));
        }
        for (int i = 0; i < kNumTraces; ++i)
        {
            traceIds_[i] = "trace" + std::to_string(i + 1);
            traceNames_[i] = "Trace " + std::to_string(i + 1);
            addParam(mpc::floatParam(traceIds_[i].c_str(), traceNames_[i].c_str(), 0.0f, 1.0f, 0.0f, "", 3));
        }
        addParam(mpc::floatParam ("lastdeg",   "Last Deg",   0.0f, 1023.0f, 0.0f, "", 0));
        addParam(mpc::intParam   ("lastoct",   "Last Oct",   -16, 16, 0));
        addParam(mpc::floatParam ("lastcents", "Last Cents", 0.0f, 12000.0f, 0.0f, "c", 1));
        for (int c = 0; c < kRollCols; ++c)
            addParam(mpc::floatParam(("colx" + std::to_string(c + 1)).c_str(), ("Col X " + std::to_string(c + 1)).c_str(),
                                     0.0f, 1.0f, (c + 0.5f) / kRollCols, "", 3));
        for (int c = 0; c < kRollCols; ++c)
            for (int v = 0; v < kNumTraces; ++v)
                addParam(mpc::floatParam(("cell" + std::to_string(c + 1) + "_" + std::to_string(v + 1)).c_str(),
                                         ("C" + std::to_string(c + 1) + " V" + std::to_string(v + 1)).c_str(),
                                         0.0f, 1.0f, 0.0f, "", 3));
        // 1.3: the lists
        addParam(mpc::floatParam("scname", "Scale Name", 0.0f, 1.0f, 0.0f, "", 2));
        addParam(mpc::floatParam("mpname", "Mapping Name", 0.0f, 1.0f, 0.0f, "", 2));
        listParams("sc", "Scale", kScRows);
        listParams("mp", "Mapping", kMpRows);
        // automation targets: the tuning and output controls (user 2026-12-12); the pitch grid, the lists,
        // the touch pads and the texts are not automatable
        keepauto::apply(params_, {
            "Velocity", "Scale", "Mapping", "Root", "Root Tune", "Bend Up", "Bend Down", "Curve", "First Ch",
            "Voices", "In Bend",
        });

        addProgram("Keygroups ch1-4",  {100, 1, 1, 60, 0, 24, 24, 0, 1, 4, 2});
        addProgram("OPx-4 ch1-4",      {100, 1, 1, 60, 0, 24, 24, 1, 1, 4, 2});
        addProgram("Keygroups ch1-8",  {100, 1, 1, 60, 0, 24, 24, 0, 1, 8, 2});
        addProgram("Mono ch1",         {100, 1, 1, 60, 0, 24, 24, 0, 1, 1, 2});

        for (int& k : keyChan_) k = -1;
        for (auto& h : hitKey_) h.store(-1);
        rebuild();   // table ready before the first block
        const int n = slot_.take(g_instances);   // review SR-4: the lowest free number (a reload keeps its port name)
        if (n == 0) std::snprintf(clientName_, sizeof clientName_, "Scala Retuner");
        else        std::snprintf(clientName_, sizeof clientName_, "Scala Retuner %d", n + 1);
        midi_ = std::thread([this] { midiLoop(); });   // review SR-7
        worker_ = std::thread([this] { workerLoop(); });
    }

    ~ScalaRetuner() override
    {
        quit_.store(true);
        wake_.post();
        wakeMidi_.post();
        if (worker_.joinable()) worker_.join();
        if (midi_.joinable()) midi_.join();
    }

    void prepare(double, int) override {}

    // After resume or a state load. Review SR-14: the framework calls this also from effMainsChanged (UI thread, maybe
    // during process()), so the work is done by process() at its next block (the ring has one producer).
    void reset() override { resetReq_.store(true, std::memory_order_release); }
    void doReset()
    {
        for (int c = 0; c < 16; ++c)
        {
            if (chans_[c].key >= 0) out((uint8_t)(0x80 | c), (uint8_t)chans_[c].note, 0);
            chans_[c] = Chan();
        }
        for (int& k : keyChan_) k = -1;
        wheel_ = 0.0f;
        sustain_ = false;
        for (auto& d : dispOn_) d.store(false, std::memory_order_relaxed);
        dispWheel_.store(0.0f);
        displayDirty_.store(true);
        wake_.post();
        wakeMidi_.post();
    }
    // review SR-3: a full ring drops a message: then All Notes Off (CC 123) goes to every channel that sounded, and
    // the held notes are forgotten (their note-offs could be among the lost)
    void out(uint8_t a, uint8_t b, uint8_t c) { if (!ring_.push(a, b, c)) overflow_ = true; }
    void overflowPass()
    {
        if (!overflow_) return;
        for (int c = 0; c < 16; ++c)
            if (chans_[c].lastKey >= 0 && !ring_.push((uint8_t)(0xB0 | c), 123, 0)) return;   // no room yet: next block
        overflow_ = false;
        ++drops_;
        for (int c = 0; c < 16; ++c)
        {
            if (chans_[c].key >= 0) dispOn_[c].store(false, std::memory_order_relaxed);
            chans_[c].key = -1;
            chans_[c].sustained = false;
            chans_[c].released = ++clock_;
        }
        for (int& k : keyChan_) k = -1;
        displayDirty_.store(true);
        wakeMidi_.post();
    }

    void process(mpc::ProcessContext& ctx) override
    {
        // Outputs are already zeroed: this plugin makes no sound.
        if (ctx.transport.tempoValid && ctx.transport.bpm > 1.0) bpm_.store((float)ctx.transport.bpm, std::memory_order_relaxed);
        if (resetReq_.exchange(false, std::memory_order_acquire)) doReset();   // review SR-14
        overflowPass();   // review SR-3
        if (ctx.numMidiEvents == 0) return;

        const scala::RetuneTable& t = acquireTable();
        const float velScale = get(kVelocity) * 0.01f;
        const int first = getInt(kFirstCh) - 1;
        const int count = std::min(getInt(kVoices), 16 - first);
        bool sent = false;

        for (int i = 0; i < ctx.numMidiEvents; ++i)
        {
            const mpc::MidiEvent& e = ctx.midi[i];
            const int type = e.data[0] & 0xF0;
            if (e.isNoteOn())
            {
                const int key = e.note() & 0x7F;   // review SR-8
                if (keyChan_[key] >= 0) release(key);
                const int out = t.note[key];
                if (out < 0) continue;
                const int c = pickChannel(first, count);
                if (chans_[c].key >= 0) release(chans_[c].key);   // steal
                chans_[c].sustained = false;
                chans_[c].tune(t, key);   // review SR-1: the wheel keeps using the tuning of the note-on
                sendBend(c, chans_[c].bendAt(wheel_));
                int vel = (int)std::lround((e.velocity() & 0x7F) * velScale);
                vel = vel < 1 ? 1 : (vel > 127 ? 127 : vel);
                this->out((uint8_t)(0x90 | c), (uint8_t)out, (uint8_t)vel);
                chans_[c].key = key;
                chans_[c].lastKey = key;
                chans_[c].note = out;
                chans_[c].started = ++clock_;
                keyChan_[key] = c;
                dispKey_[c].store(key, std::memory_order_relaxed);
                dispOn_[c].store(true, std::memory_order_relaxed);
                hitKey_[c].store(key, std::memory_order_relaxed);   // shown in the roll even if released before the next step
                lastKey_.store(key, std::memory_order_relaxed);
                displayDirty_.store(true);
                sent = true;
            }
            else if (e.isNoteOff())
            {
                if (keyChan_[e.note() & 0x7F] >= 0) { release(e.note() & 0x7F); sent = true; }
            }
            else if (type == 0xE0)
            {
                // only the last bend of a run in this block matters
                if (i + 1 < ctx.numMidiEvents && (ctx.midi[i + 1].data[0] & 0xF0) == 0xE0) continue;
                const int pb = e.pitchBend();
                wheel_ = pb >= 0 ? pb / 8191.0f : pb / 8192.0f;
                dispWheel_.store(wheel_, std::memory_order_relaxed);
                displayDirty_.store(true);
                // every channel that has sounded, including release tails
                for (int c = 0; c < 16; ++c)
                    if (chans_[c].lastKey >= 0) sendBend(c, chans_[c].bendAt(wheel_));   // review SR-1
                sent = true;
            }
            else if (type == 0xB0)
            {
                const int cc = e.data[1] & 0x7F, val = e.data[2] & 0x7F;   // review SR-8
                if (cc == 120 || cc == 123)
                {
                    for (int k = 0; k < 128; ++k) if (keyChan_[k] >= 0) release(k);
                }
                else if (cc == 64)
                {
                    const bool down = val >= 64;
                    if (sustain_ && !down)
                        for (Chan& ch : chans_) if (ch.sustained) { ch.sustained = false; ch.released = ++clock_; }
                    sustain_ = down;
                }
                else if (cc == 121)
                {
                    // review SR-2: whether a receiver resets its bend on CC 121 is not measured: unknown, sent again
                    for (Chan& ch : chans_) ch.bend = Chan::kUnknown;
                }
                for (int c = first; c < first + count; ++c) out((uint8_t)(0xB0 | c), (uint8_t)cc, (uint8_t)val);
                sent = true;
            }
            else if (type == 0xD0)
            {
                for (int c = first; c < first + count; ++c) out((uint8_t)(0xD0 | c), (uint8_t)(e.data[1] & 0x7F), 0);
                sent = true;
            }
            else if (type == 0xA0)
            {
                const int c = keyChan_[e.data[1] & 0x7F];   // review SR-8
                if (c >= 0) { out((uint8_t)(0xA0 | c), (uint8_t)chans_[c].note, (uint8_t)(e.data[2] & 0x7F)); sent = true; }
            }
        }
        overflowPass();
        if (sent) { wakeMidi_.post(); wake_.post(); }
    }

    void parameterChanged(int index, float) override
    {
        if (tlWorker_ && (index == kScale || index == kMapping)) return;   // review SR-15: the worker's own knob moves
        if ((index >= kScale && index <= kCurve) || index == kInBend)
        {
            dirty_.store(true);
            wake_.post();
        }
        if (index == kScTX || index == kScTY || index == kMpTX || index == kMpTY)   // list touches (1.3)
        {
            touchDirty_.store(true);
            wake_.post();
        }
        // a row light or bar piece moved from outside (a touch beside a list moves a bar piece): the worker puts it back
        if ((index >= kScSel0 && index < kScTX) || (index >= kScBar0 && index < kMpRow0) || (index >= kMpSel0 && index < kMpTX) || index >= kMpBar0)
        {
            repairDirty_.store(true);
            wake_.post();
        }
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        char tb[24];
        if (index == kLastDeg)
        {
            std::snprintf(tb, sizeof tb, "%d\\%d", (int)std::lround(plain), dispSize_.load());
            out = tb; return true;
        }
        if (index == kLastOct)
        {
            std::snprintf(tb, sizeof tb, "Oct %+d", (int)std::lround(plain));
            out = tb; return true;
        }
        if (index == kLastCents)
        {
            std::snprintf(tb, sizeof tb, "%.1fc", plain);
            out = tb; return true;
        }
        if (index == kScale || index == kScName) { std::lock_guard<std::mutex> l(srcMutex_); out = scaleName_; return true; }
        if (index == kMapping || index == kMpName) { std::lock_guard<std::mutex> l(srcMutex_); out = mapName_.empty() ? "Linear" : mapName_; return true; }
        if ((index >= kScRow0 && index < kScRow0 + kScRows) || (index >= kMpRow0 && index < kMpRow0 + kMpRows))
        {
            const bool sc = index < kScSel0;
            const auto& list = sc ? scales_ : maps_;
            std::lock_guard<std::mutex> l(listMutex_);
            const int e = (sc ? scL_.scroll : mpL_.scroll) + index - (sc ? kScRow0 : kMpRow0);
            out = e >= 0 && e < (int)list.size() ? list[(size_t)e].name : std::string();
            return true;
        }
        if (index != kRoot) return false;
        static const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const int n = (int)std::lround(plain);
        char buf[16];
        std::snprintf(buf, sizeof buf, "%s%d (%d)", names[n % 12], n / 12 - 2, n);   // the MPC's names: 60 = C3 (user 2026-12-19)
        out = buf;
        return true;
    }

    // The scale and mapping travel with the project, so it still sounds right if the files
    // are renamed or removed. Format: "SRT1", then 4 length-prefixed strings.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        std::lock_guard<std::mutex> l(srcMutex_);
        out.insert(out.end(), {'S', 'R', 'T', '1'});
        for (const std::string* s : {&scaleName_, &scaleText_, &mapName_, &mapText_})
        {
            const uint32_t n = (uint32_t)s->size();
            for (int b = 0; b < 4; ++b) out.push_back((uint8_t)(n >> (8 * b)));
            out.insert(out.end(), s->begin(), s->end());
        }
    }

    void loadExtraState(const uint8_t* data, size_t size) override
    {
        if (size < 4 || std::memcmp(data, "SRT1", 4) != 0) return;
        std::string parts[4];
        size_t pos = 4;
        for (std::string& p : parts)
        {
            if (pos + 4 > size) return;
            uint32_t n = 0;
            for (int b = 0; b < 4; ++b) n |= (uint32_t)data[pos + (size_t)b] << (8 * b);
            pos += 4;
            if (pos + n > size) return;
            p.assign((const char*)data + pos, n);
            pos += n;
        }
        scala::Scale s;
        if (!scala::parseScl(parts[1], s)) return;
        std::lock_guard<std::mutex> l(srcMutex_);
        scaleName_ = parts[0]; scaleText_ = parts[1];
        mapName_ = parts[2];   mapText_ = parts[3];
        appliedScale_ = scales::entryOfStep(getInt(kScale), (int)scales_.size());   // keep the embedded files, not what the knob points to now
        appliedMap_ = scales::entryOfStep(getInt(kMapping), (int)maps_.size());
        stateSync_.store(true);   // 1.3: the worker moves the knobs and lit rows to the saved names
        dirty_.store(true);
        wake_.post();
    }

private:
    struct Chan
    {
        int key = -1;            // input key held on this channel, -1 = free
        int lastKey = -1;        // last input key played here (its tail still follows the wheel)
        bool sustained = false;  // released while the pedal is down: still sounding, keep busy
        int note = 0;            // 12-TET note sent
        static constexpr int kUnknown = 0x7FFFFFFF;
        int bend = kUnknown;     // last bend sent
        uint32_t started = 0, released = 0;
        // review SR-1: the note-on table's values for this key (a tuning change does not move a sounding note)
        float resid = 0, up = 0, down = 0, perUp = 0, perDown = 0;
        void tune(const scala::RetuneTable& t, int key) { resid = t.resid[key]; up = t.up[key]; down = t.down[key]; perUp = t.perSemiUp; perDown = t.perSemiDown; }
        int bendAt(float w) const
        {
            const float semis = resid + (w >= 0.0f ? w * up : -w * down);   // as scala::bendFor
            const float v = semis >= 0.0f ? semis * perUp : semis * perDown;
            const int r = (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
            return r > 8191 ? 8191 : (r < -8192 ? -8192 : r);
        }
    };

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "Scala Retuner";
        info.vendor       = "blackdingus";   // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);
        info.version      = 1500;   // 1.5.0 = plugin.json (user 2026-12-19)
        info.isInstrument = true;
        info.numInputs    = 0;
        info.numOutputs   = 2;
        info.tailSamples  = 1;               // silent
        return info;
    }
    static constexpr char kUid[5] = "Bi2r";

    // ----- audio thread ----------------------------------------------------------------------
    const scala::RetuneTable& acquireTable()
    {
        int idx;
        do { idx = published_.load(); inUse_.store(idx); } while (published_.load() != idx);
        return tables_[idx];
    }

    // Free channel released longest ago; if all are busy, the one started longest ago.
    int pickChannel(int first, int count)
    {
        int best = -1, oldest = first;
        for (int c = first; c < first + count; ++c)
        {
            if (chans_[c].key < 0 && !chans_[c].sustained) { if (best < 0 || chans_[c].released < chans_[best].released) best = c; }
            else if (chans_[c].started < chans_[oldest].started) oldest = c;
        }
        return best >= 0 ? best : oldest;
    }

    void sendBend(int c, int bend)
    {
        if (bend == chans_[c].bend) return;
        const int v = bend + 8192;
        if (ring_.push((uint8_t)(0xE0 | c), (uint8_t)(v & 0x7F), (uint8_t)(v >> 7))) chans_[c].bend = bend;   // review SR-2
        else { overflow_ = true; chans_[c].bend = Chan::kUnknown; }
    }

    void release(int key)
    {
        const int c = keyChan_[key];
        keyChan_[key] = -1;
        if (c < 0 || chans_[c].key != key) return;
        out((uint8_t)(0x80 | c), (uint8_t)chans_[c].note, 0);
        chans_[c].key = -1;
        dispOn_[c].store(false, std::memory_order_relaxed);
        displayDirty_.store(true);
        if (sustain_) chans_[c].sustained = true;
        else chans_[c].released = ++clock_;
    }

    // ----- MIDI thread (review SR-7: file reads and host reports run on the worker, not here) -------------------
    void midiLoop()
    {
#if defined(__linux__)
        sched_param sp{};
        sp.sched_priority = 40;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);   // as the seqs; ignored if not permitted
#endif
        alsa_.open(clientName_, "MIDI Out");
        while (!quit_.load())
        {
            wakeMidi_.waitMs(50);
            uint8_t m[3];
            int n = 0;
            while (ring_.pop(m)) { deliver(m); ++n; }
            if (n) alsa_.flush();
        }
        uint8_t m[3];
        while (ring_.pop(m)) deliver(m);
        for (int c = 0; c < 16; ++c) { const uint8_t off[3] = {(uint8_t)(0xB0 | c), 123, 0}; deliver(off); }
        alsa_.flush();
        alsa_.close();
    }

    // ----- worker thread ---------------------------------------------------------------------
    static thread_local bool tlWorker_;   // review SR-15
    // review SR-6 (user 2026-12-19): the roll stops while it shows nothing: no cell lit, no note on, no note waiting
    bool rollIdle() const
    {
        for (int c = 0; c < kRollCols; ++c) for (int v = 0; v < kNumTraces; ++v) if (roll_[c][v] != 0.0f) return false;
        for (int c = 0; c < 16; ++c) if (dispOn_[c].load(std::memory_order_relaxed) || hitKey_[c].load(std::memory_order_relaxed) >= 0) return false;
        return true;
    }
    void workerLoop()
    {
        tlWorker_ = true;
        displayDirty_.store(true);
        bool pending = true, idle = false;
        auto lastPush = std::chrono::steady_clock::now() - std::chrono::seconds(1);
        auto lastNotify = lastPush;
        auto nextStep = std::chrono::steady_clock::now();
        auto stepLen = [this] {
            const float bpm = bpm_.load(std::memory_order_relaxed);
            return std::chrono::microseconds((long long)(15.0e6 / (bpm > 1.0f ? bpm : 120.0f)));
        };
        while (!quit_.load())
        {
            {
                // sleep until the next roll step, or less if a display update is pending; no steps while idle
                const auto now = std::chrono::steady_clock::now();
                long ms = idle ? 1000000L : (long)std::chrono::duration_cast<std::chrono::milliseconds>(nextStep - now).count();
                if ((pending || notifyPending_ > 0 || displayDirty_.load()) && ms > kDisplayMs) ms = kDisplayMs;
                if (ms >= 1000000L) wake_.wait();
                else if (ms > 0) wake_.waitMs((int)ms);
            }
            const bool nowIdle = rollIdle();
            if (idle && !nowIdle) nextStep = std::chrono::steady_clock::now() + stepLen();   // a note: the roll starts again
            idle = nowIdle;
            if (!idle && std::chrono::steady_clock::now() >= nextStep)
            {
                // one roll step = one sixteenth note at the host tempo (the last known tempo when stopped)
                nextStep += stepLen();
                if (nextStep < std::chrono::steady_clock::now()) nextStep = std::chrono::steady_clock::now();
                scrollRoll();
                ++rollSteps_;
                displayDirty_.store(true);
            }
            listPass();   // 1.3: list touches first (a pick moves the knob, the rebuild below loads the file)
            if (dirty_.exchange(false)) { rebuild(); displayDirty_.store(true); }
            listShowPass();
            // Display: at most one update every kDisplayMs, never from inside a host call.
            if (displayDirty_.load() || pending)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastPush >= std::chrono::milliseconds(kDisplayMs))
                {
                    displayDirty_.store(false);
                    pushDisplay();
                    lastPush = now;
                    pending = false;
                }
                else pending = true;
            }
            if (notifyPending_ > 0)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastNotify >= std::chrono::milliseconds(kDisplayMs)) { notifyPass(); lastNotify = now; }
            }
        }
    }

    static constexpr int kDisplayMs = 10;

    // Worker thread: write the display parameters from the note state and the current table.
    void pushDisplay()
    {
        const scala::RetuneTable& t = tables_[published_.load()];
        dispSize_.store(t.size);
        setDisplay(kGridX, 0.5f);
        for (int g = 0; g < scala::RetuneTable::kMaxGrid; ++g) setDisplay(kGrid0 + g, t.grid[g]);
        const int first = getInt(kFirstCh) - 1;   // review SR-5: Trace 1-8 are not written (no widget shows them)
        const int key = lastKey_.load(std::memory_order_relaxed);
        if (key >= 0 && t.note[key] >= 0)
        {
            setDisplayPlain(kLastDeg, (float)t.degree[key]);
            setDisplayPlain(kLastOct, (float)t.octave[key]);
            setDisplayPlain(kLastCents, t.pc[key] * t.periodSemis * 100.0f);
        }
        // roll: the newest column follows the notes live; older columns come from the history
        for (int v = 0; v < kNumTraces; ++v) roll_[kRollCols - 1][v] = rollValue(t, first + v, false);
        for (int c = 0; c < kRollCols; ++c)
        {
            setDisplay(kColX0 + c, (c + 0.5f) / kRollCols);
            for (int v = 0; v < kNumTraces; ++v) setDisplay(kCell0 + c * kNumTraces + v, roll_[c][v]);
        }
    }

    // Worker thread. y position of a roll marker for output channel c: the pitch class of the
    // sounding note, or of a note that started since the last step; 0 (parked) if none.
    float rollValue(const scala::RetuneTable& t, int c, bool consumeHit)
    {
        if (c < 0 || c >= 16) return 0.0f;
        int key = -1;
        if (dispOn_[c].load(std::memory_order_relaxed)) key = dispKey_[c].load(std::memory_order_relaxed);
        const int hit = consumeHit ? hitKey_[c].exchange(-1) : hitKey_[c].load(std::memory_order_relaxed);
        if (key < 0) key = hit;
        if (key < 0 || t.note[key] < 0) return 0.0f;
        const float w = dispWheel_.load(std::memory_order_relaxed);
        float pc = t.pc[key] + (w >= 0.0f ? w * t.up[key] : -w * t.down[key]) / t.periodSemis;
        pc -= std::floor(pc);
        return kRollPark + (1.0f - kRollPark) * pc;
    }

    // Worker thread, once per step: move every column one place to the left.
    void scrollRoll()
    {
        const scala::RetuneTable& t = tables_[published_.load()];
        const int first = getInt(kFirstCh) - 1;
        for (int v = 0; v < kNumTraces; ++v) roll_[kRollCols - 1][v] = rollValue(t, first + v, true);
        for (int c = 0; c < kRollCols - 1; ++c)
            for (int v = 0; v < kNumTraces; ++v) roll_[c][v] = roll_[c + 1][v];
        for (int v = 0; v < kNumTraces; ++v) roll_[kRollCols - 1][v] = rollValue(t, first + v, false);
    }
    void setDisplay(int i, float norm)
    {
        norm = std::max(0.0f, std::min(1.0f, norm));   // review SR-9: the stored value is clamped; compare like with like
        if (std::fabs(getNormalised(i) - norm) < 1e-6f) return;
        setNormalised(i, norm);
        if (!toNotify_[i]) { toNotify_[i] = true; ++notifyPending_; }
    }
    // Measured on the MPC One G2 (gestureSeq, 2026-12-06): each report costs the MPC's real-time audio thread about
    // 70 us, so a burst (a roll step changes up to 128 values) nearly empties its audio buffer (clicks). The reports
    // trickle out: every kDisplayMs at most kMaxNotify (about 600 per second), round robin (worker thread only).
    static constexpr int kMaxNotify = 6;
    bool toNotify_[kNumParams] = {};
    int notifyPending_ = 0, notifyCursor_ = 0;
    void notifyPass()
    {
        int sent = 0, i = notifyCursor_;
        for (int k = 0; k < kNumParams && sent < kMaxNotify && notifyPending_ > 0; ++k, i = (i + 1) % kNumParams)
            if (toNotify_[i]) { toNotify_[i] = false; --notifyPending_; notifyHostParameterChanged(i); ++sent; }
        notifyCursor_ = i;
    }
    void setDisplayPlain(int i, float plain) { setDisplay(i, param(i).toNormalised(plain)); }
    // a text changed but not the value: report it anyway (worker thread only)
    void textNotify(int i) { if (!toNotify_[i]) { toNotify_[i] = true; ++notifyPending_; } }

    // ----- 1.3: the SCALE / MAPPING lists (worker thread) -----
    void listParams(const char* tag, const char* name, int rows)
    {
        const std::string t = tag, n = name;
        for (int r = 0; r < rows; ++r)
            addParam(mpc::floatParam((t + "row" + std::to_string(r + 1)).c_str(), (n + " Row " + std::to_string(r + 1)).c_str(), 0.0f, 1.0f, 0.0f, "", 2));
        for (int r = 0; r < rows; ++r)
            addParam(mpc::choiceParam((t + "sel" + std::to_string(r + 1)).c_str(), (n + " Sel " + std::to_string(r + 1)).c_str(), {"Off", "On"}, 0));
        addParam(mpc::floatParam((t + "tx").c_str(), (n + " Touch X").c_str(), 0.0f, 1.0f, 0.0f, "", 4));
        addParam(mpc::floatParam((t + "ty").c_str(), (n + " Touch Y").c_str(), 0.0f, 1.0f, 0.0f, "", 4));
        for (int k = 0; k < flist::kBarPieces; ++k)
        {
            addParam(mpc::floatParam((t + "barx" + std::to_string(k)).c_str(), (n + " Bar X" + std::to_string(k)).c_str(), 0.0f, 1.0f, 0.0f, "", 4));
            addParam(mpc::floatParam((t + "bary" + std::to_string(k)).c_str(), (n + " Bar Y" + std::to_string(k)).c_str(), 0.0f, 1.0f, 0.0f, "", 4));
        }
    }
    // touches on the lists: a tap picks the entry (the knob moves to it), a drag scrolls
    void listPass()
    {
        if (!touchDirty_.exchange(false)) return;
        bool s1 = false, s2 = false;
        int ps, pm;
        {
            std::lock_guard<std::mutex> l(listMutex_);
            ps = scL_.touch(getNormalised(kScTX), getNormalised(kScTY), &s1);
            pm = mpL_.touch(getNormalised(kMpTX), getNormalised(kMpTY), &s2);
        }
        if (s1 || s2) listsDirty_ = true;
        // a pick always loads the file (also the entry the knob already shows, after a project with a missing file)
        if (ps >= 0) { { std::lock_guard<std::mutex> l(srcMutex_); appliedScale_ = -2; } setDisplayPlain(kScale, (float)(ps + 1)); dirty_.store(true); }
        if (pm >= 0) { { std::lock_guard<std::mutex> l(srcMutex_); appliedMap_ = -2; } setDisplayPlain(kMapping, (float)(pm + 1)); dirty_.store(true); }
    }
    // the rows, the lit rows and the bars
    void listShowPass()
    {
        if (repairDirty_.exchange(false)) listsDirty_ = true;
        if (!listsDirty_) return;
        listsDirty_ = false;
        int litS, litM;
        { std::lock_guard<std::mutex> l(srcMutex_); litS = scLit_; litM = mpLit_; }
        int ss, ms;
        float sbx[flist::kBarPieces], sby[flist::kBarPieces], mbx[flist::kBarPieces], mby[flist::kBarPieces];
        {
            std::lock_guard<std::mutex> l(listMutex_);
            if (showSc_ && litS >= 0) scL_.show(litS);
            if (showMp_ && litM >= 0) mpL_.show(litM);
            showSc_ = showMp_ = false;
            scL_.clampScroll(); mpL_.clampScroll();
            ss = scL_.scroll; ms = mpL_.scroll;
            scL_.bar(sbx, sby); mpL_.bar(mbx, mby);
        }
        if (ss != shownSc_) { shownSc_ = ss; for (int r = 0; r < kScRows; ++r) textNotify(kScRow0 + r); }
        if (ms != shownMp_) { shownMp_ = ms; for (int r = 0; r < kMpRows; ++r) textNotify(kMpRow0 + r); }
        for (int r = 0; r < kScRows; ++r) setDisplay(kScSel0 + r, ss + r == litS ? 1.0f : 0.0f);
        for (int r = 0; r < kMpRows; ++r) setDisplay(kMpSel0 + r, ms + r == litM ? 1.0f : 0.0f);
        for (int k = 0; k < flist::kBarPieces; ++k)
        {
            setDisplay(kScBar0 + 2 * k, sbx[k]); setDisplay(kScBar0 + 2 * k + 1, sby[k]);
            setDisplay(kMpBar0 + 2 * k, mbx[k]); setDisplay(kMpBar0 + 2 * k + 1, mby[k]);
        }
    }

    void deliver(const uint8_t* m)
    {
        alsa_.send(m);
#ifdef SCALA_RETUNER_TEST
        std::lock_guard<std::mutex> l(testMutex_);
        testLog_.push_back({m[0], m[1], m[2]});
#endif
    }

    // Reads files if the Scale/Mapping choice moved, parses, and publishes a new table.
    void rebuild()
    {
        scala::Scale scale;
        scala::Mapping map;
        bool useKbm = false;
        int newScale = -1, newMap = -1;
        {
            std::lock_guard<std::mutex> l(srcMutex_);
            if (stateSync_.exchange(false))   // a project's scale / mapping: knobs and lit rows follow the saved names
            {
                scLit_ = scales::find(scales_, scaleName_);
                mpLit_ = mapName_.empty() ? 0 : scales::find(maps_, mapName_);
                if (scLit_ >= 0) { setDisplayPlain(kScale, (float)(scLit_ + 1)); appliedScale_ = scLit_; }
                if (mpLit_ >= 0) { setDisplayPlain(kMapping, (float)(mpLit_ + 1)); appliedMap_ = mpLit_; }
                textNotify(kScName); textNotify(kMpName);
                listsDirty_ = showSc_ = showMp_ = true;
            }
            // the knobs are list entries 1-64; past the last entry they go back to the last one
            const int si = scales::entryOfStep(getInt(kScale), (int)scales_.size());
            const int mi = scales::entryOfStep(getInt(kMapping), (int)maps_.size());
            if (getInt(kScale) != si + 1) setDisplayPlain(kScale, (float)(si + 1));
            if (getInt(kMapping) != mi + 1) setDisplayPlain(kMapping, (float)(mi + 1));
            newScale = si != appliedScale_ ? si : -1;
            newMap = mi != appliedMap_ ? mi : -1;
        }
        // review SR-15: the files are read without srcMutex_ (the UI thread's formatValue does not wait for the card)
        std::string sText, mText;
        const bool sOk = newScale > 0 && mpc::readTextFile(scales_[(size_t)newScale].path, sText);
        const bool mOk = newMap > 0 && mpc::readTextFile(maps_[(size_t)newMap].path, mText);
        {
            std::lock_guard<std::mutex> l(srcMutex_);
            if (newScale >= 0)
            {
                appliedScale_ = newScale;
                if (sOk) { scaleName_ = scales_[(size_t)newScale].name; scaleText_.swap(sText); scLit_ = newScale; }
                else   // the built-in 12-EDO (also when a file cannot be read: then no row is lit)
                { scaleName_ = scales::builtin12Name(); scaleText_ = kBuiltin12; scLit_ = newScale == 0 ? 0 : -1; }
                textNotify(kScName);
                listsDirty_ = showSc_ = true;
            }
            if (newMap >= 0)
            {
                appliedMap_ = newMap;
                if (mOk) { mapName_ = maps_[(size_t)newMap].name; mapText_.swap(mText); mpLit_ = newMap; }
                else { mapName_.clear(); mapText_.clear(); mpLit_ = newMap == 0 ? 0 : -1; }
                textNotify(kMpName);
                listsDirty_ = showMp_ = true;
            }
            if (!scala::parseScl(scaleText_, scale)) scala::parseScl(kBuiltin12, scale);
            useKbm = !mapText_.empty() && scala::parseKbm(mapText_, map);
        }
        if (!useKbm) map = scala::linearMapping(getInt(kRoot), get(kRootTune));
        const auto curve = getInt(kCurve) == 1 ? scala::BendCurve::Opx4 : scala::BendCurve::Symmetric;

        // Write into a table the audio thread is not reading.
        const int pub = published_.load(), use = inUse_.load();
        int slot = 0;
        while (slot == pub || slot == use) ++slot;
        scala::buildTable(scale, map, getInt(kBendUp), getInt(kBendDown), curve, getInt(kInBend), tables_[slot]);
        published_.store(slot);
    }

    // file lists (constant after construction): the built-in entry first (1.3)
    std::vector<scales::Entry> scales_, maps_;
    // 1.3: the lists on the RETUNE page
    std::mutex listMutex_;                 // scL_, mpL_ (worker writes, the host reads the row texts)
    flist::List scL_, mpL_;
    int scLit_ = 0, mpLit_ = 0;            // the entries in use (srcMutex_), -1: a saved file that is not in the list
    bool listsDirty_ = true, showSc_ = true, showMp_ = true;   // worker only
    int shownSc_ = -1, shownMp_ = -1;      // worker only: the scroll the row texts were reported for
    std::atomic<bool> touchDirty_{false}, stateSync_{false}, repairDirty_{false};

    // tuning sources, shared by the worker and the UI thread (state save/load)
    std::mutex srcMutex_;
    std::string scaleName_, scaleText_, mapName_, mapText_;
    int appliedScale_ = -1, appliedMap_ = -1;

    // tables: written by the worker, read by the audio thread
    scala::RetuneTable tables_[3] = {};
    std::atomic<int> published_{0}, inUse_{0};
    std::atomic<bool> dirty_{false}, quit_{false};

    // audio-thread state
    Chan chans_[16];
    int keyChan_[128] = {};
    uint32_t clock_ = 0;
    float wheel_ = 0.0f;     // incoming bend wheel, -1..1
    bool sustain_ = false;

    // display state, written by the audio thread, read by the worker
    std::atomic<int>   dispKey_[16] = {};
    std::atomic<bool>  dispOn_[16] = {};
    std::atomic<float> dispWheel_{0.0f};
    std::atomic<int>   lastKey_{-1};
    std::atomic<int>   dispSize_{12};
    std::atomic<bool>  displayDirty_{true};
    std::atomic<int>   hitKey_[16];
    std::atomic<float> bpm_{120.0f};
    float roll_[kRollCols][kNumTraces] = {};   // worker thread only
    std::string gridIds_[scala::RetuneTable::kMaxGrid], gridNames_[scala::RetuneTable::kMaxGrid];
    std::string traceIds_[kNumTraces], traceNames_[kNumTraces];

    rt::MsgRing ring_;
    rt::Wakeup wake_, wakeMidi_;   // review SR-7: the worker and the MIDI thread
    alsa::Output alsa_;            // MIDI thread
    char clientName_[48] = {};
    std::thread worker_, midi_;
    islot::Slot slot_;                    // review SR-4: the instance number, given back after the destructor
    std::atomic<bool> resetReq_{false};   // review SR-14
    bool overflow_ = false;               // review SR-3 (audio thread)
public:
    int drops_ = 0;                       // review SR-3: overflows handled (audio thread; tests)
    std::atomic<int> rollSteps_{0};       // review SR-6 (tests)
private:

#ifdef SCALA_RETUNER_TEST
public:
    // Unit tests only: everything the worker delivered, and the current table.
    std::mutex testMutex_;
    std::vector<std::array<uint8_t, 3>> testLog_;
    const scala::RetuneTable& tableForTest() { return tables_[published_.load()]; }
#endif
};

thread_local bool ScalaRetuner::tlWorker_ = false;

MPC_PLUGIN_ENTRY(ScalaRetuner)
