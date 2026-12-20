// Unit tests for scalaCV (runs on the Mac/Linux build machine, with a fake paramBridge).
// Build + run: sh tests/run.sh (from the project folder)
#define SCALACV_TEST 1
#include "../src/ScalaCV.cpp"

#include <cstdio>
#include <mutex>
#include <vector>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// ---- fake paramBridge ---------------------------------------------------------------------------------------------
struct Set { int track, inst, id; float value; };
static std::mutex g_mx;
static std::vector<Set> g_sets;
static std::vector<std::string> g_types = {"drum", "cv", "plugin"};   // track 2 is a CV track
static std::atomic<bool> g_bridge{true};
static int g_failId = -1, g_failN = 0;          // review CV-3: this many set() calls to this id fail (queue full)
static std::atomic<int> g_slowInfoMs{0};       // review CV-2: track_info blocks this long

static int fSet(int t, int inst, int id, float v)
{
    std::lock_guard<std::mutex> l(g_mx);
    if (id == g_failId && g_failN > 0) { --g_failN; return 0; }
    g_sets.push_back({t, inst, id, v});
    return 1;
}
static int fGet(int, int, int, float*) { return -1; }
static int fCount() { std::lock_guard<std::mutex> l(g_mx); return (int)g_types.size(); }
static int fInfo(int t, char* type, int tl, char* plug, int pl)
{
    if (const int ms = g_slowInfoMs.load()) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    std::lock_guard<std::mutex> l(g_mx);
    if (t < 1 || t > (int)g_types.size()) return -1;
    std::snprintf(type, tl, "%s", g_types[t - 1].c_str());
    if (pl > 0) plug[0] = 0;
    return 0;
}
static PbApi g_api = [] { PbApi a{}; a.version = 3; a.set = fSet; a.get = fGet; a.track_count = fCount; a.track_info = fInfo; return a; }();
const PbApi* scvTestBridge() { return g_bridge ? &g_api : nullptr; }

static void settle() { std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
static std::vector<Set> take() { settle(); std::lock_guard<std::mutex> l(g_mx); auto v = g_sets; g_sets.clear(); return v; }
// the last value sent to CV Out n (1-based); -1 if none
static float lastTo(const std::vector<Set>& s, int out)
{
    float v = -1;
    for (auto& e : s) if (e.id == 1416 + out) v = e.value;
    return v;
}
static int countTo(const std::vector<Set>& s, int out) { int n = 0; for (auto& e : s) n += e.id == 1416 + out; return n; }

static void block(ScalaCV& p, std::vector<mpc::MidiEvent> ev = {})
{
    float l[64] = {}, r[64] = {};
    float* outs[2] = {l, r};
    mpc::ProcessContext ctx;
    ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = 64;
    ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
    p.process(ctx);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));   // let the sender take this block
}
static mpc::MidiEvent bend(int ch, int v)
{
    mpc::MidiEvent e; e.size = 3; e.data[0] = (uint8_t)(0xE0 | ch); v += 8192; e.data[1] = (uint8_t)(v & 127); e.data[2] = (uint8_t)(v >> 7);
    return e;
}
static bool near(float a, float b, float eps = 1e-5f) { return std::fabs(a - b) < eps; }

int main()
{
    using namespace scv;
    // ---- 1. maths ------------------------------------------------------------------------------------------------
    CHECK(noteName(0) == "C-2" && noteName(60) == "C3" && noteName(127) == "G8" && noteName(24) == "C0", "note names");
    CHECK(choiceName(0) == "OFF" && choiceName(1) == "V1 PITCH" && choiceName(2) == "V1 GATE" && choiceName(3) == "V1 VEL"
          && choiceName(12) == "V4 VEL", "choice names");
    CHECK(near(pitchValue(24, 0, 24, 24), 0.0f), "base note = 0 V");
    CHECK(near(pitchValue(36, 0, 24, 24), 0.2f), "one octave up = 1 V = 0.2");
    CHECK(near(pitchValue(60, 4096, 24, 24), (36 + 12) / 12.0f / 5.0f), "half bend at +-24 = +12 semitones");
    CHECK(near(pitchValue(60, -8192, 24, 24), 12 / 12.0f / 5.0f), "full bend down = -24 semitones");
    CHECK(pitchValue(12, 0, 24, 24) == 0.0f && pitchValue(127, 0, 24, 24) == 1.0f, "clip to 0..5 V");
    CHECK(near(pitchValue(25, 0, 24, 24) * 5.0f, 1.0f / 12.0f), "a semitone = 83.3 mV");
    CHECK(near(curve(kLin, 127), 1.0f) && near(curve(kExp, 127), 1.0f) && near(curve(kLog, 127), 1.0f), "vel 127 = 5 V");
    CHECK(near(curve(kExp, 0), 0.01f) && near(curve(kLog, 0), 0.0f), "curve ends");
    CHECK(curve(kLog, 64) > curve(kLin, 64) && curve(kExp, 64) < curve(kLin, 64), "log above, exp below lin");
    CHECK(near(curve(kLog, 1), 0.0f) && curve(kExp, 1) > 0.0103f && curve(kExp, 1) < 0.0105f, "velocity 1: log 0 V, exp ~0.05 V");

    // ---- 2. voices ---------------------------------------------------------------------------------------------
    {
        Voices v;
        v.noteOn(0, 60, 100);
        CHECK(v.out[0].note == 60 && v.out[0].gate && v.out[0].seq == 1, "mono note on");
        v.noteOn(3, 62, 90);   // another channel, legato
        CHECK(v.out[0].note == 62 && v.out[0].chan == 3 && v.out[0].seq == 2, "mono: last note wins, any channel");
        v.noteOff(3, 62);
        CHECK(v.out[0].note == 60 && v.out[0].gate && v.out[0].seq == 2 && v.out[0].vel == 100, "fall back to held note, no retrigger");
        v.noteOff(0, 60);
        CHECK(!v.out[0].gate && v.out[0].note == 60, "gate off, pitch holds");
        v.noteOn(0, 50, 10); v.noteOn(0, 51, 10); v.noteOff(0, 50);
        CHECK(v.out[0].note == 51 && v.out[0].gate, "release of a non-top note changes nothing");
        v.setMono(false);
        CHECK(!v.out[0].gate, "mode change: all gates off");
        v.noteOn(1, 70, 50); v.noteOn(5, 71, 50);
        CHECK(v.out[1].note == 70 && v.out[1].gate && !v.out[0].gate, "chan: channel 2 = voice 2");
        CHECK(v.out[3].note == -1, "chan: channel 6 ignored");
    }
    // ---- 3. gate rounds ----------------------------------------------------------------------------------------
    {
        Voices v; GateSend g; g.reset(v.out[0]);
        CHECK(g.round(v.out[0], 1) == 0, "idle low");
        v.noteOn(0, 60, 127);
        CHECK(g.round(v.out[0], 1) == 1 && g.round(v.out[0], 1) == 1, "note on: high");
        v.noteOn(0, 62, 127);
        CHECK(g.round(v.out[0], 1) == 0, "legato: retrigger low for one round");
        CHECK(g.round(v.out[0], 1) == 1, "then high");
        v.noteOff(0, 62); v.noteOff(0, 60);
        CHECK(g.round(v.out[0], 1) == 0, "off: low");
        v.noteOn(0, 64, 127); v.noteOff(0, 64);   // a note within one block
        CHECK(g.round(v.out[0], 1) == 1 && g.round(v.out[0], 1) == 0, "short note: one round high, then low");
        v.noteOn(0, 64, 127);
        g.round(v.out[0], 1);
        v.noteOn(0, 65, 127); v.noteOff(0, 65); v.noteOff(0, 64);   // retrigger and release in one block
        CHECK(g.round(v.out[0], 1) == 0 && g.round(v.out[0], 1) == 1 && g.round(v.out[0], 1) == 0, "retrigger pulse then low");
        v.noteOn(0, 64, 127); g.round(v.out[0], 1);
        v.noteOn(0, 65, 127);
        CHECK(g.round(v.out[0], 1) == 0, "retrigger low");
        v.allOff();
        CHECK(g.round(v.out[0], 1) == 0 && g.round(v.out[0], 1) == 0, "all notes off drops the pending pulse");
        v.noteOn(0, 66, 127); v.allOff(); v.noteOn(0, 67, 127);
        CHECK(g.round(v.out[0], 1) == 1, "a note after all notes off in the same block plays");
    }
    // ---- review CV-1: the first CV track at 35 (above the 32 of the CV Track list): found, and no endless readout writes
    {
        { std::lock_guard<std::mutex> l(g_mx); g_types.assign(40, "drum"); g_types[34] = "cv"; }
        ScalaCV p;
        settle();
        const int n0 = p.testPubs_.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const int n1 = p.testPubs_.load();
        CHECK(p.displayText(kFound) == "TRACK 35" && n1 - n0 <= 1, "CV-1: found %s, %d readout writes in 300 ms", p.displayText(kFound).c_str(), n1 - n0);
        { std::lock_guard<std::mutex> l(g_mx); g_types = {"drum", "cv", "plugin"}; }
    }
    // ---- 4. the plugin with the fake paramBridge ---------------------------------------------------------------
    {
        ScalaCV p;
        settle();
        CHECK(p.displayText(kFound) == "TRACK 2" && p.displayText(kStatus) == "OK", "found %s, status %s",
              p.displayText(kFound).c_str(), p.displayText(kStatus).c_str());
        CHECK(p.displayText(kBase) == "C1" && p.displayText(kBendRange) == "\xC2\xB1" "24", "defaults text");
        CHECK(p.getInt(kCv1) == 1 && p.getInt(kCv1 + 4) == 2 && p.getInt(kCv1 + 1) == 0, "default outputs");
        take();
        block(p, {mpc::MidiEvent::noteOn(0, 60, 100)});
        auto s = take();
        CHECK(s.size() && s[0].track == 2 && s[0].inst == PB_INST_PROG, "sends to track 2's program");
        CHECK(near(lastTo(s, 1), 24 / 12.0f / 5.0f) && near(lastTo(s, 5), 1.0f), "C3: 2 V, gate 5 V (%f %f)", lastTo(s, 1), lastTo(s, 5));
        CHECK(countTo(s, 2) == 0 && countTo(s, 8) == 0, "OFF outputs send nothing");
        block(p);
        CHECK(take().empty(), "nothing moved: nothing sent");
        block(p, {bend(0, 4096)});
        s = take();
        CHECK(near(lastTo(s, 1), 36 / 12.0f / 5.0f) && countTo(s, 5) == 0, "bend moves pitch only");
        block(p, {mpc::MidiEvent::noteOn(0, 62, 100)});
        s = take();
        CHECK(lastTo(s, 5) == 0.0f, "legato: gate low first (%f)", lastTo(s, 5));
        block(p);
        CHECK(lastTo(take(), 5) == 1.0f, "then high on the next block");
        block(p, {mpc::MidiEvent::noteOff(0, 62), mpc::MidiEvent::noteOff(0, 60)});
        CHECK(lastTo(take(), 5) == 0.0f, "gate off");

        p.set(kGateVel, kExp);
        block(p, {mpc::MidiEvent::noteOn(0, 60, 64)});
        CHECK(near(lastTo(take(), 5), curve(kExp, 64)), "gate scaled by velocity");
        p.set(kCv1 + 1, 3);   // CV 2 = V1 VEL
        block(p);
        CHECK(near(lastTo(take(), 2), curve(kExp, 64)), "velocity output follows the gate curve");
        p.set(kGateVel, kOff);
        block(p);
        s = take();
        CHECK(near(lastTo(s, 2), curve(kLin, 64)) && near(lastTo(s, 5), 1.0f), "gate vel off: velocity lin, gate 5 V");

        p.set(kCv1 + 2, 4);   // CV 3 = V2 PITCH
        block(p, {mpc::MidiEvent::noteOn(1, 70, 64)});
        CHECK(countTo(take(), 3) == 0, "mono: voice 2 sends nothing");
        p.set(kVoicesP, 1);   // CHAN
        block(p, {mpc::MidiEvent::noteOn(1, 70, 64)});
        s = take();
        CHECK(near(lastTo(s, 3), (70 - 36) / 12.0f / 5.0f), "chan: channel 2 drives voice 2 pitch");
        CHECK(lastTo(s, 5) != 1.0f, "mode change: voice 1's pending retrigger pulse is dropped (%f)", lastTo(s, 5));
        block(p);
        CHECK(lastTo(take(), 5) != 1.0f, "and its gate stays low");

        p.set(kListOpen, 3);
        p.set(kCv1 + 3, 5);   // pick in a list
        settle();
        CHECK(p.getInt(kListOpen) == 0, "a list pick closes the panel");

        p.set(kFound, 33);   // the host nudges parameter 0
        settle();
        CHECK(p.displayText(kFound) == "TRACK 2", "readout written back (%s)", p.displayText(kFound).c_str());

        p.set(kCvTrack, 3);   // a plugin track
        settle();
        CHECK(p.displayText(kFound) == "NONE" && p.displayText(kStatus) == "NO CV TRACK", "track 3 is not a CV track");
        take();
        block(p, {mpc::MidiEvent::noteOn(1, 72, 64)});
        CHECK(take().empty(), "no CV track: nothing sent");
        p.set(kCvTrack, 2);
        settle();
        s = take();
        CHECK(countTo(s, 1) == 1 && countTo(s, 3) == 1 && countTo(s, 5) == 1, "found again: every driven output sent afresh");
    }
    {
        g_bridge = false;
        ScalaCV p;
        settle();
        CHECK(p.displayText(kStatus) == "NO PARAMBRIDGE" && p.displayText(kFound) == "", "no paramBridge");
        g_bridge = true;
    }
    // ---- review 2026-12-19, group 1: CV-2, CV-3, CV-4, CV-5, CV-7, CV-9 -------------------------------------------
    {
        // CV-9: a voice is read as one note (note, velocity and channel of the same note-on)
        {
            Voices v;
            std::atomic<bool> stop{false};
            std::thread w([&] { int k = 0; while (!stop.load()) { const int n = (k++ & 1) ? 20 : 90; v.noteOn(0, n, n); } });
            int mixed = 0;
            for (int i = 0; i < 2000000; ++i) { const VoiceSnap s = v.out[0].snap(); if (s.note >= 0 && s.note != s.vel) ++mixed; }
            stop.store(true);
            w.join();
            CHECK(mixed == 0, "CV-9: %d mixed readings", mixed);
        }
        // CV-7: paramBridge that loads later is picked up at the next check
        {
            g_bridge = false;
            ScalaCV p;
            settle();
            CHECK(p.displayText(kStatus) == "NO PARAMBRIDGE", "CV-7: no paramBridge at first");
            g_bridge = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1200));
            CHECK(p.displayText(kStatus) == "OK" && p.displayText(kFound) == "TRACK 2", "CV-7: loaded at the next check (%s)", p.displayText(kStatus).c_str());
        }
        ScalaCV p;
        settle();
        take();
        // CV-4: pitch before gate, also when the gate is on the lower output (CV 1 = V1 GATE, CV 5 = V1 PITCH)
        p.set(kCv1, 2); p.set(kCv1 + 4, 1);
        settle(); take();
        block(p, {mpc::MidiEvent::noteOn(0, 60, 100)});
        auto s = take();
        int iPitch = -1, iGate = -1;
        for (int i = 0; i < (int)s.size(); ++i) { if (s[i].id == 1416 + 5 && iPitch < 0) iPitch = i; if (s[i].id == 1416 + 1 && iGate < 0) iGate = i; }
        CHECK(iPitch >= 0 && iGate > iPitch, "CV-4: pitch (%d) queued before gate (%d)", iPitch, iGate);
        p.set(kCv1, 1); p.set(kCv1 + 4, 2);   // back: CV 1 pitch, CV 5 gate
        settle(); take();

        // CV-5: no sender wakes from blocks without notes when no gate step waits
        block(p);
        const int posts = p.testPosts_.load();
        for (int k = 0; k < 5; ++k) block(p);
        CHECK(p.testPosts_.load() == posts, "CV-5: %d wakes from 5 quiet blocks", p.testPosts_.load() - posts);
        block(p, {mpc::MidiEvent::noteOff(0, 60)});
        CHECK(p.testPosts_.load() == posts + 1, "CV-5: a note wakes the sender");
        take();

        // CV-3 (b): a retrigger low that did not go out is sent again, then the high
        block(p, {mpc::MidiEvent::noteOn(0, 60, 100)});
        take();
        { std::lock_guard<std::mutex> l(g_mx); g_failId = 1416 + 5; g_failN = 1; }
        block(p, {mpc::MidiEvent::noteOn(0, 62, 100)});   // legato: low for one block
        CHECK(countTo(take(), 5) == 0, "CV-3: the low did not go out");
        block(p);
        s = take();
        CHECK(countTo(s, 5) == 1 && lastTo(s, 5) == 0.0f, "CV-3: the low is sent again (%d, %f)", countTo(s, 5), lastTo(s, 5));
        block(p);
        CHECK(lastTo(take(), 5) == 1.0f, "CV-3: then the high");
        // CV-3 (c): an output that gets its source back sends afresh
        p.set(kCv1 + 1, 3);   // CV 2 = V1 VEL
        block(p); take();
        p.set(kCv1 + 1, 0); block(p);
        p.set(kCv1 + 1, 3); block(p);
        CHECK(countTo(take(), 2) == 1, "CV-3: a new source sends its value again");

        // CV-5 follow-up: a held gate follows a Gate -> Vel change without an audio block
        p.set(kGateVel, kExp);
        block(p, {mpc::MidiEvent::noteOn(0, 61, 64)});
        block(p, {bend(5, 0)});   // a MIDI event: the sender takes this block
        take();
        p.set(kGateVel, kOff);    // no block after this
        settle();
        CHECK(lastTo(take(), 5) == 1.0f, "CV-5: the held gate goes to 5 V when Gate -> Vel is OFF");
        block(p, {mpc::MidiEvent::noteOff(0, 61)});
        take();

        // CV-2: a slow track check does not hold the CV values back
        g_slowInfoMs = 400;
        p.set(kCvTrack, 0);   // AUTO: a new check (tracks 1 and 2: 800 ms on the checker thread)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        block(p, {mpc::MidiEvent::noteOn(0, 64, 100)});
        s = take();
        CHECK(countTo(s, 1) >= 1, "CV-2: values go out during a slow check (%d)", countTo(s, 1));
        g_slowInfoMs = 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(900));
        CHECK(p.displayText(kFound) == "TRACK 2", "CV-2: AUTO finds track 2");
        take();
    }
    // CV-3 (a): closing the plugin sets the gates it drives to 0
    {
        ScalaCV* p = new ScalaCV;
        settle();
        block(*p, {mpc::MidiEvent::noteOn(0, 60, 100)});
        CHECK(lastTo(take(), 5) == 1.0f, "CV-3: gate high");
        delete p;
        CHECK(lastTo(take(), 5) == 0.0f, "CV-3: closing sets the gate to 0");
    }
    std::printf(g_fail ? "FAILED (%d)\n" : "PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
