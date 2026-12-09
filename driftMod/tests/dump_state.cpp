// Plugin tests with a fake paramBridge: mirrors, the ASSIGN panel, centres, sends, LEARN, the canvas, note LEARN, state.
#include <cstdio>
#include <initializer_list>
#include <map>
#include <tuple>
#include <vector>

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

static void ticks(DriftMod& p, int n) { static int t = 0; for (int k = 0; k < n; ++k) p.ctlTick(++t); }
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


int main(int argc, char** argv)
{
    DriftMod p;
    p.testSetBridge(&g_api);
    p.prepare(44100, 128);
    p.reset();
    ticks(p, 2);
    p.set(up(uLSel), 2); p.set(up(uESel), 2); ticks(p, 1); ticks(p, 1);
    p.set(up(uMShape), mshape::kLorenz); p.set(up(uMSync), 1); ticks(p, 1);
    p.setNormalised(up(uMRate), 13.0f / 29.0f); p.set(up(uMLAmt1), 40); ticks(p, 1);
    p.set(lp(2, lGate), 2); p.set(lp(2, lOnset), 0);
    p.set(up(uLAssign1), 1); ticks(p, 1);
    p.set(up(uAsPopulate), 1); ticks(p, 2);
    const float H = flist::padHeight(kPrRows);
    touchSeq(p, uPrTX, uPrTY, {{0.5f, 1.0f - (2 * flist::kPitch + 20) / H}, {0.0f, 0.0f}});
    if (argc < 3) { p.set(up(uAsOpen), 0); ticks(p, 1); }
    p.set(up(uEAssign1), 1); ticks(p, 1);
    touchSeq(p, uPrTX, uPrTY, {{0.5f, 1.0f - (1 * flist::kPitch + 20) / H}, {0.0f, 0.0f}});
    if (argc < 3) { p.set(up(uAsOpen), 0); ticks(p, 1); }
    const float W = 1200 + 32, Hh = 252 + 32;
    auto cx = [&](float x) { return (x * 1200 + 16) / W; };
    auto cy = [&](float y) { return (y * 252 + 16) / Hh; };
    touchSeq(p, uETouchX, uETouchY, {{cx(0.75f), cy(0.55f)}, {0.0f, 0.0f}});
    touchSeq(p, uETouchX, uETouchY, {{cx(0.35f), cy(0.55f)}, {0.0f, 0.0f}});
    p.set(up(uMMode), 1); p.set(up(uMSus), 3); ticks(p, 1);
    block(p, {mpc::MidiEvent::noteOn(0, 72, 100), mpc::MidiEvent::noteOn(0, 88, 100)});
    for (int k = 0; k < 300; ++k) { block(p); if (k % 3 == 0) ticks(p, 1); }
    for (int k = 0; k < 60; ++k) { block(p); ticks(p, 1); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    FILE* f = std::fopen(argv[1], "w");
    for (int i = 0; i < p.numParams(); ++i)
    {
        std::string t;
        if (!p.formatValue(i, p.get(i), t)) t = p.param(i).display(p.get(i));
        std::fprintf(f, "%d\t%.6f\t%s\t%s\n", i, p.getNormalised(i), p.param(i).name.c_str(), t.c_str());
    }
    std::fclose(f);
    return 0;
}
