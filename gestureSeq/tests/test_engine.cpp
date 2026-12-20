// Recorder engine tests for gestureSeq (Mac/Linux build machine, no ALSA). Build + run: sh tests/run.sh
#define GESTURESEQ_TEST 1
#define SEQBUS_NAME "/blackdingus-seqbus-test-gsq"
#include "../src/GestureSeq.cpp"

#include <cstdio>
#include <thread>
#include <cstdlib>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

constexpr double kSr = 44100.0;
constexpr double kStep = 0.25 * 60.0 / 120.0 * kSr;   // samples per 1/16 step at 120 bpm (5512.5)

static mpc::MidiEvent ev3(int status, int ch, int a, int b) { mpc::MidiEvent e; e.size = 3; e.data[0] = (uint8_t)(status | ch); e.data[1] = (uint8_t)a; e.data[2] = (uint8_t)b; return e; }

struct Rig
{
    GestureSeq p;
    double ppq = 0, bpm = 120;
    bool playing = false;
    int frames = 32, tick = 0, sinceCtl = 0;
    Rig() { p.testClock_ = true; p.testOutOn_ = true; }   // sample 0 = song position 0
    void block(std::vector<mpc::MidiEvent> ev = {})
    {
        float l[512] = {}, r[512] = {};
        float* outs[2] = {l, r};
        mpc::ProcessContext ctx;
        ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = frames; ctx.sampleRate = kSr;
        ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
        ctx.transport.valid = true; ctx.transport.playing = playing; ctx.transport.tempoValid = true; ctx.transport.ppqValid = true;
        ctx.transport.bpm = bpm; ctx.transport.ppqPos = ppq;
        p.process(ctx);
        if (playing) ppq += frames * bpm / 60.0 / kSr;
        if (++sinceCtl >= 14) ctl();   // about every 10 ms
    }
    void ctl() { sinceCtl = 0; p.ctlTick(++tick); }
    uint64_t now() const { return p.testSample(); }
    void runTo(double sample) { while ((double)now() < sample) block(); }
    void set(int i, float plain) { p.setNormalised(i, p.param(i).toNormalised(plain)); }
    void press(int i) { p.setNormalised(i, p.getNormalised(i) >= 0.5f ? 0.0f : 1.0f); }   // a toggle button touch
    // a LinnStrument message through the direct input, at sample s (>= the next block's first sample)
    void direct(int a, int b, int c, double s) { p.testDirectAt((uint8_t)a, (uint8_t)b, (uint8_t)c, (uint64_t)s); }
    void directAt(int a, int b, int c, double s) { runTo(s - frames); direct(a, b, c, s); }
    void play(double fromPpq = 0) { playing = true; ppq = fromPpq; }
};

static uint64_t firstOn(const std::vector<GestureSeq::TestOut>& o, int note, uint64_t from)
{
    for (const auto& x : o) if (x.block >= from && (x.m[0] & 0xF0) == 0x90 && x.m[1] == note) return x.block;
    return UINT64_MAX;
}
static int countOn(const std::vector<GestureSeq::TestOut>& o, int note, uint64_t from, uint64_t to)
{
    int n = 0;
    for (const auto& x : o) if (x.block >= from && x.block < to && (x.m[0] & 0xF0) == 0x90 && x.m[1] == note) ++n;
    return n;
}
static bool near(uint64_t got, double want, double tol) { return got != UINT64_MAX && std::fabs((double)got - want) <= tol; }

// REC into an empty sequence (it starts at once, user 2026-12-06); play a note with bend; punch out; returns the REC
// start sample
static double recordOne(Rig& r, double& noteAt)
{
    r.play();
    r.runTo(kStep);
    const double recStart = (double)r.now();                  // the press: REC starts with the next block
    r.press(GestureSeq::kTestRec);
    r.runTo(recStart + 64);
    noteAt = recStart + 1000;
    r.directAt(0xE1, 0, 64 + 1, noteAt - 200);                // pre bend on channel 2 (+128)
    r.directAt(0x91, 60, 100, noteAt);
    r.directAt(0xD1, 50, 0, noteAt + 3000);
    r.directAt(0xE1, 0, 64 + 2, noteAt + 6000);
    r.directAt(0x81, 60, 90, noteAt + 15000);                // real release velocity 90
    r.runTo(recStart + 3.3 * kStep);
    r.press(GestureSeq::kTestRec);                            // punch out at 3.3 steps: length 4
    r.block();
    for (int i = 0; i < 3; ++i) r.ctl();
    return recStart;
}

int main()
{
    setenv("MPC_SCALES_DIR", "/nonexistent-gestureseq", 1);

    // --- 1. REC into an empty sequence: starts at once, punch-out sets the length, the take replays ------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        auto q = r.p.testSeq(0);
        CHECK(q->steps == 4, "REC length 4 steps, got %d", q->steps);
        CHECK(r.p.getInt(GestureSeq::kTestSteps) == 4, "Steps shows 4, got %d", r.p.getInt(GestureSeq::kTestSteps));
        CHECK(q->notes.size() == 1, "one note, got %zu", q->notes.size());
        if (q->notes.size() == 1)
        {
            const gs::Note& n = q->notes[0];
            CHECK(std::fabs(n.start - 1000 / kStep) < 0.01, "note start %.4f", n.start);
            CHECK(std::fabs(n.len - 15000 / kStep) < 0.01, "note length %.4f", n.len);
            CHECK(n.bend == 128 && n.lift == 90 && n.key == 60 && n.ch == 1, "pre bend %d lift %d", n.bend, n.lift);
            CHECK(n.evN == 2, "two events (pressure, bend), got %u", n.evN);
        }
        // the take replays one loop length (4 steps) after it was played
        const uint64_t from = (uint64_t)(noteAt + 100);
        r.runTo(recStart + 9 * kStep);
        const uint64_t at1 = firstOn(r.p.testOut_, 60, from);
        CHECK(near(at1, noteAt + 4 * kStep, 40), "replay at %llu, want %.0f", (unsigned long long)at1, noteAt + 4 * kStep);
        const uint64_t at2 = firstOn(r.p.testOut_, 60, at1 + 100);
        CHECK(near(at2, noteAt + 8 * kStep, 40), "2nd replay at %llu, want %.0f", (unsigned long long)at2, noteAt + 8 * kStep);
        // the note's pre bend goes out before its note-on (same voice)
        int bendBefore = INT_MIN;
        for (const auto& x : r.p.testOut_)
        {
            if (x.block > at1) break;
            if (x.block + 64 >= at1 && (x.m[0] & 0xF0) == 0xE0) bendBefore = (x.m[1] | (x.m[2] << 7)) - 8192;
        }
        CHECK(bendBefore != INT_MIN && bendBefore != 0, "pre bend sent before the replayed note-on (%d)", bendBefore);
    }

    // --- 2. DUB while the MPC plays starts at once (user 2026-12-06) and adds a note; UNDO removes it ----------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.runTo(recStart + 4.5 * kStep);
        r.press(GestureSeq::kTestDub);
        r.block();
        CHECK(r.p.testArmed() == 0 && r.p.testRecMode() == gs::kDub, "DUB started at once (armed %d, mode %d)", r.p.testArmed(), r.p.testRecMode());
        r.runTo(recStart + 8 * kStep + 64);
        CHECK(r.p.testRecMode() == gs::kDub, "DUB running at the loop start");
        const double dubNote = recStart + 9 * kStep;
        r.directAt(0x92, 64, 80, dubNote);
        r.directAt(0x82, 64, 0, dubNote + 2000);
        r.runTo(recStart + 13 * kStep + 2000);                   // one pass later: it plays back while DUB goes on
        const uint64_t back = firstOn(r.p.testOut_, 64, (uint64_t)(dubNote + 100));
        CHECK(near(back, dubNote + 4 * kStep, 60), "dubbed note replays at %llu, want %.0f", (unsigned long long)back, dubNote + 4 * kStep);
        r.press(GestureSeq::kTestDub);                            // punch out
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == 0, "DUB punched out");
        auto q = r.p.testSeq(0);
        CHECK(q->notes.size() == 2, "two notes after DUB, got %zu", q->notes.size());
        r.press(GestureSeq::kTestUndo);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testSeq(0)->notes.size() == 1, "UNDO: one note again, got %zu", r.p.testSeq(0)->notes.size());
        r.press(GestureSeq::kTestUndo);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testSeq(0)->notes.empty(), "UNDO again: the REC take is gone");
    }

    // --- review GS-6: the UNDO copies count; the oldest UNDO step goes when bits + UNDO do not fit the pool ----------
    {
        Rig r;
        auto big = [](int n) { auto s = std::make_shared<gs::Seq>(); s->fad.resize((size_t)n); return s; };
        r.p.testSetSeq(0, big(100000));
        auto b = big(100000), c = big(100000);
        r.p.testPushUndo(b); r.p.testPushUndo(c);
        r.p.testPublish();
        CHECK(r.p.testUndoSize() == 1 && r.p.testUndoAt(0) == c.get(), "GS-6: the oldest UNDO step went (%zu left)", r.p.testUndoSize());
        r.p.testPushUndo(c);   // the same copy twice counts once
        r.p.testPublish();
        CHECK(r.p.testUndoSize() == 2, "GS-6: one copy in two UNDO steps counts once (%zu)", r.p.testUndoSize());
    }
    // --- review GS-4: a long DUB with more notes than the take buffer holds goes on (the store has room) --------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);   // a 4-step take
        r.frames = 256;
        r.press(GestureSeq::kTestDub);
        r.runTo(recStart + 4 * kStep + 64);
        const double pass = 4 * kStep, t0 = recStart + 4 * kStep;
        int passes = 0;
        for (int k = 0; k < 90 && r.p.testRecMode() == gs::kDub; ++k, ++passes)
            for (int j = 0; j < 200; ++j)
            {
                const double at = t0 + k * pass + 300 + j * 100;
                r.directAt(0x92, 61 + j % 40, 100, at);
                r.directAt(0x82, 61 + j % 40, 0, at + 50);
            }
        CHECK(passes == 90 && r.p.testRecMode() == gs::kDub, "GS-4: DUB goes on past the take buffer size (%d passes, mode %d)", passes, r.p.testRecMode());
        r.runTo(t0 + 90 * pass - 500);   // the last pass ends before the punch-out
        r.press(GestureSeq::kTestDub);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        size_t got = 0;
        bool sane = true;
        for (const gs::Note& n : r.p.testSeq(0)->notes)
            if (n.key >= 61 && n.key < 101) { ++got; sane = sane && n.start >= 0 && n.start < 4.0f && n.len > 0 && n.len < 0.1f; }
        CHECK(got == 18000 && sane, "GS-4: all 18000 notes arrive, each with its own time and length (%zu, sane %d)", got, (int)sane);
    }
    // --- review GS-7: segments dropped because the ring was full (control thread stalled) give their room back --------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);   // a 4-step take
        r.frames = 512;
        r.press(GestureSeq::kTestDub);
        r.runTo(recStart + 4 * kStep + 64);
        const double pass = 4 * kStep;
        double t0 = recStart + 4 * kStep;
        for (int k = 0; k < 300; ++k)   // 300 passes, one short note each, no control pass
        {
            r.sinceCtl = -1000000;
            r.directAt(0x92, 70, 100, t0 + k * pass + 2000);
            r.sinceCtl = -1000000;
            r.directAt(0x82, 70, 0, t0 + k * pass + 4000);
        }
        r.sinceCtl = -1000000;
        r.runTo(t0 + 300 * pass + 6000);
        for (int i = 0; i < 4; ++i) r.ctl();
        CHECK(r.p.testPending() <= 1, "GS-7: after the merge nothing dropped stays counted (%llu pending)", (unsigned long long)r.p.testPending());
        r.block();
        std::string st; r.p.formatValue(kSeqStatus, 0, st);
        CHECK(st.find("Memory full") != std::string::npos && r.p.testRecMode() == 0, "GS-7: recording stopped, status Memory full ('%s', mode %d)", st.c_str(), r.p.testRecMode());
    }
    // --- review GS-3: DUB passes with nothing played do not merge and republish the bit ------------------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.press(GestureSeq::kTestDub);
        r.runTo(recStart + 8 * kStep + 64);
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == gs::kDub, "GS-3: DUB running");
        const uint32_t uid0 = r.p.testSeq(0)->uid;
        r.runTo(recStart + 8 * kStep + 3 * 12 * kStep + 64);   // three empty passes
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testSeq(0)->uid == uid0, "GS-3: no merge for empty DUB passes (uid %u -> %u)", uid0, r.p.testSeq(0)->uid);
        r.press(GestureSeq::kTestDub);   // punch out: the last pass still makes its UNDO step
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == 0, "GS-3: DUB ended");
    }
    // --- 3. DUB: a note held over the loop end is cut there and goes on as a new note from step 1 ------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.press(GestureSeq::kTestDub);
        r.runTo(recStart + 8 * kStep + 64);
        CHECK(r.p.testRecMode() == gs::kDub, "DUB running");
        r.directAt(0x93, 67, 100, recStart + 11 * kStep);       // 3 steps into the pass
        r.runTo(recStart + 13 * kStep);                          // held over the loop end (12 steps)
        r.directAt(0x83, 67, 0, recStart + 13 * kStep);
        r.runTo(recStart + 14 * kStep);
        r.press(GestureSeq::kTestDub);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        auto q = r.p.testSeq(0);
        int cut = 0, cont = 0;
        for (const gs::Note& n : q->notes)
        {
            if (n.key != 67) continue;
            if (std::fabs(n.start - 3) < 0.02 && std::fabs(n.start + n.len - 4) < 0.02) ++cut;
            if (n.start < 0.01 && std::fabs(n.len - 1) < 0.02) ++cont;
        }
        CHECK(cut == 1 && cont == 1, "cut %d continued %d (notes %zu)", cut, cont, q->notes.size());
    }

    // --- 4. REC -> DUB at once (classic overdub); held note continues; the REC take keeps its length -------------
    {
        Rig r;
        r.play();
        r.runTo(kStep);
        const double recStart = (double)r.now();   // REC starts at once (user 2026-12-06)
        r.press(GestureSeq::kTestRec);
        r.runTo(recStart + 64);
        r.directAt(0x91, 62, 100, recStart + 2 * kStep);
        r.runTo(recStart + 5.5 * kStep);
        r.press(GestureSeq::kTestDub);                            // REC punches out (length 6), DUB starts now
        r.block();
        CHECK(r.p.testRecMode() == gs::kDub, "DUB started at once");
        CHECK(r.p.getInt(GestureSeq::kTestRec) == 0 && r.p.getInt(GestureSeq::kTestDub) == 1, "buttons: Rec off, Dub on");
        r.directAt(0x81, 62, 0, recStart + 6.5 * kStep);
        r.runTo(recStart + 7 * kStep);
        r.press(GestureSeq::kTestDub);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        auto q = r.p.testSeq(0);
        CHECK(q->steps == 6, "REC length 6, got %d", q->steps);
        int a = 0, b = 0;
        for (const gs::Note& n : q->notes)
        {
            if (std::fabs(n.start - 2) < 0.02 && std::fabs(n.start + n.len - 5.5) < 0.02) ++a;   // REC part
            if (std::fabs(n.start - 5.5) < 0.02 && std::fabs(n.len - 0.5) < 0.02) ++b;           // continued in DUB
        }
        CHECK(a == 1 && b == 1, "REC part %d, DUB continuation %d (notes %zu)", a, b, q->notes.size());
    }

    // --- 5. live wins: a live note steals a loop voice; a loop note with no free voice is dropped -----------------
    {
        Rig r;
        r.set(GestureSeq::kTestVoices, 1);
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        // a live note held over the next replay: the loop note is dropped
        r.directAt(0x95, 72, 100, recStart + 7 * kStep);
        const uint64_t from = (uint64_t)(recStart + 7 * kStep + 100);
        r.runTo(recStart + 8.5 * kStep);
        CHECK(countOn(r.p.testOut_, 60, from, r.now()) == 0, "loop note dropped while live holds the only voice");
        r.directAt(0x85, 72, 0, recStart + 8.5 * kStep);
        // the next replay sounds; a live note during it steals its voice
        r.runTo(recStart + 12 * kStep + 2000);
        CHECK(countOn(r.p.testOut_, 60, (uint64_t)(recStart + 12 * kStep), r.now()) == 1, "loop note sounds again");
        r.directAt(0x95, 74, 100, recStart + 12 * kStep + 3000);
        r.runTo(recStart + 12 * kStep + 4000);
        CHECK(countOn(r.p.testOut_, 74, (uint64_t)(recStart + 12 * kStep), r.now()) == 1, "live note took the voice");
    }

    // --- 6. the MPC's Stop during REC punches out and keeps the take --------------------------------------------
    {
        Rig r;
        r.play();
        r.runTo(kStep);
        const double rs0 = (double)r.now();   // REC starts at once (user 2026-12-06)
        r.press(GestureSeq::kTestRec);
        r.runTo(rs0 + 64);
        r.directAt(0x91, 60, 100, rs0 + 1000);
        r.runTo(rs0 + 2.5 * kStep);
        r.playing = false;
        r.block(); r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == 0, "stopped: not recording");
        auto q = r.p.testSeq(0);
        CHECK(q->steps == 3 && q->notes.size() == 1, "kept: steps %d notes %zu", q->steps, q->notes.size());
    }

    // --- 7. REC armed while stopped: starts with the MPC; status texts -------------------------------------------
    {
        Rig r;
        r.block();
        r.press(GestureSeq::kTestRec);
        r.block();
        r.ctl();
        CHECK(r.p.testText(GestureSeq::kTestSeqStatus) == "REC armed: starts with the MPC", "status '%s'", r.p.testText(GestureSeq::kTestSeqStatus).c_str());
        r.play(0);
        r.block();
        CHECK(r.p.testRecMode() == gs::kRec, "REC started with the MPC");
        r.ctl();
        CHECK(r.p.testText(GestureSeq::kTestSeqStatus).empty(), "status cleared");
    }

    // --- 8. Snap: a note start goes to the nearest step; the take end wraps to step 1 ---------------------------
    {
        Rig r;
        r.set(GestureSeq::kTestSnap, 1);
        r.play();
        r.runTo(kStep);
        const double rs = (double)r.now();   // REC starts at once (user 2026-12-06)
        r.press(GestureSeq::kTestRec);
        r.runTo(rs + 64);
        r.directAt(0x91, 60, 100, rs + 1.6 * kStep);
        r.directAt(0x81, 60, 0, rs + 1.9 * kStep);
        r.directAt(0x92, 62, 100, rs + 3.8 * kStep);
        r.directAt(0x82, 62, 0, rs + 3.9 * kStep);
        r.runTo(rs + 3.95 * kStep);
        r.press(GestureSeq::kTestRec);   // length 4
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        auto q = r.p.testSeq(0);
        bool a = false, b = false;
        for (const gs::Note& n : q->notes)
        {
            if (n.key == 60) a = std::fabs(n.start - 2) < 1e-4 && std::fabs(n.len - 0.3) < 0.02;
            if (n.key == 62) b = n.start == 0;
        }
        CHECK(a && b && q->steps == 4, "snapped starts (notes %zu, steps %d)", q->notes.size(), q->steps);
    }

    // --- 9. a sequence note (track ch 1, note 61) switches at once and the sequence starts there -----------------
    {
        Rig r;
        double noteAt;
        recordOne(r, noteAt);
        r.p.setNormalised(GestureSeq::kTestInput, 1.0f);   // Track input
        r.block();
        mpc::MidiEvent e = ev3(0x90, 0, 61, 100);
        e.sampleOffset = 5;
        r.block({e});
        CHECK(r.p.testEng() == 1 && r.p.getInt(GestureSeq::kTestSequence) == 2, "sequence 2 playing (eng %d)", r.p.testEng());
        // back to sequence 1 by note 60: its take starts there
        mpc::MidiEvent e2 = ev3(0x90, 0, 60, 100);
        r.runTo(r.now() + 1000);
        const uint64_t at = r.now();
        r.block({e2});
        r.runTo(at + 2000);
        CHECK(near(firstOn(r.p.testOut_, 60, at), at + 1000, 40), "sequence 1 starts at the note: replay at %llu, want %llu",
              (unsigned long long)firstOn(r.p.testOut_, 60, at), (unsigned long long)(at + 1000));
    }

    // --- 9b. seqSwitch: a bus command switches as a sequence note does; the notes still work ---------------------
    {
        shm_unlink(SEQBUS_NAME);
        Rig r;
        double noteAt;
        recordOne(r, noteAt);
        seqbus::Bus* b = seqbus::open();
        bool joined = false;
        for (int i = 0; i < 2000 && b && !joined; ++i) { r.block(); joined = seqbus::count(b, seqbus::nowNs(), 1000000000LL) >= 1; }
        CHECK(joined, "seqSwitch: gestureSeq takes a slot and is counted");
        seqbus::Cmd c; c.writer = 7; c.kind = seqbus::kNow; c.seq = 1;
        if (b) seqbus::post(b, c);
        r.block();
        CHECK(r.p.testEng() == 1 && r.p.getInt(GestureSeq::kTestSequence) == 2, "seqSwitch NOW: sequence 2 playing (eng %d)", r.p.testEng());
        // AT: back to sequence 1 at a song position; its take starts there (the note is 1000 samples after the take start)
        const double qps = r.bpm / 60.0 / kSr;
        const double atPpq = std::ceil((r.ppq + 0.25) * 100) / 100;
        const double atSmp = std::ceil(atPpq / qps - 1e-6);
        c.kind = seqbus::kAt; c.seq = 0; c.ppq = atPpq;
        if (b) seqbus::post(b, c);
        r.runTo(atSmp + 2000);
        CHECK(r.p.testEng() == 0 && r.p.getInt(GestureSeq::kTestSequence) == 1, "seqSwitch AT: sequence 1 playing (eng %d)", r.p.testEng());
        CHECK(near(firstOn(r.p.testOut_, 60, (uint64_t)atSmp - 64), atSmp + 1000, 40), "seqSwitch AT: replay at %llu, want %.0f",
              (unsigned long long)firstOn(r.p.testOut_, 60, (uint64_t)atSmp - 64), atSmp + 1000);
        r.p.setNormalised(GestureSeq::kTestInput, 1.0f);   // Track input: the sequence notes still work
        r.block({ev3(0x90, 0, 61, 100)});
        CHECK(r.p.testEng() == 1, "a sequence note still switches after a seqSwitch command");
        seqbus::unmap(b);
    }

    // --- 10. state round trip -------------------------------------------------------------------------------------
    {
        Rig r;
        double noteAt;
        recordOne(r, noteAt);
        std::vector<uint8_t> st;
        r.p.saveExtraState(st);
        Rig r2;
        r2.p.loadExtraState(st.data(), st.size());
        r2.ctl();
        auto a = r.p.testSeq(0), b = r2.p.testSeq(0);
        bool same = a->steps == b->steps && a->notes.size() == b->notes.size() && a->evs.size() == b->evs.size();
        for (size_t i = 0; same && i < a->notes.size(); ++i)
            same = a->notes[i].start == b->notes[i].start && a->notes[i].len == b->notes[i].len && a->notes[i].bend == b->notes[i].bend
                && a->notes[i].lift == b->notes[i].lift && a->notes[i].evN == b->notes[i].evN;
        for (size_t i = 0; same && i < a->evs.size(); ++i) same = a->evs[i].dt == b->evs[i].dt && a->evs[i].st == b->evs[i].st && a->evs[i].d2 == b->evs[i].d2;
        CHECK(same, "state round trip");
        std::vector<uint8_t> st2;
        r2.p.saveExtraState(st2);
        CHECK(st2 == st, "saved again: same bytes (%zu / %zu)", st2.size(), st.size());
        // broken data keeps what the plugin has
        std::vector<uint8_t> bad = st;
        bad.resize(bad.size() - 3);
        Rig r3;
        r3.p.loadExtraState(bad.data(), bad.size());
        r3.ctl();
        CHECK(r3.p.testSeq(0)->notes.empty(), "broken state: sequences unchanged");
    }

    // --- 11. UNDO while recording discards the take; the old take plays again ---------------------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.press(GestureSeq::kTestRec);                         // REC again: arms for the next loop start (8 steps)
        r.runTo(recStart + 8 * kStep + 64);
        CHECK(r.p.testRecMode() == gs::kRec, "second REC running");
        r.directAt(0x92, 70, 100, recStart + 8.5 * kStep);
        r.runTo(recStart + 9 * kStep);
        r.press(GestureSeq::kTestUndo);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == 0, "UNDO stopped REC");
        auto q = r.p.testSeq(0);
        CHECK(q->notes.size() == 1 && q->notes[0].key == 60 && q->steps == 4, "old take kept (notes %zu)", q->notes.size());
        r.directAt(0x82, 70, 0, recStart + 9.2 * kStep);
        r.runTo(recStart + 13 * kStep);
        CHECK(countOn(r.p.testOut_, 60, (uint64_t)(recStart + 9 * kStep), r.now()) >= 1, "old take plays again");
    }

    // --- 12. fader lanes: REC records the moves; DUB replaces a moved fader's lane from the first move -----------
    {
        Rig r;
        r.play();
        r.runTo(kStep);
        const double rs = (double)r.now();   // REC starts at once (user 2026-12-06)
        r.press(GestureSeq::kTestRec);
        r.runTo(rs + 64);
        r.directAt(0xB0, 1, 10, rs + 0.5 * kStep);
        r.directAt(0xB0, 1, 20, rs + 1.5 * kStep);
        r.directAt(0xB0, 1, 30, rs + 2.5 * kStep);
        r.directAt(0xB0, 2, 99, rs + 2.5 * kStep);
        r.runTo(rs + 3.5 * kStep);
        r.press(GestureSeq::kTestRec);                          // length 4
        r.block();
        r.press(GestureSeq::kTestDub);                          // starts at once (3.5); F1 is first moved at 1.0
        r.runTo(rs + 4 * kStep + 64);
        r.directAt(0xB0, 1, 77, rs + 5.0 * kStep);              // F1 moved at position 1.0
        r.runTo(rs + 7.8 * kStep);
        r.press(GestureSeq::kTestDub);                          // punch out at 3.8
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        auto q = r.p.testSeq(0);
        std::string got;
        for (const gs::FaderEv& e : q->fad) { char b[32]; std::snprintf(b, sizeof b, "%d:%.1f=%d ", e.f, e.t, e.val); got += b; }
        CHECK(got == "0:0.5=10 0:1.0=77 1:2.5=99 ", "F1 replaced from 1.0 to the punch-out; F2 kept: '%s'", got.c_str());
    }

    // --- 13. maximum length: REC stops at 1024 steps and says so --------------------------------------------------
    {
        Rig r;
        r.frames = 512;
        r.set(GestureSeq::kTestRate, 0);   // 1/32
        r.play();
        r.block();
        r.press(GestureSeq::kTestRec);
        const double step32 = kStep / 2;
        r.runTo(step32 * 1030);
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == 0, "REC stopped at the maximum");
        CHECK(r.p.testSeq(0)->steps == 1024, "length 1024, got %d", r.p.testSeq(0)->steps);
        CHECK(r.p.testText(GestureSeq::kTestSeqStatus) == "Max length: recording stopped", "status '%s'", r.p.testText(GestureSeq::kTestSeqStatus).c_str());
    }

    // --- 14. memory full: recording stops, the take is kept, the status says so -------------------------------
    {
        Rig r;
        r.frames = 512;
        r.play();
        r.block();
        r.press(GestureSeq::kTestRec);
        r.runTo(kStep + 600);
        r.direct(0x91, 60, 100, (double)r.now());
        r.block();
        int sent = 0;
        while (r.p.testRecMode() == gs::kRec && sent < 400000)
        {
            for (int k = 0; k < 900; ++k, ++sent) r.direct(0xD1, (sent % 120) + 1, 0, (double)r.now());
            r.block();
            if (r.p.testRecMode() == gs::kRec) r.ctl();
        }
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == 0, "REC stopped when the pool was full (%d sent)", sent);
        CHECK(r.p.testText(GestureSeq::kTestSeqStatus) == "Memory full: recording stopped", "status '%s'", r.p.testText(GestureSeq::kTestSeqStatus).c_str());
        const auto q = r.p.testSeq(0);
        CHECK(q->used() <= gs::kPool && q->used() > gs::kPool - 1000, "pool used %u", q->used());
    }

    // --- 15. a jump (locate) while playing: the take follows the song grid; idle with no take: nothing plays ----
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        (void)recStart;
        r.ppq = 8.0;   // locate to bar 3 (anchor 0: 32 steps = 8 whole loops of 4 steps)
        const uint64_t at = r.now();
        r.runTo(at + 4 * kStep + 100);
        const uint64_t on = firstOn(r.p.testOut_, 60, at);
        CHECK(near(on, at + 1000, 40), "after the jump the note plays at grid position 0.18: %llu want %llu",
              (unsigned long long)on, (unsigned long long)(at + 1000));
    }

    // --- 16. a jump during DUB: a held note is cut at the jump and goes on from the new position ---------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.press(GestureSeq::kTestDub);
        r.runTo(recStart + 8 * kStep + 64);
        r.directAt(0x93, 67, 100, recStart + 9 * kStep);          // loop position 1
        r.runTo(recStart + 10 * kStep);                            // held to position 2
        r.ppq = 16.0 + 0.25 * 2.5;                                 // locate: song step 66.5 = loop position 2.5
        r.block();
        r.directAt(0x83, 67, 0, r.now() + 0.5 * kStep);            // released at position 3
        r.runTo(r.now() + 0.6 * kStep);
        r.press(GestureSeq::kTestDub);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        int cut = 0, cont = 0;
        for (const gs::Note& n : r.p.testSeq(0)->notes)
        {
            if (n.key != 67) continue;
            if (std::fabs(n.start - 1) < 0.02 && std::fabs(n.start + n.len - 2) < 0.03) ++cut;
            if (std::fabs(n.start - 2.5) < 0.03 && std::fabs(n.start + n.len - 3) < 0.03) ++cont;
        }
        CHECK(cut == 1 && cont == 1, "jump in DUB: cut %d continued %d", cut, cont);
    }

    // --- 17. the Sequence knob during DUB: DUB punches out at the next bar line (song step 16 = ppq 4), then the
    //         sequence changes (user 2026-12-15; was: at the loop end) --------------------------------------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.press(GestureSeq::kTestDub);
        r.runTo(recStart + 8 * kStep + 64);
        r.set(GestureSeq::kTestSequence, 2);
        r.runTo(15.5 * kStep);   // past the loop end at song step 13 (the old switch point)
        CHECK(r.p.testRecMode() == gs::kDub && r.p.testEng() == 0, "still dubbing sequence 1 before the bar line");
        r.runTo(16 * kStep + 64);
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testRecMode() == 0 && r.p.testEng() == 1, "bar line: DUB punched out (%d), sequence 2 plays (%d)", r.p.testRecMode(), r.p.testEng());
        CHECK(r.p.getInt(GestureSeq::kTestDub) == 0, "Dub button off");
        CHECK(r.p.getInt(GestureSeq::kTestSteps) == gs::kDefSteps, "Steps shows sequence 2 (%d)", r.p.getInt(GestureSeq::kTestSteps));
    }

    // the MPC sequence loops back to song position 0 every loopQ quarter notes (a jump the plugin sees)
    auto runLoop = [](Rig& r, double until, double loopQ) { while ((double)r.now() < until) { r.block(); if (r.ppq >= loopQ) r.ppq -= loopQ; } };
    const double kStepQ = 0.25;   // 1/16

    // --- 18. (MPC, measured) the MPC loop is shorter than the take (3 < 4 steps): DUB records at once anyway; the -----
    // loop-back that cuts the bit shows "MPC loop cut the bit" until the next press
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        runLoop(r, recStart + 9 * kStep, 3 * kStepQ + 0.2);
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testText(GestureSeq::kTestSeqStatus) == "MPC loop cut the bit", "status '%s'", r.p.testText(GestureSeq::kTestSeqStatus).c_str());
        r.press(GestureSeq::kTestDub);
        r.block();
        r.ctl();
        CHECK(r.p.testRecMode() == gs::kDub, "DUB records although the loop end never comes (mode %d)", r.p.testRecMode());
        CHECK(r.p.testText(GestureSeq::kTestSeqStatus).empty(), "the press cleared the status ('%s')", r.p.testText(GestureSeq::kTestSeqStatus).c_str());
        const double t = (double)r.now() + 0.3 * kStep;
        while ((double)r.now() < t - r.frames) r.block();
        r.direct(0x93, 67, 100, t);
        while ((double)r.now() < t + 0.5 * kStep - r.frames) r.block();
        r.direct(0x83, 67, 0, t + 0.5 * kStep);
        r.runTo(t + kStep);
        r.press(GestureSeq::kTestDub);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        int got = 0;
        for (const gs::Note& n : r.p.testSeq(0)->notes) if (n.key == 67) ++got;
        CHECK(r.p.testRecMode() == 0 && got == 1, "the dubbed note is in the sequence (%d)", got);
    }

    // --- 19. MPC Jump = Ignore: loop-backs do not move the loop; the take replays every 4 steps by its own clock -----
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.set(GestureSeq::kTestMpcJump, 1);
        const uint64_t from = (uint64_t)(recStart + 4 * kStep);
        runLoop(r, recStart + 17 * kStep, 3 * kStepQ + 0.2);
        int ok = 0;
        for (int k = 1; k <= 4; ++k)
            if (countOn(r.p.testOut_, 60, (uint64_t)(noteAt + 4 * k * kStep - 60), (uint64_t)(noteAt + 4 * k * kStep + 60)) == 1) ++ok;
        CHECK(ok == 4 && countOn(r.p.testOut_, 60, from, r.now()) == 4, "replays every 4 steps through loop-backs (%d on time, %d in all)",
              ok, countOn(r.p.testOut_, 60, from, r.now()));
        for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testText(GestureSeq::kTestSeqStatus).empty(), "Ignore: no cut status ('%s')", r.p.testText(GestureSeq::kTestSeqStatus).c_str());
    }

    // --- 20. MPC Jump = Ignore: every MPC Play starts the loop at step 1, wherever the song starts -------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.set(GestureSeq::kTestMpcJump, 1);
        r.playing = false;
        r.block(); r.block();
        r.play(2.1);                                            // song position 8.4 steps: Reset would start at step 0.4
        const double start = (double)r.now();
        r.runTo(start + 2 * kStep);
        const uint64_t at = firstOn(r.p.testOut_, 60, (uint64_t)start);
        CHECK(near(at, start + (noteAt - recStart), 60), "note at %llu, want %.0f (step 1 at Play)", (unsigned long long)at, start + (noteAt - recStart));
    }

    // --- 21. REC on a sequence with notes and REC during DUB start at once (user 2026-12-06) -------------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.runTo(recStart + 5.2 * kStep);
        r.press(GestureSeq::kTestRec);
        r.block();
        CHECK(r.p.testRecMode() == gs::kRec && r.p.testArmed() == 0, "REC at once on a sequence with notes (mode %d)", r.p.testRecMode());
        r.runTo(recStart + 7.3 * kStep);
        r.press(GestureSeq::kTestDub);                            // REC -> DUB
        r.block();
        r.runTo(recStart + 8.1 * kStep);
        r.press(GestureSeq::kTestRec);                            // DUB -> REC at once
        r.block();
        CHECK(r.p.testRecMode() == gs::kRec && r.p.getInt(GestureSeq::kTestDub) == 0 && r.p.getInt(GestureSeq::kTestRec) == 1,
              "REC during DUB at once (mode %d)", r.p.testRecMode());
    }

    // --- 22. DUB at once takes in a live note held at the press, from the press position ---------------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.directAt(0x93, 67, 100, recStart + 5 * kStep);
        r.runTo(recStart + 5.5 * kStep);
        const double press = (double)r.now();
        r.press(GestureSeq::kTestDub);
        r.block();
        r.directAt(0x83, 67, 0, press + kStep);
        r.runTo(press + 1.5 * kStep);
        r.press(GestureSeq::kTestDub);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        int got = 0;
        for (const gs::Note& n : r.p.testSeq(0)->notes) if (n.key == 67 && std::fabs(n.len - 1.0) < 0.03) ++got;
        CHECK(got == 1, "the held note is recorded from the press, 1 step long (%d)", got);
    }

    // --- 23. REC at once also takes in a held live note: it starts at step 1 of the take ----------------------------
    {
        Rig r;
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        r.directAt(0x93, 67, 100, recStart + 5 * kStep);
        r.runTo(recStart + 5.5 * kStep);
        const double press = (double)r.now();
        r.press(GestureSeq::kTestRec);
        r.block();
        r.directAt(0x83, 67, 0, press + kStep);
        r.runTo(press + 2.5 * kStep);
        r.press(GestureSeq::kTestRec);
        r.block();
        for (int i = 0; i < 3; ++i) r.ctl();
        int got = 0;
        for (const gs::Note& n : r.p.testSeq(0)->notes) if (n.key == 67 && n.start < 0.01 && std::fabs(n.len - 1.0) < 0.03) ++got;
        CHECK(got == 1, "the held note starts the take at step 1, 1 step long (%d)", got);
    }

    // --- 24. BEG TRIM: the REC take starts at its first note; the length is the rest; the loop goes on (no jump) ----
    {
        Rig r;
        r.set(GestureSeq::kTestBegTrim, 1);
        double noteAt;
        const double recStart = recordOne(r, noteAt);
        const double o = 1000 / kStep;                       // the first note's start in the take
        const int L = (int)std::ceil(3.3 - o - 1e-6);         // punch-out at 3.3 steps
        auto q = r.p.testSeq(0);
        CHECK(q->steps == L, "trimmed length %d, got %d", L, q->steps);
        CHECK(q->notes.size() == 1 && q->notes[0].start < 1e-4 && std::fabs(q->notes[0].len - 15000 / kStep) < 0.01 && q->notes[0].evN == 2,
              "the note at step 1, length and events kept (%.4f)", q->notes.empty() ? -1.0 : q->notes[0].start);
        // no jump: the note replays one trimmed length after it was played, then again
        const uint64_t from = (uint64_t)(noteAt + 100);
        r.runTo(recStart + 10 * kStep);
        const uint64_t at1 = firstOn(r.p.testOut_, 60, from);
        CHECK(near(at1, noteAt + L * kStep, 40), "trim replay at %llu, want %.0f", (unsigned long long)at1, noteAt + L * kStep);
        const uint64_t at2 = firstOn(r.p.testOut_, 60, at1 + 100);
        CHECK(near(at2, noteAt + 2 * L * kStep, 40), "trim 2nd replay at %llu, want %.0f", (unsigned long long)at2, noteAt + 2 * L * kStep);
    }

    // --- 25. BITS page (user 2026-12-15): PASTE mode into another bit (no switch); a bit button switches at the next
    //         bar line, the new bit at its step 1; blue / amber; stopped: at once ----------------------------------------
    {
        using G = GestureSeq;
        Rig r;
        double noteAt;
        recordOne(r, noteAt);                                      // bit 1: note 60, 1000 samples into its 4-step loop
        auto ctl3 = [&] { r.block(); for (int i = 0; i < 3; ++i) r.ctl(); r.block(); r.ctl(); };   // the display follows one control step after the audio block
        r.press(G::kTestSeqCopy); ctl3();
        r.press(G::kTestSeqPaste); ctl3();
        r.set(G::kTestBitPick, 2); ctl3();
        CHECK(r.p.testSeq(1)->notes.size() == 1 && r.p.testEng() == 0 && r.p.getInt(G::kTestSequence) == 1 && r.p.getInt(G::kTestBitWait) == 0
              && r.p.getInt(G::kTestBitPick) == 0, "PASTE mode: bit 2 has the copy; no switch (eng %d)", r.p.testEng());
        r.press(G::kTestSeqPaste); ctl3();
        CHECK(!r.p.getBool(G::kTestSeqPaste), "PASTE mode off");
        r.runTo(18 * kStep);
        r.set(G::kTestBitPick, 2); ctl3();
        CHECK(r.p.getInt(G::kTestSequence) == 2 && r.p.testEng() == 0 && r.p.getInt(G::kTestBitWait) == 2 && r.p.getInt(G::kTestBitCur) == 0,
              "a bit button: bit 2 edited, waits (blue %d), bit 1 plays (amber %d)", r.p.getInt(G::kTestBitWait), r.p.getInt(G::kTestBitCur));
        r.runTo(31 * kStep);
        CHECK(r.p.testEng() == 0, "bit 1 plays until the bar line (no switch at its loop end)");
        r.runTo(32 * kStep + 2000); ctl3();
        CHECK(r.p.testEng() == 1 && r.p.getInt(G::kTestBitCur) == 1 && r.p.getInt(G::kTestBitWait) == 0, "bar line: bit 2 plays (amber), nothing waits");
        CHECK(near(firstOn(r.p.testOut_, 60, (uint64_t)(32 * kStep) - 64), 32 * kStep + 1000, 40), "bit 2 starts at the bar line at step 1: note at %llu, want %.0f",
              (unsigned long long)firstOn(r.p.testOut_, 60, (uint64_t)(32 * kStep) - 64), 32 * kStep + 1000);
        r.playing = false; ctl3();
        r.set(G::kTestBitPick, 1); ctl3();
        CHECK(r.p.testEng() == 0 && r.p.getInt(G::kTestBitCur) == 0 && r.p.getInt(G::kTestBitWait) == 0, "stopped: a bit button switches at once");
        // CLEAR mode on the playing bit while another bit waits: the playing bit is empty at once, bit 2 still waits
        r.play(0);
        const double s0 = (double)r.now();
        r.runTo(s0 + 4 * kStep);
        r.set(G::kTestBitPick, 2); ctl3();
        r.press(G::kTestSeqClear); ctl3();
        r.set(G::kTestBitPick, 1); ctl3();
        const uint64_t tc = r.now();
        r.runTo(s0 + 15.9 * kStep);
        CHECK(r.p.testEng() == 0 && r.p.getInt(G::kTestSequence) == 2 && r.p.getInt(G::kTestBitWait) == 2 && r.p.testSeq(0)->notes.empty()
              && countOn(r.p.testOut_, 60, tc + 64, (uint64_t)(s0 + 15.9 * kStep)) == 0,
              "CLEAR mode on the amber bit while bit 2 waits: bit 1 empty at once, bit 2 still waits");
        r.runTo(s0 + 16 * kStep + 2000);
        CHECK(r.p.testEng() == 1, "then bit 2 starts at the bar line");
        r.press(G::kTestSeqClear); ctl3();
    }

    // --- 26. BITS page: a seqSwitch command that waits for its time shows blue -------------------------------------
    {
        using G = GestureSeq;
        shm_unlink(SEQBUS_NAME);
        Rig r;
        double noteAt;
        recordOne(r, noteAt);
        seqbus::Bus* b = seqbus::open();
        bool joined = false;
        for (int i = 0; i < 2000 && b && !joined; ++i) { r.block(); joined = seqbus::count(b, seqbus::nowNs(), 1000000000LL) >= 1; }
        seqbus::Cmd c; c.writer = 7; c.kind = seqbus::kAt; c.seq = 2; c.ppq = std::ceil(r.ppq) + 4.0;
        const double atSmp = c.ppq / (r.bpm / 60.0 / kSr);
        if (b) seqbus::post(b, c);
        r.block(); for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.getInt(G::kTestBitWait) == 3 && r.p.getInt(G::kTestBitCur) == 0, "a seqSwitch command that waits: bit 3 blue (%d)", r.p.getInt(G::kTestBitWait));
        r.runTo(atSmp + 200); for (int i = 0; i < 3; ++i) r.ctl();
        CHECK(r.p.testEng() == 2 && r.p.getInt(G::kTestBitCur) == 2 && r.p.getInt(G::kTestBitWait) == 0, "the seqSwitch command at its time: bit 3 amber");
        seqbus::unmap(b);
    }

    // --- 27. PASTE / CLEAR modes: the playing bit changes at once; the modes exclude each other; CLEAR keeps the
    //         bit's Steps; the modes come back as saved ----------------------------------------------------------------
    {
        using G = GestureSeq;
        Rig r;
        double noteAt;
        recordOne(r, noteAt);
        auto ctl3 = [&] { r.block(); for (int i = 0; i < 3; ++i) r.ctl(); r.block(); r.ctl(); };   // the display follows one control step after the audio block
        r.press(G::kTestSeqCopy); ctl3();
        r.press(G::kTestSeqClear); ctl3();
        r.set(G::kTestBitPick, 1); ctl3();
        const uint64_t t0 = r.now();
        r.runTo(t0 + 8 * kStep);
        CHECK(r.p.testSeq(0)->notes.empty() && r.p.testSeq(0)->steps == 4 && countOn(r.p.testOut_, 60, t0 + 64, t0 + 8 * kStep) == 0,
              "CLEAR mode: the playing bit is empty at once, its 4 Steps kept (%d)", r.p.testSeq(0)->steps);
        r.press(G::kTestSeqPaste); ctl3();
        CHECK(r.p.getBool(G::kTestSeqPaste) && !r.p.getBool(G::kTestSeqClear), "PASTE mode on switches CLEAR mode off");
        r.set(G::kTestBitPick, 1); ctl3();
        const uint64_t t1 = r.now();
        r.runTo(t1 + 4 * kStep + 2000);
        CHECK(countOn(r.p.testOut_, 60, t1, t1 + 4 * kStep + 2000) >= 1 && r.p.testEng() == 0, "PASTE mode: the playing bit plays the copy at once");
        r.press(G::kTestSeqClear); ctl3();
        CHECK(r.p.getBool(G::kTestSeqClear) && !r.p.getBool(G::kTestSeqPaste), "CLEAR mode on switches PASTE mode off");
        {   // paste / clear feedback (user 2026-12-16): the tapped tile flashes for 1 s (Bit Flash: bit / bit + 32)
            const auto ms = [&](int n) { for (int i = 0; i < n / 10 + 1; ++i) r.ctl(); };   // the plugin's clock: 10 ms control ticks
            auto flash = [&] { return r.p.getInt(G::kTestBitFlash); };
            ms(1200); ctl3();   // the earlier taps' flashes are over
            r.set(G::kTestBitPick, 5); ctl3();
            CHECK(flash() == 5 + gs::kSeqs, "flash: CLEAR of bit 5 flashes red (37): %d", flash());
            ms(700); ctl3();
            CHECK(flash() == 5 + gs::kSeqs, "flash: still on after 0.7 s");
            ms(500); ctl3();
            CHECK(flash() == 0, "flash: off after 1 s (%d)", flash());
            r.press(G::kTestSeqPaste); ctl3();
            r.set(G::kTestBitPick, 6); ctl3();
            CHECK(flash() == 6, "flash: PASTE into bit 6 flashes lime (6): %d", flash());
            ms(1200); ctl3();
            { std::lock_guard<std::mutex> l(g_gsClipMutex); g_gsSeqClip = nullptr; }   // an empty clipboard
            r.set(G::kTestBitPick, 7); ctl3();
            CHECK(flash() == 0, "flash: a PASTE with an empty clipboard does not flash (%d)", flash());
            r.set(G::kTestBitFlash, 7); ctl3();   // as a project saved during a flash brings it back
            ms(500); ctl3();
            CHECK(flash() == 7, "flash: a flash from a project stays on at first");
            ms(700); ctl3();
            CHECK(flash() == 0, "flash: ... and goes off 1 s after it was first seen");
            r.press(G::kTestSeqClear); ctl3();   // back to CLEAR mode, as before this block
        }
        const std::vector<uint8_t> st = r.p.internalSaveState();
        r.press(G::kTestSeqClear); ctl3();
        r.p.internalLoadState(st.data(), st.size());
        ctl3(); ctl3();
        CHECK(r.p.getBool(G::kTestSeqClear) && !r.p.getBool(G::kTestSeqPaste), "after a load CLEAR mode is on again, as saved");
    }

    // --- 28. DUB and a bar-line switch: the take stays in the old bit; a mode tap on the bit that DUB records into
    //         does nothing ---------------------------------------------------------------------------------------------
    {
        using G = GestureSeq;
        Rig r;
        double noteAt;
        recordOne(r, noteAt);
        auto ctl3 = [&] { r.block(); for (int i = 0; i < 3; ++i) r.ctl(); r.block(); r.ctl(); };   // the display follows one control step after the audio block
        r.press(G::kTestDub);
        r.runTo(8 * kStep);
        r.press(G::kTestSeqClear); ctl3();
        r.set(G::kTestBitPick, 1); ctl3();
        CHECK(r.p.testRecMode() == gs::kDub && r.p.testSeq(0)->notes.size() == 1 && r.p.getInt(G::kTestBitFlash) == 0,
              "CLEAR mode tap on the dubbed bit: nothing happens, no flash");
        r.press(G::kTestSeqClear); ctl3();
        r.directAt(0x93, 64, 100, 9.2 * kStep);
        r.directAt(0x83, 64, 0, 9.6 * kStep);
        r.set(G::kTestSequence, 2);
        r.runTo(16 * kStep + 64); for (int i = 0; i < 5; ++i) r.ctl();
        int in1 = 0;
        for (const gs::Note& n : r.p.testSeq(0)->notes) if (n.key == 64) ++in1;
        CHECK(r.p.testRecMode() == 0 && r.p.testEng() == 1 && in1 == 1 && r.p.testSeq(1)->notes.empty(),
              "bar-line switch in DUB: punched out, the take (%d) stays in bit 1, bit 2 empty", in1);
    }

    // --- 29. the bar-line switch when the loop is on the song grid (its end falls on the bar line), with block sizes
    //         that do (36) and do not (32) put the bar line on a block start ----------------------------------------
    for (int fr : {32, 36})
    {
        using G = GestureSeq;
        Rig r;
        r.frames = fr;
        double noteAt;
        recordOne(r, noteAt);                                      // a 4-step (1 quarter) loop
        r.playing = false; r.block(); r.block();
        r.play(0);                                                 // MPC Jump Reset: the loop on the song grid
        const double s0 = (double)r.now();                         // the sample of ppq 0 (the counter runs on)
        r.runTo(s0 + 6 * kStep);
        r.set(G::kTestSequence, 2);
        r.runTo(s0 + 15.9 * kStep);
        CHECK(r.p.testEng() == 0, "loop on the grid, %d frames: bit 1 plays until the bar line", fr);
        r.runTo(s0 + 16 * kStep + 2000);
        CHECK(r.p.testEng() == 1, "loop on the grid, %d frames: the switch at the bar line (ppq 4) (eng %d)", fr, r.p.testEng());
    }

    if (g_fail) { std::printf("%d FAILED\n", g_fail); return 1; }
    std::printf("engine: all tests passed\n");
    return 0;
}
