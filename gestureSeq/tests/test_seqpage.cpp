// SEQ page tests for gestureSeq (Mac/Linux build machine, no ALSA). Build + run: sh tests/run.sh
// The page runs on the control thread (ctlTick); the tests set its parameters and touch pads as the MPC would.
#define GESTURESEQ_TEST 1
#define SEQBUS_NAME "/blackdingus-seqbus-test-gsp"
#include "../src/GestureSeq.cpp"

#include <cstdio>
#include <cstdlib>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

constexpr double kSr = 44100.0;

struct Rig
{
    GestureSeq p;
    int tick = 0;
    Rig() { p.testClock_ = true; p.testOutOn_ = true; for (int i = 0; i < 4; ++i) ctl(); }
    void block()
    {
        float l[64] = {}, r[64] = {};
        float* outs[2] = {l, r};
        mpc::ProcessContext ctx;
        ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = 64; ctx.sampleRate = kSr;
        ctx.transport.valid = true; ctx.transport.playing = false; ctx.transport.tempoValid = true; ctx.transport.ppqValid = true;
        ctx.transport.bpm = 120; ctx.transport.ppqPos = 0;
        p.process(ctx);
    }
    void ctl(int n = 1) { for (int i = 0; i < n; ++i) { block(); p.ctlTick(++tick); } }
    void set(int i, float plain) { p.setNormalised(i, p.param(i).toNormalised(plain)); }
    void press(int i) { p.setNormalised(i, p.getNormalised(i) >= 0.5f ? 0.0f : 1.0f); ctl(); }   // a button touch
    void turn(int i, int d) { set(i, (float)(p.getInt(i) + d)); ctl(); }                       // a Q-Link turn
    // the roll: a pixel from the left, a row (0 = the lowest shown)
    float ny(int row) const { const float py = (p.testRowY(row) + p.testRowY(row + 1)) * 0.5f * kGH; return (py - 1) / (kGH - 2); }
    static float nx(float px) { return (px - 1) / (kGW - 2); }
    void touch(float x, float y) { p.setNormalised(kTRollX, x); p.setNormalised(kTRollY, y); ctl(); }
    void up() { touch(0, 0); ctl(2); }   // the finger lifts (ResetOnGestureEnd), then a pause (no C9 cancel)
    void tap(float px, int row) { touch(nx(px), ny(row)); up(); }
    std::vector<gs::Note> notes() { return p.testSeq(0)->notes; }
    int idx(uint32_t id) { auto n = notes(); for (size_t i = 0; i < n.size(); ++i) if (n[i].id == id) return (int)i; return -1; }
};

// three notes (keys 60 62 64 at steps 1 2 3, half a step long) in a 16-step sequence
static gs::Seq three()
{
    gs::Seq s;
    s.steps = 16;
    const int keys[3] = {60, 62, 64};
    for (int i = 0; i < 3; ++i)
    {
        gs::Note n;
        n.start = (float)(i + 1); n.len = 0.5f; n.key = (uint8_t)keys[i]; n.vel = 100;
        s.notes.push_back(n);
    }
    gs::Ev e; e.dt = 0.1f; e.st = 0xE0; e.d1 = 0; e.d2 = 65;   // one bend event on the first note
    s.evs.push_back(e);
    s.notes[0].ev0 = 0; s.notes[0].evN = 1;
    return s;
}
static float px(float pos, int viewStart = 0, int zoom = 16) { return (pos - viewStart) / zoom * kGW; }

int main()
{
    setenv("MPC_SCALES_DIR", "/nonexistent-gestureseq", 1);

    // --- 1. rows: 12-EDO maps every key; the root's row near the bottom; labels "octave.degree" ----------------
    {
        Rig r;
        CHECK(r.p.testRows() == 128, "128 rows, got %d", r.p.testRows());
        CHECK(r.p.testViewLow() == 57, "view low 57 (root 60 on row 3), got %d", r.p.testViewLow());
        float h0 = r.p.testRowY(1) - r.p.testRowY(0), h5 = r.p.testRowY(6) - r.p.testRowY(5);
        CHECK(std::fabs(h0 - h5) < 1e-4f && std::fabs(h0 - 1.0f / 16) < 1e-4f, "equal rows in 12-EDO (%.4f %.4f)", h0, h5);
        CHECK(r.p.testKeyLab(60) == "3.1", "key 60 is '3.1', got '%s'", r.p.testKeyLab(60).c_str());
        CHECK(r.p.testKeyLab(59) == "2.12", "key 59 is '2.12', got '%s'", r.p.testKeyLab(59).c_str());
    }

    // --- 2. no lead note (12d): nothing selected, tap select, the knobs on the selection ------------------------
    {
        Rig r;
        r.p.testPut(0, three());
        r.ctl(2);
        auto N = r.notes();
        auto at = [&](uint32_t id) { return r.notes()[(size_t)r.idx(id)]; };
        CHECK(N.size() == 3 && N[0].id && N[1].id && N[2].id, "notes have ids");
        CHECK(r.p.testFirstSel() < 0, "nothing selected at the start");
        CHECK(r.p.testText(kNoteText) == "-/3" && r.p.testText(kDeg) == "-" && r.p.testText(kMove) == "-", "texts '-' ('%s' '%s')",
              r.p.testText(kNoteText).c_str(), r.p.testText(kDeg).c_str());
        const size_t u00 = r.p.testUndoSize();
        r.turn(kDeg, 3);
        CHECK(r.p.testUndoSize() == u00 && r.notes()[0].key == 60, "nothing selected: a knob changes nothing");
        // a tap on the second note (key 62 = row 5): selected; the knobs show it
        r.tap(px(2) + 5, 5);
        CHECK(r.p.testSel().size() == 1 && r.p.testSel()[0] == N[1].id, "tap selects note 2 (%zu)", r.p.testSel().size());
        CHECK(r.p.testText(kNoteText) == "2/3" && r.p.testText(kSelText) == "SEL 1", "texts '%s' '%s'", r.p.testText(kNoteText).c_str(), r.p.testText(kSelText).c_str());
        CHECK(r.p.getInt(kDeg) == 62 && r.p.getInt(kMove) == 3 && r.p.getInt(kNoteSel) == 2, "knobs show note 2 (%d %d %d)",
              r.p.getInt(kDeg), r.p.getInt(kMove), r.p.getInt(kNoteSel));
        // the touched note was previewed: a note-on of note 62 while the MPC is stopped
        bool on62 = false;
        for (const auto& x : r.p.testOut_) on62 |= (x.m[0] & 0xF0) == 0x90 && x.m[1] == 62 && x.m[2] > 0;
        CHECK(on62, "preview plays note 62");
        const size_t u0 = r.p.testUndoSize();
        r.turn(kDeg, 1);
        CHECK(at(N[1].id).key == 63, "Deg 63, got %d", at(N[1].id).key);
        r.turn(kDeg, 1);
        CHECK(at(N[1].id).key == 64, "Deg 64");
        CHECK(r.p.testUndoSize() == u0 + 1, "one UNDO step while the same knob turns (%zu)", r.p.testUndoSize() - u0);
        r.turn(kProb, -3);
        CHECK(at(N[1].id).prob == 85, "PROB 85 %%, got %d", at(N[1].id).prob);
        CHECK(r.p.testUndoSize() == u0 + 2, "another knob: a new UNDO step");
        r.turn(kNudge, 12);   // 12/96
        CHECK(std::fabs(at(N[1].id).start - 2.125f) < 1e-4f, "Nudge +12: 2.125, got %.4f", at(N[1].id).start);
        r.turn(kMove, 2);    // step 3 -> 5 on the page, the offset stays (SNAP and FREE)
        CHECK(std::fabs(at(N[1].id).start - 4.125f) < 1e-4f, "Move +2: 4.125, got %.4f", at(N[1].id).start);
        r.turn(kNudge, 40);   // 12 + 40: the knob ends at +48, half a step; no wrap
        CHECK(std::fabs(at(N[1].id).start - 4.5f) < 1e-4f, "Nudge stops at half a step, got %.4f", at(N[1].id).start);
        r.turn(kMove, 40);    // past the page end (16 steps): stops before the end
        const float st = at(N[1].id).start;
        CHECK(st < 16 && st > 15, "Move stops before the end, got %.4f", st);
        // the selection with two notes: a Deg turn moves both by the same rows
        r.press(kAll);
        r.turn(kDeg, 1);   // the first selected (note 1, key 60) -> 61: all +1 row
        auto M = r.notes();
        CHECK(M[0].key == 61, "group Deg: the first +1 (%d)", M[0].key);
        // the Note knob selects a page note alone
        r.set(kNoteSel, 3);
        r.ctl();
        CHECK(r.p.testSel().size() == 1, "Note knob: one note alone (%zu)", r.p.testSel().size());
        // SETUP PREVIEW Off: a tap selects but plays nothing
        r.set(GestureSeq::kTestPreview, 0);
        r.ctl();
        r.p.testOut_.clear();
        r.tap(px(1) + 5, r.notes()[0].key - 57);   // the first note (start 1; key 62 = row 5)
        bool anyOn = false;
        for (const auto& x : r.p.testOut_) anyOn |= (x.m[0] & 0xF0) == 0x90 && x.m[2] > 0;
        CHECK(!anyOn && !r.p.testSel().empty(), "PREVIEW Off: the tap selects and plays nothing (on %d sel %zu)", (int)anyOn, r.p.testSel().size());
    }

    // --- 3. ALL, COPY, PASTE (armed, then a tap), DEL, DUP, CLEAR SEQ (two touches), UNDO ---------------------
    {
        Rig r;
        r.p.testPut(0, three());
        r.ctl(2);
        r.press(kAll);
        CHECK(r.p.testSel().size() == 3, "ALL selects 3, got %zu", r.p.testSel().size());
        CHECK(r.p.getNormalised(kAll) >= 0.5f, "ALL lit while every note is selected");
        r.press(kCopy);
        r.press(kPaste);
        CHECK(r.p.testPasteArmed(), "PASTE armed");
        r.tap(px(8) + 3, 3);   // step 8 (SNAP off: at the touch, 1/96 grid)
        auto N = r.notes();
        CHECK(N.size() == 6, "PASTE adds 3, got %zu", N.size());
        CHECK(!r.p.testPasteArmed() && r.p.getNormalised(kPaste) < 0.5f, "PASTE disarmed after the tap");
        CHECK(r.p.testSel().size() == 3, "the pasted notes are the selection");
        r.press(kDel);
        CHECK(r.notes().size() == 3, "DEL removes the selection, got %zu", r.notes().size());
        r.press(kAll);   // none selected -> all
        r.press(kDup);
        N = r.notes();
        CHECK(N.size() == 6 && std::fabs(N[3].start - 3.5f) < 1e-4f, "DUP after the end (3.5): %zu, %.3f", N.size(), N.size() > 3 ? N[3].start : -1.0f);
        // CLEAR mode (BITS page): a touch switches it on; a bit button then clears that bit; another touch ends it
        r.press(kSeqClear);
        CHECK(r.notes().size() == 6 && r.p.getNormalised(kSeqClear) >= 0.5f, "a CLEAR touch switches CLEAR mode on, clears nothing");
        r.set(GestureSeq::kTestBitPick, 1);   // bit 1 = the edited bit
        r.ctl(2);
        CHECK(r.notes().empty(), "CLEAR mode + bit 1 clears the edited bit");
        r.press(kUndo);
        r.ctl(2);
        CHECK(r.notes().size() == 6, "UNDO restores the cleared notes, got %zu", r.notes().size());
        r.press(kSeqClear);
        CHECK(r.p.getNormalised(kSeqClear) < 0.5f, "a second CLEAR touch ends CLEAR mode");
    }

    // --- 4. box select, ERASE, page buttons, COPY SEQ / PASTE SEQ ----------------------------------------------
    {
        Rig r;
        r.p.testPut(0, three());
        r.ctl(2);
        // a box from the left of step 1 over rows 2-6 to the middle of step 2: notes 1 and 2
        for (int k = 0; k <= 4; ++k)   // in small moves (a jump of more than 40 px is a second finger: C9)
            r.touch(Rig::nx(px(0.5f + 0.425f * k)), (r.ny(2) * (4 - k) + r.ny(6) * k) / 4);
        r.up();
        CHECK(r.p.testSel().size() == 2, "box selects 2, got %zu", r.p.testSel().size());
        // a tap on an empty place clears the selection
        r.tap(px(10), 10);
        CHECK(r.p.testSel().empty(), "a tap on nothing clears the selection");
        r.set(kTool, 1);   // ERASE
        r.ctl();
        r.tap(px(3) + 4, 7);
        CHECK(r.notes().size() == 2, "ERASE removes the note at the tap, got %zu", r.notes().size());
        r.set(kTool, 0);
        r.set(kSteps, 40);
        r.ctl(2);
        r.press(kPageNext);
        CHECK(r.p.testViewStart() == 16, "page > : view 16, got %d", r.p.testViewStart());
        CHECK(r.p.testText(kPageText) == "2/3", "page text '%s'", r.p.testText(kPageText).c_str());
        r.press(kPageNext);
        r.press(kPageNext);
        CHECK(r.p.testViewStart() == 32, "page > stops at the last page, got %d", r.p.testViewStart());
        r.press(kPagePrev);
        CHECK(r.p.testViewStart() == 16, "page < : view 16");
        r.press(kSeqCopy);
        r.set(kSequence, 2);
        r.ctl(3);
        CHECK(r.p.testSeq(1)->notes.empty(), "sequence 2 empty");
        r.press(kSeqPaste);   // PASTE mode on, then the bit button of bit 2
        r.set(GestureSeq::kTestBitPick, 2);
        r.ctl(3);
        const auto s1 = r.p.testSeq(1), s0 = r.p.testSeq(0);
        CHECK(s1->notes.size() == 2 && s1->steps == 40, "PASTE mode + bit 2 copies notes and length");
        CHECK(!s1->notes.empty() && !s0->notes.empty() && s1->notes[0].id != s0->notes[0].id, "pasted notes get new ids");
        r.press(kSeqPaste);
        CHECK(r.p.getNormalised(kSeqPaste) < 0.5f, "a second PASTE touch ends PASTE mode");
    }

    // --- 5. a group drag moves the selection on release; a C9 jump cancels the drag ---------------------------
    {
        Rig r;
        r.set(kSnap, 1);
        r.p.testPut(0, three());
        r.ctl(2);
        r.press(kAll);
        r.touch(Rig::nx(px(1) + 5), r.ny(3));   // on note 1
        r.touch(Rig::nx(px(1) + 5 + 20), r.ny(4));
        r.touch(Rig::nx(px(1) + 5 + 40), r.ny(4));
        r.touch(Rig::nx(px(1) + 5 + 56), r.ny(4));   // + 1 step (55 px), + 1 row
        r.up();
        auto N = r.notes();
        CHECK(N.size() == 3 && std::fabs(N[0].start - 2) < 1e-4f && N[0].key == 61 && N[2].key == 65,
              "group moved +1 step +1 row: %.3f %d %d", N[0].start, N[0].key, N[2].key);
        // C9: a jump of more than 40 px takes the drag back
        const auto before = r.notes();
        r.touch(Rig::nx(px(2) + 5), r.ny(4));
        r.touch(Rig::nx(px(2) + 5 + 20), r.ny(4));
        r.touch(Rig::nx(px(2) + 5 + 300), r.ny(4));
        r.up();
        N = r.notes();
        CHECK(N.size() == 3 && std::fabs(N[0].start - before[0].start) < 1e-4f, "C9 jump cancels the drag (%.3f)", N[0].start);
    }

    // --- 6. 22-EDO: 16 non-root rows of one octave all get their octave prefix -------------------------------
    {
        Rig r;
        std::string t = "! 22\n22-EDO\n22\n";
        for (int k = 1; k < 22; ++k) t += std::to_string(k * 1200.0 / 22) + "\n";
        t += "2/1\n";
        r.p.testScale(t);
        r.ctl(2);
        r.set(kViewLow, (float)(r.p.testRowOfKey(60) + 1));   // rows of degrees 2-17 (no root)
        r.ctl(2);
        CHECK(r.p.testOctShown() == 16 && r.p.testDegShown() == 16, "16 prefixes and 16 degrees, got %d %d", r.p.testOctShown(), r.p.testDegShown());
    }

    // --- 7. a project load: the saved knob values are no turns (with and without reset() first) ---------------
    for (int withReset = 0; withReset < 2; ++withReset)
    {
        Rig a;
        gs::Seq s = three();
        a.p.testPut(0, s);
        a.ctl(2);
        a.tap(px(3) + 5, 7);   // select note 3 (key 64, step 3)
        std::vector<uint8_t> st;
        a.p.saveExtraState(st);
        Rig b;
        gs::Seq other = three();
        other.notes[2].key = 66;
        b.p.testPut(0, other);
        b.ctl(2);
        b.tap(px(3) + 5, 9);   // select note 3 too (key 66): only Deg differs from the saved values
        // as the framework does: the parameters first, then the extra state
        for (int i : {(int)kNoteSel, (int)kDeg, (int)kMove, (int)kProb, (int)kNudge}) b.p.setNormalised(i, a.p.getNormalised(i));
        b.p.loadExtraState(st.data(), st.size());
        if (withReset) b.p.reset();
        b.ctl(3);
        auto N = b.notes();
        CHECK(N.size() == 3 && N[0].key == 60 && N[1].key == 62 && N[2].key == 64 && std::fabs(N[2].start - 3) < 1e-4f,
              "loaded notes unchanged (reset %d): %d %d %d", withReset, N.size() > 2 ? N[0].key : -1, N.size() > 2 ? N[1].key : -1, N.size() > 2 ? N[2].key : -1);
    }

    // --- 8. Deg, UNDO, Deg: the second turn is its own UNDO step -----------------------------------------------
    {
        Rig r;
        r.p.testPut(0, three());
        r.ctl(2);
        r.press(kAll);
        r.turn(kDeg, 1);
        const size_t u1 = r.p.testUndoSize();
        r.press(kUndo);
        r.ctl(2);
        CHECK(r.notes()[0].key == 60, "UNDO restores key 60");
        r.turn(kDeg, 2);
        CHECK(r.p.testUndoSize() == u1, "a turn after UNDO is a new step (%zu, %zu)", r.p.testUndoSize(), u1);
        r.press(kUndo);
        r.ctl(2);
        CHECK(r.notes()[0].key == 60, "UNDO takes back only the second turn (%d)", r.notes()[0].key);
    }

    // --- 9. memory full: DUP refused, the status text for 3 s ---------------------------------------------------
    {
        Rig r;
        gs::Seq big;
        big.steps = 1024;
        for (uint32_t i = 0; i < gs::kPool - 10; ++i) { gs::Note n; n.start = (float)(i % 1024); n.len = 0.5f; n.key = 60; big.notes.push_back(n); }
        r.p.testPut(0, big);
        r.ctl(2);
        r.press(kAll);
        r.press(kDup);
        CHECK(r.notes().size() == gs::kPool - 10, "DUP refused (%zu notes)", r.notes().size());
        CHECK(r.p.testText(kSeqStatus) == "Memory full: not pasted", "status '%s'", r.p.testText(kSeqStatus).c_str());
        r.ctl(310);
        CHECK(r.p.testText(kSeqStatus) == "", "status gone after 3 s ('%s')", r.p.testText(kSeqStatus).c_str());
    }

    // --- 10. a note body (its PROB level layer, pad kGH + kPARKT tall) sits on the same row as its start notch (pad kGH) ----
    {
        Rig r;
        r.p.testPut(0, three());
        r.ctl(3);
        int shown = 0;
        for (int j = 0; j < kShownN; ++j)
            for (int l = 0; l < kLevels; ++l)
            {
                const float yl = r.p.getNormalised(kLvY0 + j * kLevels + l);
                if (yl >= 1.0f) continue;
                ++shown;
                const float notchUp = r.p.getNormalised(kNoteY0 + j) * (kGH - kNoteH);    // from the roll bottom
                const float bodyUp = yl * (kGH + kPARKT - kNoteH);
                CHECK(std::fabs(notchUp - bodyUp) < 0.5f, "slot %d: body %.1f px, notch %.1f px above the roll bottom", j, bodyUp, notchUp);
            }
        CHECK(shown == 3, "three bodies shown (%d)", shown);
    }

    if (g_fail) { std::printf("%d FAILED\n", g_fail); return 1; }
    std::printf("seq page: all tests passed\n");
    return 0;
}
