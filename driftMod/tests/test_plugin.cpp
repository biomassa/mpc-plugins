// Plugin tests with a fake paramBridge: mirrors, the ASSIGN panel, centres, sends, LEARN, the canvas, note LEARN, state.
#include <thread>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <tuple>
#include <vector>
#include <algorithm>

#define private public
#include "../src/DriftMod.cpp"
#undef private

static int fails = 0, checks = 0;
#define CHECK(c, msg) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)
static bool near(double a, double b, double e = 1e-3) { return std::fabs(a - b) <= e; }

// ---- fake paramBridge: tracks 1 plugin percSeq (3 params), 2 drum, 3 keygroup, 4 plugin driftMod ----
struct Set { int track, inst, id; float v; };
static std::vector<Set> g_sets;
static std::map<std::tuple<int, int, int>, float> g_vals;
static int g_watchArmed = 0, g_pollReady = 0;
static int g_wTr, g_wIn, g_wId;
static int f_set(int t, int i, int id, float v) { g_sets.push_back({t, i, id, v}); g_vals[{t, i, id}] = v; return 1; }
static int f_get(int t, int i, int id, float* v) { auto it = g_vals.find({t, i, id}); *v = it == g_vals.end() ? 0.25f : it->second; return 0; }
static int f_count() { return 4; }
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

int main()
{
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
    CHECK(p.mxLineText_[0] == "1 Max Steps", "(7) the LFO page's MATRIX line: '1 Max Steps'");
    CHECK(p.mxLineText_[1] == "no rows", "(7) a modulator without rows: 'no rows'");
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
        t.setNormalised(mxr(0, rTgtStep), 0.6f); ticks(t, 1);
        CHECK(t.slotOf(0).t.id == 4097 && t.slotOf(0).line2 == "Max Steps" && near(t.getNormalised(mxr(0, rTgtStep)), 0.5), "(5) Q-Link 15 up: the next parameter (Max Steps), the knob rests");
        t.setNormalised(mxr(0, rTgtStep), 0.4f); ticks(t, 1);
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
    std::printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
