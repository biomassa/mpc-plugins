// Plugin tests with a fake paramBridge: mirrors, the ASSIGN panel, centres, sends, LEARN, the canvas, note LEARN, state.
#include <thread>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <tuple>
#include <vector>
#include <algorithm>

#define private public
#include "../../common/tests/fake_inserts.h"
#include "../../common/tests/cv_list_test.h"
#include "../src/DriftMod.cpp"
#undef private
#include "../../common/tests/mpc_qlink.h"

static int fails = 0, checks = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)
#define CHECKF(c, ...) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)
static bool near(double a, double b, double e = 1e-3) { return std::fabs(a - b) <= e; }

// ---- fake paramBridge: tracks 1 plugin percSeq (3 params), 2 drum, 3 keygroup, 4 plugin driftMod ----
struct Set { int track, inst, id; float v; };
static std::vector<Set> g_sets;
static std::map<std::tuple<int, int, int>, float> g_vals;
static int g_watchArmed = 0, g_pollReady = 0;
static int g_wTr, g_wIn, g_wId;
static int g_setFail = 0;   // review DM-1: the next n set() calls find the queue full (return 0, nothing queued)
static std::mutex g_setM;   // review DM-2: the send thread calls set()
static int f_set(int t, int i, int id, float v) { std::lock_guard<std::mutex> l(g_setM); if (g_setFail > 0) { --g_setFail; return 0; } g_sets.push_back({t, i, id, v}); g_vals[{t, i, id}] = v; return 1; }
static int f_get(int t, int i, int id, float* v) { auto it = g_vals.find({t, i, id}); *v = it == g_vals.end() ? 0.25f : it->second; return 0; }
static int f_count() { return 4; }
static std::atomic<bool> g_slowCount{false};   // review DM-2: track_count blocks 400 ms (a slow paramBridge call)
static int f_countSlow() { if (g_slowCount.load()) std::this_thread::sleep_for(std::chrono::milliseconds(400)); return 4; }
static int f_info(int t, char* ty, int tl, char* pl, int pll)
{
    const char* T[4] = {"plugin", "drum", "keygroup", "plugin"};
    const char* P[4] = {"percSeq", "", "", "driftMod"};
    if (t < 1 || t > 4) return -1;
    std::snprintf(ty, (size_t)tl, "%s", T[t - 1]); std::snprintf(pl, (size_t)pll, "%s", P[t - 1]);
    return 0;
}
static int f_pcount(int t) { return t == 1 ? 3 : (t == 4 ? 724 : -1); }
static int f_pname(int t, int k, char* o, int ol) { const char* n[3] = {"Swing", "Max Steps", "Restart"}; std::snprintf(o, (size_t)ol, "%s", t == 1 && k < 3 ? n[k] : "x"); return 0; }
static int f_tcount() { return 3; }
static int f_tentry(int i, int* id, const char** nm, int* lo, int* hi)
{
    static const int ids[3] = {513, 518, 1100};
    static const char* n[3] = {"Tuning", "Level", "Filter Cutoff"};
    *id = ids[i]; if (nm) *nm = n[i]; if (lo) *lo = 0; if (hi) *hi = 1; return 0;
}
static int f_display(int, int, int, float v, char* o, int ol) { std::snprintf(o, (size_t)ol, "D%.2f", v); return 0; }
static int f_wbegin() { g_watchArmed = 1; return 10; }
static int f_wpoll(int* t, int* i, int* id, float* v) { if (!g_pollReady) return 0; g_pollReady = 0; *t = g_wTr; *i = g_wIn; *id = g_wId; *v = 0.7f; return 1; }
static void f_wend() { g_watchArmed = 0; }
static int f_pname3(int id, char* o, int ol, int*, int*)
{
    if (id >= 2000 && id < 2008) { std::snprintf(o, (size_t)ol, "Layer %d Level", id - 1999); return 0; }
    if (id == 1100) { std::snprintf(o, (size_t)ol, "Filter Cutoff"); return 0; }
    return -1;
}
static PbApi g_api = {3, f_set, f_get, f_count, f_info, f_pcount, f_pname, f_tcount, f_tentry, f_display, f_wbegin, f_wpoll, f_wend, f_pname3};

static std::string mxt(DriftMod& p, int i) { std::string s; p.formatValue(i, p.get(i), s); return s; }
static void ticks(DriftMod& p, int n) { static int t = 0; for (int k = 0; k < n; ++k) p.ctlTick(++t); }
// The MPC turns a Q-Link on its own copy of the value: 1/128 per click, and it does not take over the plugin's writes while
// the knob turns (measured 2026-12-22 with a logging build on the MPC One G2: after the helper went back to 0.5 the MPC
// went on from its old count). A model of that: one counter per helper; adopt = the MPC takes over the plugin's value
// after a still pause (seen once on the MPC; another time it did not).
struct MpcQlink : mpcq::Qlink<DriftMod>
{
    MpcQlink(DriftMod& d) : mpcq::Qlink<DriftMod>(d, [&d] { ticks(d, 1); }) {}
};
// MATRIX (user 2026-12-16/17): a double tap on shown row r's TARGET cell toggles its open parameter
static void openRow(DriftMod& p, int r) { p.set(mxr(r, rOpenTgt), p.getBool(mxr(r, rOpenTgt)) ? 0.0f : 1.0f); ticks(p, 1); }

// API 6 (paramBridge 0.7.0) for the LAYER lists (user 2026-12-16): a drum pad's own parameters (Tuning 513 in the pad
// list, Mute Group 700 per pad), and two layer families: Play Offset (990 / 991) and Level (1039 / 1040)
static int f_pname6(int id, char* o, int ol, int*, int*)
{
    const char* n = id == 513 ? "Tuning" : id == 700 ? "Mute Group" : id == 990 ? "Layer 1 Play Offset" : id == 991 ? "Layer 2 Play Offset"
                  : id == 1039 ? "Layer 1 Level" : id == 1040 ? "Layer 2 Level" : nullptr;
    if (!n) return -1;
    std::snprintf(o, (size_t)ol, "%s", n);
    return 0;
}
static int f_flags6(int id)
{
    if (id == 513) return PB_PF_LISTED | PB_PF_INSTRUMENT;
    if (id == 700) return PB_PF_INSTRUMENT;
    if (id == 990 || id == 991 || id == 1039 || id == 1040) return PB_PF_INSTRUMENT | PB_PF_LAYER;
    return -1;
}
static int f_tcount6() { return 1; }
static int f_tentry6(int, int* id, const char** nm, int* lo, int* hi) { *id = 513; if (nm) *nm = "Tuning"; if (lo) *lo = 0; if (hi) *hi = 1; return 0; }
static int f_auto6(int, int) { return 1; }
static int f_tget6(double* b) { *b = 120.0; return 0; }
static int f_tset6(float) { return 1; }
static int f_seq6() { return 0; }
static int f_stempo6(int, float* b) { *b = 120.0f; return 0; }
static PbApi g_api6 = {6, f_set, f_get, f_count, f_info, f_pcount, f_pname, f_tcount6, f_tentry6, f_display, f_wbegin, f_wpoll, f_wend,
                       f_pname6, f_auto6, f_tget6, f_tset6, f_seq6, f_stempo6, f_flags6};

static void touchSeq(DriftMod& p, int fx, int fy, std::initializer_list<std::pair<float, float>> pts);
// the Q-Links while the TARGET panel is open on the ENV page (user 2026-12-18, as on MATRIX): knob 1 TRACK, 2 PARAM,
// 3 TARGET, 4 LAYER of the active bank (ENV: 13 MODE, 14 TIME, 15 SYNC, 16 SUS POINT); the page values stay
// review DM-1: a value that could not be queued (paramBridge queue full) is sent again, not marked as sent
static void testQueueFull()
{
    DriftMod p;
    p.testSetBridge(&g_api);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    {
        std::lock_guard<std::mutex> l(p.slotM_);
        p.slots_[0].t = {1, 256, 4100}; p.slots_[0].centre = 0.3f; p.slots_[0].c = dmx::RowCfg();   // no SOURCE: a constant 0.3
    }
    p.rowsChanged();
    g_sets.clear();
    g_setFail = 1000;
    ticks(p, 3);
    g_setFail = 0;
    ticks(p, 3);
    bool got = false;
    for (auto& e : g_sets) if (e.id == 4100 && near(e.v, 0.3)) got = true;
    CHECK(got, "DM-1: the value lost to a full queue arrives when the queue has room");
    // review DM-16: a 1/1000 dead band; the ends always arrive
    auto centre = [&](float c) { { std::lock_guard<std::mutex> l(p.slotM_); p.slots_[0].centre = c; } p.rowsChanged(); g_sets.clear(); ticks(p, 3); return g_sets.size(); };
    CHECK(centre(0.3004f) == 0, "DM-16: a change below 0.001 is not sent");
    CHECK(centre(0.3012f) >= 1, "DM-16: a change of 0.001 or more is sent");
    centre(0.9995f);
    CHECK(centre(1.0f) >= 1, "DM-16: the end value 1 always goes out");
}
// review DM-2: the modulation goes on while the control thread waits in a slow paramBridge call (here POPULATE's
// track_count, 400 ms): the sends run on their own thread
static void testSendThread()
{
    PbApi api = g_api; api.track_count = f_countSlow;
    DriftMod p;
    p.prepare(44100, 128);
    p.reset();
    p.testSetBridgeLive(&api);
    p.set(lp(0, lGate), 2); p.set(lp(0, lRate), 0.9f);   // LFO 1 ALWAYS, fast
    {
        std::lock_guard<std::mutex> l(p.slotM_);
        p.slots_[0].t = {1, 256, 4100}; p.slots_[0].centre = 0.0f;
        p.slots_[0].c = dmx::RowCfg(); p.slots_[0].c.src = (uint8_t)(kEnv + 1); p.slots_[0].c.amt = 0.5f;   // SOURCE LFO 1 (not clipped)
    }
    p.rowsChanged();
    static float l[128], r[128]; float* o[2] = {l, r};
    auto audio = [&](int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end)
        {
            mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
            p.process(c);
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
    };
    auto count = [&] { std::lock_guard<std::mutex> lk(g_setM); int n = 0; for (auto& e : g_sets) n += e.id == 4100; return n; };
    audio(200);
    p.set(up(uAsOpen), 1); audio(60);   // POPULATE works in the open panel
    g_slowCount.store(true);
    p.set(up(uAsPopulate), 1);
    audio(60);   // the control thread is now inside track_count
    const int n0 = count();
    audio(250);
    const int n1 = count();
    g_slowCount.store(false);
    audio(300);
    std::printf("   DM-2: %d sends in 250 ms while the control thread waits\n", n1 - n0);
    CHECK(n1 - n0 >= 10, "DM-2: sends go on while the control thread waits");
}
// API 9 (2026-12-20): the PARAM list offers only what paramBridge's safe lists allow: on a drum pad the PAD_OK ids,
// at Prog the drum program ids. The fake: API 6's registry with the bits; g9TuningSafe = false takes Tuning off.
static bool g9TuningSafe = true;
static int f_pname9(int id, char* o, int ol, int* lo, int* hi)
{
    if (id == 1110) { std::snprintf(o, (size_t)ol, "Global Semi Tune"); return 0; }
    return f_pname6(id, o, ol, lo, hi);
}
static int f_flags9(int id)
{
    if (id == 1110) return PB_PF_PROG_DRUM_OK;
    const int f = f_flags6(id);
    if (f < 0 || (id == 513 && !g9TuningSafe)) return f;
    return (f & PB_PF_INSTRUMENT) ? f | PB_PF_PAD_OK | PB_PF_KEYGROUP_OK : f;
}
static void testSafeLists9()
{
    static PbApi a9 = g_api6;
    a9.version = 9; a9.param_flags = f_flags9; a9.param_name = f_pname9;
    DriftMod p;
    p.testSetBridge(&a9);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    p.set(up(uEAdd), 1); ticks(p, 1);
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    auto names = [&] { std::string s; for (auto& e : p.prEntries_) s += e.name + "|"; return s; };
    p.brTrack_ = 2; p.targetFromSlot(); p.set(up(uAsTarget), 128); p.set(kAsLayer, 0); p.listsDirty_ = true; ticks(p, 2);   // drum, Prog
    std::printf("   API 9 Prog list: %s\n", names().c_str());
    CHECK(names() == "Global Semi Tune|", "API 9: Prog lists paramBridge's drum program ids");
    p.set(up(uAsTarget), 5); p.listsDirty_ = true; ticks(p, 2);   // A06, LAYER 0
    std::printf("   API 9 pad list: %s\n", names().c_str());
    CHECK(names() == "Tuning|Mute Group|", "API 9: a pad: its safe ids");
    g9TuningSafe = false;
    p.kbd_.text = ""; p.set(up(uAsTarget), 6); p.listsDirty_ = true; ticks(p, 2);   // A07: the list is made again
    std::printf("   API 9 pad list without Tuning: %s\n", names().c_str());
    CHECK(names() == "Mute Group|", "API 9: an id off the pad list is not offered");
    g9TuningSafe = true;
}
// review DM-3: the PARAM list is made again only when what it shows changes, not for a scroll step
static void testListCache()
{
    DriftMod p;
    p.testSetBridge(&g_api6);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    p.set(up(uEAdd), 1); ticks(p, 1);
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    p.brTrack_ = 4; p.targetFromSlot(); p.listsDirty_ = true; ticks(p, 1);   // the plugin track with 724 parameters
    const unsigned b0 = p.entriesBuilds_;
    const size_t n0 = p.prEntries_.size();
    for (int k = 0; k < 5; ++k) { p.prL_.scroll = k; p.listsDirty_ = true; ticks(p, 1); }
    CHECK(p.entriesBuilds_ == b0 && p.prEntries_.size() == n0 && n0 > 100, "DM-3: scroll steps reuse the list");
    p.brTrack_ = 1; p.targetFromSlot(); p.listsDirty_ = true; ticks(p, 1);
    CHECK(p.entriesBuilds_ == b0 + 1, "DM-3: another track makes it again");
    p.kbd_.text = "S"; p.listsDirty_ = true; ticks(p, 1);
    CHECK(p.entriesBuilds_ == b0 + 2, "DM-3: a search key makes it again");
}
static void testPageQlinks()
{
    DriftMod p;
    p.testSetBridge(&g_api6);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    const int* q = DriftMod::kQlEnv;
    CHECK(q[12] == qh(qhEnv0) && q[13] == qh(qhEnv0 + 1) && q[14] == qh(qhEnv0 + 2) && q[15] == qh(qhEnv0 + 3),
          "dm_qlinks.h: ENV Q-Links 13-16 turn the centred helpers");
    MpcQlink m{p};
    auto turn = [&](int i, int d) { m.click(i, d); };   // d clicks, as the MPC sends them
    p.set(up(uEAdd), 1); ticks(p, 1);
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    p.brTrack_ = 4; p.targetFromSlot(); p.listsDirty_ = true; ticks(p, 1);   // the plugin track with 724 parameters
    const float t0 = p.getNormalised(up(uMTime)), m0 = p.getNormalised(up(uMMode)), y0 = p.getNormalised(up(uMESync)), u0 = p.getNormalised(up(uMSus));
    const int ei = envOfE(0);
    const float rt0 = p.getNormalised(ep(ei, eTime));
    const int s0 = p.prL_.scroll;
    CHECK(p.prL_.maxScroll() > 2, "a long PARAM list");
    turn(q[13], 1);
    CHECK(p.prL_.scroll == s0 + 1, "Q-Link 14 right: PARAM one row down");
    turn(q[13], -1);
    CHECK(p.prL_.scroll == s0, "Q-Link 14 left: PARAM one row up");
    CHECK(p.getNormalised(up(uMTime)) == t0 && p.getNormalised(ep(ei, eTime)) == rt0, "TIME (mirror and ENV 1 Time) keep their values");
    // TARGET and LAYER on the drum track, pad A01
    p.brTrack_ = 2; p.targetFromSlot(); ticks(p, 1);
    p.set(up(uAsTarget), 0); ticks(p, 1);
    p.listsDirty_ = true; ticks(p, 1);
    CHECK(p.getBool(up(uTargetOn)) && p.getBool(kLayerOn) && p.getInt(kAsLayer) == 0, "the drum pad A01: TARGET and LAYER shown");
    turn(q[14], 1);
    CHECK(p.getInt(up(uAsTarget)) == 1 && p.getNormalised(up(uMESync)) == y0 && !p.getBool(ep(ei, eSync)), "Q-Link 15: TARGET A01 -> A02; SYNC stays");
    turn(q[15], 1);
    CHECK(p.getInt(kAsLayer) == 1 && p.getNormalised(up(uMSus)) == u0, "Q-Link 16: LAYER Pad -> Layer 1; SUS POINT stays");
    turn(q[14], -1);
    CHECK(p.getInt(up(uAsTarget)) == 0 && !p.getBool(ep(ei, eSync)), "Q-Link 15 left with SYNC at OFF: TARGET A02 -> A01 (both directions)");
    turn(q[15], -1);
    CHECK(p.getInt(kAsLayer) == 0, "Q-Link 16 left: LAYER back to Pad");
    const int tr0 = p.brTrack_, tg0 = p.getInt(up(uAsTarget)), ly0 = p.getInt(kAsLayer), ps0 = p.prL_.scroll;
    turn(q[12], 1);
    CHECK(p.getNormalised(up(uMMode)) == m0 && p.getInt(up(uAsTarget)) == tg0 && p.getInt(kAsLayer) == ly0 && p.prL_.scroll == ps0 && p.brTrack_ == tr0,
          "Q-Link 13 (TRACK, 4 tracks fit the list): MODE stays, nothing else moves");
    // panel closed: the helpers turn their controls, both ways, by a step (choice) or by the turn (TIME)
    p.set(up(uAsOpen), 0); ticks(p, 1);
    turn(q[12], 1);
    CHECK(p.getInt(ep(ei, eMode)) == 1, "panel closed: Q-Link 13 MODE ONE -> SUS");
    turn(q[12], -1);
    CHECK(p.getInt(ep(ei, eMode)) == 0, "Q-Link 13 left: SUS -> ONE");
    p.notify_[up(uMMode)].store(false);
    m.click(q[12], 1, false);
    p.helperPass();
    CHECK(p.notify_[up(uMMode)].load(), "a helper turn tells the MPC that MODE changed (measured: else the screen showed the old choice)");
    ticks(p, 1); turn(q[12], -1);
    turn(q[12], -1);
    CHECK(p.getInt(ep(ei, eMode)) == 0, "Q-Link 13 left at ONE: stays (the first choice)");
    turn(q[14], 1);
    CHECK(p.getBool(ep(ei, eSync)), "Q-Link 15: SYNC OFF -> ON");
    turn(q[14], -1);
    const float tm = p.getNormalised(up(uMTime));
    turn(q[13], 3);
    CHECK(near(p.getNormalised(up(uMTime)), tm + 3.0f / 128.0f, 1e-4), "Q-Link 14: TIME moves by the turn (3 clicks of 1/128)");
    turn(q[13], -3);
    CHECK(near(p.getNormalised(up(uMTime)), tm, 1e-4), "Q-Link 14 back: TIME as before");
    std::string tx, tt;
    p.formatValue(q[13], p.get(q[13]), tx); p.formatValue(up(uMTime), p.get(up(uMTime)), tt);
    CHECK(tx == tt && !tx.empty(), "the helper shows its control's value text");
    // the same knobs on MATRIX (row 1's Q-Links 15 / 16; the code is shared)
    openRow(p, 0);
    p.brTrack_ = 2; p.targetFromSlot(); ticks(p, 1);
    p.set(up(uAsTarget), 0); ticks(p, 1);
    p.listsDirty_ = true; ticks(p, 1);
    p.setNormalised(mxr(0, rTgtStep), 0.5f + 1.0f / 128); ticks(p, 1);
    CHECK(p.getInt(up(uAsTarget)) == 1, "MATRIX, panel open: Q-Link 15 steps TARGET");
    p.set(kAsLayer, 2); ticks(p, 1);
    p.setNormalised(mxr(0, rVamt), p.getNormalised(mxr(0, rVamt)) - 0.1f); ticks(p, 1);   // VIA AMT is 100: only left moves
    CHECK(p.getInt(kAsLayer) == 1, "MATRIX: Q-Link 16 left: LAYER 2 -> 1");
}
// every centred Q-Link helper of the ENV, LFO and MSEG pages and the MATRIX rows (user 2026-12-18): panel closed, a
// turn right then left moves its control and back; panel open on that page: PARAM scrolls (knob position 2 of a bank)
// and no page control moves
// a turn up and the same turn down give back the start value (user 2026-12-22; driftMod 0.3.0 counted clicks twice:
// 5 clicks up +0.086, 5 down -0.070 on the MPC, should be 0.039 each)
static void testHelperMpcCount()
{
    DriftMod p;
    p.testSetBridge(&g_api6);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    MpcQlink m{p};
    const int h = qh(qhLfo0 + 8), c = p.qhControl(h);   // RELEASE
    const float v0 = p.getNormalised(c);
    m.click(h, 5); ticks(p, 3);
    const float v1 = p.getNormalised(c);
    m.click(h, -5); ticks(p, 3);
    const float v2 = p.getNormalised(c);
    std::printf("   RELEASE: 5 clicks up %+.5f (should be %+.5f), 5 down: %.5f -> %.5f\n", v1 - v0, 5.0 / 128.0, v0, v2);
    CHECK(near(v1 - v0, 5.0 / 128.0, 1e-4) && near(v2, v0, 1e-4), "RELEASE: 5 clicks up = +5/128, 5 clicks down = back to the start");
    // near the end of the helper (more than 50 clicks one way) and still for a while: back to 0.5; the count stays right
    // whether the MPC takes the 0.5 over or not
    for (int adopt = 0; adopt < 2; ++adopt)
    {
        const float s0 = p.getNormalised(c);
        m.click(h, 52); ticks(p, 120);
        const bool reset = p.getNormalised(h) == 0.5f;
        if (adopt) m.adopt(h);
        m.click(h, -52); ticks(p, 3);
        std::printf("   52 up, still, 52 down (MPC %s the reset): %.5f -> %.5f, helper reset %d\n", adopt ? "takes over" : "does not take over",
                    s0, p.getNormalised(c), (int)reset);
        CHECK(reset && near(p.getNormalised(c), s0, 1e-4), "52 clicks up, still, 52 down: helper reset to 0.5, back to the start");
    }
}
// the TARGET panel's knobs and Q-Link 15 as the MPC turns them (common/tests/mpc_qlink.h), up and back
static void testListKnobsMpcCount()
{
    DriftMod p;
    static PbApi big = g_api6;   // 40 tracks, all plugins with 400 parameters
    big.track_count = [] { return 40; };
    big.track_info = [](int t, char* ty, int tl, char* pl, int pll) {
        if (t < 1 || t > 40) return -1;
        std::snprintf(ty, (size_t)tl, "plugin"); std::snprintf(pl, (size_t)pll, "Px"); return 0; };
    big.plug_param_count = [](int) { return 400; };
    p.testSetBridge(&big);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    MpcQlink m{p};
    const std::function<void()> still = [&] { ticks(p, 120); };
    openRow(p, 0);
    ticks(p, 2);
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    p.brTrack_ = 4; p.targetFromSlot(); p.listsDirty_ = true; ticks(p, 1);
    CHECK(p.prL_.count == 401 && p.trL_.count == 40, "long lists");
    const std::function<int()> param = [&] { return p.prL_.scroll; }, target = [&] { return p.getInt(up(uAsTarget)); };
    for (int h : {up(uPrQS), qh(qhMx0 + 1)})
        CHECK(mpcq::upAndBack<DriftMod>(m, h, param, 1, 10, 4, still, "PARAM"), "PARAM: one row per click, both ways");
    p.trL_.scroll = 0;
    CHECK(mpcq::upAndBack<DriftMod>(m, up(uTrQS), [&] { return p.trL_.scroll; }, 1, 10, 4, nullptr, "TRACK"), "TRACK: one row per click, both ways");
    // the list scrolls past the picked track (4) and stays there; an opened panel shows the picked track again
    m.click(up(uTrQS), 20); p.listsDirty_ = true; ticks(p, 1);
    CHECK(p.trL_.scroll == 20 && p.brTrack_ == 4, "TRACK scrolls past the picked track");
    p.openPanel(0); ticks(p, 1);
    CHECK(p.trL_.scroll == 3, "an opened panel shows the picked track");
    p.testSetBridge(&g_api6);   // track 2 is a drum track
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    p.brTrack_ = 2; p.targetFromSlot(); ticks(p, 1);
    p.set(up(uAsTarget), 0); ticks(p, 1);
    p.listsDirty_ = true; ticks(p, 1);
    CHECK(mpcq::upAndBack<DriftMod>(m, mxr(0, rTgtStep), target, 1, 10, 4, still, "Q-Link 15"), "MATRIX panel: TARGET one step per click, both ways");
    // a discrete control: two clicks in one pass are two steps
    p.set(up(uAsOpen), 0); ticks(p, 1);
    CHECK(mpcq::upAndBack<DriftMod>(m, qh(qhMx0), [&] { return p.getInt(mxr(0, rSrc)); }, 1, 10, 4, nullptr, "SOURCE"), "MATRIX: SOURCE one step per click, both ways");
}
static void testHelpersAll()
{
    DriftMod p;
    p.testSetBridge(&g_api6);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    MpcQlink m{p};
    auto turn = [&](int i, int d) { m.click(i, d); };   // d clicks, as the MPC sends them
    struct Page { const char* name; const int* q; int assign; };
    const Page pages[3] = {{"ENV", DriftMod::kQlEnv, uEAdd}, {"LFO", DriftMod::kQlLfo, uLAdd}, {"MSEG", DriftMod::kQlMseg, uSAdd}};
    auto ctlOf = [&](int h) { return h >= kQh0 ? p.qhControl(h) : p.msQTarget(h - ms(msQ0)); };
    for (const Page& pg : pages)
    {
        int n = 0;
        for (int k = 0; k < 16; ++k)
        {
            const int h = pg.q[k];
            if (h < 0) continue;
            ++n;
            CHECK(h >= kQh0 || (h >= ms(msQ0) && h < ms(msQ0) + 4), "every Q-Link of the page turns a centred helper");
            CHECK(p.getNormalised(h) == 0.5f, "the helper rests at the middle");
            const int c = ctlOf(h);
            const mpc::Param& pr = p.param(c);
            CHECK(h < kQh0 || p.param(h).name == pr.name, "the helper turns the control it is named after (the MPC shows the name)");
            // start on a step of the control below its top: a discrete control at index n / 2 (0 for two values)
            const int steps = pr.kind == mpc::Param::Kind::Bool ? 1 : (pr.kind == mpc::Param::Kind::Choice ? (int)pr.choices.size() - 1
                              : pr.kind == mpc::Param::Kind::Int ? (int)std::lround(pr.max - pr.min) : 0);
            p.setNormalised(c, steps > 0 ? (float)(steps / 2) / (float)steps : 0.5f); ticks(p, 1);
            const float v0 = p.getNormalised(c);
            turn(h, 1);
            const float v1 = p.getNormalised(c);
            turn(h, -1);
            const float v2 = p.getNormalised(c);
            if (!(v1 > v0 && near(v2, v0, 1e-4)))
                std::printf("  %s Q-Link %d (%s): %.4f -> %.4f -> %.4f\n", pg.name, k + 1, pr.name.c_str(), v0, v1, v2);
            CHECK(v1 > v0 && near(v2, v0, 1e-4), "panel closed: right moves the control up, left moves it back");
        }
        CHECK(n > 0, "the page has Q-Links");
        // the panel open on this page: the PARAM knob (bank position 2) scrolls, the page keeps its values
        p.set(up(pg.assign), 1); ticks(p, 1);
        p.set(up(uAsPopulate), 1); ticks(p, 2);
        p.brTrack_ = 4; p.targetFromSlot(); p.listsDirty_ = true; ticks(p, 1);
        float before[16];
        for (int k = 0; k < 16; ++k) before[k] = pg.q[k] >= 0 ? p.getNormalised(ctlOf(pg.q[k])) : 0.0f;
        int scrolls = 0;
        for (int k = 0; k < 16; ++k)
        {
            if (pg.q[k] < 0) continue;
            const int s0 = p.prL_.scroll;
            turn(pg.q[k], 1);
            if (k % 4 == 1) { CHECK(p.prL_.scroll == s0 + 1, "panel open: the bank's 2nd knob scrolls PARAM"); ++scrolls; }
        }
        CHECK(scrolls > 0, "the page has a PARAM knob");
        bool same = true;
        for (int k = 0; k < 16; ++k) if (pg.q[k] >= 0 && p.getNormalised(ctlOf(pg.q[k])) != before[k]) same = false;
        CHECK(same, "panel open: no page control moved");
        p.set(up(uAsOpen), 0); ticks(p, 1);
    }
    for (int k = 0; k < 12; ++k)
        CHECK(p.param(qh(qhMx0 + k)).name == p.param(p.qhControl(qh(qhMx0 + k))).name && p.qhControl(qh(qhMx0 + k)) == mxr(k / 3, k % 3 == 0 ? rSrc : (k % 3 == 1 ? rAmt : rVamt)),
              "MATRIX helper k: row k / 3, SOURCE / AMT / VIA AMT");
    // MATRIX rows: SOURCE / AMT / VIA AMT helpers
    turn(qh(qhMx0), 1);
    CHECK(p.slotOf(0).c.src == 1, "MATRIX row 1 SOURCE helper: None -> MSEG 1");
    turn(qh(qhMx0), -1);
    CHECK(p.slotOf(0).c.src == 0, "SOURCE helper left: back to None");
    turn(qh(qhMx0), -1);
    CHECK(p.slotOf(0).c.src == 0, "SOURCE helper left at None: stays");
    const float a0 = p.slotOf(1).c.amt;
    turn(qh(qhMx0 + 4), -2);   // row 2 AMT
    CHECK(p.slotOf(1).c.amt < a0, "row 2 AMT helper left: AMT down (from 100, which a plain Q-Link could not go past)");
    turn(qh(qhMx0 + 4), 2);
    CHECK(near(p.slotOf(1).c.amt, a0, 1e-3), "AMT helper right: back to 100");
    openRow(p, 0);
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    p.brTrack_ = 4; p.targetFromSlot(); p.listsDirty_ = true; ticks(p, 1);
    const int s0 = p.prL_.scroll;
    const float am = p.slotOf(0).c.amt;
    turn(qh(qhMx0 + 1), 1);
    CHECK(p.prL_.scroll == s0 + 1 && p.slotOf(0).c.amt == am, "MATRIX panel open: the AMT knob scrolls PARAM, AMT stays");
    turn(qh(qhMx0 + 1), -1);
    CHECK(p.prL_.scroll == s0, "and back up");
    p.set(up(uAsOpen), 0); ticks(p, 1);
}
static void testLayerLists()
{
    DriftMod p;
    p.testSetBridge(&g_api6);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    openRow(p, 0);
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    p.brTrack_ = 2;   // the drum track
    p.targetFromSlot();
    p.set(up(uAsTarget), 0); ticks(p, 1);   // pad A01
    p.listsDirty_ = true; ticks(p, 1);
    CHECK(p.getBool(kLayerOn) && p.targetKnobText_ == "A01" && p.layerText_ == "Pad", "LAYER lists: a drum pad shows LAYER (Pad)");
    CHECK(p.prRowText_[1] == "Tuning" && p.prRowText_[2] == "Mute Group" && p.prRowText_[3].empty(),
          "LAYER Pad: the pad list (513) and the pad's own parameters, no layer parameters");
    p.set(kAsLayer, 2); ticks(p, 2);
    CHECK(p.layerText_ == "Layer 2" && p.prRowText_[1] == "Play Offset" && p.prRowText_[2] == "Level" && p.prRowText_[3].empty(),
          "LAYER Layer 2: the layer parameters once, without 'Layer n'");
    CHECK(p.prEntries_.size() == 2 && p.prEntries_[0].id == 991 && p.prEntries_[1].id == 1040, "LAYER Layer 2: the layer 2 ids");
    p.set(kAsLayer, 9); ticks(p, 2);
    const float H = flist::padHeight(kPrRows);
    auto rowY = [&](int r) { return 1.0f - (r * flist::kPitch + 20) / H; };
    touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(1)}, {0.0f, 0.0f}});   // Play Offset, all layers
    const DriftMod::Slot s = p.slotOf(p.slotIndex());
    CHECK(s.t.track == 2 && s.t.inst == 0 && (s.t.id & DriftMod::kAllLayers) && (s.t.id & (DriftMod::kAllLayers - 1)) == 990
          && s.line1 == "2 drum A01" && s.line2 == "All Layers Play Offset", "LAYER All Layers: the pick moves all layers ('2 drum A01 All Layers Play Offset')");
    p.set(kAsLayer, 1); ticks(p, 2);
    p.set(kSrOpen, 1); ticks(p, 1);
    auto kbdTap = [&](int i) {
        const skbd::KeyBox b = skbd::keyBox(i);
        const float x = (b.x + b.w * 0.5f - skbd::kPadX) / skbd::kPadW, y = 1.0f - (b.y + b.h * 0.5f - skbd::kPadY) / skbd::kPadH;
        for (auto q : {std::make_pair(x, 0.0f), std::make_pair(x, y), std::make_pair(0.0f, y), std::make_pair(0.0f, 0.0f)})
        { p.setNormalised(kKbdX, q.first); p.setNormalised(kKbdY, q.second); ticks(p, 1); }
    };
    kbdTap(8); kbdTap(13);   // O, F
    CHECK(p.prRowText_[1] == "Play Offset" && p.prRowText_[2].empty(), "LAYER Layer 1 + search 'OF': only Play Offset");
}
static void block(DriftMod& p, std::vector<mpc::MidiEvent> ev = {})
{
    float l[128] = {}, r[128] = {};
    float* o[2] = {l, r};
    mpc::ProcessContext c;
    c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size(); c.sampleRate = 44100;
    p.process(c);
}
static void touchSeq(DriftMod& p, int fx, int fy, std::initializer_list<std::pair<float, float>> pts)
{
    for (auto& q : pts) { p.setNormalised(up(fx), q.first); p.setNormalised(up(fy), q.second); ticks(p, 1); }
}

// the same for a touch pad given by its parameter index (the MATRIX picker)
static void touchAbs(DriftMod& p, int ix, int iy, std::initializer_list<std::pair<float, float>> pts)
{
    for (auto& q : pts) { p.setNormalised(ix, q.first); p.setNormalised(iy, q.second); ticks(p, 1); }
}

static void blockT(DriftMod& p, bool playing, double ppq)
{
    float l[128] = {}, r[128] = {};
    float* o[2] = {l, r};
    mpc::ProcessContext c;
    c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
    c.transport.valid = true; c.transport.playing = playing; c.transport.ppqValid = true; c.transport.tempoValid = true;
    c.transport.bpm = 120.0; c.transport.ppqPos = ppq; c.transport.timeSigNumerator = 4; c.transport.timeSigDenominator = 4;
    p.process(c);
}
// user 2026-12-12: SESSIONS
static void testSessions()
{
    DriftMod s;
    s.testSetBridge(&g_api);
    ticks(s, 1);
    { std::lock_guard<std::mutex> l(s.slotM_); s.slots_[0].t.track = 1; s.slots_[0].t.inst = 256; s.slots_[0].t.id = 4097; s.slots_[0].centre = 0.3f; }
    s.set(lp(0, lRate), 3.0f); s.set(lp(0, lNote), 60);
    { const float x[2] = {0.0f, 1.0f}, y[2] = {0.4f, 0.4f}; s.envWrite(envOfE(0), 2, x, y); }
    ticks(s, 1);
    // (1) a switch stores the playing session and loads the new one; targets, centres and pad notes stay
    s.set(kSesP, 2); ticks(s, 1); blockT(s, false, 0.0); ticks(s, 1);
    CHECK(s.cur_ == 1 && near(s.get(lp(0, lRate)), s.param(lp(0, lRate)).def) && s.envStore_[envOfE(0)].n == 3, "switch to session 2: its default settings");
    CHECK(s.getInt(lp(0, lNote)) == 60 && s.slotOf(0).t.id == 4097 && near(s.slotOf(0).centre, 0.3), "switch: pad notes, targets and centres stay");
    s.set(kSesP, 1); ticks(s, 1); blockT(s, false, 0.0); ticks(s, 1);
    CHECK(s.cur_ == 0 && near(s.get(lp(0, lRate)), 3.0) && s.envStore_[envOfE(0)].n == 2 && near(s.envStore_[envOfE(0)].y[0], 0.4), "back to session 1: its settings and points");
    // (2) the knob waits for the bar line while playing; at once while stopped
    s.set(kSesP, 3); ticks(s, 1);
    blockT(s, true, 1.0); ticks(s, 1);
    CHECK(s.cur_ == 0 && s.getInt(kSesWait) == 3, "playing: session 3 waits (blue) for the bar line");
    blockT(s, true, 3.999); ticks(s, 1);
    CHECK(s.cur_ == 2 && s.getInt(kSesCur) == 2 && s.getInt(kSesWait) == 0, "the bar line: session 3 plays");
    // (3) COPY (one touch), PASTE and CLEAR modes (user 2026-12-15): a bit button pastes into / clears its bit, no switch
    s.set(kSesP, 1); ticks(s, 1); blockT(s, false, 0.0); ticks(s, 1);
    s.set(kSesCopy, 1); ticks(s, 1);
    s.set(kSesP, 4); ticks(s, 1); blockT(s, false, 0.0); ticks(s, 1);
    CHECK(s.cur_ == 3 && near(s.get(lp(0, lRate)), s.param(lp(0, lRate)).def), "session 4 starts at the default settings");
    s.set(kSesPaste, 1); ticks(s, 1);
    CHECK(s.getBool(kSesPaste), "PASTE: a touch switches PASTE mode on");
    s.set(kSesPick, 4); ticks(s, 1);
    CHECK(s.cur_ == 3 && near(s.get(lp(0, lRate)), 3.0) && s.envStore_[envOfE(0)].n == 2, "PASTE mode, the playing bit tapped: the copy, at once");
    s.set(kSesPick, 6); ticks(s, 1); blockT(s, false, 0.0); ticks(s, 1);
    {
        const std::vector<int>& ix = DriftMod::sesIdx();
        size_t kr = 0;
        while (kr < ix.size() && ix[kr] != lp(0, lRate)) ++kr;
        std::lock_guard<std::mutex> l(s.sesM_);
        CHECK(s.cur_ == 3 && kr < ix.size() && near(s.sessions_[5].v[kr], s.param(lp(0, lRate)).toNormalised(3.0f)),
              "PASTE mode, bit 6 tapped: it gets the copy (LFO 1 Rate 3 Hz), no switch");
    }
    s.set(kSesClear, 1); ticks(s, 1);
    CHECK(s.getBool(kSesClear) && !s.getBool(kSesPaste), "CLEAR mode on switches PASTE mode off");
    s.set(kSesPick, 4); ticks(s, 1);
    CHECK(near(s.get(lp(0, lRate)), s.param(lp(0, lRate)).def) && s.envStore_[envOfE(0)].n == 3, "CLEAR mode, the playing bit tapped: default settings");
    s.set(kSesClear, 0); ticks(s, 1);
    {   // paste / clear feedback (user 2026-12-16): the tapped tile flashes for 1 s (Bit Flash: bit / bit + 32)
        const auto ms = [](int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); };
        ms(1200); ticks(s, 1);   // an earlier tap's flash is over
        CHECK(s.getInt(kBitFlash) == 0, "flash: none before the test");
        { std::lock_guard<std::mutex> l(DriftMod::sesCopyM()); DriftMod::sesCopyValid() = false; }   // an empty clipboard
        s.set(kSesPaste, 1); ticks(s, 1);
        s.set(kSesPick, 8); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 0, "flash: a PASTE with an empty clipboard does not flash");
        s.set(kSesCopy, 1); ticks(s, 1);
        s.set(kSesPick, 8); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 8, "flash: PASTE into bit 8 flashes lime (8)");
        ms(700); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 8, "flash: still on after 0.7 s");
        ms(500); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 0, "flash: off after 1 s");
        s.set(kSesClear, 1); ticks(s, 1);
        s.set(kSesPick, 9); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 9 + kSessions, "flash: CLEAR of bit 9 flashes red (41)");
        s.set(kSesClear, 0); ms(1200); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 0, "flash: the red flash is off after 1 s");
        s.set(kBitFlash, 7); ticks(s, 1);   // as a project saved during a flash brings it back
        ms(500); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 7, "flash: a flash from a project stays on at first");
        ms(700); ticks(s, 1);
        CHECK(s.getInt(kBitFlash) == 0, "flash: ... and goes off 1 s after it was first seen");
    }
    // (4) the saved state keeps all 32 sessions; an older project loads into session 1, 2-32 default
    s.set(kSesP, 1); ticks(s, 1); blockT(s, false, 0.0); ticks(s, 1);
    std::vector<uint8_t> st;
    s.saveExtraState(st);
    const std::vector<int>& ix = DriftMod::sesIdx();
    size_t kr = 0;
    while (kr < ix.size() && ix[kr] != lp(0, lRate)) ++kr;
    DriftMod q;
    q.testSetBridge(&g_api);
    q.loadExtraState(st.data(), st.size());
    q.ctlTick(1);
    CHECK(q.cur_ == 0 && near(q.sessions_[1].v[kr], s.param(lp(0, lRate)).toNormalised(s.param(lp(0, lRate)).def)) && q.sessions_[3].env[0].n == 3,
          "state: the stored sessions come back (session 2 default, session 4 cleared)");
    // the split (user 2026-12-13): an older state (version 1-3) is not read; no projects to keep yet
    std::vector<uint8_t> v1(st.begin(), st.end());
    v1[0] = 3;
    DriftMod o;
    o.testSetBridge(&g_api);
    o.loadExtraState(v1.data(), v1.size());
    o.ctlTick(1);
    CHECK(!o.slotOf(0).t.on(), "an older state is ignored (the defaults stay)");
}

// review PB-15 (user 2026-12-19): a target follows its track by name; nothing is sent while the track is gone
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
static void testTrackKeys()
{
    static PbApi a8 = g_api6;
    a8.version = 8; a8.track_count = f8_count; a8.track_info = f8_info; a8.track_name = f8_name;
    a8.plug_param_count = [](int) { return 3; };
    a8.plug_param_name = [](int, int k, char* o, int ol) { const char* n[3] = {"Swing", "Max Steps", "Restart"}; std::snprintf(o, (size_t)ol, "%s", n[k % 3]); return 0; };
    a8.plug_param_automatable = [](int, int) { return 1; };
    g_ftr = {{"Drum 001", "drum", "", 1}, {"MIDI 001", "midi", "", 2}, {"Plugin 001", "plugin", "percSeq", 3}};
    DriftMod p;
    p.testSetBridge(&a8);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    p.populateReq_ = true; p.fetchPass();
    p.asRow_ = 0; p.brTrack_ = 3;
    p.buildEntriesNow(p.prEntries_);
    p.pickParam(2);   // Max Steps of track 3
    auto setCentre = [&](float c) { { std::lock_guard<std::mutex> l(p.slotM_); p.slots_[0].centre = c; p.slots_[0].c = dmx::RowCfg(); } p.rowsChanged(); };
    auto setsTo = [&](int track) { std::lock_guard<std::mutex> l(g_setM); int n = 0; for (auto& e : g_sets) n += e.track == track && e.id == PB_PLUG_ID_BASE + 1; return n; };
    auto line = [&] { std::string l1, l2; p.mxTarget(0, l1, l2); return l1; };
    setCentre(0.3f);
    { std::lock_guard<std::mutex> l(g_setM); g_sets.clear(); }
    ticks(p, 3);
    CHECKF(setsTo(3) >= 1 && line() == "3 percSeq", "PB-15: sends to track 3 ('%s')", line().c_str());
    // track 2 deleted: the target is now track 2
    g_ftr.erase(g_ftr.begin() + 1);
    ticks(p, 60);
    { std::lock_guard<std::mutex> l(g_setM); g_sets.clear(); }
    setCentre(0.4f); ticks(p, 3);
    CHECKF(setsTo(2) >= 1 && setsTo(3) == 0 && line() == "2 percSeq", "PB-15: after the delete: track 2 ('%s')", line().c_str());
    CHECKF(p.trackName_[1] == "percSeq" && p.trackCount_ == 2 && p.plugNames_[1].size() == 3, "PB-15: the TRACK / PARAM lists follow the delete ('%s', %d tracks)", p.trackName_[1].c_str(), p.trackCount_);
    // its track deleted: nothing sent, "? Plugin 001"; back (a new id): the value goes out
    g_ftr.erase(g_ftr.begin() + 1);
    ticks(p, 60);
    { std::lock_guard<std::mutex> l(g_setM); g_sets.clear(); }
    setCentre(0.5f); ticks(p, 3);
    { std::lock_guard<std::mutex> l(g_setM); CHECKF(g_sets.empty() && line() == "? Plugin 001", "PB-15: gone: %d sets, '%s'", (int)g_sets.size(), line().c_str()); }
    g_ftr.push_back({"Plugin 001", "plugin", "percSeq", 77});
    ticks(p, 60);
    CHECKF(setsTo(2) >= 1 && line() == "2 percSeq", "PB-15: back: track 2 ('%s')", line().c_str());
    // the table travels with the project: reloaded where the track is track 1
    std::vector<uint8_t> st;
    p.saveExtraState(st);
    g_ftr = {{"Plugin 001", "plugin", "percSeq", 500}, {"Drum 001", "drum", "", 501}};
    DriftMod q;
    q.testSetBridge(&a8);
    q.prepare(44100, 128);
    q.loadExtraState(st.data(), st.size());
    q.reset();
    { std::lock_guard<std::mutex> l(g_setM); g_sets.clear(); }
    ticks(q, 60);
    { std::lock_guard<std::mutex> l(g_setM); int n1 = 0; for (auto& e : g_sets) n1 += e.track == 1 && e.id == PB_PLUG_ID_BASE + 1; CHECKF(n1 >= 1, "PB-15: reloaded: track 1 by name (%d sets)", n1); }
}

// insert effects as targets (user 2026-12-26; paramBridge API 10): the lists, a pick, the sends, pause and resume when the
// effect changes, LEARN, the saved project
static void testInserts()
{
    static PbApi a10 = g_api6;
    a10.track_info = [](int t, char* ty, int tl, char* pn, int pl) { if (t < 1 || t > 3) return -1; const char* T[3] = {"drum", "plugin", "audio"}; std::snprintf(ty, (size_t)tl, "%s", T[t - 1]); std::snprintf(pn, (size_t)pl, "%s", t == 2 ? "percSeq" : ""); return 0; };
    a10.track_count = [] { return 3; };
    a10 = fakefx::make(a10, 3);
    fakefx::g_masters = {{"submix", "Submix 1"}, {"return", "Return 1"}, {"main", "Output 1/2"}};
    fakefx::g_fx[{1, 1}] = {"vastFX", 4};
    fakefx::g_fx[{1, 3}] = {"AIR Delay", 3};
    fakefx::g_fx[{5, 1}] = {"AIR Reverb", 3};
    DriftMod p;
    p.testSetBridge(&a10);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    p.populateReq_ = true; p.openPanel(0); ticks(p, 2);
    CHECKF(mxt(p, up(uTrRow0)) == "1 drum" && mxt(p, up(uTrRow0 + 1)) == "2 percSeq" && mxt(p, up(uTrRow0 + 2)) == "3 audio" && mxt(p, up(uTrRow0 + 3)) == "Return 1" && p.trackCount_ == 4,
           "inserts: the TRACK rows: 3 tracks, then the return with an effect ('%s', %d rows)", mxt(p, up(uTrRow0 + 3)).c_str(), p.trackCount_);
    // TARGET: after Prog the loaded inserts, the empty one skipped, both ways
    p.set(up(uAsTarget), 128); ticks(p, 1);
    p.set(up(uAsTarget), 129); ticks(p, 1);
    CHECKF(p.getInt(up(uAsTarget)) == 130 && mxt(p, up(uAsTarget)) == "Insert 1 vastFX", "inserts: TARGET after Prog ('%s')", mxt(p, up(uAsTarget)).c_str());
    p.set(up(uAsTarget), 131); ticks(p, 1);
    CHECKF(mxt(p, up(uAsTarget)) == "Insert 3 AIR Delay", "inserts: the empty insert 2 is skipped ('%s')", mxt(p, up(uAsTarget)).c_str());
    p.set(up(uAsTarget), 133); ticks(p, 1);
    CHECK(p.getInt(up(uAsTarget)) == 132, "inserts: the last loaded insert is the end");
    p.set(up(uAsTarget), 131); ticks(p, 1);
    CHECK(p.getInt(up(uAsTarget)) == 130, "inserts: back over the empty one");
    p.buildEntries(p.prEntries_);
    CHECKF(p.prEntries_.size() == 3 && p.prEntries_[0].name == "FxPar 0" && p.prEntries_[1].name == "FxPar 2", "inserts: PARAM lists what can be automated (%d)", (int)p.prEntries_.size());
    p.pickParam(2);   // FxPar 2
    auto line = [&](DriftMod& q) { std::string l1, l2; q.mxTarget(0, l1, l2); return l1 + "/" + l2; };
    CHECKF(line(p) == "1 drum: vastFX/FxPar 2", "inserts: the target's lines ('%s')", line(p).c_str());
    auto setCentre = [&](DriftMod& q, float c) { { std::lock_guard<std::mutex> l(q.slotM_); q.slots_[0].centre = c; q.slots_[0].c = dmx::RowCfg(); } q.rowsChanged(); };
    const int want = fakefx::inst(1, "vastFX");
    auto sets = [&](int track, int inst, int id) { std::lock_guard<std::mutex> l(g_setM); int n = 0; for (auto& e : g_sets) n += e.track == track && e.inst == inst && e.id == id; return n; };
    auto clear = [&] { std::lock_guard<std::mutex> l(g_setM); g_sets.clear(); };
    clear(); setCentre(p, 0.3f); ticks(p, 3);
    CHECK(sets(1, want, 4098) >= 1, "inserts: the value goes to insert 1 with vastFX, parameter 2");
    // another effect in the insert: nothing sent, "? vastFX"; back: the value goes out without a change
    fakefx::g_fx[{1, 1}] = {"AIR Chorus", 4};
    ticks(p, 60);
    clear(); setCentre(p, 0.4f); ticks(p, 3);
    { std::lock_guard<std::mutex> l(g_setM); CHECKF(g_sets.empty() && line(p) == "? vastFX/FxPar 2", "inserts: another effect: paused (%d sets, '%s')", (int)g_sets.size(), line(p).c_str()); }
    fakefx::g_fx[{1, 1}] = {"vastFX", 4};
    clear(); ticks(p, 60);
    CHECKF(sets(1, want, 4098) >= 1 && line(p) == "1 drum: vastFX/FxPar 2", "inserts: back: sent again ('%s')", line(p).c_str());
    // the same effect twice on the track: the insert number shows
    fakefx::g_fx[{1, 3}] = {"vastFX", 4};
    p.populateReq_ = true; ticks(p, 1);
    p.set(up(uAsTarget), 132); ticks(p, 1); p.pickParam(1);
    CHECKF(line(p) == "1 drum: vastFX (3)/FxPar 0", "inserts: twice the same effect ('%s')", line(p).c_str());
    // LEARN on the return
    p.set(up(uAsLearn), 1); ticks(p, 10);
    p.armedAt_ -= 1000.0;
    g_wTr = 5; g_wIn = fakefx::inst(1, "AIR Reverb"); g_wId = 4096 + 2; g_pollReady = 1;
    ticks(p, 10);
    CHECKF(line(p) == "Return 1: AIR Reverb/FxPar 2" && p.brTrack_ == 5, "inserts: LEARN on a return ('%s')", line(p).c_str());
    clear(); setCentre(p, 0.6f); ticks(p, 3);
    CHECK(sets(5, fakefx::inst(1, "AIR Reverb"), 4098) >= 1, "inserts: the value goes to the return's insert");
    // a normal track added: the return has another number; the target follows it by name
    std::vector<uint8_t> st;
    p.saveExtraState(st);
    fakefx::g_normal = 4;
    fakefx::g_fx.erase({5, 1}); fakefx::g_fx[{6, 1}] = {"AIR Reverb", 3};
    ticks(p, 60);
    clear(); setCentre(p, 0.7f); ticks(p, 3);
    CHECKF(sets(6, fakefx::inst(1, "AIR Reverb"), 4098) >= 1 && line(p) == "Return 1: AIR Reverb/FxPar 2", "inserts: the return after a new track ('%s')", line(p).c_str());
    // the project: a new instance sends to the same insert
    DriftMod q;
    q.testSetBridge(&a10);
    q.prepare(44100, 128);
    q.loadExtraState(st.data(), st.size());
    q.reset();
    clear(); ticks(q, 60);
    CHECKF(sets(6, fakefx::inst(1, "AIR Reverb"), 4098) >= 1 && line(q) == "Return 1: AIR Reverb/FxPar 2", "inserts: a loaded project ('%s')", line(q).c_str());
}

// the PARAM list of a CV track (user 2026-12-28; common/tests/cv_list_test.h)
static void testCvList()
{
    static PbApi api = fakecv::make(g_api6);
    DriftMod p;
    p.testSetBridge(&api);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    p.populateReq_ = true; p.brTrack_ = fakecv::kTrack; p.openPanel(0); ticks(p, 2);
    p.brTrack_ = fakecv::kTrack; p.listsDirty_ = true; ticks(p, 2);
    fakecv::Hooks h;
    h.names = [&] { std::vector<std::string> v; for (auto& e : p.prEntries_) v.push_back(e.name); return v; };
    h.amber = [&] { for (int r = 0; r < kPrRows; ++r) if (p.getBool(up(uPrSel0 + r))) return p.prRowText_[r]; return std::string("-"); };
    h.pick = [&](int k) { p.pickParam(k); p.prShowSlot_ = true; ticks(p, 2); };
    h.target = [&] { const auto t = p.slotOf(0).t; return std::array<int, 3>{t.on() ? p.keys_.trackOf(t.track) : 0, t.inst, t.id}; };
    h.learn = [&](int id) {
        p.set(up(uAsLearn), 1); ticks(p, 10); p.armedAt_ -= 1000.0;
        g_wTr = fakecv::kTrack; g_wIn = PB_INST_PROG; g_wId = id; g_pollReady = 1; ticks(p, 10); };
    h.key = [&](int i) {
            const skbd::KeyBox b = skbd::keyBox(i);
            const float x = (b.x + b.w / 2.0f - skbd::kPadX) / skbd::kPadW, y = 1.0f - (b.y + b.h / 2.0f - skbd::kPadY) / skbd::kPadH;
            for (auto q : {std::make_pair(x, 0.0f), std::make_pair(x, y), std::make_pair(0.0f, y), std::make_pair(0.0f, 0.0f)}) { p.setNormalised(kKbdX, q.first); p.setNormalised(kKbdY, q.second); ticks(p, 1); }
            ticks(p, 1);
        };
    h.step = [&](int d) { p.mxStepTarget(0, d); p.prShowSlot_ = true; p.listsDirty_ = true; ticks(p, 2); };
    h.check = [&](bool ok, const std::string& m) { CHECK(ok, m.c_str()); };
    fakecv::test(h);
    // a row of another slot on a learned parameter: Q-Link 15 steps it back into the outputs (its own list)
    { std::lock_guard<std::mutex> l(p.slotM_); p.slots_[1].t = {p.slots_[0].t.track, PB_INST_PROG, fakecv::kOther}; }
    p.mxStepTarget(1, -1);
    CHECK(p.slotOf(1).t.id == 1424 && p.slotIndex() == 0, "CV list: Q-Link 15 from a learned parameter of another row");
    { std::lock_guard<std::mutex> l(p.slotM_); p.slots_[1].t = dme::Target(); p.slots_[0].centre = 0.6f; p.slots_[0].c = dmx::RowCfg(); }
    p.rowsChanged();
    g_sets.clear(); ticks(p, 3);
    bool got = false;
    for (auto& e : g_sets) got |= e.track == fakecv::kTrack && e.inst == PB_INST_PROG && e.id == 1424 && near(e.v, 0.6);
    CHECK(got, "CV list: the value goes to CV Out 8 of track 2");
}
// Direct CV (user 2026-12-28): a CV Out target goes out after every audio block and by 1 mV steps, another target every
// 10 ms and by 1/1000; without a CV Out target the audio thread wakes nobody
static void testDirectCv()
{
    static PbApi api = fakecv::make(g_api6);
    auto run = [](DriftMod& p, int ms) {
        static float l[128], r[128]; float* o[2] = {l, r};
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        int blocks = 0;
        while (std::chrono::steady_clock::now() < end)
        {
            mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
            p.process(c); ++blocks;
            std::this_thread::sleep_for(std::chrono::microseconds(2900));
        }
        return blocks;
    };
    auto count = [](int track, int id) { std::lock_guard<std::mutex> lk(g_setM); int n = 0; for (auto& e : g_sets) n += e.track == track && e.id == id; return n; };
    auto clear = [] { std::lock_guard<std::mutex> lk(g_setM); g_sets.clear(); };
    {
        DriftMod p;
        p.prepare(44100, 128);
        p.reset();
        p.testSetBridgeLive(&api);
        p.set(lp(0, lGate), 2); p.set(lp(0, lShape), mshape::kSine); p.set(lp(0, lRate), 1.0f);
        dmx::RowCfg c; c.src = (uint8_t)(kEnv + 1);   // LFO 1, always, 1 Hz
        {
            std::lock_guard<std::mutex> l(p.slotM_);
            p.slots_[0].t = {1, PB_INST_PROG, 513}; p.slots_[0].centre = 0.0f; p.slots_[0].c = c;
        }
        p.rowsChanged();
        run(p, 200); clear();
        run(p, 100);
        CHECK(!p.cv_.on.load() && !p.cv_.posted(), "Direct CV: off without a CV Out target");
        {
            std::lock_guard<std::mutex> l(p.slotM_);
            p.slots_[1].t = {2, PB_INST_PROG, 1417}; p.slots_[1].centre = 0.0f; p.slots_[1].c = c;
        }
        p.rowsChanged();
        run(p, 60); clear();
        const int blocks = run(p, 600);
        const int cv = count(2, 1417), other = count(1, 513);
        std::printf("   Direct CV: %d blocks: %d CV writes, %d writes to another target\n", blocks, cv, other);
        CHECK(p.cv_.on.load() && cv > blocks * 6 / 10, "Direct CV: the output gets about one value per audio block");
        CHECK(other > 10 && other <= 66, "Direct CV: the other target keeps its 10 ms");
        {
            std::lock_guard<std::mutex> l(p.slotM_);
            p.slots_[1].t = dme::Target();
        }
        p.rowsChanged();
        run(p, 60);
        CHECK(!p.cv_.on.load(), "Direct CV: off again when the target goes");
    }
    DriftMod p;   // the steps: the tests drive the sends
    p.testSetBridge(&api);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    auto centre = [&](int id, float v) {
        { std::lock_guard<std::mutex> l(p.slotM_); p.slots_[0].t = {2, PB_INST_PROG, id}; p.slots_[0].centre = v; p.slots_[0].c = dmx::RowCfg(); }
        p.rowsChanged(); clear(); ticks(p, 3); return count(2, id); };
    centre(1417, 0.3f);
    CHECK(centre(1417, 0.3001f) == 0, "Direct CV: under 1 mV: nothing");
    CHECK(centre(1417, 0.3003f) == 1, "Direct CV: 1 mV or more goes out");
    centre(1500, 0.3f);
    CHECK(centre(1500, 0.3003f) == 0, "Direct CV: another parameter keeps the 1/1000 step");
}

int main()
{
    testCvList();
    testDirectCv();
    DriftMod p;
    p.testSetBridge(&g_api);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    CHECK(p.statusText_ == "PARAMBRIDGE OK", "status OK");

    // ---- mirrors: the LFO page edits the selected LFO ----
    p.set(up(uLSel), 2); ticks(p, 1);
    p.set(up(uMShape), mshape::kLorenz); ticks(p, 1);
    CHECK(p.getInt(lp(2, lShape)) == mshape::kLorenz, "mirror SHAPE -> L3 Shape");
    CHECK(near(p.getNormalised(up(uMSP)), 0.53, 1e-3), "SHAPE PARAM mirror shows Lorenz's value (53 %)");
    p.setNormalised(up(uMSP), 0.9f); ticks(p, 1);
    CHECK(near(p.getNormalised(lp(2, lSP0 + spSlot(mshape::kLorenz))), 0.9), "SHAPE PARAM -> L3 Lorenz");
    p.set(up(uMShape), mshape::kSquare); ticks(p, 1);
    CHECK(near(p.getNormalised(up(uMSP)), (50 - 5) / 90.0, 1e-3), "back to Square: its own PW value");
    p.set(up(uMShape), mshape::kLorenz); ticks(p, 1);
    CHECK(near(p.getNormalised(up(uMSP)), 0.9), "Lorenz remembers 90 %");
    // SYNC: the RATE knob is the division
    p.set(up(uMSync), 1); ticks(p, 1);
    p.setNormalised(up(uMRate), 13.0f / 29.0f); ticks(p, 1);
    CHECK(p.getInt(lp(2, lDiv)) == 13 && p.getBool(lp(2, lSync)), "SYNC On: RATE -> Div 1/4");
    std::string txt;
    p.formatValue(up(uMRate), p.get(up(uMRate)), txt);
    CHECK(txt == "1/4", "RATE text shows the division");
    // two controls in the same 10 ms: both arrive (SHAPE and SYNC)
    p.set(up(uMShape), mshape::kPerlin); p.set(up(uMSync), 0); ticks(p, 1);
    CHECK(p.getInt(lp(2, lShape)) == mshape::kPerlin && !p.getBool(lp(2, lSync)), "SHAPE and SYNC in one tick: both kept");
    p.set(up(uMMode), 2); p.set(up(uMESync), 1); ticks(p, 1);
    CHECK(p.getInt(ep(envOfE(0), eMode)) == 2 && p.getBool(ep(envOfE(0), eSync)), "MODE and SYNC in one tick: both kept (ENV)");
    p.set(up(uMESync), 0); p.set(up(uMMode), 0); ticks(p, 1);
    p.set(up(uMSync), 1); ticks(p, 1);
    p.set(up(uMShape), mshape::kLorenz); ticks(p, 1);
    // automation of the real parameter moves the mirror
    p.set(lp(2, lPhase), 45); ticks(p, 1);
    CHECK(near(p.get(up(uMPhase)), 45.0), "real L3 Phase -> mirror");
    p.set(up(uLSel), 0); ticks(p, 1);
    CHECK(near(p.get(up(uMPhase)), 0.0), "LFO 1 shown");

    // ---- ASSIGN: POPULATE, browse, pick a plugin parameter ----
    p.set(up(uLSel), 2); ticks(p, 1);
    openRow(p, 0);
    CHECK(p.getBool(up(uAsOpen)) && p.titleText_ == "MOD 1 TARGET", "(5) the TARGET cell opens the panel: MOD 1 TARGET");
    CHECK(p.trRowText_[0] == "touch POPULATE", "TRACK list asks for POPULATE");
    CHECK(!p.getBool(up(uCentreOn)), "no target: CENTRE hidden (user 2026-12-10)");
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    CHECK(!p.getBool(up(uAsPopulate)), "POPULATE goes off after the fetch");
    CHECK(p.trRowText_[0] == "1 percSeq" && p.trRowText_[1] == "2 drum", "TRACK rows after POPULATE");
    if (p.trRowText_[0] != "1 percSeq") std::printf("  rows: '%s' '%s' count %d pop %d open %d\n", p.trRowText_[0].c_str(), p.trRowText_[1].c_str(), p.trackCount_, (int)p.populated_, (int)p.getBool(up(uAsOpen)));
    CHECK(p.prRowText_[0] == "[none]" && p.prRowText_[2] == "Max Steps", "PARAM rows of track 1");
    // ---- the PARAM list search (user 2026-12-16): typing filters, no match, DONE keeps, X clears ----
    {
        auto kbdTap = [&](int i) {   // a tap in the middle of key i, as the MPC sends it (X, Y, then the lift)
            const skbd::KeyBox b = skbd::keyBox(i);
            const float x = (b.x + b.w * 0.5f - skbd::kPadX) / skbd::kPadW, y = 1.0f - (b.y + b.h * 0.5f - skbd::kPadY) / skbd::kPadH;
            for (auto q : {std::make_pair(x, 0.0f), std::make_pair(x, y), std::make_pair(0.0f, y), std::make_pair(0.0f, 0.0f)})
            { p.setNormalised(kKbdX, q.first); p.setNormalised(kKbdY, q.second); ticks(p, 1); }
        };
        CHECK(p.getBool(kSrEmpty) && p.srText_.empty(), "search: empty at the start");
        p.set(kSrOpen, 1); ticks(p, 1);
        kbdTap(11); kbdTap(4);   // S, T
        CHECK(p.srText_ == "ST" && !p.getBool(kSrEmpty), "search: the field shows the typed text");
        CHECK(p.prRowText_[0] == "[none]" && p.prRowText_[1] == "Max Steps" && p.prRowText_[2] == "Restart" && p.prRowText_[3].empty(),
              "search: the PARAM list keeps the names that contain the text (any case)");
        CHECK(!p.getBool(kSrNoMatch), "search: matches, no 'no match'");
        kbdTap(0);   // Q: "STQ" matches nothing
        CHECK(p.getBool(kSrNoMatch) && p.prRowText_[1].empty(), "search: nothing matches -> empty list and 'no match'");
        kbdTap(26);  // DEL
        p.set(kSrOpen, 0); ticks(p, 1);   // DONE
        CHECK(!p.getBool(kSrOpen) && p.srText_ == "ST" && p.prRowText_[1] == "Max Steps", "search: DONE closes the keyboard and keeps the filter");
        p.set(up(uAsOpen), 0); ticks(p, 1);   // X
        CHECK(p.srText_.empty() && p.getBool(kSrEmpty) && !p.getBool(kSrOpen), "search: X forgets the text");
        openRow(p, 0);
        CHECK(p.getBool(up(uAsOpen)) && p.prRowText_[2] == "Max Steps", "search: the panel opens again with the whole list");
    }
    // tap PARAM row 2 (Max Steps): y from the top of the pad
    const float H = flist::padHeight(kPrRows);
    auto rowY = [&](int r) { return 1.0f - (r * flist::kPitch + 20) / H; };
    g_vals[{1, 256, 4097}] = 0.3f;
    touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(2)}, {0.0f, 0.0f}});
    DriftMod::Slot s = p.slotOf(0);
    CHECK(s.t.track == 1 && s.t.inst == 256 && s.t.id == 4097, "(5) row 1 -> 1 plug 4097");
    CHECK(near(s.centre, 0.3), "centre captured from the target");
    CHECK(s.line1 == "1 percSeq" && s.line2 == "Max Steps", "row target text lines");
    CHECK(p.getBool(up(uCentreOn)), "a target: CENTRE shown");
    ticks(p, 1);
    CHECK(mxt(p, mxr(0, rLine1)) == "1 percSeq" && mxt(p, mxr(0, rLine2)) == "Max Steps" && p.getBool(mxr(0, rTgtOn)), "(4) the TARGET cell shows the two lines");
    p.set(up(uAsOpen), 0); ticks(p, 1);
    p.set(mxr(0, rSrc), 1 + kEnv + 2); p.set(mxr(0, rAmt), 50); ticks(p, 1);   // SOURCE LFO 3 (0 None, MSEG 1-8, ENV 1-4, LFO 1-4)
    CHECK(p.slotOf(0).c.src == 1 + kEnv + 2 && near(p.slotOf(0).c.amt, 0.5), "(4) the mirrors write row 1");
    ticks(p, 1);
    CHECK(p.lSlotText_[0] == "MOD 1   1 percSeq Max Steps" && p.lSlotText_[2] == "50" && p.lSlotText_[1].empty() && p.lSlotText_[3].empty(),
          "(7) the LFO page's row list: 'MOD 1   1 percSeq Max Steps', AMT 50; no 2nd row");
    CHECK(p.eSlotText_[0].empty() && p.eSlotText_[1].empty(), "(7) a modulator without rows: an empty list");
    // fix 4 (user 2026-12-18): page tabs and shown rows show used (a SOURCE or a TARGET) / empty
    CHECK(p.getBool(mx(mxPgUsed0)) && !p.getBool(mx(mxPgUsed0 + 1)) && !p.getBool(mx(mxPgUsed0 + 7)), "page 1 used, pages 2 and 8 empty");
    CHECK(p.getBool(mx(mxRowUsed0)) && !p.getBool(mx(mxRowUsed0 + 1)), "shown row 1 used, row 2 empty");
    { std::lock_guard<std::mutex> l(p.slotM_); p.slots_[29].c.src = 3; }   // row 30 (page 8, shown row 2) gets a SOURCE only
    p.rowsChanged(); ticks(p, 1);
    CHECK(p.getBool(mx(mxPgUsed0 + 7)) && !p.getBool(mx(mxRowUsed0 + 1)), "a SOURCE alone makes page 8 used; page 1's row 2 stays empty");
    p.set(mx(mxPage), 7); ticks(p, 2);
    CHECK(p.getBool(mx(mxRowUsed0 + 1)) && !p.getBool(mx(mxRowUsed0)), "page 8 shown: its row 2 used, row 1 empty");
    p.set(mx(mxPage), 0); ticks(p, 2);
    { std::lock_guard<std::mutex> l(p.slotM_); p.slots_[29].c.src = 0; }
    p.rowsChanged(); ticks(p, 1);
    CHECK(!p.getBool(mx(mxPgUsed0 + 7)) && p.getBool(mx(mxRowUsed0)), "back to empty: page 8 green again; page 1 row 1 used");
    // ---- the MATRIX row list and + ADD on the modulator pages (user 2026-12-18) ----
    {
        auto press = [&](int u) { p.set(up(u), 1); ticks(p, 1); };
        auto rowsOf = [&](int src) { int n = 0; for (int j = 0; j < DriftMod::kSlotsAll; ++j) if (p.slotOf(j).c.src == src) ++n; return n; };
        const float RH = flist::padHeight(kRlRows, (float)kRlPitch);
        auto rowTap = [&](int page, int r) { touchSeq(p, rlX(page) - kU0, rlX(page) + 1 - kU0, {{0.5f, 1.0f - (r * kRlPitch + 20.0f) / RH}, {0.0f, 0.0f}}); };
        const int e1 = envOfE(0) + 1;   // ENV 1's SOURCE value
        rowTap(0, 0);
        CHECK(p.getBool(up(uAsOpen)) && p.titleText_ == "MOD 1 TARGET", "a tap on the LFO 3 list's row opens its panel: MOD 1 TARGET");
        p.set(up(uAsOpen), 0); ticks(p, 1);
        rowTap(0, 1);
        CHECK(!p.getBool(up(uAsOpen)), "a tap under the last row opens nothing");
        press(uEAdd);
        CHECK(p.getBool(up(uAsOpen)) && p.titleText_ == "MOD TARGET" && rowsOf(e1) == 0 && !p.getBool(up(uEAdd)), "+ ADD (ENV 1): 'MOD TARGET', no row yet");
        p.set(up(uAsOpen), 0); ticks(p, 1);
        CHECK(rowsOf(e1) == 0 && p.slotOf(1).c.src == 0, "closed without a pick: nothing made");
        press(uEAdd);
        touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(2)}, {0.0f, 0.0f}});
        CHECK(rowsOf(e1) == 1 && p.slotOf(1).c.src == e1 && p.slotOf(1).t.id == 4097 && p.titleText_ == "MOD 2 TARGET",
              "a pick makes the row (the first free one, SOURCE ENV 1): MOD 2 TARGET");
        ticks(p, 1);
        CHECK(p.eSlotText_[0] == "MOD 2   1 percSeq Max Steps" && p.eSlotText_[2] == "100", "the ENV 1 list shows MOD 2 and its AMT 100");
        touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(0)}, {0.0f, 0.0f}});   // [none]
        CHECK(rowsOf(e1) == 0 && p.slotOf(1).c.src == 0 && p.titleText_ == "MOD TARGET", "[none] on the row at its defaults gives it back");
        touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(2)}, {0.0f, 0.0f}});
        CHECK(rowsOf(e1) == 1 && p.slotOf(1).c.src == e1, "a pick after that makes it again");
        p.set(up(uAsOpen), 0); ticks(p, 1);
        // a row changed on MATRIX keeps its SOURCE after [none]
        p.set(mxr(1, rAmt), 40); ticks(p, 1);
        ticks(p, 1);
        CHECK(p.eSlotText_[2] == "40", "the list shows the changed AMT (40)");
        rowTap(1, 0);
        touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(0)}, {0.0f, 0.0f}});
        CHECK(p.slotOf(1).c.src == e1 && !p.slotOf(1).t.on() && p.titleText_ == "MOD 2 TARGET", "[none] on a changed row: the row stays (no target)");
        ticks(p, 1);
        CHECK(p.eSlotText_[0] == "MOD 2   None", "a row without a target: 'MOD 2   None'");
        p.set(up(uAsOpen), 0); ticks(p, 1);
        // the Q-Links while the panel is open on the page (user 2026-12-18, as on MATRIX): knob 1 TRACK, 2 PARAM,
        // 3 TARGET, 4 LAYER of the active bank; the page values stay
        {
            rowTap(1, 0);   // ENV 1's row (MOD 2)
            const float mode0 = p.getNormalised(up(uMMode)), time0 = p.getNormalised(up(uMTime));
            const int tr0 = p.trL_.scroll, pr0 = p.prL_.scroll;
            MpcQlink mq{p};
            mq.click(DriftMod::kQlEnv[13], 1);   // knob 2: PARAM
            CHECK(p.prL_.scroll == std::min(pr0 + 1, p.prL_.maxScroll()) && p.trL_.scroll == tr0 &&
                  p.getNormalised(up(uMTime)) == time0 && p.getNormalised(up(uMMode)) == mode0,
                  "ENV page, panel open: Q-Link 14 scrolls PARAM; TIME keeps its value");
            mq.click(DriftMod::kQlEnv[12], 1);   // knob 1: TRACK
            CHECK(p.getNormalised(up(uMMode)) == mode0 && p.getInt(ep(envOfE(0), eMode)) == (int)std::lround(mode0 * 2),
                  "Q-Link 13 drives TRACK; MODE (and the real Mode) keep their values");
            p.set(up(uAsOpen), 0); ticks(p, 1);
            mq.click(DriftMod::kQlEnv[13], 2);
            CHECK(near(p.getNormalised(up(uMTime)), time0 + 2.0f / 128.0f, 1e-4), "panel closed: Q-Link 14 is TIME again");
            mq.click(DriftMod::kQlEnv[13], -2);
        }
        // "+n more" and full
        DriftMod::Slot keep[DriftMod::kSlotsAll];
        for (int j = 0; j < DriftMod::kSlotsAll; ++j) keep[j] = p.slotOf(j);
        {
            std::lock_guard<std::mutex> l(p.slotM_);
            for (int j = 2; j < DriftMod::kSlotsAll; ++j) p.slots_[(size_t)j].c.src = (uint8_t)(1 + kEnv + 2);   // LFO 3
        }
        p.rowsChanged(); ticks(p, 1);
        CHECK(p.rl_[0].count == 31 && p.lSlotText_[0] == "MOD 1   1 percSeq Max Steps" && p.lSlotText_[1] == "MOD 3   None",
              "LFO 3 feeds 31 rows: the list starts with MOD 1, MOD 3");
        rowTap(0, 1);
        CHECK(p.getBool(up(uAsOpen)) && p.titleText_ == "MOD 3 TARGET", "a tap on the 2nd row opens that row: MOD 3 TARGET");
        p.set(up(uAsOpen), 0); ticks(p, 1);
        touchSeq(p, rlX(0) - kU0, rlX(0) + 1 - kU0, {{0.5f, 1.0f - 100.0f / RH}, {0.5f, 1.0f - 30.0f / RH}, {0.0f, 1.0f - 30.0f / RH}, {0.0f, 0.0f}});   // a drag up by a row
        ticks(p, 1);
        CHECK(p.rl_[0].scroll == 1 && p.lSlotText_[0] == "MOD 3   None" && !p.getBool(up(uAsOpen)), "a drag scrolls the list (MOD 3 first) and opens nothing");
        {
            std::lock_guard<std::mutex> l(p.slotM_);
            for (int j = 20; j < DriftMod::kSlotsAll; ++j) p.slots_[(size_t)j].c.src = (uint8_t)(1 + kEnv + 3);   // LFO 4
        }
        p.rowsChanged(); ticks(p, 1);
        p.set(up(uLSel), 3); ticks(p, 2);
        CHECK(p.rl_[0].scroll == 0 && p.lSlotText_[0] == "MOD 21   None", "another LFO: its list starts at its first row (MOD 21)");
        p.set(up(uLSel), 2); ticks(p, 2);
        press(uSAdd);   // MSEG 1: no rows, none free
        CHECK(p.getBool(up(uAsOpen)) && p.titleText_ == "MATRIX full (32 rows)" && !p.getBool(up(uCentreOn)), "MATRIX full: the panel says so");
        const DriftMod::Slot r0 = p.slotOf(0);
        CHECK(p.prRowText_[1] != "" && p.prRowText_[1] != "Max Steps", "MATRIX full: the PARAM list has another parameter to pick");
        touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(1)}, {0.0f, 0.0f}});   // a different parameter than row 1's
        CHECK(p.slotOf(0).c.src == r0.c.src && p.slotOf(0).t.same(r0.t) && rowsOf(1) == 0, "MATRIX full: a pick makes and changes nothing");
        p.set(up(uAsOpen), 0); ticks(p, 1);
        { std::lock_guard<std::mutex> l(p.slotM_); for (int j = 0; j < DriftMod::kSlotsAll; ++j) p.slots_[(size_t)j] = keep[j]; }
        p.rowsChanged(); ticks(p, 1);
    }
    // ---- sends: the LFO moves the target around the centre ----
    p.set(lp(2, lGate), 2);   // ALWAYS
    p.set(lp(2, lOnset), 0);
    p.set(lp(2, lShape), mshape::kSquare);
    g_sets.clear();
    for (int k = 0; k < 4; ++k) block(p);
    ticks(p, 1);
    CHECK(!g_sets.empty() && near(g_sets.back().v, 0.3 + 0.5, 0.02), "(3) BIPOLAR square at +1 enters as 1; AMT 50 -> centre + 0.5");
    const size_t n0 = g_sets.size();
    ticks(p, 3);
    CHECK(g_sets.size() == n0, "no send while the value stays the same");
    // ---- a second slot on the same target shares the centre ----
    p.set(up(uAsOpen), 0); ticks(p, 1);
    openRow(p, 1);
    touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(2)}, {0.0f, 0.0f}});
    CHECK(near(p.slotOf(1).centre, 0.3), "shared target takes the existing centre");
    p.setNormalised(up(uAsCentre), 0.6f); ticks(p, 1);
    CHECK(near(p.slotOf(1).centre, 0.6) && near(p.slotOf(0).centre, 0.6), "CENTRE changes all rows of the target");
    CHECK(p.centreText_ == "D0.60", "CENTRE shows the target's own value text");
    // ---- (2) two rows on one target add up; the sum is clamped (user 2026-12-17: the MPC's maths) ----
    {
        p.set(up(uAsOpen), 0); ticks(p, 1);
        p.set(mxr(1, rSrc), 1 + kEnv + 2); p.set(mxr(1, rAmt), 30); ticks(p, 1);   // row 2: LFO 3 too, AMT 30
        g_sets.clear();
        for (int k = 0; k < 4; ++k) block(p);
        ticks(p, 1);
        // the square LFO alternates: the expected value from its output now (0..1 as a source)
        auto xNow = [&]() { return dmx::srcValue(p.out_[kEnv + 2].load(), true); };
        auto clamp01 = [](double v) { return v < 0 ? 0.0 : (v > 1 ? 1.0 : v); };
        CHECK(near(g_vals[{1, 256, 4097}], clamp01(0.6 + 0.5 * xNow() + 0.3 * xNow()), 0.02), "(2) two rows on one target add up (clamped)");
        p.set(mxr(1, rAmt), -100); ticks(p, 1);
        for (int k = 0; k < 4; ++k) block(p);
        ticks(p, 1);
        CHECK(near(g_vals[{1, 256, 4097}], clamp01(0.6 + 0.5 * xNow() - 1.0 * xNow()), 0.02) && near(g_vals[{1, 256, 4097}], 0.1, 0.02), "(2) AMT -100 on row 2 subtracts (LFO at +1: 0.1)");
        p.set(mxr(1, rSrc), 0); ticks(p, 1);
        openRow(p, 1);
    }
    // [none] clears; when the last slot leaves, the centre is sent once
    touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(0)}, {0.0f, 0.0f}});
    CHECK(!p.slotOf(1).t.on(), "[none] clears the row's target");
    p.set(up(uAsOpen), 0); ticks(p, 1);
    openRow(p, 0);
    g_sets.clear();
    touchSeq(p, uPrTX, uPrTY, {{0.5f, rowY(0)}, {0.0f, 0.0f}});
    ticks(p, 1);
    bool restored = false;
    for (auto& q : g_sets) if (q.track == 1 && q.id == 4097 && near(q.v, 0.6)) restored = true;
    CHECK(restored, "the target gets its centre back when its last slot is cleared");

    // ---- panel open: the row's Q-Links drive the panel (user 2026-12-17: 13 TRACK, 14 PARAM, 15 TARGET, 16 LAYER) ----
    {
        const int src0 = p.slotOf(0).c.src;
        const int s0 = p.trL_.scroll;
        p.setNormalised(mxr(0, rSrc), p.getNormalised(mxr(0, rSrc)) + 1.0f / 16); ticks(p, 1);
        CHECK(p.slotOf(0).c.src == src0 && p.getInt(mxr(0, rSrc)) == src0, "panel open: Q-Link 13 leaves the row's SOURCE alone");
        CHECK(p.trL_.scroll == s0 + 1 || p.trL_.maxScroll() == 0, "panel open: Q-Link 13 scrolls TRACK");
    }
    // ---- drum: TARGET = pad, PARAM = pad parameters ----
    touchSeq(p, uTrTX, uTrTY, {{0.5f, 1.0f - (1 * flist::kPitch + 20) / flist::padHeight(kTrRows)}, {0.0f, 0.0f}});
    CHECK(p.brTrack_ == 2 && p.getBool(up(uTargetOn)), "drum track browsed, TARGET shown");
    p.set(up(uAsTarget), 0); ticks(p, 1);
    CHECK(p.targetKnobText_ == "A01" && p.prRowText_[1] == "Tuning", "pad A01: pad parameters");
    p.set(up(uAsTarget), 128); ticks(p, 1);
    CHECK(p.targetKnobText_ == "Prog" && p.prRowText_[1] == "Filter Cutoff", "Prog: program parameters");

    // ---- LEARN: keygroup layer parameter, then All Layers ----
    p.set(up(uAsLearn), 1); ticks(p, 10);
    g_wTr = 3; g_wIn = 0; g_wId = 2002; g_pollReady = 1;   // noise in the first 0.3 s: ignored
    ticks(p, 10);
    CHECK(!p.slotOf(0).t.on(), "LEARN ignores a change in the first 0.3 s");
    std::this_thread::sleep_for(std::chrono::milliseconds(320));
    g_pollReady = 1;
    ticks(p, 10);
    CHECK(!p.slotOf(0).t.on(), "the same parameter stays ignored");
    g_wTr = 3; g_wIn = 0; g_wId = 1100; g_pollReady = 1;
    ticks(p, 10);
    // 1100 is not a layer parameter: a Keygroup target
    CHECK(p.slotOf(0).t.id == 1100 && p.slotOf(0).t.track == 3, "LEARN assigns keygroup KG 1 Filter Cutoff");
    p.set(up(uAsLearn), 1); ticks(p, 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(320));
    g_wTr = 3; g_wIn = 0; g_wId = 2003; g_pollReady = 1;
    ticks(p, 10);
    CHECK(p.slotOf(0).t.id == 2003, "LEARN a layer parameter (Layer 4 Level)");
    // LAYER (user 2026-12-16): TARGET shows the keygroup, LAYER the layer
    CHECK(p.getInt(up(uAsTarget)) == 0 && p.targetKnobText_ == "KG 1" && p.getInt(kAsLayer) == 4 && p.layerText_ == "Layer 4",
          "LEARN: TARGET shows KG 1, LAYER shows Layer 4");
    CHECK(p.slotOf(0).line2 == "L4 Level", "LEARN: the slot text names the layer (L4 Level)");
    CHECK(p.getBool(kLayerOn), "LAYER shown on a keygroup");
    g_sets.clear();
    p.set(kAsLayer, 9); ticks(p, 1);
    CHECK((p.slotOf(0).t.id & DriftMod::kAllLayers) != 0, "LAYER All Layers");
    CHECK(p.slotOf(0).line2 == "All Layers Level", "All Layers name");
    for (int k = 0; k < 4; ++k) block(p);
    ticks(p, 1);
    int layers = 0;
    for (auto& q : g_sets) if (q.track == 3 && q.id >= 2000 && q.id < 2008) ++layers;
    CHECK(layers == 8, "All Layers sends 8 parameters (the old Layer 4 target is covered: no restore)");
    CHECK(near(g_vals[{3, 0, 2003}], g_vals[{3, 0, 2000}]), "layer 4 keeps the All Layers value");
    if (layers != 8) for (auto& q : g_sets) std::printf("  set %d %d %d %.3f\n", q.track, q.inst, q.id, q.v);
    p.set(kAsLayer, 2); ticks(p, 1);
    CHECK(p.slotOf(0).t.id == 2001 && p.slotOf(0).line2 == "L2 Level", "LAYER Layer 2");
    p.set(up(uAsTarget), 128); ticks(p, 1);
    CHECK(!p.getBool(kLayerOn) && p.targetKnobText_ == "Prog", "TARGET Prog: LAYER hidden");
    p.set(up(uAsTarget), 0); ticks(p, 1);

    // ---- envelope canvas: tap adds, drag moves, double tap removes ----
    p.set(up(uAsOpen), 0); ticks(p, 1);
    p.set(up(uESel), 3); ticks(p, 1);   // ENV 4 (item 11)
    const float W = 1200 + 32, Hh = 252 + 32;
    auto cx = [&](float x) { return (x * 1200 + 16) / W; };
    auto cy = [&](float y) { return (y * 252 + 16) / Hh; };
    CHECK(p.getInt(up(uMCount)) == 3, "default: 3 points (rise and fall)");
    touchSeq(p, uETouchX, uETouchY, {{cx(0.25f), cy(0.2f)}, {0.0f, 0.0f}});
    CHECK(p.getInt(up(uMCount)) == 4 && near(p.envStore_[envOfE(3)].x[1], 0.25, 0.01), "tap adds a point");
    touchSeq(p, uETouchX, uETouchY, {{cx(0.25f), cy(0.2f)}, {cx(0.3f), cy(0.8f)}, {0.0f, 0.0f}});
    CHECK(near(p.envStore_[envOfE(3)].y[1], 0.8, 0.01) && near(p.envStore_[envOfE(3)].x[1], 0.3, 0.01), "drag moves it");
    touchSeq(p, uETouchX, uETouchY, {{cx(0.3f), cy(0.8f)}, {0.0f, 0.0f}, {cx(0.3f), cy(0.8f)}, {0.0f, 0.0f}});
    CHECK(p.envStore_[envOfE(3)].n == 3, "double tap removes it");
    p.set(up(uMClear), 1); ticks(p, 1);
    CHECK(p.envStore_[envOfE(3)].n == 2 && near(p.envStore_[envOfE(3)].y[0], 1.0), "CLEAR: flat 100 % (Unipolar)");
    // review C-2 audit (user 2026-12-19): while a finger is on the canvas E Drag is on and the columns wait; drawn on release
    {
        const int col = kECols / 2;
        const float before = p.getNormalised(up(uECol0 + col));
        int on = 0, ch = 0;
        for (int k = 0; k <= 8; ++k)
        {
            p.setNormalised(up(uETouchX), cx(0.5f)); p.setNormalised(up(uETouchY), cy(0.2f + 0.05f * k)); ticks(p, 1);
            on += p.getBool(kEDrag); ch += p.getNormalised(up(uECol0 + col)) != before;
        }
        p.setNormalised(up(uETouchX), 0.0f); p.setNormalised(up(uETouchY), 0.0f); ticks(p, 2);
        CHECK(on == 9 && ch == 0, "C-2 audit: during a canvas drag E Drag is on and the columns wait");
        CHECK(!p.getBool(kEDrag) && p.getNormalised(up(uECol0 + col)) != before, "C-2 audit: on release E Drag is off and the columns are drawn");
        p.set(up(uMClear), 1); ticks(p, 1);
    }

    // ---- SETUP LEARN: 16 notes in order ----
    p.set(up(uLearn), 1); ticks(p, 1);
    std::vector<mpc::MidiEvent> ev;
    for (int k = 0; k < 16; ++k) ev.push_back(mpc::MidiEvent::noteOn(0, 40 + k, 100, k));
    block(p, ev);
    ticks(p, 1);
    CHECK(p.getInt(ep(0, eNote)) == 40 && p.getInt(ep(7, eNote)) == 47 && p.getInt(ep(envOfE(0), eNote)) == 48 && p.getInt(ep(envOfE(3), eNote)) == 51
          && p.getInt(lp(0, lNote)) == 52 && p.getInt(lp(3, lNote)) == 55, "LEARN: M1-M8, E1-E4, then L1-L4 (pad order, user 2026-12-13)");
    CHECK(!p.getBool(up(uLearn)), "LEARN turns off after 16 notes");

    // ---- state: slots and points survive save / load ----
    std::vector<uint8_t> st;
    p.saveExtraState(st);
    DriftMod q;
    q.testSetBridge(&g_api);
    q.loadExtraState(st.data(), st.size());
    q.ctlTick(1);
    CHECK(q.slotOf(0).t.id == 2001 && q.slotOf(0).line2 == "L2 Level", "state: row target restored");
    CHECK(q.slotOf(0).c.src == 1 + kEnv + 2 && near(q.slotOf(0).c.amt, 0.5), "(6) state: the row settings restored");
    CHECK(q.envStore_[envOfE(3)].n == 2, "state: envelope points restored");

    // ---- keygroup layers without POPULATE (a loaded project): All Layers sends 8 different ids ----
    {
        DriftMod r;
        r.testSetBridge(&g_api);
        r.loadExtraState(st.data(), st.size());
        r.ctlTick(1);
        { std::lock_guard<std::mutex> l(r.slotM_); r.slots_[0].t.id = 2001 | DriftMod::kAllLayers; }
        r.rowsChanged();
        g_sets.clear();
        r.ctlTick(2);
        std::vector<int> ids;
        for (auto& q2 : g_sets) if (q2.track == 3) ids.push_back(q2.id);
        std::sort(ids.begin(), ids.end());
        CHECK(ids.size() == 8 && std::unique(ids.begin(), ids.end()) == ids.end(), "All Layers after a project load: 8 different layers");
    }
    // ---- (4) pages: page 2 shows rows 5-8; edits land in its rows; page 1 again shows row 1 ----
    {
        p.set(up(uAsOpen), 0); ticks(p, 1);
        p.set(mx(mxPage), 1); ticks(p, 1);
        CHECK(p.getInt(mxr(0, rSrc)) == p.slotOf(4).c.src && p.getInt(mxr(0, rAmt)) == 100, "(4) page 2: the first shown row is row 5 (defaults)");
        p.set(mxr(2, rMin), 25); p.set(mxr(2, rShp), dmx::kSine); ticks(p, 1);
        CHECK(near(p.slotOf(6).c.mn, 0.25) && p.slotOf(6).c.shp == dmx::kSine && near(p.slotOf(2).c.mn, 0.0), "(4) an edit on page 2 row 3 lands in row 7");
        p.set(mx(mxPage), 0); ticks(p, 1);
        CHECK(p.getInt(mxr(0, rSrc)) == p.slotOf(0).c.src && p.getInt(mxr(0, rAmt)) == (int)std::lround(p.slotOf(0).c.amt * 100), "(4) page 1 again: row 1's values");
    }
    // ---- (5) Q-Link 15 steps the row's target through its PARAM list; (4) the pickers ----
    {
        DriftMod t;
        t.testSetBridge(&g_api);
        ticks(t, 2);
        openRow(t, 0);
        t.set(up(uAsPopulate), 1); ticks(t, 2);
        t.set(up(uAsOpen), 0); ticks(t, 1);
        t.asRow_ = 0;
        t.assign({1, 256, 4096}, "1 percSeq", "Swing");
        ticks(t, 1);
        t.setNormalised(mxr(0, rTgtStep), 0.5f + 1.0f / 128); ticks(t, 1);
        CHECK(t.slotOf(0).t.id == 4097 && t.slotOf(0).line2 == "Max Steps", "(5) Q-Link 15 up: the next parameter (Max Steps)");
        t.setNormalised(mxr(0, rTgtStep), 0.5f); ticks(t, 1);
        CHECK(t.slotOf(0).t.id == 4096, "(5) Q-Link 15 down: back to Swing");
        t.set(mxr(0, rOpenSrc), 1); ticks(t, 1);
        CHECK(t.getInt(mx(mxPkOpen)) == 1 && mxt(t, mx(mxPkTitle)) == "MOD 1 SOURCE" && mxt(t, mx(mxPkRow0 + 1)) == "MSEGs" && t.getBool(mx(mxPkArrow0 + 1)) && t.getBool(mx(mxPkTick0)),
              "(4) SOURCE picker: MOD 1 SOURCE, groups with arrows, the tick on None");
        const float PH = flist::padHeight(kMxPkRows, kMxPkPitch);
        auto pkY = [&](int r) { return 1.0f - (r * kMxPkPitch + 20) / PH; };
        touchAbs(t, mx(mxPkTX), mx(mxPkTY), {{0.5f, pkY(3)}, {0.0f, 0.0f}});   // LFOs
        CHECK(mxt(t, mx(mxPkTitle)) == "LFOS" && t.getBool(mx(mxPkBackOn)) && mxt(t, mx(mxPkRow0 + 1)) == "LFO 2", "(4) the LFOs group, a back arrow");
        touchAbs(t, mx(mxPkTX), mx(mxPkTY), {{0.5f, pkY(1)}, {0.0f, 0.0f}});   // LFO 2
        CHECK(t.slotOf(0).c.src == 1 + kEnv + 1 && t.getInt(mx(mxPkOpen)) == 0, "(4) a pick sets SOURCE = LFO 2 and closes the picker");
        t.set(mxr(0, rOpenShp), 1); ticks(t, 1);
        CHECK(mxt(t, mx(mxPkRow0 + 5)) == "Square Root" && mxt(t, mx(mxPkRow0)) == "Linear", "(4) SHAPER picker: 6 rows from Linear");
        touchAbs(t, mx(mxPkTX), mx(mxPkTY), {{0.5f, pkY(4)}, {0.0f, 0.0f}});   // Inv Cubic
        CHECK(t.slotOf(0).c.shp == dmx::kInvCubic, "(4) SHAPER picker: Inv Cubic");
    }
    // ---- RUN / GATE mirrors (user 2026-12-12): follow the selected LFO / envelope and write its setting ----
    {
        p.set(up(uAsOpen), 0); ticks(p, 1);
        p.set(up(uLSel), 1); p.set(up(uESel), 1); ticks(p, 1);
        p.set(lRunP(1), 1); p.set(eRunP(envOfE(1)), 1); p.set(eGateP(envOfE(1)), 2); ticks(p, 1);
        CHECK(p.getInt(up(uMRun)) == 1 && p.getInt(up(uMERun)) == 1 && p.getInt(up(uMEGate)) == 2, "mirrors follow L2 / E2 RUN and GATE");
        p.set(up(uLSel), 0); p.set(up(uESel), 0); ticks(p, 1);
        CHECK(p.getInt(up(uMRun)) == 0 && p.getInt(up(uMERun)) == 0 && p.getInt(up(uMEGate)) == 0, "another LFO / envelope: mirrors show its settings");
        p.set(up(uMRun), 1); p.set(up(uMEGate), 1); ticks(p, 1);
        CHECK(p.getInt(lRunP(0)) == 1 && p.getInt(eGateP(envOfE(0))) == 1 && p.getInt(lRunP(1)) == 1, "a touch writes the shown LFO / envelope only");
        p.set(lRunP(0), 0); p.set(eGateP(envOfE(0)), 0); p.set(lRunP(1), 0); p.set(eRunP(envOfE(1)), 0); p.set(eGateP(envOfE(1)), 0); ticks(p, 1);
    }
    // ---- note handling: E1 note plays envelope 1, M1 note plays MSEG 1 ----
    p.set(ep(envOfE(0), eNote), 72);
    block(p, {mpc::MidiEvent::noteOn(0, 72, 100)});
    for (int k = 0; k < 30; ++k) block(p);
    CHECK(p.envRun_[envOfE(0)].load(), "pad note runs envelope 1");
    p.set(ep(0, eNote), 73);
    block(p, {mpc::MidiEvent::noteOn(0, 73, 100)});
    for (int k = 0; k < 30; ++k) block(p);
    CHECK(p.envRun_[0].load(), "pad note runs MSEG 1");

    testSessions();
    // regression 2026-12-12: the RUN / GATE mirrors' defaults do not overwrite stored settings on the first pass
    {
        DriftMod r;
        r.testSetBridge(&g_api);
        r.set(lRunP(0), 1); r.set(eRunP(0), 1); r.set(eGateP(0), 2);
        r.ctlTick(1);
        CHECK(r.getInt(lRunP(0)) == 1 && r.getInt(eRunP(0)) == 1 && r.getInt(eGateP(0)) == 2, "first pass: a stored RUN PLAY / GATE ALWAYS stays");
    }
    testLayerLists();
    testSendThread();
    testListCache();
    testSafeLists9();
    testQueueFull();
    testTrackKeys();
    testInserts();
    testPageQlinks();
    testHelpersAll();
    testHelperMpcCount();
    testListKnobsMpcCount();
    std::printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
