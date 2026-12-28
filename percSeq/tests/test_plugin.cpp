// Tests for percSeq: step entry, playback per row (own rates and lengths), the look-ahead queue,
// FLAM, SMP REV, CC, sound ops with the pool, sequence switching, Reset, touch and state.
#define PERCSEQ_TEST 1
#define SEQBUS_NAME "/blackdingus-seqbus-test-psq"
#include <thread>
#include "../../common/tests/cv_list_test.h"
#include "../src/PercSeq.cpp"
#include "../../common/tests/mpc_qlink.h"
#include "../../common/tests/fake_inserts.h"

#include <cstdio>
#include <set>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static void waitWorker() { std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
static int prRowIdxT(int r) { return r < 10 ? kPrRow0 + r : kPrRowX0 + (r - 10); }   // 2026-11-28: as prRowIdx

constexpr int kFr = 64;
constexpr double kQps = 120.0 / 60.0 / 48000.0;   // quarter notes per sample at 120 bpm, 48 kHz

static thread_local bool g_inProcess = false;   // per thread: the worker's own lookups do not count   // review PS-1: paramBridge name calls made from process() are counted
// one block; transport playing at ppq (or stopped when ppq < 0)
static void block(PercSeq& p, std::vector<mpc::MidiEvent> ev, double ppq = -1)
{
    static float l[512], r[512];
    float* outs[2] = {l, r};
    mpc::ProcessContext ctx;
    ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = kFr; ctx.sampleRate = 48000;
    ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
    if (ppq >= 0)
    {
        ctx.transport.valid = true; ctx.transport.playing = true; ctx.transport.ppqValid = true;
        ctx.transport.tempoValid = true; ctx.transport.bpm = 120; ctx.transport.ppqPos = ppq;
    }
    g_inProcess = true;
    p.process(ctx);
    g_inProcess = false;
}
// play from ppq a to b (exclusive), block by block
static double play(PercSeq& p, double a, double b)
{
    double q = a;
    while (q < b - 1e-9) { block(p, {}, q); q += kFr * kQps; }
    return q;
}
static void stop(PercSeq& p) { block(p, {}); block(p, {}); }

static std::vector<PercSeq::TestEmit> ons(PercSeq& p, int type = 0)
{
    std::vector<PercSeq::TestEmit> v;
    for (auto& e : p.testEmits_) if (e.type == type) v.push_back(e);
    return v;
}
static std::vector<std::array<uint8_t, 3>> takeLog(PercSeq& p)
{
    waitWorker();
    std::lock_guard<std::mutex> l(p.testMutex_);
    auto v = p.testLog_;
    p.testLog_.clear();
    return v;
}

// ---- direct-params: a fake paramBridge for the ASSIGN tests
namespace fakepb {
static int armedPolls = 0;
static int setCalls = 0;
static std::vector<std::array<int, 3>> setLog;   // 2026-11-29: track, inst, id of every set
static int f_set(int t, int in, int id, float) { ++setCalls; setLog.push_back({t, in, id}); return 1; }
static int f_get(int, int, int, float* v) { *v = 0.5f; return 0; }
static int f_count() { return 5; }   // 2026-11-29: + track 4 keygroup, track 5 cv
static int f_info(int t, char* ty, int tl, char* pn, int pl)
{
    std::snprintf(ty, tl, "%s", t == 3 ? "plugin" : t == 4 ? "keygroup" : t == 5 ? "cv" : "drum");
    std::snprintf(pn, pl, "%s", t == 3 ? "percSeq" : "");
    return 0;
}
// 2026-11-29 (API 3): a small registry: a layer family "Layer n Level" (layers 5-8 elsewhere, as on the MPC), Level, CV Out 1
static int procNameCalls = 0;   // review PS-1: name lookups from process() (the audio thread)
static int f_name(int id, char* o, int n, int* lo, int* hi)
{
    if (g_inProcess) ++procNameCalls;
    static const int lv[8] = {1039, 1047, 1055, 1063, 2001, 2002, 2003, 2004};
    for (int k = 0; k < 8; ++k) if (id == lv[k]) { std::snprintf(o, n, "Layer %d Level", k + 1); if (lo) *lo = 0; if (hi) *hi = 127; return 0; }
    if (id == 518) { std::snprintf(o, n, "Level"); return 0; }
    if (id == 514) { std::snprintf(o, n, "Filter Cutoff"); return 0; }
    if (id == 513) { std::snprintf(o, n, "Tuning"); return 0; }
    if (id == 1417) { std::snprintf(o, n, "CV Out 1"); return 0; }
    if (id == 1096) { std::snprintf(o, n, "Velocity to Start"); return 0; }   // 2026-12-16: an instrument parameter off the table
    if (id == 1110) { std::snprintf(o, n, "Global Semi Tune"); return 0; }    // 2026-12-20: a drum program parameter (API 9)
    if (id >= 3001 && id <= 3008) { std::snprintf(o, n, "Layer %d Play Offset", id - 3000); return 0; }   // a second layer family
    return -1;
}
// API 6 (user 2026-12-16): the flags of the small registry: pad table ids listed + instrument, layer ids instrument + layer
// API 9 (2026-12-20): the safe-list bits; tuningSafe = false takes Tuning off the pad / keygroup list
static bool tuningSafe = true;
static int f_flags(int id)
{
    const int ok9 = PB_PF_PAD_OK | PB_PF_KEYGROUP_OK;
    if (id == 513) return PB_PF_LISTED | PB_PF_INSTRUMENT | (tuningSafe ? ok9 : 0);
    if (id == 514 || id == 518 || id == 1096) return PB_PF_LISTED | PB_PF_INSTRUMENT | ok9;
    if (id == 1417) return PB_PF_LISTED;
    if (id == 1110) return PB_PF_PROG_DRUM_OK;   // a drum program's parameter, not a keygroup program's
    char nm[64];
    if (f_name(id, nm, sizeof nm, nullptr, nullptr) == 0 && std::strncmp(nm, "Layer ", 6) == 0) return PB_PF_INSTRUMENT | PB_PF_LAYER | ok9;
    return -1;
}
static int learnT = 0, learnI = 0, learnId = 0;   // 2026-11-29: if set, the next LEARN returns this move
static int f_pcount(int t) { return t == 2 ? 3 : -1; }
static int f_pname(int t, int i, char* o, int n) { if (t != 2) return -1; std::snprintf(o, n, "P%d", i); return 0; }
static int f_tcount() { return 3; }
static int f_tentry(int i, int* id, const char** nm, int* lo, int* hi)
{
    if (g_inProcess) ++procNameCalls;
    static const int ids[3] = {513, 514, 518};
    static const char* nms[3] = {"Tuning", "Filter Cutoff", "Level"};
    if (i < 0 || i > 2) return -1;
    if (id) *id = ids[i];
    if (nm) *nm = nms[i];
    if (lo) *lo = 0;
    if (hi) *hi = 100;
    return 0;
}
static int f_display(int, int, int, float, char* o, int n) { std::snprintf(o, n, "x"); return 0; }
static int f_wbegin() { armedPolls = 0; return 10; }
// first a move on our own percSeq track (an echo: ignored), then track 2 pad A06 Filter Cutoff
static int f_wpoll(int* t, int* in, int* id, float* v)
{
    ++armedPolls;
    if (learnT && armedPolls == 2) { *t = learnT; *in = learnI; *id = learnId; *v = 0.3f; learnT = 0; return 1; }
    if (armedPolls == 2) { *t = 3; *in = 256; *id = 4096 + 13; *v = 0.1f; return 1; }
    if (armedPolls == 4) { *t = 2; *in = 5; *id = 514; *v = 0.7f; return 1; }
    return 0;
}
static void f_wend() {}
static int f_pauto(int, int) { return -1; }   // API 4: unknown (the list shows every parameter, as before)
static int f_tget(double* b) { *b = 120.0; return 0; }   // API 5 (not used by percSeq)
static int f_tset(float) { return 1; }
static int f_seq() { return 0; }
static int f_stempo(int, float* b) { *b = 120.0f; return 0; }
static const PbApi api = {PB_API_VERSION, f_set, f_get, f_count, f_info, f_pcount, f_pname, f_tcount, f_tentry, f_display, f_wbegin, f_wpoll, f_wend, f_name, f_pauto,
                          f_tget, f_tset, f_seq, f_stempo, f_flags};
}

// direct-params: a fixed parameter target
static Target fixedT(int track, int inst, int id) { Target t; t.mode = 1; t.track = (int8_t)track; t.inst = (int16_t)inst; t.id = (int16_t)id; return t; }
static constexpr double kLead = 0.006;   // 3 ms at 120 bpm in quarter notes

static bool near(double a, double b, double tol = kQps * 1.01) { return std::fabs(a - b) <= tol; }   // one sample

// clear every row of the given sequence and set row r to a plain pattern
static void clearSeq(PercSeq& p, int s = 0)
{
    Sequence& q = p.testModel().seqs[s];
    for (int r = 0; r < kRows; ++r) { Row fresh; fresh.note = 36 + r; fresh.revCC = 102 + r; fresh.ccNum = 14 + r; q.rows[r] = fresh; }
    q.maxSteps = kMaxSteps; q.restart = false;   // 2026-11-25: the tests before Max Steps assume no cap
    q.mx = MxRows();   // MATRIX (user 2026-12-17)
}
static void addHit(PercSeq& p, int r, float st, float len = 0.5f, int s = 0)
{
    Hit h; h.st = st; h.len = len;
    p.testModel().seqs[s].rows[r].insert(h);
}
static void rebuild(PercSeq& p) { p.internalResume(); }   // reset(): rebuilds the tables

// review PB-15 (API 8): a project whose tracks can be deleted; names and session ids
struct FTr8 { std::string name; uint64_t uid; };
static std::vector<FTr8> g_ftr8;
static std::mutex g_ftr8M;
static int f8_count() { std::lock_guard<std::mutex> l(g_ftr8M); return (int)g_ftr8.size(); }
static int f8_name(int t, char* o, int n, uint64_t* uid)
{
    std::lock_guard<std::mutex> l(g_ftr8M);
    if (t < 1 || t > (int)g_ftr8.size()) return -1;
    std::snprintf(o, (size_t)n, "%s", g_ftr8[(size_t)t - 1].name.c_str());
    if (uid) *uid = g_ftr8[(size_t)t - 1].uid;
    return 0;
}
static void setTracks8(std::vector<FTr8> v) { std::lock_guard<std::mutex> l(g_ftr8M); g_ftr8 = std::move(v); }

int main()
{
    PercSeq p;
    p.internalSetSampleRate(48000); p.internalSetBlockSize(kFr); p.internalResume();
    waitWorker();
    block(p, {});
    CHECK(kNumParams < 2200, "parameter count %d", (int)kNumParams);
    // 1.1 defaults: Snap 1, Entry Len 1, Steps/Page 8
    CHECK(p.testChoice(kSnap) == 0 && p.testChoice(kEntryLen) == 4 && p.testChoice(kZoom) == 0, "defaults snap %d entry %d zoom %d",
          p.testChoice(kSnap), p.testChoice(kEntryLen), p.testChoice(kZoom));
    // the tests below were written for Snap 1/4 and 16 steps on the page
    p.set(kSnap, 3); p.set(kZoom, 1); block(p, {});
    std::printf("parameters: %d\n", (int)kNumParams);

    // ---- step entry: Pad 1 Note 92; pads 1, 3, 3 -> rows 0, 2, 2 at the cursor
    p.set(kPadNote, 92);
    p.set(kStepEntry, 1);
    block(p, {});
    block(p, {mpc::MidiEvent::noteOn(0, 92, 100), mpc::MidiEvent::noteOff(0, 92)});
    block(p, {mpc::MidiEvent::noteOn(0, 94, 100), mpc::MidiEvent::noteOff(0, 94)});
    block(p, {mpc::MidiEvent::noteOn(0, 94, 100), mpc::MidiEvent::noteOff(0, 94)});
    {
        Sequence& s = p.testModel().seqs[0];
        CHECK(s.rows[0].count == 1 && s.rows[0].hits[0].st == 0, "row 1: hit at 0 (%d)", s.rows[0].count);
        CHECK(s.rows[2].count == 2 && s.rows[2].hits[0].st == 1 && s.rows[2].hits[1].st == 2, "row 3: hits at 1, 2 (%d)", s.rows[2].count);
        CHECK(p.testSelRow() == 2 && p.testSel() == 1, "the last entered hit is selected (%d %d)", p.testSelRow(), p.testSel());
        CHECK(near(p.testCursor(), 3), "cursor 3: %f", p.testCursor());
    }
    p.set(kStepEntry, 0);
    block(p, {});
    // Pad 1 Note skips 45-91
    p.set(kPadNote, 50); block(p, {});
    CHECK(p.getInt(kPadNote) == 44, "Pad 1 Note 92 -> 50 jumps down to 44: %d", p.getInt(kPadNote));

    // ---- playback: row 1 (note 36) 1/16, hits at 0 and 1; row 2 (note 37) 1/8T, hits at 0, 1, 2
    clearSeq(p);
    addHit(p, 0, 0); addHit(p, 0, 1);
    p.testModel().seqs[0].rows[1].rate = 6;   // 1/8T = 1/3 quarter
    p.testModel().seqs[0].rows[1].steps = 3; p.testModel().seqs[0].rows[1].rEnd = 2;
    addHit(p, 1, 0, 0.5f); addHit(p, 1, 1, 0.5f); addHit(p, 1, 2, 0.5f);
    p.testModel().seqs[0].rows[0].steps = 4; p.testModel().seqs[0].rows[0].rEnd = 3;
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 2.0);
    stop(p);
    {
        auto v = ons(p);
        std::vector<double> t36, t37;
        for (auto& e : v) { if (e.a == 36) t36.push_back(e.t); if (e.a == 37) t37.push_back(e.t); }
        // row 1: loop of 4 sixteenths = 1 quarter: hits at 0, 0.25, 1, 1.25
        CHECK(t36.size() == 4, "row 1 hits in 2 quarters: %zu", t36.size());
        if (t36.size() == 4) CHECK(near(t36[0], 0) && near(t36[1], 0.25) && near(t36[2], 1) && near(t36[3], 1.25),
                                   "row 1 times %f %f %f %f", t36[0], t36[1], t36[2], t36[3]);
        // row 2: every 1/3 quarter: 0, 1/3, 2/3, 1, 4/3, 5/3
        CHECK(t37.size() == 6, "row 2 hits: %zu", t37.size());
        for (size_t i = 0; i < t37.size(); ++i) CHECK(near(t37[i], i / 3.0, 1e-4), "row 2 hit %zu at %f", i, t37[i]);
        // nothing goes out before its time, and at most one sample late
        for (auto& e : p.testEmits_) CHECK(e.at >= e.t - 1e-9 && e.at - e.t < kQps + 1e-9, "emitted at %f for %f", e.at, e.t);
    }

    // ---- velocity: row Velocity 50 % halves the hit velocity
    clearSeq(p);
    addHit(p, 0, 0);
    p.testModel().seqs[0].rows[0].vel = 50;
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 0.2); stop(p);
    {
        auto v = ons(p);
        CHECK(!v.empty() && v[0].b == 64, "velocity 127 * 50 %% = 64: %d", v.empty() ? -1 : v[0].b);
    }

    // ---- row Velocity 0 %: the row sends nothing
    clearSeq(p);
    addHit(p, 0, 0);
    p.testModel().seqs[0].rows[0].vel = 0;
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 0.2); stop(p);
    CHECK(ons(p).empty(), "a 0 %% row sends no note: %zu", ons(p).size());

    // ---- two rows on the same note at once: note-off before the second note-on, one off at the end
    clearSeq(p);
    addHit(p, 0, 0, 1.0f); addHit(p, 1, 0, 0.5f);
    p.testModel().seqs[0].rows[1].note = 36;
    rebuild(p);
    takeLog(p);
    play(p, 0, 0.4); stop(p);
    {
        auto log = takeLog(p);
        std::vector<int> seq;   // 1 = on, 0 = off, for note 36
        for (auto& m : log) if (m[1] == 36 && ((m[0] & 0xF0) == 0x90 || (m[0] & 0xF0) == 0x80)) seq.push_back((m[0] & 0xF0) == 0x90 ? 1 : 0);
        CHECK(seq.size() >= 4 && seq[0] == 1 && seq[1] == 0 && seq[2] == 1 && seq[3] == 0, "on, off, on, off (%zu)", seq.size());
    }

    // ---- FLAM 8/96 step before a hit at step 2 (1/16): grace at 0.5 - 8/96 * 0.25, half velocity
    clearSeq(p);
    addHit(p, 0, 2);
    {
        Hit& h = p.testModel().seqs[0].rows[0].hits[0];
        h.ch[0].op = O_FLAM; h.ch[0].prob = 1; h.ch[0].amt = 8;
    }
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 0.9); stop(p);
    {
        auto v = ons(p);
        CHECK(v.size() == 2, "grace + hit: %zu", v.size());
        if (v.size() == 2)
        {
            CHECK(near(v[0].t, 0.5 - 8.0 / 96 * 0.25) && near(v[1].t, 0.5), "flam times %f %f", v[0].t, v[1].t);
            CHECK(v[0].b == 64 && v[1].b == 127, "flam velocities %d %d", v[0].b, v[1].b);
            CHECK(v[0].a == 36 && v[1].a == 36, "same sound");
        }
    }

    // ---- SMP REV (direct-params): the row's Rev target = 1000 before the REV hit, 0 before the next normal hit
    clearSeq(p);
    p.testSlot(0, 0, 12) = fixedT(1, 0, 3001);
    addHit(p, 0, 0); addHit(p, 0, 1); addHit(p, 0, 2);
    {
        Hit& h = p.testModel().seqs[0].rows[0].hits[1];
        h.ch[0].op = O_SMPREV; h.ch[0].prob = 1;
    }
    rebuild(p);
    p.testParams_.clear();
    play(p, 0, 0.7); stop(p);
    {
        std::vector<PercSeq::TestParam> v;
        for (auto& e : p.testParams_) if (e.id == 3001) v.push_back(e);
        CHECK(v.size() >= 2, "two Rev changes: %zu", v.size());
        if (v.size() >= 2)
        {
            CHECK(v[0].val == 1000 && v[0].track == 1 && v[0].inst == 0 && near(v[0].t, 0.25 - kLead, 1e-4),
                  "reverse on 3 ms before hit 2: %d at %f", v[0].val, v[0].t);
            CHECK(v[1].val == 0 && near(v[1].t, 0.5 - kLead, 1e-4), "reverse off 3 ms before hit 3: %d at %f", v[1].val, v[1].t);
        }
    }

    // ---- stop with a reversed pad: the Rev target goes back to 0
    clearSeq(p);
    p.testSlot(0, 0, 12) = fixedT(1, 0, 3001);
    addHit(p, 0, 0);
    { Hit& h = p.testModel().seqs[0].rows[0].hits[0]; h.ch[0].op = O_SMPREV; h.ch[0].prob = 1; }
    rebuild(p);
    p.testParams_.clear();
    play(p, 0, 0.2); stop(p);
    {
        bool on = false, off = false;
        for (auto& e : p.testParams_) if (e.id == 3001) { if (e.val == 1000) on = true; else if (on && e.val == 0) off = true; }
        CHECK(on && off, "reverse on, then off at stop (%d %d)", on, off);
    }

    // ---- CC op (direct-params): the row's CC target = Amount (30 of 127 -> 236) before hit 1, rest (500) before hit 2
    clearSeq(p);
    p.testSlot(0, 0, 13) = fixedT(2, 256, 4096 + 7);
    p.testModel().seqs[0].rows[0].ccRestV = 500;
    addHit(p, 0, 0); addHit(p, 0, 1);
    {
        Hit& h = p.testModel().seqs[0].rows[0].hits[0];
        h.ch[2].op = O_CC; h.ch[2].prob = 1; h.ch[2].amt = 30;
    }
    rebuild(p);
    p.testParams_.clear();
    play(p, 0, 0.45); stop(p);
    {
        std::vector<PercSeq::TestParam> v;
        for (auto& e : p.testParams_) if (e.id == 4096 + 7) v.push_back(e);
        CHECK(v.size() == 2 && v[0].val == 236 && v[0].track == 2 && v[0].inst == 256 && v[1].val == 500, "CC op: value then rest (%zu)", v.size());
    }
    // ---- row pad target: inst = the row's note - Pad 1 Note, track = Drum Track
    clearSeq(p);
    p.set(kDrumTrack, 3); block(p, {}); block(p, {});
    {
        Row& w = p.testModel().seqs[0].rows[4];
        Target t; t.mode = 2; t.id = 513;
        p.testSlot(0, 4, 12) = t;
        w.note = (int)std::lround(p.get(kPadNote)) + 4;   // the row plays the 5th pad (A05)
    }
    addHit(p, 4, 0);
    { Hit& h = p.testModel().seqs[0].rows[4].hits[0]; h.ch[0].op = O_SMPREV; h.ch[0].prob = 1; }
    rebuild(p);
    p.testParams_.clear();
    play(p, 0, 0.2); stop(p);
    {
        const int padNote = (int)std::lround(p.get(kPadNote));
        bool ok = false;
        int gt = -9, gi = -9;
        for (auto& e : p.testParams_) if (e.id == 513 && e.val == 1000) { gt = e.track; gi = e.inst; ok = e.track == 3 && e.inst == 4; }
        CHECK(ok, "row pad: track 3, pad of row 5 (got track %d inst %d, note %d, pad 1 note %d)", gt, gi, p.testModel().seqs[0].rows[4].note, padNote);
    }
    p.set(kDrumTrack, 1); block(p, {}); block(p, {});

    // ---- SND+ 1 with the pool {1, 3, 16}: row 3 -> row 16, row 16 wraps to row 1
    clearSeq(p);
    addHit(p, 2, 0); addHit(p, 15, 1);
    for (int r = 0; r < kRows; ++r) p.set(kPool0 + r, (r == 0 || r == 2 || r == 15) ? 1.0f : 0.0f);
    for (int r : {2, 15})
    {
        Hit& h = p.testModel().seqs[0].rows[r].hits[0];
        h.ch[0].op = O_SNDP; h.ch[0].prob = 1; h.ch[0].amt = 1;
    }
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 0.45); stop(p);
    {
        auto v = ons(p);
        CHECK(v.size() == 2 && v[0].a == 36 + 15 && v[1].a == 36 + 0, "SND+ notes %d %d", v.size() > 0 ? v[0].a : -1, v.size() > 1 ? v[1].a : -1);
    }
    for (int r = 0; r < kRows; ++r) p.set(kPool0 + r, 1.0f);
    block(p, {});

    // ---- SND PREV: the row of the last hit (row 5 at step 0, row 1 at step 1 plays row 5's note)
    clearSeq(p);
    addHit(p, 4, 0); addHit(p, 0, 1);
    { Hit& h = p.testModel().seqs[0].rows[0].hits[0]; h.ch[0].op = O_SNDPREV; h.ch[0].prob = 1; }
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 0.45); stop(p);
    {
        auto v = ons(p);
        CHECK(v.size() == 2 && v[1].a == 40, "SND PREV plays row 5: %d", v.size() > 1 ? v[1].a : -1);
    }

    // ---- sequence notes: playing, note 61 at ppq 0.5 starts sequence 2 there (row 1 hit at step 1)
    clearSeq(p, 0); clearSeq(p, 1);
    addHit(p, 0, 0, 0.5f, 0);
    addHit(p, 3, 1, 0.5f, 1);
    p.testModel().seqs[1].rows[3].rStart = 1;
    rebuild(p);
    p.testEmits_.clear();
    double q = play(p, 0, 0.5);
    block(p, {mpc::MidiEvent::noteOn(0, 61, 100, 0)}, q);
    q += kFr * kQps;
    play(p, q, 0.9);
    stop(p);
    CHECK(p.testEngSeq() == 1, "sequence 2 plays: %d", p.testEngSeq());
    {
        auto v = ons(p);
        bool found = false;
        for (auto& e : v) if (e.a == 39 && std::fabs(e.t - q + kFr * kQps) < 1e-6) found = true;
        CHECK(found, "sequence 2 row 4 starts at its Range Start at the note (%zu notes)", v.size());
    }
    // stopped: note 60 selects sequence 1
    block(p, {mpc::MidiEvent::noteOn(0, 60, 100, 0)});
    block(p, {});
    CHECK(p.testEdSeq() == 0 && p.testEngSeq() == 0, "note 60 selects sequence 1");

    // ---- seqSwitch: a bus command AT ppq 0.5 starts sequence 2 there, as note 61 does; NOW while stopped selects
    {
        seqbus::Bus* b = seqbus::open();
        bool joined = false;
        for (int i = 0; i < 50 && b && !joined; ++i) { block(p, {}); waitWorker(); joined = seqbus::count(b, seqbus::nowNs(), 1000000000LL) >= 1; }
        CHECK(joined, "seqSwitch: percSeq takes a slot and is counted");
        clearSeq(p, 0); clearSeq(p, 1);
        addHit(p, 0, 0, 0.5f, 0);
        addHit(p, 3, 1, 0.5f, 1);
        p.testModel().seqs[1].rows[3].rStart = 1;
        rebuild(p);
        p.testEmits_.clear();
        seqbus::Cmd c; c.writer = 7; c.kind = seqbus::kAt; c.seq = 1; c.ppq = 0.5;
        if (b) seqbus::post(b, c);
        play(p, 0, 0.9);
        stop(p);
        CHECK(p.testEngSeq() == 1 && (int)std::lround(p.get(kSequence)) == 2, "seqSwitch: sequence 2 plays: %d", p.testEngSeq());
        auto v = ons(p);
        bool found = false;
        for (auto& e : v) if (e.a == 39 && e.t >= 0.5 - 1e-9 && e.t < 0.5 + kQps) found = true;
        CHECK(found, "seqSwitch: sequence 2 row 4 starts at its Range Start at ppq 0.5 (%zu notes)", v.size());
        c.kind = seqbus::kNow; c.seq = 0;
        if (b) seqbus::post(b, c);
        block(p, {});
        CHECK(p.testEdSeq() == 0 && p.testEngSeq() == 0, "seqSwitch NOW while stopped selects sequence 1");
        block(p, {mpc::MidiEvent::noteOn(0, 61, 100, 0)});
        CHECK(p.testEdSeq() == 1, "a sequence note still selects a sequence after a seqSwitch command");
        block(p, {mpc::MidiEvent::noteOn(0, 60, 100, 0)});
        block(p, {});
        seqbus::unmap(b);
    }

    // ---- Sequence knob while playing: switch at the next bar line (ppq 4)
    clearSeq(p, 0); clearSeq(p, 1);
    addHit(p, 0, 0, 0.5f, 0);
    addHit(p, 1, 0, 0.5f, 1);
    rebuild(p);
    p.testEmits_.clear();
    q = play(p, 0, 1.0);
    p.set(kSequence, 2);
    q = play(p, q, 4.5);
    stop(p);
    {
        double first37 = -1;
        for (auto& e : ons(p)) if (e.a == 37) { first37 = e.t; break; }
        CHECK(near(first37, 4.0), "sequence 2 starts at the bar line: %f", first37);
    }
    p.set(kSequence, 1);
    block(p, {});

    // ---- BITS page (user 2026-12-15): bar-line switch from a bit button, the display, PASTE / CLEAR modes
    {
        auto pick = [&](int n) { p.set(kBitPick, (float)n); };
        auto first = [&](int note, double from) { for (auto& e : ons(p)) if (e.a == note && e.t >= from - 1e-9) return e.t; return -1.0; };
        // a bit button while playing: edited at once, plays from the next bar line at its start; amber / blue
        clearSeq(p, 0); clearSeq(p, 1);
        addHit(p, 0, 0, 0.5f, 0);
        addHit(p, 1, 0, 0.5f, 1);
        rebuild(p);
        p.testEmits_.clear();
        q = play(p, 0, 1.0);
        pick(2);
        q = play(p, q, 1.5);
        CHECK(p.testEdSeq() == 1 && p.testEngSeq() == 0 && p.getInt(kBitCur) == 0 && p.getInt(kBitWait) == 2 && p.getInt(kBitPick) == 0,
              "BITS: a bit button edits bit 2 at once; bit 1 amber, bit 2 blue: %d %d %d %d", p.testEdSeq(), p.testEngSeq(), p.getInt(kBitCur), p.getInt(kBitWait));
        q = play(p, q, 4.5);
        CHECK(near(first(37, 0), 4.0) && p.testEngSeq() == 1 && p.getInt(kBitCur) == 1 && p.getInt(kBitWait) == 0,
              "BITS: bit 2 starts at the bar line, amber, nothing waits: %f", first(37, 0));
        stop(p);
        pick(1); block(p, {}); block(p, {});
        CHECK(p.testEdSeq() == 0 && p.testEngSeq() == 0 && p.getInt(kBitCur) == 0 && p.getInt(kBitWait) == 0, "BITS: stopped, a bit button switches at once");
        // a seqSwitch command that waits for its time shows blue
        {
            seqbus::Bus* b = seqbus::open();
            seqbus::Cmd c; c.writer = 7; c.kind = seqbus::kAt; c.seq = 2; c.ppq = 4.0;
            if (b) seqbus::post(b, c);
            q = play(p, 0, 1.0);
            CHECK(p.getInt(kBitWait) == 3 && p.getInt(kBitCur) == 0, "BITS: a seqSwitch command that waits: bit 3 blue: %d", p.getInt(kBitWait));
            q = play(p, q, 4.2);
            CHECK(p.testEngSeq() == 2 && p.getInt(kBitCur) == 2 && p.getInt(kBitWait) == 0, "BITS: the seqSwitch command at its time: bit 3 amber");
            stop(p);
            seqbus::unmap(b);
            pick(1); block(p, {}); block(p, {});
        }
        // PASTE mode while playing: the tapped bit gets the copy, no switch, nothing waits
        p.set(kSeqCopy, 1); block(p, {}); block(p, {});
        p.set(kSeqPaste, 1); block(p, {});
        p.testEmits_.clear();
        q = play(p, 0, 1.0);
        pick(2);
        q = play(p, q, 1.5);
        CHECK(p.getInt(kBitWait) == 0 && p.testEdSeq() == 0, "PASTE mode: a bit button does not switch: %d", p.getInt(kBitWait));
        q = play(p, q, 4.5);
        CHECK(p.testEngSeq() == 0 && p.testModel().seqs[1].rows[0].count == 1 && p.testModel().seqs[1].rows[1].count == 0 && first(37, 0) < 0,
              "PASTE mode: bit 2 has the copy of bit 1; bit 1 plays on");
        stop(p);
        // PASTE mode: the playing bit gets the copy and sounds at once
        p.set(kSeqPaste, 0); block(p, {});
        clearSeq(p, 2); addHit(p, 2, 0, 0.5f, 2); p.testModel().seqs[2].rows[2].steps = 2; rebuild(p);
        pick(3); block(p, {}); block(p, {});
        p.set(kSeqCopy, 1); block(p, {}); block(p, {});
        pick(1); block(p, {}); block(p, {});
        p.set(kSeqPaste, 1); block(p, {});
        p.testEmits_.clear();
        q = play(p, 0, 1.0);
        pick(1);
        q = play(p, q, 2.0);
        const double t38 = first(38, 1.0);
        CHECK(p.testEngSeq() == 0 && t38 >= 1.0 && t38 < 2.0, "PASTE mode: the playing bit sounds the copy at once: %f", t38);
        stop(p);
        // PASTE mode on the playing bit while another bit waits: the playing bit changes at once, bit 2 still waits
        p.set(kSeqPaste, 0); block(p, {});
        clearSeq(p, 0); addHit(p, 0, 0, 0.5f, 0); rebuild(p);
        p.testEmits_.clear();
        q = play(p, 0, 1.0);
        pick(2);
        q = play(p, q, 1.25);
        CHECK(p.getInt(kSequence) == 2, "BITS: the Bit knob shows the tapped bit (%d)", p.getInt(kSequence));
        p.set(kSeqPaste, 1);
        q = play(p, q, 1.5);
        pick(1);
        q = play(p, q, 3.9);
        const double t38b = first(38, 1.5);
        CHECK(p.testEngSeq() == 0 && p.testEdSeq() == 1 && p.getInt(kBitWait) == 2 && t38b >= 1.5 && t38b < 3.9,
              "PASTE mode on the amber bit while bit 2 waits: bit 1 sounds the copy at once (%f), bit 2 still waits", t38b);
        q = play(p, q, 4.5);
        CHECK(p.testEngSeq() == 1, "then bit 2 starts at the bar line");
        stop(p);
        p.set(kSeqPaste, 0); block(p, {}); pick(1); block(p, {}); block(p, {});
        // CLEAR mode: switches PASTE mode off; the tapped bit becomes a new one, no switch
        p.set(kSeqClear, 1); block(p, {}); block(p, {});
        CHECK(p.getBool(kSeqClear) && !p.getBool(kSeqPaste), "CLEAR mode on switches PASTE mode off");
        pick(2); block(p, {}); block(p, {});
        CHECK(p.testModel().seqs[1].rows[0].count == 0 && p.testEdSeq() == 0 && p.testEngSeq() == 0, "CLEAR mode: bit 2 is new, no switch");
        p.set(kSeqPaste, 1); block(p, {}); block(p, {});
        CHECK(p.getBool(kSeqPaste) && !p.getBool(kSeqClear), "PASTE mode on switches CLEAR mode off");
        {   // paste / clear feedback (user 2026-12-16): the tapped tile flashes for 1 s (Bit Flash: bit / bit + 32)
            const auto ms = [&](int n) { for (int i = 0; i < n * 48 / 64 + 1; ++i) block(p, {}); };   // the plugin's clock is audio time
            const bool modeP = p.getBool(kSeqPaste);
            p.set(kSeqPaste, 0); block(p, {}); p.set(kSeqClear, 0); block(p, {});
            ms(1200);   // an earlier tap's flash is over
            CHECK(p.getInt(kBitFlash) == 0, "flash: none before the test (%d)", p.getInt(kBitFlash));
            { std::lock_guard<std::mutex> l(g_clipMutex); g_clipHas = false; }   // an empty clipboard
            p.set(kSeqPaste, 1); block(p, {});
            p.set(kBitPick, 8); block(p, {}); block(p, {});
            CHECK(p.getInt(kBitFlash) == 0, "flash: a PASTE with an empty clipboard does not flash (%d)", p.getInt(kBitFlash));
            p.set(kSeqCopy, 1); block(p, {}); block(p, {});
            p.set(kBitPick, 8); block(p, {}); block(p, {});
            CHECK(p.getInt(kBitFlash) == 8, "flash: PASTE into bit 8 flashes lime (8): %d", p.getInt(kBitFlash));
            ms(700); block(p, {});
            CHECK(p.getInt(kBitFlash) == 8, "flash: still on after 0.7 s");
            ms(500); block(p, {});
            CHECK(p.getInt(kBitFlash) == 0, "flash: off after 1 s (%d)", p.getInt(kBitFlash));
            p.set(kSeqClear, 1); block(p, {});
            p.set(kBitPick, 9); block(p, {}); block(p, {});
            CHECK(p.getInt(kBitFlash) == 9 + kSeqs, "flash: CLEAR of bit 9 flashes red (41): %d", p.getInt(kBitFlash));
            p.set(kSeqClear, 0); block(p, {}); ms(1200); block(p, {});
            CHECK(p.getInt(kBitFlash) == 0, "flash: the red flash is off after 1 s");
            p.set(kBitFlash, 7); block(p, {});   // as a project saved during a flash brings it back
            ms(500); block(p, {});
            CHECK(p.getInt(kBitFlash) == 7, "flash: a flash from a project stays on at first");
            ms(700); block(p, {});
            CHECK(p.getInt(kBitFlash) == 0, "flash: ... and goes off 1 s after it was first seen");
            p.set(kSeqPaste, modeP ? 1 : 0); block(p, {}); block(p, {});
        }
        // the modes come back as saved after a project load (user 2026-12-15)
        const std::vector<uint8_t> st = p.internalSaveState();
        p.set(kSeqPaste, 0); block(p, {});
        p.internalLoadState(st.data(), st.size());
        block(p, {}); block(p, {});
        CHECK(p.getBool(kSeqPaste) && !p.getBool(kSeqClear), "after a load PASTE mode is on again, as saved");
        p.set(kSeqPaste, 0); block(p, {}); block(p, {});
        clearSeq(p, 0); clearSeq(p, 1); clearSeq(p, 2); rebuild(p);
    }

    // ---- Reset 1 bar: a row of 3 sixteenths restarts at every bar line
    clearSeq(p);
    p.testModel().seqs[0].rows[0].steps = 3; p.testModel().seqs[0].rows[0].rEnd = 2;
    addHit(p, 0, 0, 0.5f);
    p.set(kReset, 1);
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 4.3);
    stop(p);
    {
        bool atBar = false;
        for (auto& e : ons(p)) if (near(e.t, 4.0)) atBar = true;
        // without Reset the hits would fall at 3.75 and 4.5; with Reset there is one at 4.0
        CHECK(atBar, "Reset: a hit at the bar line");
        int n = 0;
        for (auto& e : ons(p)) if (e.t > 3.7 && e.t < 4.0 - 1e-6) ++n;
        CHECK(n == 1, "the hit at 3.75 still plays before the bar: %d", n);
    }
    p.set(kReset, 0);
    block(p, {});

    // ---- a jump: no hit is played twice, the hit at the new position plays
    clearSeq(p);
    addHit(p, 0, 0, 0.5f); addHit(p, 0, 8, 0.5f);   // step 8 = ppq 2
    rebuild(p);
    p.testEmits_.clear();
    play(p, 0, 0.3);
    play(p, 2.0, 2.3);   // locate to ppq 2
    stop(p);
    {
        int at2 = 0;
        for (auto& e : ons(p)) if (near(e.t, 2.0)) ++at2;
        CHECK(at2 == 1, "after the jump the hit at 2.0 plays once: %d", at2);
    }

    // ---- touch: tap the roll at row 5 (from the bottom), step 3 -> a hit of Entry Len in row 5
    clearSeq(p);
    rebuild(p);
    block(p, {});
    {
        auto pv = [](float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); };
        const float x = pv(3.0f / 16 * kGW + 2, kGW), y = pv((4 + 0.5f) * kRowH, kGH);
        p.set(kRollTX, x); p.set(kRollTX + 1, y); block(p, {});
        p.set(kRollTX, 0); block(p, {}); p.set(kRollTX + 1, 0); block(p, {});
        const Row& w = p.testModel().seqs[0].rows[4];
        CHECK(w.count == 1 && near(w.hits[0].st, 3) && near(w.hits[0].len, 1), "tap: hit in row 5 at 3, length 1 (%d)", w.count);
        CHECK(p.testSelRow() == 4, "row 5 selected: %d", p.testSelRow());
        // 1.1: a row label touch switches row 9 off, a second touch on again
        p.set(kLabTX, 0.5f); p.set(kLabTX + 1, pv((8 + 0.5f) * kRowH, kGH)); block(p, {});
        p.set(kLabTX, 0); block(p, {}); p.set(kLabTX + 1, 0); block(p, {});
        CHECK(!p.testModel().seqs[0].rows[8].on && !p.getBool(kOn0 + 8), "label switches row 9 off");
        p.set(kLabTX, 0.5f); p.set(kLabTX + 1, pv((8 + 0.5f) * kRowH, kGH)); block(p, {});
        p.set(kLabTX, 0); block(p, {}); p.set(kLabTX + 1, 0); block(p, {});
        CHECK(p.testModel().seqs[0].rows[8].on && p.getBool(kOn0 + 8), "label switches row 9 on");
    }

    // ---- Row knob on HIT: moves the selected hit to another row
    clearSeq(p);
    addHit(p, 0, 1);
    rebuild(p);
    p.set(kSelRow, 1); block(p, {});
    p.set(kHitNext, 1); block(p, {}); block(p, {});   // 12d: nothing selected: Hit > selects the first hit of Sel Row
    p.set(kHitRow, 7); block(p, {});
    CHECK(p.testModel().seqs[0].rows[0].count == 0 && p.testModel().seqs[0].rows[6].count == 1, "hit moved to row 7");
    CHECK(p.testSelRow() == 6, "row 7 selected");

    // ---- ROW page edits the selected row
    p.set(kRNote, 50); p.set(kRRate, 9); block(p, {});
    CHECK(p.testModel().seqs[0].rows[6].note == 50 && p.testModel().seqs[0].rows[6].rate == 9, "row 7 note 50, rate 1/8");

    // ---- display: the playhead of row 1 is drawn while playing
    clearSeq(p);
    addHit(p, 0, 0);
    rebuild(p);
    play(p, 0, 0.3);
    CHECK(p.testDispStep(0) == 1, "row 1 at step 2 at ppq 0.3: %d", p.testDispStep(0));
    CHECK(p.testComputed(kCellX0 + 1) > 0.0f, "row 1 step square shown (16-step size)");
    CHECK(p.testComputed(kCellX0 + 0) == 0.0f && p.testComputed(kCellX0 + 2) == 0.0f, "the other sizes are parked");
    {   // 2026-11-22: the LANE page shows the VEL lane's playhead (the selected row's step)
        const int oldRow = p.testSelRow();
        p.set(kSelRow, 1); p.set(kLaneSel, 0);
        play(p, 0.3, 0.35);
        CHECK(p.testComputed(kLnPlayX0 + 1) > 0.0f, "VEL lane playhead shown");
        // 2026-11-25: the lane is its own x scale (lane x = roll x * kLK, from Q-Link column 2)
        const float rollLeft = p.testComputed(kCellX0 + 1) * (kOFF + kGW) - kOFF;
        const float want = (rollLeft * kLK + kOFF) / (kOFF + kLW);
        CHECK(std::fabs(p.testComputed(kLnPlayX0 + 1) - want) < 1e-5f, "at the row's step (%f, want %f)", p.testComputed(kLnPlayX0 + 1), want);
        p.set(kSelRow, oldRow + 1); block(p, {}, 0.35);
    }
    stop(p);

    // ---- 1.1: row off: silent, no step square; on again: starts at its Range Start at the next bar
    clearSeq(p);
    addHit(p, 0, 0); addHit(p, 1, 0);
    p.testModel().seqs[0].rows[1].steps = 3; p.testModel().seqs[0].rows[1].rEnd = 2;   // 3-step row: off the bar grid
    p.testModel().seqs[0].rows[1].rStart = 1;
    p.testModel().seqs[0].rows[1].insert([] { Hit h; h.st = 1; h.len = 0.5f; return h; }());
    rebuild(p);
    p.set(kOn0 + 1, 0); block(p, {});
    CHECK(!p.testModel().seqs[0].rows[1].on, "row 2 off");
    p.testEmits_.clear();
    q = play(p, 0, 1.3);
    {
        int n37 = 0;
        for (auto& e : ons(p)) if (e.a == 37) ++n37;
        CHECK(n37 == 0, "an off row sends nothing: %d", n37);
        CHECK(p.testComputed(kCellX0 + 1 * kZoomN + 1) == 0.0f, "an off row shows no step square");
    }
    p.set(kOn0 + 1, 1);
    q = play(p, q, 4.4);
    stop(p);
    {
        double first = -1;
        for (auto& e : ons(p)) if (e.a == 37) { first = e.t; break; }
        CHECK(near(first, 4.0), "row 2 starts at the next bar at its Range Start (hit at step 1): %f", first);
    }
    // a sound op that lands on an off row: silent
    clearSeq(p);
    addHit(p, 0, 0);
    { Hit& h = p.testModel().seqs[0].rows[0].hits[0]; h.ch[0].op = O_SNDP; h.ch[0].prob = 1; h.ch[0].amt = 1; }
    rebuild(p);
    p.set(kOn0 + 1, 0); block(p, {});
    p.testEmits_.clear();
    play(p, 0, 0.2); stop(p);
    CHECK(ons(p).empty(), "SND+ onto an off row: silent (%zu)", ons(p).size());
    p.set(kOn0 + 1, 1); block(p, {});
    // per sequence: sequence 2 keeps its own on/off
    p.set(kOn0 + 3, 0); block(p, {});
    p.set(kSequence, 2); block(p, {});
    CHECK(p.getBool(kOn0 + 3), "sequence 2 row 4 is on");
    p.set(kSequence, 1); block(p, {});
    CHECK(!p.getBool(kOn0 + 3), "sequence 1 row 4 is still off");
    p.set(kOn0 + 3, 1); block(p, {});
    // Steps/Page: 8, 16, 32, 64
    p.set(kZoom, 3); block(p, {});
    p.set(kZoom, 1); block(p, {});

    // ---- 1.1: Nudge -96..96 from the Move position, whatever Snap is
    clearSeq(p);
    addHit(p, 0, 4, 0.5f);
    rebuild(p);
    p.set(kSelRow, 1); block(p, {});
    p.set(kHitNext, 1); block(p, {}); block(p, {});   // 12d: nothing selected: Hit > selects the first hit of Sel Row
    p.set(kNudge, 60); block(p, {});
    CHECK(near(p.testModel().seqs[0].rows[0].hits[0].st, 4 + 60 / 96.0, 1e-5), "nudge +60: %f", p.testModel().seqs[0].rows[0].hits[0].st);
    p.set(kNudge, -96); block(p, {});
    CHECK(near(p.testModel().seqs[0].rows[0].hits[0].st, 3, 1e-5), "nudge -96: %f", p.testModel().seqs[0].rows[0].hits[0].st);
    p.set(kMove, 8); block(p, {});   // Snap 1/4: Move 8 = step 2; the Nudge stays
    CHECK(near(p.testModel().seqs[0].rows[0].hits[0].st, 1, 1e-5) && p.testModel().seqs[0].rows[0].hits[0].nd == -96, "move keeps the nudge: %f", p.testModel().seqs[0].rows[0].hits[0].st);
    CHECK(p.getInt(kNudge) == -96 && p.getInt(kMove) == 8, "knobs show nudge %d move %d", p.getInt(kNudge), p.getInt(kMove));

    // ---- 1.1: pages: 8 steps, < > buttons, a ruler swipe, the limit at the longest row, FOLLOW, lists close on a pick
    p.set(kZoom, 0); block(p, {});
    clearSeq(p);
    p.testModel().seqs[0].rows[2].steps = 24; p.testModel().seqs[0].rows[2].rEnd = 23;   // longest row: 3 pages
    addHit(p, 0, 0);
    rebuild(p);
    p.set(kPageNext, 1); block(p, {});
    CHECK(p.testViewStart() == 8 && !p.getBool(kPageNext) && p.getInt(kViewStart) == 2, "> : page 2 (view %d)", p.testViewStart());
    p.set(kPageNext, 1); block(p, {}); p.set(kPageNext, 1); block(p, {});
    CHECK(p.testViewStart() == 16, "stops at the last page of the longest row: %d", p.testViewStart());
    p.set(kPagePrev, 1); block(p, {});
    CHECK(p.testViewStart() == 8, "< : page 2: %d", p.testViewStart());
    {
        auto pv = [](float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); };
        p.set(kRulTX, pv(400, kGW)); p.set(kRulTX + 1, 0.5f); block(p, {});
        for (int k = 1; k <= 10; ++k) { p.set(kRulTX, pv(400 - k * 20.0f, kGW)); block(p, {}); }   // 200 px to the left
        p.set(kRulTX, 0); block(p, {}); p.set(kRulTX + 1, 0); block(p, {});
        CHECK(p.testViewStart() == 16, "a swipe to the left: one page on (%d)", p.testViewStart());
    }
    p.set(kFollow, 1); p.set(kSelRow, 1); block(p, {});
    play(p, 0, 0.3);
    CHECK(p.testViewStart() == 0, "FOLLOW: back to the page of row 1's playhead: %d", p.testViewStart());
    stop(p);
    p.set(kFollow, 0); block(p, {});
    p.set(kListOpen, 2); block(p, {});
    p.set(kLane0, 3); block(p, {});
    CHECK(p.getInt(kListOpen) == 0, "a pick closes the list: %d", p.getInt(kListOpen));
    p.set(kZoom, 1); block(p, {});

    // ---- 1.1: a knob value between two choices is written back on the choice percSeq took
    clearSeq(p);
    addHit(p, 0, 0);
    rebuild(p);
    p.set(kSelRow, 1); block(p, {});
    p.set(kHitNext, 1); block(p, {}); block(p, {});   // 12d: nothing selected: Hit > selects the first hit of Sel Row
    p.setNormalised(kLane0, 0.0546875f); block(p, {});   // 7/128: between MUTE (1/31) and UNMUTE (2/31)
    CHECK(p.testModel().seqs[0].rows[0].hits[0].ch[0].op == O_MUTE, "Op from the knob value: %d", p.testModel().seqs[0].rows[0].hits[0].ch[0].op);
    CHECK(std::fabs(p.getNormalised(kLane0) - 1.0f / 31) < 1e-6f, "Op knob written back on MUTE: %f", p.getNormalised(kLane0));
    p.setNormalised(kLane0, 0.0f); block(p, {});

    // ---- state: save into a new instance
    clearSeq(p);
    addHit(p, 3, 1.5f, 0.25f);
    p.testModel().seqs[0].rows[3].note = 70;
    // review PS-18: an impossible play range in a chunk comes back inside the row
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume(); waitWorker(); block(u, {});
        Row& q = u.testModel().seqs[1].rows[2];
        q.steps = 16; q.rStart = 200; q.rEnd = -5;
        u.testSaveAll(); block(u, {});
        std::vector<uint8_t> out;
        u.saveExtraState(out);
        PercSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(kFr); w.internalResume(); waitWorker();
        w.loadExtraState(out.data(), out.size());
        w.internalResume(); block(w, {});
        const Row& r = w.testModel().seqs[1].rows[2];
        CHECK(r.rStart == 15 && r.rEnd == 15, "PS-18: range clamped (%d %d)", r.rStart, r.rEnd);
    }
    p.testModel().seqs[0].rows[3].rate = 2;
    p.testModel().seqs[5].rows[7].on = false;
    p.testSaveAll(); block(p, {});
    {
        std::vector<uint8_t> out;
        p.saveExtraState(out);
        PercSeq q2;
        q2.internalSetSampleRate(48000); q2.internalSetBlockSize(kFr); q2.internalResume();
        q2.loadExtraState(out.data(), out.size());
        q2.internalResume();
        block(q2, {});
        const Row& w = q2.testModel().seqs[0].rows[3];
        CHECK(w.count == 1 && near(w.hits[0].st, 1.5f) && near(w.hits[0].len, 0.25f) && w.note == 70 && w.rate == 2,
              "state: row 4 restored (%d)", w.count);
        CHECK(!q2.testModel().seqs[5].rows[7].on && q2.testModel().seqs[5].rows[6].on, "state: row on/off restored");
    }

    // ---- 1.2: < > step buttons (Hit, Row, Move, Length): stop at the ends, Move and Row skip taken places
    {
        auto press = [&](int b) { p.set(b, 1); block(p, {}); block(p, {}); };
        p.set(kSequence, 1); block(p, {});
        clearSeq(p); p.set(kSnap, 0); block(p, {});
        for (int i = 0; i < 5; ++i) addHit(p, 0, (float)(i * 2), 1.0f);   // steps 0 2 4 6 8
        rebuild(p); block(p, {});
        p.set(kSelRow, 1); p.set(kHitSel, 1); block(p, {}); block(p, {});
        for (int i = 0; i < 7; ++i) press(kHitNext);
        CHECK(p.testSel() == 4 && (int)std::lround(p.get(kHitSel)) == 5, "Hit > stops at the last hit: sel %d value %g", p.testSel(), p.get(kHitSel));
        CHECK(p.get(kHitNext) == 0, "the > button is set back to off");
        for (int i = 0; i < 7; ++i) press(kHitPrev);
        CHECK(p.testSel() == 0, "Hit < stops at the first hit: %d", p.testSel());
        press(kMoveNext);   // hit 1 (step 0) -> step 1 is free
        CHECK(near(p.testModel().seqs[0].rows[0].hits[0].st, 1.0f, 1e-4), "Move > to step 1: %f", p.testModel().seqs[0].rows[0].hits[0].st);
        press(kMoveNext);   // step 2 is taken -> skips to step 3
        CHECK(near(p.testModel().seqs[0].rows[0].hits[1].st, 3.0f, 1e-4) && p.testSel() == 1, "Move > skips the taken step 2 to step 3 (sel %d)", p.testSel());
        press(kLenNext);    // length 1 -> the next hit is at step 4: at most 1
        CHECK(near(p.testModel().seqs[0].rows[0].hits[1].len, 1.0f, 1e-4), "Len > stops at the next hit: %f", p.testModel().seqs[0].rows[0].hits[1].len);
        for (int i = 0; i < 16; ++i) addHit(p, 1, (float)i, 1.0f);   // row 2 full
        rebuild(p); block(p, {});
        press(kRowNext);    // row 2 is full -> row 3
        CHECK(p.testSelRow() == 2 && p.testModel().seqs[0].rows[2].count == 1, "Row > skips the full row 2 to row 3: %d", p.testSelRow());
        press(kRowPrev);    // back over the full row 2 to row 1
        CHECK(p.testSelRow() == 0, "Row < skips the full row 2 to row 1: %d", p.testSelRow());
    }

    // ---- 1.3: ratio rate: row 1 at 1/16 x Ratio 2 (+0.00) plays every 1/32 (0.125 quarter)
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u);
        Row& w = u.testModel().seqs[0].rows[0];
        w.steps = 4; w.rEnd = 3; w.mode = 1; w.ratio = 11;   // 2
        for (int i = 0; i < 4; ++i) addHit(u, 0, (float)i, 0.5f);
        rebuild(u);
        u.testEmits_.clear();
        play(u, 0, 1.0);
        stop(u);
        auto v = ons(u);
        CHECK(v.size() == 8, "ratio 2: 8 hits in one quarter: %zu", v.size());
        for (size_t i = 0; i < v.size(); ++i) CHECK(near(v[i].t, i * 0.125, 1e-4), "ratio 2: hit %zu at %f", i, v[i].t);
        // Ratio 1.5 + Fine 0.10 = 1.6: a step is 0.25 / 1.6 quarter
        clearSeq(u);
        Row& w2 = u.testModel().seqs[0].rows[0];
        w2.steps = 4; w2.rEnd = 3; w2.mode = 1; w2.ratio = 9; w2.fine = 10;
        for (int i = 0; i < 4; ++i) addHit(u, 0, (float)i, 0.5f);
        rebuild(u);
        u.testEmits_.clear();
        play(u, 0, 1.0);
        stop(u);
        v = ons(u);
        CHECK(v.size() >= 2 && near(v[1].t, 0.25 / 1.6, 1e-4), "ratio 1.6: 2nd hit at %f", v.size() >= 2 ? v[1].t : -1.0);
    }
    // ---- locks (direct-params): Lock 1 = 900 and Lock 8 = 50 go to their targets 3 ms before the hit
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u);
        Row& w = u.testModel().seqs[0].rows[0];
        w.steps = 4; w.rEnd = 3; u.testSlot(0, 0, 4) = fixedT(1, 0, 514); u.testSlot(0, 0, 11) = fixedT(1, 0, 517);
        addHit(u, 0, 0, 0.5f); addHit(u, 0, 2, 0.5f);
        w.hits[0].lock[0] = 900;         // lock 8 of hit 1 is off
        w.hits[1].lock[7] = 50;          // hit 2: only lock 8
        rebuild(u);
        u.testParams_.clear();
        play(u, 0, 0.75);
        stop(u);
        int n1 = 0, n8 = 0;
        for (auto& e : u.testParams_)
        {
            if (e.id == 514) { ++n1; CHECK(e.val == 900 && near(e.t, 0, 1e-6), "lock 1: 900 at 0 (it cannot be earlier than the start) (%d at %f)", e.val, e.t); }
            if (e.id == 517) { ++n8; CHECK(e.val == 50 && near(e.t, 0.5 - kLead, 1e-4), "lock 8: 50 3 ms before 0.5 (%d at %f)", e.val, e.t); }
        }
        CHECK(n1 == 1 && n8 == 1, "one lock each: %d %d", n1, n8);
        // no target: nothing is sent
        u.testSlot(0, 0, 4) = Target(); rebuild(u); u.testParams_.clear(); play(u, 0, 0.2); stop(u);
        for (auto& e : u.testParams_) CHECK(!(e.val == 900), "a lock without a target sends nothing");
    }
    // ---- parameter lane (direct-params): 4 steps of 1/16, values 100 100 500 500; set only on change; Rest at stop
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u);
        ParamLane& L = u.testModel().seqs[0].rows[0].lane[3];
        u.testSlot(0, 0, 3) = fixedT(1, 0, 520); L.steps = 4; L.rest = 333;
        L.val[0] = 100; L.val[1] = 100; L.val[2] = 500; L.val[3] = 500;
        rebuild(u);
        u.testParams_.clear();
        play(u, 0, 0.99);   // one loop of the lane (4 x 1/16 = 1 quarter)
        std::vector<std::pair<double, int>> v;
        for (auto& e : u.testParams_) if (e.id == 520) v.push_back({e.t, e.val});
        CHECK(v.size() == 2, "lane 4: 100 at 0, 500 at 0.5 (the same value is not sent again): %zu", v.size());
        if (v.size() >= 2) CHECK(v[0].second == 100 && near(v[0].first, 0, 1e-6) && v[1].second == 500 && near(v[1].first, 0.5, 1e-6),
                                 "lane values/times: %d@%f %d@%f", v[0].second, v[0].first, v[1].second, v[1].first);
        u.testParams_.clear();
        stop(u);
        bool rest = false;
        for (auto& e : u.testParams_) if (e.id == 520 && e.val == 333) rest = true;
        CHECK(rest, "lane: Rest 333 at stop");
        // a lock on the same target wins: it comes 3 ms before the hit, the lane step at the hit... (both are set;
        // the later one is the lane at the step) - checked: both arrive
        clearSeq(u);
        Row& w = u.testModel().seqs[0].rows[0];
        ParamLane& L2 = w.lane[0];
        u.testSlot(0, 0, 0) = fixedT(1, 0, 520); L2.steps = 4; for (auto& x : L2.val) x = 640;
        L2.dir = 1; L2.val[0] = 1; L2.val[1] = 2; L2.val[2] = 3; L2.val[3] = 4;
        rebuild(u); u.testParams_.clear(); play(u, 0, 0.99); stop(u);
        std::vector<int> vals;
        for (auto& e : u.testParams_) if (e.id == 520 && e.val <= 4) vals.push_back(e.val);
        CHECK(vals.size() == 4 && vals[0] == 4 && vals[3] == 1, "lane Rev: %zu values, first %d", vals.size(), vals.empty() ? -1 : vals[0]);
    }
    // ---- state PSQ5: rate mode, targets, locks, lanes
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u);
        Row& w = u.testModel().seqs[2].rows[5];
        w.mode = 1; w.ratio = 8; w.fine = -3; u.testSlot(2, 5, 10) = fixedT(2, 256, 4096 + 1637);
        { Target t; t.mode = 2; t.id = 518; u.testSlot(2, 5, 13) = t; }
        w.ccRestV = 777;
        u.testSlot(2, 5, 3) = fixedT(1, 12, 514); w.lane[3].steps = 7; w.lane[3].dir = 2; w.lane[3].fine = 4; w.lane[3].val[6] = 999; w.lane[3].rest = 12;
        addHit(u, 5, 1, 0.5f, 2); w.hits[0].lock[6] = 555;
        u.testSaveAll(); block(u, {});
        std::vector<uint8_t> out;
        u.saveExtraState(out);
        CHECK(out.size() > 4 && out[3] == '5', "state format PSQ5");
        PercSeq q3;
        q3.internalSetSampleRate(48000); q3.internalSetBlockSize(kFr); q3.internalResume();
        q3.loadExtraState(out.data(), out.size());
        q3.internalResume(); block(q3, {});
        const Row& r = q3.testModel().seqs[2].rows[5];
        const Target r10 = q3.testSlotGet(2, 5, 10), r13 = q3.testSlotGet(2, 5, 13), r3 = q3.testSlotGet(2, 5, 3);
        CHECK(r.mode == 1 && r.ratio == 8 && r.fine == -3 && r10.mode == 1 && r10.track == 2 && r10.inst == 256
                  && r10.id == 4096 + 1637, "state: rate mode and lock target (a MATRIX row)");
        CHECK(r13.mode == 2 && r13.id == 518 && r.ccRestV == 777, "state: row-pad CC target (a MATRIX row) and rest");
        CHECK(r3.mode == 1 && r3.inst == 12 && r.lane[3].steps == 7 && r.lane[3].dir == 2 && r.lane[3].fine == 4
                  && r.lane[3].val[6] == 999 && r.lane[3].rest == 12, "state: lane 4");
        CHECK(r.count == 1 && r.hits[0].lock[6] == 555 && r.hits[0].lock[0] == -1, "state: hit locks");
    }
    // ---- state: a PSQ4 project (1.4.0 layout, built here) loads with values scaled and CC numbers dropped
    {
        std::vector<uint8_t> o;
        auto put32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) o.push_back((uint8_t)(x >> (8 * i))); };
        auto putF = [&](float f) { uint32_t u; std::memcpy(&u, &f, 4); put32(u); };
        o.insert(o.end(), {'P', 'S', 'Q', '4'});
        for (int i = 0; i < 4; ++i) put32(0);
        for (int r = 0; r < kRows; ++r) o.push_back(1);
        for (int sq = 0; sq < kSeqs; ++sq)
            for (int r = 0; r < kRows; ++r)
            {
                put32(16); put32(0); put32(15); putF(50); put32(kDefRate); put32(0); put32(36 + r); putF(100);
                put32(102); put32(14); put32(64); put32(1); put32(0); put32(kDefRatio); put32(0);
                for (int k = 0; k < 4; ++k) o.push_back(k == 0 ? 74 : 0);   // lock CCs
                for (int l = 0; l < 2; ++l)
                {
                    o.insert(o.end(), {(uint8_t)(l == 0 ? 20 : 0), 16, (uint8_t)kDefRate, 0, (uint8_t)kDefRatio, 0, 127, 0});
                    for (int k = 0; k < kMaxSteps; ++k) o.push_back(k == 3 ? 127 : 64);
                }
                const int n = (sq == 0 && r == 0) ? 1 : 0;
                put32((uint32_t)n);
                if (n)
                {
                    HitV3 h{};
                    h.st = 0; h.len = 1; h.v = 1; h.d = 0.5f; h.r = 1; h.fd = 0; h.nd = 0;
                    h.lock[0] = 127; h.lock[1] = -1; h.lock[2] = 0; h.lock[3] = -1;
                    const uint8_t* b = reinterpret_cast<const uint8_t*>(&h);
                    o.insert(o.end(), b, b + sizeof h);
                }
            }
        for (int sq = 0; sq < kSeqs; ++sq) o.insert(o.end(), {7, 0, (uint8_t)kDefRate});
        PercSeq q4;
        q4.internalSetSampleRate(48000); q4.internalSetBlockSize(kFr); q4.internalResume();
        q4.loadExtraState(o.data(), o.size());
        q4.internalResume(); block(q4, {});
        const Row& r = q4.testModel().seqs[0].rows[0];
        CHECK(r.count == 1 && r.hits[0].lock[0] == 1000 && r.hits[0].lock[1] == -1 && r.hits[0].lock[2] == 0 && r.hits[0].lock[4] == -1,
              "PSQ4: locks 0..127 -> 0..1000, locks 5-8 off");
        CHECK(r.lane[0].val[3] == 1000 && r.lane[0].val[0] == 504 && r.lane[0].rest == 1000 && !r.lane[0].tgt.on() && !r.lane[2].tgt.on(),
              "PSQ4: lane values scaled, no target");
        CHECK(!r.lockTgt[0].on() && !r.revTgt.on() && r.ccRestV == 504, "PSQ4: CC numbers dropped, CC rest scaled");
        CHECK(q4.testModel().seqs[0].maxSteps == 7, "PSQ4: Max Steps 7 from the file");
        std::vector<uint8_t> o3(o.begin(), o.end() - 3 * kSeqs);   // PSQ3 = PSQ4 without the Max Steps tail
        o3[3] = '3';
        PercSeq n3;
        n3.internalSetSampleRate(48000); n3.internalSetBlockSize(kFr); n3.internalResume();
        n3.loadExtraState(o3.data(), o3.size()); n3.internalResume(); block(n3, {});
        CHECK(n3.testModel().seqs[0].maxSteps == 64 && !n3.testModel().seqs[0].restart && n3.testModel().seqs[0].rows[0].hits[0].lock[0] == 1000,
              "PSQ3 project: Max Steps 64, Restart off (plays as before), locks scaled");
    }
    // ---- the RATE, LOCK and LANE parameters edit the selected row, hit and lane
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u); addHit(u, 2, 1, 0.5f); rebuild(u); block(u, {});
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        knob(kSelRow, 3); knob(kHitNext, 1);   // 12d: nothing selected: Hit > selects the first hit of Sel Row
        knob(kRMode, 1); knob(kRRatio, 9); knob(kRFine, 5);
        const Row& w = u.testModel().seqs[0].rows[2];
        CHECK(w.mode == 1 && w.ratio == 9 && w.fine == 5, "RATE edits the row: %d %d %d", w.mode, w.ratio, w.fine);
        knob(kLock0 + 1, 777); knob(kLock4 + 3, 12);
        CHECK(w.hits[0].lock[1] == 777 && w.hits[0].lock[7] == 12, "LOCK edits locks 2 and 8: %d %d", w.hits[0].lock[1], w.hits[0].lock[7]);
        knob(kLaneSel, 4); knob(kLnSteps, 12); knob(kLnDir, 1); knob(kLnRest, 900);
        CHECK(w.lane[3].steps == 12 && w.lane[3].dir == 1 && w.lane[3].rest == 900 && w.lane[0].steps == 16,
              "LANE edits lane 4 of the row");
        {   // 2026-11-29: drawing a parameter lane by finger keeps the 0..1000 value (was cut to 8 bits); 8 steps on view
            knob(kLaneSel, 1);
            auto lx = [&](int step) { return (((step + 0.5f) / 8.0f * kGW) * kLK - 1.0f) / (kLW - 2.0f); };
            auto ly = [&](float v) { return (v * kVelH - 1.0f) / (kVelH - 2.0f); };
            u.set(kVelTX, lx(2)); u.set(kVelTX + 1, ly(1.0f)); block(u, {}); block(u, {});
            u.set(kVelTX, lx(3)); u.set(kVelTX + 1, ly(0.5f)); block(u, {}); block(u, {});
            u.set(kVelTX, 0); block(u, {}); u.set(kVelTX + 1, 0); block(u, {}); block(u, {});
            CHECK(w.lane[0].val[2] >= 990 && std::abs((int)w.lane[0].val[3] - 500) <= 4,
                  "lane drawn by finger: top %d (want 1000), middle %d (want 500); %d %d %d %d %d %d", w.lane[0].val[2], w.lane[0].val[3], w.lane[0].val[0], w.lane[0].val[1], w.lane[0].val[4], w.lane[0].val[5], w.lane[0].val[6], w.lane[0].val[7]);
        }
        knob(kLaneSel, 0); knob(kLnSteps, 3);
        CHECK(w.lane[0].steps == 16 && w.lane[3].steps == 12, "LANE settings do nothing while VEL is shown");
        u.set(kSelRowNext, 1); block(u, {}); block(u, {});
        CHECK(u.testSelRow() == 3 && u.get(kSelRowNext) == 0, "Row > selects the next row: %d", u.testSelRow());
    }
    // ---- 1.3: CC numbers skip the reserved ones
    CHECK(!ccAllowed(7) && !ccAllowed(64) && !ccAllowed(99) && !ccAllowed(121) && !ccAllowed(0) && ccAllowed(74) && ccAllowed(6),
          "CC skip list");
    CHECK(numCCChoices() == 102 && ccOfIndex(indexOfCC(74)) == 74 && ccOfIndex(0) == 0, "CC choices: %d", numCCChoices());

    waitWorker();
    // ---- COPY of the edited sequence; PASTE / CLEAR modes + a bit button (user 2026-12-15), clipboard shared by instances
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u); addHit(u, 1, 2, 0.5f); u.testSlot(0, 1, 0) = fixedT(1, 0, 40); u.testModel().seqs[0].rows[1].mode = 1; rebuild(u);
        block(u, {});
        auto tap = [&](PercSeq& x, int i) { x.set(i, 1 - x.get(i)); block(x, {}); block(x, {}); };
        u.set(kSequence, 1); block(u, {}); block(u, {});
        tap(u, kSeqCopy);
        CHECK(u.get(kSeqCopy) == 0, "COPY is set back to off");
        u.set(kSequence, 3); block(u, {}); block(u, {});
        auto pick = [&](PercSeq& x, int n) { x.set(kBitPick, (float)n); block(x, {}); block(x, {}); };
        tap(u, kSeqPaste);
        CHECK(u.testModel().seqs[2].rows[1].count == 0 && u.getBool(kSeqPaste), "PASTE: a touch only switches PASTE mode on");
        pick(u, 3);
        CHECK(u.testModel().seqs[2].rows[1].count == 1 && u.testSlotGet(2, 1, 0).id == 40 && u.testModel().seqs[2].rows[1].mode == 1,
              "PASTE: the sequence with all its data");
        PercSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        waitWorker(); block(w, {});
        w.set(kSequence, 5); block(w, {}); block(w, {});
        tap(w, kSeqPaste); pick(w, 5);
        CHECK(w.testModel().seqs[4].rows[1].count == 1 && w.testSlotGet(4, 1, 0).id == 40, "PASTE in another instance");
        tap(u, kSeqClear); pick(u, 3);
        CHECK(u.testModel().seqs[2].rows[1].count == 0 && !u.testSlotGet(2, 1, 0).on() && u.testModel().seqs[2].rows[1].mode == 0
              && u.testModel().seqs[0].rows[1].count == 1, "CLEAR: only the edited sequence, back to a new one");
    }


    // ---- user 2026-12-16: LAYER lists (API 6 param_flags), the PARAM search, TRACK 4 rows
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.testSetPb(&fakepb::api);
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        auto rowTxt = [&](int r) { std::string t; u.formatValue(prRowIdxT(r), 0, t); return t; };
        auto vOf = [](float yTop, int rows) { const float ph = rows * 56.0f - 4 + 16; return (ph - yTop - 1) / (ph - 2); };
        auto touchList = [&](int px, int rows, float yA)
        {
            u.set(px, 0.5f); u.set(px + 1, vOf(yA, rows)); block(u, {});
            u.set(px, 0); block(u, {}); u.set(px + 1, 0); block(u, {}); block(u, {});
        };
        auto typeKey = [&](char c)   // a tap on the search keyboard's key for c (letters only)
        {
            const int i = (int)(std::strchr("QWERTYUIOPASDFGHJKLZXCVBNM", c) - "QWERTYUIOPASDFGHJKLZXCVBNM");
            const skbd::KeyBox b = skbd::keyBox(i);
            u.set(kKbdX, (b.x + b.w / 2.0f - skbd::kPadX) / skbd::kPadW);
            u.set(kKbdY, 1.0f - (b.y + b.h / 2.0f - skbd::kPadY) / skbd::kPadH); block(u, {});
            u.set(kKbdX, 0); block(u, {}); u.set(kKbdY, 0); block(u, {});
        };
        std::string txt;
        knob(kAsPopulate, 1);
        for (int k = 0; k < 40; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); u.formatValue(kAsTrack, 2, txt); if (txt == "2 drum") break; }
        knob(kSelRow, 2);
        const Row& w = u.testModel().seqs[0].rows[1];
        knob(kAsSlot, 4);     // Lock 1
        knob(kAsTarget, 5);   // A06
        touchList(kLtTX, kTrRowsShown, 56 + 20);   // track 2 (drum)
        settle();
        // the lists by LAYER
        CHECK(u.get(kLayerOn) == 1 && rowTxt(1) == "Tuning" && rowTxt(3) == "Level" && rowTxt(4) == "Velocity to Start",
              "LAYER Pad: the pad list + the instrument parameters (%s, %s)", rowTxt(3).c_str(), rowTxt(4).c_str());
        knob(kAsLayer, 2); settle();
        u.formatValue(kAsLayer, u.get(kAsLayer), txt);
        CHECK(txt == "Layer 2" && rowTxt(1) == "Level" && rowTxt(2) == "Play Offset" && rowTxt(3) == "", "LAYER 2: the layer families, names without \"Layer n\" (%s, %s)",
              rowTxt(1).c_str(), rowTxt(2).c_str());
        touchList(kLpTX, kPrRowsV, 2 * 56 + 20);   // Play Offset
        settle();
        u.formatValue(kLockName0, 0, txt);
        CHECK(u.testSlotGet(0, 1, 4).on() && u.testSlotGet(0, 1, 4).inst == 5 && u.testSlotGet(0, 1, 4).id == 3002 && txt == "2 drum A06: Layer 2 Play Offset",
              "a Layer 2 pick: the layer-2 id (%d, %s)", u.testSlotGet(0, 1, 4).id, txt.c_str());
        knob(kAsLayer, 9); settle();
        CHECK(u.testSlotGet(0, 1, 4).id == (3001 | 0x4000) && rowTxt(2) == "Play Offset" && u.get(kPrSel0 + 2) == 1, "LAYER All Layers: the slot moves, its row amber (%d)", u.testSlotGet(0, 1, 4).id);
        knob(kAsTarget, 128); settle();
        CHECK(u.get(kLayerOn) == 0, "TARGET Prog hides LAYER");
        CHECK(rowTxt(1) == "Global Semi Tune" && rowTxt(2) == "", "API 9: Prog lists paramBridge's drum program ids (%s / %s)", rowTxt(1).c_str(), rowTxt(2).c_str());
        fakepb::tuningSafe = false;   // API 9: Tuning not on the pad list
        knob(kAsTarget, 5); knob(kAsLayer, 0); settle();
        CHECK(rowTxt(1) == "Filter Cutoff" && rowTxt(2) == "Level", "API 9: an id off the pad list is not offered (%s / %s)", rowTxt(1).c_str(), rowTxt(2).c_str());
        fakepb::tuningSafe = true;
        // the search: type L E V, then X (no match)
        knob(kSrOpen, 1);
        typeKey('L'); typeKey('E'); typeKey('V'); settle();
        u.formatValue(kSrText, 0, txt);
        CHECK(txt == "LEV" && u.get(kSrEmpty) == 0 && rowTxt(0) == "[none]" && rowTxt(1) == "Level" && rowTxt(2) == "",
              "typing LEV keeps the names that contain it, any case (%s: %s / %s)", txt.c_str(), rowTxt(1).c_str(), rowTxt(2).c_str());
        CHECK(u.get(kSrNoMatch) == 0, "a match: no \"no match\"");
        typeKey('X'); settle(); block(u, {});
        CHECK(rowTxt(1) == "" && u.get(kSrNoMatch) == 1, "LEVX matches nothing: an empty list and \"no match\" (%s)", rowTxt(1).c_str());
        // closing the panel forgets the search
        knob(kLockAs0 + 1, 1);
        CHECK(u.get(kAsOpen) == 1, "the LOCK ASSIGN button opens the panel");
        knob(kSrOpen, 1); typeKey('L'); typeKey('E'); typeKey('V'); typeKey('X'); settle();   // typed in the open panel
        CHECK(u.get(kSrNoMatch) == 1, "the panel's search filters too");
        knob(kAsOpen, 0); settle(); block(u, {});
        u.formatValue(kSrText, 0, txt);
        CHECK(txt.empty() && u.get(kSrEmpty) == 1 && u.get(kSrOpen) == 0 && u.get(kSrNoMatch) == 0 && rowTxt(1) == "Tuning",
              "closing the panel clears the search and closes the keyboard (%s)", rowTxt(1).c_str());
        // Row Pad (user 2026-12-16: as Fixed): a layer pick, LAYER moves it, not while another track is browsed
        knob(kDrumTrack, 2);
        knob(kAsSlot, 12); knob(kAsMode, 2);
        knob(kAsLayer, 2); settle();
        touchList(kLpTX, kPrRowsV, 56 + 20);   // Level (layer 2)
        settle();
        CHECK(u.testSlotGet(0, 1, 12).mode == 2 && u.testSlotGet(0, 1, 12).id == 1047, "Row Pad: a Layer 2 pick (%d %d)", u.testSlotGet(0, 1, 12).mode, u.testSlotGet(0, 1, 12).id);
        knob(kAsLayer, 9); settle();
        CHECK(u.testSlotGet(0, 1, 12).mode == 2 && u.testSlotGet(0, 1, 12).id == (1039 | 0x4000), "Row Pad: LAYER All Layers moves it (%d)", u.testSlotGet(0, 1, 12).id);
        touchList(kLtTX, kTrRowsShown, 20); settle();   // track 1 (drum, not the Drum Track)
        knob(kAsLayer, 5); settle();
        CHECK(u.testSlotGet(0, 1, 12).id == (1039 | 0x4000), "Row Pad: no move while another track is browsed (%d)", u.testSlotGet(0, 1, 12).id);
        touchList(kLtTX, kTrRowsShown, 2 * 56 + 20); settle();   // track 3 (plugin)
        touchList(kLpTX, kPrRowsV, 56 + 20); settle();   // its first parameter
        CHECK(u.testSlotGet(0, 1, 12).mode == 1 && u.testSlotGet(0, 1, 12).track == 3 && u.testSlotGet(0, 1, 12).inst == 256 && u.testSlotGet(0, 1, 12).id == 4096,
              "Row Pad + a plugin parameter: the slot becomes Fixed (%d %d %d %d)", u.testSlotGet(0, 1, 12).mode, u.testSlotGet(0, 1, 12).track, u.testSlotGet(0, 1, 12).inst, u.testSlotGet(0, 1, 12).id);
        // a PARAM touch before the worker rebuilt the list for a new browse picks nothing (bug found 2026-12-16)
        knob(kAsSlot, 5);   // Lock 2, empty
        u.set(kAsTrack, 2); block(u, {});   // drum track; the list is still the plugin's
        u.set(kLpTX, 0.5f); u.set(kLpTX + 1, vOf(56 + 20, kPrRowsV)); block(u, {});
        u.set(kLpTX, 0); block(u, {}); u.set(kLpTX + 1, 0); block(u, {});
        CHECK(!u.testSlotGet(0, 1, 5).on(), "a touch on a list built for the last browse picks nothing (%d %d %d)", u.testSlotGet(0, 1, 5).track, u.testSlotGet(0, 1, 5).inst, u.testSlotGet(0, 1, 5).id);
        settle();
        // opening a panel starts with an empty search (user 2026-12-16)
        knob(kSrOpen, 1); typeKey('T'); settle();
        knob(kLockAs0 + 2, 1); settle();
        u.formatValue(kSrText, 0, txt);
        CHECK(u.get(kAsOpen) == 1 && txt.empty() && u.get(kSrOpen) == 0 && rowTxt(1) == "Level" && rowTxt(2) == "Play Offset", "a panel opens with an empty search (LAYER 5 list, unfiltered) (%s; open %g, kbd %g, rows %s / %s, layer %g)", txt.c_str(), u.get(kAsOpen), u.get(kSrOpen), rowTxt(1).c_str(), rowTxt(2).c_str(), u.get(kAsLayer));
        knob(kAsOpen, 0);
        // after a load (reset() on the next block, as the framework does) the keyboard is closed with no text
        knob(kSrOpen, 1); typeKey('L'); knob(kKbdDig, 1);
        {
            const std::vector<uint8_t> st = u.internalSaveState();
            PercSeq v;
            v.internalSetSampleRate(48000); v.internalSetBlockSize(64); v.internalResume();
            waitWorker(); block(v, {});
            v.internalLoadState(st.data(), st.size()); v.reset(); block(v, {});
            v.formatValue(kSrText, 0, txt);
            CHECK(v.get(kSrOpen) == 0 && v.get(kSrEmpty) == 1 && v.get(kKbdDig) == 0 && txt.empty(),
                  "after a load: keyboard closed, no text, SEARCH shown (%g %g %g '%s')", v.get(kSrOpen), v.get(kSrEmpty), v.get(kKbdDig), txt.c_str());
        }
        knob(kSrOpen, 0);
        {   // a load into the same instance, then typing hides SEARCH (bug found 2026-12-16: a stale display cache)
            knob(kSrOpen, 1); typeKey('L');
            const std::vector<uint8_t> st = u.internalSaveState();
            u.internalLoadState(st.data(), st.size()); u.reset(); block(u, {}); block(u, {});
            knob(kSrOpen, 1); typeKey('E');
            u.formatValue(kSrText, 0, txt);
            CHECK(txt == "E" && u.get(kSrEmpty) == 0, "after a load, typing hides SEARCH ('%s', Search Empty %g)", txt.c_str(), u.get(kSrEmpty));
            knob(kSrOpen, 0);
        }
        // TRACK shows 4 rows: 5 tracks scroll by one Q-Link step
        u.set(kTrQS, 0.5f + 1.0f / 128); block(u, {}); block(u, {});
        u.formatValue(kTrRow0, 0, txt);
        CHECK(txt == "2 drum", "TRACK: 4 rows, so 5 tracks scroll (%s)", txt.c_str());
    }

    // ---- direct-params: ASSIGN page (fake paramBridge): knobs, row pad, LEARN, All Rows, Off
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.testSetPb(&fakepb::api);
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        // 2026-11-28 round 3 (user): only a touch selects; TRACK browses, PARAM assigns, [none] clears
        block(u, {});
        CHECK((int)std::lround(u.get(kAsSlot)) == 12 && u.get(kAsOpen) == 0, "the CHANCE ASSIGN sub-page starts on REV, the panel closed");
        std::string txt;
        knob(kAsPopulate, 1);
        for (int k = 0; k < 40; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); u.formatValue(kAsTrack, 2, txt); if (txt == "2 drum") break; }
        CHECK(txt == "2 drum", "POPULATE fetches the track texts (%s)", txt.c_str());
        u.formatValue(kAsTrack, 3, txt);
        CHECK(txt == "3 percSeq", "a plugin track shows number + name (%s)", txt.c_str());
        // the pad values as the MPC sends them: press (x, y), drag (y), lift (x 0, then y 0)
        auto vOf = [](float yTop, int rows) { const float ph = rows * 56.0f - 4 + 16; return (ph - yTop - 1) / (ph - 2); };
        auto touchList = [&](int px, int rows, float yA, float yB)
        {
            u.set(px, 0.5f); u.set(px + 1, vOf(yA, rows)); block(u, {});
            if (yB != yA) { u.set(px + 1, vOf(yB, rows)); block(u, {}); }
            u.set(px, 0); block(u, {}); u.set(px + 1, 0); block(u, {}); block(u, {});
        };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        auto rowTxt = [&](int r) { std::string t; u.formatValue(prRowIdxT(r), 0, t); return t; };
        knob(kSelRow, 2);
        const Row& w = u.testModel().seqs[0].rows[1];
        knob(kAsSlot, 4);     // Lock 1 (as the LOCK page's ASSIGN button)
        knob(kAsTarget, 5);   // A06
        touchList(kLtTX, kTrRowsShown, 56 + 20, 56 + 20);   // track 2 (drum)
        settle();
        CHECK((int)std::lround(u.get(kAsTrack)) == 2 && !u.testSlotGet(0, 1, 4).on(), "a TRACK touch only browses");
        CHECK(rowTxt(0) == "[none]" && rowTxt(1) == "Tuning" && rowTxt(3) == "Level", "PARAM: [none] on top, then the pad parameters (%s / %s)",
              rowTxt(0).c_str(), rowTxt(3).c_str());
        touchList(kLpTX, kPrRowsV, 2 * 56 + 20, 2 * 56 + 30);   // Filter Cutoff, 10 px of movement: still a tap
        settle();
        CHECK(u.testSlotGet(0, 1, 4).mode == 1 && u.testSlotGet(0, 1, 4).track == 2 && u.testSlotGet(0, 1, 4).inst == 5 && u.testSlotGet(0, 1, 4).id == 514 && (int)std::lround(u.get(kAsMode)) == 1,
              "a PARAM touch assigns (Mode Off -> Fixed): %d %d %d %d", u.testSlotGet(0, 1, 4).mode, u.testSlotGet(0, 1, 4).track, u.testSlotGet(0, 1, 4).inst, u.testSlotGet(0, 1, 4).id);
        block(u, {});
        u.formatValue(kLockName0 + 0, 0, txt);
        CHECK(u.get(kLockOn0 + 0) == 1 && txt == "2 drum A06: Filter Cutoff", "an assigned lock: amber ASSIGN and its name (%s)", txt.c_str());
        CHECK(u.get(kPrSel0 + 2) == 1 && u.get(kPrSel0) == 0 && u.get(kTrSel0 + 1) == 1 && u.get(kTrSel0) == 0, "the assigned parameter and the track are amber");
        {   // 2026-11-29 (user issue 2): Target turned away and back keeps the assignment and its amber row
            knob(kAsTarget, 6); settle();
            CHECK(u.testSlotGet(0, 1, 4).on() && u.testSlotGet(0, 1, 4).inst == 5 && u.testSlotGet(0, 1, 4).id == 514, "Target away: the slot kept (%d %d)", u.testSlotGet(0, 1, 4).inst, u.testSlotGet(0, 1, 4).id);
            knob(kAsTarget, 128); settle();
            knob(kAsTarget, 5); settle();
            CHECK(u.testSlotGet(0, 1, 4).on() && u.testSlotGet(0, 1, 4).inst == 5 && u.testSlotGet(0, 1, 4).id == 514 && u.get(kPrSel0 + 2) == 1,
                  "Target back: the slot kept and amber (%d %d %d, amber %f)", u.testSlotGet(0, 1, 4).mode, u.testSlotGet(0, 1, 4).inst, u.testSlotGet(0, 1, 4).id, u.get(kPrSel0 + 2));
        }
        touchList(kLtTX, kTrRowsShown, 2 * 56 + 20, 2 * 56 + 20);   // track 3 (plugin)
        settle();
        CHECK((int)std::lround(u.get(kAsTarget)) == 129 && u.testSlotGet(0, 1, 4).on() && u.get(kPrSel0) == 1,
              "browsing a plugin track: Target Plug, the slot kept, [none] amber (%f)", u.get(kAsTarget));
        CHECK(u.get(kTgtOn) == 0, "user 2026-11-29: a plugin track hides Target (Target On %f)", u.get(kTgtOn));
        knob(kAsTarget, 5); settle();
        CHECK((int)std::lround(u.get(kAsTarget)) == 129 && u.get(kTgtOn) == 0, "on a plugin track a Target turn goes back to Plug (%f)", u.get(kAsTarget));
        touchList(kLtTX, kTrRowsShown, 56 + 20, 56 + 20);   // back to track 2
        settle();
        CHECK((int)std::lround(u.get(kAsTarget)) == 5 && u.get(kPrSel0 + 2) == 1, "back on the drum track: the last pad target, the parameter amber again");
        CHECK(u.get(kTgtOn) == 1, "a drum track shows Target again");
        touchList(kLpTX, kPrRowsV, 20, 20);   // [none]
        settle();
        CHECK(!u.testSlotGet(0, 1, 4).on() && (int)std::lround(u.get(kAsMode)) == 0, "[none] clears the slot");
        block(u, {});
        u.formatValue(kLockName0 + 0, 0, txt);
        CHECK(u.get(kLockOn0 + 0) == 0 && txt == "-", "a cleared lock: grey ASSIGN, name \"-\" (%s)", txt.c_str());
        knob(kAsMode, 1);
        CHECK(!u.testSlotGet(0, 1, 4).on(), "Mode Fixed on an empty slot assigns nothing");
        knob(kAsSlot, 12); knob(kAsMode, 2);
        touchList(kLpTX, kPrRowsV, 56 + 20, 56 + 20);   // Tuning
        CHECK(u.testSlotGet(0, 1, 12).mode == 2 && u.testSlotGet(0, 1, 12).id == 513, "REV row pad -> Tuning (%d %d)", u.testSlotGet(0, 1, 12).mode, u.testSlotGet(0, 1, 12).id);
        knob(kAsMode, 1);
        CHECK(u.testSlotGet(0, 1, 12).mode == 1 && u.testSlotGet(0, 1, 12).track == (int)std::lround(u.get(kDrumTrack)) && u.testSlotGet(0, 1, 12).id == 513, "Row Pad -> Fixed: the Drum Track, the parameter kept (%d %d)", u.testSlotGet(0, 1, 12).mode, u.testSlotGet(0, 1, 12).track);
        knob(kAsSlot, 0);
        CHECK((int)std::lround(u.get(kAsMode)) == 0, "the knobs follow the slot (L1 has no target)");
        knob(kAsLearn, 1);
        for (int k = 0; k < 40 && !u.testSlotGet(0, 1, 0).on(); ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
        CHECK(u.testSlotGet(0, 1, 0).mode == 1 && u.testSlotGet(0, 1, 0).track == 2 && u.testSlotGet(0, 1, 0).inst == 5 && u.testSlotGet(0, 1, 0).id == 514,
              "LEARN: lane 1 gets the moved parameter, not our own echo (%d %d %d)", u.testSlotGet(0, 1, 0).track, u.testSlotGet(0, 1, 0).inst, u.testSlotGet(0, 1, 0).id);
        block(u, {});
        CHECK(u.get(kLaneMark0 + 0) == 1 && u.get(kLaneMark0 + 1) == 0, "an assigned lane: its pad mark");
        block(u, {}); block(u, {});
        CHECK(u.get(kAsLearn) == 0, "LEARN switches itself off");
        {   // keygroup LEARN; TARGET = KG n and LAYER = the layer (user 2026-12-16; was the layer Target of 2026-11-29)
            std::string nt;
            fakepb::learnT = 4; fakepb::learnI = 0; fakepb::learnId = 1047;   // track 4 keygroup, KG 1, Layer 2 Level
            knob(kAsSlot, 1); knob(kLaneSel, 2);
            knob(kAsLearn, 1);
            for (int k = 0; k < 40 && !u.testSlotGet(0, 1, 1).on(); ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
            settle();
            CHECK(u.testSlotGet(0, 1, 1).mode == 1 && u.testSlotGet(0, 1, 1).track == 4 && u.testSlotGet(0, 1, 1).inst == 0 && u.testSlotGet(0, 1, 1).id == 1047,
                  "keygroup LEARN: lane 2 = track 4, KG 1, Layer 2 Level (%d %d %d)", u.testSlotGet(0, 1, 1).track, u.testSlotGet(0, 1, 1).inst, u.testSlotGet(0, 1, 1).id);
            std::string lt;
            u.formatValue(kAsTarget, u.get(kAsTarget), nt);
            u.formatValue(kAsLayer, u.get(kAsLayer), lt);
            CHECK((int)std::lround(u.get(kAsTarget)) == 0 && nt == "KG 1" && (int)std::lround(u.get(kAsLayer)) == 2 && lt == "Layer 2"
                  && u.get(kTgtOn) == 1 && u.get(kLayerOn) == 1, "TARGET shows KG 1, LAYER Layer 2 (%s, %s)", nt.c_str(), lt.c_str());
            u.formatValue(kLaneName, 0, nt);
            CHECK(nt == "4 keygroup KG 1: Layer 2 Level", "the lane's target name (%s)", nt.c_str());
            waitWorker(); waitWorker();   // review PS-1: the worker builds the status text and fetches the name
            u.formatValue(kAsText, 0, nt);
            CHECK(nt == "4 keygroup KG 1: Layer 2 Level", "user 2026-11-29: the status line shows the same name (%s)", nt.c_str());
            settle();
            CHECK(rowTxt(0) == "[none]" && rowTxt(1) == "Level" && rowTxt(2) == "Play Offset" && u.get(kPrSel0 + 1) == 1,
                  "keygroup PARAM: the Layer 2 list, the assigned parameter amber (%s / %s)", rowTxt(1).c_str(), rowTxt(2).c_str());
            knob(kAsLayer, 9); settle();
            u.formatValue(kLaneName, 0, nt);
            CHECK(u.testSlotGet(0, 1, 1).id == (1039 | 0x4000) && nt == "4 keygroup KG 1: All Layers Level", "LAYER All Layers moves the slot (%d, %s)", u.testSlotGet(0, 1, 1).id, nt.c_str());
            fakepb::setLog.clear();
            u.testPbSend(4, 0, u.testSlotGet(0, 1, 1).id, 500);
            bool eight = fakepb::setLog.size() == 8;
            for (auto& e : fakepb::setLog) eight = eight && e[0] == 4 && e[1] == 0;
            CHECK(eight && fakepb::setLog[0][2] == 1039 && fakepb::setLog[4][2] == 2001 && fakepb::setLog[7][2] == 2004,
                  "All Layers writes the 8 layers' Level (%zu sets)", fakepb::setLog.size());
            knob(kAsLayer, 0); settle();
            u.formatValue(kAsLayer, u.get(kAsLayer), lt);
            CHECK(u.testSlotGet(0, 1, 1).id == (1039 | 0x4000) && lt == "Keygroup" && rowTxt(1) == "Tuning",
                  "LAYER 0: the slot stays on its layer parameter, the list shows the keygroup's own (%d, %s, %s)", u.testSlotGet(0, 1, 1).id, lt.c_str(), rowTxt(1).c_str());
            knob(kAsLayer, 5); settle();
            CHECK(u.testSlotGet(0, 1, 1).id == 2001, "Layer 5 = the family's layer-5 id (%d)", u.testSlotGet(0, 1, 1).id);
            // a keygroup parameter that is not a layer parameter: LAYER does not move it
            fakepb::learnT = 4; fakepb::learnI = 2; fakepb::learnId = 518;   // KG 3 Level
            knob(kAsLearn, 1);
            for (int k = 0; k < 40 && u.testSlotGet(0, 1, 1).id != 518; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
            settle();
            knob(kAsLayer, 7); settle();
            u.formatValue(kLaneName, 0, nt);
            u.formatValue(kAsTarget, u.get(kAsTarget), lt);
            CHECK(u.testSlotGet(0, 1, 1).id == 518 && nt == "4 keygroup KG 3: Level" && lt == "KG 3", "non-layer: LAYER does not move it (%d, %s, %s)", u.testSlotGet(0, 1, 1).id, nt.c_str(), lt.c_str());
            // CV: always program-level, Target hidden
            fakepb::learnT = 5; fakepb::learnI = 257; fakepb::learnId = 1417;
            knob(kAsLearn, 1);
            for (int k = 0; k < 40 && u.testSlotGet(0, 1, 1).id != 1417; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
            settle();
            u.formatValue(kLaneName, 0, nt);
            CHECK(u.testSlotGet(0, 1, 1).track == 5 && u.testSlotGet(0, 1, 1).inst == 257 && u.get(kTgtOn) == 0 && (int)std::lround(u.get(kAsTarget)) == 128 && nt == "5 cv Prog: CV Out 1",
                  "CV LEARN: Prog, Target hidden (%s)", nt.c_str());
            CHECK(u.get(kLayerOn) == 0, "a CV track hides LAYER");
            settle();
            CHECK(rowTxt(0) == "[none]" && rowTxt(1) == "CV Out 1" && rowTxt(2) == "CV Out 5" && rowTxt(3) == "CV Out 2" && u.get(kPrSel0 + 1) == 1 && u.get(kPrSel0) == 0, "CV PARAM: [none], then the outputs by socket, the learned one amber (%s)", rowTxt(1).c_str());
            knob(kAsTrack, 4); settle();
            CHECK(rowTxt(0) == "[none]" && u.get(kPrSel0) == 1 && (int)std::lround(u.get(kAsTarget)) == 128 && u.get(kLayerOn) == 0,
                  "a keygroup track at Prog (from the CV slot): [none] amber, LAYER hidden (%s)", rowTxt(0).c_str());
            knob(kLaneSel, 0); knob(kAsSlot, 0);
        }
        knob(kAsAll, 1);
        bool all = true;
        for (int r = 0; r < kRows; ++r) all = all && u.testSlotGet(0, r, 0).id == 514;
        CHECK(all && u.get(kAsAll) == 0, "All Rows copies the slot's target to every row");
        knob(kAsMode, 0);
        CHECK(!u.testSlotGet(0, 1, 0).on() && !u.testSlotGet(0, 0, 0).on(), "MATRIX: after ALL ROWS the slot is one All rows row: Mode Off clears it for every row");
        // a plugin without names: 256 entries "0" .. "255" after [none]; drags, the bar, the Q-Link scroll
        knob(kAsTrack, 1); knob(kAsTarget, 129);   // Track first: a drum track sets a pad Target
        settle();
        touchList(kLpTX, kPrRowsV, 400, 400 - 3.5f * 56);   // the finger moves up 3.5 rows
        CHECK(rowTxt(0) == "2" && !u.testSlotGet(0, 1, 0).on(), "a drag scrolls whole rows and picks nothing (%s)", rowTxt(0).c_str());
        touchList(kLpTX, kPrRowsV, 100, 530);   // down past the start
        CHECK(rowTxt(0) == "[none]", "the list stops at the first entry (%s)", rowTxt(0).c_str());
        {   // the bar: 10 of 257 rows -> round(556 * 10 / 257) = 22 px = pieces 16, 4, 2 at the top
            bool ok = true;
            for (int p = 0; p < kBarPieces; ++p) ok = ok && (u.get(kPrBar0 + 2 * p) == 1.0f) == (p == 4 || p == 2 || p == 1);
            ok = ok && u.get(kPrBar0 + 2 * 4 + 1) == 1.0f && std::fabs(u.get(kPrBar0 + 2 * 2 + 1) - (1 - 16 / 556.0f)) < 1e-4f;
            CHECK(ok, "the position bar is 22 px at the top");
        }
        u.set(kPrQS, 0.5f + 1.0f / 128); block(u, {}); block(u, {});
        u.formatValue(kPrQS, 0, txt);
        CHECK(rowTxt(0) == "0" && txt == "2 / 257", "a Q-Link step scrolls one row and selects nothing (%s, %s)", rowTxt(0).c_str(), txt.c_str());
        for (int k = 0; k < 40; ++k) touchList(kLpTX, kPrRowsV, 500, 0);   // up past the end
        CHECK(rowTxt(kPrRowsV - 1) == "255", "the list stops at the last entry (%s)", rowTxt(kPrRowsV - 1).c_str());
        // the assign panel: the ASSIGN buttons on LOCK and LANE
        knob(kLockAs0 + 2, 1);
        u.formatValue(kAsTitle, 0, txt);
        CHECK((int)std::lround(u.get(kAsSlot)) == 6 && u.get(kAsOpen) == 1 && u.get(kLockAs0 + 2) == 0 && txt == (u.testMxOf(0, 1, 6) >= 0 ? "MOD " + std::to_string(u.testMxOf(0, 1, 6) + 1) + " TARGET" : std::string("MOD TARGET")),
              "LOCK ASSIGN 3 opens the panel of its MATRIX row, 'MOD TARGET' before a row exists (%s)", txt.c_str());
        u.formatValue(kAsHint, 0, txt);
        CHECK(txt == "Q-Link 15: scroll, Q-Link 14: page, Q-Link 11: Target, Q-Link 12: Layer", "the LOCK panel hint (%s)", txt.c_str());
        knob(kAsOpen, 0);
        CHECK((int)std::lround(u.get(kAsSlot)) == 12, "closing the panel: the sub-page edits REV again");
        knob(kLaneSel, 0); knob(kLaneAs, 1);
        CHECK(u.get(kAsOpen) == 0, "LANE ASSIGN does nothing while VEL is shown");
        knob(kLaneSel, 2); knob(kLaneAs, 1);
        u.formatValue(kAsTitle, 0, txt);
        CHECK((int)std::lround(u.get(kAsSlot)) == 1 && u.get(kAsOpen) == 1 && txt == "MOD " + std::to_string(u.testMxOf(0, 1, 1) + 1) + " TARGET", "LANE ASSIGN opens the panel of its MATRIX row (%s)", txt.c_str());
        u.formatValue(kAsHint, 0, txt);
        CHECK(txt == "Q-Link 14: scroll, Q-Link 13: page, Q-Link 3: Target, Q-Link 6: Layer", "the LANE panel hint (%s)", txt.c_str());
        knob(kAsOpen, 0);
        u.formatValue(kAsHint, 0, txt);
        CHECK(txt == "Q-Link 5: TRACK, Q-Link 9: PARAM, Q-Link 10: PAGE, Q-Link 7: Layer", "the sub-page hint (%s)", txt.c_str());
        knob(kAsOp, 1);
        CHECK((int)std::lround(u.get(kAsSlot)) == 13, "the CC pad: the sub-page edits CC");
        u.testSetPb(nullptr);
    }

    // ---- 2026-11-24: LANE drawing knobs (CC lane: step and value; VEL: hit and VEL) and the cursor marker
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u);
        addHit(u, 0, 0); addHit(u, 0, 2);
        Row& w = u.testModel().seqs[0].rows[0];
        w.hits[1].v = 0.5f;
        w.lane[0].steps = 8; w.lane[0].val[3] = 20;
        rebuild(u); block(u, {});
        u.set(kLaneSel, 1); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 1, "CC lane: Lane Step starts at step 1 (%f)", u.get(kLnStep));
        u.set(kLnStep, 4); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnValue)) == 20, "Lane Step 4 shows the value of step 4 (%f)", u.get(kLnValue));
        u.set(kLnNext, 1); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 5 && u.get(kLnNext) == 0, "> moves Lane Step to 5 and goes off (%f)", u.get(kLnStep));
        u.set(kLnPrev, 1); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 4, "< moves Lane Step back to 4 (%f)", u.get(kLnStep));
        bool shown = false;
        for (int k = 0; k < kZoomN; ++k) shown = shown || u.get(kLnCurX0 + k) > 0;
        CHECK(shown, "the cursor marker shows");
        u.set(kLnValue, 99); block(u, {}); block(u, {});
        CHECK(w.lane[0].val[3] == 99, "Lane Value sets the value at the cursor (%d)", w.lane[0].val[3]);
        u.set(kLnStep, 20); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 8, "Lane Step stops at the lane's Steps (%f)", u.get(kLnStep));
        u.set(kLaneSel, 0); block(u, {}); block(u, {});
        shown = false;
        for (int k = 0; k < kZoomN; ++k) shown = shown || u.get(kLnCurX0 + k) > 0;
        CHECK(!shown, "no cursor marker on the VEL lane");
        u.set(kLnStep, 2); block(u, {}); block(u, {});
        CHECK(u.testSel() == 1, "VEL lane: Lane Step selects hit 2 (%d)", u.testSel());
        CHECK((int)std::lround(u.get(kLnValue)) == 500, "VEL lane: Lane Value shows VEL 50 %% as 500 (%f)", u.get(kLnValue));
        u.set(kLnValue, 1000); block(u, {}); block(u, {});
        CHECK(std::fabs(w.hits[1].v - 1.0f) < 1e-4f, "VEL lane: Lane Value 1000 sets VEL 100 %% (%f)", w.hits[1].v);
        u.set(kSelUndo, 1); block(u, {}); u.set(kSelUndo, 0); block(u, {}); block(u, {});   // review PAR-2: an UNDO step
        CHECK(std::fabs(w.hits[1].v - 0.5f) < 1e-4f, "PAR-2: UNDO takes the Lane Value edit back to VEL 50 %% (%f)", w.hits[1].v);
    }

    // ---- 2026-11-25: idle rows tick once per block (performance). Differential test: the same random
    // patterns, events and transport in two instances, one forced to the per-sample path; every queued
    // message (time, type, note, value) and every step change must be identical.
    {
        struct Run { int frames; double sr, bpm; int swing; bool sndNext; uint32_t seed; };
        const Run runs[] = {{128, 44100, 120, 50, false, 1}, {128, 44100, 133, 62, false, 2}, {32, 48000, 97, 75, false, 3},
                            {512, 44100, 140, 50, false, 4}, {128, 44100, 120, 66, true, 5}, {64, 48000, 180, 58, false, 6},
                            {128, 44100, 75, 75, false, 7}, {256, 44100, 120, 50, false, 8}};
        int totalEmits = 0;
        for (const Run& R : runs)
        {
            PercSeq a, b;
            b.testNoSkip = true;
            for (PercSeq* p : {&a, &b}) { p->internalSetSampleRate(R.sr); p->internalSetBlockSize(R.frames); p->internalResume(); }
            waitWorker();
            uint32_t rs = R.seed * 2654435761u + 1;
            auto rnd = [&](int n) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return (int)(rs % (uint32_t)n); };
            for (int s = 0; s < 2; ++s)
                for (int r = 0; r < kRows; ++r)
                {
                    Row w; w.note = 36 + r; w.revCC = 102 + r; w.ccNum = 14 + r;
                    w.steps = 1 + rnd(16); w.rStart = rnd(w.steps); w.rEnd = w.rStart + rnd(w.steps - w.rStart);
                    w.swing = (float)R.swing; w.rate = rnd(15); w.dir = rnd(3);
                    if (rnd(4) == 0) { w.mode = 1; w.ratio = rnd(15); w.fine = rnd(21) - 10; }
                    const int nh = rnd(5);
                    for (int k = 0; k < nh; ++k)
                    {
                        Hit h; h.st = rnd(w.steps * 4) / 4.0f; h.len = (1 + rnd(8)) / 4.0f; h.v = (20 + rnd(81)) / 100.0f;
                        h.r = (int8_t)(1 + rnd(8)); h.d = (5 + rnd(91)) / 100.0f; h.fd = (int8_t)(rnd(101) - 50);
                        for (int l = 0; l < kLanes; ++l)
                            if (rnd(3) == 0)
                            {
                                int op = 1 + rnd(kNumOps - 1);
                                if (op == O_SNDNEXT && !R.sndNext) op = O_FLAM;
                                h.ch[l].op = (uint8_t)op; h.ch[l].prob = (30 + rnd(71)) / 100.0f;
                                h.ch[l].ptn = (uint8_t)rnd(4); h.ch[l].amt = (uint8_t)rnd(5);
                            }
                        w.insert(h);
                    }
                    if (R.sndNext && r == 3 && w.count > 0) w.hits[0].ch[0].op = O_SNDNEXT;
                    a.testModel().seqs[s].rows[r] = w; b.testModel().seqs[s].rows[r] = w;
                }
            // 2026-11-25: Max Steps and the Restart cycle (a boundary inside a block must not let a row skip)
            for (int s = 0; s < 2; ++s)
            {
                const int mx = 1 + rnd(16);                       // short cycles: many restarts in 40 s
                const bool rst = rnd(4) != 0;
                const int rr = rnd(10);                           // 1/64 ... 1/8
                for (PercSeq* p : {&a, &b}) { Sequence& q = p->testModel().seqs[s]; q.maxSteps = mx; q.restart = rst; q.restartRate = rr; }
            }
            for (PercSeq* p : {&a, &b}) { p->internalResume(); }
            const double qps = R.bpm / 60.0 / R.sr;
            double ppq = 0;
            auto blk = [&](PercSeq& p, double q, std::vector<mpc::MidiEvent> ev) {
                static float l[512], rr[512];
                float* outs[2] = {l, rr};
                mpc::ProcessContext ctx;
                ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = R.frames; ctx.sampleRate = R.sr;
                ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
                ctx.transport.valid = ctx.transport.playing = ctx.transport.ppqValid = ctx.transport.tempoValid = true;
                ctx.transport.bpm = R.bpm; ctx.transport.ppqPos = q; ctx.transport.timeSigNumerator = 4; ctx.transport.timeSigDenominator = 4;
                p.process(ctx);
            };
            const int blocks = (int)(40.0 * R.sr / R.frames);   // 40 s
            for (int k = 0; k < blocks; ++k)
            {
                std::vector<mpc::MidiEvent> ev;
                if (k == blocks / 5) ev.push_back(mpc::MidiEvent::noteOn(R.frames / 2, kSeqNote0 + 1, 100));   // sequence note
                if (k == blocks / 4) for (PercSeq* p : {&a, &b}) p->set(kReset, 2);                          // Reset every 2 bars
                if (k == blocks / 3) for (PercSeq* p : {&a, &b}) p->set(kOn0 + 5, 0);                        // a row off
                if (k == blocks / 3 + 300) for (PercSeq* p : {&a, &b}) p->set(kOn0 + 5, 1);                  // and on again
                if (k == blocks / 2) for (PercSeq* p : {&a, &b}) p->set(kSequence, 1);                       // Sequence knob
                if (k == 2 * blocks / 3) ppq += 3.7;                                                         // a jump
                blk(a, ppq, ev); blk(b, ppq, ev);
                ppq += R.frames * qps;
            }
            bool same = a.testEmits_.size() == b.testEmits_.size() && a.testSteps_.size() == b.testSteps_.size();
            for (size_t i = 0; same && i < a.testEmits_.size(); ++i)
            {
                const auto &x = a.testEmits_[i], &y = b.testEmits_[i];
                same = x.t == y.t && x.at == y.at && x.type == y.type && x.a == y.a && x.b == y.b;
            }
            for (size_t i = 0; same && i < a.testSteps_.size(); ++i)
                same = a.testSteps_[i].t == b.testSteps_[i].t && a.testSteps_[i].row == b.testSteps_[i].row && a.testSteps_[i].step == b.testSteps_[i].step;
            CHECK(same, "idle skip = per sample (frames %d, %.0f Hz, %.0f bpm, swing %d%s): %zu/%zu messages, %zu/%zu steps",
                  R.frames, R.sr, R.bpm, R.swing, R.sndNext ? ", SND NEXT" : "", a.testEmits_.size(), b.testEmits_.size(),
                  a.testSteps_.size(), b.testSteps_.size());
            if (R.sndNext) CHECK(a.testSkips == 0, "no skip while SND NEXT is used (%ld)", a.testSkips);
            else CHECK(a.testSkips > blocks, "rows were skipped (%ld row-blocks of %d blocks)", a.testSkips, blocks);
            std::printf("  idle skip: frames %d, swing %d%s: %ld of %d row-blocks skipped, %zu messages\n", R.frames, R.swing,
                        R.sndNext ? ", SND NEXT" : "", a.testSkips, blocks * kRows, a.testEmits_.size());
            totalEmits += (int)a.testEmits_.size();
            a.internalSuspend(); b.internalSuspend();
        }
        CHECK(totalEmits > 5000, "the differential test played enough messages (%d)", totalEmits);
    }

    // ---- 2026-11-25: the selected hit's ratchet hits (DUTY widths, brightness steps by VEL x FADE)
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u);
        addHit(u, 0, 0, 4);
        Row& w = u.testModel().seqs[0].rows[0];
        w.hits[0].r = 4; w.hits[0].d = 0.5f; w.hits[0].v = 1.0f; w.hits[0].fd = 0;
        rebuild(u); block(u, {});
        u.set(kHitNext, 1); block(u, {}); block(u, {});   // 12d: nothing selected: Hit > selects the first hit
        auto shownAt = [&](int lv, int k) {
            bool any = false;
            for (int pc = 0; pc < hitPieces(k); ++pc) any = any || u.get(kRHitX0 + lv * kHitSet + hitOffset(k) + pc) > 0;
            return any;
        };
        bool ok = true;
        for (int k = 0; k < 8; ++k)
            for (int lv = 0; lv < kHitLevels; ++lv) ok = ok && shownAt(lv, k) == (k < 4 && lv == 3);
        CHECK(ok, "RATCH 4, VEL 100 %%: 4 ratchet hits at the brightest step, nothing else");
        const float stepPx = kGW / 8;   // Steps/Page 8 (default)
        const float left1 = u.get(kRHitX0 + 3 * kHitSet + hitOffset(1) + 5) * (kOFF + kGW) - kOFF;   // the 32 px piece of hit 2
        CHECK(std::fabs(left1 - stepPx) < 1.0f, "ratchet hit 2 starts at step 2 (%f, want %f)", left1, stepPx);
        CHECK(u.get(kRHitX0 + 3 * kHitSet + hitOffset(1) + 6) == 0, "ratchet hit 2 is half a step wide (DUTY 0.5): no 64 px piece");
        u.set(kFade, 50); block(u, {}); block(u, {});
        CHECK(shownAt(3, 0) && shownAt(0, 3) && !shownAt(3, 3), "FADE +50: ratchet hit 1 brightest, hit 4 at the dimmest step");
        u.set(kRatch, 1); block(u, {}); block(u, {});
        CHECK(shownAt(3, 0) && !shownAt(3, 1), "RATCH 1: one ratchet hit over the whole hit, brightness by VEL");
    }

    // ---- 2026-11-22: a Range End at the last step follows Steps; one inside stays
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        Row& w = u.testModel().seqs[0].rows[0];
        u.set(kRSteps, 16); block(u, {});
        CHECK(w.rEnd == 15, "Range End at 16: %d", w.rEnd + 1);
        u.set(kRSteps, 1); block(u, {});
        CHECK(w.rEnd == 0, "Steps 1 clips Range End: %d", w.rEnd + 1);
        u.set(kRSteps, 16); block(u, {});
        CHECK(w.rEnd == 15, "Range End follows Steps back to 16: %d", w.rEnd + 1);
        u.set(kREnd, 8); block(u, {});
        u.set(kRSteps, 32); block(u, {});
        CHECK(w.rEnd == 7, "Range End inside the steps stays at 8: %d", w.rEnd + 1);
        u.set(kRSteps, 4); block(u, {});
        CHECK(w.rEnd == 3, "Steps below Range End clips it: %d", w.rEnd + 1);
    }
    // ---- 2026-11-22: hits outside Steps are kept (not deleted); a cut hit gets its full length back
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        u.set(kSelRow, 1); block(u, {});
        Row& w = u.testModel().seqs[0].rows[0];
        auto setup = [&]() { w = Row(); w.note = 36; addHit(u, 0, 0, 1); addHit(u, 0, 3, 4); addHit(u, 0, 10, 1); };
        auto steps = [&](int n) { u.set(kRSteps, (float)n); block(u, {}); };
        setup(); steps(16);
        steps(4);
        CHECK(w.count == 2 && near(w.hits[1].len, 1) && w.keptOutside() == 1, "Steps 4: 2 shown (one cut), 1 kept: %d %d", w.count, w.keptOutside());
        steps(1);
        CHECK(w.count == 1 && w.keptOutside() == 2, "Steps 1: 1 shown, 2 kept: %d %d", w.count, w.keptOutside());
        steps(16);
        CHECK(w.count == 3 && near(w.hits[1].st, 3) && near(w.hits[1].len, 4) && near(w.hits[2].st, 10) && w.kept == 0,
              "Steps back to 16: all 3 hits, the cut one at full length (%d, len %f)", w.count, w.count > 1 ? w.hits[1].len : -1.0f);
        // an edit of the cut hit counts: VEL edit, then Steps up -> it stays cut
        steps(4); w.hits[1].v = 0.5f; steps(16);
        CHECK(w.count == 3 && near(w.hits[1].len, 1), "VEL edit of a cut hit: its length stays cut: %f", w.hits[1].len);
        setup(); steps(16); steps(4); w.hits[1].len = 0.5f; steps(16);
        CHECK(near(w.hits[1].len, 0.5f), "length edit of a cut hit stays: %f", w.hits[1].len);
        // delete the cut hit, save, load: it stays gone; kept hits survive save/load while Steps is short
        setup(); steps(16); steps(4); w.remove(1);
        u.testSaveAll(); block(u, {});
        std::vector<uint8_t> out;
        u.saveExtraState(out);
        PercSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(kFr); q.internalResume();
        q.loadExtraState(out.data(), out.size()); q.internalResume(); block(q, {});
        const Row& l = q.testModel().seqs[0].rows[0];
        CHECK(l.steps == 4 && l.count == 1 && l.keptOutside() == 1, "load with Steps 4: 1 shown, 1 kept: %d %d", l.count, l.keptOutside());
        q.set(kSelRow, 1); block(q, {}); q.set(kRSteps, 16); block(q, {});
        CHECK(l.count == 2 && near(l.hits[1].st, 10), "after the load, Steps 16 brings the kept hit back; the deleted one stays gone: %d", l.count);
        // a full row (64 with the kept hits) takes no new hit
        Row f;
        for (int i = 0; i < kMaxHits; ++i) { Hit h; h.st = i * 0.5f; h.len = 0.25f; f.insert(h); }
        f.steps = 32; f.setSteps(8, u.testScratch());
        CHECK(f.full() && f.insert(Hit()) == -1 && f.count + f.kept == kMaxHits, "kept hits count toward the 64");
        // PASTE takes the kept hits along; CLEAR removes them
        setup(); steps(16); steps(4);
        auto tap = [&](PercSeq& x, int i) { x.set(i, 1 - x.get(i)); block(x, {}); block(x, {}); };
        tap(u, kSeqCopy);
        u.set(kSequence, 2); block(u, {}); block(u, {});
        auto pick = [&](PercSeq& x, int n) { x.set(kBitPick, (float)n); block(x, {}); block(x, {}); };
        tap(u, kSeqPaste); pick(u, 2);
        Row& pr = u.testModel().seqs[1].rows[0];
        CHECK(pr.count == 2 && pr.keptOutside() == 1, "PASTE: kept hits too: %d %d", pr.count, pr.keptOutside());
        tap(u, kSeqClear); pick(u, 2);
        CHECK(pr.count == 0 && pr.kept == 0, "CLEAR: kept hits too");
        u.set(kSeqClear, 0); block(u, {}); block(u, {});
        // CC lane values survive Lane Steps 16 -> 1 -> 16
        u.set(kSequence, 1); block(u, {}); block(u, {});
        w.lane[0].val[9] = 99;
        u.set(kLaneSel, 1); block(u, {}); u.set(kLnSteps, 1); block(u, {}); u.set(kLnSteps, 16); block(u, {});
        CHECK(w.lane[0].val[9] == 99 && w.lane[0].steps == 16, "CC lane values survive Lane Steps 16 -> 1 -> 16");
    }
    // ---- 2026-11-25: a hit edit on the roll takes few reports (stable drawing slots). 2026-12-06 (user): the
    // phantom-bar check between passes is off: the reports now trickle (6 per 10 ms) and brief phantoms are
    // accepted. The test
    // runs the passes by hand (kMaxNotify reports each, as on the MPC) and keeps the values that each
    // pass reports, as the screen does; every frame between "before" and "after" must show only bars
    // of "before" or "after", and every bar that is in both.
    {
        PercSeq v;
        v.prepare(48000, 512);
        v.testHoldNotify.store(true);
        waitWorker();
        auto& sq = v.testModel().seqs[0];
        for (int r = 0; r < 8; ++r)
            for (int k = 0; k < 4; ++k) { if (r == 1 && k == 1) continue; Hit h; h.st = k * 2 + 0.5f; h.len = 1; sq.rows[r].insert(h); }
        rebuild(v);
        for (int i = 0; i < 4; ++i) block(v, {});
        std::vector<float> scr(kNumParams);
        while (v.testPending()) v.testNotifyPass();
        for (int i = 0; i < kNumParams; ++i) scr[i] = v.getNormalised(i);
        auto bars = [&]() {
            std::set<std::vector<float>> b;
            for (int j = 0; j < kShown; ++j)
            {
                std::vector<float> g{scr[kHitY0 + j]};
                bool vis = false;
                for (int k = 0; k < kPieces; ++k) { g.push_back(scr[kPieceX0 + j * kPieces + k]); vis |= scr[kPieceX0 + j * kPieces + k] != 0; }
                if (vis) b.insert(g);
            }
            return b;
        };
        auto pv = [](float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); };
        const float z = (float)(8 << v.getInt(kZoom));
        auto X = [&](float st) { return pv(st / z * kGW, kGW); };
        auto Y = [&](int r) { return pv((r + 0.5f) * kRowH, kGH); };
        auto frames = [&](const char* what, int maxReports) {
            const auto before = bars();
            std::vector<std::set<std::vector<float>>> fr;
            const int n = v.testPending();
            while (v.testPending())
            {
                v.testSent.clear();
                v.testNotifyPass();
                for (int i : v.testSent) scr[i] = v.getNormalised(i);
                fr.push_back(bars());
            }
            const auto after = fr.empty() ? before : fr.back();
            int bad = 0;
            for (auto& f : fr)
            {
                for (auto& g : f) if (!before.count(g) && !after.count(g)) ++bad;
                for (auto& g : before) if (after.count(g) && !f.count(g)) ++bad;
            }
            (void)bad;   // 2026-12-06 (user): brief phantom frames are accepted (reports trickle, 6 per 10 ms)
            CHECK(n <= maxReports, "%s: at most %d reports: %d", what, maxReports, n);
        };
        auto press = [&](float st, int r) { for (int k = 0; k < 12; ++k) block(v, {});   // > 15 ms after the last release (C9)
            v.set(kRollTX, X(st)); v.set(kRollTX + 1, Y(r)); block(v, {}); block(v, {}); };
        auto lift = [&]() { v.set(kRollTX, 0); block(v, {}); v.set(kRollTX + 1, 0); block(v, {}); block(v, {}); };
        press(2.6f, 1); lift();
        CHECK(sq.rows[1].count == 4, "frames: the tap adds a hit in row 2: %d", sq.rows[1].count);
        frames("new hit", 60);
        press(3.3f, 1); lift(); frames("select", 60);
        v.set(kTool, 2); block(v, {}); block(v, {});   // selection phase: ERASE deletes (no double tap)
        press(3.3f, 1); lift();
        v.set(kTool, 0); block(v, {}); block(v, {});
        CHECK(sq.rows[1].count == 3, "frames: ERASE deletes it: %d", sq.rows[1].count);
        frames("delete", 60);
        press(0.7f, 1); frames("press a hit", 60);
        // in steps under the C9 jump limit (40 px per report), as a finger reports on the MPC
        for (int k = 1; k <= 4; ++k) { v.set(kRollTX, X(0.7f + k * 0.25f)); block(v, {}); block(v, {}); }
        frames("drag right", 60);
        for (int k = 1; k <= 9; ++k) { v.set(kRollTX + 1, Y(1) + (Y(10) - Y(1)) * k / 9); block(v, {}); block(v, {}); }
        CHECK(sq.rows[10].count == 1 && sq.rows[1].count == 2, "frames: the drag moves the hit to row 11: %d", sq.rows[10].count);
        frames("drag to another row", 90);
        lift(); frames("lift", 60);
        // the same with every start position of the display pass (on the MPC it is wherever the last pass stopped)
        int badStarts = 0;
        for (int c = 0; c < kNumParams; ++c)
        {
            const int f0 = g_fail;
            v.testSetCursor(c); press(5.3f, 12); lift(); v.testSetCursor(c); frames("new hit (any pass start)", 60);
            press(5.3f, 12); lift(); v.testSetCursor(c); frames("select (any pass start)", 60);
            v.set(kTool, 2); block(v, {});   // selection phase: ERASE deletes (no double tap)
            press(5.3f, 12); lift(); v.testSetCursor(c); frames("delete (any pass start)", 60);
            v.set(kTool, 0); block(v, {});
            if (g_fail != f0) { ++badStarts; if (badStarts > 3) break; }
        }
        CHECK(badStarts == 0 && sq.rows[12].count == 0, "frames: every pass start: %d bad, row 13 hits %d", badStarts, sq.rows[12].count);
    }
    // ---- 2026-11-25 (user): Max Steps (per sequence; rows keep their Steps and their own rates), Restart
    {
        PercSeq m;
        m.internalSetSampleRate(48000); m.internalSetBlockSize(kFr); m.internalResume();
        block(m, {});
        Sequence& q = m.testModel().seqs[0];
        // a parameter write that is seen as an edit even when the parameter already has the value
        auto force = [&](int i, float v) { m.set(i, v == m.param(i).min ? m.param(i).max : m.param(i).min); block(m, {}); m.set(i, v); block(m, {}); };
        CHECK(q.maxSteps == 7 && !q.restart && q.restartRate == kDefRate, "new sequence: Max Steps 7, Restart off, 1/16");
        CHECK((int)m.get(kMaxSt) == 7 && !m.getBool(kRestart) && (int)m.get(kRestartRate) == kDefRate, "the SETUP parameters show it");
        // tables: Steps 16, Max 7 -> 7 steps; a hit across step 7 is cut at 7; a hit after it is not in the table
        {
            Row w; w.steps = 16; w.rEnd = 15;
            Hit a; a.st = 6; a.len = 3; w.insert(a);
            Hit b; b.st = 9; b.len = 1; w.insert(b);
            Tables T; buildTables(w, T, 7);
            CHECK(T.steps == 7 && T.re == 6, "tables: 7 steps, range end 7: %d %d", T.steps, T.re);
            CHECK(near(T.fwd[6][0].len, 1, 1e-6) && T.fwd[9][0].len == 0, "tables: the hit at 6 cut to 1 step, the hit at 9 not played");
            Tables U; buildTables(w, U, 64);
            CHECK(U.steps == 16 && near(U.fwd[6][0].len, 3, 1e-6) && U.fwd[9][0].len > 0, "tables: Max 64 plays the whole row");
        }
        // playback: Steps 16, hits at 2 and 10; Max 7 -> the hit at 2 every 7 sixteenths, the hit at 10 never
        clearSeq(m);
        Row& r0 = q.rows[0];
        r0.steps = 16; r0.rEnd = 15;
        addHit(m, 0, 2, 0.5f); addHit(m, 0, 10, 0.5f);
        force(kMaxSt, 7); block(m, {});
        CHECK(q.maxSteps == 7 && r0.steps == 16, "Max Steps 7 keeps the row's Steps 16");
        rebuild(m);
        m.testEmits_.clear();
        play(m, 0, 4.0); stop(m);
        {
            std::vector<double> t;
            for (auto& e : ons(m)) if (e.a == 36) t.push_back(e.t);
            // 0-4 q: the hit at 2 at 0.5 and 2.25 (7 x 1/16 = 1.75 q apart); the hit at 10 (2.5 without the cap) never
            CHECK(t.size() == 2 && near(t[0], 0.5) && near(t[1], 2.25), "cap: only the hit at 2, at 0.5 and 2.25 (%zu notes)", t.size());
        }
        // Max 64 again: the row plays its 16 steps and the hit at 10 comes back
        force(kMaxSt, 64); block(m, {}); rebuild(m);
        m.testEmits_.clear();
        play(m, 0, 4.0); stop(m);
        {
            int n9 = 0;
            for (auto& e : ons(m)) if (e.a == 36 && near(e.t, 2.5)) ++n9;
            CHECK(n9 == 1, "Max 64: the hit at 10 plays again (Steps was kept): %d", n9);
        }
        // Restart: Max 7 x 1/16 = 1.75 q. Row 1 at 1/8 (own rate) with a hit on step 0: it plays at 0 and 1.0
        // (its own loop of 7 x 1/8 = 3.5 q) and again at every restart 1.75, 3.5; between restarts its own steps
        clearSeq(m);
        Row& r1 = q.rows[1];
        r1.rate = 9; r1.steps = 16; r1.rEnd = 15;   // 1/8
        addHit(m, 1, 0, 0.5f); addHit(m, 1, 2, 0.5f);
        force(kMaxSt, 7); force(kRestart, 1); force(kRestartRate, kDefRate); block(m, {});
        rebuild(m);
        m.testEmits_.clear();
        play(m, 0, 3.6); stop(m);
        {
            std::vector<double> t;
            for (auto& e : ons(m)) if (e.a == 37) t.push_back(e.t);
            // hit 0 at 0, 1.75, 3.5; hit at step 2 (1/8) = 1.0 after each start: 1.0, 2.75
            const double want[] = {0, 1.0, 1.75, 2.75, 3.5};
            bool ok = t.size() == 5;
            for (size_t k = 0; ok && k < 5; ++k) ok = near(t[k], want[k]);
            CHECK(ok, "Restart: row 1/8 restarts every 1.75 q (%zu notes)", t.size());
        }
        // a ratio row keeps its own (non-musical) step: Ratio mode, step = 1/16 / ratio; with Restart the
        // step 0 hit comes again at every restart, its step 1 hit one own step later
        clearSeq(m);
        Row& r2 = q.rows[2];
        r2.mode = 1; r2.ratio = 8; r2.fine = 3; r2.steps = 16; r2.rEnd = 15;
        const double sq = stepQOf(r2.rate, r2.mode, r2.ratio, r2.fine);
        addHit(m, 2, 0, 0.5f); addHit(m, 2, 1, 0.5f);
        force(kMaxSt, 7); force(kRestart, 1); block(m, {}); rebuild(m);
        m.testEmits_.clear();
        play(m, 0, 1.8); stop(m);
        {
            std::vector<double> t;
            for (auto& e : ons(m)) if (e.a == 38) t.push_back(e.t);
            bool ok = t.size() >= 3 && near(t[0], 0) && near(t[1], sq, 2e-4);
            bool atCyc = false;
            for (double x : t) if (near(x, 1.75)) atCyc = true;
            CHECK(ok && atCyc, "Restart: a ratio row keeps its own step (%g q) and restarts at 1.75 (%zu notes)", sq, t.size());
        }
        // a jump into a cycle: the rows follow the last restart (1.75): row 1 hit at step 2 (1/8) = 2.75
        clearSeq(m);
        q.rows[1].rate = 9; q.rows[1].steps = 16; q.rows[1].rEnd = 15;
        addHit(m, 1, 2, 0.5f);
        force(kMaxSt, 7); force(kRestart, 1); block(m, {}); rebuild(m);
        m.testEmits_.clear();
        play(m, 0, 0.2); play(m, 2.0, 3.0); stop(m);
        {
            int n = 0;
            for (auto& e : ons(m)) if (e.a == 37 && near(e.t, 2.75)) ++n;
            CHECK(n == 1, "Restart: after a jump the rows follow the last restart: %d", n);
        }
        // CC lane: Lane Steps 16, Max 7: values of steps 0-6 only
        clearSeq(m);
        ParamLane& L = q.rows[3].lane[0];
        m.testSlot(0, 3, 0) = fixedT(1, 0, 40); L.steps = 16;
        for (int k = 0; k < 16; ++k) L.val[k] = (uint8_t)(k * 8);
        force(kMaxSt, 7); force(kRestart, 0); block(m, {}); rebuild(m);
        m.testParams_.clear();
        play(m, 0, 4.0); stop(m);
        {
            int high = 0, back = 0;
            for (auto& e : m.testParams_) if (e.id == 40) { if (e.val >= 7 * 8 && e.val != 500) ++high; if (e.val == 0 && e.t > 1.0) ++back; }
            CHECK(high == 0 && back >= 1, "CC lane: Max 7 plays lane steps 1-7 only (%d high, %d wraps)", high, back);
        }
        // state: PSQ4 keeps Max Steps, Restart, Restart Rate; a PSQ3 project loads with 64 and Restart off
        m.set(kMaxSt, 5); m.set(kRestart, 1); m.set(kRestartRate, 9); block(m, {});
        m.testSaveAll(); block(m, {});
        std::vector<uint8_t> st;
        m.saveExtraState(st);
        {
            PercSeq n4;
            n4.internalSetSampleRate(48000); n4.internalSetBlockSize(kFr); n4.internalResume();
            n4.loadExtraState(st.data(), st.size()); n4.internalResume(); block(n4, {});
            const Sequence& a = n4.testModel().seqs[0];
            CHECK(a.maxSteps == 5 && a.restart && a.restartRate == 9, "PSQ4: Max Steps 5, Restart on, 1/8 restored");
            CHECK((int)n4.get(kMaxSt) == 5 && n4.getBool(kRestart), "PSQ4: the SETUP parameters follow the load");
        }
        // display: the shade starts at the row's played end; Steps shows "16 (7)" while capped
        clearSeq(m);
        q.rows[0].steps = 16; q.rows[0].rEnd = 15; q.rows[1].steps = 4; q.rows[1].rEnd = 3;
        force(kMaxSt, 7);
        m.set(kZoom, 1); m.set(kSelRow, 1); block(m, {}); block(m, {});   // 16 steps on the page, row 1 selected
        CHECK(near(m.get(kShadeX0 + 0), 7.0 / 16, 1e-3) && near(m.get(kShadeX0 + 1), 4.0 / 16, 1e-3),
              "shade: row 1 from step 7 (capped), row 2 from its Steps 4: %f %f", m.get(kShadeX0), m.get(kShadeX0 + 1));
        CHECK(near(m.get(kLnShadeX), 7.0 / 16, 1e-3), "LANE shade from Max Steps (VEL lane of row 1): %f", m.get(kLnShadeX));
        {
            std::string txt;
            m.formatValue(kRSteps, m.get(kRSteps), txt);
            CHECK(txt == "16 (7)", "Steps text while capped: %s", txt.c_str());
            force(kMaxSt, 64); block(m, {});
            m.formatValue(kRSteps, m.get(kRSteps), txt);
            CHECK(txt == "16" && near(m.get(kShadeX0), 1.0, 1e-3), "Max 64: Steps text 16, shade after the page: %s %f", txt.c_str(), m.get(kShadeX0));
        }
        // CLEAR gives a new sequence (Max Steps 7, Restart off)
        auto tapB = [&](int i) { m.set(i, 1 - m.get(i)); block(m, {}); block(m, {}); };
        tapB(kSeqClear); m.set(kBitPick, (float)m.getInt(kSequence)); block(m, {}); block(m, {});
        m.set(kSeqClear, 0); block(m, {}); block(m, {});
        CHECK(q.maxSteps == 7 && !q.restart, "CLEAR: Max Steps 7, Restart off: %d", q.maxSteps);
    }
    // ---- 2026-11-26 (user): SEQ header COPY / PASTE of a hit
    {
        PercSeq c;
        c.internalSetSampleRate(48000); c.internalSetBlockSize(kFr); c.internalResume();
        block(c, {});
        clearSeq(c);
        rebuild(c); block(c, {});
        auto press = [&](int i) { c.set(i, 1 - c.get(i)); block(c, {}); block(c, {}); };
        auto pv = [](float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); };
        const float z = (float)(8 << c.getInt(kZoom));
        auto tap = [&](float st, int r) {
            for (int k = 0; k < 12; ++k) block(c, {});   // > 15 ms after the last release (C9)
            c.set(kRollTX, pv(st / z * kGW, kGW)); c.set(kRollTX + 1, pv((r + 0.5f) * kRowH, kGH)); block(c, {});
            c.set(kRollTX, 0); block(c, {}); c.set(kRollTX + 1, 0); block(c, {}); block(c, {});
        };
        press(kHitPaste);
        CHECK(!c.getBool(kHitPaste), "PASTE with nothing copied does nothing");
        Sequence& q = c.testModel().seqs[0];
        Hit h; h.st = 1; h.len = 2; h.v = 0.3f; h.r = 3; h.fd = -20; h.d = 0.7f; h.nd = 12;
        h.ch[1].op = O_FLAM; h.ch[1].prob = 0.5f; h.lock[2] = 77;
        q.rows[2].insert(h);
        rebuild(c); c.set(kSelRow, 3); block(c, {}); block(c, {});
        press(kHitNext);   // 12d: nothing selected: Hit > selects the first hit of Sel Row
        CHECK(c.testSelRow() == 2 && c.testSel() == 0, "the hit is selected");
        press(kHitCopy);
        CHECK(c.getBool(kHitCopy), "COPY lights");
        for (int i = 0; i < 160 * 48 / 64; ++i) block(c, {});
        CHECK(!c.getBool(kHitCopy), "COPY goes off after 150 ms");
        press(kHitPaste);
        CHECK(c.getBool(kHitPaste), "PASTE armed (lit)");
        press(kHitPaste);
        CHECK(!c.getBool(kHitPaste), "a second press disarms PASTE");
        press(kHitPaste);
        tap(5.3f, 6);   // row 7, Snap line 5 (+ Nudge 12/96)
        const Row& w = q.rows[6];
        CHECK(w.count == 1 && near(w.hits[0].st, 5 + 12 / 96.0f, 1e-4) && near(w.hits[0].len, 2, 1e-4), "PASTE: row 7 at 5 + Nudge, length 2 (%d)", w.count);
        if (w.count == 1)
            CHECK(near(w.hits[0].v, 0.3f, 1e-6) && w.hits[0].r == 3 && w.hits[0].fd == -20 && near(w.hits[0].d, 0.7f, 1e-6)
                  && w.hits[0].nd == 12 && w.hits[0].ch[1].op == O_FLAM && w.hits[0].lock[2] == 77, "PASTE: all attributes");
        CHECK(!c.getBool(kHitPaste) && c.testSelRow() == 6 && c.testSel() == 0, "PASTE: off, the new hit selected");
        // no full room: shortened; on a hit: nothing, stays armed
        press(kHitPaste);
        tap(4.0f, 6);   // 4 + 12/96 .. next hit at 5.125: room ~1
        CHECK(w.count == 2 && near(w.hits[0].len, 1.0f, 1e-4), "PASTE: shortened to the room (%d, %f)", w.count, w.count ? w.hits[0].len : 0.0f);
        press(kHitPaste);
        tap(5.6f, 6);
        CHECK(w.count == 2 && c.getBool(kHitPaste), "PASTE on a hit: nothing placed, still armed");
        // shared: another instance pastes the same hit
        PercSeq d;
        d.internalSetSampleRate(48000); d.internalSetBlockSize(kFr); d.internalResume(); block(d, {});
        clearSeq(d); rebuild(d); block(d, {});
        d.set(kHitPaste, 1); block(d, {}); block(d, {});
        CHECK(d.getBool(kHitPaste), "PASTE armed in another instance (shared copy)");
    }
    // ---- selection phase (user 2026-12-05): tools, selection, box, group edits, DEL / DUP / ALL / UNDO, C9 guard
    {
        PercSeq e;
        e.internalSetSampleRate(48000); e.internalSetBlockSize(kFr); e.internalResume(); block(e, {});
        clearSeq(e);
        Sequence& q = e.testModel().seqs[0];
        auto pv = [](float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); };
        const float z = (float)(8 << e.getInt(kZoom));   // 8 steps: 110 px a step
        auto X = [&](float st) { return pv(st / z * kGW, kGW); };
        auto Y = [&](float r) { return pv((r + 0.5f) * kRowH, kGH); };
        float cx = 0, cy = 0;   // the finger (steps, row)
        auto wait = [&]() { for (int k = 0; k < 12; ++k) block(e, {}); };   // > 15 ms (C9)
        auto down = [&](float st, float r) { wait(); cx = st; cy = r; e.set(kRollTX, X(st)); e.set(kRollTX + 1, Y(r)); block(e, {}); block(e, {}); };
        auto to = [&](float st, float r) {   // a drag in reports of at most ~14 px
            const int n = (int)std::ceil(std::max(std::fabs(st - cx) * 110 / 14, std::fabs(r - cy) * kRowH / 14)) + 1;
            const float x0 = cx, y0 = cy;
            for (int k = 1; k <= n; ++k) { cx = x0 + (st - x0) * k / n; cy = y0 + (r - y0) * k / n; e.set(kRollTX, X(cx)); e.set(kRollTX + 1, Y(cy)); block(e, {}); }
            block(e, {});
        };
        auto up = [&]() { e.set(kRollTX, 0); block(e, {}); e.set(kRollTX + 1, 0); block(e, {}); block(e, {}); };
        auto tapAt = [&](float st, float r) { down(st, r); up(); };
        auto btn = [&](int i) { e.set(i, 1 - e.get(i)); block(e, {}); block(e, {}); };
        auto nSel = [&]() { int n = 0; for (auto& w : q.rows) for (int i = 0; i < w.count; ++i) n += isSel(w.hits[i]) ? 1 : 0; return n; };
        auto n = [&]() { int k = 0; for (auto& w : q.rows) k += w.count; return k; };
        auto text = [&](int i) { std::string t; e.formatValue(i, e.get(i), t); return t; };
        auto tool = [&](int t) { e.set(kTool, (float)t); block(e, {}); block(e, {}); };
        CHECK(kNumParams < 2200, "selection phase: parameter count %d", (int)kNumParams);
        // hits: row 1 at 1 and 3, row 3 at 2, row 6 at 4 (length 0.5)
        addHit(e, 0, 1); addHit(e, 0, 3); addHit(e, 2, 2); addHit(e, 5, 4);
        rebuild(e); block(e, {});
        CHECK(e.getInt(kTool) == 0 && nSel() == 0 && text(kSelText).empty(), "start: DRAW, nothing selected, no SEL text");
        // SELECT: a tap on a hit selects it (the lead); again: not selected
        tool(1);
        tapAt(1.2f, 0);
        CHECK(n() == 4 && nSel() == 1 && isSel(q.rows[0].hits[0]) && e.testSelRow() == 0 && e.testSel() == 0, "SELECT tap: the hit selected, nothing added");
        CHECK(text(kSelText) == "SEL 1", "SEL text: %s", text(kSelText).c_str());
        {
            bool mark = false;
            for (int j = 0; j < kShown; ++j) mark |= e.getNormalised(kMarkX0 + j) > 0;
            CHECK(mark, "a selected hit shows its bracket");
        }
        tapAt(1.2f, 0);
        CHECK(nSel() == 0 && text(kSelText).empty(), "SELECT tap again: not selected");
        // tap tolerance: 15 px (0.14 step) left of the hit's start is still the hit
        tapAt(1 - 0.14f, 0);
        CHECK(n() == 4 && nSel() == 1, "SELECT tap 15 px beside the hit: selected (%d)", nSel());
        tapAt(7.0f, 10);
        CHECK(nSel() == 0 && n() == 4, "SELECT tap on an empty place: the selection is cleared");
        // box: from (0.5, row 1) to (3.5, row 3): starts 1, 3 (row 1) and 2 (row 3) are inside; row 6 is not
        down(0.5f, 0); to(3.5f, 2.2f);
        CHECK(e.getNormalised(kBoxX0) > 0 && e.getNormalised(kBoxX0 + 4) > 0, "box: the corners show while dragging");
        CHECK(nSel() == 3, "box: live selection while dragging: %d", nSel());
        up();
        CHECK(nSel() == 3 && !isSel(q.rows[5].hits[0]) && e.getNormalised(kBoxX0) == 0, "box: 3 selected, corners hidden after the lift");
        CHECK(e.testSelRow() == 0 && e.testSel() == 0, "box: the first selected hit is the lead");
        // a new box replaces the selection
        down(3.6f, 4.6f); to(4.6f, 5.4f); up();
        CHECK(nSel() == 1 && isSel(q.rows[5].hits[0]), "a new box replaces the selection");
        // ALL: every hit; again: none
        btn(kSelAll);
        CHECK(nSel() == 4 && e.getBool(kSelAll), "ALL selects every hit (lit)");
        btn(kSelAll);
        CHECK(nSel() == 0 && !e.getBool(kSelAll), "ALL again clears");
        // group drag (DRAW): select row 1 at 1 and row 3 at 2; drag the first 1 step right and 1 row up
        tool(1); tapAt(1.2f, 0); tapAt(2.2f, 2); tool(0);
        CHECK(nSel() == 2, "two selected");
        down(1.2f, 0); to(2.2f, 1);
        CHECK(std::fabs(q.rows[2].hits[0].st - 2) < 1e-4, "group drag: the other selected hit waits (ghost)");
        up();
        CHECK(q.rows[1].count == 1 && std::fabs(q.rows[1].hits[0].st - 2) < 1e-4 && q.rows[3].count == 1 && std::fabs(q.rows[3].hits[0].st - 3) < 1e-4
              && q.rows[0].count == 1 && q.rows[2].count == 0, "group drag: both moved +1 step, +1 row");
        CHECK(nSel() == 2 && isSel(q.rows[1].hits[0]) && isSel(q.rows[3].hits[0]), "group drag: the selection stays");
        // UNDO takes the move back
        btn(kSelUndo);
        CHECK(q.rows[0].count == 2 && q.rows[2].count == 1 && std::fabs(q.rows[2].hits[0].st - 2) < 1e-4, "UNDO: the group move is taken back");
        CHECK(!e.getBool(kSelUndo), "UNDO is momentary");
        // no room: the whole group stops (row 1's hit at 3 blocks row 1's selected hit moving to 3)
        tool(1); btn(kSelAll); btn(kSelAll); tapAt(1.2f, 0); tapAt(2.2f, 2); tool(0);
        down(1.2f, 0); to(3.2f, 0); up();
        CHECK(std::fabs(q.rows[0].hits[0].st - 1) < 1e-4 || std::fabs(q.rows[0].hits[0].st - 2) < 1e-4, "no room: the lead stops before the hit at 3");
        {
            const float d = q.rows[0].hits[0].st - 1;
            CHECK(std::fabs(q.rows[2].hits[0].st - (2 + d)) < 1e-4, "no room: the group keeps its distances (moved %.2f)", d);
            btn(kSelUndo);
        }
        // knobs on the selection: VEL relative, one UNDO step for many turns of the same knob
        q.rows[0].hits[0].v = 0.5f; q.rows[2].hits[0].v = 0.3f;
        // 12d: the first selected hit (row 1, at 1) is shown; Sel Row follows it
        CHECK(e.testSelRow() == 0 && e.testSel() == 0 && isSel(q.rows[0].hits[0]) && isSel(q.rows[2].hits[0]), "the first selected hit (row 1) is shown");
        e.set(kVel, 60); block(e, {}); block(e, {});
        e.set(kVel, 70); block(e, {}); block(e, {});
        CHECK(std::fabs(q.rows[0].hits[0].v - 0.7f) < 1e-4 && std::fabs(q.rows[2].hits[0].v - 0.5f) < 1e-4, "VEL: the first selected 50 -> 70, the other +20 too: %f %f",
              q.rows[0].hits[0].v, q.rows[2].hits[0].v);
        btn(kSelUndo);
        CHECK(std::fabs(q.rows[0].hits[0].v - 0.5f) < 1e-4 && std::fabs(q.rows[2].hits[0].v - 0.3f) < 1e-4, "one UNDO takes back both VEL turns");
        // Move knob on the selection: + 1 snap step
        e.set(kMove, 2); block(e, {}); block(e, {});   // the first selected (row 1, at 1) to 2
        CHECK(std::fabs(q.rows[0].hits[0].st - 2) < 1e-4 && std::fabs(q.rows[2].hits[0].st - 3) < 1e-4, "Move knob moves the group");
        btn(kSelUndo);
        // DUP: right after the selection (span 1 .. 2.5): copies at 2.5 and 3.5; the copies become the selection
        btn(kSelDup);
        CHECK(n() == 6 && nSel() == 2 && q.rows[0].count == 3 && q.rows[2].count == 2, "DUP: two copies (%d hits)", n());
        CHECK(isSel(q.rows[0].hits[1]) && std::fabs(q.rows[0].hits[1].st - 2.5f) < 1e-4 && std::fabs(q.rows[2].hits[1].st - 3.5f) < 1e-4,
              "DUP: placed after the span, selected");
        // DEL deletes the selection; UNDO brings it back
        btn(kSelDel);
        CHECK(n() == 4 && nSel() == 0, "DEL: the selected copies are deleted");
        btn(kSelUndo);
        CHECK(n() == 6, "UNDO brings them back");
        btn(kSelUndo);
        CHECK(n() == 4, "UNDO again takes the DUP back");
        // COPY + PASTE of 2 hits: they keep their rows, the earliest at the tapped time
        tool(1); btn(kSelAll); btn(kSelAll); tapAt(1.2f, 0); tapAt(2.2f, 2); tool(0);
        btn(kHitCopy);
        for (int i = 0; i < 160 * 48 / 64; ++i) block(e, {});
        btn(kHitPaste);
        tapAt(5.3f, 9);
        CHECK(n() == 6 && q.rows[9].count == 0 && q.rows[0].count == 3 && q.rows[2].count == 2, "PASTE of 2: they keep their rows (%d)", n());
        CHECK(std::fabs(q.rows[0].hits[2].st - 5) < 1e-4 && std::fabs(q.rows[2].hits[1].st - 6) < 1e-4 && !e.getBool(kHitPaste),
              "PASTE of 2: the earliest at 5, the other 1 later; PASTE off");
        // ERASE: a tap deletes the hit; a drag deletes what it passes in that row
        tool(2);
        tapAt(5.2f, 0);
        CHECK(q.rows[0].count == 2, "ERASE tap deletes");
        down(0.5f, 0); to(3.8f, 0); up();
        CHECK(q.rows[0].count == 0 && q.rows[2].count == 2, "ERASE drag deletes row 1 only");
        btn(kSelUndo);
        CHECK(q.rows[0].count == 2, "UNDO takes the ERASE drag back");
        tool(0);
        // DRAW: a tap on an unselected hit makes it the only selected hit
        tool(1); if (!e.getBool(kSelAll)) btn(kSelAll); tapAt(4.2f, 5); tool(0);   // all but row 6's hit
        CHECK(nSel() == n() - 1, "all but one selected");
        tapAt(4.2f, 5);
        CHECK(nSel() == 1 && isSel(q.rows[5].hits[0]), "DRAW tap on an unselected hit: the only selected hit");
        // C9: a jump of more than 40 px cancels the gesture (the new hit is taken back), nothing until the lift
        {
            const int n0 = n();
            down(7.2f, 12);
            CHECK(n() == n0 + 1, "C9: a press on empty space adds a hit");
            e.set(kRollTX, X(7.2f - 0.5f)); block(e, {}); block(e, {});   // 55 px in one report: a second finger
            CHECK(n() == n0, "C9: the jump cancels the gesture: the hit is taken back");
            e.set(kRollTX + 1, Y(14)); block(e, {}); e.set(kRollTX, X(2.2f)); block(e, {});
            up();
            CHECK(n() == n0, "C9: nothing is added until the lift");
            // a press less than 15 ms after a release (a false release of two fingers): ignored
            e.set(kRollTX, X(6.2f)); e.set(kRollTX + 1, Y(13)); block(e, {}); block(e, {});
            up();
            e.set(kRollTX, X(6.2f)); e.set(kRollTX + 1, Y(11)); block(e, {}); block(e, {});
            CHECK(q.rows[11].count == 0, "C9: a press 4 ms after a release adds nothing");
            up();
            btn(kSelUndo);
        }
        // a sequence switch clears the selection and the UNDO history
        tool(1); btn(kSelAll);
        CHECK(nSel() > 0, "selected before the switch");
        e.set(kSequence, 2); block(e, {}); block(e, {});
        e.set(kSequence, 1); block(e, {}); block(e, {});
        CHECK(nSel() == 0, "a sequence switch clears the selection");
        {
            const int n0 = n();
            btn(kSelUndo);
            CHECK(n() == n0, "after a switch UNDO has nothing to take back");
        }
        tool(0);
    }
    // ---- selection phase, more paths (advisor review)
    {
        PercSeq e;
        e.internalSetSampleRate(48000); e.internalSetBlockSize(kFr); e.internalResume(); block(e, {});
        clearSeq(e);
        Sequence& q = e.testModel().seqs[0];
        auto pv = [](float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); };
        auto z = [&]() { return (float)(8 << e.getInt(kZoom)); };
        auto X = [&](float st) { return pv(st / z() * kGW, kGW); };
        auto Y = [&](float r) { return pv((r + 0.5f) * kRowH, kGH); };
        float cx = 0, cy = 0;
        auto wait = [&]() { for (int k = 0; k < 12; ++k) block(e, {}); };
        auto down = [&](float st, float r) { wait(); cx = st; cy = r; e.set(kRollTX, X(st)); e.set(kRollTX + 1, Y(r)); block(e, {}); block(e, {}); };
        auto to = [&](float st, float r) {
            const int n = (int)std::ceil(std::max(std::fabs(st - cx) * kGW / z() / 14, std::fabs(r - cy) * kRowH / 14)) + 1;
            const float x0 = cx, y0 = cy;
            for (int k = 1; k <= n; ++k) { cx = x0 + (st - x0) * k / n; cy = y0 + (r - y0) * k / n; e.set(kRollTX, X(cx)); e.set(kRollTX + 1, Y(cy)); block(e, {}); }
            block(e, {});
        };
        auto up = [&]() { e.set(kRollTX, 0); block(e, {}); e.set(kRollTX + 1, 0); block(e, {}); block(e, {}); };
        auto tapAt = [&](float st, float r) { down(st, r); up(); };
        auto btn = [&](int i) { e.set(i, 1 - e.get(i)); block(e, {}); block(e, {}); };
        auto nSel = [&]() { int n = 0; for (auto& w : q.rows) for (int i = 0; i < w.count; ++i) n += isSel(w.hits[i]) ? 1 : 0; return n; };
        auto n = [&]() { int k = 0; for (auto& w : q.rows) k += w.count; return k; };
        auto tool = [&](int t) { e.set(kTool, (float)t); block(e, {}); block(e, {}); };
        auto none = [&]() { tool(1); btn(kSelAll); if (nSel() > 0) btn(kSelAll); };
        // dense zoom (64 steps/page: 13.75 px a step): a DRAW tap in the middle of the empty step right after a hit
        addHit(e, 3, 10, 1); rebuild(e); block(e, {});
        e.set(kZoom, 3); block(e, {}); block(e, {});
        tool(0);
        tapAt(11.5f, 3);
        CHECK(q.rows[3].count == 2, "64 steps/page: a tap in the middle of the empty step after a hit adds a hit (tolerance half a step)");
        btn(kSelUndo);
        tapAt(11.2f, 3);
        CHECK(q.rows[3].count == 1, "64 steps/page: a tap 2.75 px after the hit's end takes the hit");
        e.set(kZoom, 2); block(e, {}); block(e, {});
        tapAt(11.5f, 3);
        CHECK(q.rows[3].count == 2, "32 steps/page: the same tap adds a hit");
        btn(kSelUndo);
        e.set(kZoom, 0); block(e, {}); block(e, {});
        tapAt(11.15f, 3);   // 8 steps/page: 16.5 px after the end: within 21 px
        CHECK(q.rows[3].count == 1 && e.testSel() == 0 && e.testSelRow() == 3, "8 steps/page: 16.5 px after the end takes the hit");
        clearSeq(e); rebuild(e); block(e, {});
        // UNDO brings the lead hit back with the hits (a group move changes the order of the hits in the row)
        addHit(e, 3, 1, 1); addHit(e, 3, 4, 1); addHit(e, 3, 6, 1); rebuild(e); block(e, {});
        e.set(kZoom, 1); block(e, {}); block(e, {});
        none(); tapAt(6.25f, 3); tapAt(1.25f, 3); tool(0);
        CHECK(nSel() == 2 && e.testSel() == 0, "the hits at 1 and 6 selected, the one at 1 the lead");
        e.set(kMove, 5); block(e, {}); block(e, {});   // Snap 1: the lead to step 5
        CHECK(q.rows[3].count == 3 && q.rows[3].hits[1].st == 5 && q.rows[3].hits[2].st == 10, "Move: 5 and 10: %d %g %g %g lead %d snap %d", q.rows[3].count, q.rows[3].hits[0].st, q.rows[3].hits[1].st, q.rows[3].hits[2].st, e.testSel(), e.getInt(kSnap));
        btn(kSelUndo);
        CHECK(q.rows[3].hits[0].st == 1 && e.testSel() == 0 && isSel(q.rows[3].hits[e.testSel()]), "UNDO: the lead is the hit at 1 again (lead %d)", e.testSel());
        // the same after a group move to another row (Row knob): UNDO, then the lead must be a selected hit
        e.set(kHitRow, 6); block(e, {}); block(e, {});   // row 3 -> row 5 (index 5)
        CHECK(q.rows[3].count == 1 && q.rows[5].count == 2, "Row knob: the two selected hits to row 6 (%d %d)", q.rows[3].count, q.rows[5].count);
        btn(kSelUndo);
        CHECK(q.rows[3].count == 3 && q.rows[5].count == 0, "UNDO: back in row 4");
        {
            const Row& w = q.rows[e.testSelRow()];
            const bool ok = e.testSel() >= 0 && e.testSel() < w.count && isSel(w.hits[e.testSel()]);
            CHECK(ok, "UNDO after a Row move: the lead is a selected hit (row %d, hit %d)", e.testSelRow(), e.testSel());
        }
        e.set(kZoom, 0); none(); tool(0);
        clearSeq(e); rebuild(e); block(e, {});
        // UNDO records chance and lock edits (merged per knob), DELETE, Clear Note, Step Entry
        e.set(kSequence, 2); block(e, {}); e.set(kSequence, 1); block(e, {}); block(e, {});
        addHit(e, 1, 2, 1); rebuild(e); block(e, {});
        e.set(kSelRow, 2); block(e, {}); block(e, {});
        btn(kHitNext);   // 12d: nothing selected: Hit > selects the first hit of Sel Row
        e.set(kLane0 + 1, 30); block(e, {}); block(e, {});   // lane 1 chance %
        e.set(kLane0 + 1, 40); block(e, {}); block(e, {});
        e.set(kLock0, 500); block(e, {}); block(e, {});
        CHECK(std::fabs(q.rows[1].hits[0].ch[0].prob - 0.4f) < 1e-4 && q.rows[1].hits[0].lock[0] == 500, "chance and lock set");
        btn(kSelUndo);
        CHECK(q.rows[1].hits[0].lock[0] == -1 && std::fabs(q.rows[1].hits[0].ch[0].prob - 0.4f) < 1e-4, "UNDO: the lock edit back");
        btn(kSelUndo);
        CHECK(std::fabs(q.rows[1].hits[0].ch[0].prob) < 1e-4, "UNDO: both chance turns back in one step");
        e.set(kDelete, 1); block(e, {}); block(e, {});
        CHECK(q.rows[1].count == 0, "DELETE");
        btn(kSelUndo);
        CHECK(q.rows[1].count == 1, "UNDO: DELETE taken back");
        e.set(kLane0 + 1, 50); block(e, {}); block(e, {});
        e.set(kClearNote, 1); block(e, {}); block(e, {});
        CHECK(std::fabs(q.rows[1].hits[0].ch[0].prob) < 1e-4, "Clear Note");
        btn(kSelUndo);
        CHECK(std::fabs(q.rows[1].hits[0].ch[0].prob - 0.5f) < 1e-4, "UNDO: Clear Note taken back");
        e.set(kStepEntry, 1); e.set(kCursor, 5); block(e, {}); block(e, {});
        block(e, {mpc::MidiEvent::noteOn(0, (uint8_t)(e.getInt(kPadNote) + 1), 100)});
        block(e, {mpc::MidiEvent::noteOff(0, (uint8_t)(e.getInt(kPadNote) + 1))});
        CHECK(q.rows[1].count == 2, "Step Entry adds a hit: %d", q.rows[1].count);
        btn(kSelUndo);
        CHECK(q.rows[1].count == 1, "UNDO: the Step Entry hit taken back");
        e.set(kStepEntry, 0); block(e, {});
        {   // a VEL lane drag (LANE page, VEL lane) is one UNDO step
            e.set(kLaneSel, 0); block(e, {}); block(e, {});
            const float lx = ((2 / z()) * kGW * kLK + kVelW * 0.5f - 1) / (kLW - 2);
            const float v0 = q.rows[1].hits[0].v;
            wait(); e.set(kVelTX, lx); e.set(kVelTX + 1, 0.3f); block(e, {}); block(e, {});
            for (int k = 1; k <= 5; ++k) { e.set(kVelTX + 1, 0.3f + 0.1f * k); block(e, {}); }
            e.set(kVelTX, 0); block(e, {}); e.set(kVelTX + 1, 0); block(e, {}); block(e, {});
            CHECK(std::fabs(q.rows[1].hits[0].v - 0.8f) < 0.02f, "VEL lane drag sets VEL: %f", q.rows[1].hits[0].v);
            btn(kSelUndo);
            CHECK(std::fabs(q.rows[1].hits[0].v - v0) < 1e-4, "UNDO: the whole VEL lane drag back in one step: %f", q.rows[1].hits[0].v);
        }
        clearSeq(e); rebuild(e); block(e, {});
        // box corners: the press corner and the finger corner, for every drag direction
        tool(1);
        const float dirs[4][4] = {{1, 2, 3, 6}, {3, 6, 1, 2}, {1, 6, 3, 2}, {3, 2, 1, 6}};   // press st, row, finger st, row
        for (auto& d : dirs)
        {
            down(d[0], d[1]); to(d[2], d[3]);
            // corner 1 (press): its horizontal arm starts at the press x (pointing right) or ends there (pointing left)
            const float hx1 = e.getNormalised(kBoxX0), hx2 = e.getNormalised(kBoxX0 + 4);
            auto leftPx = [&](float v) { return v * (kOFF + kGW) - kOFF; };
            const float px = d[0] / z() * kGW, fx = d[2] / z() * kGW;
            const float l1 = leftPx(hx1), l2 = leftPx(hx2);
            const bool ok1 = d[2] > d[0] ? std::fabs(l1 - px) < 3 : std::fabs(l1 + kArmL - px) < 3;
            const bool ok2 = d[0] > d[2] ? std::fabs(l2 - fx) < 3 : std::fabs(l2 + kArmL - fx) < 3;
            // vertical arms point at the other corner: corner 1's arm centre is above its y when the finger is above
            const float vy1 = e.getNormalised(kBoxX0 + 3) * (kGH - kArmL) + kArmL / 2, py = (d[1] + 0.5f) * kRowH;
            const bool ok3 = d[3] > d[1] ? vy1 > py : vy1 < py;
            CHECK(ok1 && ok2 && ok3, "box corners at the press and the finger (%g,%g -> %g,%g): %f %f / %f %f, %f %f", d[0], d[1], d[2], d[3], l1, px, l2, fx, vy1, py);
            up();
        }
        // chance lanes, locks and Clear Note on the selection (user 2026-12-06)
        clearSeq(e); rebuild(e); block(e, {});
        addHit(e, 2, 1, 1); addHit(e, 3, 2, 1); addHit(e, 3, 4, 1); rebuild(e); block(e, {});
        {
            Hit& h0 = q.rows[2].hits[0]; Hit& h1 = q.rows[3].hits[0]; Hit& h2 = q.rows[3].hits[1];
            h1.ch[1].op = 9; h1.ch[1].prob = 0.9f; h1.ch[0].op = 9; h1.ch[0].prob = 0.7f; rebuild(e); block(e, {});
            tool(1); none(); tool(1); tapAt(2.2f, 3); tapAt(1.2f, 2); tool(0);   // lead: the hit in row 3 (index 2)
            CHECK(nSel() == 2 && e.testSelRow() == 2, "two selected, the lead in row 3");
            e.set(kLane0 + 4, 2); block(e, {}); block(e, {});
            e.set(kLane0 + 4 + 1, 40); block(e, {}); block(e, {});
            CHECK(h0.ch[1].op != 0 && h1.ch[1].op == h0.ch[1].op && std::fabs(h1.ch[1].prob - 0.4f) < 1e-4 && h1.ch[1].amt == h0.ch[1].amt,
                  "lane 2 change: the lead's whole lane 2 on the other selected hit (op %d/%d prob %f)", h0.ch[1].op, h1.ch[1].op, h1.ch[1].prob);
            CHECK(h1.ch[0].op == 9 && h2.ch[1].op == 0 && isSel(h0) && isSel(h1), "lane 1 stays, an unselected hit stays, the selection stays");
            e.set(lockParam(2), 300); block(e, {}); block(e, {});
            CHECK(h0.lock[2] == 300 && h1.lock[2] == 300 && h2.lock[2] == -1, "Lock 3 on both selected hits");
            e.set(kClearNote, 1); block(e, {}); block(e, {});
            CHECK(h0.ch[1].op == 0 && h1.ch[1].op == 0 && h1.ch[0].op == 0, "Clear Note clears every selected hit");
            CHECK(isSel(h0) && isSel(h1) && nSel() == 2, "Clear Note keeps the selection");
            btn(kSelUndo);
            CHECK(q.rows[3].hits[0].ch[0].op == 9, "UNDO: Clear Note back");
        }
        none(); tool(0); clearSeq(e); rebuild(e); block(e, {});
        // box rule (user 2026-12-06): a hit is in the box when any part of its body is inside the box
        clearSeq(e); rebuild(e); block(e, {});
        addHit(e, 2, 0, 1); addHit(e, 2, 2, 3); addHit(e, 2, 6, 1); addHit(e, 4, 0.25f, 0.5f); rebuild(e); block(e, {});
        tool(1); none(); tool(1);
        down(0.5f, 1.1f); to(3, 3.4f); up();   // x 0.5 .. 3 steps, rows 2-3: the hit at 0 (end inside), at 2 (start inside)
        CHECK(isSel(q.rows[2].hits[0]) && isSel(q.rows[2].hits[1]) && !isSel(q.rows[2].hits[2]) && nSel() == 2,
              "box: the hit at step 0 (only its end inside) and the hit at 2 are taken, the one at 6 not (%d)", nSel());
        down(3, 1.1f); to(4, 2.3f); up();      // only the middle of the hit 2 .. 5
        CHECK(isSel(q.rows[2].hits[1]) && nSel() == 1, "box over the middle of a long hit takes it (%d)", nSel());
        down(1.0f, 3.1f); to(2, 4.1f); up();   // right of the short hit 0.25 .. 0.75 in row 5: not taken
        CHECK(nSel() == 0, "box right of a hit does not take it (%d)", nSel());
        addHit(e, 6, 3, 1 / 96.0f); rebuild(e); block(e, {});
        down(3.05f, 5.1f); to(4, 6.1f); up();   // 5.5 px right of a 1/96-step hit (1.1 px wide at 8 steps/page)
        CHECK(nSel() == 0, "box: the body as drawn; 5 px right of a very short hit does not take it (%d)", nSel());
        down(2.9f, 5.1f); to(4, 6.1f); up();
        CHECK(nSel() == 1 && isSel(q.rows[6].hits[0]), "box over the very short hit takes it (%d)", nSel());
        tool(0); clearSeq(e); rebuild(e); block(e, {});
        // UNDO after Steps changed: no active hit outside Steps
        none(); tool(0);
        addHit(e, 0, 1); addHit(e, 0, 10); rebuild(e); block(e, {});
        e.set(kSelRow, 1); block(e, {}); block(e, {});
        tapAt(1.2f, 0);                      // DRAW tap: selects the hit at 1
        down(1.2f, 0); to(2.2f, 0); up();    // moves it to 2 (an UNDO step)
        e.set(kRSteps, 4); block(e, {}); block(e, {});
        CHECK(q.rows[0].steps == 4 && q.rows[0].count == 1, "Steps 4: one active hit");
        btn(kSelUndo);
        {
            const Row& w = q.rows[0];
            bool inside = true;
            for (int i = 0; i < w.count; ++i) inside = inside && w.hits[i].st < w.steps;
            CHECK(inside && w.count == 1 && std::fabs(w.hits[0].st - 1) < 1e-4 && w.keptOutside() == 1,
                  "UNDO after a Steps change: the move is taken back, the hit at 10 stays kept (%d %d)", w.count, w.keptOutside());
            CHECK(e.testSelRow() == 0 && e.testSel() == 0, "UNDO after a Steps change: the lead is the hit at 1 (row %d, hit %d)", e.testSelRow(), e.testSel());
            for (int k = 0; k < 4; ++k) block(e, {});
        }
        e.set(kRSteps, 16); block(e, {}); block(e, {});
        CHECK(q.rows[0].count == 2, "Steps 16 again: both hits");
        // group length drag: every selected hit +1 step; group Length knob
        clearSeq(e); rebuild(e); block(e, {});
        addHit(e, 0, 1, 1); addHit(e, 2, 3, 1); rebuild(e); block(e, {});
        tool(1); tapAt(1.2f, 0); tapAt(3.2f, 2); tool(0);
        down(1.95f, 0); to(2.95f, 0); up();   // the end zone of the hit at 1 .. 2
        CHECK(std::fabs(q.rows[0].hits[0].len - 2) < 1e-4 && std::fabs(q.rows[2].hits[0].len - 2) < 1e-4, "group length drag: both +1 (%f %f)",
              q.rows[0].hits[0].len, q.rows[2].hits[0].len);
        e.set(kSelRow, 1); block(e, {}); e.set(kLen, 3); block(e, {}); block(e, {});
        CHECK(std::fabs(q.rows[0].hits[0].len - 3) < 1e-4 && std::fabs(q.rows[2].hits[0].len - 3) < 1e-4, "group Length knob: both +1");
        // group Row knob: +2 rows; group Nudge: +12/96
        e.set(kHitRow, 3); block(e, {}); block(e, {});
        CHECK(q.rows[2].count == 1 && q.rows[4].count == 1 && q.rows[0].count == 0, "group Row knob: both 2 rows up");
        e.set(kNudge, 12); block(e, {}); block(e, {});
        CHECK(q.rows[2].hits[0].nd == 12 && q.rows[4].hits[0].nd == 12 && std::fabs(q.rows[4].hits[0].st - (3 + 0.125f)) < 1e-4, "group Nudge: both +12/96");
        // 12d: Hit > selects the next hit of the first selected hit's row alone (here the row has one hit: it stays)
        addHit(e, 3, 2, 0.5f); rebuild(e); block(e, {});
        {
            const int r0 = e.testSelRow();
            btn(kHitNext);
            CHECK(e.testSelRow() == r0 && nSel() == 1 && isSel(q.rows[r0].hits[e.testSel()]), "Hit >: one hit alone in the first selected hit's row (row %d)", e.testSelRow() + 1);
        }
        // UNDO keeps 8 steps
        clearSeq(e); rebuild(e); block(e, {});
        e.set(kSequence, 2); block(e, {}); e.set(kSequence, 1); block(e, {}); block(e, {});   // a fresh UNDO history
        tool(0);
        for (int k = 0; k < 10; ++k) tapAt(2.5f, (float)k);   // one hit in each of rows 1-10
        CHECK(n() == 10, "10 hits drawn: %d", n());
        for (int k = 0; k < 10; ++k) btn(kSelUndo);
        CHECK(n() == 2, "UNDO takes back 8 of 10 steps: %d left", n());
        // C9 during a group drag: the move is taken back, nothing moves
        clearSeq(e); rebuild(e); block(e, {});
        addHit(e, 0, 1); addHit(e, 2, 2); rebuild(e); block(e, {});
        tool(1); tapAt(1.2f, 0); tapAt(2.2f, 2); tool(0);
        down(1.2f, 0); to(2.2f, 0);
        e.set(kRollTX, X(5.2f)); block(e, {}); block(e, {});   // a second finger
        up();
        CHECK(std::fabs(q.rows[0].hits[0].st - 1) < 1e-4 && std::fabs(q.rows[2].hits[0].st - 2) < 1e-4, "C9 in a group drag: nothing moves");
        // ALL after a load: the button follows the selection (an empty sequence: it goes dark again)
        {
            clearSeq(e); rebuild(e); block(e, {});
            e.testSaveAll(); block(e, {});
            std::vector<uint8_t> out;
            e.saveExtraState(out);
            PercSeq f;
            f.internalSetSampleRate(48000); f.internalSetBlockSize(kFr); f.internalResume();
            f.loadExtraState(out.data(), out.size()); f.internalResume(); block(f, {});
            clearSeq(f); rebuild(f); block(f, {});
            f.loadExtraState(out.data(), out.size()); f.internalResume(); block(f, {});
            f.set(kSelAll, 1); block(f, {}); block(f, {}); block(f, {});
            CHECK(!f.getBool(kSelAll), "ALL on an empty sequence after a load: dark again");
        }
        // a project saved with a selection loads without one
        {
            clearSeq(e); addHit(e, 0, 1); rebuild(e); block(e, {});
            tool(1); tapAt(1.2f, 0);
            CHECK(nSel() == 1, "selected before saving");
            e.testSaveAll(); block(e, {});
            std::vector<uint8_t> out;
            e.saveExtraState(out);
            PercSeq f;
            f.internalSetSampleRate(48000); f.internalSetBlockSize(kFr); f.internalResume();
            f.loadExtraState(out.data(), out.size()); f.internalResume(); block(f, {});
            CHECK(f.testModel().seqs[0].rows[0].count == 1 && !isSel(f.testModel().seqs[0].rows[0].hits[0]), "load: the hit, not selected");
        }
        tool(0);
    }
    // ---- no lead hit (12d, user 2026-12-06): "selected means affected". The controls change exactly the selected hits;
    // the shown value is the first selected hit (leftmost, then the lowest row); nothing selected: no change, "-"
    {
        PercSeq e;
        e.internalSetSampleRate(48000); e.internalSetBlockSize(kFr); e.internalResume(); block(e, {});
        clearSeq(e);
        Sequence& q = e.testModel().seqs[0];
        auto pv = [](float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); };
        auto z = [&]() { return (float)(8 << e.getInt(kZoom)); };
        auto X = [&](float st) { return pv(st / z() * kGW, kGW); };
        auto Y = [&](float r) { return pv((r + 0.5f) * kRowH, kGH); };
        float cx = 0, cy = 0;
        auto wait = [&]() { for (int k = 0; k < 12; ++k) block(e, {}); };
        auto down = [&](float st, float r) { wait(); cx = st; cy = r; e.set(kRollTX, X(st)); e.set(kRollTX + 1, Y(r)); block(e, {}); block(e, {}); };
        auto to = [&](float st, float r) {
            const int n = (int)std::ceil(std::max(std::fabs(st - cx) * kGW / z() / 14, std::fabs(r - cy) * kRowH / 14)) + 1;
            const float x0 = cx, y0 = cy;
            for (int k = 1; k <= n; ++k) { cx = x0 + (st - x0) * k / n; cy = y0 + (r - y0) * k / n; e.set(kRollTX, X(cx)); e.set(kRollTX + 1, Y(cy)); block(e, {}); }
            block(e, {});
        };
        auto up = [&]() { e.set(kRollTX, 0); block(e, {}); e.set(kRollTX + 1, 0); block(e, {}); block(e, {}); };
        auto tapAt = [&](float st, float r) { down(st, r); up(); };
        auto btn = [&](int i) { e.set(i, 1 - e.get(i)); block(e, {}); block(e, {}); };
        auto press = [&](int b) { e.set(b, 1); block(e, {}); block(e, {}); };
        auto knob = [&](int i, float v) { e.set(i, v); block(e, {}); block(e, {}); };
        auto nSel = [&]() { int n = 0; for (auto& w : q.rows) for (int i = 0; i < w.count; ++i) n += isSel(w.hits[i]) ? 1 : 0; return n; };
        auto n = [&]() { int k = 0; for (auto& w : q.rows) k += w.count; return k; };
        auto tool = [&](int t) { e.set(kTool, (float)t); block(e, {}); block(e, {}); };
        auto none = [&]() { tool(1); btn(kSelAll); if (nSel() > 0) btn(kSelAll); tool(0); };
        auto text = [&](int i) { std::string t; e.formatValue(i, e.get(i), t); return t; };
        auto at = [&](int r, float st) { const Row& w = q.rows[r]; for (int i = 0; i < w.count; ++i) if (std::fabs(w.hits[i].st - st) < 1e-4) return i; return -1; };
        auto sel = [&](int r, float st) { const int i = at(r, st); return i >= 0 && isSel(q.rows[r].hits[i]); };
        auto only = [&](std::initializer_list<std::pair<int, float>> hs) { none(); tool(1); for (auto& h : hs) tapAt(h.second + 0.2f, (float)h.first); tool(0); };
        addHit(e, 1, 1); addHit(e, 2, 3); addHit(e, 5, 1); addHit(e, 5, 4); addHit(e, 8, 2); addHit(e, 8, 6);
        rebuild(e); block(e, {});
        for (auto& w : q.rows) for (int i = 0; i < w.count; ++i) w.hits[i].v = 0.5f;
        // nothing selected
        none();
        CHECK(e.testSel() == -1, "nothing selected: no reference hit (%d)", e.testSel());
        for (int k : {(int)kHitSel, (int)kHitRow, (int)kMove, (int)kLen, (int)kNudge, (int)kVel, (int)kRatch, (int)kFade, (int)kDuty, (int)kLock0, (int)kLane0, (int)kLane0 + 1})
            CHECK(text(k) == "-", "nothing selected: param %d shows '-' (%s)", k, text(k).c_str());
        knob(kVel, 90); knob(kRatch, 4); knob(kLock0, 300); knob(kLane0, 3); knob(kHitRow, 12);
        bool same = true;
        for (auto& w : q.rows) for (int i = 0; i < w.count; ++i) same = same && std::fabs(w.hits[i].v - 0.5f) < 1e-4 && w.hits[i].r == 1 && w.hits[i].lock[0] == -1 && w.hits[i].ch[0].op == 0;
        CHECK(same && n() == 6, "nothing selected: VEL, RATCH, lock, lane op and Row change no hit");
        press(kDelete); btn(kSelDel); btn(kSelDup);
        CHECK(n() == 6, "nothing selected: DELETE, DEL and DUP do nothing (%d)", n());
        // the first selected hit (leftmost) is shown; Sel Row follows it
        only({{2, 3.0f}, {5, 1.0f}});
        CHECK(nSel() == 2 && e.testSelRow() == 5 && e.testSel() == at(5, 1), "two selected: the leftmost is the reference, Sel Row 6 (%d %d)", e.testSelRow(), e.testSel());
        CHECK(text(kHitSel) == "1/2", "HIT n/m: the first selected hit in its row (%s)", text(kHitSel).c_str());
        only({{5, 1.0f}, {1, 1.0f}});
        CHECK(e.testSelRow() == 1 && e.testSel() == at(1, 1), "same x: the lower row number is the reference (%d)", e.testSelRow());
        // relative change from the first selected
        only({{2, 3.0f}, {5, 1.0f}});
        q.rows[5].hits[at(5, 1)].v = 0.3f; q.rows[2].hits[at(2, 3)].v = 0.6f;
        knob(kVel, 40);
        CHECK(std::fabs(q.rows[5].hits[at(5, 1)].v - 0.4f) < 1e-4 && std::fabs(q.rows[2].hits[at(2, 3)].v - 0.7f) < 1e-4 && std::fabs(q.rows[1].hits[0].v - 0.5f) < 1e-4,
              "VEL relative from the first selected; an unselected hit stays");
        // Sel Row set by hand: the selection and the controls stay
        knob(kSelRow, 9);
        CHECK(e.testSelRow() == 8 && nSel() == 2, "Sel Row by hand: the selection stays");
        CHECK(text(kHitSel) == "1/2", "Sel Row by hand: HIT n/m still the first selected (%s)", text(kHitSel).c_str());
        knob(kVel, 50);
        CHECK(std::fabs(q.rows[5].hits[at(5, 1)].v - 0.5f) < 1e-4 && std::fabs(q.rows[2].hits[at(2, 3)].v - 0.8f) < 1e-4, "Sel Row by hand: VEL still on the selection");
        press(kHitNext);
        CHECK(nSel() == 1 && sel(8, 2), "Sel Row by hand: Hit > selects the first hit of Sel Row alone");
        only({{2, 3.0f}}); knob(kSelRow, 9);
        press(kHitPrev);
        CHECK(nSel() == 1 && sel(8, 6), "Sel Row by hand: Hit < selects the last hit of Sel Row alone");
        // Hit < > in the row of the first selected: the next / previous hit alone
        only({{5, 1.0f}, {2, 3.0f}});
        press(kHitNext);
        CHECK(nSel() == 1 && sel(5, 4), "Hit >: the next hit of the first selected hit's row, alone");
        press(kHitPrev);
        CHECK(nSel() == 1 && sel(5, 1), "Hit <: back, alone");
        only({{5, 1.0f}, {2, 3.0f}});
        knob(kHitSel, 2);
        CHECK(nSel() == 1 && sel(5, 4), "Hit knob up: the next hit alone");
        // nothing selected: > the first hit of Sel Row, < the last
        none(); knob(kSelRow, 6);
        press(kHitNext);
        CHECK(nSel() == 1 && sel(5, 1), "nothing selected: Hit > selects the first hit of Sel Row");
        none(); knob(kSelRow, 6);
        press(kHitPrev);
        CHECK(nSel() == 1 && sel(5, 4), "nothing selected: Hit < selects the last hit of Sel Row");
        // one selected hit: only it changes
        only({{8, 6.0f}});
        knob(kRatch, 3);
        CHECK(q.rows[8].hits[at(8, 6)].r == 3 && q.rows[8].hits[at(8, 2)].r == 1 && q.rows[5].hits[0].r == 1, "one selected: RATCH on it only");
        // a new DRAW hit alone is selected; Sel Row follows
        only({{1, 1.0f}, {2, 3.0f}});
        tapAt(6.2f, 11);
        CHECK(at(11, 6) >= 0 && nSel() == 1 && sel(11, 6) && e.testSelRow() == 11, "DRAW: the new hit alone is selected, Sel Row 12");
        // a group drag of the later hit: afterwards the reference is the first selected; UNDO the same
        only({{1, 1.0f}, {2, 3.0f}});
        down(3.2f, 2); to(4.2f, 2); up();
        CHECK(sel(2, 4) && sel(1, 2) && e.testSelRow() == 1 && e.testSel() == at(1, 2), "group drag: the reference is the first selected (%d %d)", e.testSelRow(), e.testSel());
        btn(kSelUndo);
        CHECK(sel(2, 3) && sel(1, 1) && e.testSelRow() == 1 && e.testSel() == at(1, 1), "UNDO: the reference is the first selected (%d %d)", e.testSelRow(), e.testSel());
        // Step Entry: the entered hit alone (also on an existing hit)
        only({{1, 1.0f}, {2, 3.0f}});
        e.set(kStepEntry, 1); knob(kCursor, 12);
        block(e, {mpc::MidiEvent::noteOn(0, (uint8_t)(e.getInt(kPadNote) + 3), 100)});
        block(e, {mpc::MidiEvent::noteOff(0, (uint8_t)(e.getInt(kPadNote) + 3))}); block(e, {});
        CHECK(at(3, 12) >= 0 && nSel() == 1 && sel(3, 12), "Step Entry: the new hit alone is selected");
        only({{1, 1.0f}});
        knob(kCursor, 4);
        block(e, {mpc::MidiEvent::noteOn(0, (uint8_t)(e.getInt(kPadNote) + 5), 100)});
        block(e, {mpc::MidiEvent::noteOff(0, (uint8_t)(e.getInt(kPadNote) + 5))}); block(e, {});
        CHECK(nSel() == 1 && sel(5, 4), "Step Entry on an existing hit: it alone is selected");
        e.set(kStepEntry, 0); block(e, {});
        // VEL lane (Sel Row's bars): a touch selects that hit alone
        only({{1, 1.0f}, {2, 3.0f}}); knob(kSelRow, 9); knob(kLaneSel, 0);
        {
            const float lx = ((6.0f / z()) * kGW * kLK + kVelW * 0.5f - 1) / (kLW - 2);
            wait();
            e.set(kVelTX, lx); e.set(kVelTX + 1, 0.3f); block(e, {}); block(e, {});
            e.set(kVelTX, 0); block(e, {}); e.set(kVelTX + 1, 0); block(e, {}); block(e, {});
            CHECK(nSel() == 1 && sel(8, 6), "VEL lane touch: that hit alone is selected (%d)", nSel());
        }
        // LANE page VEL mode: Lane Step selects alone (in Sel Row); Lane Value relative on all selected
        only({{1, 1.0f}, {2, 3.0f}}); knob(kSelRow, 9);
        knob(kLnStep, 2);
        CHECK(nSel() == 1 && sel(8, 6), "Lane Step: that hit of Sel Row alone is selected");
        only({{1, 1.0f}, {2, 3.0f}});
        q.rows[1].hits[at(1, 1)].v = 0.5f; q.rows[2].hits[at(2, 3)].v = 0.3f;
        knob(kLnValue, 600);
        CHECK(std::fabs(q.rows[1].hits[at(1, 1)].v - 0.6f) < 2e-3 && std::fabs(q.rows[2].hits[at(2, 3)].v - 0.4f) < 2e-3, "Lane Value: relative on both (%f %f)",
              q.rows[1].hits[at(1, 1)].v, q.rows[2].hits[at(2, 3)].v);
        // the teal hit: the first selected; none: hidden
        only({{1, 1.0f}, {2, 3.0f}});
        CHECK(e.get(kSelNotchX) > 0, "teal hit shown with a selection");
        none();
        CHECK(e.get(kSelNotchX) == 0, "no teal hit with nothing selected");
        // DELETE (HIT page): every selected hit
        only({{1, 1.0f}, {2, 3.0f}});
        const int c0 = n();
        press(kDelete);
        CHECK(n() == c0 - 2 && nSel() == 0 && e.testSel() == -1, "DELETE: both selected hits deleted (%d)", n());
        // Sel Row by hand stays through edits that keep the selection (user: it follows only when it showed the
        // first selected hit's row)
        none(); addHit(e, 3, 1); addHit(e, 3, 5); addHit(e, 9, 2); rebuild(e); block(e, {});
        only({{3, 1.0f}});
        knob(kSelRow, 10);
        knob(kRSteps, 12);
        CHECK(e.testSelRow() == 9 && q.rows[9].steps == 12 && q.rows[3].steps == 16, "Sel Row by hand: Steps edits that row, Sel Row stays (%d, steps %d)", e.testSelRow(), q.rows[9].steps);
        tool(2); tapAt(5.2f, 3); tool(0);
        CHECK(at(3, 5) < 0 && e.testSelRow() == 9, "Sel Row by hand: ERASE of an unselected hit, Sel Row stays (%d)", e.testSelRow());
        knob(kHitRow, 5);
        CHECK(sel(4, 1) && e.testSelRow() == 9, "Sel Row by hand: the Row knob moves the hit, Sel Row stays (%d)", e.testSelRow());
        knob(kSelRow, 5);
        knob(kHitRow, 7);
        CHECK(sel(6, 1) && e.testSelRow() == 6, "Sel Row on the hit's row: it follows the Row knob (%d)", e.testSelRow());
        // DRAW: a press on an unselected hit selects it alone at the press (also for a drag)
        only({{6, 1.0f}});
        down(2.2f, 9); to(3.2f, 9); up();
        CHECK(nSel() == 1 && sel(9, 3) && e.testSelRow() == 9, "DRAW drag of an unselected hit: it alone is selected (%d)", nSel());
        // Step Entry: the pad takes Sel Row to its row also when no hit is placed
        only({{6, 1.0f}});
        q.rows[12].steps = 4; rebuild(e); block(e, {});
        e.set(kStepEntry, 1); knob(kCursor, 8);
        block(e, {mpc::MidiEvent::noteOn(0, (uint8_t)(e.getInt(kPadNote) + 12), 100)});
        block(e, {mpc::MidiEvent::noteOff(0, (uint8_t)(e.getInt(kPadNote) + 12))}); block(e, {});
        CHECK(q.rows[12].count == 0 && e.testSelRow() == 12 && sel(6, 1), "Step Entry, no hit placed: Sel Row 13, the selection stays (%d)", e.testSelRow());
        e.set(kStepEntry, 0); block(e, {});
        // Lane Step text with nothing selected
        none(); knob(kLaneSel, 0);
        CHECK(text(kLnStep) == "-", "Lane Step with nothing selected: '-' (%s)", text(kLnStep).c_str());
        // the selection brackets are parked after a load of a project saved with a selection, also after an edit
        {
            only({{5, 1.0f}});
            e.testSaveAll(); block(e, {});
            std::vector<uint8_t> o2;
            e.saveExtraState(o2);
            PercSeq g;
            g.internalSetSampleRate(48000); g.internalSetBlockSize(kFr); g.internalResume();
            g.loadExtraState(o2.data(), o2.size()); g.internalResume(); block(g, {}); block(g, {});
            g.set(kVel, 30); block(g, {}); block(g, {}); for (int k = 0; k < 4; ++k) block(g, {});
            bool parked = true;
            for (int j = 0; j < kShown; ++j) parked = parked && g.get(kMarkX0 + j) == 0;
            CHECK(parked, "after a load and an edit: no selection bracket");
        }
        // after a load nothing is selected
        only({{5, 1.0f}});
        e.testSaveAll(); block(e, {});
        std::vector<uint8_t> out;
        e.saveExtraState(out);
        PercSeq f;
        f.internalSetSampleRate(48000); f.internalSetBlockSize(kFr); f.internalResume();
        f.loadExtraState(out.data(), out.size()); f.internalResume(); block(f, {}); block(f, {});
        { std::string x; f.formatValue(kVel, f.get(kVel), x);
          CHECK(f.testSel() == -1 && x == "-", "after a load: nothing selected, VEL shows '-' (%d %s)", f.testSel(), x.c_str()); }
    }
    // ---- MATRIX (user 2026-12-17): row and All rows sources, Row Pad, sums, ASSIGN rows, ALL ROWS, full, picker, state
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        waitWorker(); block(u, {});
        auto txt = [&](int i) { std::string s2; u.formatValue(i, u.get(i), s2); return s2; };
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        auto vals = [&](int id) { std::vector<PercSeq::TestParam> v; for (auto& e : u.testParams_) if (e.id == id) v.push_back(e); return v; };
        MxRows& m = u.testModel().seqs[0].mx;
        // (1) an All rows source: lane 1 of rows 1 and 3 (500 and 250) on one target: each row sends its own value
        clearSeq(u);
        for (int r : {0, 2}) { ParamLane& L = u.testModel().seqs[0].rows[r].lane[0]; L.steps = 1; L.val[0] = r == 0 ? 500 : 250; }
        m.c[0].src = (uint8_t)mxSrcAll(0); m.t[0] = fixedT(1, 0, 700);
        rebuild(u); u.testParams_.clear(); play(u, 0, 0.3); stop(u);
        bool a5 = false, a2 = false;
        for (auto& e : vals(700)) { a5 |= e.val == 500; a2 |= e.val == 250; }
        CHECK(a5 && a2, "MATRIX: All L1 sends each playing row's own lane value (%d %d)", a5, a2);
        // (2) Row Pad with an All rows source: REV goes to the pad of the row that plays
        clearSeq(u);
        knob(kDrumTrack, 3);
        const int pad1 = (int)std::lround(u.get(kPadNote));
        for (int r : {1, 3}) { u.testModel().seqs[0].rows[r].note = pad1 + r; addHit(u, r, 0); Hit& h = u.testModel().seqs[0].rows[r].hits[0]; h.ch[0].op = O_SMPREV; h.ch[0].prob = 1; }
        { Target t; t.mode = 2; t.id = 513; m.c[0].src = (uint8_t)mxSrcAll(12); m.t[0] = t; }
        rebuild(u); u.testParams_.clear(); play(u, 0, 0.2); stop(u);
        bool p1 = false, p3 = false;
        for (auto& e : vals(513)) if (e.val == 1000 && e.track == 3) { p1 |= e.inst == 1; p3 |= e.inst == 3; }
        CHECK(p1 && p3, "MATRIX: Row Pad + All REV: the pad of each row (%d %d)", p1, p3);
        knob(kDrumTrack, 1);
        // (3) R1 Lock 1 and All Lock 1 (AMT -50) on one target: 900 - 450 = 450
        clearSeq(u);
        addHit(u, 0, 0); u.testModel().seqs[0].rows[0].hits[0].lock[0] = 900;
        m.c[0].src = (uint8_t)mxSrcRow(0, 4); m.t[0] = fixedT(1, 0, 701);
        m.c[1].src = (uint8_t)mxSrcAll(4); m.c[1].amt = -0.5f; m.t[1] = fixedT(1, 0, 701);
        rebuild(u); u.testParams_.clear(); play(u, 0, 0.2); stop(u);
        { auto v = vals(701); CHECK(v.size() == 1 && v[0].val == 450, "MATRIX: two rows on one target add up: 900 - 450 = 450 (%zu %d)", v.size(), v.empty() ? -1 : v[0].val); }
        // review PS-2: a bit note switches to bit 2 inside a block; bit 2's lock row is used in that block (the MATRIX mask
        // was computed once per block, for bit 1, which has no rows)
        clearSeq(u);
        const Sequence keep1 = u.testModel().seqs[1];
        addHit(u, 0, 0); u.testModel().seqs[0].rows[0].hits[0].lock[0] = 800;
        u.testModel().seqs[1] = u.testModel().seqs[0];
        u.testModel().seqs[1].mx.c[0].src = (uint8_t)mxSrcRow(0, 4); u.testModel().seqs[1].mx.t[0] = fixedT(1, 0, 702);
        rebuild(u); u.testParams_.clear();
        {
            double q = 0.5;
            block(u, {}, q); q += kFr * kQps;                                                   // bit 1 plays
            block(u, {mpc::MidiEvent::noteOn(kFr / 2, kSeqNote0 + 1, 100)}, q); q += kFr * kQps;   // bit 2 from mid-block
            play(u, q, q + 0.25);
        }
        stop(u);
        { auto v = vals(702); CHECK(!v.empty() && v[0].val == 800, "PS-2: bit 2's lock row after a mid-block bit note (%zu sent)", v.size()); }
        u.testModel().seqs[1] = keep1;
        u.set(kSequence, 1); block(u, {}); block(u, {}); rebuild(u);   // back to bit 1
        // (4) LOCK ASSIGN on the selected row makes its row "Rn Lock 3"; (5) ALL ROWS makes it "All Lock 3"
        clearSeq(u);
        knob(kSelRow, 2);
        knob(kLockAs0 + 2, 1);
        CHECK(u.testMxOf(0, 1, 6) < 0 && txt(kAsTitle) == "MOD TARGET", "MATRIX: ASSIGN alone makes no row (browsing does not fill the matrix) (%s)", txt(kAsTitle).c_str());
        knob(kAsMode, 1);   // Mode Fixed on an empty slot makes nothing either
        CHECK(u.testMxOf(0, 1, 6) < 0, "MATRIX: Mode Fixed on an empty slot makes no row");
        knob(kAsAll, 1);
        const int j = u.testMxOf(0, 1, 6);
        CHECK(j >= 0 && m.c[j].src == mxSrcAll(6), "MATRIX: ALL ROWS makes the slot's row with the All Lock 3 source (%d)", j);
        knob(kAsMode, 1); knob(kAsMode, 0);   // Mode Off on that bare row (no target, defaults): the row is free again
        CHECK(j >= 0 && m.c[j].src == 0 && u.testMxOf(0, 1, 6) < 0, "MATRIX: Mode Off gives a bare slot row back (src %d)", j >= 0 ? m.c[j].src : -1);
        knob(kAsOpen, 0);
        // (6) a full matrix: ASSIGN cannot make a row; the status says so
        u.testSetPb(&fakepb::api);
        for (int k = 0; k < mmx::kRows; ++k) if (m.c[k].src == 0) { m.c[k].src = (uint8_t)mxSrcRow(15, 0); m.t[k] = fixedT(1, 0, 9); }
        knob(kLockAs0 + 4, 1);
        waitWorker(); waitWorker();   // review PS-1: the status text is built on the worker
        CHECK(txt(kAsText) == "MATRIX full (32 rows)", "MATRIX: full: '%s'", txt(kAsText).c_str());
        knob(kAsOpen, 0);
        // (7) the MATRIX page: rows show their sources; the TARGET cell opens that row's panel; a pick goes to that row
        clearSeq(u);
        m.c[4].src = (uint8_t)mxSrcRow(2, 1);
        knob(mx(mxPage), 1);
        CHECK(txt(mxr(0, rSrc)) == "R3 L2", "MATRIX: row 5 shows 'R3 L2' (%s)", txt(mxr(0, rSrc)).c_str());
        CHECK(u.getBool(mx(mxPgUsed0 + 1)) && u.getBool(mx(mxRowUsed0)) && !u.getBool(mx(mxRowUsed0 + 2)) && !u.getBool(mx(mxPgUsed0 + 5)),
              "MATRIX used flags: page 2 used, its row 1 used, row 3 empty, page 6 empty (user 2026-12-18)");
        knob(mxr(0, rOpenTgt), 1);
        CHECK(u.get(kAsOpen) == 1 && txt(kAsTitle) == "MOD 5 TARGET", "MATRIX: the TARGET cell opens 'MOD 5 TARGET' (%s)", txt(kAsTitle).c_str());
        knob(kAsOpen, 0);
        // (8) the picker (user 2026-12-18): None | All rows | Row n (the selected pad row) | Other rows -> Row 1-16
        knob(kSelRow, 5);   // pad row 5 selected
        knob(mxr(1, rOpenSrc), 1);
        CHECK(txt(mx(mxPkTitle)) == "MOD 6 SOURCE" && txt(mx(mxPkRow0)) == "None" && txt(mx(mxPkRow0 + 1)) == "All rows" &&
              txt(mx(mxPkRow0 + 2)) == "Row 5" && txt(mx(mxPkRow0 + 3)) == "Other rows" && txt(mx(mxPkRow0 + 4)).empty(),
              "MATRIX: SOURCE picker top: None, All rows, Row 5 (selected), Other rows (%s / %s)", txt(mx(mxPkRow0 + 2)).c_str(), txt(mx(mxPkRow0 + 3)).c_str());
        const float ph = flist::padHeight(kMxPkRows, kMxPkPitch);
        auto tapPk = [&](int r) { const float y = 1.0f - (r * kMxPkPitch + 20.0f) / ph;
                                   u.setNormalised(mx(mxPkTX), 0.5f); u.setNormalised(mx(mxPkTY), y); block(u, {});
                                   u.setNormalised(mx(mxPkTX), 0); block(u, {}); u.setNormalised(mx(mxPkTY), 0); block(u, {}); };
        auto back = [&]() { u.set(mx(mxPkBack), 1); block(u, {}); block(u, {}); };
        tapPk(2);
        CHECK(txt(mx(mxPkTitle)) == "ROW 5" && txt(mx(mxPkRow0)) == "R5 L1", "MATRIX: Row 5 opens its slots (%s)", txt(mx(mxPkTitle)).c_str());
        back();
        CHECK(txt(mx(mxPkTitle)) == "MOD 6 SOURCE" && txt(mx(mxPkRow0 + 3)) == "Other rows", "MATRIX: back from Row 5: the top list");
        tapPk(3);
        CHECK(txt(mx(mxPkTitle)) == "OTHER ROWS" && txt(mx(mxPkRow0)) == "Row 1" && txt(mx(mxPkRow0 + 1)) == "Row 2", "MATRIX: Other rows lists Row 1-16");
        tapPk(1);
        CHECK(txt(mx(mxPkTitle)) == "ROW 2" && txt(mx(mxPkRow0 + 2)) == "R2 L3", "MATRIX: the Row 2 group (%s)", txt(mx(mxPkTitle)).c_str());
        back();
        CHECK(txt(mx(mxPkTitle)) == "OTHER ROWS", "MATRIX: back from Row 2 (entered from Other rows): Other rows (%s)", txt(mx(mxPkTitle)).c_str());
        tapPk(1);
        tapPk(2);
        CHECK(m.c[5].src == mxSrcRow(1, 2) && u.get(mx(mxPkOpen)) == 0, "MATRIX: R2 L3 picked, the picker closed");
        // (9) the state keeps the rows
        m.t[5] = fixedT(2, 256, 4100); m.c[5].amt = -0.25f;
        u.testSaveAll(); block(u, {});
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        PercSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(kFr); w.internalResume();
        w.loadExtraState(st.data(), st.size());
        w.internalResume(); block(w, {});
        const MxRows& wm = w.testModel().seqs[0].mx;
        CHECK(wm.c[5].src == mxSrcRow(1, 2) && std::fabs(wm.c[5].amt + 0.25f) < 1e-6f && wm.t[5].on() && wm.t[5].id == 4100 && wm.c[4].src == mxSrcRow(2, 1),
              "MATRIX: the state keeps the rows");
    }
    // ---- review PS-9 / SS-9: an edit and a bit change in the same block: the edit is in the saved project
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.testSavedMutex().lock();   // the save copy's try_lock fails in the edit's block
        u.set(mxr(0, rAmt), -30); block(u, {});
        u.testSavedMutex().unlock();
        u.set(kSequence, 2);         // the next block: the edited bit changes before the copy runs again
        block(u, {}); block(u, {}); block(u, {});
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        PercSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.loadExtraState(st.data(), st.size());
        w.internalResume(); block(w, {});
        const float a0 = w.testModel().seqs[0].mx.c[0].amt, a1 = w.testModel().seqs[1].mx.c[0].amt;
        CHECK(std::fabs(a0 + 0.3f) < 1e-6f, "PS-9 / SS-9: the edit made with a bit change is saved (bit 1 %f, bit 2 %f)", a0, a1);
    }
    // ---- MATRIX: the real save path (no testSaveAll): a mirror edit reaches the project state (advisor check 2026-12-17)
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.set(mxr(0, rSrc), (float)(mxSrcRow(0, 4))); block(u, {}); block(u, {});
        u.set(mxr(0, rAmt), -30); block(u, {}); block(u, {}); block(u, {});
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        PercSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.loadExtraState(st.data(), st.size());
        w.internalResume(); block(w, {});
        const mmx::RowCfg& c = w.testModel().seqs[0].mx.c[0];
        CHECK(c.src == mxSrcRow(0, 4) && std::fabs(c.amt + 0.3f) < 1e-6f, "MATRIX: a mirror edit is in the saved project without testSaveAll (src %d amt %f)", c.src, c.amt);
    }
    // ---- MATRIX: a project load closes the picker; a finger that was down before the load picks nothing (advisor 2026-12-17)
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.set(mxr(0, rOpenShp), 1); block(u, {}); block(u, {});
        CHECK(u.getInt(mx(mxPkOpen)) == 3, "MATRIX: the SHAPER picker is open");
        const float ph = flist::padHeight(kMxPkRows, kMxPkPitch);
        u.setNormalised(mx(mxPkTX), 0.5f); u.setNormalised(mx(mxPkTY), 1.0f - (5 * kMxPkPitch + 20.0f) / ph); block(u, {});   // a press on row 6
        u.testSaveAll(); block(u, {});
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        u.loadExtraState(st.data(), st.size());
        u.internalResume(); block(u, {});
        u.setNormalised(mx(mxPkTX), 0); block(u, {}); u.setNormalised(mx(mxPkTY), 0); block(u, {});   // the lift
        CHECK(u.testModel().seqs[0].mx.c[0].shp == 0 && u.getInt(mx(mxPkOpen)) == 0, "MATRIX: after a load the picker is closed and picks nothing (shaper %d, open %d)",
              u.testModel().seqs[0].mx.c[0].shp, u.getInt(mx(mxPkOpen)));
    }
    // ---- review PS-11: a damaged load after a good one is not taken (the old code took a mix of both chunks)
    {
        auto mk = [](int hits) {
            PercSeq a; a.internalSetSampleRate(48000); a.internalSetBlockSize(64); a.internalResume(); block(a, {});
            for (int k = 0; k < hits; ++k) addHit(a, 0, k);
            a.testModel().seqs[31].rows[15] = a.testModel().seqs[0].rows[0];   // the far end of the chunk
            a.testSaveAll(); block(a, {});
            std::vector<uint8_t> st; a.saveExtraState(st); return st;
        };
        const std::vector<uint8_t> A = mk(2), B = mk(5);
        int mixes = 0;
        for (int k = 1; k <= 9; ++k)   // the damaged chunk stops at 10 % .. 90 %
        {
            PercSeq u; u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume(); block(u, {});
            u.loadExtraState(A.data(), A.size());
            u.loadExtraState(B.data(), B.size() * k / 10);
            u.internalResume(); block(u, {});
            if (u.testModel().seqs[0].rows[0].count != u.testModel().seqs[31].rows[15].count) ++mixes;
        }
        CHECK(mixes == 0, "PS-11: no mix of two loads at any cut (%d of 9 cuts mixed)", mixes);
    }
    // ---- review PS-12: SND NEXT takes only hits the engine plays (Max Steps caps the range)
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        clearSeq(u);
        addHit(u, 0, 8);                        // row 1: one hit at step 9
        u.testModel().seqs[0].maxSteps = 4;     // the rows play steps 1-4
        rebuild(u); block(u, {});
        CHECK(u.testNextRow() == -1, "PS-12: a hit after Max Steps is not the next hit (row %d)", u.testNextRow());
        u.testModel().seqs[0].maxSteps = 16;
        rebuild(u); block(u, {});
        CHECK(u.testNextRow() == 0, "PS-12: without the cap it is (row %d)", u.testNextRow());
    }
    // ---- review PS-4: the Lock names follow the selected row (they changed only with ASSIGN)
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        u.testSetPb(&fakepb::api);
        waitWorker(); block(u, {});
        u.testSlot(0, 0, 4) = fixedT(2, 0, 518);   // Lock 1 of pad row 1 only: "2 drum A01: Level"
        u.set(kSelRow, 1); block(u, {}); block(u, {});
        u.internalResume(); block(u, {});
        waitWorker(); waitWorker(); block(u, {}); waitWorker(); waitWorker();
        std::string a, b;
        u.formatValue(kLockName0, 0, a);   // the first read asks the worker for the name
        waitWorker(); waitWorker();
        u.formatValue(kLockName0, 0, a);
        u.set(kSelRow, 5); block(u, {}); block(u, {});   // select row 5 (no Lock 1 target)
        waitWorker(); waitWorker();
        u.formatValue(kLockName0, 0, b);
        CHECK(a.find("Level") != std::string::npos && b == "-", "PS-4: Lock 1 name follows the row: row 1 '%s', row 5 '%s'", a.c_str(), b.c_str());
    }
    // review PS-1: no paramBridge name lookup ran inside process() (the audio thread) in all the tests above
    CHECK(fakepb::procNameCalls == 0, "PS-1: paramBridge name calls from process(): %d", fakepb::procNameCalls);
    // ---- review PB-15 (user 2026-12-19): a target follows its track by name; nothing is sent while it is gone ----
    {
        static PbApi a8 = fakepb::api;
        a8.track_count = f8_count; a8.track_name = f8_name;
        setTracks8({{"Drum 001", 1}, {"MIDI 001", 2}, {"Plugin 001", 3}});
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        u.testSetPb(&a8);
        waitWorker(); block(u, {});
        auto settleKeys = [&] { std::this_thread::sleep_for(std::chrono::milliseconds(700)); block(u, {}); };
        const int key = u.testKeys().keyFast(3);   // an assignment to today's track 3 (Plugin 001)
        settleKeys();
        auto sends = [&](int& track) {
            clearSeq(u);
            u.testSlot(0, 0, 13) = fixedT(key, 256, 4096 + 7);
            u.testModel().seqs[0].rows[0].ccRestV = 500;
            addHit(u, 0, 0);
            { Hit& h = u.testModel().seqs[0].rows[0].hits[0]; h.ch[2].op = O_CC; h.ch[2].prob = 1; h.ch[2].amt = 30; }
            rebuild(u);
            u.testParams_.clear();
            play(u, 0, 0.45); stop(u);
            int n = 0; track = 0;
            for (auto& e : u.testParams_) if (e.id == 4096 + 7) { ++n; track = e.track; }
            return n;
        };
        int tr = 0;
        CHECK(sends(tr) > 0 && tr == 3 && u.testKeys().nameOf(key) == "Plugin 001", "PB-15: sends to track 3 (%d, '%s')", tr, u.testKeys().nameOf(key).c_str());
        setTracks8({{"Drum 001", 1}, {"Plugin 001", 3}});   // track 2 deleted
        settleKeys();
        CHECK(sends(tr) > 0 && tr == 2, "PB-15: after the delete: track 2 (%d)", tr);
        // a LEARN on today's track 2 (Plugin 001) is the same key
        u.testLearn(2, 256, 4096 + 3);
        block(u, {});
        CHECK(u.testAsTgt().track == key, "PB-15: LEARN stores the key %d (got %d)", key, (int)u.testAsTgt().track);
        setTracks8({{"Drum 001", 1}});   // its track deleted
        settleKeys();
        CHECK(sends(tr) == 0, "PB-15: gone: nothing sent (to %d)", tr);
        CHECK(u.testTargetName(fixedT(key, 256, 4096 + 7)).rfind("? Plugin 001", 0) == 0, "PB-15: gone: '%s'", u.testTargetName(fixedT(key, 256, 4096 + 7)).c_str());
        setTracks8({{"Drum 001", 1}, {"Plugin 001", 99}});   // back
        settleKeys();
        CHECK(sends(tr) > 0 && tr == 2, "PB-15: back: track 2 (%d)", tr);
        // the table travels with the project
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        PercSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(kFr); w.internalResume();
        w.testSetPb(&a8);
        setTracks8({{"Plugin 001", 500}, {"Drum 001", 501}});
        w.loadExtraState(st.data(), st.size());
        block(w, {}); std::this_thread::sleep_for(std::chrono::milliseconds(700)); block(w, {});
        CHECK(w.testKeys().trackOf(key) == 1, "PB-15: reloaded: track 1 by name (%d)", w.testKeys().trackOf(key));
    }


    // ---- the PARAM list of a CV track (user 2026-12-28; common/tests/cv_list_test.h) ----
    {
        static PbApi api = fakecv::make(fakepb::api);
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        u.testSetPb(&api);
        waitWorker(); block(u, {});
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        
        knob(kAsPopulate, 1); settle(); settle();
        knob(kAsSlot, 0); knob(kAsTrack, fakecv::kTrack); settle();
        CHECK(u.get(kTgtOn) == 0 && u.get(kLayerOn) == 0, "CV list: TARGET and LAYER are hidden");
        mpcq::Qlink<PercSeq> ql(u, [&] { block(u, {}); });   // as the MPC turns a Q-Link
        fakecv::Hooks h;
        h.names = [&] { return u.testPrNames(); };
        h.amber = [&] { return u.testPrLit(); };
        h.pick = [&](int k) { u.testPickParam(k); block(u, {}); settle(); };
        h.target = [&] { const Target t = u.testSlotGet(0, 0, 0); return std::array<int, 3>{t.on() ? u.testKeys().trackOf(t.track) : 0, t.inst, t.id}; };
        h.learn = [&](int id) {
            fakepb::learnT = fakecv::kTrack; fakepb::learnI = PB_INST_PROG; fakepb::learnId = id;
            knob(kAsLearn, 1);
            for (int k = 0; k < 40 && h.target()[2] != id; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
            settle(); };
        h.key = [&](int i) {
            const skbd::KeyBox b = skbd::keyBox(i);
            const float x = (b.x + b.w / 2.0f - skbd::kPadX) / skbd::kPadW, y = 1.0f - (b.y + b.h / 2.0f - skbd::kPadY) / skbd::kPadH;
            u.set(kKbdX, x); u.set(kKbdY, y); block(u, {}); u.set(kKbdX, 0); block(u, {}); u.set(kKbdY, 0); block(u, {}); settle();
        };
        h.step = [&](int d) {
            const int row = u.testMxOf(0, 0, 0);
            knob(mx(mxPage), (float)(row / mmx::kRowsShown));
            ql.click(mxr(row % mmx::kRowsShown, rTgtStep), d); settle(); };
        h.check = [&](bool ok, const std::string& m) { CHECK(ok, "%s", m.c_str()); };
        fakecv::test(h);
        const auto t = h.target();
        fakepb::setLog.clear(); u.testPbSend(t[0], t[1], t[2], 500);
        CHECK(fakepb::setLog.size() == 1 && fakepb::setLog[0] == (std::array<int, 3>{fakecv::kTrack, PB_INST_PROG, 1424}), "CV list: a value goes to CV Out 8 of track 2");
    }
    // ---- insert effects as targets (user 2026-12-26; paramBridge API 10) ----
    {
        static PbApi a10 = fakefx::make(fakepb::api, 5);   // tracks 1, 2 drum, 3 plugin, 4 keygroup, 5 cv
        a10.track_info = [](int t, char* ty, int tl, char* pn, int pl) { return t >= 1 && t <= 5 ? fakepb::f_info(t, ty, tl, pn, pl) : -1; };   // as paramBridge
        fakefx::g_masters = {{"submix", "Submix 1"}, {"return", "Return 1"}};
        fakefx::g_fx[{1, 1}] = {"vastFX", 4};
        fakefx::g_fx[{1, 3}] = {"AIR Delay", 3};
        fakefx::g_fx[{3, 2}] = {"vastFX", 4};
        fakefx::g_fx[{7, 1}] = {"AIR Reverb", 3};
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(kFr); u.internalResume();
        u.testSetPb(&a10);
        waitWorker(); block(u, {});
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        auto txt = [&](int i) { std::string t; u.formatValue(i, u.get(i), t); return t; };
        auto tgt = [&](int v) { knob(kAsTarget, (float)v); return txt(kAsTarget); };
        knob(kAsPopulate, 1); settle(); settle();
        CHECK(txt(kTrRow0) == "1 drum" && u.testTrRows() == 6 && u.testTrRow(5) == "Return 1", "inserts: TRACK: 5 tracks, then the return with an effect (%d, '%s')", u.testTrRows(), u.testTrRow(5).c_str());
        knob(kAsSlot, 0); knob(kAsTrack, 1); tgt(128);
        const std::string a = tgt(129), b = tgt(131), c = tgt(133), d = tgt(131), e = tgt(129);
        CHECK(a == "Insert 1 vastFX" && b == "Insert 3 AIR Delay" && c == b && d == a && e == "Prog", "inserts: after Prog, the empty ones skipped ('%s' '%s' '%s' '%s' '%s')", a.c_str(), b.c_str(), c.c_str(), d.c_str(), e.c_str());
        knob(kAsTrack, 3);
        CHECK(txt(kAsTarget) == "Plug" && u.get(kTgtOn) == 1, "inserts: a plugin track with an insert shows TARGET ('%s')", txt(kAsTarget).c_str());
        knob(kAsTrack, 5);
        CHECK(u.get(kTgtOn) == 0, "inserts: a CV track without one still hides it");
        knob(kAsTrack, 7);
        CHECK(txt(kAsTarget) == "Insert 1 AIR Reverb" && txt(kAsTrack) == "Return 1", "inserts: a return starts on its insert ('%s', '%s')", txt(kAsTarget).c_str(), txt(kAsTrack).c_str());
        knob(kAsTrack, 1); tgt(130); settle();
        std::string r1, r2;
        u.formatValue(kPrRow0 + 1, 0, r1); u.formatValue(kPrRow0 + 2, 0, r2);
        CHECK(r1 == "FxPar 0" && r2 == "FxPar 2", "inserts: PARAM: what can be automated ('%s', '%s')", r1.c_str(), r2.c_str());
        u.testPickParam(2); block(u, {}); settle();
        const Target t1 = u.testSlotGet(0, 0, 0);
        CHECK(t1.on() && t1.id == 4098 && u.testTargetName(t1) == "1 drum: vastFX: FxPar 2", "inserts: assigned ('%s')", u.testTargetName(t1).c_str());
        const int want = fakefx::inst(1, "vastFX");
        auto sent = [&](const Target& t) { fakepb::setLog.clear(); u.testPbSend(u.testKeys().trackOf(t.track), t.inst, t.id, 500); int n = 0; for (auto& x : fakepb::setLog) n += x[0] == u.testKeys().trackOf(t.track) && x[1] == want && x[2] == 4098; return n; };
        CHECK(sent(t1) == 1, "inserts: a value goes to insert 1 with vastFX, parameter 2");
        // another effect: the text says so (paramBridge itself writes nothing: paramBridge's v1test); back
        fakefx::g_fx[{1, 1}] = {"AIR Chorus", 4};
        std::this_thread::sleep_for(std::chrono::milliseconds(750)); settle();
        CHECK(u.testTargetName(t1).rfind("? vastFX", 0) == 0 && !fakefx::live(1, want), "inserts: another effect: '%s'", u.testTargetName(t1).c_str());
        fakefx::g_fx[{1, 1}] = {"vastFX", 4};
        std::this_thread::sleep_for(std::chrono::milliseconds(750)); settle();
        CHECK(u.testTargetName(t1) == "1 drum: vastFX: FxPar 2" && sent(t1) == 1, "inserts: back: '%s'", u.testTargetName(t1).c_str());
        // LEARN on the return
        fakepb::learnT = 7; fakepb::learnI = fakefx::inst(1, "AIR Reverb"); fakepb::learnId = 4098;
        knob(kAsLearn, 1);
        for (int k = 0; k < 40 && u.testTargetName(u.testSlotGet(0, 0, 0)).rfind("Return", 0) != 0; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
        settle();
        const Target t2 = u.testSlotGet(0, 0, 0);
        CHECK(u.testTargetName(t2) == "Return 1: AIR Reverb: FxPar 2" && (int)std::lround(u.get(kAsTrack)) == 7, "inserts: LEARN on a return ('%s')", u.testTargetName(t2).c_str());
        // the project
        std::this_thread::sleep_for(std::chrono::milliseconds(750)); block(u, {});
        u.testSaveAll();
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        PercSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(kFr); w.internalResume();
        w.testSetPb(&a10);
        w.loadExtraState(st.data(), st.size());
        w.internalResume();
        block(w, {}); std::this_thread::sleep_for(std::chrono::milliseconds(750)); block(w, {});
        const Target t3 = w.testSlotGet(0, 0, 0);
        fakepb::setLog.clear(); w.testPbSend(w.testKeys().trackOf(t3.track), t3.inst, t3.id, 500);
        CHECK(fakepb::setLog.size() == 1 && fakepb::setLog[0][0] == 7 && fakepb::setLog[0][1] == fakefx::inst(1, "AIR Reverb"), "inserts: a loaded project writes the return's insert (%zu sets, track %d, inst %x, key %d)", fakepb::setLog.size(), fakepb::setLog.empty() ? -1 : fakepb::setLog[0][0], fakepb::setLog.empty() ? 0 : fakepb::setLog[0][1], (int)t3.track);
    }
    // ---- review PB-15 (user 2026-12-20): after a renumbering the moved plugin track's parameter names are read again ----
    {
        static std::vector<std::array<std::string, 3>> tr;   // type, plugin, name
        static PbApi ar = fakepb::api;
        ar.track_count = [] { return (int)tr.size(); };
        ar.track_info = [](int t, char* ty, int tl, char* pl, int pll) {
            if (t < 1 || t > (int)tr.size()) return -1;
            std::snprintf(ty, (size_t)tl, "%s", tr[(size_t)t - 1][0].c_str()); std::snprintf(pl, (size_t)pll, "%s", tr[(size_t)t - 1][1].c_str());
            return 0; };
        ar.plug_param_count = [](int t) { return t >= 1 && t <= (int)tr.size() && tr[(size_t)t - 1][1] == "Px" ? 2 : -1; };
        ar.plug_param_name = [](int t, int k, char* o, int n) { (void)t; std::snprintf(o, (size_t)n, "%s", k == 0 ? "Grain" : "Smear"); return 0; };
        tr = {{"drum", "", "Drum 001"}, {"midi", "", "MIDI 001"}, {"plugin", "Px", "Plugin 001"}};
        PercSeq u;
        u.testSetPb(&ar);
        u.testPopulated(3);
        u.testRetrack();
        CHECK(u.testTrackText(3) == "Px" && u.testPlugNames(3).size() == 2, "PB-15 names: Px on track 3 (%zu names)", u.testPlugNames(3).size());
        tr.erase(tr.begin() + 1);   // track 2 deleted: Px is track 2
        u.testRetrack();
        const auto nm = u.testPlugNames(2);
        CHECK(u.testTrackText(2) == "Px" && nm.size() == 2 && nm[0] == "Grain" && nm[1] == "Smear", "PB-15 names: Px's names follow it to track 2 (%zu)", nm.size());
    }
    // ---- the Q-Links as the MPC turns them (common/tests/mpc_qlink.h): the assign lists and the MATRIX rows, up and back
    {
        PercSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.testSetPb(&fakepb::api);
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        auto first = [&](int i) { std::string t; u.formatValue(i, 0, t); return std::atoi(t.c_str()); };   // "first shown / entries"
        auto still = [&] { for (int k = 0; k < 800; ++k) block(u, {}); };   // 1.07 s of 64 frames at 48 kHz
        mpcq::Qlink<PercSeq> q(u, [&] { block(u, {}); block(u, {}); });
        knob(kAsPopulate, 1); settle();
        knob(kAsTrack, 1); knob(kAsTarget, 129); settle();   // a plugin without names: 257 entries
        auto param = [&] { return first(kPrQS); };
        CHECK(mpcq::upAndBack<PercSeq>(q, kPrQS, param, 1, 10, 4, still, "Param Scroll"), "Param Scroll: one row per click, both ways");
        CHECK(mpcq::upAndBack<PercSeq>(q, kPrPage, param, 10, 5, 2, nullptr, "Param Page"), "Param Page: one page per click, both ways");
        CHECK(mpcq::upAndBack<PercSeq>(q, kTrQS, [&] { return first(kTrQS); }, 1, 1, 1, nullptr, "Track Scroll"), "Track Scroll: up and back");
        q.click(kPrQS, 12);
        {   // a project saved with the knob away from the middle: the load is no turn
            const std::vector<uint8_t> st = u.internalSaveState();
            u.internalLoadState(st.data(), st.size()); u.reset(); block(u, {}); settle();
            const int s0 = param();
            block(u, {}); block(u, {});
            CHECK(u.getNormalised(kPrQS) != 0.5f && param() == s0, "a loaded knob value scrolls nothing (%d, %d)", s0, param());
            q.click(kPrQS, -1); q.click(kPrQS, 3);
            CHECK(param() == std::max(1, s0 - 1) + 3, "and the next clicks count from it (%d -> %d)", s0, param());
        }
        // MATRIX, panel closed: SOURCE, AMT, VIA AMT one step per click, also from their ends (SOURCE None, AMT 100)
        const int hs = kMxHelp0, ha = kMxHelp0 + 1, hv = kMxHelp0 + 2;
        CHECK(u.getInt(mxr(0, rSrc)) == 0 && u.getInt(mxr(0, rAmt)) == 100, "MATRIX row 1: SOURCE None, AMT 100");
        CHECK(mpcq::upAndBack<PercSeq>(q, hs, [&] { return u.getInt(mxr(0, rSrc)); }, 1, 8, 3, nullptr, "SOURCE"), "MATRIX: SOURCE one step per click, both ways");
        q.click(ha, -30);
        CHECK(mpcq::upAndBack<PercSeq>(q, ha, [&] { return u.getInt(mxr(0, rAmt)); }, 1, 10, 4, nullptr, "AMT"), "MATRIX: AMT one step per click, both ways");
        q.click(ha, 30);
        std::string ta, tb;
        u.formatValue(ha, u.get(ha), ta); u.formatValue(mxr(0, rAmt), u.get(mxr(0, rAmt)), tb);
        CHECK(u.getInt(mxr(0, rAmt)) == 100 && ta == tb && ta == "100", "AMT is 100 again, the helper shows it ('%s' '%s')", ta.c_str(), tb.c_str());
        // MATRIX, the TARGET panel open: SOURCE's knob TRACK, AMT's PARAM (AMT is at its end), Q-Link 15 TARGET, VIA AMT's LAYER
        u.set(mxr(0, rOpenTgt), u.getBool(mxr(0, rOpenTgt)) ? 0 : 1); block(u, {}); settle();
        CHECK(u.get(kAsOpen) == 1, "the TARGET panel is open");
        knob(kAsTrack, 1); knob(kAsTarget, 129); settle();
        CHECK(mpcq::upAndBack<PercSeq>(q, ha, param, 1, 10, 4, still, "MATRIX PARAM"), "MATRIX panel: PARAM one row per click, both ways, with AMT at 100");
        CHECK(mpcq::upAndBack<PercSeq>(q, hs, [&] { return first(kTrQS); }, 1, 1, 1, nullptr, "MATRIX TRACK"), "MATRIX panel: TRACK up and back");
        CHECK(u.getInt(mxr(0, rAmt)) == 100 && u.getInt(mxr(0, rSrc)) == 0, "the row keeps its SOURCE and AMT");
        knob(kAsTrack, 2); knob(kAsTarget, 5); settle();
        CHECK(mpcq::upAndBack<PercSeq>(q, mxr(0, rTgtStep), [&] { return u.getInt(kAsTarget); }, 1, 10, 4, nullptr, "MATRIX TARGET"), "MATRIX panel: TARGET one step per click, both ways");
        settle();
        CHECK(u.getBool(kLayerOn), "a drum pad has layers");
        CHECK(mpcq::upAndBack<PercSeq>(q, hv, [&] { return u.getInt(kAsLayer); }, 1, 5, 2, nullptr, "MATRIX LAYER"), "MATRIX panel: LAYER one step per click, both ways");
    }
    std::printf(g_fail ? "%d FAILED\n" : "all plugin tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
