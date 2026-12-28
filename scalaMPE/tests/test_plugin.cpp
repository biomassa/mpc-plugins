// Unit tests for scalaMPE (runs on the Mac/Linux build machine, no ALSA, no paramBridge: a fake API).
// Build + run: sh tests/run.sh
#define SCALAMPE_TEST 1
#include "../../common/tests/cv_list_test.h"
#include "../src/ScalaMPE.cpp"
#include "../../common/tests/mpc_qlink.h"
#include "../../common/tests/fake_inserts.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <cstdlib>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

using Msg = std::array<uint8_t, 3>;

static void waitMidi() { std::this_thread::sleep_for(std::chrono::milliseconds(40)); }

static std::vector<Msg> takeLog(ScalaMPE& p)
{
    waitMidi();
    std::lock_guard<std::mutex> l(p.testMutex_);
    auto v = p.testLog_;
    p.testLog_.clear();
    return v;
}

// the 0.1.0 tests use the track input (0.2.0 default: Direct)
static void trackInput(ScalaMPE& p) { p.setNormalised(ScalaMPE::kTestInput, 1.0f); }

static void run(ScalaMPE& p, std::vector<mpc::MidiEvent> ev)
{
    float l[64] = {}, r[64] = {};
    float* outs[2] = {l, r};
    mpc::ProcessContext ctx;
    ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = 64;
    ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
    p.process(ctx);
}

static mpc::MidiEvent ev3(int status, int ch, int a, int b) { mpc::MidiEvent e; e.size = 3; e.data[0] = (uint8_t)(status | ch); e.data[1] = (uint8_t)a; e.data[2] = (uint8_t)b; return e; }
static mpc::MidiEvent on(int ch, int key, int vel = 100) { return ev3(0x90, ch, key, vel); }
// MPEtoOneTrk off: one track for each voice, as most of these tests expect. It is on in a new plugin (part 4b)
static void perVoice(ScalaMPE& p) { p.setNormalised(ScalaMPE::kTestOneTrk, 0.0f); }
static mpc::MidiEvent off(int ch, int key) { return ev3(0x80, ch, key, 64); }
static mpc::MidiEvent bend(int ch, int v) { const int x = v + 8192; return ev3(0xE0, ch, x & 0x7F, x >> 7); }
static mpc::MidiEvent cc(int ch, int n, int v) { return ev3(0xB0, ch, n, v); }
static mpc::MidiEvent at(int ch, int v) { mpc::MidiEvent e; e.size = 2; e.data[0] = (uint8_t)(0xD0 | ch); e.data[1] = (uint8_t)v; return e; }

static int bendOfMsg(const Msg& m) { return (m[1] | (m[2] << 7)) - 8192; }
static std::vector<Msg> onChannel(const std::vector<Msg>& v, int ch) { std::vector<Msg> o; for (auto& m : v) if ((m[0] & 15) == ch) o.push_back(m); return o; }

// a fake paramBridge: records set() calls, plugin tracks with 8 parameters
static std::vector<std::array<float, 3>> g_sets;
static int f_set(int t, int, int id, float v) { g_sets.push_back({(float)t, (float)id, v}); return 1; }
static int f_get(int, int, int, float* v) { *v = 0; return 0; }
static int f_count() { return 8; }
static bool g_builtin = false;   // the voice tracks hold a built-in synth (no parameter names)
static int f_info(int t, char* ty, int tl, char* pn, int pl)
{
    std::snprintf(ty, (size_t)tl, "plugin");
    if (g_builtin) std::snprintf(pn, (size_t)pl, "TubeSynth"); else std::snprintf(pn, (size_t)pl, "Synth%d", t);
    return 0;
}
static int f_ppc(int) { return g_builtin ? -1 : 8; }
static int f_ppn(int t, int k, char* o, int l) { if (g_builtin) { if (l > 0) o[0] = 0; return -1; } if (t == 7) std::snprintf(o, (size_t)l, "Q%d", k); else std::snprintf(o, (size_t)l, "P%d", k); return 0; }
static int f_ptc() { return 0; }
static int f_pte(int, int*, const char**, int*, int*) { return -1; }
static int f_disp(int, int, int, float v, char* o, int l) { std::snprintf(o, (size_t)l, "%.2f", v); return 0; }
static int f_wb() { return 0; }
static std::vector<std::array<int, 3>> g_moves;   // LEARN: moves the fake watch reports (track, inst, id)
static int f_wp(int* t, int* in, int* id, float* v)
{
    if (g_moves.empty()) return 0;
    *t = g_moves[0][0]; *in = g_moves[0][1]; *id = g_moves[0][2]; *v = 0.5f;
    g_moves.erase(g_moves.begin());
    return 1;
}
static void f_we() {}
static int f_pn(int, char* o, int l, int*, int*) { std::snprintf(o, (size_t)l, "x"); return 0; }
static const PbApi g_fake = {3, f_set, f_get, f_count, f_info, f_ppc, f_ppn, f_ptc, f_pte, f_disp, f_wb, f_wp, f_we, f_pn};
// API 6 (user 2026-12-16): drum voice tracks, the pad table + a program parameter, two layer families (as percSeq's fake)
static std::vector<std::array<int, 3>> g_sets6;   // track, inst, id
static int g_fail6Id = -1, g_fail6Left = 0;   // review MPE-6: this layer id fails g_fail6Left times (queue full)
static int f6_set(int t, int in, int id, float) { if (id == g_fail6Id && g_fail6Left > 0) { --g_fail6Left; return 0; } g_sets6.push_back({t, in, id}); return 1; }
static int f6_info(int, char* ty, int tl, char* pn, int pl) { std::snprintf(ty, (size_t)tl, "drum"); if (pl > 0) pn[0] = 0; return 0; }
static int f6_ppc(int) { return -1; }
static int f6_ptc() { return 4; }
static int f6_pte(int i, int* id, const char** nm, int* lo, int* hi)
{
    static const int ids[4] = {513, 514, 518, 700};
    static const char* nms[4] = {"Tuning", "Filter Cutoff", "Level", "Master"};
    if (i < 0 || i > 3) return -1;
    if (id) *id = ids[i];
    if (nm) *nm = nms[i];
    if (lo) *lo = 0;
    if (hi) *hi = 100;
    return 0;
}
static int f6_pn(int id, char* o, int n, int*, int*)
{
    static const int lv[8] = {1039, 1047, 1055, 1063, 2001, 2002, 2003, 2004};
    for (int k = 0; k < 8; ++k) if (id == lv[k]) { std::snprintf(o, (size_t)n, "Layer %d Level", k + 1); return 0; }
    if (id >= 3001 && id <= 3008) { std::snprintf(o, (size_t)n, "Layer %d Play Offset", id - 3000); return 0; }
    const char* nm = id == 513 ? "Tuning" : id == 514 ? "Filter Cutoff" : id == 518 ? "Level" : id == 700 ? "Master" : id == 1096 ? "Velocity to Start" : nullptr;
    if (!nm) return -1;
    std::snprintf(o, (size_t)n, "%s", nm);
    return 0;
}
static int f6_flags(int id)
{
    if (id == 513 || id == 514 || id == 518 || id == 1096) return PB_PF_LISTED | PB_PF_INSTRUMENT;
    if (id == 700) return PB_PF_LISTED;
    char nm[64];
    if (f6_pn(id, nm, sizeof nm, nullptr, nullptr) == 0 && std::strncmp(nm, "Layer ", 6) == 0) return PB_PF_INSTRUMENT | PB_PF_LAYER;
    return -1;
}
static int f6_auto(int, int) { return 1; }
static int f6_tget(double* b) { *b = 120.0; return 0; }
static int f6_tset(float) { return 1; }
static int f6_seq() { return 0; }
static int f6_stempo(int, float* b) { *b = 120.0f; return 0; }
static const PbApi g_fake6 = {6, f6_set, f_get, f_count, f6_info, f6_ppc, f_ppn, f6_ptc, f6_pte, f_disp, f_wb, f_wp, f_we, f6_pn, f6_auto,
                              f6_tget, f6_tset, f6_seq, f6_stempo, f6_flags};
// API 9 (2026-12-20): the same registry with paramBridge's safe-list bits: Master is a drum program id; f9TuningSafe = false
// takes Tuning off the pad list
static bool f9TuningSafe = true;
static int f9_flags(int id)
{
    const int f = f6_flags(id);
    if (f < 0) return f;
    if (id == 700) return f | PB_PF_PROG_DRUM_OK;
    if (id == 513 && !f9TuningSafe) return f;
    return (f & PB_PF_INSTRUMENT) ? f | PB_PF_PAD_OK | PB_PF_KEYGROUP_OK : f;
}

// touch the pad of a list: press at row r (from the top), then lift (MPC resets X, then Y)
static void tap(ScalaMPE& p, int tx, int rows, int r, int& tick)
{
    const float ph = flist::padHeight(rows);
    const float y = 1.0f - (r * flist::kPitch + 20.0f) / ph;
    p.setNormalised(tx, 0.5f); p.setNormalised(tx + 1, y); p.ctlTick(++tick);
    p.setNormalised(tx, 0.0f); p.ctlTick(++tick);
    p.setNormalised(tx + 1, 0.0f); p.ctlTick(++tick);
}

int main()
{
    const std::string scales = std::string(std::getenv("SCALES_DIR") ? std::getenv("SCALES_DIR") : "");
    setenv("MPC_SCALES_DIR", scales.c_str(), 1);

    // --- 1. slide maths (22edo, linear on 60) -----------------------------------------------------------------
    {
        std::string text; scala::Scale s;
        CHECK(mpc::readTextFile(scales + "/22edo.scl", text) && scala::parseScl(text, s), "22edo parse");
        MpeTable t;
        buildMpeTable(s, scala::linearMapping(60, 0), 24, 24, scala::BendCurve::Symmetric, t);
        const double step = 1200.0 / 22 / 100.0;   // semitones per pad
        CHECK(std::fabs(slidePitch(t, 60, 0) - 60) < 1e-4, "pad 60 = 60");
        CHECK(std::fabs(slidePitch(t, 60, 1) - (60 + step)) < 1e-4, "one pad up = one step: %f", slidePitch(t, 60, 1));
        CHECK(std::fabs(slidePitch(t, 60, 0.5f) - (60 + step / 2)) < 1e-4, "half pad");
        CHECK(std::fabs(slidePitch(t, 60, -3) - (60 - 3 * step)) < 1e-4, "three pads down");
        // a slide lands on the pitch of the pad it ends on
        for (int k = 50; k < 80; ++k)
            for (int d = -5; d <= 5; ++d)
                CHECK(std::fabs(slidePitch(t, k, (float)d) - t.pitch[k + d + MpeTable::kExt]) < 1e-4, "land %d %+d", k, d);
        // bend value: struck key 61 (60 + 1 step, note 61 -> resid), slide 2 pads up
        const int note = t.note[61];
        const int b = bendOf(t, 61, note, 2.0f);
        const double want = (60 + 3 * step - note) * 8192.0 / 24;
        CHECK(std::abs(b - (int)std::lround(want)) <= 1, "bend %d want %.1f", b, want);
    }
    // --- 2. clamp: ji_7 (large steps), 24 pads up exceeds +24 semitones ------------------------------------------
    {
        std::string text; scala::Scale s;
        CHECK(mpc::readTextFile(scales + "/ji_7.scl", text) && scala::parseScl(text, s), "ji_7 parse");
        MpeTable t;
        buildMpeTable(s, scala::linearMapping(60, 0), 24, 24, scala::BendCurve::Symmetric, t);
        CHECK(slidePitch(t, 60, 24) - 60 > 24, "ji_7: 24 pads > 24 semitones (%f)", slidePitch(t, 60, 24) - 60);
        CHECK(bendOf(t, 60, t.note[60], 24) == 8191, "clamped up: %d", bendOf(t, 60, t.note[60], 24));
        CHECK(bendOf(t, 60, t.note[60], -24) == -8192, "clamped down: %d", bendOf(t, 60, t.note[60], -24));
        // OPx-4 curve: up is value / 8064
        buildMpeTable(s, scala::linearMapping(60, 0), 24, 24, scala::BendCurve::Opx4, t);
        CHECK(std::abs(bendOf(t, 60, 60, 0.0f)) == 0, "no slide, no bend");
    }

    // --- 3. plugin: voices, order, stealing, expression --------------------------------------------------------
    {
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.ctlTick(++tick);
        takeLog(p);
        // the LinnStrument sends bend, CC 74, pressure before the note-on (the MPC keeps the order)
        run(p, {bend(4, 0), cc(4, 74, 90), at(4, 0)});
        run(p, {on(4, 62, 100)});
        auto log = takeLog(p);
        CHECK(log.size() == 4, "note-on sends 4 messages, got %zu", log.size());
        if (log.size() == 4)
        {
            CHECK(log[0][0] == 0xE0 && bendOfMsg(log[0]) == 0, "bend first, centred (12-edo): %02x %d", log[0][0], bendOfMsg(log[0]));
            CHECK(log[1][0] == 0xB0 && log[1][1] == 74 && log[1][2] == 90, "CC 74 held back: %02x %d %d", log[1][0], log[1][1], log[1][2]);
            CHECK(log[2][0] == 0xD0 && log[2][1] == 0, "pressure");
            CHECK(log[3][0] == 0x90 && log[3][1] == 62 && log[3][2] == 100, "note-on on voice 1 (ch 1)");
        }
        // a slide of one pad (bend 8191/24) on 12-edo = one semitone
        run(p, {bend(4, (int)std::lround(8191.0 / 24))});
        log = takeLog(p);
        CHECK(log.size() == 1 && log[0][0] == 0xE0 && std::abs(bendOfMsg(log[0]) - 341) <= 1, "one pad = +1 semitone = 341");
        // expression on the note's channel goes to its voice
        run(p, {at(4, 77), cc(4, 74, 10)});
        log = takeLog(p);
        CHECK(log.size() == 2 && log[0][0] == 0xD0 && log[0][1] == 77 && log[1][0] == 0xB0 && log[1][2] == 10, "Z and Y forwarded");
        // a second and third note: voices 2 and 3 (free voices idle longest: never used = 0)
        run(p, {on(5, 64)}); run(p, {on(6, 67)});
        log = takeLog(p);
        int ons[3] = {0, 0, 0};
        for (auto& m : log) if ((m[0] & 0xF0) == 0x90) { const int c = m[0] & 15; if (c < 3) ++ons[c]; }
        CHECK(ons[1] == 1 && ons[2] == 1, "notes on voices 2 and 3");
        // a 4th note with 3 voices: the oldest (voice 1) is stolen
        run(p, {on(7, 69)});
        log = takeLog(p);
        CHECK(log.size() >= 2 && log[0][0] == 0x80 && log[0][1] == 62, "steal: note-off of voice 1 first (note %d)", log.empty() ? -1 : log[0][1]);
        CHECK(!log.empty() && log.back()[0] == 0x90 && log.back()[1] == 69, "then the new note on voice 1");
        // the stolen note's channel is unlinked: its expression goes nowhere
        run(p, {at(4, 55)});
        CHECK(takeLog(p).empty(), "stolen channel unlinked");
        // release voice 2, then voice 3; a new note takes voice 2 (idle longest)
        run(p, {off(5, 64)}); run(p, {off(6, 67)});
        takeLog(p);
        run(p, {on(8, 60)});
        log = takeLog(p);
        CHECK(!log.empty() && log.back()[0] == 0x91, "idle longest: voice 2 (%02x)", log.empty() ? 0 : log.back()[0]);
        // faders go to every voice channel
        // review GS-1 / MPE-1: fader 6 (CC 6 on channel 1) reaches the voices (it was taken as NRPN data)
        run(p, {cc(0, 6, 77)});
        log = takeLog(p);
        CHECK(log.size() == 3 && log[0][1] == 6 && log[0][2] == 77, "fader 6 to the voices (%d messages)", (int)log.size());
        run(p, {cc(0, 3, 99)});
        log = takeLog(p);
        CHECK(log.size() == 3 && onChannel(log, 0).size() == 1 && onChannel(log, 2).size() == 1 && log[0][1] == 3 && log[0][2] == 99, "fader to 3 channels");
        // F3 CC = 22: fader 3 goes out as CC 22; Off: no MIDI
        p.setNormalised(ScalaMPE::kTestOutCC0 + 2, p.param(ScalaMPE::kTestOutCC0 + 2).toNormalised(22));
        run(p, {cc(0, 3, 50)});
        log = takeLog(p);
        CHECK(log.size() == 3 && log[0][1] == 22 && log[0][2] == 50, "fader 3 remapped to CC 22");
        CHECK(p.testText(ScalaMPE::kTestOutCC0 + 2) == "22", "value text '%s'", p.testText(ScalaMPE::kTestOutCC0 + 2).c_str());
        p.setNormalised(ScalaMPE::kTestOutCC0 + 2, p.param(ScalaMPE::kTestOutCC0 + 2).toNormalised(-1));
        run(p, {cc(0, 3, 51)});
        CHECK(takeLog(p).empty(), "fader 3 Off: no MIDI");
        CHECK(p.testText(ScalaMPE::kTestOutCC0 + 2) == "Off", "Off text");
        CHECK(p.testText(ScalaMPE::kTestOutCC0) == "1", "F1 CC default 1");
        // CC 74 on channel 1 is not a fader and not forwarded
        run(p, {cc(0, 74, 5)});
        CHECK(takeLog(p).empty(), "ch 1 CC 74 ignored");
        // all notes off
        run(p, {cc(0, 123, 0)});
        log = takeLog(p);
        int offs = 0;
        for (auto& m : log) if ((m[0] & 0xF0) == 0x80) ++offs;
        CHECK(offs == 2, "all notes off releases the 2 held voices (%d)", offs);
        // Voices 1: mono, last note wins
        p.setNormalised(ScalaMPE::kTestVoices, p.param(ScalaMPE::kTestVoices).toNormalised(1));
        run(p, {on(2, 60)}); run(p, {on(3, 62)});
        log = takeLog(p);
        CHECK(log.size() >= 2 && log[log.size() - 2][0] == 0x80 && log.back()[0] == 0x90 && log.back()[1] == 62, "mono: last note");
        run(p, {cc(0, 123, 0)});
        takeLog(p);
    }

    // --- 4b. MPEtoOneTrk (on in a new plugin): all voices play one instrument on First Track; the targets go there alone ---
    {
        ScalaMPE p;
        trackInput(p);
        int tick = 0;
        CHECK(p.getNormalised(ScalaMPE::kTestOneTrk) > 0.5f, "on in a new plugin");
        p.setNormalised(ScalaMPE::kTestSmooth, 0.0f);
        p.testSetBridge(&g_fake);
        p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestStatus) == "All voices on track 2", "status '%s'", p.testText(ScalaMPE::kTestStatus).c_str());
        p.testAssign(4, PB_INST_PLUG, PB_PLUG_ID_BASE + 2, "P2");       // Z1
        p.testAssign(6 + 2, PB_INST_PLUG, PB_PLUG_ID_BASE + 5, "P5");   // F2.1
        p.ctlTick(++tick);
        auto writes = [&](int par) { p.ctlTick(++tick); std::vector<float> w; for (auto& x : g_sets) if ((int)x[1] == PB_PLUG_ID_BASE + par) { CHECK((int)x[0] == 2, "only First Track gets it, not track %d", (int)x[0]); w.push_back(x[2]); } g_sets.clear(); return w; };
        auto isOne = [](const std::vector<float>& w, float v) { return w.size() == 1 && std::fabs(w[0] - v) < 1e-4; };
        g_sets.clear();
        run(p, {cc(0, 2, 127)});
        CHECK(isOne(writes(5), 1.0f), "a fader: one write");
        run(p, {on(2, 60)}); run(p, {at(2, 100)});
        CHECK(isOne(writes(2), 100 / 127.0f), "the first finger moves it");
        run(p, {on(3, 64)}); run(p, {at(3, 20)});
        CHECK(isOne(writes(2), 20 / 127.0f), "the newer finger takes it");
        run(p, {at(2, 110)});
        CHECK(writes(2).empty(), "the older one does not move it now");
        run(p, {off(3, 64)}); run(p, {at(2, 90)});
        CHECK(writes(2).empty(), "the newest let go: it stays");
        run(p, {at(4, 50), on(4, 67)});
        CHECK(isOne(writes(2), 50 / 127.0f), "the next note takes it");
        perVoice(p);
        p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestStatus) == "Voices on tracks 2-4", "off: status '%s'", p.testText(ScalaMPE::kTestStatus).c_str());
        g_sets.clear();
        run(p, {cc(0, 2, 0)});
        p.ctlTick(++tick);
        CHECK(g_sets.size() == 3, "off: a fader goes to the three voice tracks, got %zu", g_sets.size());
        run(p, {cc(0, 123, 0)});
    }

    // --- 4. paramBridge: Z1 -> parameter 2 of each voice track, at most one write per tick ------------------------
    {
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&g_fake);
        p.ctlTick(++tick);
        p.testAssign(4, PB_INST_PLUG, PB_PLUG_ID_BASE + 2, "P2");
        p.ctlTick(++tick);
        g_sets.clear();
        p.ctlTick(++tick);
        CHECK(g_sets.empty(), "no write before the source sent anything");
        run(p, {on(2, 60)});
        for (int k = 1; k <= 5; ++k) run(p, {at(2, k * 20)});   // 5 pressure values within one tick
        p.ctlTick(++tick);
        CHECK(g_sets.size() == 1, "one write per tick per target, got %zu", g_sets.size());
        if (!g_sets.empty())
        {
            CHECK((int)g_sets[0][0] == 2 && (int)g_sets[0][1] == PB_PLUG_ID_BASE + 2, "track 2 (First Track), id");
            CHECK(std::fabs(g_sets[0][2] - 100 / 127.0f) < 1e-5, "last value %.4f", g_sets[0][2]);
        }
        g_sets.clear();
        p.ctlTick(++tick);
        CHECK(g_sets.empty(), "unchanged: no write");
        // Smooth 40 ms: a jump glides in 4 writes, one per tick
        p.setNormalised(ScalaMPE::kTestSmooth, p.param(ScalaMPE::kTestSmooth).toNormalised(40));
        run(p, {at(2, 0)});
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);
        g_sets.clear();
        run(p, {at(2, 127)});
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);
        CHECK(g_sets.size() == 4, "glide in 4 writes, got %zu", g_sets.size());
        if (g_sets.size() == 4)
            CHECK(std::fabs(g_sets[0][2] - 0.25f) < 1e-4 && std::fabs(g_sets[1][2] - 0.5f) < 1e-4 && g_sets[3][2] == 1.0f,
                  "glide values %.3f %.3f %.3f %.3f", g_sets[0][2], g_sets[1][2], g_sets[2][2], g_sets[3][2]);
        CHECK(p.testText(ScalaMPE::kTestSmooth) == "40 ms", "Smooth text '%s'", p.testText(ScalaMPE::kTestSmooth).c_str());
        p.setNormalised(ScalaMPE::kTestSmooth, 0.0f);
        CHECK(p.testText(ScalaMPE::kTestSmooth) == "Off", "Smooth Off text");
        run(p, {at(2, 100)});
        p.ctlTick(++tick);
        g_sets.clear();
        // Min / Max: 200..600
        p.setNormalised(ScalaMPE::kTestMin0 + 4, 0.2f); p.setNormalised(ScalaMPE::kTestMax0 + 4, 0.6f);
        run(p, {at(2, 127)});
        p.ctlTick(++tick);
        CHECK(g_sets.size() == 1 && std::fabs(g_sets[0][2] - 0.6f) < 1e-4, "Max 600 at full pressure");
        // a second voice writes to track 3
        g_sets.clear();
        run(p, {on(3, 64)});
        p.ctlTick(++tick);
        bool t3 = false;
        for (auto& s : g_sets) if ((int)s[0] == 3) t3 = true;
        CHECK(t3, "voice 2 -> track 3");
        // faders: F2.1 on all voice tracks
        p.testAssign(6 + 2, PB_INST_PLUG, PB_PLUG_ID_BASE + 5, "P5");
        p.ctlTick(++tick);
        g_sets.clear();
        run(p, {cc(0, 2, 127)});
        p.ctlTick(++tick);
        int n5 = 0;
        for (auto& s : g_sets) if ((int)s[1] == PB_PLUG_ID_BASE + 5 && s[2] == 1.0f) ++n5;
        CHECK(n5 == 3, "fader 2 on the 3 voice tracks (%d)", n5);
        // the status line names the voice tracks
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);
        const std::string st = p.testText(ScalaMPE::kTestStatus);
        CHECK(st == "Voices on tracks 2-4", "status '%s'", st.c_str());
        const std::string st2 = p.testText(ScalaMPE::kTestStatus2);
        CHECK(st2 == "Synth2, Synth3, Synth4", "status 2 '%s'", st2.c_str());
        run(p, {cc(0, 123, 0)});
    }

    // --- 5. the SCALE list: a tap picks a scale; state round trip ------------------------------------------------
    {
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        for (int k = 0; k < 3; ++k) p.ctlTick(++tick);
        // 0.3.0: the built-in 12-EDO first, then the shared folder (sorted) without its 12-edo.scl: 22edo, 31-edo, ji_7
        CHECK(p.testText(ScalaMPE::kTestScRow0) == "12-EDO", "row 1 '%s'", p.testText(ScalaMPE::kTestScRow0).c_str());
        CHECK(p.getInt(ScalaMPE::kTestScSel0) == 1, "12-EDO picked at start");
        tap(p, ScalaMPE::kTestScTX, 7, 1, tick);   // row 2 = 22edo
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestScSel0 + 1) == 1 && p.getInt(ScalaMPE::kTestScSel0) == 0, "22edo picked");
        const MpeTable& t = p.tableForTest();
        CHECK(std::fabs(t.pitch[61 + MpeTable::kExt] - (60 + 1200.0 / 22 / 100)) < 1e-3, "table is 22edo");
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        ScalaMPE q; perVoice(q);
        trackInput(q);
        q.loadExtraState(st.data(), st.size());
        for (int k = 0; k < 3; ++k) q.ctlTick(++tick);
        CHECK(std::fabs(q.tableForTest().pitch[61 + MpeTable::kExt] - (60 + 1200.0 / 22 / 100)) < 1e-3, "state keeps 22edo");
        CHECK(q.getInt(ScalaMPE::kTestScSel0 + 1) == 1, "loaded: 22edo picked in the list");
        CHECK(q.getInt(8) == 2 && q.testText(ScalaMPE::kTestScName) == "22edo", "loaded: the Scale knob follows (%d %s)", q.getInt(8), q.testText(ScalaMPE::kTestScName).c_str());
        // 0.3.0: the Scale knob is the list entry 1-64; past the last entry it goes back to the last one
        q.set(8, 30.0f);
        for (int k = 0; k < 3; ++k) q.ctlTick(++tick);
        CHECK(q.getInt(8) == 4 && q.testText(ScalaMPE::kTestScName) == "ji_7" && q.getInt(ScalaMPE::kTestScSel0 + 3) == 1,
              "knob past the end: ji_7 (%d %s)", q.getInt(8), q.testText(ScalaMPE::kTestScName).c_str());
        q.set(8, 20.0f);   // again past the end, while ji_7 is already in use: the knob still goes back to 4
        for (int k = 0; k < 3; ++k) q.ctlTick(++tick);
        CHECK(q.getInt(8) == 4, "knob past the end again: back to 4 (%d)", q.getInt(8));
        q.set(9, 2.0f);   // Mapping entry 2: 31edo
        for (int k = 0; k < 3; ++k) q.ctlTick(++tick);
        CHECK(q.testText(ScalaMPE::kTestMpName) == "31edo" && q.getInt(ScalaMPE::kTestMpSel0 + 1) == 1, "Mapping knob 2: 31edo (%s)", q.testText(ScalaMPE::kTestMpName).c_str());
        // a project's scale that is not in the folder: the name and the tuning stay, no row lit, the knob stays
        std::vector<uint8_t> s2;
        p.saveExtraState(s2);
        for (size_t i = 0; i + 5 <= s2.size(); ++i)
            if (std::memcmp(s2.data() + i, "22edo", 5) == 0) { std::memcpy(s2.data() + i, "gone1", 5); break; }
        ScalaMPE g; perVoice(g);
        trackInput(g);
        g.set(8, 2.0f);   // as the framework: the parameters (here the knob, entry 2 = 22edo) come back before the extra state
        g.loadExtraState(s2.data(), s2.size());
        for (int k = 0; k < 3; ++k) g.ctlTick(++tick);
        bool lit = false;
        for (int r = 0; r < 7; ++r) lit |= g.getInt(ScalaMPE::kTestScSel0 + r) == 1;
        CHECK(g.testText(ScalaMPE::kTestScName) == "gone1" && !lit && std::fabs(g.tableForTest().pitch[61 + MpeTable::kExt] - (60 + 1200.0 / 22 / 100)) < 1e-3,
              "missing project scale: name and tuning kept, no row lit (%s)", g.testText(ScalaMPE::kTestScName).c_str());
    }

    // --- 6. no shared folder: built-in 12-EDO and the status text ----------------------------------------------
    {
        setenv("MPC_SCALES_DIR", "/nonexistent-scalampe", 1);
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        for (int k = 0; k < 3; ++k) p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestStatus) == "No /storage/Scales: 12-EDO only", "status '%s'", p.testText(ScalaMPE::kTestStatus).c_str());
        CHECK(p.testText(ScalaMPE::kTestScRow0) == "12-EDO", "built-in row");
        CHECK(std::fabs(p.tableForTest().pitch[61 + MpeTable::kExt] - 61) < 1e-3, "12-EDO table");
    }

    // --- 7. the assign path: ASSIGN button -> panel -> PARAM row; [none]; save / load of the targets ----------------
    {
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&g_fake);
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);   // names fetched (track 2 = voice 1)
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 2, 1.0f);   // Y1
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestAsOpen) == 1, "ASSIGN opens the panel");
        CHECK(p.getInt(ScalaMPE::kTestAsBtn0 + 2) == 0, "the button goes back to 0");
        CHECK(p.testText(ScalaMPE::kTestPrRow0) == "[none]" && p.testText(ScalaMPE::kTestPrRow0 + 1) == "P0", "PARAM rows '%s' '%s'",
              p.testText(ScalaMPE::kTestPrRow0).c_str(), p.testText(ScalaMPE::kTestPrRow0 + 1).c_str());
        tap(p, ScalaMPE::kTestPrTX, 9, 3, tick);   // row 4 = P2
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestAsOn0 + 2) == 1, "Y1 assigned (amber)");
        CHECK(p.testText(ScalaMPE::kTestAsName0 + 2) == "P2", "Y1 name '%s'", p.testText(ScalaMPE::kTestAsName0 + 2).c_str());
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        tap(p, ScalaMPE::kTestPrTX, 9, 0, tick);   // [none]
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestAsOn0 + 2) == 0 && p.testText(ScalaMPE::kTestAsName0 + 2) == "-", "[none] clears");
        ScalaMPE q; perVoice(q);
        trackInput(q);
        q.testSetBridge(&g_fake);
        q.loadExtraState(st.data(), st.size());
        for (int k = 0; k < 3; ++k) q.ctlTick(++tick);
        CHECK(q.getInt(ScalaMPE::kTestAsOn0 + 2) == 1 && q.testText(ScalaMPE::kTestAsName0 + 2) == "P2", "target kept by the state");
        g_sets.clear();
        run(q, {on(2, 60), cc(2, 74, 127)});
        q.ctlTick(++tick);
        CHECK(g_sets.size() == 1 && (int)g_sets[0][1] == PB_PLUG_ID_BASE + 2 && g_sets[0][2] == 1.0f, "loaded target writes");
        run(q, {cc(0, 123, 0)});
    }

    // --- 7b. TARGET / LAYER / search (user 2026-12-16; paramBridge API 6, drum voice tracks) ------------------------
    {
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&g_fake6);
        auto row = [&](int r) { return p.testText(ScalaMPE::kTestPrRow0 + r); };
        auto knob = [&](int i, float v) { p.setNormalised(i, p.param(i).toNormalised(v)); for (int k = 0; k < 2; ++k) p.ctlTick(++tick); };
        auto typeKey = [&](char c)
        {
            const int i = (int)(std::strchr("QWERTYUIOPASDFGHJKLZXCVBNM", c) - "QWERTYUIOPASDFGHJKLZXCVBNM");
            const skbd::KeyBox b = skbd::keyBox(i);
            p.setNormalised(ScalaMPE::kTestKbdX, (b.x + b.w / 2.0f - skbd::kPadX) / skbd::kPadW);
            p.setNormalised(ScalaMPE::kTestKbdX + 1, 1.0f - (b.y + b.h / 2.0f - skbd::kPadY) / skbd::kPadH); p.ctlTick(++tick);
            p.setNormalised(ScalaMPE::kTestKbdX, 0); p.ctlTick(++tick);
            p.setNormalised(ScalaMPE::kTestKbdX + 1, 0); p.ctlTick(++tick);
        };
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);   // names fetched (track 2 = voice 1, a drum track)
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 2, 1.0f);   // Y1
        for (int k = 0; k < 2; ++k) p.ctlTick(++tick);
        // (1) TARGET Prog: today's list; a pad: LAYER lists
        CHECK(p.testText(ScalaMPE::kTestAsTarget) == "Prog" && p.getInt(ScalaMPE::kTestTgtOn) == 1 && p.getInt(ScalaMPE::kTestLayerOn) == 0
              && row(1) == "Master" && row(2) == "", "TARGET Prog: the program parameters, LAYER hidden ('%s', '%s')", p.testText(ScalaMPE::kTestAsTarget).c_str(), row(1).c_str());
        knob(ScalaMPE::kTestAsTarget, 5);
        CHECK(p.testText(ScalaMPE::kTestAsTarget) == "A06" && p.getInt(ScalaMPE::kTestLayerOn) == 1 && row(1) == "Tuning" && row(4) == "Velocity to Start",
              "TARGET A06, LAYER Pad: the pad list + the instrument parameters ('%s', '%s')", row(1).c_str(), row(4).c_str());
        knob(ScalaMPE::kTestAsLayer, 2);
        CHECK(p.testText(ScalaMPE::kTestAsLayer) == "Layer 2" && row(1) == "Level" && row(2) == "Play Offset" && row(3) == "",
              "LAYER 2: the layer families ('%s', '%s')", row(1).c_str(), row(2).c_str());
        tap(p, ScalaMPE::kTestPrTX, 9, 2, tick);   // Play Offset
        p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestAsName0 + 2) == "L2 Play Offset", "a pick: pad A06, layer 2 ('%s')", p.testText(ScalaMPE::kTestAsName0 + 2).c_str());
        // (3) LAYER moves the assigned layer parameter; (2) All Layers writes the 8 layers on every playing voice track
        knob(ScalaMPE::kTestAsLayer, 9);
        CHECK(p.testText(ScalaMPE::kTestAsName0 + 2) == "All Layers Play Offset", "LAYER All Layers moves it ('%s')", p.testText(ScalaMPE::kTestAsName0 + 2).c_str());
        g_sets6.clear();
        run(p, {on(2, 60), cc(2, 74, 127), on(3, 64), cc(3, 74, 127)});
        p.ctlTick(++tick);
        {
            std::set<int> tracks, ids;
            bool pad = true;
            for (auto& e : g_sets6) { tracks.insert(e[0]); ids.insert(e[2]); pad = pad && e[1] == 5; }
            CHECK(g_sets6.size() == 16 && tracks.size() == 2 && ids.size() == 8 && *ids.begin() == 3001 && *ids.rbegin() == 3008 && pad,
                  "All Layers: 8 layer ids on each of 2 voice tracks, pad A06 (%zu sets, %zu tracks)", g_sets6.size(), tracks.size());
        }
        // review MPE-6: one layer's write fails (queue full): the value goes out again on the next tick
        // (layer 4 fails until the value has settled; then it works: only a value not marked sent goes out again)
        g_fail6Id = 3004; g_fail6Left = 1000;
        run(p, {cc(2, 74, 20), cc(3, 74, 20)});
        for (int i = 0; i < 8; ++i) p.ctlTick(++tick);
        g_fail6Left = 0; g_sets6.clear();
        p.ctlTick(++tick); p.ctlTick(++tick);
        {
            int n3004 = 0;
            for (auto& e : g_sets6) n3004 += e[2] == 3004;
            CHECK(n3004 == 2, "MPE-6: a failed layer write is sent again (%d writes of layer 4, want 2)", n3004);
        }
        g_fail6Id = -1;
        run(p, {cc(0, 123, 0)});
        // (4) the search
        knob(ScalaMPE::kTestAsLayer, 0);
        p.setNormalised(ScalaMPE::kTestSrOpen, 1.0f); p.ctlTick(++tick);
        // review MPE-6 / DM-3: list refreshes with nothing changed reuse the list; the search keys below make it again
        const unsigned b0 = p.testEntriesBuilds();
        for (int k = 0; k < 3; ++k) { p.testListReq(); p.ctlTick(++tick); }
        CHECK(p.testEntriesBuilds() == b0, "MPE-6: refreshes reuse the list (%u builds)", p.testEntriesBuilds() - b0);
        typeKey('L'); typeKey('E'); typeKey('V'); p.ctlTick(++tick);
        CHECK(p.testEntriesBuilds() > b0, "MPE-6: search keys make it again");
        CHECK(p.testText(ScalaMPE::kTestSrText) == "LEV" && p.getInt(ScalaMPE::kTestSrEmpty) == 0 && row(1) == "Level" && row(2) == "" && p.getInt(ScalaMPE::kTestSrNoMatch) == 0,
              "typing LEV keeps the names that contain it ('%s', '%s')", row(1).c_str(), row(2).c_str());
        typeKey('X'); p.ctlTick(++tick);
        CHECK(row(1) == "" && p.getInt(ScalaMPE::kTestSrNoMatch) == 1, "LEVX: nothing, \"no match\" ('%s')", row(1).c_str());
        // (5) closing and opening the panel forget the search
        p.setNormalised(ScalaMPE::kTestAsOpen, 0.0f); p.ctlTick(++tick); p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestSrText).empty() && p.getInt(ScalaMPE::kTestSrOpen) == 0 && p.getInt(ScalaMPE::kTestSrNoMatch) == 0,
              "closing the panel clears the search ('%s')", p.testText(ScalaMPE::kTestSrText).c_str());
        p.setNormalised(ScalaMPE::kTestSrOpen, 1.0f); p.ctlTick(++tick);
        typeKey('T'); p.ctlTick(++tick);
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 3, 1.0f);   // Y2: the panel opens for another slot
        for (int k = 0; k < 2; ++k) p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestAsOpen) == 1 && p.testText(ScalaMPE::kTestSrText).empty() && p.getInt(ScalaMPE::kTestSrOpen) == 0,
              "a panel opens with an empty search ('%s')", p.testText(ScalaMPE::kTestSrText).c_str());
        // (6) after a load the keyboard is closed with no text
        p.setNormalised(ScalaMPE::kTestSrOpen, 1.0f); p.ctlTick(++tick);
        typeKey('L'); p.setNormalised(ScalaMPE::kTestKbdDig, 1.0f);
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        p.loadExtraState(st.data(), st.size());
        for (int k = 0; k < 3; ++k) p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestSrOpen) == 0 && p.getInt(ScalaMPE::kTestSrEmpty) == 1 && p.getInt(ScalaMPE::kTestKbdDig) == 0 && p.testText(ScalaMPE::kTestSrText).empty(),
              "after a load: keyboard closed, no text, SEARCH shown");
    }

    // --- 7c. API 9 (2026-12-20): the lists offer only what paramBridge's safe lists allow ------------------------------
    {
        static PbApi a9 = g_fake6;
        a9.version = 9; a9.param_flags = f9_flags;
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&a9);
        auto row = [&](int r) { return p.testText(ScalaMPE::kTestPrRow0 + r); };
        auto knob = [&](int i, float v) { p.setNormalised(i, p.param(i).toNormalised(v)); for (int k = 0; k < 2; ++k) p.ctlTick(++tick); };
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 2, 1.0f);   // Y1
        for (int k = 0; k < 2; ++k) p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestAsTarget) == "Prog" && row(1) == "Master" && row(2) == "", "API 9: Prog lists paramBridge's drum program ids ('%s', '%s')", row(1).c_str(), row(2).c_str());
        f9TuningSafe = false;
        knob(ScalaMPE::kTestAsTarget, 5);
        CHECK(row(1) == "Filter Cutoff" && row(2) == "Level", "API 9: an id off the pad list is not offered ('%s', '%s')", row(1).c_str(), row(2).c_str());
        f9TuningSafe = true;
    }
    // --- 7d. insert effects as targets (user 2026-12-26; paramBridge API 10): insert n on each voice's own track ----------
    {
        static PbApi a10 = fakefx::make(g_fake6, 3);   // 3 normal tracks (drums); voices 1-3 = tracks 2, 3, 4: 4 is the return
        a10.track_count = [] { return 3; };
        a10.track_info = [](int t, char* ty, int tl, char* pn, int pl) { return t >= 1 && t <= 3 ? f6_info(t, ty, tl, pn, pl) : -1; };
        fakefx::g_masters = {{"return", "Return 1"}};
        for (int t = 2; t <= 4; ++t) fakefx::g_fx[{t, 1}] = {"vastFX", 4};
        fakefx::g_fx[{2, 4}] = {"AIR Delay", 3};
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&a10);
        auto ticks = [&](int n) { for (int k = 0; k < n; ++k) p.ctlTick(++tick); };
        auto knob = [&](int i, float v) { p.setNormalised(i, p.param(i).toNormalised(v)); ticks(2); return p.testText(i); };
        ticks(6);
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 4, 1.0f); ticks(2);   // Z1
        const std::string a = knob(ScalaMPE::kTestAsTarget, 129), b = knob(ScalaMPE::kTestAsTarget, 131), c = knob(ScalaMPE::kTestAsTarget, 132), d = knob(ScalaMPE::kTestAsTarget, 129);
        CHECK(a == "Insert 1 vastFX" && b == "Insert 4 AIR Delay" && c == a && d == "Prog", "inserts: TARGET after Prog, the empty ones skipped ('%s' '%s' '%s' '%s')", a.c_str(), b.c_str(), c.c_str(), d.c_str());
        knob(ScalaMPE::kTestAsTarget, 130); ticks(3);
        CHECK(p.testText(ScalaMPE::kTestPrRow0 + 1) == "FxPar 0" && p.testText(ScalaMPE::kTestPrRow0 + 2) == "FxPar 2", "inserts: PARAM ('%s')", p.testText(ScalaMPE::kTestPrRow0 + 2).c_str());
        p.testPickParam(2); ticks(3);
        p.setNormalised(mx(mxPage), p.param(mx(mxPage)).toNormalised(1)); ticks(2);   // rows 5-8 (Z1 = row 5)
        CHECK(p.testText(mxr(0, rLine1)) == "vastFX" && p.testText(mxr(0, rLine2)) == "FxPar 2", "inserts: the row's lines ('%s' / '%s')", p.testText(mxr(0, rLine1)).c_str(), p.testText(mxr(0, rLine2)).c_str());
        const int want = fakefx::inst(1, "vastFX");
        auto press = [&](int val) { g_sets6.clear(); for (int ch = 2; ch <= 4; ++ch) run(p, {at(ch, val)}); ticks(1); };
        auto n = [&](int t) { int k = 0; for (auto& s : g_sets6) k += s[0] == t && s[1] == want && s[2] == PB_PLUG_ID_BASE + 2; return k; };
        for (int ch = 2; ch <= 4; ++ch) run(p, {on(ch, 58 + ch)});
        press(50);
        CHECK(n(2) == 1 && n(3) == 1 && n(4) == 0, "inserts: voices 1 and 2 write their own track's insert, voice 3 not the return's (%d %d %d)", n(2), n(3), n(4));
        // voice 2's track gets another effect: only voice 1 goes on; both gone: "? vastFX"; back: the held value goes out
        fakefx::g_fx[{3, 1}] = {"AIR Chorus", 4};
        ticks(55); press(60);
        CHECK(n(2) == 1 && g_sets6.size() == 1 && p.testText(mxr(0, rLine1)) == "vastFX", "inserts: another effect on voice 2's track: nothing there (%zu writes)", g_sets6.size());
        fakefx::g_fx[{2, 1}] = {"AIR Chorus", 4};
        ticks(55); press(70);
        CHECK(g_sets6.empty() && p.testText(mxr(0, rLine1)) == "? vastFX", "inserts: on no voice track: paused ('%s')", p.testText(mxr(0, rLine1)).c_str());
        fakefx::g_fx[{2, 1}] = {"vastFX", 4}; fakefx::g_fx[{3, 1}] = {"vastFX", 4};
        g_sets6.clear(); ticks(55);
        CHECK(n(2) == 1 && n(3) == 1 && n(4) == 0 && p.testText(mxr(0, rLine1)) == "vastFX", "inserts: back: the held value goes out (%d %d %d)", n(2), n(3), n(4));
        // the project
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        ScalaMPE q; perVoice(q);
        trackInput(q);
        q.testSetBridge(&a10);
        q.loadExtraState(st.data(), st.size());
        q.setNormalised(mx(mxPage), q.param(mx(mxPage)).toNormalised(1));
        for (int k = 0; k < 60; ++k) q.ctlTick(++tick);
        g_sets6.clear(); run(q, {on(2, 60)}); run(q, {at(2, 90)}); q.ctlTick(++tick);
        CHECK(n(2) == 1 && q.testText(mxr(0, rLine1)) == "vastFX", "inserts: a loaded project ('%s', %d)", q.testText(mxr(0, rLine1)).c_str(), n(2));
        // LEARN: insert 4 of voice 1's track is taken; the return is not
        p.setNormalised(ScalaMPE::kTestLearn, 1.0f);
        g_moves = {{4, want, PB_PLUG_ID_BASE + 1}, {2, fakefx::inst(4, "AIR Delay"), PB_PLUG_ID_BASE + 2}};
        ticks(25);
        CHECK(p.testText(mxr(0, rLine1)) == "AIR Delay" && p.testText(mxr(0, rLine2)) == "FxPar 2" && g_moves.empty(), "inserts: LEARN ('%s')", p.testText(mxr(0, rLine1)).c_str());
    }
    // --- 7e. the PARAM list of a CV track (user 2026-12-28; common/tests/cv_list_test.h): voices on tracks 2 and 3 ----------
    {
        static PbApi api = fakecv::make(g_fake6);
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&api);
        auto ticks = [&](int n) { for (int k = 0; k < n; ++k) p.ctlTick(++tick); };
        ticks(6);
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 4, 1.0f); ticks(4);   // Z1
        p.setNormalised(mx(mxPage), p.param(mx(mxPage)).toNormalised(1)); ticks(2);   // rows 5-8 (Z1 = row 5)
        mpcq::Qlink<ScalaMPE> ql(p, [&] { ticks(1); });   // as the MPC turns a Q-Link
        fakecv::Hooks h;
        h.names = [&] { return p.testPrNames(); };
        h.amber = [&] { return p.testPrLit(); };
        h.pick = [&](int k) { p.testPickParam(k); p.testShowSlot(); ticks(3); };
        h.target = [&] { const auto t = p.testSlotTarget(4); return std::array<int, 3>{t.second < 0 ? 0 : fakecv::kTrack, t.first, t.second}; };   // the row has no track: First Track
        h.learn = [&](int id) {
            p.setNormalised(ScalaMPE::kTestLearn, 1.0f); g_moves = {{fakecv::kTrack, PB_INST_PROG, id}}; ticks(25);
            p.testShowSlot(); ticks(3); };
        h.key = [&](int i) {
            const skbd::KeyBox b = skbd::keyBox(i);
            const float x = (b.x + b.w / 2.0f - skbd::kPadX) / skbd::kPadW, y = 1.0f - (b.y + b.h / 2.0f - skbd::kPadY) / skbd::kPadH;
            p.setNormalised(ScalaMPE::kTestKbdX, x); p.setNormalised(ScalaMPE::kTestKbdX + 1, y); ticks(1);
            p.setNormalised(ScalaMPE::kTestKbdX, 0); ticks(1); p.setNormalised(ScalaMPE::kTestKbdX + 1, 0); ticks(3);
        };
        h.step = [&](int d) {   // on the MATRIX page: the panel is closed
            p.setNormalised(ScalaMPE::kTestAsOpen, 0.0f); ticks(2);
            ql.click(mxr(0, rTgtStep), d); ticks(1);
            p.setNormalised(ScalaMPE::kTestAsBtn0 + 4, 1.0f); ticks(4); };
        h.check = [&](bool ok, const std::string& m) { CHECK(ok, "%s", m.c_str()); };
        fakecv::test(h);
        for (int ch = 2; ch <= 3; ++ch) run(p, {on(ch, 58 + ch)});
        g_sets6.clear();
        for (int ch = 2; ch <= 3; ++ch) run(p, {at(ch, 50)});
        ticks(1);
        auto n = [&](int t) { int k = 0; for (auto& s : g_sets6) k += s[0] == t && s[1] == PB_INST_PROG && s[2] == 1424; return k; };
        CHECK(n(2) == 1 && n(3) == 1, "CV list: each voice writes CV Out 8 on its own track (%d %d)", n(2), n(3));
        // Direct CV (user 2026-12-28): between two ticks only the CV Out rows go out; Smooth (20 ms) glides in block steps
        p.testAssign(5, PB_INST_PROG, fakecv::kOther, "Track Volume");   // Z2: the same pressure on another target
        ticks(6);
        CHECK(p.testCvOn(), "Direct CV: on with a CV Out target");
        g_sets6.clear();
        for (int ch = 2; ch <= 3; ++ch) run(p, {at(ch, 120)});
        CHECK(p.testCvPosted(), "Direct CV: process() wakes the send thread");
        for (int k = 0; k < 6; ++k) p.testCvPass(2.9f);
        CHECK(n(2) == 6 && n(3) == 6 && g_sets6.size() == 12, "Direct CV: one step per audio block, no other target (%d %d %zu)", n(2), n(3), g_sets6.size());
        p.testCvPass(2.9f);
        const int n7 = n(2);
        for (int k = 0; k < 5; ++k) p.testCvPass(2.9f);
        CHECK(n7 == 7 && n(2) == 7, "Direct CV: the glide ends after the Smooth time (%d, %d)", n7, n(2));
        p.testAssign(4, -1, -1, "");
        ticks(3);
        CHECK(!p.testCvOn(), "Direct CV: off without a CV Out target");
    }
    // --- 8. LEARN: a move on a voice track is taken, a move on another track is not ---------------------------------
    {
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&g_fake);
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);
        p.setNormalised(ScalaMPE::kTestMin0, 0.3f);   // X1 Min, set before the panel parks it (user 2026-12-12)
        p.ctlTick(++tick);
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 0, 1.0f);   // X1
        p.ctlTick(++tick);
        p.setNormalised(ScalaMPE::kTestLearn, 1.0f);
        g_moves = {{9, PB_INST_PLUG, PB_PLUG_ID_BASE + 1}, {3, PB_INST_PLUG, PB_PLUG_ID_BASE + 4}};   // track 9: not a voice track
        for (int k = 0; k < 20; ++k) p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestAsOn0) == 1 && p.testText(ScalaMPE::kTestAsName0) == "P4", "LEARN took track 3's P4: '%s'",
              p.testText(ScalaMPE::kTestAsName0).c_str());
        CHECK(p.getInt(ScalaMPE::kTestLearn) == 0, "LEARN off after a move");
        // UNLINK clears the target, keeps Min / Max (Min is checked after the panel closes: it is parked while open)
        p.setNormalised(ScalaMPE::kTestUnlink, 1.0f);
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestAsOn0) == 0 && p.testText(ScalaMPE::kTestAsName0) == "-", "UNLINK clears X1");
        p.setNormalised(ScalaMPE::kTestAsOpen, 0.0f);
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestUnlink) == 0 && std::fabs(p.getNormalised(ScalaMPE::kTestMin0) - 0.3f) < 1e-6, "UNLINK back to 0, Min kept");
        CHECK(g_moves.empty(), "both moves seen");
    }

    // --- 9. MAPPING: a tap picks the .kbm; Linear again ------------------------------------------------------------
    {
        setenv("MPC_SCALES_DIR", scales.c_str(), 1);
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        for (int k = 0; k < 3; ++k) p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestMpSel0) == 1, "Linear at start");
        tap(p, ScalaMPE::kTestMpTX, 2, 1, tick);   // 31edo.kbm
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestMpSel0 + 1) == 1 && p.getInt(ScalaMPE::kTestMpSel0) == 0, "31edo.kbm picked");
        std::string text; scala::Mapping m;
        CHECK(mpc::readTextFile(scales + "/31edo.kbm", text) && scala::parseKbm(text, m), "kbm parse");
        std::string sct; scala::Scale sc;
        mpc::readTextFile(scales + "/12-edo.scl", sct); scala::parseScl(sct, sc);
        const double want = scala::keyPitch(sc, m, 62);
        CHECK(std::fabs(p.tableForTest().pitch[62 + MpeTable::kExt] - want) < 1e-3, "table uses the kbm (%f vs %f)",
              p.tableForTest().pitch[62 + MpeTable::kExt], want);
        tap(p, ScalaMPE::kTestMpTX, 2, 0, tick);
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestMpSel0) == 1, "Linear again");
        CHECK(std::fabs(p.tableForTest().pitch[62 + MpeTable::kExt] - 62) < 1e-3, "linear table");
    }

    // --- 10. built-in synths on the voice tracks: 'TubeSynth x3', PARAM row 'built-in: use LEARN' ----------------------
    {
        g_builtin = true;
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&g_fake);
        for (int k = 0; k < 6; ++k) p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestStatus2) == "TubeSynth x3", "status 2 '%s'", p.testText(ScalaMPE::kTestStatus2).c_str());
        CHECK(p.testText(ScalaMPE::kTestPrRow0 + 1) == "built-in: use LEARN", "row '%s'", p.testText(ScalaMPE::kTestPrRow0 + 1).c_str());
        // LEARN on a built-in: no name -> "Param 30"
        p.setNormalised(ScalaMPE::kTestAsBtn0 + 4, 1.0f);   // Z1
        p.ctlTick(++tick);
        p.setNormalised(ScalaMPE::kTestLearn, 1.0f);
        g_moves = {{2, PB_INST_PLUG, PB_PLUG_ID_BASE + 30}};
        for (int k = 0; k < 20; ++k) p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestAsName0 + 4) == "Param 30", "built-in name '%s'", p.testText(ScalaMPE::kTestAsName0 + 4).c_str());
        g_builtin = false;
    }

    // --- 11. LinnStrument: replies, SEND sequence, pattern, legend ------------------------------------------------
    {
        setenv("MPC_SCALES_DIR", scales.c_str(), 1);
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.ctlTick(++tick);
        // an NRPN reply (param 202 = 18) on channel 1, as the LinnStrument sends it
        run(p, {cc(0, 99, 1), cc(0, 98, 74), cc(0, 6, 0), cc(0, 38, 18), cc(0, 101, 127), cc(0, 100, 127)});
        CHECK(p.testReply(202) == 18, "reply 202 = %d", p.testReply(202));
        CHECK(takeLog(p).empty(), "replies are not forwarded");
        // a fader 6 move between two replies stays a fader; a reply after it is still read (review GS-1 / MPE-1)
        run(p, {cc(0, 6, 40)});
        CHECK(takeLog(p).size() == 3, "fader 6 between replies goes to the voices");
        run(p, {cc(0, 99, 1), cc(0, 98, 74), cc(0, 6, 0), cc(0, 38, 21)});
        CHECK(p.testReply(202) == 21, "the next reply is read (202 = %d)", p.testReply(202));
        // the pattern: 12-edo, ji, root 60, row offset 5, Auto: root on row 4 (index 3), column 1
        int col[8][25], rows[8];
        p.setNormalised(ScalaMPE::kTestRowOffset, p.param(ScalaMPE::kTestRowOffset).toNormalised(5));
        p.testPattern(col, rows);
        CHECK(rows[3] == 60 && rows[0] == 45 && rows[7] == 80, "rows %d %d %d", rows[0], rows[3], rows[7]);
        CHECK(col[3][0] == linn::kMagenta, "root pad magenta (%d)", col[3][0]);
        CHECK(col[3][7] == linn::kWhite, "the fifth (3-limit) white (%d)", col[3][7]);
        CHECK(col[3][4] == linn::kGreen, "the major third (5-limit) green (%d)", col[3][4]);
        // SEND without an answer: MIDI setup, bend, layout, 200 pads, save; status says the split was not read
        { std::lock_guard<std::mutex> l(p.testMutex_); p.testLinn_.clear(); }
        p.testLinnJob(1);
        waitMidi();
        std::vector<Msg> lm;
        { std::lock_guard<std::mutex> l(p.testMutex_); lm = p.testLinn_; }
        int pads = 0, saves = 0;
        for (size_t i = 0; i + 2 < lm.size(); ++i) if (lm[i][1] == 20 && lm[i + 1][1] == 21 && lm[i + 2][1] == 22) ++pads;
        for (auto& m : lm) if (m[1] == 23 && m[2] == 2) ++saves;
        CHECK(pads == 200, "200 pads painted (%d)", pads);
        CHECK(saves == 1 && lm.back()[1] == 23, "saved at the end");
        // review MPE-3: a close during SEND ends the job at once (it took the whole 1.2 s of 600 messages)
        {
            auto* q = new ScalaMPE;
            std::thread t([q] { q->testLinnJob(1); });
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            const auto t0 = std::chrono::steady_clock::now();
            q->testQuit();
            t.join();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            CHECK(ms < 150.0, "MPE-3: SEND stops within 150 ms of the close (%.0f ms)", ms);
            delete q;
        }
        // legend on two lines of at most 31 characters
        p.testLegend();
        const std::string l1 = p.testText(ScalaMPE::kTestLegend1), l2 = p.testText(ScalaMPE::kTestLegend1 + 1);
        CHECK(!l1.empty() && l1.size() <= 31 && l2.size() <= 31, "legend '%s' / '%s'", l1.c_str(), l2.c_str());
    }

    // --- 12. Input Direct (0.2.0): the LinnStrument read through the plugin's own ALSA input -------------------------
    {
        ScalaMPE p; perVoice(p);   // default Input: Direct
        int tick = 0;
        p.testSetBridge(&g_fake);
        p.ctlTick(++tick);
        CHECK(p.getInt(ScalaMPE::kTestInput) == 0, "default Input is Direct");
        CHECK(p.testText(ScalaMPE::kTestStatus) == "Direct: no LinnStrument", "status '%s'", p.testText(ScalaMPE::kTestStatus).c_str());
        p.testDirectConnected(true);
        p.ctlTick(++tick);
        CHECK(p.testText(ScalaMPE::kTestStatus) == "Voices on tracks 2-4", "connected: status '%s'", p.testText(ScalaMPE::kTestStatus).c_str());
        p.testAssign(22, PB_INST_PLUG, PB_PLUG_ID_BASE + 3, "P3");   // R1
        p.ctlTick(++tick);
        takeLog(p);
        // the track's notes are ignored
        run(p, {on(2, 60)});
        CHECK(takeLog(p).empty(), "Direct: a note from the track is ignored");
        // the direct input plays; the note-off carries the release velocity
        p.testDirect(0x92, 60, 100);
        run(p, {});
        auto log = takeLog(p);
        CHECK(!log.empty() && log.back()[0] == 0x90 && log.back()[1] == 60 && log.back()[2] == 100, "Direct: note-on on voice 1");
        g_sets.clear();
        p.ctlTick(++tick);
        CHECK(g_sets.empty(), "R: no write before a note-off");
        p.testDirect(0x82, 60, 37);
        run(p, {});
        log = takeLog(p);
        CHECK(log.size() == 2 && log[0][0] == 0xB0 && log[0][1] == 119 && log[0][2] == 37, "REL CC 119: the release velocity before the note-off");
        CHECK(log.size() == 2 && log[1][0] == 0x80 && log[1][1] == 60 && log[1][2] == 37, "note-off with release velocity 37");
        p.ctlTick(++tick);
        CHECK(g_sets.size() == 1, "R: one write after the note-off, got %zu", g_sets.size());
        if (!g_sets.empty())
            CHECK((int)g_sets[0][0] == 2 && (int)g_sets[0][1] == PB_PLUG_ID_BASE + 3 && std::fabs(g_sets[0][2] - 37 / 127.0f) < 1e-5,
                  "R: track 2, id, 37/127 (%.4f)", g_sets[0][2]);
        g_sets.clear();
        p.ctlTick(++tick);
        CHECK(g_sets.empty(), "R: held, no further writes");
        // REL CC 119 off: the note-off alone
        p.setNormalised(ScalaMPE::kTestRelCC, 0.0f);
        p.testDirect(0x92, 60, 100);
        run(p, {});
        takeLog(p);
        p.testDirect(0x82, 60, 38);
        run(p, {});
        log = takeLog(p);
        CHECK(log.size() == 1 && (log[0][0] & 0xF0) == 0x80 && log[0][2] == 38, "REL CC 119 off: only the note-off");
        p.setNormalised(ScalaMPE::kTestRelCC, 1.0f);
        p.ctlTick(++tick);
        g_sets.clear();
        // the MPC's All Notes Off from the track still releases the direct notes
        p.testDirect(0x93, 64, 90);
        run(p, {});
        takeLog(p);
        run(p, {cc(0, 123, 0)});
        log = takeLog(p);
        bool released = false;
        for (auto& m : log) released |= (m[0] & 0xF0) == 0x80 && m[1] == 64 && m[2] == 0;
        CHECK(released, "Direct: the track's All Notes Off releases the voice");
        for (auto& m : log) CHECK(!((m[0] & 0xF0) == 0xB0 && m[1] == 119), "a stopped note has no release velocity: no CC 119");
        // Input Track: a held direct note is released at the switch; the direct input is dropped; the note-off has
        // velocity 0; the held R value is not written again (also when Min changes)
        p.testDirect(0x94, 65, 80);
        run(p, {});
        takeLog(p);
        p.setNormalised(ScalaMPE::kTestInput, 1.0f);
        run(p, {});
        log = takeLog(p);
        bool rel = false;
        for (auto& m : log) rel |= (m[0] & 0xF0) == 0x80 && m[1] == 65;
        CHECK(rel, "Input switch: the held note is released");
        g_sets.clear();
        p.setNormalised(ScalaMPE::kTestRMin0, 0.1f);
        p.ctlTick(++tick);
        bool rHeld = false;
        for (auto& w : g_sets) rHeld |= (int)w[1] == PB_PLUG_ID_BASE + 3;
        CHECK(!rHeld, "Track: the held R value is not written after R1 Min changes");
        p.testDirect(0x92, 61, 100);
        run(p, {});
        CHECK(takeLog(p).empty(), "Track: the direct input is dropped");
        run(p, {on(5, 62)});
        takeLog(p);
        g_sets.clear();
        run(p, {off(5, 62)});
        log = takeLog(p);
        CHECK(log.size() == 1 && (log[0][0] & 0xF0) == 0x80 && log[0][1] == 62 && log[0][2] == 0, "Track: note-off velocity 0");
        p.ctlTick(++tick);
        bool rWrite = false;
        for (auto& w : g_sets) rWrite |= (int)w[1] == PB_PLUG_ID_BASE + 3;
        CHECK(!rWrite, "Track: no R writes");
        CHECK(p.testText(ScalaMPE::kTestStatus) == "Voices on tracks 2-4", "Track: status '%s'", p.testText(ScalaMPE::kTestStatus).c_str());
        // the R parameters exist with the right names and ranges
        CHECK(p.param(ScalaMPE::kTestRMin0).name == std::string("R1 Min") && p.param(ScalaMPE::kTestRMax0 + 1).name == std::string("R2 Max"),
              "R names '%s' '%s'", p.param(ScalaMPE::kTestRMin0).name.c_str(), p.param(ScalaMPE::kTestRMax0 + 1).name.c_str());
        CHECK(p.param(ScalaMPE::kTestNumParams - 1).id == std::string("onetrk") && p.param(ScalaMPE::kTestNumParams - 2).id == std::string("relcc") && p.param(ScalaMPE::kTestNumParams - 3).id == std::string("qhx12"), "last id (MPEtoOneTrk, after REL CC 119 and the MATRIX Q-Link helpers) '%s'", p.param(ScalaMPE::kTestNumParams - 1).id.c_str());
        CHECK(p.param(ScalaMPE::kTestLayerOn).id == std::string("layeron") && p.param(ScalaMPE::kTestLayerOn + 1).id == std::string("mxpage"),
              "the MATRIX parameters come after Layer On (ids permanent, appended)");
        run(p, {cc(0, 123, 0)});
    }

    // --- 13. a 0.1.0 state (22 slots) loads: Z1 keeps its target, R1 / R2 have none ------------------------------------
    {
        std::vector<uint8_t> st = {'S', 'M', 'P', '1'};
        auto put32 = [&](uint32_t n) { for (int b = 0; b < 4; ++b) st.push_back((uint8_t)(n >> (8 * b))); };
        auto putStr = [&](const std::string& x) { put32((uint32_t)x.size()); st.insert(st.end(), x.begin(), x.end()); };
        putStr("12-EDO"); putStr("! 12\n12\n!\n12\n 100.\n 200.\n 300.\n 400.\n 500.\n 600.\n 700.\n 800.\n 900.\n 1000.\n 1100.\n 2/1\n"); putStr(""); putStr("");
        st.push_back(22);
        for (int i = 0; i < 22; ++i)
        {
            if (i == 4) { put32((uint32_t)PB_INST_PLUG); put32((uint32_t)(PB_PLUG_ID_BASE + 2)); putStr("P2"); }
            else { put32((uint32_t)-1); put32((uint32_t)-1); putStr(""); }
        }
        ScalaMPE q; perVoice(q);
        int tick = 0;
        q.testSetBridge(&g_fake);
        q.loadExtraState(st.data(), st.size());
        q.testDirectConnected(true);
        for (int k = 0; k < 3; ++k) q.ctlTick(++tick);
        g_sets.clear();
        q.testDirect(0x92, 60, 100);
        q.testDirect(0xD2, 90, 0);
        q.testDirect(0x82, 60, 50);
        run(q, {});
        q.ctlTick(++tick);
        bool z = false, r = false;
        for (auto& w : g_sets) { z |= (int)w[1] == PB_PLUG_ID_BASE + 2; r |= (int)w[1] != PB_PLUG_ID_BASE + 2; }
        CHECK(z, "0.1.0 state: Z1 target loaded");
        CHECK(!r, "0.1.0 state: R1 / R2 have no target");
        run(q, {cc(0, 123, 0)});
    }

    // --- 14. MATRIX (user 2026-12-17): rows 1-24 = the slots, the picker, the TARGET cell, sums, state, Q-Links ---------
    {
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&g_fake);
        auto ticks = [&](int n) { for (int k = 0; k < n; ++k) p.ctlTick(++tick); };
        auto setP = [&](int i, float plain) { p.setNormalised(i, p.param(i).toNormalised(plain)); ticks(2); };
        auto tapPk = [&](int r)   // a tap on picker row r (80 px rows)
        {
            const float ph = flist::padHeight(kMxPkRows, kMxPkPitch), y = 1.0f - (r * kMxPkPitch + 20.0f) / ph;
            p.setNormalised(mx(mxPkTX), 0.5f); p.setNormalised(mx(mxPkTY), y); p.ctlTick(++tick);
            p.setNormalised(mx(mxPkTX), 0.0f); p.ctlTick(++tick);
            p.setNormalised(mx(mxPkTY), 0.0f); p.ctlTick(++tick);
        };
        auto lastSet = [&](int id, float& v) { bool f = false; for (auto& w : g_sets) if ((int)w[1] == id && (int)w[0] == 2) { v = w[2]; f = true; } return f; };
        ticks(6);
        // (1) rows 1-24 are the slots: row 1 = X1 (Bend X), row 3 = Y1 (Slide Y)
        CHECK(p.getInt(mxr(0, rSrc)) == sBend && p.getInt(mxr(2, rSrc)) == sSlide && p.testText(mxr(0, rSrc)) == "Bend X",
              "MATRIX: rows 1 / 3 show X1 / Y1's sources ('%s')", p.testText(mxr(0, rSrc)).c_str());
        // (2) MIN / MAX of rows 1-24 are the slots' automatable Min / Max
        setP(mxr(0, rMin), 25);
        CHECK(p.getInt(ScalaMPE::kTestMin0) == 250, "MATRIX: the MIN mirror writes X1 Min (%d)", p.getInt(ScalaMPE::kTestMin0));
        setP(ScalaMPE::kTestMax0, 600);
        CHECK(p.getInt(mxr(0, rMax)) == 60, "MATRIX: X1 Max (automation) moves the MAX mirror (%d)", p.getInt(mxr(0, rMax)));
        CHECK(p.getInt(ScalaMPE::kTestMin0) == 250, "MATRIX: an untouched MIN keeps the slot's value");
        CHECK(!p.param(mxr(0, rMin)).automatable && !p.param(mx(mxPage)).automatable && p.param(ScalaMPE::kTestMin0).automatable,
              "MATRIX: the mirrors are not automatable, X1 Min stays automatable (user 2026-12-17)");
        // (3) page 7 (rows 25-28): row 25's TARGET cell opens the panel "MOD 25 TARGET"; P1
        setP(mx(mxPage), 6);
        setP(mxr(0, rOpenTgt), 1);
        CHECK(p.getInt(ScalaMPE::kTestAsOpen) == 1 && p.testText(ScalaMPE::kTestAsOpen + 1) == "MOD 25 TARGET", "MATRIX: TARGET cell -> '%s'",
              p.testText(ScalaMPE::kTestAsOpen + 1).c_str());
        tap(p, ScalaMPE::kTestPrTX, 9, 2, tick);   // P1
        setP(ScalaMPE::kTestAsOpen, 0);
        CHECK(p.testText(mxr(0, rLine2)) == "P1" && p.testText(mxr(0, rLine1)) == "Plugin" && p.getBool(mxr(0, rTgtOn)),
              "MATRIX: the TARGET cell's lines '%s' / '%s'", p.testText(mxr(0, rLine1)).c_str(), p.testText(mxr(0, rLine2)).c_str());
        // (4) the SOURCE picker: Note -> Velocity
        setP(mxr(0, rOpenSrc), 1);
        CHECK(p.getInt(mx(mxPkOpen)) == 1 && p.testText(mx(mxPkTitle)) == "MOD 25 SOURCE" && p.testText(mx(mxPkRow0 + 2)) == "Note",
              "MATRIX: SOURCE picker '%s'", p.testText(mx(mxPkTitle)).c_str());
        tapPk(2);
        CHECK(p.testText(mx(mxPkTitle)) == "NOTE" && p.testText(mx(mxPkRow0)) == "Velocity", "MATRIX: the Note group");
        tapPk(0);
        CHECK(p.getInt(mxr(0, rSrc)) == sVel && p.getInt(mx(mxPkOpen)) == 0, "MATRIX: Velocity picked, the picker closed");
        // (5) row 25 alone on P1: velocity 64 sends 64 / 127
        g_sets.clear();
        run(p, {on(2, 60, 64)});
        ticks(1);
        float v = -1;
        CHECK(lastSet(PB_PLUG_ID_BASE + 1, v) && std::fabs(v - 64 / 127.0f) < 1e-4f, "MATRIX: Velocity -> P1 = %.4f", v);
        // (6) X1 on P1 too: the rows add up (X at the centre: 0.25 + (0.6 - 0.25) * 0.5) and the sum is clamped
        p.testAssign(0, PB_INST_PLUG, PB_PLUG_ID_BASE + 1, "P1");
        g_sets.clear();
        ticks(2);
        CHECK(lastSet(PB_PLUG_ID_BASE + 1, v) && std::fabs(v - std::min(1.0f, 0.425f + 64 / 127.0f)) < 1e-3f, "MATRIX: two rows add up (%.4f)", v);
        g_sets.clear();
        setP(mxr(0, rAmt), -100);   // row 25 subtracts now
        ticks(2);
        CHECK(lastSet(PB_PLUG_ID_BASE + 1, v) && std::fabs(v - std::max(0.0f, 0.425f - 64 / 127.0f)) < 1e-3f, "MATRIX: AMT -100 subtracts (%.4f)", v);
        // (7) the state keeps row 25 (SOURCE, AMT, target) and X1's target
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        {
            ScalaMPE q; perVoice(q);
            q.loadExtraState(st.data(), st.size());
            q.setNormalised(mx(mxPage), q.param(mx(mxPage)).toNormalised(6));
            for (int k = 0; k < 3; ++k) q.ctlTick(++tick);
            CHECK(q.getInt(mxr(0, rSrc)) == sVel && q.getInt(mxr(0, rAmt)) == -100 && q.testText(mxr(0, rLine2)) == "P1",
                  "MATRIX: state keeps row 25 (src %d amt %d '%s')", q.getInt(mxr(0, rSrc)), q.getInt(mxr(0, rAmt)), q.testText(mxr(0, rLine2)).c_str());
        }
        // (8) Q-Link 15 steps row 25's target: P1 -> P2
        p.setNormalised(mxr(0, rTgtStep), 0.5f + 1.0f / 128); ticks(2);
        CHECK(p.testText(mxr(0, rLine2)) == "P2", "MATRIX: Q-Link 15 steps the target ('%s')", p.testText(mxr(0, rLine2)).c_str());
        // (9) panel open: the row's SOURCE knob scrolls PARAM; the row keeps its SOURCE
        setP(mxr(0, rOpenTgt), 0);
        CHECK(p.getInt(ScalaMPE::kTestAsOpen) == 1, "MATRIX: the panel opens again");
        p.setNormalised(mxr(0, rSrc), p.getNormalised(mxr(0, rSrc)) + 1.0f / (kSources - 1)); ticks(2);
        CHECK(p.getInt(mxr(0, rSrc)) == sVel, "MATRIX: panel open: SOURCE knob leaves the row alone");
        setP(ScalaMPE::kTestAsOpen, 0);
        run(p, {cc(0, 123, 0)});
    }

    // --- 15. the Q-Links as the MPC turns them (common/tests/mpc_qlink.h): the PARAM list and the MATRIX rows, up and back
    {
        static PbApi big = g_fake;   // 300 parameters on every plugin track
        big.plug_param_count = [](int) { return 300; };
        big.plug_param_name = [](int, int k, char* o, int n) { std::snprintf(o, (size_t)n, "P%d", k); return 0; };
        ScalaMPE p; perVoice(p);
        trackInput(p);
        int tick = 0;
        p.testSetBridge(&big);
        auto ticks = [&](int n) { for (int k = 0; k < n; ++k) p.ctlTick(++tick); };
        auto setP = [&](int i, float plain) { p.setNormalised(i, p.param(i).toNormalised(plain)); ticks(2); };
        auto first = [&] { return std::atoi(p.testText(kPrQS).c_str()); };   // "first shown / entries"
        const std::function<void()> still = [&] { ticks(110); };   // 1.1 s of 10 ms ticks
        mpcq::Qlink<ScalaMPE> q(p, [&] { ticks(1); });
        using P = ScalaMPE;
        ticks(6);
        p.testAssign(1, PB_INST_PLUG, PB_PLUG_ID_BASE + 0, "P0");   // row 2
        // MATRIX, panel closed: one step per click, also from the ends (AMT 100)
        const int hs = kMxHelp0, ha = kMxHelp0 + 1;
        const int src0 = p.getInt(mxr(0, rSrc));
        CHECK(p.getInt(mxr(0, rAmt)) == 100, "MATRIX row 1: AMT 100");
        CHECK(mpcq::upAndBack<P>(q, hs, [&] { return p.getInt(mxr(0, rSrc)); }, 1, 8, 3, nullptr, "SOURCE"), "MATRIX: SOURCE one step per click, both ways");
        q.click(ha, -30);
        CHECK(mpcq::upAndBack<P>(q, ha, [&] { return p.getInt(mxr(0, rAmt)); }, 1, 10, 4, nullptr, "AMT"), "MATRIX: AMT one step per click, both ways");
        q.click(ha, 30);
        CHECK(p.getInt(mxr(0, rAmt)) == 100 && p.testText(ha) == "100", "AMT is 100 again, the helper shows it ('%s')", p.testText(ha).c_str());
        auto target = [&] { return std::atoi(p.testText(mxr(1, rLine2)).c_str() + 1); };
        CHECK(mpcq::upAndBack<P>(q, mxr(1, rTgtStep), target, 1, 10, 4, still, "Q-Link 15"), "MATRIX: Q-Link 15 one parameter per click, both ways");
        // a project saved with that knob away from the middle: the load steps nothing
        q.click(mxr(1, rTgtStep), 12);
        {
            const std::vector<uint8_t> st = p.internalSaveState();
            P z;
            trackInput(z);
            z.testSetBridge(&big);
            z.internalLoadState(st.data(), st.size());
            int zt = 0;
            for (int k = 0; k < 20; ++k) z.ctlTick(++zt);
            CHECK(z.getNormalised(mxr(1, rTgtStep)) != 0.5f && z.testText(mxr(1, rLine2)) == "P12", "a loaded knob value steps no target ('%s')", z.testText(mxr(1, rLine2)).c_str());
        }
        // the panel open from MATRIX: SOURCE's knob PARAM one row, AMT's one page (AMT is at its end)
        setP(mxr(0, rOpenTgt), 1); ticks(20);
        CHECK(p.getInt(P::kTestAsOpen) == 1, "the TARGET panel is open");
        CHECK(mpcq::upAndBack<P>(q, hs, first, 1, 10, 4, still, "MATRIX PARAM"), "MATRIX panel: PARAM one row per click, both ways");
        CHECK(mpcq::upAndBack<P>(q, ha, first, kPrRows, 5, 2, nullptr, "MATRIX PARAM page"), "MATRIX panel: PARAM one page per click, both ways");
        CHECK(p.getInt(mxr(0, rSrc)) == src0 && p.getInt(mxr(0, rAmt)) == 100, "the row keeps its SOURCE and AMT");
        setP(P::kTestAsOpen, 0);
        // the assign panel from the slot pages: Min one row, Max one page; the MPC may still count from the old Min
        setP(P::kTestMin0, 250); setP(P::kTestMax0, 600);
        for (int adopt = 0; adopt < 2; ++adopt)
        {
            q.c.clear(); q.adopt(P::kTestMin0); q.adopt(P::kTestMax0);
            setP(P::kTestAsBtn0, 1); ticks(20);
            CHECK(p.getInt(P::kTestAsOpen) == 1, "the assign panel is open");
            if (adopt) { q.adopt(P::kTestMin0); q.adopt(P::kTestMax0); }
            CHECK(mpcq::upAndBack<P>(q, P::kTestMin0, first, 1, 10, 4, nullptr, "Min knob"), "assign panel: the Min knob one row per click, both ways (%d)", adopt);
            CHECK(mpcq::upAndBack<P>(q, P::kTestMax0, first, kPrRows, 5, 2, nullptr, "Max knob"), "assign panel: the Max knob one page per click, both ways (%d)", adopt);
            setP(P::kTestAsOpen, 0);
            CHECK(p.getInt(P::kTestMin0) == 250 && p.getInt(P::kTestMax0) == 600, "Min / Max are back after the panel (%d, %d)", p.getInt(P::kTestMin0), p.getInt(P::kTestMax0));
        }
    }

    std::printf(g_fail ? "%d FAILED\n" : "all tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
