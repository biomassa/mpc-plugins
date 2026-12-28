// Plugin tests with a fake paramBridge and a fake Twister port: live writes, loop writes (100 per s, changes only),
// rings (50 per s), colours per state, LEARN, panel assign, state save / load, a second instance, reconnect, exit.
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>
#include <algorithm>

#define private public
#include "../../common/tests/cv_list_test.h"
#include "../src/GestureTwister.cpp"
#undef private
#include "../../common/tests/fake_inserts.h"
#include "../../common/tests/mpc_qlink.h"

static int fails = 0, checks = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)
#define CHECKF(c, ...) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)   // with values (2026-12-16)
static bool near(double a, double b, double e = 1e-3) { return std::fabs(a - b) <= e; }

// ---- fake paramBridge: track 1 plugin "percSeq" (3 params), track 2 drum, track 3 plugin "gestureTwister" ----
struct Set { int track, inst, id; float v; double t; };
static std::vector<Set> g_sets;
static std::map<std::tuple<int, int, int>, float> g_vals;
static double g_now = 0;
static int g_pollReady = 0, g_wTr, g_wIn, g_wId;
static int g_setFail = 0;   // review GT-5: this many set() calls fail (queue full)
static int f_set(int t, int i, int id, float v) { if (g_setFail > 0) { --g_setFail; return 0; } g_sets.push_back({t, i, id, v, g_now}); g_vals[{t, i, id}] = v; return 1; }
static int g_getFail = 0;   // review GT-15: this many get() calls fail
static int f_get(int t, int i, int id, float* v) { if (g_getFail > 0) { --g_getFail; return -1; } auto it = g_vals.find({t, i, id}); *v = it == g_vals.end() ? 0.25f : it->second; return 0; }
static int f_count() { return 3; }
static int f_info(int t, char* ty, int tl, char* pl, int pll)
{
    const char* T[3] = {"plugin", "drum", "plugin"};
    const char* P[3] = {"percSeq", "", "gestureTwister"};
    if (t < 1 || t > 3) return -1;
    std::snprintf(ty, (size_t)tl, "%s", T[t - 1]); std::snprintf(pl, (size_t)pll, "%s", P[t - 1]);
    return 0;
}
static int f_pcount(int t) { return t == 1 ? 3 : (t == 3 ? 400 : -1); }
static int f_pname(int t, int k, char* o, int ol) { const char* n[3] = {"Swing", "Max Steps", "Restart"}; std::snprintf(o, (size_t)ol, "%s", t == 1 && k < 3 ? n[k] : "x"); return 0; }
static int f_tcount() { return 3; }
static int f_tentry(int i, int* id, const char** nm, int* lo, int* hi)
{
    static const int ids[3] = {513, 518, 1100};
    static const char* n[3] = {"Tuning", "Level", "Filter Cutoff"};
    *id = ids[i]; if (nm) *nm = n[i]; if (lo) *lo = 0; if (hi) *hi = 1; return 0;
}
static int f_display(int, int, int, float v, char* o, int ol) { std::snprintf(o, (size_t)ol, "D%.2f", v); return 0; }
static int f_wbegin() { return 10; }
static int f_wpoll(int* t, int* i, int* id, float* v) { if (!g_pollReady) return 0; g_pollReady = 0; *t = g_wTr; *i = g_wIn; *id = g_wId; *v = 0.7f; return 1; }
static void f_wend() {}
static int f_pname3(int id, char* o, int ol, int*, int*) { if (id == 513) { std::snprintf(o, (size_t)ol, "Tuning"); return 0; } return -1; }
static int f_auto(int t, int k) { return t == 1 ? (k == 1 ? 0 : 1) : 0; }   // percSeq: Max Steps not automatable; track 3: none
static PbApi g_api = {3, f_set, f_get, f_count, f_info, f_pcount, f_pname, f_tcount, f_tentry, f_display, f_wbegin, f_wpoll, f_wend, f_pname3};

static PbApi g_api4 = {4, f_set, f_get, f_count, f_info, f_pcount, f_pname, f_tcount, f_tentry, f_display, f_wbegin, f_wpoll, f_wend, f_pname3, f_auto};

// API 6 (user 2026-12-16): 6 tracks (2 = drum), a registry with two layer families and flags (as the seqs' fakes)
static int f6_count() { return 6; }
static int f6_pn(int id, char* o, int ol, int*, int*)
{
    static const int lv[8] = {1039, 1047, 1055, 1063, 2001, 2002, 2003, 2004};
    for (int k = 0; k < 8; ++k) if (id == lv[k]) { std::snprintf(o, (size_t)ol, "Layer %d Level", k + 1); return 0; }
    if (id >= 3001 && id <= 3008) { std::snprintf(o, (size_t)ol, "Layer %d Play Offset", id - 3000); return 0; }
    const char* nm = id == 513 ? "Tuning" : id == 518 ? "Level" : id == 1100 ? "Filter Cutoff" : id == 1096 ? "Velocity to Start" : nullptr;
    if (!nm) return -1;
    std::snprintf(o, (size_t)ol, "%s", nm);
    return 0;
}
static int f6_flags(int id)
{
    if (id == 513 || id == 518 || id == 1096) return PB_PF_LISTED | PB_PF_INSTRUMENT;
    if (id == 1100) return PB_PF_LISTED;
    char nm[64];
    if (f6_pn(id, nm, sizeof nm, nullptr, nullptr) == 0 && std::strncmp(nm, "Layer ", 6) == 0) return PB_PF_INSTRUMENT | PB_PF_LAYER;
    return -1;
}
static int f6_tget(double* b) { *b = 120.0; return 0; }
static int f6_tset(float) { return 1; }
static int f6_seq() { return 0; }
static int f6_stempo(int, float* b) { *b = 120.0f; return 0; }
static PbApi g_api6 = {6, f_set, f_get, f6_count, f_info, f_pcount, f_pname, f_tcount, f_tentry, f_display, f_wbegin, f_wpoll, f_wend, f6_pn, f_auto,
                       f6_tget, f6_tset, f6_seq, f6_stempo, f6_flags};
// API 9 (2026-12-20): API 6's registry with paramBridge's safe-list bits: Filter Cutoff (1100) a drum program id;
// g9TuningSafe = false takes Tuning off the pad list
static bool g9TuningSafe = true;
static int f9_flags(int id)
{
    const int f = f6_flags(id);
    if (f < 0) return f;
    if (id == 1100) return f | PB_PF_PROG_DRUM_OK;
    if (id == 513 && !g9TuningSafe) return f;
    return (f & PB_PF_INSTRUMENT) ? f | PB_PF_PAD_OK | PB_PF_KEYGROUP_OK : f;
}

static int f_pname_slow(int t, int k, char* o, int ol) { std::this_thread::sleep_for(std::chrono::microseconds(1000)); return f_pname(t, k, o, ol); }
// review PB-15 (API 8): a project whose tracks can be deleted; names and session ids
struct FTr { std::string name, type, plug; uint64_t uid; };
static std::vector<FTr> g_ftr;
static int f8_count() { return (int)g_ftr.size(); }
static int f8_info(int t, char* ty, int tl, char* pl, int pll)
{
    if (t < 1 || t > (int)g_ftr.size()) return -1;
    std::snprintf(ty, (size_t)tl, "%s", g_ftr[(size_t)t - 1].type.c_str()); std::snprintf(pl, (size_t)pll, "%s", g_ftr[(size_t)t - 1].plug.c_str());
    return 0;
}
static int f8_name(int t, char* o, int n, uint64_t* uid)
{
    if (t < 1 || t > (int)g_ftr.size()) return -1;
    std::snprintf(o, (size_t)n, "%s", g_ftr[(size_t)t - 1].name.c_str());
    if (uid) *uid = g_ftr[(size_t)t - 1].uid;
    return 0;
}
static GestureTwister* make()
{
    GestureTwister* p = new GestureTwister();
    p->testInit(&g_api);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));   // the real threads see testMode and idle
    p->testClaimOwner();
    return p;
}
// run the control thread from t0 to t1 in 1 ms steps
static void run(GestureTwister& p, double t0, double t1) { for (double t = t0; t <= t1 + 1e-9; t += 0.001) { g_now = t; p.ctlStep(t); } }
static void cc(GestureTwister& p, int c, int v, double t) { p.testInput(0xB0, (uint8_t)c, (uint8_t)v, t); }
static std::vector<GestureTwister::TwOut> outs(GestureTwister& p, int c) { std::vector<GestureTwister::TwOut> r; for (auto& o : p.testOut_) if (o.cc == c) r.push_back(o); return r; }
static int setsOf(int track, int id, double t0 = -1e9, double t1 = 1e9) { int n = 0; for (auto& s : g_sets) if (s.track == track && s.id == id && s.t >= t0 && s.t <= t1) ++n; return n; }

int main()
{
    GestureTwister& p = *make();
    run(p, 0.0, 0.1);
    CHECK(p.textOf(kStTwister) == "connected" && p.textOf(kStBridge) == "loaded", "status texts");
    // start: colours of all knobs but knob 64 = bank idle colours
    CHECK(outs(p, 17).size() == 1 && outs(p, 17)[0].value == 19, "bank 1 idle colour 19");
    CHECK(outs(p, 49).size() == 1 && outs(p, 49)[0].value == 112, "bank 2 idle colour 112");
    CHECK(outs(p, 81)[0].value == 63 && outs(p, 113)[0].value == 35, "bank 3 / 4 idle colours");
    CHECK(outs(p, 128).empty() && p.testOut_.size() == 63, "63 colours, none for knob 64");

    // assign knob 1 (bank 1) to percSeq "Max Steps" through the panel
    p.pickParam(0);
    p.populateReq_ = true; p.fetchPass();
    p.asKnob_ = 0; p.brTrack_ = 1;
    p.buildEntries(p.prEntries_);
    g_vals[{1, PB_INST_PLUG, 4097}] = 100.0f / 127.0f;
    p.testOut_.clear();
    p.pickParam(2);   // [none], Swing, Max Steps
    CHECK(p.slotOf(0).t.track == 1 && p.slotOf(0).t.id == 4097 && p.slotOf(0).line2 == "Max Steps" && p.slotOf(0).line1 == "1 percSeq", "panel assign");
    CHECK(outs(p, 1).size() == 1 && outs(p, 1)[0].value == 100, "assign: the ring shows the target's value");
    CHECK(near(p.engine().k[0].value, 100), "assign: the knob takes the target's value");

    // live turns write at once (each change)
    g_sets.clear();
    cc(p, 1, 101, 0.2); run(p, 0.2, 0.2);
    CHECK(setsOf(1, 4097) == 1 && near(g_vals[{1, PB_INST_PLUG, 4097}], 101.0f / 127.0f), "live turn writes at once");
    cc(p, 1, 101, 0.201); run(p, 0.201, 0.201);
    CHECK(setsOf(1, 4097) == 1, "the same value is not written again");

    // record: press, turns, release -> loop
    p.testOut_.clear();
    cc(p, 17, 127, 1.0); run(p, 1.0, 1.02);
    CHECK(!outs(p, 17).empty() && outs(p, 17).back().value == 85, "recording colour 85");
    cc(p, 1, 0, 1.5); run(p, 1.5, 1.5);
    CHECK(near(g_vals[{1, PB_INST_PLUG, 4097}], 0.0f), "turns while recording write the target");
    cc(p, 1, 127, 2.0); run(p, 2.0, 2.0);
    cc(p, 17, 0, 3.0); run(p, 3.0, 3.02);
    CHECK(p.engine().k[0].state == gte::kPlay, "release: loop plays");
    CHECK(outs(p, 17).back().value == 53, "playing colour 53");
    // loop writes: 100 per s, changes only. Over 2 s of a ramping loop: at most ~200 writes
    g_sets.clear(); p.testOut_.clear();
    run(p, 3.03, 5.03);
    // the loop (2 s): 100 -> 0 in 0.5 s, 0 -> 127 in 0.5 s, then holds 1 s: about 50 + 50 writes per pass, none while it holds
    const int w = setsOf(1, 4097);
    CHECK(w >= 80 && w <= 202, "loop writes about 100 per s");
    double minGap = 1e9, lastT = -1;
    for (auto& s2 : g_sets) { if (s2.id != 4097) continue; if (lastT >= 0) minGap = std::min(minGap, s2.t - lastT); lastT = s2.t; }
    CHECK(minGap >= 0.0099, "loop writes at most every 10 ms");
    CHECK(setsOf(1, 4097, 4.05, 4.95) == 0, "no writes while the loop holds its last value");
    const int rings = (int)outs(p, 1).size();
    CHECK(rings > 40 && rings <= 101, "rings about 50 per s");
    bool dup = false;
    { float last = -1; for (auto& s : g_sets) { if (s.id != 4097) continue; if (s.v == last) dup = true; last = s.v; } }
    CHECK(!dup, "loop writes only changes");
    // the flat part of the loop (after the last event: hold) sends nothing new
    // turns while playing are ignored
    const size_t before = g_sets.size();
    cc(p, 1, 64, 5.04); run(p, 5.04, 5.04);
    bool wrote64 = false;
    for (size_t k = before; k < g_sets.size(); ++k) if (near(g_sets[k].v, 64.0f / 127.0f)) wrote64 = true;
    CHECK(!wrote64, "turns ignored while the loop plays");
    // tap erases; the target stays
    cc(p, 17, 127, 6.0); run(p, 6.0, 6.05);
    cc(p, 17, 0, 6.1); run(p, 6.1, 6.15);
    CHECK(p.engine().k[0].state == gte::kLive && outs(p, 17).back().value == 19, "tap erases, idle colour");

    // view follows the Twister: bank message and knob CCs
    p.testInput(0xBF, 2, 127, 7.0); run(p, 7.0, 7.02);
    CHECK(p.getInt(kView) == 2, "bank message moves the view");
    cc(p, 33, 5, 7.1); run(p, 7.1, 7.12);
    CHECK(p.getInt(kView) == 1, "a knob CC moves the view to its bank");
    // cell texts of the view (bank 2): knob 1 of bank 2 has no target
    CHECK(p.getInt(kCellTgt0) == 0 && p.getInt(kCellCol0) == 3, "cell: no target, bank 2 idle colour index");
    p.testInput(0xBF, 0, 127, 7.2); run(p, 7.2, 7.22);
    CHECK(p.textOf(kCellLine2) == "Max Steps" && p.textOf(kCellLine1) == "1 percSeq" && p.getInt(kCellTgt0) == 1, "cell texts");

    // API 4: the PARAM list shows only automatable plugin parameters; "no targets" when there are none
    {
        const PbApi* old = p.pb_;
        p.pb_ = &g_api4;
        p.populateReq_ = true; p.fetchPass();
        p.brTrack_ = 1; p.buildEntries(p.prEntries_);
        CHECK(p.prEntries_.size() == 2 && p.prEntries_[0].name == "Swing" && p.prEntries_[1].name == "Restart"
              && p.prEntries_[1].id == PB_PLUG_ID_BASE + 2, "API 4: only automatable parameters, with their own ids");
        p.brTrack_ = 3; p.buildEntries(p.prEntries_);
        CHECK(p.prEntries_.size() == 1 && p.prEntries_[0].name == "no targets" && p.prEntries_[0].id < 0, "API 4: 'no targets' row");
        p.pb_ = old;
        p.populateReq_ = true; p.fetchPass();   // back to API 3: all parameters
        p.brTrack_ = 1; p.buildEntries(p.prEntries_);
        CHECK(p.prEntries_.size() == 3, "API 3: all parameters");
    }

    // QUANT mode via the panel, re-fit text
    p.openPanel(0);
    p.echo(kMode, 1); p.lastSeen_[kMode] = -1; p.setNormalised(kMode, 1.0f);
    run(p, 8.0, 8.02);
    CHECK(p.engine().k[0].mode == gte::kQuant && p.textOf(kCellTop) == "Q 1/4", "panel MODE -> QUANT, cell 'Q 1/4'");
    p.setNormalised(kMode, 0.0f);
    run(p, 8.03, 8.05);
    CHECK(p.engine().k[0].mode == gte::kFree, "panel MODE -> FREE");
    // PARAM PAGE: one page (9 rows) per Q-Link step, on a long list (track 3: 400 parameters)
    p.brTrack_ = 3; p.listsDirty_ = true; p.prShowSlot_ = true; run(p, 8.050, 8.062);
    CHECK(p.prL_.scroll == 0 && p.prL_.count == 401, "PARAM list of 400 + [none]");
    const float pg = p.getNormalised(kPrPage), ro = p.getNormalised(kPrQS), ck = 1.0f / 128;
    p.setNormalised(kPrPage, pg + ck); run(p, 8.063, 8.075);
    CHECK(p.prL_.scroll == 9, "PARAM PAGE up: 9 rows");
    p.setNormalised(kPrPage, pg + 2 * ck); run(p, 8.076, 8.088);
    p.setNormalised(kPrPage, pg + ck); run(p, 8.089, 8.101);
    CHECK(p.prL_.scroll == 9, "PARAM PAGE down: 9 rows");
    p.setNormalised(kPrQS, ro + ck); run(p, 8.102, 8.114);
    CHECK(p.prL_.scroll == 10, "PARAM: 1 row");
    p.brTrack_ = 1;
    p.echo(kAsOpen, 0); run(p, 8.115, 8.13);
    // panel Q-Links are put back while the panel is closed
    p.setNormalised(kMode, 1.0f); run(p, 8.14, 8.16);
    CHECK(p.engine().k[0].mode == gte::kFree && p.getInt(kMode) == 0, "MODE knob ignored with the panel closed");

    // SETUP LEARN: a turn picks the knob (muted), the knob blinks amber, an MPC move assigns, LEARN stays armed
    g_sets.clear(); p.testOut_.clear();
    p.setNormalised(kLearn, 1.0f); run(p, 9.0, 9.02);
    CHECK(p.textOf(kStLearn) == "turn a Twister knob", "LEARN text 1");
    cc(p, 2, 50, 9.03); run(p, 9.03, 9.10);
    CHECK(p.learnKnob_ == 1 && p.textOf(kStLearn) == "move an MPC parameter", "a turn picks knob 2");
    CHECK(near(p.engine().k[1].value, 0) && g_sets.empty(), "LEARN: the turn is muted");
    bool amber = false, back = false;
    for (auto& o : outs(p, 18)) { if (o.value == 67) amber = true; else if (amber && o.value == 19) back = true; }
    run(p, 9.10, 9.40);
    for (auto& o : outs(p, 18)) { if (o.value == 67) amber = true; else if (amber && o.value == 19) back = true; }
    CHECK(amber && back, "the picked knob blinks amber / its colour");
    g_wTr = 2; g_wIn = 0; g_wId = 513; g_pollReady = 1;
    run(p, 9.41, 9.60);
    CHECK(p.slotOf(1).t.track == 2 && p.slotOf(1).t.inst == 0 && p.slotOf(1).t.id == 513 && p.slotOf(1).line2 == "Tuning", "LEARN assigns pad A01 Tuning");
    CHECK(p.getBool(kLearn) && p.learnKnob_ == -1 && p.textOf(kStLearn) == "turn a Twister knob", "LEARN stays armed");
    // own parameters are not learned
    cc(p, 3, 9, 9.61); run(p, 9.61, 9.70);
    g_wTr = 3; g_wIn = PB_INST_PLUG; g_wId = 4100; g_pollReady = 1;
    run(p, 9.71, 9.90);
    CHECK(!p.slotOf(2).t.on(), "gestureTwister's own parameters are ignored");
    p.setNormalised(kLearn, 0.0f); run(p, 9.91, 9.95);

    // state save / load: the loop plays again after load
    cc(p, 18, 127, 10.0); run(p, 10.0, 10.1);
    cc(p, 2, 20, 10.2); run(p, 10.2, 10.3);
    cc(p, 2, 110, 10.6); run(p, 10.6, 10.7);
    cc(p, 18, 0, 11.0); run(p, 11.0, 11.05);
    CHECK(p.engine().k[1].state == gte::kPlay, "knob 2 loops");
    std::vector<uint8_t> st;
    p.saveExtraState(st);
    GestureTwister& q = *make();
    q.loadExtraState(st.data(), st.size());
    run(q, 20.0, 20.5);
    CHECK(q.engine().k[1].state == gte::kPlay && near(q.engine().k[1].holdSec, 1.0, 0.01), "loaded loop plays");
    CHECK(q.slotOf(1).t.id == 513 && q.slotOf(0).t.id == 4097 && q.slotOf(0).line2 == "Max Steps", "targets restored");
    std::vector<uint8_t> st2;
    q.saveExtraState(st2);
    CHECK(st2 == st, "state round trip");
    // review GT-4: a QUANT loop recorded at 90 BPM keeps its length in beats when loaded before the tempo is known (120)
    {
        GestureTwister& w = *make();
        w.engine().k[3].mode = gte::kQuant;
        w.testTransport(true, 90.0, 0.0, 300.0);
        cc(w, 20, 127, 300.0); run(w, 300.0, 300.05);
        cc(w, 4, 40, 300.5); run(w, 300.5, 300.5);
        cc(w, 20, 0, 302.667); run(w, 302.667, 302.7);   // 4 beats at 90 BPM
        const double L = w.engine().k[3].lenBeats;
        std::vector<uint8_t> s4;
        w.saveExtraState(s4);
        GestureTwister& w2 = *make();   // its transport: 120 BPM until audio runs
        w2.loadExtraState(s4.data(), s4.size());
        run(w2, 400.0, 400.1);
        CHECKF(w.engine().k[3].state == gte::kPlay && L > 0 && std::fabs(w2.engine().k[3].lenBeats - L) < 1e-9,
               "GT-4: the loaded QUANT loop keeps %.3f beats (got %.3f)", L, w2.engine().k[3].lenBeats);
        p.testClaimOwner();
    }
    // review GT-3: a recording ended by the 60 s limit (no release) is saved: knob 3 (press 19, turn 3)
    {
        GestureTwister& w = *make();
        cc(w, 19, 127, 100.0); run(w, 100.0, 100.05);
        cc(w, 3, 30, 100.5); run(w, 100.5, 100.5);
        cc(w, 3, 90, 101.0); run(w, 101.0, 101.0);
        run(w, 101.001, 161.2);   // past 60 s: the limit ends the recording
        CHECK(w.engine().k[2].state == gte::kPlay, "GT-3: the 60 s limit made a loop");
        std::vector<uint8_t> s3;
        w.saveExtraState(s3);
        GestureTwister& w2 = *make();
        w2.loadExtraState(s3.data(), s3.size());
        run(w2, 200.0, 200.2);
        CHECK(w2.engine().k[2].state == gte::kPlay, "GT-3: the 60 s loop is in the saved state");
        p.testClaimOwner();
    }
    // a second instance stays idle
    p.testClaimOwner();
    q.statusDirty_ = true; run(q, 20.6, 20.62);
    CHECK(!q.isOwner() && q.textOf(kStTwister) == "in use by another instance", "second instance status");
    q.testClaimOwner();

    // reconnect: rings and colours are sent again
    q.testFound_ = false; run(q, 21.0, 21.05);
    CHECK(q.textOf(kStTwister) == "not found", "Twister not found");
    q.testOut_.clear();
    q.testFound_ = true; run(q, 21.1, 21.15);
    CHECK(outs(q, 17).size() == 1 && outs(q, 1).size() == 1 && q.textOf(kStTwister) == "connected", "reconnect: resync");
    // CLEAR ALL LOOPS: held 1 s
    q.setNormalised(kClearTX, 0.5f); q.setNormalised(kClearTY, 0.5f); run(q, 22.0, 22.5);
    CHECK(q.getBool(kClearLit) && q.engine().k[1].state == gte::kPlay, "held 0.5 s: lit, nothing cleared");
    run(q, 22.5, 23.1);
    CHECK(q.engine().k[1].state == gte::kLive, "held 1 s: all loops cleared");
    q.setNormalised(kClearTX, 0.0f); run(q, 23.2, 23.21);
    CHECK(!q.getBool(kClearLit), "lift: not lit");
    // exit: colour 0 to the 63 knobs
    q.testOut_.clear();
    q.testExit();
    CHECK(q.testOut_.size() == 63 && std::all_of(q.testOut_.begin(), q.testOut_.end(), [](const GestureTwister::TwOut& o) { return o.value == 0; }), "exit: colour 0");

    // ---- 2026-12-20: API 9: the lists offer only what paramBridge's safe lists allow ----
    {
        static PbApi a9 = g_api6;
        a9.version = 9; a9.param_flags = f9_flags;
        GestureTwister& r = *make();
        r.testInit(&a9);
        double t = 20.0;
        auto step = [&]() { t += 0.02; run(r, t, t + 0.015); };
        auto names = [&]() { std::string s; for (auto& e : r.prEntries_) s += e.name + "|"; return s; };
        r.populateReq_ = true; r.fetchPass();
        r.openPanel(1); r.brTrack_ = 2; r.targetFromSlot(); r.listsDirty_ = true; step();
        CHECKF(r.textOf(kAsTgt) == "Prog" && names() == "Filter Cutoff|", "API 9: Prog lists paramBridge's drum program ids (%s)", names().c_str());
        g9TuningSafe = false;
        r.set(kAsTgt, 5); step();
        CHECKF(names() == "Level|Velocity to Start|", "API 9: an id off the pad list is not offered (%s)", names().c_str());
        g9TuningSafe = true;
    }
    // ---- user 2026-12-16: PAD / KG, LAYER and the PARAM search (paramBridge API 6) ----
    {
        GestureTwister& r = *make();
        r.testInit(&g_api6);
        double t = 30.0;
        auto step = [&]() { t += 0.02; run(r, t, t + 0.015); };
        auto names = [&]() { std::string s; for (auto& e : r.prEntries_) s += e.name + "|"; return s; };
        auto typeKey = [&](char c)
        {
            const int i = (int)(std::strchr("QWERTYUIOPASDFGHJKLZXCVBNM", c) - "QWERTYUIOPASDFGHJKLZXCVBNM");
            const skbd::KeyBox b = skbd::keyBox(i);
            r.setNormalised(kKbdX, (b.x + b.w / 2.0f - skbd::kPadX) / skbd::kPadW);
            r.setNormalised(kKbdY, 1.0f - (b.y + b.h / 2.0f - skbd::kPadY) / skbd::kPadH); step();
            r.setNormalised(kKbdX, 0); step();
            r.setNormalised(kKbdY, 0); step();
        };
        r.populateReq_ = true; r.fetchPass();
        r.openPanel(1); r.brTrack_ = 2; r.targetFromSlot(); r.listsDirty_ = true; step();
        // (1) PAD / KG Prog: the program parameters without the old hint row; A06 + LAYER 2: the layer families
        CHECKF(r.textOf(kAsTgt) == "Prog" && r.getBool(kTgtOn) && !r.getBool(kLayerOn) && names() == "Filter Cutoff|", "PAD / KG Prog: program list, no hint row (%s)", names().c_str());
        r.set(kAsTgt, 5); step();
        CHECKF(r.textOf(kAsTgt) == "A06" && r.getBool(kLayerOn) && names() == "Tuning|Level|Velocity to Start|", "A06, LAYER Pad: pad + instrument parameters (%s)", names().c_str());
        r.set(kAsLayer, 2); step();
        CHECKF(r.textOf(kAsLayer) == "Layer 2" && names() == "Level|Play Offset|", "LAYER 2: the layer families (%s)", names().c_str());
        r.pickParam(2);   // [none], Level, Play Offset
        CHECKF(r.slotOf(1).t.track == 2 && r.slotOf(1).t.inst == 5 && r.slotOf(1).t.id == 3002 && r.slotOf(1).line2 == "L2 Play Offset",
              "a pick: track 2, pad A06, layer-2 id (%d, %s)", r.slotOf(1).t.id, r.slotOf(1).line2.c_str());
        // (3) LAYER moves the target; (2) All Layers writes the 8 layers
        r.set(kAsLayer, 9); step();
        CHECKF(r.slotOf(1).t.id == (3001 | 0x4000) && r.slotOf(1).line2 == "All Layers Play Offset", "LAYER All Layers moves it (%s)", r.slotOf(1).line2.c_str());
        g_sets.clear();
        r.writeTarget(1, 0.5f);
        {
            bool ok = g_sets.size() == 8;
            for (size_t k = 0; k < g_sets.size(); ++k) ok = ok && g_sets[k].track == 2 && g_sets[k].inst == 5 && g_sets[k].id == 3001 + (int)k;
            CHECKF(ok, "All Layers: 8 writes, Play Offset of layers 1-8 (%zu)", g_sets.size());
        }
        // review GT-5: a write the queue refused goes out again (it was marked as sent)
        g_sets.clear(); g_setFail = 1;
        r.writeTarget(1, 0.25f);
        r.writeTarget(1, 0.25f);
        CHECKF(g_sets.size() == 8 + 7, "GT-5: the refused layer goes out again with the next write (%zu writes)", g_sets.size());
        g_setFail = 0;
        // review GT-1: after a project load (no panel opened) an All Layers target writes its 8 layers
        {
            std::vector<uint8_t> st;
            r.saveExtraState(st);
            GestureTwister& q2 = *make();
            q2.testInit(&g_api6);
            q2.loadExtraState(st.data(), st.size());
            run(q2, 40.0, 40.05);
            g_sets.clear();
            q2.writeTarget(1, 0.75f);
            CHECKF(g_sets.size() == 8, "GT-1: a loaded All Layers target writes 8 layers (%zu)", g_sets.size());
        }
        // review GT-2: a new instance's PAD / KG stays on Prog after its first ticks (the panel closed)
        {
            GestureTwister& q3 = *make();
            q3.testInit(&g_api6);
            run(q3, 50.0, 50.05);
            CHECKF(q3.getInt(kAsTgt) == 128, "GT-2: PAD / KG starts on Prog (value %d, 128 = Prog)", q3.getInt(kAsTgt));
        }
        // (4) the search
        r.set(kAsLayer, 0); step();
        r.set(kSrOpen, 1); step();
        typeKey('L'); typeKey('E'); typeKey('V'); step();
        CHECKF(r.textOf(kSrText) == "LEV" && !r.getBool(kSrEmpty) && names() == "Level|" && !r.getBool(kSrNoMatch), "typing LEV keeps Level (%s)", names().c_str());
        typeKey('X'); step();
        CHECKF(names().empty() && r.getBool(kSrNoMatch), "LEVX: nothing, \"no match\" (%s)", names().c_str());
        // (5) closing / opening the panel forget the search
        r.set(kAsOpen, 0); step(); step();
        CHECKF(r.textOf(kSrText).empty() && !r.getBool(kSrOpen) && r.getBool(kSrEmpty), "closing clears the search ('%s')", r.textOf(kSrText).c_str());
        r.openPanel(1); step();
        r.set(kSrOpen, 1); step(); typeKey('T'); step();
        r.openPanel(2); step();
        CHECKF(r.textOf(kSrText).empty() && !r.getBool(kSrOpen), "a panel opens with an empty search ('%s')", r.textOf(kSrText).c_str());
        // (6) after a load the keyboard is closed with no text
        r.set(kSrOpen, 1); step(); typeKey('L'); r.set(kKbdDig, 1); step();
        {
            std::vector<uint8_t> st;
            r.saveExtraState(st);
            r.loadExtraState(st.data(), st.size());
            step(); step();
        }
        CHECKF(!r.getBool(kSrOpen) && r.getBool(kSrEmpty) && !r.getBool(kKbdDig) && r.textOf(kSrText).empty(), "after a load: keyboard closed, no text");
        // (7) TRACK shows 4 rows: 6 tracks scroll by one step
        r.set(kAsOpen, 1); step();
        r.setNormalised(kTrQS, 0.5f + 1.0f / 100); step();
        CHECKF(r.trL_.rows == 4 && r.trL_.scroll == 1 && r.textOf(kTrRow0).rfind("2 ", 0) == 0, "TRACK: 4 rows, 6 tracks scroll ('%s')", r.textOf(kTrRow0).c_str());
    }
    // ---- review 2026-12-19, group 1 (GT-24): the fixes of GT-6, GT-7, GT-9, GT-10, GT-11, GT-13, GT-15, GT-16, GT-22 ----
    {
        // GT-9: a second instance does nothing: no target writes, no Twister messages; a takeover updates the status
        GestureTwister& a = *make();
        a.loadExtraState(st.data(), st.size());
        run(a, 500.0, 500.3);
        CHECK(a.engine().k[1].state == gte::kPlay, "GT-9: instance A plays its loop");
        GestureTwister& b = *make();   // B is the owner now
        (void)b;
        g_sets.clear(); a.testOut_.clear();
        run(a, 500.301, 501.3);
        CHECKF(g_sets.empty() && a.testOut_.empty() && a.textOf(kStTwister) == "in use by another instance",
               "GT-9: a non-owner writes nothing (%d sets, %d Twister messages, '%s')", (int)g_sets.size(), (int)a.testOut_.size(), a.textOf(kStTwister).c_str());
        a.testClaimOwner();
        run(a, 501.301, 501.6);
        CHECKF(a.textOf(kStTwister) == "connected" && !g_sets.empty(), "GT-9: after a takeover: 'connected' and the loop writes (%d sets, '%s')",
               (int)g_sets.size(), a.textOf(kStTwister).c_str());

        // GT-10: momentary UI parameters saved with a project start off
        GestureTwister& c = *make();
        c.setNormalised(kLearn, 1.0f); c.setNormalised(kAsOpen, 1.0f); c.setNormalised(kAsLearn, 1.0f); c.setNormalised(kAsPop, 1.0f);
        c.loadExtraState(st.data(), st.size());
        run(c, 600.0, 600.1);
        CHECK(!c.getBool(kLearn) && !c.getBool(kAsOpen) && !c.getBool(kAsLearn) && !c.getBool(kAsPop) && c.textOf(kStLearn) == "off",
              "GT-10: LEARN, panel, panel LEARN and POPULATE are off after a load");

        // GT-11: SETUP LEARN does not take a target of one of our own playing loops (knob 2's), but takes others
        const GestureTwister::Target lt = c.slotOf(1).t;
        CHECK(c.engine().k[1].state == gte::kPlay && lt.on(), "GT-11: knob 2 loop plays");
        c.setNormalised(kLearn, 1.0f); run(c, 600.2, 600.25);
        cc(c, 5, 9, 600.3); run(c, 600.3, 600.7);
        g_wTr = lt.track; g_wIn = lt.inst; g_wId = lt.id; g_pollReady = 1;
        run(c, 600.71, 600.9);
        CHECK(!c.slotOf(4).t.on(), "GT-11: our own loop's target is not learned");
        g_wTr = 1; g_wIn = PB_INST_PLUG; g_wId = PB_PLUG_ID_BASE + 2; g_pollReady = 1;
        run(c, 600.91, 601.1);
        CHECK(c.slotOf(4).t.on() && c.slotOf(4).t.id == PB_PLUG_ID_BASE + 2, "GT-11: another parameter is learned");
        c.setNormalised(kLearn, 0.0f); run(c, 601.11, 601.15);

        // GT-13: a colour that ALSA did not take is sent again
        GestureTwister& d = *make();
        d.testSendFail_ = 1;
        run(d, 0.0, 0.05);
        CHECK(d.testOut_.empty(), "GT-13: nothing taken while sends fail");
        d.testSendFail_ = 0;
        run(d, 0.051, 0.1);
        CHECKF(d.testOut_.size() == 63, "GT-13: the 63 colours go out when sends work again (%d)", (int)d.testOut_.size());
        GestureTwister& d2 = *make();
        d2.testSendFail_ = 2;   // taken, but the flush fails: all are sent again
        run(d2, 0.0, 0.05);
        d2.testOut_.clear();
        d2.testSendFail_ = 0;
        run(d2, 0.051, 0.1);
        CHECKF(d2.testOut_.size() == 63, "GT-13: after a failed flush the 63 colours go out again (%d)", (int)d2.testOut_.size());

        // GT-15: the ring sync after a load is tried again when get() fails
        GestureTwister& e = *make();
        g_vals[{1, PB_INST_PLUG, 4097}] = 50.0f / 127.0f;
        g_getFail = 1;
        e.loadExtraState(st.data(), st.size());
        run(e, 700.0, 700.1);
        CHECK(outs(e, 1).empty(), "GT-15: no ring while get() fails");
        run(e, 700.101, 701.2);
        CHECKF(outs(e, 1).size() == 1 && outs(e, 1)[0].value == 50, "GT-15: the ring is sent after the retry (%d)", (int)outs(e, 1).size());

        // GT-16: a playing loop's value changes do not redraw its cell
        run(e, 701.21, 701.3);
        const int cp = e.cellPasses_;
        run(e, 701.301, 702.3);
        CHECKF(e.engine().k[1].state == gte::kPlay && e.cellPasses_ == cp, "GT-16: no cell redraws while the loop only changes its value (%d)", e.cellPasses_ - cp);

        // GT-7: the PARAM entries are built again only when what they show changed
        e.populateReq_ = true; e.fetchPass();
        e.brTrack_ = 1; e.listsDirty_ = true; e.listsPass();
        const int b0 = e.entriesBuilds_;
        for (int k = 0; k < 5; ++k) { e.listsDirty_ = true; e.listsPass(); }
        CHECKF(e.entriesBuilds_ == b0, "GT-7: scrolling does not rebuild the PARAM entries (%d)", e.entriesBuilds_ - b0);
        e.brTrack_ = 3; e.listsDirty_ = true; e.listsPass();
        CHECK(e.entriesBuilds_ == b0 + 1 && e.prEntries_.size() == 400, "GT-7: another track rebuilds them");

        // GT-22: an erased loop gives its event memory back
        e.engine().erase(1);
        CHECK(e.engine().k[1].ev.capacity() == 0, "GT-22: erase frees the events");

        // GT-6: POPULATE runs on its worker thread; the loops keep writing meanwhile (400 slow names: about 0.4 s)
        GestureTwister& f = *make();
        static PbApi slow = g_api;
        slow.plug_param_name = f_pname_slow;
        f.pb_ = &slow;
        f.loadExtraState(st.data(), st.size());
        run(f, 800.0, 800.3);
        f.pop_ = std::thread([&f] { f.popLoop(); });
        f.populateReq_ = true;
        g_sets.clear();
        double t = 800.301;
        int stepsWhileBusy = 0;
        run(f, t, t + 0.02); t += 0.021;   // one control tick takes the request
        while (f.popBusy_ && t < 900.0) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); run(f, t, t + 0.01); t += 0.011; ++stepsWhileBusy; }
        CHECKF(stepsWhileBusy > 50 && !g_sets.empty() && f.trackName_[2] == "gestureTwister" && f.plugNames_[2].size() == 400,
               "GT-6: loops write while POPULATE runs (%d steps, %d sets, %d names)", stepsWhileBusy, (int)g_sets.size(), (int)f.plugNames_[2].size());
        f.quit_.store(true);
        { std::lock_guard<std::mutex> l(f.popM_); }
        f.popCv_.notify_all();
        f.pop_.join();
    }
    // ---- review PB-15 (user 2026-12-19): a target follows its track by name; "? name" while it is gone ----
    {
        static PbApi a8 = g_api6;
        a8.version = 8; a8.track_count = f8_count; a8.track_info = f8_info; a8.track_name = f8_name;
        a8.plug_param_count = [](int) { return 3; };
        a8.plug_param_name = [](int, int k, char* o, int ol) { const char* n[3] = {"Swing", "Max Steps", "Restart"}; std::snprintf(o, (size_t)ol, "%s", n[k % 3]); return 0; };
        a8.plug_param_automatable = [](int, int) { return 1; };
        g_ftr = {{"Drum 001", "drum", "", 1}, {"MIDI 001", "midi", "", 2}, {"Plugin 001", "plugin", "percSeq", 3}};
        GestureTwister& k = *make();
        k.pb_ = &a8;
        k.populateReq_ = true; k.fetchPass();
        k.asKnob_ = 0; k.brTrack_ = 3;
        k.buildEntries(k.prEntries_);
        k.pickParam(2);   // [none], Swing, Max Steps
        run(k, 900.0, 900.6);
        CHECKF(k.slotOf(0).t.on() && k.textOf(kCellLine1) == "3 percSeq", "PB-15: assigned to track 3 ('%s')", k.textOf(kCellLine1).c_str());

        // track 2 deleted: the target's track is now 3 -> 2; writes go to track 2
        g_ftr.erase(g_ftr.begin() + 1);
        run(k, 900.601, 901.7);
        // knob 5 by SETUP LEARN on today's track 2 (= Plugin 001, whose key is 3)
        k.setNormalised(kLearn, 1.0f); run(k, 901.71, 901.75);
        cc(k, 5, 9, 901.76); run(k, 901.76, 902.1);
        g_wTr = 2; g_wIn = PB_INST_PLUG; g_wId = PB_PLUG_ID_BASE + 2; g_pollReady = 1;
        run(k, 902.11, 902.3);
        k.setNormalised(kLearn, 0.0f); run(k, 902.31, 902.35);
        CHECKF(k.slotOf(4).t.on() && k.textOf(kCellLine1 + 4) == "2 percSeq", "PB-15: LEARN on track 2 ('%s')", k.textOf(kCellLine1 + 4).c_str());
        g_sets.clear();
        cc(k, 1, 77, 902.4); run(k, 902.4, 902.41);
        CHECKF(k.trackName_[1] == "percSeq" && k.trackCount_ == 2, "PB-15: the TRACK list follows the delete ('%s', %d tracks)", k.trackName_[1].c_str(), k.trackCount_);
        CHECKF(setsOf(2, PB_PLUG_ID_BASE + 1) == 1 && setsOf(3, PB_PLUG_ID_BASE + 1) == 0 && k.textOf(kCellLine1) == "2 percSeq",
               "PB-15: after the delete the knob writes track 2 ('%s', %d sets)", k.textOf(kCellLine1).c_str(), (int)g_sets.size());
        // the track is deleted: nothing is sent, the line shows "? Plugin 001"; it comes back: works again
        g_ftr.erase(g_ftr.begin() + 1);
        run(k, 902.411, 903.5);
        g_sets.clear();
        cc(k, 1, 20, 903.6); run(k, 903.6, 903.61);
        CHECKF(g_sets.empty() && k.textOf(kCellLine1) == "? Plugin 001" && k.slotOf(0).t.on(), "PB-15: gone: no writes, '%s'", k.textOf(kCellLine1).c_str());
        CHECKF(k.textOf(kCellLine1 + 4) == "? Plugin 001", "PB-15: the LEARNed knob is gone too ('%s')", k.textOf(kCellLine1 + 4).c_str());
        g_ftr.push_back({"Plugin 001", "plugin", "percSeq", 77});
        run(k, 903.611, 904.1);
        g_sets.clear();
        cc(k, 1, 30, 904.2); run(k, 904.2, 904.21);
        CHECKF(setsOf(2, PB_PLUG_ID_BASE + 1) == 1 && k.textOf(kCellLine1) == "2 percSeq", "PB-15: back: writes track 2 again ('%s')", k.textOf(kCellLine1).c_str());
        // the key table travels with the project: a reload where the track is now track 1
        std::vector<uint8_t> s8;
        k.saveExtraState(s8);
        g_ftr = {{"Plugin 001", "plugin", "percSeq", 500}, {"Drum 001", "drum", "", 501}};
        GestureTwister& k2 = *make();
        k2.pb_ = &a8;
        k2.loadExtraState(s8.data(), s8.size());
        run(k2, 950.0, 951.1);
        g_sets.clear();
        cc(k2, 1, 40, 951.2); run(k2, 951.2, 951.21);
        CHECKF(setsOf(1, PB_PLUG_ID_BASE + 1) == 1 && k2.textOf(kCellLine1) == "1 percSeq", "PB-15: reloaded: track 1 by name ('%s')", k2.textOf(kCellLine1).c_str());
    }
    // ---- insert effects as targets (user 2026-12-26; paramBridge API 10) ----
    {
        static PbApi a10 = g_api6;
        a10.track_info = [](int t, char* ty, int tl, char* pn, int pl) { if (t < 1 || t > 3) return -1; const char* T[3] = {"drum", "plugin", "audio"}; std::snprintf(ty, (size_t)tl, "%s", T[t - 1]); std::snprintf(pn, (size_t)pl, "%s", t == 2 ? "percSeq" : ""); return 0; };
        a10.track_count = [] { return 3; };
        a10 = fakefx::make(a10, 3);
        fakefx::g_masters = {{"submix", "Submix 1"}, {"return", "Return 1"}};
        fakefx::g_fx[{1, 1}] = {"vastFX", 4};
        fakefx::g_fx[{1, 3}] = {"AIR Delay", 3};
        fakefx::g_fx[{5, 2}] = {"AIR Reverb", 3};
        GestureTwister& k = *make();
        k.pb_ = &a10;
        run(k, 1899.0, 1899.05);
        k.openPanel(0);
        k.populateReq_ = true; k.brTrack_ = 1;
        run(k, 1900.0, 1900.6);
        CHECKF(k.trackCount_ == 4 && k.textOf(kTrRow0) == "1 drum" && k.textOf(kTrRow0 + 3) == "Return 1", "inserts: the TRACK rows (%d, '%s')", k.trackCount_, k.textOf(kTrRow0 + 3).c_str());
        double at = 1900.7;
        auto tgt = [&](int v) { k.set(kAsTgt, (float)v); run(k, at, at + 0.02); at += 0.03; return k.textOf(kAsTgt); };
        tgt(128);
        CHECKF(tgt(129) == "Insert 1 vastFX" && tgt(131) == "Insert 3 AIR Delay" && tgt(133) == "Insert 3 AIR Delay" && tgt(131) == "Insert 1 vastFX", "inserts: after Prog, the empty ones skipped ('%s')", k.textOf(kAsTgt).c_str());
        k.pickParam(2);   // [none], FxPar 0, FxPar 2 (1 cannot be automated)
        run(k, 1901.0, 1901.1);
        CHECKF(k.slotOf(0).t.id == 4098 && k.textOf(kCellLine1) == "1 drum: vastFX", "inserts: assigned ('%s', %d)", k.textOf(kCellLine1).c_str(), k.slotOf(0).t.id);
        const int want = fakefx::inst(1, "vastFX");
        auto sets = [&](int t, int in) { int n = 0; for (auto& e : g_sets) n += e.track == t && e.inst == in && e.id == 4098; return n; };
        g_sets.clear(); cc(k, 1, 77, 1901.2); run(k, 1901.2, 1901.21);
        CHECK(sets(1, want) == 1, "inserts: the knob writes insert 1 with vastFX");
        fakefx::g_fx[{1, 1}] = {"AIR Chorus", 4};
        run(k, 1901.3, 1902.0);
        g_sets.clear(); cc(k, 1, 20, 1902.1); run(k, 1902.1, 1902.11);
        CHECKF(g_sets.empty() && k.textOf(kCellLine1) == "? vastFX", "inserts: another effect: paused ('%s')", k.textOf(kCellLine1).c_str());
        fakefx::g_fx[{1, 1}] = {"vastFX", 4};
        run(k, 1902.2, 1902.9);
        g_sets.clear(); cc(k, 1, 30, 1903.0); run(k, 1903.0, 1903.01);
        CHECKF(sets(1, want) == 1 && k.textOf(kCellLine1) == "1 drum: vastFX", "inserts: back: writes again ('%s')", k.textOf(kCellLine1).c_str());
        // LEARN on the return
        k.setNormalised(kAsLearn, 1.0f); run(k, 1903.1, 1903.5);
        g_wTr = 5; g_wIn = fakefx::inst(2, "AIR Reverb"); g_wId = 4098; g_pollReady = 1;
        run(k, 1903.51, 1903.8);
        CHECKF(k.textOf(kCellLine1) == "Return 1: AIR Reverb" && k.brTrack_ == 5, "inserts: LEARN on a return ('%s')", k.textOf(kCellLine1).c_str());
        g_sets.clear(); cc(k, 1, 55, 1904.0); run(k, 1904.0, 1904.01);
        CHECK(sets(5, fakefx::inst(2, "AIR Reverb")) == 1, "inserts: the knob writes the return's insert");
        std::vector<uint8_t> st;
        k.saveExtraState(st);
        GestureTwister& k2 = *make();
        k2.pb_ = &a10;
        k2.loadExtraState(st.data(), st.size());
        run(k2, 1950.0, 1951.1);
        g_sets.clear(); cc(k2, 1, 40, 1951.2); run(k2, 1951.2, 1951.21);
        CHECKF(sets(5, fakefx::inst(2, "AIR Reverb")) == 1 && k2.textOf(kCellLine1) == "Return 1: AIR Reverb", "inserts: a loaded project ('%s')", k2.textOf(kCellLine1).c_str());
    }
    // ---- the PARAM list of a CV track (user 2026-12-28; common/tests/cv_list_test.h) ----
    {
        static PbApi api = fakecv::make(g_api6);
        GestureTwister& k = *make();
        k.pb_ = &api;
        double at = 1980.0;
        auto go = [&](double s) { run(k, at, at + s); at += s + 0.001; };
        go(0.05);
        k.openPanel(0); k.populateReq_ = true; go(0.6);
        k.brTrack_ = fakecv::kTrack; k.targetFromSlot(); k.listsDirty_ = true; go(0.05);
        fakecv::Hooks h;
        h.names = [&] { std::vector<std::string> v; for (auto& e : k.prEntries_) v.push_back(e.name); return v; };
        h.amber = [&] { for (int r = 0; r < kPrRows; ++r) if (k.getBool(kPrSel0 + r)) return k.textOf(kPrRow0 + r); return std::string("-"); };
        h.pick = [&](int r) { k.pickParam(r); k.prShowSlot_ = true; go(0.05); };
        h.target = [&] { const auto t = k.slotOf(0).t; return std::array<int, 3>{t.on() ? k.keys_.trackOf(t.track) : 0, t.inst, t.id}; };
        h.learn = [&](int id) {
            k.setNormalised(kAsLearn, 1.0f); go(0.4);
            g_wTr = fakecv::kTrack; g_wIn = PB_INST_PROG; g_wId = id; g_pollReady = 1; go(0.3); };
        h.key = [&](int i) {
            const skbd::KeyBox b = skbd::keyBox(i);
            const float x = (b.x + b.w / 2.0f - skbd::kPadX) / skbd::kPadW, y = 1.0f - (b.y + b.h / 2.0f - skbd::kPadY) / skbd::kPadH;
            for (auto q : {std::make_pair(x, 0.0f), std::make_pair(x, y), std::make_pair(0.0f, y), std::make_pair(0.0f, 0.0f)}) { k.setNormalised(kKbdX, q.first); k.setNormalised(kKbdY, q.second); go(0.03); }
        };
        h.check = [&](bool ok, const std::string& m) { CHECK(ok, m.c_str()); };
        fakecv::test(h);
        g_sets.clear(); cc(k, 1, 77, at); go(0.02);
        CHECKF(setsOf(fakecv::kTrack, 1424) == 1, "CV list: the knob writes CV Out 8 of track 2 (%d)", setsOf(fakecv::kTrack, 1424));
        // Direct CV (user 2026-12-28): a loop on a CV Out goes out at every wake (here 1 ms), by 1 mV steps; the same loop on
        // another target every 10 ms
        CHECK(!k.cv_.on.load(), "Direct CV: off while no loop plays");
        k.assign(1, {k.slots_[0].t.track, PB_INST_PROG, fakecv::kOther}, "2 cv", "Track Volume");
        for (int c : {17, 18}) cc(k, c, 127, at);   // knobs 1 and 2: press, turn, release
        go(0.01);
        for (int v = 0; v <= 100; v += 10) { cc(k, 1, v, at); cc(k, 2, v, at); go(0.04); }
        for (int c : {17, 18}) cc(k, c, 0, at);
        go(0.05);
        CHECK(k.eng_.k[0].state == gte::kPlay && k.cv_.on.load(), "Direct CV: on while the loop plays");
        g_sets.clear(); go(0.2);
        const int cvN = setsOf(fakecv::kTrack, 1424), otherN = setsOf(fakecv::kTrack, fakecv::kOther);
        CHECKF(cvN > 150 && otherN >= 15 && otherN <= 21, "Direct CV: 200 ms of the loop: %d CV writes, %d to the other target", cvN, otherN);
        bool even = true;
        float last = -1;
        for (auto& e : g_sets) if (e.id == 1424) { if (last >= 0 && std::fabs(e.v - last) > 0.01f && std::fabs(e.v - last) < 0.5f) even = false; last = e.v; }
        CHECK(even, "Direct CV: the ramp between two knob steps has small steps");
        k.assign(0, decltype(k.slots_[0].t)(), "", ""); go(0.05);
        CHECK(!k.cv_.on.load(), "Direct CV: off again without a CV Out target");
    }
    // the panel's list Q-Links as the MPC turns them (common/tests/mpc_qlink.h), up and back
    {
        static PbApi big = g_api;   // 40 tracks, all plugins with 400 parameters
        big.track_count = [] { return 40; };
        big.track_info = [](int t, char* ty, int tl, char* pl, int pll) {
            if (t < 1 || t > 40) return -1;
            std::snprintf(ty, (size_t)tl, "plugin"); std::snprintf(pl, (size_t)pll, "Px"); return 0; };
        big.plug_param_count = [](int) { return 400; };
        GestureTwister& p = *make();
        p.pb_ = &big;
        double t = 2000.0;
        auto go = [&](double sec) { run(p, t, t + sec); t += sec + 0.001; };
        go(0.05);
        p.openPanel(0); p.populateReq_ = true; go(0.5);
        p.brTrack_ = 3; p.targetFromSlot(); p.listsDirty_ = true; go(0.05);
        CHECKF(p.prL_.count == 401 && p.trL_.count == 40, "long lists (%d, %d)", p.prL_.count, p.trL_.count);
        mpcq::Qlink<GestureTwister> q(p, [&] { go(0.012); });
        const std::function<int()> param = [&] { return p.prL_.scroll; }, track = [&] { return p.trL_.scroll; };
        CHECK(mpcq::upAndBack<GestureTwister>(q, kPrQS, param, 1, 10, 4, [&] { go(1.1); }, "PARAM"), "PARAM knob: one row per click, both ways");
        CHECK(mpcq::upAndBack<GestureTwister>(q, kPrPage, param, kPrRows, 5, 2, nullptr, "PARAM page"), "PARAM page knob: one page per click, both ways");
        CHECK(mpcq::upAndBack<GestureTwister>(q, kTrQS, track, 1, 10, 4, nullptr, "TRACK"), "TRACK knob: one row per click, both ways");
        // the list scrolls past the picked track (3) and stays there; an opened panel shows the picked track again
        q.click(kTrQS, 20); p.listsDirty_ = true; go(0.03);
        CHECKF(p.trL_.scroll == 20 && p.brTrack_ == 3, "TRACK scrolls past the picked track (%d, track %d)", p.trL_.scroll, p.brTrack_);
        p.openPanel(1); p.brTrack_ = 3; go(0.03);
        CHECKF(p.trL_.scroll == 2, "an opened panel shows the picked track (%d)", p.trL_.scroll);
        // turned while the panel is closed: nothing; opened again: the next click is one row
        p.echo(kAsOpen, 0); go(0.03);
        q.click(kPrQS, 7);
        p.openPanel(0); p.listsDirty_ = true; go(0.03);
        const int s0 = p.prL_.scroll;
        go(0.03);
        CHECK(p.prL_.scroll == s0, "a turn while the panel was closed scrolls nothing");
        q.click(kPrQS, 1);
        CHECKF(p.prL_.scroll == s0 + 1, "one click, one row (%d -> %d)", s0, p.prL_.scroll);
    }
    std::printf("plugin: %d checks, %d failed\n", checks, fails);
    std::fflush(stdout);
    std::_Exit(fails ? 1 : 0);   // skip the destructors (their threads would send exit colours to nothing)
}
