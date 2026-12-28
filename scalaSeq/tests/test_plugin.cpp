// Plugin-level tests for scalaSeq 2.0: step entry, knobs, playback to MIDI, the piano roll
// display, the touch gestures (roll, ruler, labels, velocity lane, FREE) and state.
#define SCALASEQ_TEST 1
#define private public   // 3.2.0: the SCALE list tests read the list state
#define SEQBUS_NAME "/blackdingus-seqbus-test-ssq"
#include <thread>
#include "../../common/tests/cv_list_test.h"
#include "../src/ScalaSeq.cpp"
#include "../../common/tests/mpc_qlink.h"
#include "../../common/tests/fake_inserts.h"
#undef private

#include <cstdio>
#include <cstring>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static void waitWorker() { std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
static int prRowIdxT(int r) { return r < 10 ? kPrRow0 + r : kPrRowX0 + (r - 10); }   // 2026-11-28: as prRowIdx

static std::vector<std::array<uint8_t, 3>> takeLog(ScalaSeq& p)
{
    waitWorker();
    std::lock_guard<std::mutex> l(p.testMutex_);
    auto v = p.testLog_;
    p.testLog_.clear();
    return v;
}

// one block; transport playing at ppq (or stopped when ppq < 0)
static thread_local bool g_inProcess = false;   // per thread: the worker's own lookups do not count   // review SS-1: paramBridge name calls made from process() are counted
static void block(ScalaSeq& p, std::vector<mpc::MidiEvent> ev, double ppq = -1, int frames = 64)
{
    static float l[512], r[512];
    float* outs[2] = {l, r};
    mpc::ProcessContext ctx;
    ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = frames; ctx.sampleRate = 48000;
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

// ---- touch helpers: pixels -> the XYPad value (the puck is 2 px: v = (px - 1) / (pad - 2))
static float pv(float px, float pad) { return std::max(0.0f, std::min(1.0f, (px - 1) / (pad - 2))); }
// selection phase (C9): on the roll a press waits 16 ms after the last release, and a drag goes in reports of at most
// 14 px (one finger in the touchProbe 1.2 log: up to 34 px between two reports); a larger jump or a quicker press is a second finger
static void touchAt(ScalaSeq& p, int px, float x, float y)
{
    if (px == kRollTX)
    {
        const float x0 = p.getNormalised(px), y0 = p.getNormalised(px + 1);
        if (x0 == 0 && y0 == 0) for (int k = 0; k < 12; ++k) block(p, {});
        else
        {
            const int n = (int)std::ceil(std::max(std::fabs(x - x0) * kGW, std::fabs(y - y0) * kGH) / 14);
            for (int k = 1; k < n; ++k) { p.set(px, x0 + (x - x0) * k / n); p.set(px + 1, y0 + (y - y0) * k / n); block(p, {}); }
        }
    }
    p.set(px, x); p.set(px + 1, y); block(p, {});
}
static void lift(ScalaSeq& p, int px) { p.set(px, 0); block(p, {}); p.set(px + 1, 0); block(p, {}); }
// the roll: position in steps (view start 0, 16 steps on the page) and row (centre of 12-edo rows)
static float rx(float step) { return pv(step / 16 * kGW, kGW); }
static float ry(int row) { return pv((row + 0.5f) * kGH / 16, kGH); }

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
    std::snprintf(pn, pl, "%s", t == 3 ? "scalaSeq" : "");
    return 0;
}
// 2026-11-29 (API 3): a small registry: a layer family "Layer n Level" (layers 5-8 elsewhere, as on the MPC), Level, CV Out 1
static int procNameCalls = 0;   // review SS-1: name lookups from process() (the audio thread)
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

static Target fixedT(int track, int inst, int id) { Target t; t.mode = 1; t.track = (int8_t)track; t.inst = (int16_t)inst; t.id = (int16_t)id; return t; }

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
    ScalaSeq p;
    p.internalSetSampleRate(48000); p.internalSetBlockSize(64); p.internalResume();
    waitWorker();
    block(p, {});
    takeLog(p);
    CHECK(kNumParams < 2050, "parameter count %d", (int)kNumParams);

    // ---- step entry: pads 1, 3, 5 (Pad 1 Note = 92, so keys 92, 94, 96 = rows 0, 2, 4)
    p.set(kPadNote, 92);
    p.set(kStepEntry, 1);
    block(p, {});
    block(p, {mpc::MidiEvent::noteOn(0, 92, 100), mpc::MidiEvent::noteOff(0, 92)});
    block(p, {mpc::MidiEvent::noteOn(0, 94, 100), mpc::MidiEvent::noteOff(0, 94)});
    block(p, {mpc::MidiEvent::noteOn(0, 96, 100), mpc::MidiEvent::noteOff(0, 96)});
    Sequence& s = p.testModel().seqs[0];
    CHECK(s.count == 3, "3 notes entered: %d", s.count);
    if (s.count == 3)
    {
        CHECK(s.notes[0].st == 0 && s.notes[1].st == 1 && s.notes[2].st == 2, "starts 0 1 2");
        CHECK(s.notes[1].pitch == kCenter + 2 && s.notes[2].pitch == kCenter + 4, "pitches");
    }
    CHECK(std::fabs(p.testCursor() - 3) < 1e-5, "cursor moved to 3: %f", p.testCursor());
    auto log = takeLog(p);
    int previewOn = 0;
    for (auto& m : log) if ((m[0] & 0xF0) == 0x90) previewOn++;
    CHECK(previewOn == 3, "preview notes sounded: %d", previewOn);
    p.set(kStepEntry, 0);
    block(p, {});

    // ---- knobs: Note select 1-64, Degree spread over the scale, Period, Move, Length, Nudge
    auto knob = [&](int prm, float v) { p.set(prm, v); block(p, {}); };
    CHECK(p.testSel() == 2, "the last entered note is selected: %d", p.testSel());
    knob(kNoteSel, 2);
    CHECK(p.testSel() == 1, "Note 2 selected");
    std::string txt; p.formatValue(kNoteSel, 2, txt);
    CHECK(txt == "2/3", "Note text: %s", txt.c_str());
    knob(kNoteSel, 10);
    CHECK(p.testSel() == 2 && (int)std::lround(p.get(kNoteSel)) == 3, "Note select stops at the last note");
    knob(kNoteSel, 2);
    knob(kDeg, 40);                                   // 12-edo: 40 * 12 / 64 = degree 7
    CHECK(s.notes[1].pitch == kCenter + 7, "degree knob: %d", s.notes[1].pitch - kCenter);
    // 2026-11-25: a Q-Link writes 1/128 of the range at a time (measured on the MPC); 16 such writes up
    // (8 knob steps) pass the next degree band (64 / 12 = 5.3 knob steps), so the degree goes up
    {
        const int before = s.notes[1].pitch;
        for (int k = 0; k < 16; ++k) { p.setNormalised(kDeg, std::min(1.0f, p.getNormalised(kDeg) + 1.0f / 128)); block(p, {}); }
        CHECK(s.notes[1].pitch > before, "Degree: small Q-Link writes change the degree: %d -> %d", before - kCenter, s.notes[1].pitch - kCenter);
        for (int k = 0; k < 16; ++k) { p.setNormalised(kDeg, std::max(0.0f, p.getNormalised(kDeg) - 1.0f / 128)); block(p, {}); }
        CHECK(s.notes[1].pitch == before, "Degree: the same writes down come back: %d", s.notes[1].pitch - kCenter);
        knob(kNoteSel, 1); knob(kNoteSel, 2);   // another note and back: the knob goes to the middle of the degree
        CHECK(std::fabs(p.get(kDeg) - std::floor((7 + 0.5f) / 12 * 64)) < 0.5f, "Degree knob at the middle of degree 7 after a note change: %g", p.get(kDeg));
        // a note of the same degree: the knob still goes to the middle
        p.setNormalised(kDeg, (std::floor((7 + 0.5f) / 12 * 64) + 2) / 63.0f); block(p, {});
        CHECK(s.notes[1].pitch == kCenter + 7, "Degree: still degree 7 (%d)", s.notes[1].pitch - kCenter);
        knob(kNoteSel, 1); knob(kNoteSel, 2);
        CHECK(std::fabs(p.get(kDeg) - std::floor((7 + 0.5f) / 12 * 64)) < 0.5f, "Degree knob back at the middle after a note change: %g", p.get(kDeg));
        knob(kDeg, 40);
    }
    knob(kPeriod, 1);
    CHECK(s.notes[1].pitch == kCenter + 19, "period +1: %d", s.notes[1].pitch - kCenter);
    knob(kPeriod, 0);
    knob(kLen, 12);                                   // Snap 1/4: 12 = 3 steps (overlap allowed)
    CHECK(std::fabs(s.notes[1].len - 3) < 1e-5, "length 3: %f", s.notes[1].len);
    knob(kNoteSel, 3);
    knob(kMove, 20);                                  // 20 snap steps = step 5
    CHECK(std::fabs(s.notes[2].st - 5) < 1e-5, "moved to 5: %f", s.notes[2].st);
    knob(kNudge, 6);
    CHECK(std::fabs(s.notes[2].st - (5 + 6 / 96.0f)) < 1e-5, "nudge: %f", s.notes[2].st);
    knob(kNudge, 31);                                 // limited inside half a snap step (1/4: 11/96)
    CHECK(std::fabs(s.notes[2].st - (5 + 11 / 96.0f)) < 1e-5, "nudge limited: %f", s.notes[2].st);
    knob(kNudge, 0);
    knob(kNoteSel, 1);
    p.set(kLane0, 16); block(p, {});                  // chance lane op: P+ sets prob 100 and the default amount
    CHECK(s.notes[0].ch[0].op == 16 && s.notes[0].ch[0].prob == 0.0f && s.notes[0].ch[0].amt == 1, "lane op set, Prob stays 0");
    p.set(kLane0, 0); block(p, {});

    // ---- playback: 120 bpm, 1/16 steps; notes at steps 0 (deg 0), 1 (deg 7, 3 long), 5 (deg 4)
    takeLog(p);
    double ppq = 0;
    std::vector<int> ons;
    for (int b = 0; b < 750; ++b) { block(p, {}, ppq); ppq += 64 * (120.0 / 60.0 / 48000.0); }
    log = takeLog(p);
    for (auto& m : log) if ((m[0] & 0xF0) == 0x90) ons.push_back(m[1]);
    CHECK(ons.size() == 3 && ons[0] == 60 && ons[1] == 67 && ons[2] == 64, "played 60 67 64: %zu", ons.size());
    {
        // 2.2: every note-on comes right after a pitch bend on its channel (a synth that takes all
        // channels has one bend for all of them)
        int withBend = 0, noteOns = 0;
        for (size_t i = 0; i < log.size(); ++i)
            if ((log[i][0] & 0xF0) == 0x90 && log[i][2] > 0)
            {
                ++noteOns;
                if (i > 0 && (log[i - 1][0] & 0xF0) == 0xE0 && (log[i - 1][0] & 0x0F) == (log[i][0] & 0x0F)) ++withBend;
            }
        CHECK(noteOns == 3 && withBend == noteOns, "bend before every note-on: %d of %d", withBend, noteOns);
    }
    block(p, {});
    takeLog(p);

    // ---- delete note 1 with the Delete switch
    knob(kNoteSel, 1);
    p.set(kDelete, 1); block(p, {});
    CHECK(s.count == 2 && s.notes[0].pitch == kCenter + 7, "deleted: %d", s.count);

    // ---- display: note 1 (step 1, 3 steps, degree 7) is drawn exactly
    waitWorker(); block(p, {});
    {
        const int r = 7 - p.testViewLow();
        const float y = ((r + 0.5f) * kGH / 16 - kNoteH / 2) / (kGH - kNoteH);
        CHECK(std::fabs(p.get(kNoteY0) - y) < 1e-3, "note row: %f want %f", p.get(kNoteY0), y);
        // pieces: 3 steps = 165 px = 128 + 32 + 4 + 1, starting at 55 px
        auto left = [&](int k) { return p.get(kPieceX0 + k) * (kOFF + kGW) - kOFF; };
        CHECK(std::fabs(left(7) - 55) < 0.5f && std::fabs(left(5) - 183) < 0.5f && std::fabs(left(2) - 215) < 0.5f && std::fabs(left(0) - 219) < 0.5f,
              "pieces at 55 183 215 219: %f %f %f %f", left(7), left(5), left(2), left(0));
        CHECK(p.get(kPieceX0 + 6) == 0 && p.get(kPieceX0 + 1) == 0, "unused pieces parked off screen");
        CHECK(std::fabs(p.get(kNotchX0) * (kOFF + kGW) - kOFF - 55) < 0.5f, "notch at the start");
        // lines: 17 step lines, Snap 1/4 = 13.75 px apart: 48 snap lines; ruler numbers every step (55 px)
        CHECK(p.get(kStepLine0 + 16) < 1.0f && p.get(kStepLine0 + 17) == 1.0f, "17 step lines");
        CHECK(p.get(kSnapLine0 + 47) < 1.0f && p.get(kSnapLine0 + 48) == 1.0f, "48 snap lines");
        CHECK(p.get(kNumX0 + 0) > 0 && p.get(kNumX0 + 15) > 0 && p.get(kNumX0 + 16) == 0, "numbers 1-16");
    }

    // ---- touch: draw, tap, move, length, double tap, FREE, overlap
    {
        auto idle = [&](int ms) { for (int i = 0; i < ms * 48 / 64 + 2; ++i) block(p, {}); };
        const int base = s.count;
        const int vl = p.testViewLow();
        // draw: press at step 8.1, row 3; drag to 10.1; lift -> start 8, length 2
        touchAt(p, kRollTX, rx(8.1f), ry(3));
        touchAt(p, kRollTX, rx(9.0f), ry(3));
        touchAt(p, kRollTX, rx(10.1f), ry(3));
        lift(p, kRollTX);
        int drawn = -1;
        for (int i = 0; i < s.count; ++i) if (std::fabs(s.notes[i].st - 8) < 1e-5) drawn = i;
        CHECK(s.count == base + 1 && drawn >= 0, "drawn a note at 8");
        if (drawn >= 0) CHECK(std::fabs(s.notes[drawn].len - 2) < 1e-5 && s.notes[drawn].pitch == kCenter + vl + 3, "length 2, row 3: %f", s.notes[drawn].len);
        // draw leftwards: press at 7.9 (snap 8), row 5, drag to 6 -> 6..8
        touchAt(p, kRollTX, rx(7.9f), ry(5));
        touchAt(p, kRollTX, rx(6.0f), ry(5));
        lift(p, kRollTX);
        int left = -1;
        for (int i = 0; i < s.count; ++i) if (std::fabs(s.notes[i].st - 6) < 1e-5) left = i;
        CHECK(left >= 0 && std::fabs(s.notes[left].len - 2) < 1e-5, "drawn leftwards: 6..8");
        // tap empty at 12: Entry Len (1 step)
        idle(400);
        touchAt(p, kRollTX, rx(12.05f), ry(3));
        lift(p, kRollTX);
        int tapped = -1;
        for (int i = 0; i < s.count; ++i) if (std::fabs(s.notes[i].st - 12) < 1e-5) tapped = i;
        CHECK(tapped >= 0 && std::fabs(s.notes[tapped].len - 1) < 1e-5, "tap = Entry Len");
        // move the note at 8 (row 3): press its body at 8.3, drag 1 step right and 2 rows up
        idle(400);
        touchAt(p, kRollTX, rx(8.3f), ry(3));
        touchAt(p, kRollTX, rx(8.8f), ry(4));
        touchAt(p, kRollTX, rx(9.3f), ry(5));
        lift(p, kRollTX);
        int moved = -1;
        for (int i = 0; i < s.count; ++i) if (std::fabs(s.notes[i].st - 9) < 1e-5) moved = i;
        CHECK(moved >= 0 && s.notes[moved].pitch == kCenter + vl + 5, "moved to 9, row 5");
        // length: press the right third (9..11: at 10.8), drag to 12 -> length 3
        idle(400);
        touchAt(p, kRollTX, rx(10.8f), ry(5));
        touchAt(p, kRollTX, rx(11.4f), ry(5));
        touchAt(p, kRollTX, rx(12.0f), ry(5));
        lift(p, kRollTX);
        moved = -1;
        for (int i = 0; i < s.count; ++i) if (std::fabs(s.notes[i].st - 9) < 1e-5) moved = i;
        CHECK(moved >= 0 && std::fabs(s.notes[moved].len - 3) < 1e-5, "length by the right end: %f", moved >= 0 ? s.notes[moved].len : -1);
        // selection phase: a double tap does not delete; ERASE does
        const int before = s.count;
        idle(400);
        touchAt(p, kRollTX, rx(12.3f), ry(3)); lift(p, kRollTX);
        idle(100);
        touchAt(p, kRollTX, rx(12.3f), ry(3)); lift(p, kRollTX);
        CHECK(s.count == before, "a double tap does not delete");
        p.set(kTool, 2); block(p, {});
        touchAt(p, kRollTX, rx(12.3f), ry(3)); lift(p, kRollTX);
        p.set(kTool, 0); block(p, {});
        CHECK(s.count == before - 1, "ERASE deletes: %d", s.count);
        // FREE held (second finger): drawing does not snap
        idle(400);
        touchAt(p, kFreeTX, 0.5f, 0.5f);
        CHECK(p.get(kFreeLit) > 0, "FREE lit");
        touchAt(p, kRollTX, rx(13.5f), ry(8));
        touchAt(p, kRollTX, rx(14.2f), ry(8));
        lift(p, kRollTX);
        lift(p, kFreeTX);
        CHECK(p.get(kFreeLit) == 1.0f, "FREE dark (parked off the right edge)");
        int fr = -1;
        for (int i = 0; i < s.count; ++i) if (s.notes[i].pitch == kCenter + vl + 8) fr = i;
        CHECK(fr >= 0 && std::fabs(s.notes[fr].st - 13.5f) < 0.02f && std::fabs(s.notes[fr].len - 0.7f) < 0.03f,
              "free note at 13.5, 0.7 long: %f %f", fr >= 0 ? s.notes[fr].st : -1, fr >= 0 ? s.notes[fr].len : -1);
    }

    // ---- ruler: drag sideways = scroll, up/down = zoom; labels: drag = rows; velocity lane
    {
        knob(kSteps, 64);
        const float rulH = kRulerPadH;
        touchAt(p, kRulTX, pv(400, kGW), 0.5f);
        touchAt(p, kRulTX, pv(400 - 2 * 55, kGW), 0.5f);   // 2 steps to the left: the view moves right
        lift(p, kRulTX);
        CHECK(p.testViewStart() == 2, "ruler scroll: view start %d", p.testViewStart());
        touchAt(p, kRulTX, pv(3, kGW), 0.5f);
        touchAt(p, kRulTX, pv(3, kGW), 0.5f - 48 / (rulH - 2));   // 48 px down = 4 more steps
        lift(p, kRulTX);
        CHECK(p.getInt(kZoom) == 20, "ruler zoom: %d", p.getInt(kZoom));
        p.set(kZoom, 16); p.set(kViewStart, 1); block(p, {}); block(p, {});
        const int vl = p.testViewLow();
        touchAt(p, kLabTX, 0.5f, 0.5f);
        touchAt(p, kLabTX, 0.5f, 0.5f - 2 * (kGH / 16) / (kGH - 2));   // 2 rows down = 2 rows higher
        lift(p, kLabTX);
        CHECK(p.testViewLow() == vl + 2, "label drag: %d -> %d", vl, p.testViewLow());
        knob(kViewLow, vl);
        // velocity: the bar of the note at step 1 (55 px)
        int n1 = -1;
        for (int i = 0; i < s.count; ++i) if (std::fabs(s.notes[i].st - 1) < 1e-5) n1 = i;
        touchAt(p, kVelTX, pv(57, kGW), pv(30, kVelH));
        touchAt(p, kVelTX, pv(57, kGW), pv(15, kVelH));
        lift(p, kVelTX);
        CHECK(n1 >= 0 && std::fabs(s.notes[n1].v - 15.0f / kVelH) < 0.03f && p.testSel() == n1, "velocity from the lane: %f", n1 >= 0 ? s.notes[n1].v : -1);
        knob(kSteps, 16);
    }

    // ---- rows sized by cents: ji_7 rows follow its intervals
    {
        block(p, {});
        const int ji = scales::find(p.scales_, "ji_7") + 1;   // 3.2.0: the knob is the list entry 1-64
        CHECK(ji >= 2, "ji_7 listed");
        knob(kViewLow, 0);
        p.set(kScale, (float)ji);
        waitWorker(); block(p, {}); waitWorker(); block(p, {});
        const float rp = kGH + kPARKT;
        auto rowFrac = [&](float v, float h) { return (v * (rp - h) + h / 2) / kGH; };
        const float r0 = rowFrac(p.get(kRowLine0), 1), r1 = rowFrac(p.get(kRowLine0 + 1), 1), r2 = rowFrac(p.get(kRowLine0 + 2), 1);
        const double c1 = 1200 * std::log2(10.0 / 9), c2 = 1200 * std::log2(128.0 / 105);
        CHECK(std::fabs((r1 - r0) / (r2 - r1) - c1 / (c2 - c1)) < 3e-2, "ji_7 row heights by cents: %f vs %f", (r1 - r0) / (r2 - r1), c1 / (c2 - c1));
        CHECK(std::fabs(rowFrac(p.get(kPerLine0), 2) - r0) < 3e-3, "period line at degree 0 (the bottom edge clamps by 1 px)");
        CHECK(std::fabs(rowFrac(p.get(kLab0 + 0), 17) - (r0 + r1) / 2) < 1e-3, "label 0 centred on its row");
        p.set(kScale, 1); waitWorker(); block(p, {}); waitWorker(); block(p, {});
    }

    // ---- 3.2.0: the SCALE list (shared folder: tests/Scales via MPC_SCALES_DIR), the knob, the project's scale
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        auto txt = [&](int i) { std::string t; u.formatValue(i, 0.0f, t); return t; };
        CHECK(u.scales_.size() == 4 && u.scales_[0].name == "12-EDO" && u.scales_[0].path.empty() && scales::find(u.scales_, "12-edo") < 0,
              "the built-in 12-EDO first, the folder's 12-edo.scl not listed (%d)", (int)u.scales_.size());
        CHECK(u.getInt(kScale) == 1 && txt(kScName) == "12-EDO" && u.getInt(kScSel0) == 1, "new instance: 12-EDO, row 1 lit");
        u.set(kScale, 30.0f); waitWorker(); block(u, {}); waitWorker();
        CHECK(u.getInt(kScale) == 4 && txt(kScName) == u.scales_[3].name && u.getInt(kScSel0 + 3) == 1, "knob past the end: entry 4 (%d %s)", u.getInt(kScale), txt(kScName).c_str());
        CHECK(txt(kScRow0 + 1) == "22edo", "row 2 text (%s)", txt(kScRow0 + 1).c_str());
        // the panel is open; a tap on row 2 picks 22edo and closes the panel (as any pick in a list)
        u.set(kListOpen, 11); block(u, {}); waitWorker();
        const float y = 1.0f - (56.0f * 1 + 26.0f) / flist::padHeight(kScRows);
        u.set(kScTX, 0.5f); u.set(kScTY, y); waitWorker(); u.set(kScTX, 0.0f); waitWorker(); u.set(kScTY, 0.0f); waitWorker();
        block(u, {}); waitWorker(); block(u, {});
        CHECK(u.getInt(kScale) == 2 && txt(kScName) == "22edo" && u.getInt(kListOpen) == 0, "tap on row 2: 22edo, panel closed (%d %s, open %d)", u.getInt(kScale), txt(kScName).c_str(), u.getInt(kListOpen));
        // a project's scale that is not in the folder: the name and the tuning stay, no row lit
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        bool renamed = false;
        for (size_t i = 0; i + 5 <= st.size(); ++i)
            if (std::memcmp(st.data() + i, "22edo", 5) == 0) { std::memcpy(st.data() + i, "gone1", 5); renamed = true; break; }
        CHECK(renamed, "the scale name is in the state");
        ScalaSeq g;
        g.internalSetSampleRate(48000); g.internalSetBlockSize(64); g.internalResume();
        waitWorker(); block(g, {});
        g.set(kScale, 3.0f); waitWorker(); block(g, {});   // the knob on another existing entry before the load
        g.loadExtraState(st.data(), st.size());
        block(g, {}); waitWorker(); block(g, {}); waitWorker();
        std::string gn; g.formatValue(kScName, 0.0f, gn);
        bool lit = false;
        for (int r = 0; r < kScRows; ++r) lit |= g.getInt(kScSel0 + r) == 1;
        CHECK(gn == "gone1" && g.scLit_ == -1 && !lit, "missing project scale: name kept, no row lit (%s, lit %d)", gn.c_str(), g.scLit_);
        // the same through the host's path (the whole state: parameters, then the extra state; the knob on entry 3)
        {
            std::vector<uint8_t> full = u.internalSaveState();
            for (size_t i = 0; i + 5 <= full.size(); ++i)
                if (std::memcmp(full.data() + i, "22edo", 5) == 0) { std::memcpy(full.data() + i, "gone2", 5); break; }
            ScalaSeq f;
            f.internalSetSampleRate(48000); f.internalSetBlockSize(64); f.internalResume();
            waitWorker(); block(f, {});
            f.set(kScale, 3.0f); waitWorker(); block(f, {});
            f.internalLoadState(full.data(), full.size());
            for (int k = 0; k < 4; ++k) { block(f, {}); waitWorker(); }
            std::string fn; f.formatValue(kScName, 0.0f, fn);
            bool flit = false;
            for (int r = 0; r < kScRows; ++r) flit |= f.getInt(kScSel0 + r) == 1;
            CHECK(fn == "gone2" && !flit, "host load, missing scale: name kept, no row lit (%s, lit %d)", fn.c_str(), (int)flit);
        }
        // the same project with the file there: the knob and the lit row follow it
        std::vector<uint8_t> s2;
        u.saveExtraState(s2);
        ScalaSeq h;
        h.internalSetSampleRate(48000); h.internalSetBlockSize(64); h.internalResume();
        waitWorker(); block(h, {});
        h.loadExtraState(s2.data(), s2.size());
        block(h, {}); waitWorker(); block(h, {}); waitWorker();
        CHECK(h.getInt(kScale) == 2 && h.scLit_ == 1 && h.getInt(kScSel0 + 1) == 1, "project scale 22edo: knob 2, row 2 lit (%d, lit %d)", h.getInt(kScale), h.scLit_);
    }

    // ---- 2.3 chance text, Clear Note, Clear All (arm, confirm within 3 s; or time out)
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[0];
        for (int i = 0; i < 2; ++i) { Note nt; nt.st = (float)i; nt.len = 1; nt.pitch = (int16_t)(kCenter + i); q.insert(nt); }
        q.notes[0].ch[0].op = 22; q.notes[0].ch[0].prob = 0.25f;   // REPEAT 25%
        q.notes[1].ch[1].op = 9;  q.notes[1].ch[1].prob = 0.47f;   // VEL-
        u.set(kNoteSel, 2); block(u, {}); u.set(kNoteSel, 1); block(u, {}); block(u, {});   // a real selection change redraws
        std::string t0, t1; u.formatValue(kChanceText0, 0, t0); u.formatValue(kChanceText0 + 1, 0, t1);
        CHECK(t0 == "1 REPEAT 25% +1" && t1 == "2 -", "chance text with amount: '%s' '%s'", t0.c_str(), t1.c_str());
        u.set(kClearNote, 1); block(u, {}); block(u, {});
        CHECK(q.notes[0].ch[0].op == 0 && q.notes[1].ch[1].op == 9 && u.get(kClearNote) == 0, "Clear Note clears only the selected note");
        q.notes[0].ch[0].op = 22; q.notes[0].ch[0].prob = 0.25f;
        // arm, then let 3 s pass: nothing cleared, switch off again
        u.set(kClearAll, 1); block(u, {});
        for (int i = 0; i < 3100 * 48 / 64; ++i) block(u, {});
        CHECK(q.notes[0].ch[0].op == 22 && q.notes[1].ch[1].op == 9 && u.get(kClearAll) == 0, "Clear All times out without clearing");
        // arm, confirm within 3 s: everything cleared
        u.set(kClearAll, 1); block(u, {});
        for (int i = 0; i < 500 * 48 / 64; ++i) block(u, {});
        u.set(kClearAll, 0); block(u, {});
        CHECK(q.notes[0].ch[0].op == 0 && q.notes[1].ch[1].op == 0, "Clear All after confirm clears every note");
    }

    // ---- 2.3.1: choices read as the MPC shows them; a move stops at the sequence end; the selected
    // note's chance ring is drawn above its highlight
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[0];
        const int vl = u.testViewLow();
        u.set(kSteps, 8); block(u, {});
        u.setNormalised(kEntryLen, 0.6171875f); block(u, {});   // measured on the MPC: shown as "1"
        CHECK(u.testChoice(kEntryLen) == 4, "Entry Len between choices reads as shown: %d", u.testChoice(kEntryLen));
        auto rx8 = [](float step) { return pv(step / 16 * kGW, kGW); };   // 16 steps on the page
        touchAt(u, kRollTX, rx8(2.0f), ry(4)); lift(u, kRollTX);
        CHECK(q.count == 1 && std::fabs(q.notes[0].len - 1.0f) < 1e-5, "tap gives Entry Len 1: %f", q.count ? q.notes[0].len : -1);
        // move it right past the end (8 steps): its end stops at 8
        for (int i = 0; i < 400 * 48 / 64; ++i) block(u, {});
        touchAt(u, kRollTX, rx8(2.3f), ry(4));
        for (float x = 2.3f; x <= 9.5f; x += 0.25f) touchAt(u, kRollTX, rx8(x), ry(4));
        lift(u, kRollTX);
        CHECK(std::fabs(q.notes[0].st + q.notes[0].len - 8.0f) < 1e-4 && std::fabs(q.notes[0].len - 1.0f) < 1e-5,
              "move stops at the sequence end: st %f len %f", q.notes[0].st, q.notes[0].len);
        // a chance op (at 0 %) on the selected note: its ring is drawn above the highlight
        u.set(kLane0, 22); block(u, {}); block(u, {});
        CHECK(q.notes[0].ch[0].op == 30, "Op knob position 22 = DELAY %% (op 30, after DELAY)");
        u.set(kLane0, 23); block(u, {}); block(u, {});
        CHECK(q.notes[0].ch[0].op == 22 && q.notes[0].ch[0].prob == 0.0f, "op set, Prob 0");
        CHECK(u.get(kSelChanceX) > 0 && u.get(kChanceX0) > 0, "selected note's ring shown above the highlight");
        (void)vl;
    }

    // ---- 2.2 snap: a move puts the start on a snap line (Nudge dropped); with hidden snap lines
    // (64 steps on the page, Snap 1/4 = 3.4 px) touch edits snap to whole steps
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[0];
        const int vl = u.testViewLow();
        u.set(kSteps, 16); block(u, {});
        Note nt; nt.st = 4 + 6 / 96.0f; nt.len = 1; nt.pitch = (int16_t)(kCenter + vl + 3); q.insert(nt);
        block(u, {});
        // drag its body 1 step right: start lands on 5.0 (offset dropped)
        touchAt(u, kRollTX, rx(4.4f), ry(3)); touchAt(u, kRollTX, rx(4.9f), ry(3)); touchAt(u, kRollTX, rx(5.4f), ry(3)); lift(u, kRollTX);
        CHECK(std::fabs(q.notes[0].st - 5.0f) < 1e-5, "move lands on the snap line: %f", q.notes[0].st);
        // 64 steps on the page: snap lines hidden, a tap at step 9.3 places at 9 (whole step)
        u.set(kZoom, 64); block(u, {}); block(u, {});
        for (int i = 0; i < 400 * 48 / 64; ++i) block(u, {});
        auto rx64 = [](float step) { return pv(step / 64 * kGW, kGW); };
        touchAt(u, kRollTX, rx64(9.3f), ry(6)); lift(u, kRollTX);
        int t9 = -1; for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == kCenter + vl + 6) t9 = i;
        CHECK(t9 >= 0 && std::fabs(q.notes[t9].st - 9.0f) < 1e-5, "hidden lines: tap snaps to the whole step: %f", t9 >= 0 ? q.notes[t9].st : -1);
    }

    // ---- notes of the same pitch do not overlap (they stop at the neighbour); other pitches may
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker();
        block(u, {});
        Sequence& q = u.testModel().seqs[0];
        const int vl = u.testViewLow();
        Note nt; nt.st = 4; nt.len = 1; nt.pitch = (int16_t)(kCenter + vl + 3); q.insert(nt);
        u.set(kSteps, 16); block(u, {});
        // draw in row 3 from 2 to 6: stops at the note at 4
        touchAt(u, kRollTX, rx(2.05f), ry(3)); touchAt(u, kRollTX, rx(4.0f), ry(3)); touchAt(u, kRollTX, rx(6.0f), ry(3)); lift(u, kRollTX);
        int a = -1; for (int i = 0; i < q.count; ++i) if (std::fabs(q.notes[i].st - 2) < 1e-5) a = i;
        CHECK(a >= 0 && std::fabs(q.notes[a].len - 2) < 1e-5, "drawing stops at the same-pitch note: %f", a >= 0 ? q.notes[a].len : -1);
        // the same drag one row higher (another pitch) may overlap
        touchAt(u, kRollTX, rx(2.05f), ry(4)); touchAt(u, kRollTX, rx(4.0f), ry(4)); touchAt(u, kRollTX, rx(6.0f), ry(4)); lift(u, kRollTX);
        int b = -1; for (int i = 0; i < q.count; ++i) if (std::fabs(q.notes[i].st - 2) < 1e-5 && q.notes[i].pitch == kCenter + vl + 4) b = i;
        CHECK(b >= 0 && std::fabs(q.notes[b].len - 4) < 1e-5, "another pitch overlaps: %f", b >= 0 ? q.notes[b].len : -1);
        // move the note at 2 (row 3) one step right: it would overlap the note at 4 -> it stays
        for (int i = 0; i < 400 * 48 / 64; ++i) block(u, {});
        touchAt(u, kRollTX, rx(2.3f), ry(3)); touchAt(u, kRollTX, rx(2.8f), ry(3)); touchAt(u, kRollTX, rx(3.3f), ry(3)); lift(u, kRollTX);
        a = -1; for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == kCenter + vl + 3 && q.notes[i].st < 3.5f) a = i;
        CHECK(a >= 0 && std::fabs(q.notes[a].st - 2) < 1e-5, "move into a same-pitch note is stopped: %f", a >= 0 ? q.notes[a].st : -1);
        // Length knob: stops at the note at 4 (2 steps = 8 snap steps of 1/4)
        u.set(kLen, 16); block(u, {});
        CHECK(a >= 0 && std::fabs(q.notes[a].len - 2) < 1e-5, "Length knob stops at the neighbour: %f", a >= 0 ? q.notes[a].len : -1);
    }

    // ---- timing: the MPC's song position is rounded to 1/960 quarter in each block. Notes between
    // steps (0.5, 2.25, 3.625) must start at their exact time in every loop, none lost or doubled.
    {
        ScalaSeq t;
        t.internalSetSampleRate(44100); t.internalSetBlockSize(128); t.internalResume();
        waitWorker();
        Sequence& q = t.testModel().seqs[0];
        const float starts[3] = {0.5f, 2.25f, 3.625f};
        for (float st0 : starts) { Note nt; nt.st = st0; nt.len = 0.5f; nt.pitch = kCenter; q.insert(nt); }
        t.set(kSteps, 4); t.set(kRangeEnd, 4);
        static float L[128], R[128]; float* outs[2] = {L, R};
        auto blk = [&](double ppq) {
            mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
            c.transport.valid = c.transport.playing = c.transport.ppqValid = c.transport.tempoValid = true;
            c.transport.bpm = 122.00007; c.transport.ppqPos = ppq; t.process(c); };
        { mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100; t.process(c); }
        waitWorker();
        const double qps = 122.00007 / 60.0 / 44100.0;
        // the note-on samples the plugin computes (audio thread), not the time the MIDI thread sends them
        t.testNoteOns_.clear();
        const uint64_t s0 = t.sampleCount_;   // the sample of song position 0
        double exact = 0;
        for (int b = 0; b < 44100 * 8 / 128; ++b)
        {
            // as measured on the MPC One G2 (122 bpm, 128 frames): the reported position is ahead of
            // the exact one by 0, 0.0004, 0.0007 quarter in turn, so every 3rd block starts 0.0007 back
            static const double ahead[3] = {0.0, 0.0004, 0.0007};
            blk(exact + ahead[b % 3]);
            exact += 128 * qps;
        }
        // 1/16 steps: 4 steps = 1 quarter; in 16 quarters: 16 loops x 3 notes. The engine runs leadN_ ahead and
        // its notes wait leadN_ in the delay line (review PAR-5), so a note-on sample is its song position.
        // The plugin follows the highest reported position (forward only): notes are up to 0.0007 quarter
        // early (measured: 14-15 samples), so the limit is 16 samples, the MPC's own rounding.
        const double stepQ = 0.25;
        const std::vector<uint64_t> ons = t.testNoteOns_;
        int bad = 0;
        for (size_t k = 0; k < ons.size(); ++k)
        {
            const double want = (k / 3) * 4 * stepQ + starts[k % 3] * stepQ;
            const double got = (double)(ons[k] - s0) * qps;
            if (std::fabs(got - want) > 16 * qps) ++bad;
        }
        if (bad) for (size_t k = 0; k < 12 && k < ons.size(); ++k) std::printf("   on %.5f\n", (double)(ons[k] - s0) * qps);
        CHECK(ons.size() >= 45 && ons.size() <= 49 && bad == 0, "MPC song position pattern: %zu notes, %d off time", ons.size(), bad);
    }

    // ---- scheduled MIDI: the sample clock gives even times although blocks come late by 0-10 ms
    {
        rt::SampleClock c;
        uint32_t rnd = 12345;
        const double sr = 44100;
        double worst = 0;
        for (int b = 0; b < 44100 * 60 / 128; ++b)   // one minute of 128-frame blocks
        {
            rnd = rnd * 1664525u + 1013904223u;
            const double late = (rnd >> 8) % 10000 / 1e6;        // 0 .. 10 ms
            const uint64_t smp = (uint64_t)b * 128;
            const double ideal = 5.0 + smp / sr;                 // seconds
            c.update((int64_t)((ideal + late) * 1e9), smp, sr);
            if (b > 100)
            {
                const double err = (c.timeOf(smp + 64) - (int64_t)((ideal + 64 / sr) * 1e9)) / 1e6;   // ms
                worst = std::max(worst, std::fabs(err));
            }
        }
        CHECK(worst < 1.0, "sample clock error with 0-10 ms late blocks: %.3f ms", worst);
    }

    // ---- state round trip (SSQ4); 1.x states are not loaded
    std::vector<uint8_t> st;
    block(p, {});
    p.saveExtraState(st);
    {
        ScalaSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(64);
        q.loadExtraState(st.data(), st.size());
        q.internalResume();
        block(q, {});
        CHECK(q.testModel().seqs[0].count == s.count, "state restored: %d", q.testModel().seqs[0].count);
        std::string x;   // 12d: the selection is not loaded; the note controls show "-"
        q.formatValue(kLen, q.get(kLen), x);
        CHECK(q.testSel() == -1 && x == "-", "after load: nothing selected, Length shows '-' (%d %s)", q.testSel(), x.c_str());
    }
    {
        std::vector<uint8_t> old = st;
        old[3] = '3';
        ScalaSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(64);
        q.loadExtraState(old.data(), old.size());
        q.internalResume();
        block(q, {});
        CHECK(q.testModel().seqs[0].count == 0, "a 1.x state is not loaded");
    }

    // ---- 2.5: sequence notes 60-91 select sequences 1-32; Pad 1 Note skips 45-91
    {
        ScalaSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(64); q.internalResume();
        block(q, {});
        auto pad = [&](float v) { q.set(kPadNote, v); block(q, {}); return (int)std::lround(q.get(kPadNote)); };
        CHECK(pad(50) == 92, "Pad 1 Note up into 45-91 jumps to 92");
        CHECK(pad(80) == 44, "Pad 1 Note down into 45-91 jumps to 44");
        CHECK(pad(30) == 30 && pad(100) == 100, "Pad 1 Note outside 45-91 is kept");
        pad(37);
        takeLog(q);
        // stopped: the note selects the sequence (screen and knob); no sound, no step entry
        q.set(kStepEntry, 1); block(q, {});
        block(q, {mpc::MidiEvent::noteOn(0, 62, 100), mpc::MidiEvent::noteOff(0, 62)});
        CHECK(q.testEdSeq() == 2 && q.testEngSeq() == 2 && (int)std::lround(q.get(kSequence)) == 3, "note 62 selects sequence 3 while stopped");
        CHECK(q.testModel().seqs[2].count == 0 && q.testModel().seqs[0].count == 0, "a sequence note does not enter a note");
        int on = 0; for (auto& m : takeLog(q)) if ((m[0] & 0xF0) == 0x90) ++on;
        CHECK(on == 0, "a sequence note does not sound: %d", on);
        block(q, {mpc::MidiEvent::noteOn(0, 91, 100)});
        CHECK(q.testEdSeq() == 31, "note 91 selects sequence 32");
        block(q, {mpc::MidiEvent::noteOn(0, 59, 100), mpc::MidiEvent::noteOff(0, 59), mpc::MidiEvent::noteOn(0, 92, 100), mpc::MidiEvent::noteOff(0, 92)});
        CHECK(q.testEdSeq() == 31, "notes 59 and 92 do not select a sequence");
        q.set(kStepEntry, 0); block(q, {});
        // sequence 2: Range Start 3 (odd step, with swing 60 %); sequence 1: default
        block(q, {mpc::MidiEvent::noteOn(0, 61, 100)});
        q.set(kSwing, 60); q.set(kRangeStart, 4); block(q, {});
        CHECK(q.testModel().seqs[1].rStart == 3, "range start of sequence 2: %d", q.testModel().seqs[1].rStart);
        block(q, {mpc::MidiEvent::noteOn(0, 60, 100)});
        // playing (120 bpm, 1/16 = 6000 samples): sequence 1 from the song grid; at ppq 1.3 (in a
        // block, offset 17) note 61: sequence 2 starts at step 3 at that sample
        const double spq = 120.0 / 60.0 / 48000.0;   // quarters per sample
        double ppq = 0; int64_t smp0 = -1, noteSmp = -1;
        q.testSteps_.clear();
        for (int b = 0; b < 600; ++b)
        {
            std::vector<mpc::MidiEvent> ev;
            const double next = ppq + 64 * spq;
            if (ppq <= 1.3 && next > 1.3)
            {
                const int off = (int)std::ceil((1.3 - ppq) / spq);
                ev.push_back(mpc::MidiEvent::noteOn(0, 61, 100, off));
                noteSmp = off;   // relative; made absolute below
            }
            if (b == 0) smp0 = -2;
            block(q, ev, ppq);
            if (noteSmp >= 0 && noteSmp < 64 && ev.size()) noteSmp += (int64_t)b * 64 + 1000000000;   // mark
            ppq = next;
        }
        noteSmp -= 1000000000;
        (void)smp0;
        // the first recorded step change belongs to the first played block
        const int64_t base = q.testSteps_.empty() ? 0 : q.testSteps_[0].sample;
        bool sawSeq1 = false, ok = false;
        int64_t at = -1; int stepAt = -1;
        for (auto& t : q.testSteps_)
        {
            if (t.seq == 0) sawSeq1 = true;
            if (t.seq == 1 && at < 0) { at = t.sample - base; stepAt = t.step; }
        }
        ok = at == noteSmp && stepAt == 3;
        CHECK(sawSeq1, "sequence 1 played before the note");
        CHECK(ok, "sequence 2 starts at the note's sample (%lld, want %lld) at step 3 (%d)", (long long)at, (long long)noteSmp, stepAt);
        // after the note the steps follow from the note time: step 4 after one swung step (60 %: 1.2 x 6000)
        int64_t s4 = -1;
        for (auto& t : q.testSteps_) if (t.seq == 1 && t.step == 4 && s4 < 0) s4 = t.sample - base;
        CHECK(s4 >= 0 && std::llabs(s4 - (noteSmp + 4800)) <= 1, "step 4 comes 0.8 step later (odd step with swing 60 %%): %lld", (long long)(s4 - noteSmp));
        // a jump (locate to ppq 8 = song step 32) goes back to the song grid: the sequence starts
        // at Range Start (step 3) at once, and step 4 follows on the song grid (pair 0-1 with swing
        // 60 %: 1.2 steps = 7200 samples)
        q.testSteps_.clear();
        ppq = 8.0;
        for (int b = 0; b < 200; ++b) { block(q, {}, ppq); ppq += 64 * spq; }
        CHECK(q.testSteps_.size() >= 2 && q.testSteps_[0].step == 3 && q.testSteps_[1].step == 4
              && std::llabs(q.testSteps_[1].sample - q.testSteps_[0].sample - 7200) <= 1,
              "after a locate: step 3, then step 4 on the song grid (%lld)",
              q.testSteps_.size() >= 2 ? (long long)(q.testSteps_[1].sample - q.testSteps_[0].sample) : -1LL);
    }
    // ---- seqSwitch: a bus command switches as a sequence note does; the notes still work
    {
        shm_unlink(SEQBUS_NAME);
        ScalaSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(64); q.internalResume();
        seqbus::Bus* b = nullptr;
        for (int i = 0; i < 100 && !b; ++i) { waitWorker(); b = seqbus::open(); }
        bool joined = false;
        for (int i = 0; i < 50 && !joined; ++i) { block(q, {}); waitWorker(); joined = seqbus::count(b, seqbus::nowNs(), 1000000000LL) == 1; }
        CHECK(joined, "seqSwitch: the seq takes a slot and is counted");
        seqbus::Cmd c; c.writer = 7;
        c.kind = seqbus::kNow; c.seq = 5; seqbus::post(b, c);
        block(q, {});
        CHECK(q.testEdSeq() == 5 && q.testEngSeq() == 5 && (int)std::lround(q.get(kSequence)) == 6, "seqSwitch NOW while stopped selects sequence 6");
        block(q, {mpc::MidiEvent::noteOn(0, 63, 100)});
        CHECK(q.testEdSeq() == 3, "a sequence note still selects a sequence after a seqSwitch command");
        block(q, {mpc::MidiEvent::noteOn(0, 60, 100)});
        // playing from ppq 0; AT ppq 2: sequence 2 starts at its Range Start at sample 48000 (2 quarters at 120 bpm)
        c.kind = seqbus::kAt; c.seq = 1; c.ppq = 2.0; seqbus::post(b, c);
        const double spq = 120.0 / 60.0 / 48000.0;
        q.testSteps_.clear();
        double ppq = 0;
        for (int i = 0; i < 1000; ++i) { block(q, {}, ppq); ppq += 64 * spq; }
        const int64_t base = q.testSteps_.empty() ? 0 : q.testSteps_[0].sample;
        int64_t at = -1; int stepAt = -1;
        for (auto& t : q.testSteps_) if (t.seq == 1 && at < 0) { at = t.sample - base; stepAt = t.step; }
        CHECK(at == 48000 && stepAt == 0, "seqSwitch AT ppq 2: sequence 2 starts at sample 48000 (%lld) at step 1 (%d)", (long long)at, stepAt + 1);
        CHECK((int)std::lround(q.get(kSequence)) == 2, "the Sequence knob shows 2");
        seqbus::unmap(b);
    }
    // ---- BITS page (user 2026-12-15): bar-line switch from a bit button / the Bit knob, the display, PASTE / CLEAR
    {
        shm_unlink(SEQBUS_NAME);
        ScalaSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(64); q.internalResume();
        seqbus::Bus* b = nullptr;
        for (int i = 0; i < 100 && !b; ++i) { waitWorker(); b = seqbus::open(); }
        bool joined = false;
        for (int i = 0; i < 50 && !joined; ++i) { block(q, {}); waitWorker(); joined = seqbus::count(b, seqbus::nowNs(), 1000000000LL) == 1; }
        const double spq = 120.0 / 60.0 / 48000.0;
        double ppq = 0;
        auto playTo = [&](double end) { while (ppq < end - 1e-9) { block(q, {}, ppq); ppq += 64 * spq; } };
        auto stopQ = [&]() { block(q, {}); block(q, {}); ppq = 0; };
        auto pick = [&](int n) { q.set(kBitPick, (float)n); };
        auto firstOf = [&](int seq) { for (auto& t : q.testSteps_) if (t.seq == seq) return t; return ScalaSeq::TestStep{-1, -1, -1}; };
        { Sequence& s1 = q.testModel().seqs[1]; s1.rStart = 2; Sequence& s0 = q.testModel().seqs[0]; s0.steps = 6; s0.rEnd = 5; q.internalResume(); }   // bit 1 loops 1.5 quarters: its loop end is not a bar line
        // a bit button while playing: edited at once; plays from the next bar line (ppq 4) at its Range Start
        q.testSteps_.clear();
        playTo(1.0);
        pick(2);
        playTo(1.5);
        CHECK(q.getInt(kSequence) == 2, "BITS: the Bit knob shows the tapped bit (%d)", q.getInt(kSequence));
        CHECK(q.testEdSeq() == 1 && q.testEngSeq() == 0 && q.getInt(kBitCur) == 0 && q.getInt(kBitWait) == 2 && q.getInt(kBitPick) == 0,
              "BITS: a bit button edits bit 2 at once; bit 1 amber, bit 2 blue: %d %d %d", q.testEdSeq(), q.getInt(kBitCur), q.getInt(kBitWait));
        playTo(4.5);
        {
            const int64_t base = q.testSteps_.empty() ? 0 : q.testSteps_[0].sample;
            const ScalaSeq::TestStep t = firstOf(1);
            CHECK(t.sample - base == 96000 && t.step == 2 && q.getInt(kBitCur) == 1 && q.getInt(kBitWait) == 0,
                  "BITS: bit 2 starts at the bar line (sample %lld) at its Range Start (step %d)", (long long)(t.sample - base), t.step + 1);
        }
        stopQ();
        // the Bit knob: the same (was: at the loop end)
        { Sequence& s1 = q.testModel().seqs[1]; s1.steps = 6; s1.rEnd = 5; q.internalResume(); }   // bit 2 loops 1.5 quarters
        q.testSteps_.clear();
        playTo(1.0);
        q.set(kSequence, 1);
        playTo(4.5);
        {
            const int64_t base = q.testSteps_.empty() ? 0 : q.testSteps_[0].sample;
            const ScalaSeq::TestStep t = firstOf(0);
            CHECK(t.sample - base == 96000, "the Bit knob: bit 1 starts at the bar line (sample %lld)", (long long)(t.sample - base));
        }
        stopQ();
        pick(1); block(q, {}); block(q, {});
        CHECK(q.testEdSeq() == 0 && q.testEngSeq() == 0 && q.getInt(kBitCur) == 0 && q.getInt(kBitWait) == 0, "BITS: stopped, a bit button switches at once");
        // a seqSwitch command that waits for its time shows blue
        seqbus::Cmd c; c.writer = 7; c.kind = seqbus::kAt; c.seq = 2; c.ppq = 4.0; seqbus::post(b, c);
        playTo(1.0);
        CHECK(q.getInt(kBitWait) == 3 && q.getInt(kBitCur) == 0, "BITS: a seqSwitch command that waits: bit 3 blue: %d", q.getInt(kBitWait));
        playTo(4.2);
        CHECK(q.testEngSeq() == 2 && q.getInt(kBitCur) == 2 && q.getInt(kBitWait) == 0, "BITS: the seqSwitch command at its time: bit 3 amber");
        stopQ();
        pick(1); block(q, {}); block(q, {});
        // PASTE mode while playing: the tapped bit gets the copy, no switch, nothing waits
        { Sequence& s0 = q.testModel().seqs[0]; s0.count = 1; s0.notes[0] = Note(); s0.notes[0].st = 1; s0.steps = 4; s0.rEnd = 3; q.internalResume(); }
        q.set(kSeqCopy, 1); block(q, {}); block(q, {});
        { Sequence& s0 = q.testModel().seqs[0]; s0.steps = 16; s0.rEnd = 15; q.internalResume(); }
        q.set(kSeqPaste, 1); block(q, {});
        playTo(1.0);
        pick(2);
        playTo(4.5);
        CHECK(q.testEngSeq() == 0 && q.testEdSeq() == 0 && q.getInt(kBitWait) == 0 && q.testModel().seqs[1].count == 1 && q.testModel().seqs[1].steps == 4,
              "PASTE mode: bit 2 has the copy of bit 1, no switch");
        stopQ();
        // PASTE mode: the playing bit gets the copy (4 steps) and plays it at once
        q.testSteps_.clear();
        playTo(1.0);
        pick(1);
        const size_t n0 = q.testSteps_.size();
        // review PAR-5: output computed before the paste is still played for the lead (3 ms), then the copy
        const int64_t tPick = (int64_t)q.testSampleNow() + q.testLeadN();
        playTo(3.9);
        int maxStep = -1;
        for (size_t i = n0; i < q.testSteps_.size(); ++i) if (q.testSteps_[i].sample >= tPick) maxStep = std::max(maxStep, q.testSteps_[i].step);
        CHECK(q.testEngSeq() == 0 && maxStep >= 0 && maxStep <= 3, "PASTE mode: the playing bit plays the copy (4 steps) at once: max step %d", maxStep + 1);
        stopQ();
        // PASTE mode on the playing bit while another bit waits: the playing bit changes at once, bit 2 still waits
        { Sequence& s0 = q.testModel().seqs[0]; s0.steps = 16; s0.rEnd = 15; q.internalResume(); }
        q.set(kSeqPaste, 0); block(q, {});
        playTo(1.0);
        pick(2);
        playTo(1.25);
        q.set(kSeqPaste, 1);
        playTo(1.5);
        pick(1);
        const size_t n1 = q.testSteps_.size();
        playTo(3.9);
        int maxStep1 = -1;
        for (size_t i = n1; i < q.testSteps_.size(); ++i) if (q.testSteps_[i].seq == 0) maxStep1 = std::max(maxStep1, q.testSteps_[i].step);
        CHECK(q.testEngSeq() == 0 && q.testEdSeq() == 1 && q.getInt(kBitWait) == 2 && maxStep1 >= 0 && maxStep1 <= 3,
              "PASTE mode on the amber bit while bit 2 waits: bit 1 plays the copy at once (max step %d), bit 2 still waits", maxStep1 + 1);
        playTo(4.5);
        CHECK(q.testEngSeq() == 1, "then bit 2 starts at the bar line");
        stopQ();
        q.set(kSeqPaste, 0); block(q, {}); pick(1); block(q, {}); block(q, {}); q.set(kSeqPaste, 1); block(q, {});
        // CLEAR mode: switches PASTE mode off; the tapped bit becomes a new one, no switch
        q.set(kSeqClear, 1); block(q, {}); block(q, {});
        CHECK(q.getBool(kSeqClear) && !q.getBool(kSeqPaste), "CLEAR mode on switches PASTE mode off");
        pick(2); block(q, {}); block(q, {});
        CHECK(q.testModel().seqs[1].count == 0 && q.testModel().seqs[1].steps == 16 && q.testEdSeq() == 0, "CLEAR mode: bit 2 is new, no switch");
        q.set(kSeqPaste, 1); block(q, {}); block(q, {});
        CHECK(q.getBool(kSeqPaste) && !q.getBool(kSeqClear), "PASTE mode on switches CLEAR mode off");
        {   // paste / clear feedback (user 2026-12-16): the tapped tile flashes for 1 s (Bit Flash: bit / bit + 32)
            const auto ms = [&](int n) { for (int i = 0; i < n * 48 / 64 + 1; ++i) block(q, {}); };   // the plugin's clock is audio time
            const bool modeP = q.getBool(kSeqPaste);
            q.set(kSeqPaste, 0); block(q, {}); q.set(kSeqClear, 0); block(q, {});
            ms(1200);   // an earlier tap's flash is over
            CHECK(q.getInt(kBitFlash) == 0, "flash: none before the test (%d)", q.getInt(kBitFlash));
            { std::lock_guard<std::mutex> l(g_clipMutex); g_clipHas = false; }   // an empty clipboard
            q.set(kSeqPaste, 1); block(q, {});
            q.set(kBitPick, 8); block(q, {}); block(q, {});
            CHECK(q.getInt(kBitFlash) == 0, "flash: a PASTE with an empty clipboard does not flash (%d)", q.getInt(kBitFlash));
            q.set(kSeqCopy, 1); block(q, {}); block(q, {});
            q.set(kBitPick, 8); block(q, {}); block(q, {});
            CHECK(q.getInt(kBitFlash) == 8, "flash: PASTE into bit 8 flashes lime (8): %d", q.getInt(kBitFlash));
            ms(700); block(q, {});
            CHECK(q.getInt(kBitFlash) == 8, "flash: still on after 0.7 s");
            ms(500); block(q, {});
            CHECK(q.getInt(kBitFlash) == 0, "flash: off after 1 s (%d)", q.getInt(kBitFlash));
            q.set(kSeqClear, 1); block(q, {});
            q.set(kBitPick, 9); block(q, {}); block(q, {});
            CHECK(q.getInt(kBitFlash) == 9 + kSeqs, "flash: CLEAR of bit 9 flashes red (41): %d", q.getInt(kBitFlash));
            q.set(kSeqClear, 0); block(q, {}); ms(1200); block(q, {});
            CHECK(q.getInt(kBitFlash) == 0, "flash: the red flash is off after 1 s");
            q.set(kBitFlash, 7); block(q, {});   // as a project saved during a flash brings it back
            ms(500); block(q, {});
            CHECK(q.getInt(kBitFlash) == 7, "flash: a flash from a project stays on at first");
            ms(700); block(q, {});
            CHECK(q.getInt(kBitFlash) == 0, "flash: ... and goes off 1 s after it was first seen");
            q.set(kSeqPaste, modeP ? 1 : 0); block(q, {}); block(q, {});
        }
        // the modes come back as saved after a project load
        const std::vector<uint8_t> st = q.internalSaveState();
        q.set(kSeqPaste, 0); block(q, {});
        q.internalLoadState(st.data(), st.size());
        block(q, {}); block(q, {});
        CHECK(q.getBool(kSeqPaste) && !q.getBool(kSeqClear), "after a load PASTE mode is on again, as saved");
        seqbus::unmap(b);
    }
    // ---- 2.5: an older project with Pad 1 Note in 45-91 moves it to 92
    {
        ScalaSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(64);
        q.set(kPadNote, 60);
        q.internalResume();
        block(q, {});
        CHECK((int)std::lround(q.get(kPadNote)) == 92, "old Pad 1 Note 60 moves to 92: %d", (int)std::lround(q.get(kPadNote)));
    }

    // ---- 2.7: < > step buttons (Note, Move, Length)
    {
        ScalaSeq q;
        q.internalSetSampleRate(48000); q.internalSetBlockSize(64); q.internalResume();
        waitWorker(); block(q, {});
        q.set(kPadNote, 92); q.set(kStepEntry, 1); block(q, {});
        for (int k : {92, 94, 96}) block(q, {mpc::MidiEvent::noteOn(0, k, 100), mpc::MidiEvent::noteOff(0, k)});
        q.set(kStepEntry, 0); block(q, {});
        auto press = [&](int b) { q.set(b, 1); block(q, {}); block(q, {}); };
        for (int i = 0; i < 5; ++i) press(kNoteNext);
        CHECK(q.testSel() == 2 && (int)std::lround(q.get(kNoteSel)) == 3, "Note > stops at the last note: %d", q.testSel());
        CHECK(q.get(kNoteNext) == 0, "the > button is set back to off");
        for (int i = 0; i < 5; ++i) press(kNotePrev);
        CHECK(q.testSel() == 0, "Note < stops at the first note: %d", q.testSel());
        const int steps = q.testModel().seqs[0].steps;
        for (int i = 0; i < 300; ++i) press(kMoveNext);
        const Note& m = q.testModel().seqs[0].notes[q.testSel()];
        CHECK(std::fabs(m.st + m.len - steps) < 1e-4, "Move > stops at the sequence end: %f + %f of %d", m.st, m.len, steps);
        press(kLenNext);
        CHECK(std::fabs(q.testModel().seqs[0].notes[q.testSel()].len - m.len) < 1e-4, "Len > stops at the sequence end");
        press(kLenPrev);
    }

    // ---- review PS-18 / PAR-9: impossible values in a chunk come back clamped (range, swing, targets)
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume(); waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[2];
        q.steps = 16; q.rStart = 200; q.rEnd = -5; q.swing = std::nanf("");
        q.lockTgt[1] = fixedT(-3, 999, 10);
        q.mx.t[4] = fixedT(-3, 999, 11); q.mx.t[5].mode = 7;
        u.testSaveAll(); block(u, {});
        std::vector<uint8_t> out;
        u.saveExtraState(out);
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume(); waitWorker();
        w.loadExtraState(out.data(), out.size());
        w.internalResume(); block(w, {});
        const Sequence& r = w.testModel().seqs[2];
        CHECK(r.rStart == 15 && r.rEnd == 15 && r.swing == 50.0f, "PS-18: range and swing clamped (%d %d %f)", r.rStart, r.rEnd, r.swing);
        CHECK(r.lockTgt[1].track == 0 && r.lockTgt[1].inst == 257 && r.mx.t[4].track == 0 && r.mx.t[4].inst == 257 && r.mx.t[5].mode == 0,
              "PAR-9: targets cleaned (%d %d | %d %d | %d)", r.lockTgt[1].track, r.lockTgt[1].inst, r.mx.t[4].track, r.mx.t[4].inst, r.mx.t[5].mode);
    }
    // ---- 2.8: CC lanes, locks, ratio rate, SSQ5 state
    {
        auto fresh = [](ScalaSeq& u) { u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume(); waitWorker(); block(u, {}); };
        auto playQ = [](ScalaSeq& u, double a, double b) { const double d = 64 * 120.0 / 60 / 48000; for (double q = a; q < b; q += d) block(u, {}, q); };
        auto stopU = [](ScalaSeq& u) { block(u, {}); block(u, {}); };
        {
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 0;
            ParamLane& L = q.lane[3];
            L.tgt = fixedT(2, 256, 4096 + 9); L.steps = 4; L.rest = 333; L.val[0] = 100; L.val[1] = 100; L.val[2] = 500; L.val[3] = 500;
            u.internalResume(); block(u, {}); u.testParams_.clear();
            playQ(u, 0, 0.99);
            stopU(u);
            std::vector<int> v;
            for (auto& e : u.testParams_) if (e.id == 4096 + 9 && e.track == 2 && e.inst == 256) v.push_back(e.val);
            CHECK(v.size() == 3 && v[0] == 100 && v[1] == 500 && v[2] == 333, "lane 4: 100, 500, then Rest 333 at stop (%zu values)", v.size());
            int cc = 0;
            for (auto& m : takeLog(u)) if ((m[0] & 0xF0) == 0xB0 && m[1] != 123) ++cc;
            CHECK(cc == 0, "no CC output (%d)", cc);
        }
        {
            // review PAR-6 (user 2026-12-19, as percSeq): more notes in view than can be drawn: "more" in the ruler
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            auto fill = [&](int n) { q.count = n; for (int k = 0; k < n; ++k) { q.notes[k] = Note(); q.notes[k].st = k * 0.25f; q.notes[k].len = 0.2f; } u.internalResume(); block(u, {}); block(u, {}); };
            auto kept = [&]() { std::string s; u.formatValue(kKeptText, u.get(kKeptText), s); return s; };
            fill(32);
            CHECK(kept().empty(), "PAR-6: 32 notes: all drawn, no text ('%s')", kept().c_str());
            fill(33);
            CHECK(kept() == "more", "PAR-6: 33 notes in view: 'more' ('%s')", kept().c_str());
        }
        {
            // review PAR-5 (user 2026-12-19, as percSeq): a note's lock goes out the lead (3 ms) before the note; the note
            // stays on its step (1/16 = 6000 samples at 120 bpm, 48 kHz: step 3 at sample 12001 after the start, as the
            // engine gave it before the run-ahead: the boundary falls on a block edge)
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 1; q.notes[0] = Note(); q.notes[0].st = 2; q.notes[0].len = 0.5f; q.notes[0].lock[0] = 900;
            q.lockTgt[0] = fixedT(1, 3, 513);
            u.internalResume(); block(u, {}); u.testParams_.clear(); u.testNoteOns_.clear();
            const uint64_t s0 = u.testSampleNow();
            playQ(u, 0, 0.9);
            stopU(u);
            uint64_t lockAt = 0;
            for (auto& e : u.testParams_) if (e.id == 513 && e.val == 900) { lockAt = e.at; break; }
            const uint64_t onAt = u.testNoteOns_.empty() ? 0 : u.testNoteOns_[0];
            CHECK(lockAt > 0 && onAt > 0 && (int64_t)(onAt - s0) == 12001 && (int64_t)(onAt - lockAt) == u.testLeadN(),
                  "PAR-5: note at %lld (want 12001), lock %lld samples before (want %d)", (long long)(onAt - s0), (long long)(onAt - lockAt), u.testLeadN());
        }
        {
            // review SS-7: lane steps at their exact samples, also after a Rate change while playing (1/16 = 6000
            // samples at 120 bpm, 48 kHz; at sample 11520 1/32 = 3000: step 4 at once, then step 1 at 0.5)
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 0;
            ParamLane& L = q.lane[1];
            L.tgt = fixedT(2, 256, 4096 + 7); L.steps = 4; L.rate = 2; L.val[0] = 100; L.val[1] = 200; L.val[2] = 300; L.val[3] = 400;
            u.internalResume(); block(u, {}); u.testParams_.clear();
            const double d = 64 * 120.0 / 60 / 48000;
            for (int b = 0; b * 64 < 24000; ++b) { if (b == 180) L.rate = 0; block(u, {}, b * d); }
            stopU(u);
            std::vector<std::pair<int, long>> v;
            uint64_t t0 = 0;
            for (auto& e : u.testParams_) if (e.id == 4096 + 7) { if (v.empty()) t0 = e.at; v.push_back({e.val, (long)(e.at - t0)}); }
            const std::vector<std::pair<int, long>> want = {{100, 0}, {200, 6000}, {400, 11520}, {100, 12000}, {200, 15000}, {300, 18000}, {400, 21000}};
            bool ok = v.size() >= want.size();
            for (size_t k = 0; ok && k < want.size(); ++k) ok = v[k] == want[k];
            std::string got;
            for (auto& x : v) got += std::to_string(x.first) + "@" + std::to_string(x.second) + " ";
            CHECK(ok, "SS-7: lane steps at their samples, Rate change while playing (%s)", got.c_str());
        }
        {
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 1; q.notes[0] = Note(); q.notes[0].st = 0; q.notes[0].len = 0.5f; q.notes[0].lock[0] = 900; q.notes[0].lock[7] = 7;
            q.lockTgt[0] = fixedT(1, 3, 513); q.lockTgt[7] = fixedT(1, 257, 1110);
            u.internalResume(); block(u, {}); u.testParams_.clear();
            playQ(u, 0, 0.2);
            stopU(u);
            bool l1 = false, l8 = false;
            for (auto& e : u.testParams_) { if (e.id == 513 && e.inst == 3 && e.val == 900) l1 = true; if (e.id == 1110 && e.inst == 257 && e.val == 7) l8 = true; }
            CHECK(l1 && l8, "locks 1 and 8 set their targets (%d %d)", l1, l8);
        }
        {   // 2026-11-28 (user): PARAM sets its target to Amount (Rest after a note without it); P MAX to 1000 (0 after)
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 2;
            q.notes[0] = Note(); q.notes[0].st = 0; q.notes[0].len = 0.5f;
            q.notes[0].ch[0].op = 31; q.notes[0].ch[0].amt = 100; q.notes[0].ch[0].prob = 1.0f;
            q.notes[0].ch[1].op = 32; q.notes[0].ch[1].prob = 1.0f;
            q.notes[1] = Note(); q.notes[1].st = 1; q.notes[1].len = 0.5f;
            q.parTgt = fixedT(1, 3, 514); q.maxTgt = fixedT(1, 3, 530); q.parRest = 10;
            u.internalResume(); block(u, {}); u.testParams_.clear();
            playQ(u, 0, 0.45);
            std::vector<int> pv, mv;
            for (auto& e : u.testParams_) { if (e.id == 514) pv.push_back(e.val); if (e.id == 530) mv.push_back(e.val); }
            CHECK(pv.size() >= 2 && pv[0] == 787 && pv[1] == 79, "PARAM: Amount 100 -> 787, then Rest 10 -> 79 (%zu)", pv.size());
            CHECK(mv.size() >= 2 && mv[0] == 1000 && mv[1] == 0, "P MAX: 1000, then 0 after a note without it (%zu)", mv.size());
        }
        {
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.steps = 4; q.rStart = 0; q.rEnd = 3; q.count = 4;
            for (int i = 0; i < 4; ++i) { q.notes[i] = Note(); q.notes[i].st = (float)i; q.notes[i].len = 0.5f; }
            q.mode = 1; q.ratio = 11;   // x2
            u.internalResume(); block(u, {}); takeLog(u);
            playQ(u, 0, 0.98);
            stopU(u);
            int ons = 0;
            for (auto& m : takeLog(u)) if ((m[0] & 0xF0) == 0x90 && m[2] > 0) ++ons;
            CHECK(ons == 8, "ratio 2: 8 notes in one quarter: %d", ons);
        }
        {
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[3];
            q.mode = 1; q.ratio = 8; q.fine = -2; q.lockTgt[5] = fixedT(4, 256, 4100);
            q.lane[2].tgt = fixedT(1, 0, 514); q.lane[2].steps = 9; q.lane[2].val[8] = 999; q.lane[2].rest = 1;
            q.count = 1; q.notes[0] = Note(); q.notes[0].lock[6] = 444;
            q.parTgt = fixedT(2, 256, 4101); q.maxTgt = fixedT(1, 3, 530); q.parRest = 99;   // 2026-11-28: SSQ7
            u.testSaveAll(); block(u, {});
            std::vector<uint8_t> out;
            u.saveExtraState(out);
            CHECK(out.size() > 4 && out[3] == '7', "state format SSQ7");
            ScalaSeq w; fresh(w);
            w.loadExtraState(out.data(), out.size());
            w.internalResume(); block(w, {});
            const Sequence& r = w.testModel().seqs[3];
            CHECK(r.mode == 1 && r.ratio == 8 && r.fine == -2 && r.lockTgt[5].on() && r.lockTgt[5].track == 4 && r.lockTgt[5].id == 4100
                  && r.lane[2].tgt.id == 514 && r.lane[2].steps == 9 && r.lane[2].val[8] == 999 && r.lane[2].rest == 1
                  && r.count == 1 && r.notes[0].lock[6] == 444 && r.notes[0].lock[0] == -1, "state: direct-params data");
            CHECK(r.parTgt.track == 2 && r.parTgt.id == 4101 && r.maxTgt.inst == 3 && r.maxTgt.id == 530 && r.parRest == 99, "state: PARAM / P MAX targets and Rest");
        }
    }

    // ---- COPY of the edited sequence; PASTE / CLEAR modes + a bit button (user 2026-12-15), clipboard shared by instances
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        { Sequence& q0 = u.testModel().seqs[0]; q0.count = 1; q0.notes[0] = Note(); q0.notes[0].st = 2; q0.lane[0].tgt = fixedT(1, 0, 40); q0.mode = 1; u.internalResume(); }
        block(u, {});
        auto tap = [&](ScalaSeq& x, int i) { x.set(i, 1 - x.get(i)); block(x, {}); block(x, {}); };
        u.set(kSequence, 1); block(u, {}); block(u, {});
        tap(u, kSeqCopy);
        CHECK(u.get(kSeqCopy) == 0, "COPY is set back to off");
        u.set(kSequence, 3); block(u, {}); block(u, {});
        auto pick = [&](ScalaSeq& x, int n) { x.set(kBitPick, (float)n); block(x, {}); block(x, {}); };
        tap(u, kSeqPaste);
        CHECK(u.testModel().seqs[2].count == 0 && u.getBool(kSeqPaste), "PASTE: a touch only switches PASTE mode on");
        pick(u, 3);
        CHECK(u.testModel().seqs[2].count == 1 && u.testModel().seqs[2].lane[0].tgt.id == 40 && u.testModel().seqs[2].mode == 1,
              "PASTE: the sequence with all its data");
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        waitWorker(); block(w, {});
        w.set(kSequence, 5); block(w, {}); block(w, {});
        tap(w, kSeqPaste); pick(w, 5);
        CHECK(w.testModel().seqs[4].count == 1 && w.testModel().seqs[4].lane[0].tgt.id == 40, "PASTE in another instance");
        u.set(kSeqPaste, 0); block(u, {}); block(u, {});
        pick(u, 3);   // no mode: edits bit 3
        tap(u, kSeqCopy); tap(u, kSeqPaste); pick(u, 4); u.set(kSeqPaste, 0); block(u, {}); block(u, {});
        CHECK(u.testModel().seqs[3].count == 1, "PASTE into bit 4 (setup for CLEAR)");
        tap(u, kSeqClear); pick(u, 4);
        CHECK(u.testModel().seqs[3].count == 0 && u.testModel().seqs[2].count == 1, "CLEAR mode: bit 4 is new, bit 3 is kept");
        pick(u, 3);
        CHECK(u.testModel().seqs[2].count == 0 && !u.testModel().seqs[2].lane[0].tgt.on() && u.testModel().seqs[2].mode == 0
              && u.testModel().seqs[0].count == 1, "CLEAR: only the edited sequence, back to a new one");
    }


    // ---- user 2026-12-16: LAYER lists (API 6 param_flags), the PARAM search, TRACK 4 rows
    {
        ScalaSeq u;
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
        const Sequence& q = u.testModel().seqs[0];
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
        CHECK(q.lockTgt[0].on() && q.lockTgt[0].inst == 5 && q.lockTgt[0].id == 3002 && txt == "2 drum A06: Layer 2 Play Offset",
              "a Layer 2 pick: the layer-2 id (%d, %s)", q.lockTgt[0].id, txt.c_str());
        knob(kAsLayer, 9); settle();
        CHECK(q.lockTgt[0].id == (3001 | 0x4000) && rowTxt(2) == "Play Offset" && u.get(kPrSel0 + 2) == 1, "LAYER All Layers: the slot moves, its row amber (%d)", q.lockTgt[0].id);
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
        // a PARAM touch before the worker rebuilt the list for a new browse picks nothing (bug found 2026-12-16)
        knob(kAsSlot, 5);   // Lock 2, empty
        touchList(kLtTX, kTrRowsShown, 2 * 56 + 20); settle();   // track 3 (plugin): its list is built
        u.set(kAsTrack, 2); block(u, {});   // drum track; the list is still the plugin's
        u.set(kLpTX, 0.5f); u.set(kLpTX + 1, vOf(56 + 20, kPrRowsV)); block(u, {});
        u.set(kLpTX, 0); block(u, {}); u.set(kLpTX + 1, 0); block(u, {});
        CHECK(!q.lockTgt[1].on(), "a touch on a list built for the last browse picks nothing (%d %d %d)", q.lockTgt[1].track, q.lockTgt[1].inst, q.lockTgt[1].id);
        settle();
        // opening a panel starts with an empty search (user 2026-12-16)
        knob(kSrOpen, 1); typeKey('T'); settle();
        knob(kLockAs0 + 2, 1); settle();
        u.formatValue(kSrText, 0, txt);
        CHECK(u.get(kAsOpen) == 1 && txt.empty() && u.get(kSrOpen) == 0 && rowTxt(1) == "Tuning" && rowTxt(2) == "Filter Cutoff", "a panel opens with an empty search (Pad list, unfiltered) (%s; open %g, kbd %g, rows %s / %s, layer %g)", txt.c_str(), u.get(kAsOpen), u.get(kSrOpen), rowTxt(1).c_str(), rowTxt(2).c_str(), u.get(kAsLayer));
        knob(kAsOpen, 0);
        // after a load (reset() on the next block, as the framework does) the keyboard is closed with no text
        knob(kSrOpen, 1); typeKey('L'); knob(kKbdDig, 1);
        {
            const std::vector<uint8_t> st = u.internalSaveState();
            ScalaSeq v;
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

    // ---- direct-params: ASSIGN (fake paramBridge): knobs, LEARN, Off
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.testSetPb(&fakepb::api);
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        // 2026-11-28 round 3 (user): only a touch selects; TRACK browses, PARAM assigns, [none] clears
        block(u, {});
        CHECK((int)std::lround(u.get(kAsSlot)) == 12 && u.get(kAsOpen) == 0, "the CHANCE ASSIGN sub-page starts on PARAM, the panel closed");
        std::string txt;
        knob(kAsPopulate, 1);
        for (int k = 0; k < 40; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); u.formatValue(kAsTrack, 2, txt); if (txt == "2 drum") break; }
        CHECK(txt == "2 drum", "POPULATE fetches the track texts (%s)", txt.c_str());
        u.formatValue(kAsTrack, 3, txt);
        CHECK(txt == "3 scalaSeq", "a plugin track shows number + name (%s)", txt.c_str());
        auto vOf = [](float yTop, int rows) { const float ph = rows * 56.0f - 4 + 16; return (ph - yTop - 1) / (ph - 2); };
        auto touchList = [&](int px, int rows, float yA, float yB)
        {
            u.set(px, 0.5f); u.set(px + 1, vOf(yA, rows)); block(u, {});
            if (yB != yA) { u.set(px + 1, vOf(yB, rows)); block(u, {}); }
            u.set(px, 0); block(u, {}); u.set(px + 1, 0); block(u, {}); block(u, {});
        };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        auto rowTxt = [&](int r) { std::string t; u.formatValue(prRowIdxT(r), 0, t); return t; };
        const Sequence& q = u.testModel().seqs[0];
        knob(kAsSlot, 11);    // Lock 8
        knob(kAsTarget, 5);   // A06
        touchList(kLtTX, kTrRowsShown, 56 + 20, 56 + 20);   // track 2 (drum)
        settle();
        CHECK((int)std::lround(u.get(kAsTrack)) == 2 && !q.lockTgt[7].on(), "a TRACK touch only browses");
        CHECK(rowTxt(0) == "[none]" && rowTxt(1) == "Tuning" && rowTxt(3) == "Level", "PARAM: [none] on top, then the pad parameters");
        touchList(kLpTX, kPrRowsV, 2 * 56 + 20, 2 * 56 + 30);   // Filter Cutoff
        settle();
        CHECK(q.lockTgt[7].mode == 1 && q.lockTgt[7].track == 2 && q.lockTgt[7].inst == 5 && q.lockTgt[7].id == 514 && (int)std::lround(u.get(kAsMode)) == 1,
              "a PARAM touch assigns (Mode Off -> Fixed)");
        block(u, {});
        u.formatValue(kLockName0 + 7, 0, txt);
        CHECK(u.get(kLockOn0 + 7) == 1 && txt == "2 drum A06: Filter Cutoff", "an assigned lock: amber ASSIGN and its name (%s)", txt.c_str());
        CHECK(u.get(kPrSel0 + 2) == 1 && u.get(kPrSel0) == 0 && u.get(kTrSel0 + 1) == 1, "the assigned parameter and the track are amber");
        touchList(kLtTX, kTrRowsShown, 2 * 56 + 20, 2 * 56 + 20);   // track 3 (plugin)
        settle();
        CHECK((int)std::lround(u.get(kAsTarget)) == 129 && q.lockTgt[7].on() && u.get(kPrSel0) == 1, "browsing a plugin track: Target Plug, the slot kept, [none] amber");
        CHECK(u.get(kTgtOn) == 0, "user 2026-11-29: a plugin track hides Target (Target On %f)", u.get(kTgtOn));
        knob(kAsTarget, 5); settle();
        CHECK((int)std::lround(u.get(kAsTarget)) == 129 && u.get(kTgtOn) == 0, "on a plugin track a Target turn goes back to Plug (%f)", u.get(kAsTarget));
        touchList(kLtTX, kTrRowsShown, 56 + 20, 56 + 20);
        settle();
        CHECK((int)std::lround(u.get(kAsTarget)) == 5 && u.get(kPrSel0 + 2) == 1, "back on the drum track: the last pad target, the parameter amber again");
        CHECK(u.get(kTgtOn) == 1, "a drum track shows Target again");
        touchList(kLpTX, kPrRowsV, 20, 20);   // [none]
        settle();
        CHECK(!q.lockTgt[7].on() && (int)std::lround(u.get(kAsMode)) == 0, "[none] clears the slot");
        block(u, {});
        u.formatValue(kLockName0 + 7, 0, txt);
        CHECK(u.get(kLockOn0 + 7) == 0 && txt == "-", "a cleared lock: grey ASSIGN, name \"-\" (%s)", txt.c_str());
        knob(kAsMode, 1);
        CHECK(!q.lockTgt[7].on(), "Mode Fixed on an empty slot assigns nothing");
        knob(kAsSlot, 2); knob(kAsLearn, 1);
        for (int k = 0; k < 40 && !q.lane[2].tgt.on(); ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
        CHECK(q.lane[2].tgt.track == 2 && q.lane[2].tgt.inst == 5 && q.lane[2].tgt.id == 514, "LEARN: lane 3 gets the moved parameter, not our own echo");
        block(u, {});
        CHECK(u.get(kLaneMark0 + 2) == 1 && u.get(kLaneMark0 + 3) == 0, "an assigned lane: its pad mark");
        knob(kAsMode, 0);
        CHECK(!q.lane[2].tgt.on(), "Mode Off clears the slot");
        {   // keygroup LEARN; TARGET = KG n and LAYER = the layer (user 2026-12-16; was the layer Target of 2026-11-29)
            std::string nt;
            fakepb::learnT = 4; fakepb::learnI = 0; fakepb::learnId = 1047;   // track 4 keygroup, KG 1, Layer 2 Level
            knob(kAsSlot, 1); knob(kLaneSel, 2);
            knob(kAsLearn, 1);
            for (int k = 0; k < 40 && !q.lane[1].tgt.on(); ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
            settle();
            CHECK(q.lane[1].tgt.mode == 1 && q.lane[1].tgt.track == 4 && q.lane[1].tgt.inst == 0 && q.lane[1].tgt.id == 1047,
                  "keygroup LEARN: lane 2 = track 4, KG 1, Layer 2 Level (%d %d %d)", q.lane[1].tgt.track, q.lane[1].tgt.inst, q.lane[1].tgt.id);
            std::string lt;
            u.formatValue(kAsTarget, u.get(kAsTarget), nt);
            u.formatValue(kAsLayer, u.get(kAsLayer), lt);
            CHECK((int)std::lround(u.get(kAsTarget)) == 0 && nt == "KG 1" && (int)std::lround(u.get(kAsLayer)) == 2 && lt == "Layer 2"
                  && u.get(kTgtOn) == 1 && u.get(kLayerOn) == 1, "TARGET shows KG 1, LAYER Layer 2 (%s, %s)", nt.c_str(), lt.c_str());
            u.formatValue(kLaneName, 0, nt);
            CHECK(nt == "4 keygroup KG 1: Layer 2 Level", "the lane's target name (%s)", nt.c_str());
            u.formatValue(kAsText, 0, nt);
            CHECK(nt == "4 keygroup KG 1: Layer 2 Level", "user 2026-11-29: the status line shows the same name (%s)", nt.c_str());
            settle();
            CHECK(rowTxt(0) == "[none]" && rowTxt(1) == "Level" && rowTxt(2) == "Play Offset" && u.get(kPrSel0 + 1) == 1,
                  "keygroup PARAM: the Layer 2 list, the assigned parameter amber (%s / %s)", rowTxt(1).c_str(), rowTxt(2).c_str());
            knob(kAsLayer, 9); settle();
            u.formatValue(kLaneName, 0, nt);
            CHECK(q.lane[1].tgt.id == (1039 | 0x4000) && nt == "4 keygroup KG 1: All Layers Level", "LAYER All Layers moves the slot (%d, %s)", q.lane[1].tgt.id, nt.c_str());
            fakepb::setLog.clear();
            u.testPbSend(4, 0, q.lane[1].tgt.id, 500);
            bool eight = fakepb::setLog.size() == 8;
            for (auto& e : fakepb::setLog) eight = eight && e[0] == 4 && e[1] == 0;
            CHECK(eight && fakepb::setLog[0][2] == 1039 && fakepb::setLog[4][2] == 2001 && fakepb::setLog[7][2] == 2004,
                  "All Layers writes the 8 layers' Level (%zu sets)", fakepb::setLog.size());
            knob(kAsLayer, 0); settle();
            u.formatValue(kAsLayer, u.get(kAsLayer), lt);
            CHECK(q.lane[1].tgt.id == (1039 | 0x4000) && lt == "Keygroup" && rowTxt(1) == "Tuning",
                  "LAYER 0: the slot stays on its layer parameter, the list shows the keygroup's own (%d, %s, %s)", q.lane[1].tgt.id, lt.c_str(), rowTxt(1).c_str());
            knob(kAsLayer, 5); settle();
            CHECK(q.lane[1].tgt.id == 2001, "Layer 5 = the family's layer-5 id (%d)", q.lane[1].tgt.id);
            // a keygroup parameter that is not a layer parameter: LAYER does not move it
            fakepb::learnT = 4; fakepb::learnI = 2; fakepb::learnId = 518;   // KG 3 Level
            knob(kAsLearn, 1);
            for (int k = 0; k < 40 && q.lane[1].tgt.id != 518; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
            settle();
            knob(kAsLayer, 7); settle();
            u.formatValue(kLaneName, 0, nt);
            u.formatValue(kAsTarget, u.get(kAsTarget), lt);
            CHECK(q.lane[1].tgt.id == 518 && nt == "4 keygroup KG 3: Level" && lt == "KG 3", "non-layer: LAYER does not move it (%d, %s, %s)", q.lane[1].tgt.id, nt.c_str(), lt.c_str());
            // CV: always program-level, Target hidden
            fakepb::learnT = 5; fakepb::learnI = 257; fakepb::learnId = 1417;
            knob(kAsLearn, 1);
            for (int k = 0; k < 40 && q.lane[1].tgt.id != 1417; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
            settle();
            u.formatValue(kLaneName, 0, nt);
            CHECK(q.lane[1].tgt.track == 5 && q.lane[1].tgt.inst == 257 && u.get(kTgtOn) == 0 && (int)std::lround(u.get(kAsTarget)) == 128 && nt == "5 cv Prog: CV Out 1",
                  "CV LEARN: Prog, Target hidden (%s)", nt.c_str());
            CHECK(u.get(kLayerOn) == 0, "a CV track hides LAYER");
            settle();
            CHECK(rowTxt(0) == "[none]" && rowTxt(1) == "CV Out 1" && rowTxt(2) == "CV Out 5" && rowTxt(3) == "CV Out 2" && u.get(kPrSel0 + 1) == 1 && u.get(kPrSel0) == 0, "CV PARAM: [none], then the outputs by socket, the learned one amber (%s)", rowTxt(1).c_str());
            knob(kAsTrack, 4); settle();
            CHECK(rowTxt(0) == "[none]" && u.get(kPrSel0) == 1 && (int)std::lround(u.get(kAsTarget)) == 128 && u.get(kLayerOn) == 0,
                  "a keygroup track at Prog (from the CV slot): [none] amber, LAYER hidden (%s)", rowTxt(0).c_str());
            knob(kLaneSel, 0); knob(kAsSlot, 2);
        }
        // a plugin without names: 256 entries after [none]
        knob(kAsTrack, 1); knob(kAsTarget, 129);
        settle();
        touchList(kLpTX, kPrRowsV, 400, 400 - 3.5f * 56);
        CHECK(rowTxt(0) == "2", "a drag scrolls whole rows and picks nothing (%s)", rowTxt(0).c_str());
        touchList(kLpTX, kPrRowsV, 100, 530);
        CHECK(rowTxt(0) == "[none]", "the list stops at the first entry (%s)", rowTxt(0).c_str());
        u.set(kPrQS, 0.5f + 1.0f / 128); block(u, {}); block(u, {});
        u.formatValue(kPrQS, 0, txt);
        CHECK(rowTxt(0) == "0" && txt == "2 / 257", "a Q-Link step scrolls one row and selects nothing (%s)", txt.c_str());
        for (int k = 0; k < 40; ++k) touchList(kLpTX, kPrRowsV, 500, 0);
        CHECK(rowTxt(kPrRowsV - 1) == "255", "the list stops at the last entry (%s)", rowTxt(kPrRowsV - 1).c_str());
        // the panel and the sub-page ops
        knob(kLockAs0 + 4, 1);
        u.formatValue(kAsTitle, 0, txt);
        CHECK((int)std::lround(u.get(kAsSlot)) == 8 && u.get(kAsOpen) == 1 && txt == "MOD 9 TARGET", "LOCK ASSIGN 5 opens the panel of MATRIX row 9 = Lock 5 (%s)", txt.c_str());
        u.formatValue(kAsHint, 0, txt);
        CHECK(txt == "Q-Link 15: scroll, Q-Link 14: page, Q-Link 11: Target, Q-Link 12: Layer", "the LOCK panel hint (%s)", txt.c_str());
        knob(kAsOpen, 0);
        CHECK((int)std::lround(u.get(kAsSlot)) == 12, "closing the panel: the sub-page edits PARAM again");
        knob(kLaneSel, 3); knob(kLaneAs, 1);
        u.formatValue(kAsTitle, 0, txt);
        CHECK((int)std::lround(u.get(kAsSlot)) == 2 && u.get(kAsOpen) == 1 && txt == "MOD 3 TARGET", "LANE ASSIGN opens the panel of MATRIX row 3 = L3 (%s)", txt.c_str());
        u.formatValue(kAsHint, 0, txt);
        CHECK(txt == "Q-Link 14: scroll, Q-Link 13: page, Q-Link 3: Target, Q-Link 6: Layer", "the LANE panel hint (%s)", txt.c_str());
        knob(kAsOpen, 0);
        u.formatValue(kAsHint, 0, txt);
        CHECK(txt == "Q-Link 5: TRACK, Q-Link 9: PARAM, Q-Link 10: PAGE, Q-Link 7: Layer", "the sub-page hint (%s)", txt.c_str());
        knob(kAsOp, 1);
        CHECK((int)std::lround(u.get(kAsSlot)) == 13, "the P MAX pad: the sub-page edits P MAX");
        knob(kParRest, 20);
        CHECK(q.parRest == 20, "Param Rest sets the sequence's rest (%d)", q.parRest);
        u.testSetPb(nullptr);
    }

    // ---- 2026-11-24: LANE drawing knobs (CC lane: step and value; VEL: note and VEL) and the cursor marker
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[0];
        q.count = 2; q.notes[0] = Note(); q.notes[0].st = 0; q.notes[1] = Note(); q.notes[1].st = 2; q.notes[1].v = 0.5f;
        q.lane[0].steps = 8; q.lane[0].val[3] = 20;
        u.internalResume(); block(u, {});
        u.set(kLaneSel, 1); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 1, "CC lane: Lane Step starts at step 1 (%f)", u.get(kLnStep));
        u.set(kLnStep, 4); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnValue)) == 20, "Lane Step 4 shows the value of step 4 (%f)", u.get(kLnValue));
        u.set(kLnNext, 1); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 5 && u.get(kLnNext) == 0, "> moves Lane Step to 5 and goes off (%f)", u.get(kLnStep));
        u.set(kLnPrev, 1); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 4, "< moves Lane Step back to 4 (%f)", u.get(kLnStep));
        CHECK(u.get(kLnCurX) > 0, "the cursor marker shows (%f)", u.get(kLnCurX));
        u.set(kLnValue, 99); block(u, {}); block(u, {});
        CHECK(q.lane[0].val[3] == 99, "Lane Value sets the value at the cursor (%d)", q.lane[0].val[3]);
        u.set(kLnStep, 20); block(u, {}); block(u, {});
        CHECK((int)std::lround(u.get(kLnStep)) == 8, "Lane Step stops at the lane's Steps (%f)", u.get(kLnStep));
        {   // 2026-11-29: drawing a parameter lane by finger keeps the 0..1000 value (was cut to 8 bits); 8 steps on view
            const float oldZoom = u.get(kZoom);
            u.set(kZoom, 8); block(u, {}); block(u, {});   // 8 steps on view
            auto lx = [&](int step) { return (((step + 0.5f) / 8.0f * kGW) * kLK - 1.0f) / (kLW - 2.0f); };
            auto ly = [&](float v) { return (v * kVelH - 1.0f) / (kVelH - 2.0f); };
            u.set(kVelTX, lx(5)); u.set(kVelTX + 1, ly(1.0f)); block(u, {}); block(u, {});
            u.set(kVelTX, lx(6)); u.set(kVelTX + 1, ly(0.5f)); block(u, {}); block(u, {});
            u.set(kVelTX, 0); block(u, {}); u.set(kVelTX + 1, 0); block(u, {}); block(u, {});
            CHECK(q.lane[0].val[5] >= 990 && std::abs((int)q.lane[0].val[6] - 500) <= 4,
                  "lane drawn by finger: top %d (want 1000), middle %d (want 500)", q.lane[0].val[5], q.lane[0].val[6]);
            u.set(kZoom, oldZoom); block(u, {}); block(u, {});
        }
        u.set(kLaneSel, 0); block(u, {}); block(u, {});
        CHECK(u.get(kLnCurX) == 0, "no cursor marker on the VEL lane (%f)", u.get(kLnCurX));
        u.set(kLnStep, 2); block(u, {}); block(u, {});
        CHECK(u.testSel() == 1, "VEL lane: Lane Step selects note 2 (%d)", u.testSel());
        CHECK((int)std::lround(u.get(kLnValue)) == 500, "VEL lane: Lane Value shows VEL 50 %% as 500 (%f)", u.get(kLnValue));
        u.set(kLnValue, 1000); block(u, {}); block(u, {});
        CHECK(std::fabs(q.notes[1].v - 1.0f) < 1e-4f, "VEL lane: Lane Value 1000 sets VEL 100 %% (%f)", q.notes[1].v);
    }

    // ---- 2026-11-25: the selected note's ratchet hits (DUTY widths, brightness steps by VEL x FADE)
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[0];
        q.count = 1; q.notes[0] = Note(); q.notes[0].st = 0; q.notes[0].len = 4; q.notes[0].r = 4; q.notes[0].d = 0.5f;
        q.notes[0].v = 1.0f; q.notes[0].fd = 0;
        u.internalResume(); block(u, {});
        u.set(kNoteNext, 1); block(u, {}); block(u, {});   // 12d: nothing selected: > selects the first note
        auto shownAt = [&](int lv, int k) {
            bool any = false;
            for (int pc = 0; pc < hitPieces(k); ++pc) any = any || u.get(kHitX0 + lv * kHitSet + hitOffset(k) + pc) > 0;
            return any;
        };
        bool ok = true;
        for (int k = 0; k < 8; ++k)
            for (int lv = 0; lv < kHitLevels; ++lv) ok = ok && shownAt(lv, k) == (k < 4 && lv == 3);
        CHECK(ok, "RATCH 4, VEL 100 %%: 4 hits at the brightest step, nothing else");
        const float stepPx = kGW / 16;   // Steps/Page 16
        const float left1 = u.get(kHitX0 + 3 * kHitSet + hitOffset(1) + 4) * (kOFF + kGW) - kOFF;   // the 16 px piece of hit 2
        CHECK(std::fabs(left1 - std::round(stepPx)) < 1.0f, "hit 2 starts at step 2 (%f, want %f)", left1, stepPx);
        CHECK(u.get(kHitX0 + 3 * kHitSet + hitOffset(1) + 5) == 0, "hit 2 is half a step wide (DUTY 0.5): no 32 px piece");
        q.notes[0].fd = 50; u.set(kRatch, 4); u.set(kFade, 50); block(u, {}); block(u, {});
        CHECK(shownAt(3, 0) && shownAt(0, 3) && !shownAt(3, 3), "FADE +50: hit 1 brightest, hit 4 at the dimmest step");
        u.set(kRatch, 1); block(u, {}); block(u, {});
        CHECK(shownAt(3, 0) && !shownAt(3, 1), "RATCH 1: one hit over the whole note, brightness by VEL");
    }

    // ---- 2026-11-22: a Range End at the last step follows Steps; one inside stays
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[0];
        u.set(kSteps, 16); block(u, {});
        CHECK(q.rEnd == 15, "Range End at 16: %d", q.rEnd + 1);
        u.set(kSteps, 1); block(u, {});
        CHECK(q.rEnd == 0, "Steps 1 clips Range End: %d", q.rEnd + 1);
        u.set(kSteps, 16); block(u, {});
        CHECK(q.rEnd == 15, "Range End follows Steps back to 16: %d", q.rEnd + 1);
        u.set(kRangeEnd, 8); block(u, {});
        u.set(kSteps, 32); block(u, {});
        CHECK(q.rEnd == 7, "Range End inside the steps stays at 8: %d", q.rEnd + 1);
        u.set(kSteps, 4); block(u, {});
        CHECK(q.rEnd == 3, "Steps below Range End clips it: %d", q.rEnd + 1);
    }
    // ---- 2026-11-22: notes outside Steps are kept (not deleted); a cut note gets its full length back
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        Sequence& q = u.testModel().seqs[0];
        auto nearf = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
        auto add = [&](float st, float len, int pitch) { Note n; n.st = st; n.len = len; n.pitch = (int16_t)pitch; q.insert(n); };
        auto setup = [&]() { q.count = 0; q.kept = 0; add(0, 1, 60); add(3, 4, 61); add(3, 1, 62); add(10, 1, 60); };
        auto steps = [&](int n) { u.set(kSteps, (float)n); block(u, {}); };
        setup(); steps(16);
        steps(4);
        CHECK(q.count == 3 && q.keptOutside() == 1, "Steps 4: 3 shown, 1 kept: %d %d", q.count, q.keptOutside());
        steps(1);
        CHECK(q.count == 1 && q.keptOutside() == 3, "Steps 1: 1 shown, 3 kept: %d %d", q.count, q.keptOutside());
        steps(16);
        int i61 = -1;
        for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == 61) i61 = i;
        CHECK(q.count == 4 && i61 >= 0 && nearf(q.notes[i61].len, 4) && q.kept == 0, "Steps back to 16: all 4 notes, the cut one at full length");
        steps(4);
        for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == 61) q.notes[i].v = 0.5f;   // edit the cut note
        steps(16);
        for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == 61) CHECK(nearf(q.notes[i].len, 1), "an edit of a cut note: it stays cut");
        // save / load while Steps is short keeps them
        setup(); steps(16); steps(2);
        u.testSaveAll(); block(u, {});
        std::vector<uint8_t> out;
        u.saveExtraState(out);
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.loadExtraState(out.data(), out.size()); w.internalResume(); block(w, {});
        const Sequence& l = w.testModel().seqs[0];
        CHECK(l.steps == 2 && l.count == 1 && l.keptOutside() == 3, "load with Steps 2: 1 shown, 3 kept: %d %d", l.count, l.keptOutside());
        w.set(kSteps, 2); block(w, {});   // the host restores the Steps parameter with the project
        w.set(kSteps, 16); block(w, {});
        CHECK(l.count == 4, "after the load, Steps 16 brings them back: %d", l.count);
    }
    // ---- 2026-11-25: a note edit changes the display parameters of one drawing slot only (stable slots):
    // a new note before 15 others, and its delete, take few reports (before: every later note moved slot)
    {
        ScalaSeq v;
        v.internalSetSampleRate(48000); v.internalSetBlockSize(64); v.internalResume();
        v.testHoldNotify.store(true);
        waitWorker();
        block(v, {});
        Sequence& q = v.testModel().seqs[0];
        const int vl = v.testViewLow();
        for (int k = 0; k < 15; ++k) { Note n; n.st = 1.0f + k; n.len = 0.5f; n.pitch = (int16_t)(kCenter + vl + 2 + (k % 8)); q.insert(n); }
        v.internalResume();
        for (int i = 0; i < 4; ++i) block(v, {});
        v.testTakePending();
        touchAt(v, kRollTX, rx(0.2f), ry(12)); lift(v, kRollTX); block(v, {});
        const int nNew = v.testTakePending();
        CHECK(q.count == 16, "slots: a new note at step 0: %d notes", q.count);
        v.set(kTool, 2); block(v, {}); v.testTakePending();   // selection phase: ERASE deletes (no double tap)
        touchAt(v, kRollTX, rx(0.2f), ry(12)); lift(v, kRollTX); block(v, {});
        const int nDel = v.testTakePending();
        v.set(kTool, 0); block(v, {});
        CHECK(q.count == 15, "slots: ERASE deletes it: %d notes", q.count);
        CHECK(nNew <= 60 && nDel <= 60, "slots: few display reports: new note %d, delete %d", nNew, nDel);
    }
    // ---- 2026-11-26 (user): SEQ header COPY / PASTE of a note
    {
        ScalaSeq c;
        c.internalSetSampleRate(48000); c.internalSetBlockSize(64); c.internalResume();
        waitWorker(); block(c, {});
        auto press = [&](int i) { c.set(i, 1 - c.get(i)); block(c, {}); block(c, {}); };
        press(kNotePaste);
        CHECK(!c.getBool(kNotePaste), "PASTE with nothing copied does nothing");
        Sequence& q = c.testModel().seqs[0];
        const int vl = c.testViewLow();
        Note n; n.st = 1 + 6 / 96.0f; n.len = 2; n.pitch = (int16_t)(kCenter + vl + 2); n.v = 0.4f; n.r = 3; n.fd = 10; n.d = 0.3f; n.gl = 0.5f;
        n.ch[0].op = 1; n.ch[0].prob = 0.5f; n.lock[1] = 66;
        q.insert(n);
        c.internalResume(); block(c, {});
        c.set(kNoteNext, 1); block(c, {}); block(c, {});   // 12d: nothing selected: > selects the first note
        CHECK(c.testSel() == 0, "the note is selected");
        press(kNoteCopy);
        CHECK(c.getBool(kNoteCopy), "COPY lights");
        for (int i = 0; i < 160 * 48 / 64; ++i) block(c, {});
        CHECK(!c.getBool(kNoteCopy), "COPY goes off after 150 ms");
        press(kNotePaste); press(kNotePaste);
        CHECK(!c.getBool(kNotePaste), "a second press disarms PASTE");
        press(kNotePaste);
        touchAt(c, kRollTX, rx(6.02f), ry(5)); lift(c, kRollTX); block(c, {});
        int k = -1;
        for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == kCenter + vl + 5) k = i;
        CHECK(q.count == 2 && k >= 0, "PASTE: a note at row 5 (%d)", q.count);
        if (k >= 0)
        {
            const Note& m = q.notes[k];
            CHECK(std::fabs(m.st - (6 + 6 / 96.0f)) < 1e-4 && std::fabs(m.len - 2) < 1e-4, "PASTE: on the Snap line + Nudge, length 2: %f %f", m.st, m.len);
            CHECK(std::fabs(m.v - 0.4f) < 1e-6 && m.r == 3 && m.fd == 10 && std::fabs(m.d - 0.3f) < 1e-6 && std::fabs(m.gl - 0.5f) < 1e-6
                  && m.ch[0].op == 1 && m.lock[1] == 66, "PASTE: all attributes");
            CHECK(c.testSel() == k && !c.getBool(kNotePaste), "PASTE: the new note selected, PASTE off");
        }
        press(kNotePaste);
        touchAt(c, kRollTX, rx(7.0f), ry(5)); lift(c, kRollTX); block(c, {});
        CHECK(q.count == 2 && c.getBool(kNotePaste), "PASTE on a note of that pitch: nothing, still armed");
        touchAt(c, kRollTX, rx(5.02f), ry(5)); lift(c, kRollTX); block(c, {});
        bool shortOne = false;
        for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == kCenter + vl + 5 && std::fabs(q.notes[i].st - (5 + 6 / 96.0f)) < 1e-4 && std::fabs(q.notes[i].len - 1) < 1e-4) shortOne = true;
        CHECK(q.count == 3 && shortOne, "PASTE: shortened to the room before the next note (%d)", q.count);
    }
    // ---- selection phase (user 2026-12-05): tools, selection, box, group edits, DEL / DUP / ALL / UNDO / PASTE, C9
    {
        ScalaSeq e;
        e.internalSetSampleRate(48000); e.internalSetBlockSize(64); e.internalResume(); block(e, {});
        Sequence& q = e.testModel().seqs[0];
        q = Sequence(); e.internalResume(); block(e, {});
        const int vl = e.testViewLow();
        const float vlParam = e.get(kViewLow);
        auto P = [&](int row) { return kCenter + vl + row; };   // the pitch of row r (12-EDO: equal rows)
        auto at = [&](float st, int row) { for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == P(row) && std::fabs(q.notes[i].st - st) < 1e-4) return i; return -1; };
        auto add = [&](float st, int row, float len = 0.5f) { Note n; n.st = st; n.len = len; n.pitch = (int16_t)P(row); q.insert(n); };
        auto tapAt = [&](float st, int row) { touchAt(e, kRollTX, rx(st), ry(row)); lift(e, kRollTX); };
        auto dragTo = [&](float st0, int r0, float st1, int r1) { touchAt(e, kRollTX, rx(st0), ry(r0)); touchAt(e, kRollTX, rx(st1), ry(r1)); lift(e, kRollTX); };
        auto btn = [&](int i) { e.set(i, 1 - e.get(i)); block(e, {}); block(e, {}); };
        auto tool = [&](int t) { e.set(kTool, (float)t); block(e, {}); block(e, {}); };
        auto nSel = [&]() { int n = 0; for (int i = 0; i < q.count; ++i) n += isSel(q.notes[i]) ? 1 : 0; return n; };
        auto text = [&](int i) { std::string x; e.formatValue(i, e.get(i), x); return x; };
        auto none = [&]() { tool(1); btn(kSelAll); if (nSel() > 0) btn(kSelAll); };
        CHECK(kNumParams < 2050, "selection phase: parameter count %d", (int)kNumParams);
        add(1, 2); add(3, 2); add(2, 4); add(5, 7);
        e.internalResume(); block(e, {});
        CHECK(e.getInt(kTool) == 0 && nSel() == 0 && text(kSelText).empty(), "start: DRAW, nothing selected");
        // SELECT: tap toggles; tolerance 15 px beside the note
        tool(1);
        tapAt(1.25f, 2);
        CHECK(q.count == 4 && nSel() == 1 && isSel(q.notes[at(1, 2)]) && e.testSel() == at(1, 2), "SELECT tap: selected, the lead");
        CHECK(text(kSelText) == "SEL 1", "SEL text: %s", text(kSelText).c_str());
        tapAt(1.25f, 2);
        CHECK(nSel() == 0, "SELECT tap again: not selected");
        tapAt(1 - 0.25f, 2);   // 13.75 px left of the start
        CHECK(q.count == 4 && nSel() == 1, "SELECT tap 14 px beside the note: selected");
        tapAt(10, 10);
        CHECK(nSel() == 0, "SELECT tap on an empty place: cleared");
        // box from (0.5, row 1) to (3.75, row 5): notes at 1, 3 (row 2) and 2 (row 4)
        touchAt(e, kRollTX, rx(0.5f), ry(1)); touchAt(e, kRollTX, rx(3.75f), ry(5));
        CHECK(e.getNormalised(kBoxX0) > 0 && nSel() == 3, "box: corners shown, live selection %d", nSel());
        lift(e, kRollTX);
        CHECK(nSel() == 3 && !isSel(q.notes[at(5, 7)]) && e.getNormalised(kBoxX0) == 0, "box: 3 selected, corners hidden");
        CHECK(e.testSel() == at(1, 2), "box: the first selected note is the lead");
        // box corners for the 4 drag directions: corner 1 at the press, corner 2 at the finger
        {
            const float dirs[4][4] = {{8, 9, 11, 13}, {11, 13, 8, 9}, {8, 13, 11, 9}, {11, 9, 8, 13}};   // empty places
            for (auto& d : dirs)
            {
                touchAt(e, kRollTX, rx(d[0]), ry((int)d[1])); touchAt(e, kRollTX, rx(d[2]), ry((int)d[3]));
                auto leftPx = [&](float v) { return v * (kOFF + kGW) - kOFF; };
                const float px = d[0] / 16 * kGW, fx = d[2] / 16 * kGW;
                const float l1 = leftPx(e.getNormalised(kBoxX0)), l2 = leftPx(e.getNormalised(kBoxX0 + 4));
                const bool ok1 = d[2] > d[0] ? std::fabs(l1 - px) < 3 : std::fabs(l1 + kArmL - px) < 3;
                const bool ok2 = d[0] > d[2] ? std::fabs(l2 - fx) < 3 : std::fabs(l2 + kArmL - fx) < 3;
                CHECK(ok1 && ok2, "box corners at the press and the finger (%g,%g -> %g,%g): %f %f / %f %f mode sel %d", d[0], d[1], d[2], d[3], l1, px, l2, fx, nSel());
                lift(e, kRollTX);
            }
        }
        // ALL / again
        btn(kSelAll);
        CHECK(nSel() == 4 && e.getBool(kSelAll), "ALL selects every note (lit)");
        btn(kSelAll);
        CHECK(nSel() == 0 && !e.getBool(kSelAll), "ALL again clears");
        // group drag (DRAW): the notes at 1 (row 2) and 2 (row 4), 1 step right and 1 row up
        tool(1); tapAt(1.25f, 2); tapAt(2.25f, 4); tool(0);
        touchAt(e, kRollTX, rx(1.25f), ry(2)); touchAt(e, kRollTX, rx(2.25f), ry(3));
        CHECK(at(2, 4) >= 0, "group drag: the other selected note waits (ghost)");
        lift(e, kRollTX);
        CHECK(at(2, 3) >= 0 && at(3, 5) >= 0 && at(1, 2) < 0 && at(2, 4) < 0 && nSel() == 2, "group drag: both +1 step, +1 row");
        btn(kSelUndo);
        CHECK(at(1, 2) >= 0 && at(2, 4) >= 0 && q.count == 4, "UNDO: the group move is taken back");
        // no room: the note at 3 (row 2) is in the way of the lead moving to 3
        none(); tool(1); tapAt(1.25f, 2); tapAt(2.25f, 4); tool(0);
        dragTo(1.25f, 2, 3.25f, 2);
        CHECK(at(3, 2) >= 0 && at(2.5f, 2) >= 0 && at(3.5f, 4) >= 0 && q.count == 4, "no room: the group stops at the last place where both fit (lead 2.5, other 3.5)");
        btn(kSelUndo);
        // knobs: VEL relative, merged UNDO; GLIDE relative; Degree +2 (mask degrees), Period +1
        none(); tool(1); tapAt(1.25f, 2); tapAt(2.25f, 4); tool(0);
        q.notes[at(1, 2)].v = 0.5f; q.notes[at(2, 4)].v = 0.3f;
        e.set(kVel, 60); block(e, {}); block(e, {}); e.set(kVel, 70); block(e, {}); block(e, {});
        CHECK(e.testSel() == at(1, 2), "the first selected note is shown (12d)");
        CHECK(std::fabs(q.notes[at(1, 2)].v - 0.7f) < 1e-4 && std::fabs(q.notes[at(2, 4)].v - 0.5f) < 1e-4, "VEL: the first selected 50 -> 70, the other +20 too: %f %f", q.notes[at(1, 2)].v, q.notes[at(2, 4)].v);
        btn(kSelUndo);
        CHECK(std::fabs(q.notes[at(1, 2)].v - 0.5f) < 1e-4 && std::fabs(q.notes[at(2, 4)].v - 0.3f) < 1e-4, "one UNDO for both VEL turns");
        e.set(kGlide, 0.25f); block(e, {}); block(e, {});
        CHECK(std::fabs(q.notes[at(1, 2)].gl - 0.25f) < 1e-4 && std::fabs(q.notes[at(2, 4)].gl - 0.25f) < 1e-4, "GLIDE +0.25 on both");
        btn(kSelUndo);
        {
            const int d0 = ((P(2) - kCenter) % 12 + 12) % 12;   // the first selected note (row 2)
            const int iv = (int)std::ceil((d0 + 2) * 64.0 / 12);
            e.set(kDeg, (float)iv); block(e, {}); block(e, {});
            CHECK(at(1, 4) >= 0 && at(2, 6) >= 0 && nSel() == 2, "Degree knob: both 2 degrees up");
            btn(kSelUndo);
            const int per = (int)std::floor((P(2) - kCenter) / 12.0);
            e.set(kPeriod, (float)(per + 1)); block(e, {}); block(e, {});
            CHECK(at(1, 14) >= 0 && at(2, 16) >= 0, "Period knob: both one period up");
            btn(kSelUndo);
            CHECK(at(1, 2) >= 0 && at(2, 4) >= 0, "UNDO: the period move back");
            e.set(kViewLow, vlParam); block(e, {}); block(e, {});   // the period move scrolled the view: back
            CHECK(e.testViewLow() == vl, "view back at its first low row");
        }
        // Move knob, Length knob, group length drag
        e.set(kMove, 8); block(e, {}); block(e, {});   // Snap 1/4: the first selected (at 1) to step 2
        CHECK(at(2, 2) >= 0 && at(3, 4) >= 0, "Move knob moves the group");
        btn(kSelUndo);
        e.set(kLen, 4); block(e, {}); block(e, {});   // 4 x 1/4: 0.5 -> 1
        CHECK(std::fabs(q.notes[at(1, 2)].len - 1) < 1e-4 && std::fabs(q.notes[at(2, 4)].len - 1) < 1e-4, "Length knob: both +0.5: %f %f lead %d sel %d n %d", q.notes[at(1, 2)].len, q.notes[at(2, 4)].len, e.testSel(), nSel(), q.count);
        dragTo(1.9f, 2, 2.4f, 2);
        CHECK(std::fabs(q.notes[at(1, 2)].len - 1.5f) < 1e-4 && std::fabs(q.notes[at(2, 4)].len - 1.5f) < 1e-4, "group length drag: both +0.5 (%f %f) count %d sel %d",
              q.notes[at(1, 2)].len, q.notes[at(2, 4)].len, q.count, nSel());
        btn(kSelUndo); btn(kSelUndo);
        // DUP (span 1 .. 2.5): copies at 2.5 and 3.5, selected; DEL; UNDO
        btn(kSelDup);
        CHECK(q.count == 6 && at(2.5f, 2) >= 0 && at(3.5f, 4) >= 0 && nSel() == 2 && isSel(q.notes[at(2.5f, 2)]), "DUP: placed after the span, selected");
        btn(kSelDel);
        CHECK(q.count == 4, "DEL: the copies deleted");
        btn(kSelUndo);
        CHECK(q.count == 6, "UNDO: back");
        btn(kSelUndo);
        CHECK(q.count == 4, "UNDO: DUP back");
        // COPY / PASTE of 2: keep their pitches; of 1: the tapped pitch
        none(); tool(1); tapAt(1.25f, 2); tapAt(2.25f, 4); tool(0);
        btn(kNoteCopy);
        for (int i = 0; i < 160 * 48 / 64; ++i) block(e, {});
        btn(kNotePaste);
        tapAt(8.05f, 11);
        CHECK(q.count == 6 && at(8, 2) >= 0 && at(9, 4) >= 0 && !e.getBool(kNotePaste), "PASTE of 2: same pitches, earliest at 8; PASTE off");
        none(); tool(1); tapAt(5.25f, 7); tool(0);
        btn(kNoteCopy);
        for (int i = 0; i < 160 * 48 / 64; ++i) block(e, {});
        btn(kNotePaste);
        tapAt(12.05f, 9);
        CHECK(at(12, 9) >= 0, "PASTE of 1: the tapped pitch");
        btn(kNotePaste);
        tapAt(12.05f, 9);
        CHECK(e.getBool(kNotePaste), "PASTE on a note: nothing placed, still armed");
        btn(kNotePaste);
        // ERASE: tap and drag (only the press pitch)
        tool(2);
        tapAt(12.2f, 9);
        CHECK(at(12, 9) < 0, "ERASE tap deletes");
        dragTo(7.5f, 2, 10, 2);
        CHECK(at(8, 2) < 0 && at(9, 4) >= 0, "ERASE drag deletes at the press pitch only");
        btn(kSelUndo);
        CHECK(at(8, 2) >= 0, "UNDO: the ERASE drag back");
        tool(0);
        // C9: a jump of more than 40 px cancels the gesture; a press 3 ms after a release does nothing
        {
            const int n0 = q.count;
            touchAt(e, kRollTX, rx(14.05f), ry(13));
            CHECK(q.count == n0 + 1, "C9: a press adds a note");
            e.set(kRollTX, rx(13)); block(e, {});
            CHECK(q.count == n0, "C9: the jump takes it back");
            e.set(kRollTX + 1, ry(1)); block(e, {});
            lift(e, kRollTX);
            CHECK(q.count == n0, "C9: nothing until the lift");
            e.set(kRollTX, rx(14.05f)); e.set(kRollTX + 1, ry(12)); block(e, {}); block(e, {});
            lift(e, kRollTX);
            e.set(kRollTX, rx(14.05f)); e.set(kRollTX + 1, ry(10)); block(e, {}); block(e, {});
            CHECK(at(14, 10) < 0, "C9: a press 3 ms after a release adds nothing");
            lift(e, kRollTX);
            btn(kSelUndo);
        }
        // dense zoom (64 steps/page: 13.75 px a step): the tolerance is half a step
        e.set(kSnap, 0); e.set(kZoom, 64); block(e, {}); block(e, {});
        {
            add(13, 5, 1); e.internalResume(); block(e, {});
            const int n0 = q.count;
            auto rx64 = [](float st) { return pv(st / 64 * kGW, kGW); };
            touchAt(e, kRollTX, rx64(14.5f), ry(5)); lift(e, kRollTX);
            CHECK(q.count == n0 + 1 && std::fabs(q.notes[at(13, 5)].len - 1) < 1e-4, "64 steps/page: a tap in the middle of the empty step after a note adds a note");
            btn(kSelUndo);
            CHECK(q.count == n0, "UNDO: the tap back");
            touchAt(e, kRollTX, rx64(14.2f), ry(5)); lift(e, kRollTX);
            CHECK(q.count == n0 && e.testSel() == at(13, 5), "64 steps/page: a tap 2.75 px after the end takes the note");
        }
        e.set(kZoom, 16); e.set(kSnap, 3); block(e, {}); block(e, {});
        // UNDO after a Steps change: no active note outside Steps
        {
            e.set(kSequence, 2); block(e, {}); e.set(kSequence, 1); block(e, {}); block(e, {});
            q = Sequence(); add(1, 2); add(10, 3); e.internalResume(); block(e, {});
            tapAt(1.25f, 2);
            dragTo(1.25f, 2, 2.25f, 2);
            e.set(kSteps, 4); block(e, {}); block(e, {});
            btn(kSelUndo);
            bool inside = true;
            for (int i = 0; i < q.count; ++i) inside = inside && q.notes[i].st < q.steps;
            CHECK(inside && at(1, 2) >= 0 && q.count == 1 && q.keptOutside() == 1, "UNDO after Steps 4: the move back, the note at 10 kept");
            CHECK(e.testSel() == at(1, 2), "UNDO after Steps 4: the lead is the note at 1 again (%d)", e.testSel());
            e.set(kSteps, 16); block(e, {}); block(e, {});
            CHECK(q.count == 2, "Steps 16: both notes");
        }
        // a sequence switch clears the selection and the UNDO history
        tool(1); btn(kSelAll);
        CHECK(nSel() == 2, "selected");
        e.set(kSequence, 2); block(e, {}); e.set(kSequence, 1); block(e, {}); block(e, {});
        CHECK(nSel() == 0, "a switch clears the selection");
        { const int n0 = q.count; btn(kSelUndo); CHECK(q.count == n0, "after a switch UNDO has nothing to take back"); }
        tool(0);
        // load: no selection; ALL on an empty sequence after a load goes dark again
        {
            tool(1); btn(kSelAll); tool(0);
            e.testSaveAll(); block(e, {});
            std::vector<uint8_t> out;
            e.saveExtraState(out);
            ScalaSeq f;
            f.internalSetSampleRate(48000); f.internalSetBlockSize(64); f.internalResume();
            f.loadExtraState(out.data(), out.size()); f.internalResume(); block(f, {});
            const Sequence& fq = f.testModel().seqs[0];
            bool anySel = false;
            for (int i = 0; i < fq.count; ++i) anySel = anySel || isSel(fq.notes[i]);
            CHECK(fq.count == 2 && !anySel, "load: the notes, none selected");
            f.testModel().seqs[0] = Sequence(); f.internalResume(); block(f, {});
            f.loadExtraState(out.data(), out.size()); f.internalResume(); block(f, {});
            f.testModel().seqs[0] = Sequence(); block(f, {});
            f.set(kSelAll, 1); block(f, {}); block(f, {}); block(f, {});
            CHECK(!f.getBool(kSelAll), "ALL on an empty sequence after a load: dark again");
        }
    }
    // ---- selection phase, more paths: mask degrees, group stops, Nudge, Note knob, 8 UNDO steps, UNDO of Step Entry,
    // DELETE, Clear Ops and VEL lane drags
    {
        ScalaSeq e;
        e.internalSetSampleRate(48000); e.internalSetBlockSize(64); e.internalResume(); block(e, {});
        Sequence& q = e.testModel().seqs[0];
        q = Sequence(); e.internalResume(); block(e, {});
        auto btn = [&](int i) { e.set(i, 1 - e.get(i)); block(e, {}); block(e, {}); };
        auto tool = [&](int t) { e.set(kTool, (float)t); block(e, {}); block(e, {}); };
        auto nSel = [&]() { int n = 0; for (int i = 0; i < q.count; ++i) n += isSel(q.notes[i]) ? 1 : 0; return n; };
        auto none = [&]() { tool(1); btn(kSelAll); if (nSel() > 0) btn(kSelAll); };
        auto findP = [&](float st, int pitch) { for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == pitch && std::fabs(q.notes[i].st - st) < 1e-4) return i; return -1; };
        auto addP = [&](float st, int pitch, float len = 0.5f) { Note n; n.st = st; n.len = len; n.pitch = (int16_t)pitch; return q.insert(n); };
        auto selOnly = [&](std::initializer_list<int> idx, int) {   // select by index (test set-up; 12d: no lead)
            for (int i = 0; i < q.count; ++i) setSel(q.notes[i], false);
            for (int i : idx) setSel(q.notes[i], true);
            block(e, {}); block(e, {});
        };
        const int C = kCenter;
        // mask: degrees 0 2 4 5 7 9 11 on (1 3 6 8 10 off)
        for (int d : {1, 3, 6, 8, 10}) e.set(kMask0 + d, 0);
        block(e, {}); block(e, {});
        addP(1, C + 0); addP(2, C + 1); addP(3, C + 5);   // lead on degree 0, an off-mask note (degree 1), degree 5
        e.internalResume(); block(e, {});
        selOnly({findP(1, C), findP(2, C + 1)}, findP(1, C));
        CHECK(nSel() == 2 && e.testSel() == findP(1, C), "mask: two notes selected, the lead at degree 0");
        e.set(kDeg, (float)std::ceil(1 * 64.0 / 7)); block(e, {}); block(e, {});
        CHECK(findP(1, C + 2) >= 0 && findP(2, C + 3) >= 0, "Degree +1 mask degree: 0 -> 2, the off-mask note 1 -> 3 (its offset kept)");
        btn(kSelUndo);
        CHECK(findP(1, C) >= 0 && findP(2, C + 1) >= 0, "UNDO: the Degree move back");
        for (int d : {1, 3, 6, 8, 10}) e.set(kMask0 + d, 1);
        block(e, {}); block(e, {});
        // group stop: Degree +2 would put the note at 2 onto the unselected note at (2, C + 3): nothing moves
        addP(2, C + 3); e.internalResume(); block(e, {});
        selOnly({findP(1, C), findP(2, C + 1)}, findP(1, C));
        e.set(kDeg, (float)std::ceil(2 * 64.0 / 12)); block(e, {}); block(e, {});
        CHECK(findP(1, C) >= 0 && findP(2, C + 1) >= 0 && findP(2, C + 3) >= 0, "Degree group stop: a collision, nothing moves");
        // group stop: Period +1 would put a note above the pitch range: nothing moves
        addP(6, kPitchN - 5); e.internalResume(); block(e, {});
        selOnly({findP(1, C), findP(6, kPitchN - 5)}, findP(1, C));
        {
            const int per0 = e.getInt(kPeriod);
            e.set(kPeriod, (float)(per0 + 1)); block(e, {}); block(e, {});
            CHECK(findP(1, C) >= 0 && findP(6, kPitchN - 5) >= 0, "Period group stop: out of range, nothing moves");
        }
        // group Nudge: +3/96 on both; all or nothing when one would pass half a snap step (Snap 1/4: 11/96)
        q = Sequence(); addP(1, C); addP(3, C + 2); e.internalResume(); block(e, {});
        selOnly({0, 1}, 0);
        e.set(kNudge, 3); block(e, {}); block(e, {});
        CHECK(std::fabs(q.notes[0].st - (1 + 3 / 96.0f)) < 1e-4 && std::fabs(q.notes[1].st - (3 + 3 / 96.0f)) < 1e-4, "group Nudge +3 on both");
        btn(kSelUndo);
        q.notes[1].st = 3 + 10 / 96.0f; e.internalResume(); block(e, {});
        selOnly({0, 1}, 0);
        e.set(kNudge, 3); block(e, {}); block(e, {});
        CHECK(std::fabs(q.notes[0].st - 1) < 1e-4 && std::fabs(q.notes[1].st - (3 + 10 / 96.0f)) < 1e-4, "group Nudge: one note would pass 11/96, nothing changes");
        // the Note knob (12d): the next / previous note alone, counted from the first selected
        q = Sequence(); addP(1, C); addP(2, C); addP(3, C); e.internalResume(); block(e, {});
        selOnly({0, 2}, 0);
        e.set(kNoteSel, 2); block(e, {}); block(e, {});
        CHECK(e.testSel() == 1 && nSel() == 1, "Note knob up: the next note alone (%d)", e.testSel());
        e.set(kNoteSel, 1); block(e, {}); block(e, {});
        CHECK(e.testSel() == 0 && nSel() == 1, "Note knob down: the note before, alone (%d)", e.testSel());
        // 8 UNDO steps: 9 notes drawn, 9 UNDO presses take back 8
        none(); tool(0);
        q = Sequence(); e.internalResume(); block(e, {});
        for (int k = 0; k < 9; ++k) { touchAt(e, kRollTX, rx(1.05f), ry(k + 2)); lift(e, kRollTX); }
        CHECK(q.count == 9, "9 notes drawn: %d", q.count);
        for (int k = 0; k < 9; ++k) btn(kSelUndo);
        CHECK(q.count == 1, "8 UNDO steps: one note stays (%d)", q.count);
        // UNDO of Step Entry, DELETE, Clear Ops, a VEL lane drag
        q = Sequence(); addP(0, C + 2); e.internalResume(); block(e, {});
        e.set(kNoteSel, 1); block(e, {}); block(e, {});
        e.set(kPadNote, 92); e.set(kStepEntry, 1); e.set(kCursor, 5); block(e, {}); block(e, {});
        block(e, {mpc::MidiEvent::noteOn(0, 94, 100)});
        block(e, {mpc::MidiEvent::noteOff(0, 94)});
        CHECK(q.count == 2, "Step Entry adds a note: %d", q.count);
        btn(kSelUndo);
        CHECK(q.count == 1, "UNDO: the Step Entry note taken back");
        e.set(kStepEntry, 0); block(e, {}); block(e, {});
        selOnly({0}, 0);
        e.set(kDelete, 1); block(e, {}); block(e, {});
        CHECK(q.count == 0, "DELETE");
        btn(kSelUndo);
        CHECK(q.count == 1, "UNDO: DELETE taken back");
        q.notes[0].ch[0].op = 9; q.notes[0].ch[0].prob = 0.5f; e.internalResume(); block(e, {});
        selOnly({0}, 0);
        e.set(kClearNote, 1); block(e, {}); block(e, {});
        CHECK(q.notes[0].ch[0].op == 0, "Clear Ops");
        btn(kSelUndo);
        CHECK(q.notes[0].ch[0].op == 9, "UNDO: Clear Ops taken back");
        {
            e.set(kLaneSel, 0); block(e, {}); block(e, {});
            const float v0 = q.notes[0].v;
            const float lx = ((0.0f / 16) * kGW * kLK + kVelW * 0.5f + 1) / (kLW - 2);
            for (int k = 0; k < 12; ++k) block(e, {});
            e.set(kVelTX, lx); e.set(kVelTX + 1, 0.3f); block(e, {}); block(e, {});
            for (int k = 1; k <= 5; ++k) { e.set(kVelTX + 1, 0.3f - 0.05f * k); block(e, {}); }
            e.set(kVelTX, 0); block(e, {}); e.set(kVelTX + 1, 0); block(e, {}); block(e, {});
            CHECK(std::fabs(q.notes[0].v - v0) > 0.1f, "VEL lane drag sets VEL: %f", q.notes[0].v);
            btn(kSelUndo);
            CHECK(std::fabs(q.notes[0].v - v0) < 1e-4, "UNDO: the VEL lane drag back in one step: %f", q.notes[0].v);
        }
        // chance lanes, locks and Clear Ops on the selection (user 2026-12-06): a lane change copies the lead's whole
        // lane to every selected note; a lock change sets that lock on all; Clear Ops clears all selected notes
        {
            tool(0);
            q = Sequence(); addP(1, C); addP(2, C + 1); addP(3, C + 2); e.internalResume(); block(e, {});
            q.notes[1].ch[1].op = 9; q.notes[1].ch[1].prob = 0.9f; q.notes[1].ch[0].op = 9; q.notes[1].ch[0].prob = 0.7f;
            e.internalResume(); block(e, {});
            selOnly({0, 1}, 0);
            e.set(kLane0 + 4, 2); block(e, {}); block(e, {});        // lane 2: Op (choice 2)
            e.set(kLane0 + 4 + 1, 40); block(e, {}); block(e, {});   // lane 2: Prob 40 %
            const Cell& a = q.notes[0].ch[1]; const Cell& b = q.notes[1].ch[1];
            CHECK(a.op != 0 && b.op == a.op && std::fabs(b.prob - 0.4f) < 1e-4 && b.amt == a.amt && b.ptn == a.ptn,
                  "lane 2 change: the lead's whole lane 2 on the other selected note (op %d/%d prob %f)", a.op, b.op, b.prob);
            CHECK(q.notes[1].ch[0].op == 9 && std::fabs(q.notes[1].ch[0].prob - 0.7f) < 1e-4, "lane 1 of the other note stays");
            CHECK(q.notes[2].ch[1].op == 0, "an unselected note stays");
            CHECK(isSel(q.notes[0]) && isSel(q.notes[1]), "the selection stays");
            e.set(lockParam(2), 300); block(e, {}); block(e, {});
            CHECK(q.notes[0].lock[2] == 300 && q.notes[1].lock[2] == 300 && q.notes[2].lock[2] == -1, "Lock 3 on both selected notes");
            e.set(kClearNote, 1); block(e, {}); block(e, {});
            CHECK(q.notes[0].ch[1].op == 0 && q.notes[1].ch[1].op == 0 && q.notes[1].ch[0].op == 0, "Clear Ops clears every selected note");
            CHECK(isSel(q.notes[0]) && isSel(q.notes[1]) && nSel() == 2, "Clear Ops keeps the selection");
            btn(kSelUndo);
            CHECK(q.notes[1].ch[0].op == 9 && q.notes[1].ch[1].op != 0, "UNDO: Clear Ops back");
            // 12d: an unselected note does not change
            selOnly({1}, 1);
            e.set(kLane0 + 8, 2); block(e, {}); block(e, {});   // lane 3 Op
            CHECK(q.notes[1].ch[2].op != 0 && q.notes[0].ch[2].op == 0, "only the selected note's lane changes");
        }
        // box rule (user 2026-12-06): a note is in the box when any part of its body is inside the box
        {
            const int vl = e.testViewLow();
            q = Sequence(); addP(0, C + vl + 2, 1); addP(2, C + vl + 2, 3); addP(6, C + vl + 2, 1); addP(0.25f, C + vl + 4, 0.5f);
            e.internalResume(); block(e, {});
            tool(1);
            auto boxTo = [&](float s0, float r0, float s1, float r1) {
                touchAt(e, kRollTX, pv(s0 / 16 * kGW, kGW), pv(r0 * kGH / 16, kGH));
                touchAt(e, kRollTX, pv(s1 / 16 * kGW, kGW), pv(r1 * kGH / 16, kGH)); lift(e, kRollTX);
            };
            boxTo(0.5f, 1.6f, 3, 3.8f);
            CHECK(isSel(q.notes[findP(0, C + vl + 2)]) && isSel(q.notes[findP(2, C + vl + 2)]) && !isSel(q.notes[findP(6, C + vl + 2)]) && nSel() == 2,
                  "box: the note at step 0 (only its end inside) and the note at 2 are taken, the one at 6 not (%d)", nSel());
            boxTo(3, 1.6f, 4, 2.8f);
            CHECK(isSel(q.notes[findP(2, C + vl + 2)]) && nSel() == 1, "box over the middle of a long note takes it (%d)", nSel());
            boxTo(1, 3.6f, 2, 4.8f);
            CHECK(nSel() == 0, "box right of a note does not take it (%d)", nSel());
            addP(8, C + vl + 7, 1 / 96.0f); e.internalResume(); block(e, {});
            boxTo(8.1f, 6.6f, 9, 7.8f);   // 5.5 px right of a 1/96-step note (0.6 px wide at 16 steps/page)
            CHECK(nSel() == 0, "box: the body as drawn; 5 px right of a very short note does not take it (%d)", nSel());
            boxTo(7.9f, 6.6f, 9, 7.8f);
            CHECK(nSel() == 1 && isSel(q.notes[findP(8, C + vl + 7)]), "box over the very short note takes it (%d)", nSel());
            tool(0);
        }
    }
    // ---- no lead note (12d, user 2026-12-06): "selected means affected". The controls change exactly the selected
    // notes; the shown value is the first (earliest) selected note; nothing selected: nothing changes, "-" is shown
    {
        ScalaSeq e;
        e.internalSetSampleRate(48000); e.internalSetBlockSize(64); e.internalResume(); block(e, {});
        Sequence& q = e.testModel().seqs[0];
        q = Sequence(); e.internalResume(); block(e, {});
        const int vl = e.testViewLow();
        auto P = [&](int row) { return kCenter + vl + row; };
        auto at = [&](float st, int row) { for (int i = 0; i < q.count; ++i) if (q.notes[i].pitch == P(row) && std::fabs(q.notes[i].st - st) < 1e-4) return i; return -1; };
        auto add = [&](float st, int row, float len = 0.5f) { Note n; n.st = st; n.len = len; n.pitch = (int16_t)P(row); n.v = 0.5f; q.insert(n); };
        auto tapAt = [&](float st, int row) { touchAt(e, kRollTX, rx(st), ry(row)); lift(e, kRollTX); };
        auto btn = [&](int i) { e.set(i, 1 - e.get(i)); block(e, {}); block(e, {}); };
        auto press = [&](int b) { e.set(b, 1); block(e, {}); block(e, {}); };
        auto knob = [&](int i, float v) { e.set(i, v); block(e, {}); block(e, {}); };
        auto tool = [&](int t) { e.set(kTool, (float)t); block(e, {}); block(e, {}); };
        auto nSel = [&]() { int n = 0; for (int i = 0; i < q.count; ++i) n += isSel(q.notes[i]) ? 1 : 0; return n; };
        auto text = [&](int i) { std::string x; e.formatValue(i, e.get(i), x); return x; };
        auto none = [&]() { tool(1); btn(kSelAll); if (nSel() > 0) btn(kSelAll); };
        auto only = [&](std::initializer_list<int> idx) { none(); tool(1); for (int i : idx) tapAt(q.notes[i].st + 0.25f, q.notes[i].pitch - kCenter - vl); tool(0); };
        add(1, 2); add(2, 4); add(3, 2); add(5, 7);
        e.internalResume(); block(e, {});
        // nothing selected: "-" and no change
        none(); tool(0);
        CHECK(e.testSel() == -1, "nothing selected: no reference note (%d)", e.testSel());
        for (int k : {(int)kNoteSel, (int)kVel, (int)kGlide, (int)kRatch, (int)kFade, (int)kDuty, (int)kDeg, (int)kDegText, (int)kPeriod, (int)kMove, (int)kLen, (int)kNudge, (int)kLock0, (int)kLane0, (int)kLane0 + 1})
            CHECK(text(k) == "-", "nothing selected: param %d shows '-' (%s)", k, text(k).c_str());
        knob(kVel, 90); knob(kRatch, 4); knob(kLock0, 300); knob(kLane0, 3);
        bool same = true;
        for (int i = 0; i < q.count; ++i) same = same && std::fabs(q.notes[i].v - 0.5f) < 1e-4 && q.notes[i].r == 1 && q.notes[i].lock[0] == -1 && q.notes[i].ch[0].op == 0;
        CHECK(same, "nothing selected: VEL, RATCH, lock and lane op change no note");
        press(kDelete); btn(kSelDel); btn(kSelDup);
        CHECK(q.count == 4, "nothing selected: DELETE, DEL and DUP do nothing (%d)", q.count);
        // the first selected note is shown; a change is relative on every selected note
        only({at(3, 2), at(2, 4)});   // tapped in this order: 3 first, then 2
        CHECK(nSel() == 2 && e.testSel() == at(2, 4), "two selected: the earliest is the reference (%d, want %d)", e.testSel(), at(2, 4));
        q.notes[at(2, 4)].v = 0.3f; q.notes[at(3, 2)].v = 0.6f;
        knob(kNoteSel, (float)(at(2, 4) + 1));
        CHECK(nSel() == 2, "Note knob at the first selected note: the selection stays");
        knob(kVel, 40);
        CHECK(std::fabs(q.notes[at(2, 4)].v - 0.4f) < 1e-4 && std::fabs(q.notes[at(3, 2)].v - 0.7f) < 1e-4, "VEL relative from the first selected: %f %f", q.notes[at(2, 4)].v, q.notes[at(3, 2)].v);
        CHECK(std::fabs(q.notes[at(1, 2)].v - 0.5f) < 1e-4, "VEL: an unselected note stays");
        {   char b[16]; std::snprintf(b, sizeof b, "%d/%d", at(2, 4) + 1, q.count);
            CHECK(text(kNoteSel) == b, "NOTE n/m: the first selected (%s, want %s)", text(kNoteSel).c_str(), b); }
        // a drag of the later selected note: after the release the reference is the earliest selected again
        touchAt(e, kRollTX, rx(3.25f), ry(2)); touchAt(e, kRollTX, rx(4.25f), ry(2)); lift(e, kRollTX);
        CHECK(at(4, 2) >= 0 && at(3, 4) >= 0 && e.testSel() == at(3, 4), "group drag: the reference is the earliest selected (%d)", e.testSel());
        btn(kSelUndo);
        CHECK(at(3, 2) >= 0 && at(2, 4) >= 0 && e.testSel() == at(2, 4), "UNDO: the reference is the earliest selected (%d)", e.testSel());
        // one selected note: only it changes
        only({at(5, 7)});
        knob(kRatch, 3);
        CHECK(q.notes[at(5, 7)].r == 3 && q.notes[at(1, 2)].r == 1 && q.notes[at(2, 4)].r == 1, "one selected: RATCH on it only");
        // the Note knob and < >: select alone, counted from the first selected
        only({at(2, 4), at(5, 7)});
        knob(kNoteSel, (float)(at(2, 4) + 2));
        CHECK(nSel() == 1 && isSel(q.notes[at(3, 2)]) && e.testSel() == at(3, 2), "Note knob +1: the note after the first selected, alone");
        only({at(2, 4), at(5, 7)});
        press(kNoteNext);
        CHECK(nSel() == 1 && isSel(q.notes[at(3, 2)]), "Note >: the note after the first selected, alone");
        press(kNotePrev);
        CHECK(nSel() == 1 && isSel(q.notes[at(2, 4)]), "Note <: the note before, alone");
        none(); tool(0); press(kNoteNext);
        CHECK(nSel() == 1 && isSel(q.notes[0]), "nothing selected: Note > selects the first note");
        none(); tool(0); press(kNotePrev);
        CHECK(nSel() == 1 && isSel(q.notes[q.count - 1]), "nothing selected: Note < selects the last note");
        // a new DRAW note is the only selected note
        only({at(1, 2), at(2, 4)});
        tapAt(8, 9);
        CHECK(at(8, 9) >= 0 && nSel() == 1 && isSel(q.notes[at(8, 9)]) && e.testSel() == at(8, 9), "DRAW: the new note alone is selected");
        // a press on an unselected note in DRAW: a tap selects it alone
        only({at(1, 2), at(2, 4)});
        tapAt(5.25f, 7);
        CHECK(nSel() == 1 && isSel(q.notes[at(5, 7)]), "DRAW tap on an unselected note: it alone is selected");
        // Step Entry: the entered note alone; also on an existing note
        only({at(1, 2), at(2, 4)});
        e.set(kPadNote, 92); e.set(kStepEntry, 1); knob(kCursor, 10);
        block(e, {mpc::MidiEvent::noteOn(0, 92, 100), mpc::MidiEvent::noteOff(0, 92)}); block(e, {});
        int ent = -1;
        for (int i = 0; i < q.count; ++i) if (std::fabs(q.notes[i].st - 10) < 1e-4) ent = i;
        CHECK(ent >= 0 && nSel() == 1 && isSel(q.notes[ent]) && e.testSel() == ent, "Step Entry: the new note alone is selected");
        only({at(1, 2)});
        knob(kCursor, 5);
        block(e, {mpc::MidiEvent::noteOn(0, 94, 100), mpc::MidiEvent::noteOff(0, 94)}); block(e, {});
        int ex = -1;
        for (int i = 0; i < q.count; ++i) if (std::fabs(q.notes[i].st - 5) < 1e-4) ex = i;
        CHECK(ex >= 0 && nSel() == 1 && isSel(q.notes[ex]), "Step Entry on an existing note: it alone is selected");
        e.set(kStepEntry, 0); block(e, {});
        // VEL lane: a touch on a bar selects that note alone
        only({at(1, 2), at(2, 4)});
        knob(kLaneSel, 0);
        {
            const int i5 = ex;
            const float lx = ((5.0f / 16) * kGW * kLK + kVelW * 0.5f + 1) / (kLW - 2);
            e.set(kVelTX, lx); e.set(kVelTX + 1, 0.3f); block(e, {}); block(e, {});
            e.set(kVelTX, 0); block(e, {}); e.set(kVelTX + 1, 0); block(e, {}); block(e, {});
            CHECK(nSel() == 1 && isSel(q.notes[i5]), "VEL lane touch: that note alone is selected (%d)", nSel());
        }
        // LANE page VEL mode: Lane Step selects alone; Lane Value relative on all selected
        only({at(1, 2), at(2, 4)});
        knob(kLnStep, (float)(at(3, 2) + 1));
        CHECK(nSel() == 1 && isSel(q.notes[at(3, 2)]), "Lane Step: that note alone is selected");
        only({at(1, 2), at(2, 4)});
        q.notes[at(1, 2)].v = 0.5f; q.notes[at(2, 4)].v = 0.3f;
        knob(kLnValue, 600);
        CHECK(std::fabs(q.notes[at(1, 2)].v - 0.6f) < 2e-3 && std::fabs(q.notes[at(2, 4)].v - 0.4f) < 2e-3, "Lane Value: relative on both (%f %f)", q.notes[at(1, 2)].v, q.notes[at(2, 4)].v);
        // the teal note shows the first selected note; none: no teal note
        only({at(1, 2), at(2, 4)});
        CHECK(e.get(kSelNotchX) > 0, "teal note shown with a selection");
        none(); tool(0);
        CHECK(e.get(kSelNotchX) == 0, "no teal note with nothing selected");
        // DELETE (EDIT page) deletes every selected note
        only({at(1, 2), at(2, 4)});
        const int c0 = q.count;
        press(kDelete);
        CHECK(q.count == c0 - 2 && nSel() == 0 && e.testSel() == -1, "DELETE: both selected notes deleted (%d)", q.count);
        // DRAW: a press on an unselected note selects it alone at the press (also for a drag)
        only({at(3, 2)});
        touchAt(e, kRollTX, rx(8.25f), ry(9)); touchAt(e, kRollTX, rx(9.25f), ry(9)); lift(e, kRollTX);
        CHECK(at(9, 9) >= 0 && nSel() == 1 && isSel(q.notes[at(9, 9)]) && e.testSel() == at(9, 9), "DRAW drag of an unselected note: it alone is selected (%d)", nSel());
        btn(kSelUndo);
        // Lane Step text with nothing selected
        none(); tool(0); knob(kLaneSel, 0);
        CHECK(text(kLnStep) == "-", "Lane Step with nothing selected: '-' (%s)", text(kLnStep).c_str());
        // nothing selected: a sequence switch still sets View Start and the Sequence knob
        none(); tool(0);
        e.set(kViewStart, 12); block(e, {}); block(e, {});
        e.testModel().seqs[1].steps = 4;
        knob(kSequence, 2);
        CHECK((int)std::lround(e.get(kViewStart)) == 4 && (int)std::lround(e.get(kSequence)) == 2, "switch with nothing selected: View Start 4 (%f)", e.get(kViewStart));
        knob(kSequence, 1);
        // Steps shorter than a selected note: the reference stays a selected note
        only({at(3, 2)});
        knob(kSteps, 2);
        CHECK(e.testSel() == -1 || isSel(q.notes[e.testSel()]), "Steps cut: the reference is a selected note or none (%d)", e.testSel());
        knob(kSteps, 16);
        // after a save and load nothing is selected and the reference is none
        only({at(3, 2)});
        e.testSaveAll(); block(e, {});
        std::vector<uint8_t> out;
        e.saveExtraState(out);
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.loadExtraState(out.data(), out.size()); w.internalResume(); block(w, {}); block(w, {});
        { std::string x; w.formatValue(kVel, w.get(kVel), x);
          CHECK(w.testSel() == -1 && x == "-", "after a load: nothing selected, VEL shows '-' (%d %s)", w.testSel(), x.c_str()); }
        w.set(kVel, 30); for (int k = 0; k < 6; ++k) block(w, {});
        { bool parked = true; for (int j = 0; j < kShown; ++j) parked = parked && w.get(kMarkX0 + j) == 0;
          CHECK(parked, "after a load and an edit: no selection bracket"); }
    }
    // ---- review SS-12: a damaged load after a good one is not taken (the old code took a mix of both chunks)
    {
        auto mk = [](int n) {
            ScalaSeq a; a.internalSetSampleRate(48000); a.internalSetBlockSize(64); a.internalResume(); block(a, {});
            Sequence& q = a.testModel().seqs[0]; q.count = n;
            for (int k = 0; k < n; ++k) { q.notes[k] = Note(); q.notes[k].st = (float)k; q.notes[k].len = 0.5f; }
            Sequence& z = a.testModel().seqs[31]; z.count = n;
            for (int k = 0; k < n; ++k) { z.notes[k] = Note(); z.notes[k].st = (float)k; z.notes[k].len = 0.5f; }
            a.testSaveAll(); block(a, {});
            std::vector<uint8_t> st; a.saveExtraState(st); return st;
        };
        const std::vector<uint8_t> A = mk(2), B = mk(5);
        int mixes = 0;
        for (int k = 1; k <= 9; ++k)   // the damaged chunk stops at 10 % .. 90 %
        {
            ScalaSeq u; u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume(); block(u, {});
            u.loadExtraState(A.data(), A.size());
            u.loadExtraState(B.data(), B.size() * k / 10);
            u.internalResume(); block(u, {});
            if (u.testModel().seqs[0].count != u.testModel().seqs[31].count) ++mixes;
        }
        CHECK(mixes == 0, "SS-12: no mix of two loads at any cut (%d of 9 cuts mixed)", mixes);
    }
    // ---- review SS-4: GLIDE sends a bend every 64 samples, also with 512-frame blocks (it sent one per block)
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(512); u.internalResume(); waitWorker(); block(u, {}, -1, 512);
        Sequence& q = u.testModel().seqs[0];
        q.count = 2;
        q.notes[0] = Note(); q.notes[0].st = 0; q.notes[0].len = 2; q.notes[0].pitch = kCenter;
        q.notes[1] = Note(); q.notes[1].st = 1; q.notes[1].len = 2; q.notes[1].pitch = kCenter + 7; q.notes[1].gl = 1.0f;
        u.internalResume(); block(u, {}, -1, 512); takeLog(u);
        const double d = 512 * 120.0 / 60 / 48000;
        int bends = 0, blocks = 0;
        for (double ppq = 0; ppq < 0.75; ppq += d, ++blocks)
        {
            block(u, {}, ppq, 512);
            for (auto& m : takeLog(u)) if ((m[0] & 0xF0) == 0xE0) ++bends;
        }
        CHECK(bends > 2 * blocks, "SS-4: GLIDE bends at 512 frames: %d in %d blocks (one per 64 samples, not one per block)", bends, blocks);
    }
    // ---- MATRIX (user 2026-12-17): rows 1-14 = the slots, extra rows, sums, AMT / MIN / MAX, the page, the panel, state
    {
        auto fresh = [](ScalaSeq& u) { u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume(); waitWorker(); block(u, {}); };
        auto playQ = [](ScalaSeq& u, double a, double b) { const double d = 64 * 120.0 / 60 / 48000; for (double q = a; q < b; q += d) block(u, {}, q); };
        auto vals = [](ScalaSeq& u, int inst, int id) { std::vector<int> v; for (auto& e : u.testParams_) if (e.inst == inst && e.id == id) v.push_back(e.val); return v; };
        auto txt = [](ScalaSeq& u, int i) { std::string s; u.formatValue(i, u.get(i), s); return s; };
        auto setP = [](ScalaSeq& u, int i, float plain) { u.set(i, plain); block(u, {}); block(u, {}); };
        {   // (1) row 15 (Lane 4 -> its own target) next to lane 4's own row 4: both targets get the values
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 0;
            ParamLane& L = q.lane[3];
            L.tgt = fixedT(2, 256, 4096 + 9); L.steps = 4; L.rest = 333; L.val[0] = 100; L.val[1] = 100; L.val[2] = 500; L.val[3] = 500;
            q.mx.t[0] = fixedT(1, 3, 600); q.mx.c[14].src = kSrcLane1 + 3;   // row 15
            u.internalResume(); block(u, {}); u.testParams_.clear();
            playQ(u, 0, 0.99); block(u, {}); block(u, {});
            const auto a = vals(u, 256, 4096 + 9), b = vals(u, 3, 600);
            CHECK(a.size() == 3 && b == a && b[2] == 333, "MATRIX: row 15 (Lane 4) gets what row 4 gets: 100, 500, Rest 333 (%zu %zu)", a.size(), b.size());
            // a lane without a target of its own still feeds a row (lane 3 -> row 16 only)
            ParamLane& L3 = q.lane[2];
            L3.tgt = Target(); L3.steps = 4; L3.rest = 0; for (int k = 0; k < 4; ++k) L3.val[k] = 250;
            q.mx.t[1] = fixedT(1, 3, 601); q.mx.c[15].src = kSrcLane1 + 2;
            u.testParams_.clear();
            playQ(u, 4.0, 4.5); block(u, {}); block(u, {});
            const auto c = vals(u, 3, 601);
            CHECK(!c.empty() && c[0] == 250, "MATRIX: lane 3 (no target of its own) feeds row 16 (%zu)", c.size());
        }
        {   // (2) Lock 1 on row 5 and row 15 on one target: AMT -100 cancels; (3) MIN / MAX: 0.2 + 0.4 x
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 1; q.notes[0] = Note(); q.notes[0].st = 0; q.notes[0].len = 0.5f; q.notes[0].lock[0] = 900;
            q.lockTgt[0] = fixedT(1, 3, 513);
            q.mx.t[0] = fixedT(1, 3, 513); q.mx.c[14].src = kSrcLock1; q.mx.c[14].amt = -0.5f;
            u.internalResume(); block(u, {}); u.testParams_.clear();
            playQ(u, 0, 0.2); block(u, {}); block(u, {});
            auto v = vals(u, 3, 513);
            CHECK(v.size() == 1 && v[0] == 450, "MATRIX: two rows on one target add up: 900 - 450 = 450 (%zu %d)", v.size(), v.empty() ? -1 : v[0]);
            q.mx.c[14].src = 0; q.mx.c[4].mn = 0.2f; q.mx.c[4].mx = 0.6f;
            u.testParams_.clear();
            playQ(u, 4.0, 4.2); block(u, {}); block(u, {});
            v = vals(u, 3, 513);
            CHECK(!v.empty() && v.back() == 560, "MATRIX: MIN 20 / MAX 60 on lock 900: 200 + 400 x 0.9 = 560 (%d)", v.empty() ? -1 : v.back());
        }
        {   // review SS-2: a bit note switches to bit 2 inside a block; bit 2's lock row is used in that block (the MATRIX mask
            // was computed once per block, for bit 1, whose Lock 1 row has no target)
            ScalaSeq u; fresh(u);
            Sequence& q = u.testModel().seqs[0];
            q.count = 1; q.notes[0] = Note(); q.notes[0].st = 0; q.notes[0].len = 0.5f; q.notes[0].lock[0] = 900;
            u.testModel().seqs[1] = q;
            u.testModel().seqs[1].lockTgt[0] = fixedT(1, 3, 514);   // row 5 = Lock 1 (its target is the slot's), in bit 2 only
            u.internalResume(); block(u, {}); u.testParams_.clear();
            const double d = 64 * 120.0 / 60 / 48000;
            double ppq = 0.5;
            block(u, {}, ppq); ppq += d;
            block(u, {mpc::MidiEvent::noteOn(32, kSeqNote0 + 1, 100)}, ppq); ppq += d;   // bit 2 from mid-block
            playQ(u, ppq, ppq + 0.25); block(u, {}); block(u, {});
            const auto v = vals(u, 3, 514);
            CHECK(!v.empty() && v[0] == 900, "SS-2: bit 2's lock row after a mid-block bit note (%zu sent)", v.size());
        }
        {   // (4) the page: rows 13-16 on page 4; an edit lands in the edited sequence's row; (5) the panel; (6) the picker
            ScalaSeq u; fresh(u);
            CHECK(txt(u, mxr(0, rSrc)) == "Lane 1" && txt(u, mxr(3, rSrc)) == "Lane 4", "MATRIX: rows 1 / 4 (L1, L4) show the slots' sources ('%s' '%s' %g)",
                  txt(u, mxr(0, rSrc)).c_str(), txt(u, mxr(3, rSrc)).c_str(), u.get(mxr(0, rSrc)));
            setP(u, mx(mxPage), 3);   // rows 13-16
            CHECK(txt(u, mxr(0, rSrc)) == "PARAM" && txt(u, mxr(1, rSrc)) == "P MAX" && txt(u, mxr(2, rSrc)) == "None", "MATRIX: page 4 shows rows 13-16");
            setP(u, mxr(2, rAmt), 40);
            CHECK(std::fabs(u.testModel().seqs[0].mx.c[14].amt - 0.4f) < 1e-6f, "MATRIX: AMT on page 4 row 3 -> row 15");
            u.set(mxr(2, rOpenTgt), 1); block(u, {}); block(u, {});
            CHECK(u.get(kAsOpen) == 1 && txt(u, kAsTitle) == "MOD 15 TARGET", "MATRIX: the TARGET cell opens 'MOD 15 TARGET' (%s)", txt(u, kAsTitle).c_str());
            setP(u, kAsOpen, 0);
            u.set(mxr(2, rOpenSrc), 1); block(u, {}); block(u, {});
            CHECK(u.get(mx(mxPkOpen)) == 1 && txt(u, mx(mxPkTitle)) == "MOD 15 SOURCE" && txt(u, mx(mxPkRow0 + 2)) == "Locks", "MATRIX: SOURCE picker");
            const float ph = flist::padHeight(kMxPkRows, kMxPkPitch);
            auto tapPk = [&](int r) { const float y = 1.0f - (r * kMxPkPitch + 20.0f) / ph;
                                       u.setNormalised(mx(mxPkTX), 0.5f); u.setNormalised(mx(mxPkTY), y); block(u, {});
                                       u.setNormalised(mx(mxPkTX), 0); block(u, {}); u.setNormalised(mx(mxPkTY), 0); block(u, {}); };
            tapPk(2);
            CHECK(txt(u, mx(mxPkTitle)) == "LOCKS" && txt(u, mx(mxPkRow0 + 2)) == "Lock 3", "MATRIX: the Locks group");
            tapPk(2);
            CHECK(u.testModel().seqs[0].mx.c[14].src == kSrcLock1 + 2 && u.get(mx(mxPkOpen)) == 0, "MATRIX: Lock 3 picked, the picker closed");
            // (7) another sequence shows its own rows
            u.testModel().seqs[1].mx.c[14].src = kSrcParam;
            setP(u, kSequence, 2);
            CHECK(txt(u, mxr(2, rSrc)) == "PARAM", "MATRIX: sequence 2 shows its row 15 (%s)", txt(u, mxr(2, rSrc)).c_str());
            // (8) the state keeps the rows
            u.testModel().seqs[1].mx.t[0] = fixedT(1, 257, 700); u.testModel().seqs[1].mx.c[14].amt = -0.5f;
            setP(u, kSequence, 1);
            std::vector<uint8_t> st;
            u.testSaveAll(); block(u, {});
            u.saveExtraState(st);
            ScalaSeq w; fresh(w);
            w.loadExtraState(st.data(), st.size());
            w.internalResume(); block(w, {});
            const Sequence& s1 = w.testModel().seqs[1];
            CHECK(s1.mx.c[14].src == kSrcParam && std::fabs(s1.mx.c[14].amt + 0.5f) < 1e-6f && s1.mx.t[0].on() && s1.mx.t[0].id == 700
                  && w.testModel().seqs[0].mx.c[14].src == kSrcLock1 + 2, "MATRIX: the state keeps the rows");
        }
    }
    // ---- review PS-9 / SS-9: an edit and a bit change in the same block: the edit is in the saved project
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.testSavedMutex().lock();   // the save copy's try_lock fails in the edit's block
        u.set(mxr(0, rAmt), -30); block(u, {});
        u.testSavedMutex().unlock();
        u.set(kSequence, 2);         // the next block: the edited bit changes before the copy runs again
        block(u, {}); block(u, {}); block(u, {});
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.loadExtraState(st.data(), st.size());
        w.internalResume(); block(w, {});
        const float a0 = w.testModel().seqs[0].mx.c[0].amt, a1 = w.testModel().seqs[1].mx.c[0].amt;
        CHECK(std::fabs(a0 + 0.3f) < 1e-6f, "PS-9 / SS-9: the edit made with a bit change is saved (bit 1 %f, bit 2 %f)", a0, a1);
    }
    // ---- MATRIX: the real save path (no testSaveAll): a mirror edit reaches the project state (advisor check 2026-12-17)
    {
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.set(mxr(0, rSrc), (float)(kSrcLock1 + 1)); block(u, {}); block(u, {});
        u.set(mxr(0, rAmt), -30); block(u, {}); block(u, {}); block(u, {});
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.loadExtraState(st.data(), st.size());
        w.internalResume(); block(w, {});
        const mmx::RowCfg& c = w.testModel().seqs[0].mx.c[0];
        CHECK(c.src == kSrcLock1 + 1 && std::fabs(c.amt + 0.3f) < 1e-6f, "MATRIX: a mirror edit is in the saved project without testSaveAll (src %d amt %f)", c.src, c.amt);
    }
    CHECK(fakepb::procNameCalls == 0, "SS-1: paramBridge name calls from process(): %d", fakepb::procNameCalls);
    // ---- review PB-15 (user 2026-12-19): a lane target follows its track by name; nothing is sent while it is gone ----
    {
        static PbApi a8 = fakepb::api;
        a8.track_count = f8_count; a8.track_name = f8_name;
        setTracks8({{"Drum 001", 1}, {"MIDI 001", 2}, {"Plugin 001", 3}});
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        u.testSetPb(&a8);
        waitWorker(); block(u, {});
        auto settleKeys = [&] { std::this_thread::sleep_for(std::chrono::milliseconds(700)); block(u, {}); };
        const int key = u.testKeys().keyFast(3);   // an assignment to today's track 3 (Plugin 001)
        settleKeys();
        auto sends = [&](int& track) {
            Sequence& q = u.testModel().seqs[0];
            q.count = 0;
            ParamLane& L = q.lane[3];
            L.tgt = fixedT(key, 256, 4096 + 9); L.steps = 4; L.rest = 333; L.val[0] = 100; L.val[1] = 100; L.val[2] = 500; L.val[3] = 500;
            u.internalResume(); block(u, {}); u.testParams_.clear();
            const double d = 64 * 120.0 / 60 / 48000;
            for (double x = 0; x < 0.99; x += d) block(u, {}, x);
            block(u, {}); block(u, {});
            int n = 0; track = 0;
            for (auto& e : u.testParams_) if (e.id == 4096 + 9) { ++n; track = e.track; }
            return n;
        };
        int tr = 0;
        CHECK(sends(tr) > 0 && tr == 3 && u.testKeys().nameOf(key) == "Plugin 001", "PB-15: sends to track 3 (%d)", tr);
        setTracks8({{"Drum 001", 1}, {"Plugin 001", 3}});   // track 2 deleted
        settleKeys();
        CHECK(sends(tr) > 0 && tr == 2, "PB-15: after the delete: track 2 (%d)", tr);
        u.set(kAsSlot, 0); block(u, {}); block(u, {});
        u.testLearn(2, 256, 4096 + 3); block(u, {});
        CHECK(u.testSlotTrack() == key, "PB-15: LEARN stores the key %d (got %d)", key, u.testSlotTrack());
        setTracks8({{"Drum 001", 1}});   // its track deleted
        settleKeys();
        CHECK(sends(tr) == 0, "PB-15: gone: nothing sent (to %d)", tr);
        CHECK(u.testTargetName(fixedT(key, 256, 4096 + 9)).rfind("? Plugin 001", 0) == 0, "PB-15: gone: '%s'", u.testTargetName(fixedT(key, 256, 4096 + 9)).c_str());
        setTracks8({{"Drum 001", 1}, {"Plugin 001", 99}});   // back
        settleKeys();
        CHECK(sends(tr) > 0 && tr == 2, "PB-15: back: track 2 (%d)", tr);
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.testSetPb(&a8);
        setTracks8({{"Plugin 001", 500}, {"Drum 001", 501}});
        w.loadExtraState(st.data(), st.size());
        block(w, {}); std::this_thread::sleep_for(std::chrono::milliseconds(700)); block(w, {});
        CHECK(w.testKeys().trackOf(key) == 1, "PB-15: reloaded: track 1 by name (%d)", w.testKeys().trackOf(key));
    }


    // ---- the PARAM list of a CV track (user 2026-12-28; common/tests/cv_list_test.h) ----
    {
        static PbApi api = fakecv::make(fakepb::api);
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        u.testSetPb(&api);
        waitWorker(); block(u, {});
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        const Sequence& q = u.testModel().seqs[0];
        knob(kAsPopulate, 1); settle(); settle();
        knob(kAsSlot, 0); knob(kAsTrack, fakecv::kTrack); settle();
        CHECK(u.get(kTgtOn) == 0 && u.get(kLayerOn) == 0, "CV list: TARGET and LAYER are hidden");
        mpcq::Qlink<ScalaSeq> ql(u, [&] { block(u, {}); });   // as the MPC turns a Q-Link
        fakecv::Hooks h;
        h.names = [&] { return u.testPrNames(); };
        h.amber = [&] { return u.testPrLit(); };
        h.pick = [&](int k) { u.testPickParam(k); block(u, {}); settle(); };
        h.target = [&] { const Target t = q.lane[0].tgt; return std::array<int, 3>{t.on() ? u.testKeys().trackOf(t.track) : 0, t.inst, t.id}; };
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
            const int row = 0;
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
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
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
        const Target t1 = ScalaSeq::slotTarget(u.testModel().seqs[0], 0);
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
        for (int k = 0; k < 40 && u.testTargetName(ScalaSeq::slotTarget(u.testModel().seqs[0], 0)).rfind("Return", 0) != 0; ++k) { std::this_thread::sleep_for(std::chrono::milliseconds(30)); block(u, {}); }
        settle();
        const Target t2 = ScalaSeq::slotTarget(u.testModel().seqs[0], 0);
        CHECK(u.testTargetName(t2) == "Return 1: AIR Reverb: FxPar 2" && (int)std::lround(u.get(kAsTrack)) == 7, "inserts: LEARN on a return ('%s')", u.testTargetName(t2).c_str());
        // the project
        std::this_thread::sleep_for(std::chrono::milliseconds(750)); block(u, {});
        u.testSaveAll();
        std::vector<uint8_t> st;
        u.saveExtraState(st);
        ScalaSeq w;
        w.internalSetSampleRate(48000); w.internalSetBlockSize(64); w.internalResume();
        w.testSetPb(&a10);
        w.loadExtraState(st.data(), st.size());
        w.internalResume();
        block(w, {}); std::this_thread::sleep_for(std::chrono::milliseconds(750)); block(w, {});
        const Target t3 = ScalaSeq::slotTarget(w.testModel().seqs[0], 0);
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
        ScalaSeq u;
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
        ScalaSeq u;
        u.internalSetSampleRate(48000); u.internalSetBlockSize(64); u.internalResume();
        waitWorker(); block(u, {});
        u.testSetPb(&fakepb::api);
        auto knob = [&](int i, float v) { u.set(i, v); block(u, {}); block(u, {}); };
        auto settle = [&]() { for (int k = 0; k < 4; ++k) { waitWorker(); block(u, {}); } };
        auto first = [&](int i) { std::string t; u.formatValue(i, 0, t); return std::atoi(t.c_str()); };   // "first shown / entries"
        auto still = [&] { for (int k = 0; k < 800; ++k) block(u, {}); };   // 1.07 s of 64 frames at 48 kHz
        mpcq::Qlink<ScalaSeq> q(u, [&] { block(u, {}); block(u, {}); });
        knob(kAsPopulate, 1); settle();
        knob(kAsTrack, 1); knob(kAsTarget, 129); settle();   // a plugin without names: 257 entries
        auto param = [&] { return first(kPrQS); };
        CHECK(mpcq::upAndBack<ScalaSeq>(q, kPrQS, param, 1, 10, 4, still, "Param Scroll"), "Param Scroll: one row per click, both ways");
        CHECK(mpcq::upAndBack<ScalaSeq>(q, kPrPage, param, 10, 5, 2, nullptr, "Param Page"), "Param Page: one page per click, both ways");
        CHECK(mpcq::upAndBack<ScalaSeq>(q, kTrQS, [&] { return first(kTrQS); }, 1, 1, 1, nullptr, "Track Scroll"), "Track Scroll: up and back");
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
        // MATRIX, panel closed: SOURCE, AMT, VIA AMT one step per click, also from an end (AMT 100)
        const int hs = kMxHelp0, ha = kMxHelp0 + 1, hv = kMxHelp0 + 2;
        const int src0 = u.getInt(mxr(0, rSrc));
        CHECK(u.getInt(mxr(0, rAmt)) == 100, "MATRIX row 1: AMT 100");
        CHECK(mpcq::upAndBack<ScalaSeq>(q, hs, [&] { return u.getInt(mxr(0, rSrc)); }, 1, 8, 3, nullptr, "SOURCE"), "MATRIX: SOURCE one step per click, both ways");
        q.click(ha, -30);
        CHECK(mpcq::upAndBack<ScalaSeq>(q, ha, [&] { return u.getInt(mxr(0, rAmt)); }, 1, 10, 4, nullptr, "AMT"), "MATRIX: AMT one step per click, both ways");
        q.click(ha, 30);
        std::string ta, tb;
        u.formatValue(ha, u.get(ha), ta); u.formatValue(mxr(0, rAmt), u.get(mxr(0, rAmt)), tb);
        CHECK(u.getInt(mxr(0, rAmt)) == 100 && ta == tb && ta == "100", "AMT is 100 again, the helper shows it ('%s' '%s')", ta.c_str(), tb.c_str());
        // MATRIX, the TARGET panel open: SOURCE's knob TRACK, AMT's PARAM (AMT is at its end), Q-Link 15 TARGET, VIA AMT's LAYER
        u.set(mxr(0, rOpenTgt), u.getBool(mxr(0, rOpenTgt)) ? 0 : 1); block(u, {}); settle();
        CHECK(u.get(kAsOpen) == 1, "the TARGET panel is open");
        knob(kAsTrack, 1); knob(kAsTarget, 129); settle();
        CHECK(mpcq::upAndBack<ScalaSeq>(q, ha, param, 1, 10, 4, still, "MATRIX PARAM"), "MATRIX panel: PARAM one row per click, both ways, with AMT at 100");
        CHECK(mpcq::upAndBack<ScalaSeq>(q, hs, [&] { return first(kTrQS); }, 1, 1, 1, nullptr, "MATRIX TRACK"), "MATRIX panel: TRACK up and back");
        CHECK(u.getInt(mxr(0, rAmt)) == 100 && u.getInt(mxr(0, rSrc)) == src0, "the row keeps its SOURCE and AMT");
        knob(kAsTrack, 2); knob(kAsTarget, 5); settle();
        CHECK(mpcq::upAndBack<ScalaSeq>(q, mxr(0, rTgtStep), [&] { return u.getInt(kAsTarget); }, 1, 10, 4, nullptr, "MATRIX TARGET"), "MATRIX panel: TARGET one step per click, both ways");
        settle();
        CHECK(u.getBool(kLayerOn), "a drum pad has layers");
        CHECK(mpcq::upAndBack<ScalaSeq>(q, hv, [&] { return u.getInt(kAsLayer); }, 1, 5, 2, nullptr, "MATRIX LAYER"), "MATRIX panel: LAYER one step per click, both ways");
    }
    std::printf(g_fail ? "%d FAILED\n" : "plugin tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
