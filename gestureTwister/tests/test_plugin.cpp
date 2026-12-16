// Plugin tests with a fake paramBridge and a fake Twister port: live writes, loop writes (100 per s, changes only),
// rings (50 per s), colours per state, LEARN, panel assign, state save / load, a second instance, reconnect, exit.
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>
#include <algorithm>

#define private public
#include "../src/GestureTwister.cpp"
#undef private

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
static int f_set(int t, int i, int id, float v) { g_sets.push_back({t, i, id, v, g_now}); g_vals[{t, i, id}] = v; return 1; }
static int f_get(int t, int i, int id, float* v) { auto it = g_vals.find({t, i, id}); *v = it == g_vals.end() ? 0.25f : it->second; return 0; }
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
    p.setNormalised(kPrPage, 0.6f); run(p, 8.063, 8.075);
    CHECK(p.prL_.scroll == 9 && near(p.getNormalised(kPrPage), 0.5f), "PARAM PAGE up: 9 rows, knob back to the middle");
    p.setNormalised(kPrPage, 0.7f); run(p, 8.076, 8.088);
    p.setNormalised(kPrPage, 0.4f); run(p, 8.089, 8.101);
    CHECK(p.prL_.scroll == 9, "PARAM PAGE down: 9 rows");
    p.setNormalised(kPrQS, 0.6f); run(p, 8.102, 8.114);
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
    std::printf("plugin: %d checks, %d failed\n", checks, fails);
    std::fflush(stdout);
    std::_Exit(fails ? 1 : 0);   // skip the destructors (their threads would send exit colours to nothing)
}
