// tempoDrift plugin tests (user 2026-12-12): the VALUES switch converts, a project load does not, an old project loads
// ABSOLUTE. Build and run: sh tests/run.sh
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#define private public
#include "../src/TempoDrift.cpp"
#undef private

static int fails = 0, checks = 0;
static void check(bool c, const char* what) { ++checks; if (!c) { ++fails; std::printf("FAIL %s\n", what); } }
static void check(bool c, const std::string& what) { check(c, what.c_str()); }
static bool near(double a, double b, double e = 0.01) { return std::fabs(a - b) <= e; }
static void ticks(TempoDrift& p, int n) { static int t = 0; for (int k = 0; k < n; ++k) p.ctlTick(++t); }
static constexpr int B = tde::kPosPerBeat;

int main()
{
    // (1) a VALUES touch converts marks, curve and knobs through BASE (round trip within 0.01)
    {
        TempoDrift p;
        p.testSetBridge(nullptr);
        p.bases_[0] = 100.0f;   // the one BASE (no paramBridge here)
        ticks(p, 1);
        check(p.getInt(kRel) == 1 && p.relData_.load(), "a new tempoDrift starts RELATIVE");
        p.set(kCentreR, 10.0f); p.set(kDepthR, 5.0f); p.set(kLowR, -20.0f);
        tde::Marks m; m.n = 2; m.m[0] = {0, 10.0f, tde::kLin}; m.m[1] = {2 * B, -20.0f, tde::kLin};
        p.setMarks(m);
        float c[tde::kMaxCurve];
        for (float& x : c) x = tde::kCurveEmpty;
        c[0] = 5.0f;
        p.setCurve(c);
        ticks(p, 1);
        p.set(kRelM, 0.0f); ticks(p, 1);
        check(p.getInt(kRel) == 0 && !p.relData_.load(), "VALUES ABSOLUTE: the switch and the unit follow the touch");
        check(near(p.get(kCentre), 110.0) && near(p.get(kDepth), 5.0) && near(p.get(kLow), 80.0), "ABSOLUTE: CENTRE, DEPTH, LOW converted through BASE 100");
        check(near(p.marksStore_.m[0].bpm, 110.0) && near(p.marksStore_.m[1].bpm, 80.0), "ABSOLUTE: the marks converted");
        check(near(p.curveStore_[0], 105.0) && !tde::drawn(p.curveStore_[1]), "ABSOLUTE: drawn points converted, empty ones stay empty");
        p.set(kRelM, 1.0f); ticks(p, 1);
        check(p.getInt(kRel) == 1 && near(p.get(kCentreR), 10.0) && near(p.get(kDepthR), 5.0) && near(p.get(kLowR), -20.0),
              "back to RELATIVE: the knobs come back (round trip)");
        check(near(p.marksStore_.m[0].bpm, 10.0) && near(p.marksStore_.m[1].bpm, -20.0) && near(p.curveStore_[0], 5.0),
              "back to RELATIVE: the marks and the curve come back (round trip)");
        // (2) a project load does not convert
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        TempoDrift q;
        q.testSetBridge(nullptr);
        q.bases_[0] = 100.0f;
        ticks(q, 1);
        q.set(kRel, 1.0f);   // restored by the host before the extra state
        q.loadExtraState(st.data(), st.size());
        ticks(q, 2);
        check(q.getInt(kRel) == 1 && near(q.marksStore_.m[0].bpm, 10.0) && near(q.marksStore_.m[1].bpm, -20.0) && near(q.curveStore_[0], 5.0),
              "a project load keeps the stored values (no conversion)");
    }
    // (4) regression 2026-12-12: the knob mirrors' defaults do not overwrite the values on the first control pass
    {
        TempoDrift f;
        f.testSetBridge(nullptr);
        ticks(f, 1);
        check(near(f.get(kViewLowR), -50.0) && near(f.get(kViewHighR), 50.0) && near(f.get(kCentreR), 0.0) && near(f.get(kLowR), -25.0),
              "the first control pass keeps the values (the mirrors take them)");
        check(f.marksStore_.n == 1 && f.marksStore_.m[0].pos == 0 && near(f.marksStore_.m[0].bpm, 0.0), "a new tempoDrift: one mark at 1.1.1 at 0 %");
        f.set(up(uClear), 1.0f); ticks(f, 1);
        check(f.marksStore_.n == 1 && near(f.marksStore_.m[0].bpm, 0.0), "CLEAR puts back the starting mark");
    }
    // (3) an old (version 1) project loads ABSOLUTE, its empty curve points (0) stay empty
    {
        std::vector<uint8_t> v1;
        auto put32 = [&](int32_t v) { for (int b = 0; b < 4; ++b) v1.push_back((uint8_t)(v >> (8 * b))); };
        auto putF = [&](float f) { int32_t v; std::memcpy(&v, &f, 4); put32(v); };
        v1.push_back(1);
        put32(1); put32(0); putF(130.0f); put32(tde::kLin);
        for (int i = 0; i < tde::kMaxCurve; ++i) putF(i == 0 ? 125.0f : 0.0f);
        TempoDrift o;
        o.testSetBridge(nullptr);
        ticks(o, 1);
        o.loadExtraState(v1.data(), v1.size());
        ticks(o, 2);
        check(o.getInt(kRel) == 0 && !o.relData_.load(), "an old project loads ABSOLUTE");
        check(near(o.marksStore_.m[0].bpm, 130.0) && near(o.curveStore_[0], 125.0) && !tde::drawn(o.curveStore_[1]),
              "an old project: its BPM values kept, its empty points empty");
    }
    // TD-16 (user 2026-12-19): a paramBridge that gives no version (none here: pb_version() finds no library) reads
    // "paramBridge: ready"; no paramBridge reads "not loaded"
    {
        static PbApi api{};
        api.version = 6;
        api.tempo_set = [](float) { return 1; };
        TempoDrift p;
        p.testSetBridge(&api);
        ticks(p, 2);
        check(p.statusText_ == "paramBridge: ready", "TD-16: no version: '" + p.statusText_ + "'");
        TempoDrift q;
        q.testSetBridge(nullptr);
        ticks(q, 2);
        check(q.statusText_ == "paramBridge not loaded: tempo not changed", "TD-16: not loaded: '" + q.statusText_ + "'");
    }
    // review TD-2: the same wanted tempo goes out again when the MPC switches to another sequence
    {
        static int seqNow = 0, sends = 0;
        static PbApi api{};
        api.version = 6;
        api.tempo_set = [](float) { ++sends; return 1; };
        api.seq_current = [] { return seqNow; };
        api.seq_tempo = [](int, float* b) { *b = 100.0f; return 0; };
        TempoDrift p;
        p.testSetBridge(&api);
        p.set(kMode, (float)tde::kMarks);   // review TD-4 (user 2026-12-19): the sequence is read only while a mode runs
        ticks(p, 2);
        auto want = [&](float v) { p.want_.store(v); p.wantSeq_.fetch_add(1); std::this_thread::sleep_for(std::chrono::milliseconds(25)); ticks(p, 2); };
        sends = 0;
        want(130.0f);
        want(130.0f);
        check(sends == 1, "TD-2: the same tempo is not sent twice");
        seqNow = 1; ticks(p, 10);   // review TD-4: read every 100 ms (10 ticks)
        want(130.0f);
        check(sends == 2, "TD-2: after a sequence change the wanted tempo goes out again");
        // a hand change: the MPC plays 100 BPM while tempoDrift wants 130: after 0.5 s 130 goes out again
        p.bpmNow_.store(130.0f); want(130.0f);
        const int s0 = sends;
        p.bpmNow_.store(100.0f);
        for (int k = 0; k < 10; ++k) want(130.0f);   // 10 x 25 ms = 0.25 s: not yet
        check(sends == s0, "TD-2: no resend within 0.5 s");
        for (int k = 0; k < 14; ++k) want(130.0f);   // past 0.5 s
        check(sends == s0 + 1, "TD-2: after 0.5 s off the wanted tempo goes out again");
    }
    // review TD-3: DELETE of mark 1: the MARK knobs show the mark that is now mark 1
    {
        TempoDrift p;
        p.testSetBridge(nullptr);
        ticks(p, 1);
        tde::Marks m; m.n = 2;
        m.m[0].bpm = 10.0f; m.m[0].pos = 0; m.m[0].shape = 0;
        m.m[1].bpm = 20.0f; m.m[1].pos = 2 * B; m.m[1].shape = 1;
        p.setMarks(m);
        p.select(1); ticks(p, 2);
        check(near(p.getNormalised(up(uMarkBpm)), p.markNormOf(10.0f), 1e-4), "TD-3: mark 1 shown");
        p.set(up(uDelete), 1.0f); ticks(p, 2);
        check(p.marksStore_.n == 1 && near(p.getNormalised(up(uMarkBpm)), p.markNormOf(20.0f), 1e-4) && p.getInt(up(uMarkShape)) == 1
              && p.getInt(up(uMarkPos)) == 2 * B, "TD-3: after DELETE of mark 1 the knobs show the next mark");
    }
    // (5) user 2026-12-12: the MARK knob moves 0.1 per Q-Link click (1 when the clicks are < 60 ms apart); a touch sets
    // the value. A click is simulated as MEASURED on the MPC: the knob moves to the next 1/128 grid value.
    {
        TempoDrift p;
        p.testSetBridge(nullptr);
        p.bases_[0] = 100.0f;
        ticks(p, 1);
        p.select(1); ticks(p, 1);
        const int k = up(uMarkBpm);
        auto click = [&](int dir) {
            const float g = p.getNormalised(k) * 128.0f;
            const float n = dir > 0 ? std::floor(g + 1e-3f) + 1.0f : std::ceil(g - 1e-3f) - 1.0f;
            p.setNormalised(k, n / 128.0f);
            ticks(p, 1);
        };
        auto pause = [] { std::this_thread::sleep_for(std::chrono::milliseconds(80)); };
        const float m0 = p.marksStore_.m[0].bpm;
        check(near(m0, 0.0), "the starting mark is 0 %");
        click(1); pause(); click(1); pause();
        check(near(p.marksStore_.m[0].bpm, 0.2), "RELATIVE: two slow clicks = +0.2 %");
        click(-1); pause();
        check(near(p.marksStore_.m[0].bpm, 0.1), "RELATIVE: a slow click down = -0.1 %");
        click(1); click(1); click(1);
        check(near(p.marksStore_.m[0].bpm, 2.2), "RELATIVE: a quick turn: 0.1, then 1 per click");
        pause();
        p.setNormalised(k, p.markNormOf(23.3f)); ticks(p, 1);
        check(near(p.marksStore_.m[0].bpm, 23.3, 0.05), "a touch (off the click grid) sets the value");
        p.set(kRelM, 0.0f); ticks(p, 1);
        p.select(0); ticks(p, 1); p.select(1); ticks(p, 1);
        const float a0 = p.marksStore_.m[0].bpm;
        pause(); click(1);
        check(near(p.marksStore_.m[0].bpm, std::round(a0 * 10.0f) / 10.0f + 0.1f), "ABSOLUTE: a slow click = +0.1 BPM");
    }
    // (6) review C-2 audit (user 2026-12-19): while a finger is on the MARKS timeline T Drag is 1 (the skin hides the column
    // strips) and the line columns wait; on release T Drag is 0 and the columns show the moved mark
    {
        TempoDrift p;
        p.testSetBridge(nullptr);
        p.bases_[0] = 100.0f;
        ticks(p, 2);
        const int col = kCols / 2;
        const float before = p.getNormalised(up(uMCol0 + col));
        int dragOn = 0, colChanges = 0;
        for (int k = 0; k <= 10; ++k)   // press in the middle (a new mark), drag up
        {
            p.setNormalised(up(uMTouchX), 0.5f); p.setNormalised(up(uMTouchY), 0.3f + 0.04f * k);
            ticks(p, 1);
            dragOn += p.getInt(kTDrag) == 1;
            colChanges += p.getNormalised(up(uMCol0 + col)) != before;
        }
        p.setNormalised(up(uMTouchX), 0.0f); p.setNormalised(up(uMTouchY), 0.0f);
        ticks(p, 2);
        check(p.marksStore_.n >= 2, "C-2 audit: the press added a mark");
        check(dragOn == 11 && colChanges == 0, "C-2 audit: during the drag T Drag is on and the line columns wait");
        check(p.getInt(kTDrag) == 0 && p.getNormalised(up(uMCol0 + col)) != before, "C-2 audit: on release T Drag is off and the columns are drawn");
    }
    // review TD-4 (user 2026-12-19): the sequence is read every 10 ms while playing, every 100 ms while stopped, never in OFF
    // review TD-6 (user 2026-12-19): leaving a sequence that got a tempo puts its BASE back (API 7)
    {
        static int seqNow = 0, reads = 0, restoreIdx = -1;
        static float restoreBpm = 0.0f;
        static PbApi api{};
        api.version = 7;
        api.tempo_set = [](float) { return 1; };
        api.seq_current = [] { ++reads; return seqNow; };
        api.seq_tempo = [](int k, float* b) { *b = k == 0 ? 100.0f : 90.0f; return 0; };
        api.seq_tempo_set = [](int k, float b) { restoreIdx = k; restoreBpm = b; return 1; };
        TempoDrift p;
        p.testSetBridge(&api);
        ticks(p, 2);   // OFF (the default)
        reads = 0; ticks(p, 30);
        check(reads == 0, "TD-4: no sequence reads in OFF (" + std::to_string(reads) + ")");
        p.set(kMode, (float)tde::kMarks);
        ticks(p, 1);
        reads = 0; ticks(p, 30);
        check(reads == 3, "TD-4: stopped: every 100 ms (" + std::to_string(reads) + " reads in 300 ms)");
        p.playing_.store(true);
        reads = 0; ticks(p, 30);
        check(reads == 30, "TD-4: playing: every 10 ms (" + std::to_string(reads) + " reads in 300 ms)");
        // TD-6: no tempo sent to sequence 1 yet: leaving it restores nothing
        seqNow = 1; ticks(p, 1); seqNow = 0; ticks(p, 1);
        check(restoreIdx == -1, "TD-6: a sequence that got no tempo is left as it is");
        // a tempo goes to sequence 1, then the MPC leaves it: its BASE (90) goes back
        seqNow = 1; ticks(p, 1);
        p.want_.store(97.0f); p.wantSeq_.fetch_add(1); ticks(p, 1);
        seqNow = 2; ticks(p, 1);
        check(restoreIdx == 1 && near(restoreBpm, 90.0), "TD-6: leaving sequence 2 after a send puts its BASE 90 back ("
              + std::to_string(restoreIdx) + " " + std::to_string(restoreBpm) + ")");
        p.playing_.store(false);
    }
    // review TD-14: in OFF tempoDrift's own beat counter keeps counting (the MPC position is elapsed time x the current
    // tempo, so after a tempo change it is not the musical position); a mode started while playing starts at the count
    {
        TempoDrift p;
        p.testSetBridge(nullptr);
        p.prepare(44100.0, 128);
        ticks(p, 1);
        float buf[2][128] = {};
        float* outs[2] = { buf[0], buf[1] };
        mpc::ProcessContext ctx;
        ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = 128; ctx.sampleRate = 44100.0;
        ctx.transport.valid = true; ctx.transport.tempoValid = true; ctx.transport.ppqValid = true; ctx.transport.playing = true;
        const double dt = 128.0 / 44100.0;
        double T = 0.0, beats = 0.0, bpm = 120.0;
        auto block = [&] { ctx.transport.bpm = bpm; ctx.transport.ppqPos = T * bpm / 60.0; p.process(ctx); beats += dt * bpm / 60.0; T += dt; };
        for (int i = 0; i < 400; ++i) block();   // OFF (the default), 120 BPM
        bpm = 60.0;                              // a tempo change: the MPC position is rescaled (elapsed x 60)
        for (int i = 0; i < 400; ++i) block();
        p.set(kMode, (float)tde::kMarks);
        const double b0 = beats - dt * bpm / 60.0;   // the count before the last block
        block();
        check(std::fabs(p.engine_.beat - (b0 + dt * bpm / 60.0)) < 0.02 && std::fabs(p.engine_.beat - ctx.transport.ppqPos) > 1.0,
              "TD-14: a mode started while playing goes on from the beat count kept in OFF, not the rescaled MPC position");
    }
    std::printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
