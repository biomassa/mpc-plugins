// Tests for driftLoop: pads (Latch / Hold), focus, mirrors, speed / snap, directions, Rand Pos, re-entry,
// touch gestures (field, waveform, list), the waveform display and the state.
#define private public
#include "../src/DriftLoop.cpp"
#undef private

#include <cstdio>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static void waitWorker() { std::this_thread::sleep_for(std::chrono::milliseconds(60)); }
constexpr int kFr = 128;
static float g_peak = 0;

static void block(DriftLoop& p, std::vector<mpc::MidiEvent> ev = {})
{
    static float l[512], r[512];
    float* outs[2] = {l, r};
    mpc::ProcessContext ctx;
    ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = kFr; ctx.sampleRate = 44100;
    ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
    p.process(ctx);
    g_peak = 0;
    for (int i = 0; i < kFr; ++i) g_peak = std::max(g_peak, std::max(std::fabs(l[i]), std::fabs(r[i])));
}
static void blocks(DriftLoop& p, int n) { for (int i = 0; i < n; ++i) block(p); }
static mpc::MidiEvent on(int note) { return mpc::MidiEvent::noteOn(0, note, 100); }
static mpc::MidiEvent off(int note) { return mpc::MidiEvent::noteOff(0, note); }

// a touch: the host writes x then y; release = both back to 0 (x first, as measured)
static void touch(DriftLoop& p, int ix, int iy, float x, float y) { p.setNormalised(ix, x); p.setNormalised(iy, y); }
// field / waveform pixel -> touch pad value (the pads reach kPadM past the edges)
static float fpx(float px) { return (px + DriftLoop::kPadM) / (DriftLoop::kFieldW + 2 * DriftLoop::kPadM); }
static float fpy(float py) { return (py + DriftLoop::kPadM) / (DriftLoop::kFieldH + 2 * DriftLoop::kPadM); }
static float wpx(float f) { return (f * DriftLoop::kWaveW + DriftLoop::kPadM) / (DriftLoop::kWaveW + 2 * DriftLoop::kPadM); }
static std::string vname(DriftLoop& p, int v) { std::lock_guard<std::mutex> l(p.browseM_); return DriftLoop::displayName(p.vpath_[v]); }
static void lift(DriftLoop& p, int ix, int iy) { p.setNormalised(ix, 0); p.setNormalised(iy, 0); }

// run with DL_LIST_TEST=1 and MPC_PLUGIN_FOLDER = a folder with 15 samples (tests/run.sh makes it)
static int listScrollTest()
{
    DriftLoop p;
    p.prepare(44100, 512);
    p.reset();
    CHECK(vname(p, 0) == "s01", "voice 1 starts on the first plugin sample (%s)", vname(p, 0).c_str());
    p.set(kListOpen, 1);
    waitWorker();
    CHECK(p.listScroll_.load() == 0, "voice 1 (sample 1) opens the list at the top (%d)", p.listScroll_.load());
    // finger down on row 6, moves up 3 rows: the list follows the finger (later rows come up)
    const float H = DriftLoop::listPadH(), pitch = DriftLoop::kListPitch;
    auto yv = [&](float px) { return 1.0f - px / H; };
    touch(p, kLTouchX, kLTouchY, 0.5f, yv(5.5f * pitch));
    touch(p, kLTouchX, kLTouchY, 0.5f, yv(2.5f * pitch));
    waitWorker();
    CHECK(p.listScroll_.load() == 3, "drag up 3 rows scrolls 3 rows down the list (%d)", p.listScroll_.load());
    lift(p, kLTouchX, kLTouchY);
    waitWorker();
    CHECK(p.getInt(kListOpen) == 1 && vname(p, 0) == "s01", "a drag picks nothing (open %d, %s)", p.getInt(kListOpen), vname(p, 0).c_str());
    std::string t;
    p.formatValue(kListRow0, 0, t);
    CHECK(t == "s03", "row 1 shows entry 4 (.., s01, s02, s03) after the scroll (%s)", t.c_str());
    // tap row 1 -> sample 4
    touch(p, kLTouchX, kLTouchY, 0.5f, yv(0.5f * pitch));
    lift(p, kLTouchX, kLTouchY);
    waitWorker();
    CHECK(vname(p, 0) == "s03", "tap after the scroll picks s03 (%s)", vname(p, 0).c_str());
    // Q-Link 10 (Sample List): a turn opens the closed list, then scrolls it
    p.set(kListOpen, 0);
    waitWorker();
    p.set(kListQ, (float)(p.getInt(kListQ) + 1));
    waitWorker();
    CHECK(p.getInt(kListOpen) == 1, "Q-Link turn opens the list");
    const int s0 = p.listScroll_.load();
    p.set(kListQ, (float)(s0 + 2));
    waitWorker();
    CHECK(p.listScroll_.load() == s0 + 2, "Q-Link turn scrolls the open list (%d, was %d)", p.listScroll_.load(), s0);
    std::printf(g_fail ? "%d FAILED (list)\n" : "list tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}

int main()
{
    if (std::getenv("DL_LIST_TEST")) return listScrollTest();
    {
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        const char* names[4] = {"test1-drone", "test2-metal", "test3-clicks", "test4-swells"};
        for (int v = 0; v < 4; ++v) CHECK(vname(p, v) == names[v] && p.sampleOf(v), "voice %d starts on %s (%s)", v + 1, names[v], vname(p, v).c_str());
        CHECK(p.cache_.size() == 4, "4 files loaded (%d)", (int)p.cache_.size());
        CHECK(p.scales_.size() == 4, "4 scales (%d)", (int)p.scales_.size());

        // new instance: bottom of the field (silent), side by side in the middle (user 2026-11-29)
        const float pans[4] = {-21, -7, 7, 21};
        for (int v = 0; v < 4; ++v) CHECK(p.get(vp(v, fLevel)) <= 0.0001f && std::fabs(p.get(vp(v, fPan)) - pans[v]) < 0.5f, "voice %d start position", v + 1);
        CHECK(std::fabs(p.get(kXfade) - 20.0f) < 0.01f, "crossfade default 20 ms");
        { std::string t; p.formatValue(vp(0, fLevel), 0.5f, t); CHECK(t == "-12.0 dB", "fader law: middle = -12 dB (%s)", t.c_str()); }
        for (int v = 0; v < 4; ++v) p.set(vp(v, fLevel), 0.708f);
        // silent until a pad
        blocks(p, 4);
        CHECK(g_peak == 0.0f, "silent before a pad (%f)", g_peak);

        // Latch: pad 1 (note 37) on, off
        CHECK(std::fabs(p.get(kAtt0) - 0.1f) < 0.001f && std::fabs(p.get(kRel0) - 0.5f) < 0.001f, "pad attack 100 ms, release 500 ms by default");
        for (int v = 0; v < 4; ++v) { p.set(kAtt0 + v, 0.01f); p.set(kRel0 + v, 0.01f); }   // short, for the tests below
        block(p, {on(72)}); block(p, {off(72)});
        blocks(p, 20);
        CHECK(g_peak > 0.01f, "voice 1 plays after pad 1 (%f)", g_peak);
        CHECK(p.voices_[0].gate, "latched after the pad is released");
        block(p, {on(74)});
        waitWorker();
        CHECK(p.getInt(kFocus) == 1, "focus follows the last pad (%d)", p.getInt(kFocus));
        block(p, {off(74)});
        block(p, {on(72)}); block(p, {off(72)});
        block(p, {on(74)}); block(p, {off(74)});
        blocks(p, 20);
        CHECK(g_peak == 0.0f, "both off after a second tap (%f)", g_peak);

        // Hold
        p.set(vp(2, fMode), 1);
        p.set(kAtt0 + 2, 0.001f); p.set(kRel0 + 2, 0.001f);
        block(p, {on(76)});
        blocks(p, 10);
        CHECK(p.voices_[2].gate && p.voices_[2].gain > 0.99f, "Hold: gate open while held (sample 3 is sparse clicks)");
        block(p, {off(76)});
        blocks(p, 10);
        CHECK(!p.voices_[2].gate && g_peak == 0.0f, "Hold: silent after release (%f)", g_peak);

        // LEARN: the next 4 notes become the voice notes, then Learn turns off; pads do not play meanwhile
        p.set(kLearn, 1);
        waitWorker();
        const int learnNotes[8] = {60, 62, 64, 65, 67, 69, 71, 72};
        for (int k = 0; k < 8; ++k) { block(p, {on(learnNotes[k])}); block(p, {off(learnNotes[k])}); waitWorker(); }
        for (int v = 0; v < 4; ++v) CHECK(p.getInt(kNote0 + v) == learnNotes[v], "learned note of voice %d (%d)", v + 1, p.getInt(kNote0 + v));
        CHECK(p.getInt(kLearn) == 0, "Learn off after 8 notes (4 voices + 4 gesture pads)");
        for (int v = 0; v < 4; ++v) p.set(kGNote0 + v, (float)(79 + (v == 3 ? 5 : 2 * v)));
        CHECK(!p.voices_[0].gate && !p.voices_[1].gate, "no voice switched on while learning");
        block(p, {on(62)});
        CHECK(p.voices_[1].gate, "learned note 62 plays voice 2");
        block(p, {on(62)});
        for (int v = 0; v < 4; ++v) p.set(kNote0 + v, (float)(v == 0 ? 72 : v == 1 ? 74 : v == 2 ? 76 : 77));

        // MIDI channel filter
        p.set(kMidiCh, 5);   // channel 5 only
        block(p, {on(77)});
        CHECK(!p.voices_[3].gate, "channel 1 ignored when MIDI Ch = 5");
        p.set(kMidiCh, 0);

        // Stop (all notes off): ignored by default, stops everything with Stop Kills On
        block(p, {on(77)});
        CHECK(p.voices_[3].gate, "pad 4 on");
        block(p, {mpc::MidiEvent::cc(0, 123, 0)});
        CHECK(p.voices_[3].gate, "Stop Kills Off: all notes off leaves voice 4 on");
        p.set(kStopKills, 1);
        block(p, {mpc::MidiEvent::cc(0, 123, 0)});
        CHECK(!p.voices_[3].gate, "Stop Kills On: all notes off stops voice 4");
        for (int k = 0; k < kVF; ++k) CHECK(!p.param(mp(k)).automatable && p.param(vp(0, k)).automatable, "mirror %d not automatable, voice param automatable", k);
    }
    {
        // mirrors <-> focused voice
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        p.set(mp(fSpeed), 700.0f);
        waitWorker();
        CHECK(std::fabs(p.get(vp(0, fSpeed)) - 700.0f) < 0.5f, "mirror Speed -> voice 1 (%f)", p.get(vp(0, fSpeed)));
        p.set(vp(0, fPan), -50.0f);
        waitWorker();
        CHECK(std::fabs(p.get(mp(fPan)) + 50.0f) < 0.5f, "voice 1 Pan -> mirror (%f)", p.get(mp(fPan)));
        p.set(vp(2, fSpeed), -1200.0f);
        p.set(kFocus, 2);
        waitWorker();
        CHECK(std::fabs(p.get(mp(fSpeed)) + 1200.0f) < 0.5f, "focus 3: mirror shows voice 3 (%f)", p.get(mp(fSpeed)));
        CHECK(std::fabs(p.get(vp(0, fSpeed)) - 700.0f) < 0.5f, "voice 1 kept its speed (%f)", p.get(vp(0, fSpeed)));
    }
    {
        // speed, snap, directions, re-entry, Rand Pos
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        for (int v = 0; v < 4; ++v) p.set(vp(v, fLevel), 0.708f);
        // pad attack 1 s: after 0.5 s the gain is 0.5^3; release 2 s: after 1 s the ramp is back at 0.5
        p.set(kAtt0 + 3, 1.0f); p.set(kRel0 + 3, 2.0f);
        block(p, {on(77)});
        blocks(p, (int)(0.5 * 44100 / kFr));
        CHECK(std::fabs(p.voices_[3].gain - 0.125f) < 0.01f, "attack 1 s: gain 0.125 at 0.5 s (%f)", p.voices_[3].gain);
        blocks(p, (int)(0.6 * 44100 / kFr));
        CHECK(p.voices_[3].gain > 0.999f, "attack done");
        block(p, {on(77)});   // Latch: off
        blocks(p, (int)(1.0 * 44100 / kFr));
        CHECK(std::fabs(p.voices_[3].ramp - 0.5f) < 0.01f, "release 2 s: ramp 0.5 at 1 s (%f)", p.voices_[3].ramp);
        block(p, {on(72)});
        blocks(p, 2);
        double p0 = p.voices_[0].pos;
        blocks(p, 10);
        double d1 = p.voices_[0].pos - p0;
        CHECK(std::fabs(d1 - 10 * kFr) < 2, "speed 0c: 1 frame per sample (%f)", d1);
        p.set(vp(0, fSpeed), 1200.0f);
        block(p);
        p0 = p.voices_[0].pos;
        blocks(p, 10);
        d1 = p.voices_[0].pos - p0;
        CHECK(std::fabs(d1 - 20 * kFr) < 2, "speed +1200c: 2 frames per sample (%f)", d1);
        // snap to 12-edo: 130c -> 100c
        p.set(vp(0, fSpeed), 130.0f);
        p.set(vp(0, fSnap), 1);
        block(p);
        p0 = p.voices_[0].pos;
        blocks(p, 10);
        d1 = p.voices_[0].pos - p0;
        const double want = 10 * kFr * std::pow(2.0, 100.0 / 1200.0);
        CHECK(std::fabs(d1 - want) < 2, "snap 130c -> 100c (%f want %f)", d1, want);
        // tuning 22edo: 130c -> 109.09c (2 degrees)
        int i22 = -1;
        for (size_t i = 0; i < p.scales_.size(); ++i) if (p.scales_[i].name == "22edo") i22 = (int)i;
        p.set(kTuning, (float)i22);
        waitWorker();
        block(p);
        p0 = p.voices_[0].pos;
        blocks(p, 10);
        d1 = p.voices_[0].pos - p0;
        const double want22 = 10 * kFr * std::pow(2.0, (1200.0 * 2 / 22) / 1200.0);
        CHECK(std::fabs(d1 - want22) < 2, "snap 22edo 130c -> 109.1c (%f want %f)", d1, want22);
        p.set(vp(0, fSnap), 0);
        p.set(vp(0, fSpeed), 0.0f);
        // reverse
        p.set(vp(0, fDir), 1);
        block(p);
        p0 = p.voices_[0].pos;
        blocks(p, 4);
        CHECK(p.voices_[0].pos < p0, "Rev: position goes down");
        // ping-pong on a short loop turns at the end
        p.set(vp(0, fDir), 2);
        p.set(vp(0, fStart), 0.1f);
        p.set(vp(0, fLen), 0.02f);   // 8 s * 0.02 = 0.16 s
        bool sawDown = false, sawUp = false;
        int prevDir = p.voices_[0].dir;
        for (int i = 0; i < 400; ++i)
        {
            block(p);
            const DriftLoop::Voice& vo = p.voices_[0];
            CHECK(vo.pos >= vo.a - 1 && vo.pos <= vo.b + 1, "ping-pong stays in the loop");
            if (vo.dir != prevDir) { if (vo.dir < 0) sawDown = true; else sawUp = true; prevDir = vo.dir; }
            if (g_fail > 20) break;
        }
        CHECK(sawDown && sawUp, "ping-pong turned both ways");
        // forward with Rand Pos: the loop varies within +- one loop length and keeps >= 50 ms
        p.set(vp(0, fDir), 0);
        p.set(vp(0, fRand), 100.0f);
        double a0 = 1e9, b1 = -1e9;
        const Sample& s = *p.sampleOf(0);
        const double st = 0.1 * s.frames, L = 0.02 * s.frames;
        for (int i = 0; i < 2000; ++i)
        {
            block(p);
            const DriftLoop::Voice& vo = p.voices_[0];
            a0 = std::min(a0, vo.a); b1 = std::max(b1, vo.b);
            CHECK(vo.b - vo.a >= 0.05 * s.rate - 1, "loop >= 50 ms");
            if (g_fail > 20) break;
        }
        CHECK(a0 < st - 0.3 * L && a0 >= st - L - 1, "Rand Pos moved the start (%f, set %f)", a0, st);
        CHECK(b1 > st + L + 0.3 * L && b1 <= st + 2 * L + 1, "Rand Pos moved the end (%f)", b1);
        // re-entry Restart: the position goes to the start when the pad opens the gate
        p.set(vp(0, fRand), 0.0f);
        block(p, {on(72)});            // off (Latch)
        p.set(vp(0, fEntry), 1);
        blocks(p, 30);
        block(p, {on(72)});            // on: Restart
        CHECK(std::fabs(p.voices_[0].pos - (st + kFr)) < 2 || std::fabs(p.voices_[0].pos - st) < kFr + 2, "Restart: from the loop start (%f, start %f)", p.voices_[0].pos, st);
    }
    {
        // touch: field markers, waveform markers, list
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        // voice 3 to pan +50, level -6 dB; press on its marker centre, drag
        p.set(vp(2, fPan), 50.0f);
        p.set(vp(2, fLevel), 0.708f);
        const float lx = (50.0f + 100.0f) / 200.0f, ly = 0.708f;
        const float cxp = lx * (DriftLoop::kFieldW - DriftLoop::kMarker) + DriftLoop::kMarker / 2;
        const float cyp = ly * (DriftLoop::kFieldH - DriftLoop::kMarker) + DriftLoop::kMarker / 2;
        const float cx = fpx(cxp), cy = fpy(cyp);
        touch(p, kFTouchX, kFTouchY, cx, cy);
        waitWorker();
        CHECK(p.getInt(kFocus) == 2, "a press on marker 3 focuses voice 3 (%d)", p.getInt(kFocus));
        touch(p, kFTouchX, kFTouchY, fpx(cxp - 120), fpy(cyp + 40));
        waitWorker();
        CHECK(p.get(vp(2, fPan)) < 30.0f, "drag left moves pan (%f)", p.get(vp(2, fPan)));
        CHECK(p.get(vp(2, fLevel)) > 0.71f, "drag up raises the level (%f)", p.get(vp(2, fLevel)));
        lift(p, kFTouchX, kFTouchY);
        waitWorker();
        CHECK(p.ft_.target == -1 && !p.ft_.down, "lift ends the drag");
        CHECK(p.get(mp(fPan)) == p.get(vp(2, fPan)) && p.get(mp(fLevel)) == p.get(vp(2, fLevel)), "field drag: mirrors follow (%f %f)", p.get(mp(fPan)), p.get(vp(2, fPan)));
        // a Q-Link turn after the drag edits from the dragged value (no snap back)
        p.set(mp(fRand), 10.0f);
        waitWorker();
        CHECK(p.get(vp(2, fPan)) == p.get(mp(fPan)), "pan kept after another mirror turn");
        // a press on empty field moves nothing
        const float before = p.get(vp(0, fPan));
        touch(p, kFTouchX, kFTouchY, 0.02f, 0.98f);
        touch(p, kFTouchX, kFTouchY, 0.3f, 0.5f);
        lift(p, kFTouchX, kFTouchY);
        waitWorker();
        CHECK(p.get(vp(0, fPan)) == before, "press on empty field moves no marker");

        // waveform of voice 3 (whole sample): drag the start marker from 0 to 25 %
        p.set(kFocus, 2);
        waitWorker();
        touch(p, kWTouchX, kWTouchY, wpx(0.005f), 0.5f);
        touch(p, kWTouchX, kWTouchY, wpx(0.25f), 0.5f);
        lift(p, kWTouchX, kWTouchY);
        waitWorker();
        CHECK(std::fabs(p.get(vp(2, fStart)) - 0.25f) < 0.01f, "start dragged to 25 %% (%f)", p.get(vp(2, fStart)));
        CHECK(std::fabs(p.get(vp(2, fLen)) - 0.75f) < 0.01f, "end stayed (length %f)", p.get(vp(2, fLen)));
        // drag inside the loop: move, length kept
        touch(p, kWTouchX, kWTouchY, wpx(0.6f), 0.5f);
        touch(p, kWTouchX, kWTouchY, wpx(0.5f), 0.5f);
        lift(p, kWTouchX, kWTouchY);
        waitWorker();
        CHECK(std::fabs(p.get(vp(2, fStart)) - 0.15f) < 0.01f, "loop moved left by 10 %% (%f)", p.get(vp(2, fStart)));
        CHECK(std::fabs(p.get(vp(2, fLen)) - 0.75f) < 0.01f, "length kept (%f)", p.get(vp(2, fLen)));
        CHECK(std::fabs(p.get(kMkStart) - 0.15f) < 0.01f, "start marker shown at 15 %% (%f)", p.get(kMkStart));
        CHECK(p.get(mp(fStart)) == p.get(vp(2, fStart)) && p.get(mp(fLen)) == p.get(vp(2, fLen)), "waveform drag: mirrors follow");
        // zoom 4: a fixed finger offset gives a fixed loop offset (no runaway while the view re-centres)
        p.set(vp(2, fStart), 0.40f); p.set(vp(2, fLen), 0.10f);
        p.set(kZoom, 4.0f);
        waitWorker();
        // view: width 25 %, centred on the loop centre 45 % -> 32.5 % .. 57.5 %; the loop is 40-50 % = 30-70 % of the view
        touch(p, kWTouchX, kWTouchY, wpx(0.50f), 0.5f);   // inside the loop
        for (int i = 1; i <= 10; ++i) { touch(p, kWTouchX, kWTouchY, wpx(0.50f + 0.01f * i), 0.5f); std::this_thread::sleep_for(std::chrono::milliseconds(8)); }
        waitWorker();
        CHECK(std::fabs(p.get(vp(2, fStart)) - (0.40f + 0.10f * 0.25f)) < 0.003f, "zoom 4: 10 %% of the view moves the loop 2.5 %% (%f)", p.get(vp(2, fStart)));
        lift(p, kWTouchX, kWTouchY);
        p.set(kZoom, 1.0f);
        waitWorker();
        // the waveform columns are drawn in voice 3's colour range
        int nonzero = 0;
        for (int c = 0; c < kCols; ++c) { const int fr = p.getInt(kWave0 + c); CHECK(fr / kLevels == 2, "column colour = voice 3"); if (fr % kLevels) ++nonzero; if (g_fail > 20) break; }
        CHECK(nonzero > 20, "waveform drawn (%d columns; sample 3 is sparse clicks)", nonzero);

        // list: open (the folder of voice 3's file: .., test1 .. test4), tap row 3 -> voice 3 gets test2-metal
        p.set(kListOpen, 1);
        waitWorker();
        const float rowY = 1.0f - (2.5f * DriftLoop::kListPitch) / DriftLoop::listPadH();
        const float mirrorBefore = p.getNormalised(mp(fSample));
        touch(p, kLTouchX, kLTouchY, 0.5f, rowY);
        lift(p, kLTouchX, kLTouchY);
        waitWorker();
        CHECK(vname(p, 2) == "test2-metal", "list tap picks test2-metal (%s)", vname(p, 2).c_str());
        // the MPC re-reads a name only when the parameter value changes: the mirror's value must change too
        CHECK(p.getNormalised(mp(fSample)) != mirrorBefore, "list pick: the mirror Sample value changes (so the MPC shows the new name)");
        CHECK(p.getInt(kListOpen) == 0, "a pick closes the list");
        std::string t;
        p.formatValue(mp(fSample), 0, t);
        CHECK(t == "test2-metal", "list pick: the mirror shows the new name (%s)", t.c_str());
        p.formatValue(kListRow0, 0, t);
        CHECK(t == "..", "row 1 is the way up (%s)", t.c_str());
        p.formatValue(kListRow0 + 1, 0, t);
        CHECK(t == "test1-drone", "row 2 text (%s)", t.c_str());
        // up: the drive list (driftLoop samples, Internal, ...)
        p.set(kListOpen, 1);
        waitWorker();
        touch(p, kLTouchX, kLTouchY, 0.5f, 1.0f - (0.5f * DriftLoop::kListPitch) / DriftLoop::listPadH());
        lift(p, kLTouchX, kLTouchY);
        waitWorker();
        p.formatValue(kListRow0, 0, t);
        CHECK(t == "driftLoop samples/", "up from the plugin samples shows the drives (%s)", t.c_str());

        // the old file of voice 3 (test3-clicks) is used by no voice now: it leaves the cache and is freed
        blocks(p, 3);
        waitWorker();
        CHECK(p.cache_.size() == 3 && p.retired_.empty(), "unused file freed (cache %d, retired %d)", (int)p.cache_.size(), (int)p.retired_.size());
        // a file over 5 minutes is refused before it is read (header: 301 s of 16-bit mono)
        {
            const std::string longWav = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/driftloop_long.wav";
            FILE* f = std::fopen(longWav.c_str(), "wb");
            const uint32_t rate = 44100, data = rate * 2 * 301;
            auto u32 = [&](uint32_t x) { std::fwrite(&x, 4, 1, f); };
            auto u16 = [&](uint16_t x) { std::fwrite(&x, 2, 1, f); };
            std::fwrite("RIFF", 1, 4, f); u32(36 + data); std::fwrite("WAVEfmt ", 1, 8, f); u32(16); u16(1); u16(1); u32(rate); u32(rate * 2); u16(2); u16(16);
            std::fwrite("data", 1, 4, f); u32(data);
            std::fclose(f);
            const std::string before = vname(p, 1);
            CHECK(!p.assignVoice(1, longWav, true, true), "a 301 s file is refused");
            CHECK(vname(p, 1) == before && p.sampleOf(1), "the voice keeps its sample (%s)", vname(p, 1).c_str());
            p.formatValue(kListTitle, 0, t);
            CHECK(t.find("over 5 min") != std::string::npos, "status says why (%s)", t.c_str());
            std::remove(longWav.c_str());
        }
        // state: names are stored; a renamed / missing file shows "(missing)"
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        CHECK(st.size() > 8 && st[0] == 3, "extra state written (paths + gestures, version 3)");
        std::vector<uint8_t> bad = {1, 3, 'x', 'y', 'z', 0, 0, 0};   // a 0.1.0 project with a file that is gone
        p.loadExtraState(bad.data(), bad.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(p.missing_[0].load() && !p.sampleOf(0), "a missing file is flagged");
        p.formatValue(vp(0, fSample), 0, t);
        CHECK(t == "(missing) xyz", "missing shown (%s)", t.c_str());
        p.loadExtraState(st.data(), st.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(!p.missing_[0].load() && vname(p, 2) == "test2-metal" && vname(p, 0) == "test1-drone", "paths restored (%s)", vname(p, 2).c_str());
        // after a load the mirrors come from the focused voice, not the other way round
        p.set(kFocus, 2);
        waitWorker();
        p.set(vp(2, fSpeed), 500.0f); p.set(mp(fSpeed), -900.0f);   // as a chunk would set them (mirror out of step)
        p.loadExtraState(st.data(), st.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(std::fabs(p.get(vp(2, fSpeed)) - 500.0f) < 0.5f && std::fabs(p.get(mp(fSpeed)) - 500.0f) < 0.5f,
              "after a load the voice value wins (voice %f, mirror %f)", p.get(vp(2, fSpeed)), p.get(mp(fSpeed)));
    }
    {
        // envelope: the shape over each loop pass; editing by touch
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        p.set(vp(0, fLevel), 1.0f);
        p.set(vp(0, fStart), 0.0f); p.set(vp(0, fLen), 1.0f);   // drone, 8 s
        // 3 points: 1 at the ends, 0 in the middle
        p.set(eCount(0), 3);
        p.set(eX(0, 0), 0); p.set(eY(0, 0), 1);
        p.set(eX(0, 1), 0.5f); p.set(eY(0, 1), 0);
        p.set(eX(0, 2), 1); p.set(eY(0, 2), 1);
        block(p, {on(72)});
        blocks(p, 20);
        const float early = g_peak;
        const Sample& s0 = *p.sampleOf(0);
        while (p.voices_[0].pos < 0.5 * s0.frames - 2000) block(p);
        blocks(p, 10);
        CHECK(g_peak < early * 0.1f, "envelope near 0 in the middle of the loop (%f vs %f)", g_peak, early);
        waitWorker();
        CHECK(std::fabs(p.get(eHead(0)) - 0.5f) < 0.05f, "envelope playhead at 50 %% (%f)", p.get(eHead(0)));
        // rate 1/2: one envelope pass over two loop passes
        p.set(eRate(0), 2);
        blocks(p, 2);
        waitWorker();
        const float hd = p.get(eHead(0));
        CHECK(std::fabs(hd - 0.25f) < 0.05f || std::fabs(hd - 0.75f) < 0.05f, "rate 1/2: playhead at 25 or 75 %% (%f)", hd);
        // RATE / TIME knob: follows Rate in Loop; turning it sets Rate; in Free it sets Time
        waitWorker();
        CHECK(std::fabs(p.get(kRT0 + 0) - 2.0f / 6.0f) < 0.01f, "Rate/Time knob shows rate 1/2 (%f)", p.get(kRT0));
        p.set(kRT0 + 0, 5.0f / 6.0f);
        waitWorker();
        CHECK(p.getInt(eRate(0)) == 5, "knob sets Rate 4 (%d)", p.getInt(eRate(0)));
        p.set(eRate(0), 2);
        waitWorker();
        // Free: the envelope runs on its own time (0.5 s per pass), not on the loop
        p.set(kEnvSync0 + 0, 1);
        waitWorker();
        p.set(kRT0 + 0, std::log(0.5f / 0.05f) / std::log(600.0f));   // the knob in Free = Time 0.5 s
        waitWorker();
        CHECK(std::fabs(p.get(kEnvTime0 + 0) - 0.5f) < 0.01f, "knob sets Time 0.5 s in Free (%f)", p.get(kEnvTime0 + 0));
        block(p);   // first block in Free (the phase starts from 0 there)
        const float h0 = p.envPhase_[0].load();
        blocks(p, 43);   // 43 * 128 / 44100 = 0.1248 s = 0.25 of a pass
        float dph = p.envPhase_[0].load() - h0; if (dph < 0) dph += 1;
        CHECK(std::fabs(dph - 0.25f) < 0.01f, "Free 0.5 s: a quarter pass in 0.125 s (%f)", dph);

        // touch on the ENV 2 canvas: tap empty adds a point, drag moves it, double tap removes it
        auto epx = [](float f) { return (f * DriftLoop::kEnvW + DriftLoop::kPadM) / (DriftLoop::kEnvW + 2 * DriftLoop::kPadM); };
        auto epy = [](float f) { return (f * DriftLoop::kEnvH + DriftLoop::kPadM) / (DriftLoop::kEnvH + 2 * DriftLoop::kPadM); };
        CHECK(p.getInt(eCount(1)) == 2, "new envelope has 2 points");
        touch(p, eTX(1), eTY(1), epx(0.3f), epy(0.4f));
        lift(p, eTX(1), eTY(1));
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 3 && std::fabs(p.get(eX(1, 1)) - 0.3f) < 0.01f && std::fabs(p.get(eY(1, 1)) - 0.4f) < 0.01f,
              "tap adds a point at 0.3 / 0.4 (%d, %f, %f)", p.getInt(eCount(1)), p.get(eX(1, 1)), p.get(eY(1, 1)));
        touch(p, eTX(1), eTY(1), epx(0.3f), epy(0.4f));
        touch(p, eTX(1), eTY(1), epx(0.6f), epy(0.8f));
        lift(p, eTX(1), eTY(1));
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 3 && std::fabs(p.get(eX(1, 1)) - 0.6f) < 0.01f && std::fabs(p.get(eY(1, 1)) - 0.8f) < 0.01f,
              "drag moves the point (%f, %f)", p.get(eX(1, 1)), p.get(eY(1, 1)));
        touch(p, eTX(1), eTY(1), epx(1.0f), epy(1.0f));   // the last point (at 1 / 1): up / down only
        touch(p, eTX(1), eTY(1), epx(0.7f), epy(0.3f));
        lift(p, eTX(1), eTY(1));
        waitWorker();
        CHECK(std::fabs(p.get(eX(1, 2)) - 1.0f) < 0.001f && std::fabs(p.get(eY(1, 2)) - 0.3f) < 0.02f, "last point moves up / down only (%f, %f)", p.get(eX(1, 2)), p.get(eY(1, 2)));
        for (int k = 0; k < 2; ++k) { touch(p, eTX(1), eTY(1), epx(0.6f), epy(0.8f)); lift(p, eTX(1), eTY(1)); std::this_thread::sleep_for(std::chrono::milliseconds(30)); }
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 2, "double tap removes the point (%d)", p.getInt(eCount(1)));
        // CLEAR resets the shape (2 points, flat at 100 %)
        touch(p, eTX(1), eTY(1), epx(0.5f), epy(0.2f)); lift(p, eTX(1), eTY(1));
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 3, "a point was added before CLEAR");
        p.set(kClear0 + 1, 1);
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 2 && p.get(eY(1, 0)) == 1.0f && p.get(eY(1, 1)) == 1.0f && p.getInt(kClear0 + 1) == 0, "CLEAR: flat at 100 %%, button back off");
        p.set(gY(1, 1, 0), 0.9f); p.set(kClear0 + kVoices + 1, 1);
        waitWorker();
        CHECK(p.get(gY(1, 1, 0)) == 0.5f, "pan CLEAR: flat at the centre (%f)", p.get(gY(1, 1, 0)));
        // set the lowered end again for the column check below
        touch(p, eTX(1), eTY(1), epx(1.0f), epy(1.0f)); touch(p, eTX(1), eTY(1), epx(1.0f), epy(0.3f)); lift(p, eTX(1), eTY(1));
        // columns follow the shape
        waitWorker();
        CHECK(p.getInt(eCol(1, 0)) == kEnvLevels - 1, "column 0 at the top (%d)", p.getInt(eCol(1, 0)));
        CHECK(p.getInt(eCol(1, kEnvCols - 1)) < kEnvLevels / 2, "last column follows the lowered end (%d)", p.getInt(eCol(1, kEnvCols - 1)));
    }
    {
        // pan envelope: an offset around the field pan; off for a stereo sample
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        p.set(vp(0, fLevel), 1.0f); p.set(vp(0, fPan), 0.0f); p.set(kAtt0, 0.001f);
        p.set(gY(1, 0, 0), 1.0f); p.set(gY(1, 0, 1), 1.0f);   // flat at the top = +100 (hard right)
        static float l[128], r[128]; float* o[2] = {l, r};
        auto energy = [&](float& el, float& er) {
            el = er = 0;
            for (int b = 0; b < 40; ++b)
            {
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128;
                p.process(c);
                if (b >= 20) for (int i = 0; i < 128; ++i) { el += l[i] * l[i]; er += r[i] * r[i]; }
            }
        };
        block(p, {on(72)});
        float el, er;
        energy(el, er);
        CHECK(er > 100 * el, "mono: pan envelope at the top pans hard right (L %f R %f)", el, er);
        p.set(gY(1, 0, 0), 0.5f); p.set(gY(1, 0, 1), 0.5f);   // centre = no change
        energy(el, er);
        CHECK(std::fabs(el - er) < 0.05f * (el + er), "centre: no change (L %f R %f)", el, er);
        // stereo sample: the pan envelope is off
        p.set(gY(1, 0, 0), 1.0f); p.set(gY(1, 0, 1), 1.0f);
        const_cast<Sample*>(p.sampleOf(0))->r = p.sampleOf(0)->l;
        energy(el, er);
        CHECK(std::fabs(el - er) < 0.05f * (el + er), "stereo: pan envelope off (L %f R %f)", el, er);
        waitWorker();
        CHECK(p.getInt(kPStereo0) == 1, "stereo flag shown");
    }
    {
        // crossfade must not leave a gap (user 2026-11-29: "it creates pauses"): the quietest 10 ms window around the
        // wraps / turns stays near the level of the drone, for Fwd, Rev and Ping on a loop at the start of the sample
        for (int dir = 0; dir < 3; ++dir)
        {
            DriftLoop p;
            p.prepare(44100, 512);
            p.reset();
            p.set(kXfade, 200.0f);
            p.set(vp(0, fLevel), 1.0f); p.set(kAtt0, 0.001f);
            p.set(vp(0, fDir), (float)dir);
            p.set(vp(0, fStart), 0.0f); p.set(vp(0, fLen), 0.12f);   // the first 0.96 s of the drone
            static float l[128], r[128]; float* o[2] = {l, r};
            std::vector<float> outv;
            for (int b = 0; b < 1400; ++b)   // about 4 s: several wraps
            {
                std::vector<mpc::MidiEvent> ev;
                if (b == 0) ev.push_back(mpc::MidiEvent::noteOn(0, 72, 100));
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                p.process(c);
                for (int i = 0; i < 128; ++i) outv.push_back(l[i]);
            }
            const int W = 441;
            float minRms = 1e9f, sum = 0; int cnt = 0;
            for (size_t k = 4410; k + W < outv.size(); k += W)
            {
                float e = 0; for (int i = 0; i < W; ++i) e += outv[k + i] * outv[k + i];
                const float rms = std::sqrt(e / W);
                minRms = std::min(minRms, rms); sum += rms; ++cnt;
            }
            const float mean = sum / cnt;
            CHECK(minRms > 0.3f * mean, "dir %d: no gap at the wraps (quietest 10 ms %f, mean %f)", dir, minRms, mean);
        }
    }
    {
        // gesture recorder (pads 5-8 = notes 79 81 83 84): hold = record, release = loop playback, double tap = clear
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        block(p, {on(79)});                         // pad 5: record voice 1
        waitWorker();
        CHECK(p.gest_[0].state == 1 && p.getInt(kGState0) == 1, "pad 5 held: recording");
        for (int k = 0; k <= 20; ++k)              // move the circle left -> right over ~200 ms, speed changes too
        {
            p.set(vp(0, fPan), -100.0f + 10.0f * k);
            p.set(vp(0, fSpeed), 60.0f * k);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        block(p, {off(79)});
        waitWorker();
        CHECK(p.gest_[0].state == 2 && p.gest_[0].x.size() >= 15, "release: playing (%d samples)", (int)p.gest_[0].x.size());
        CHECK(p.gest_[0].hasSpeed, "speed change recorded");
        float mn = 1e9f, mx = -1e9f, smn = 1e9f, smx = -1e9f;
        for (int k = 0; k < 40; ++k)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            mn = std::min(mn, p.get(vp(0, fPan))); mx = std::max(mx, p.get(vp(0, fPan)));
            smn = std::min(smn, p.get(vp(0, fSpeed))); smx = std::max(smx, p.get(vp(0, fSpeed)));
        }
        CHECK(mn < -60.0f && mx > 60.0f, "playback moves the circle across (%f .. %f)", mn, mx);
        CHECK(smx - smn > 600.0f, "playback moves the speed (%f .. %f)", smn, smx);
        // a touch on the playing circle is ignored
        CHECK(p.gest_[0].state == 2, "still playing");
        // the gesture is saved in the project
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        DriftLoop q;
        q.prepare(44100, 512);
        q.loadExtraState(st.data(), st.size());
        CHECK(q.gest_[0].state == 2 && q.gest_[0].x.size() == p.gest_[0].x.size() && q.gest_[0].hasSpeed, "gesture restored from the state");
        // double tap clears
        block(p, {on(79)}); block(p, {off(79)});
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        block(p, {on(79)}); block(p, {off(79)});
        waitWorker();
        CHECK(p.gest_[0].state == 0 && p.getInt(kGState0) == 0, "double tap clears (state %d)", p.gest_[0].state);
        // a gesture without a speed change leaves Speed free
        block(p, {on(81)});                         // pad 6: voice 2
        for (int k = 0; k <= 10; ++k) { p.set(vp(1, fPan), -50.0f + 10.0f * k); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
        block(p, {off(81)});
        waitWorker();
        CHECK(p.gest_[1].state == 2 && !p.gest_[1].hasSpeed, "no speed change: Speed not recorded");
        p.set(vp(1, fSpeed), 500.0f);
        waitWorker();
        CHECK(std::fabs(p.get(vp(1, fSpeed)) - 500.0f) < 0.5f, "Speed stays free during playback (%f)", p.get(vp(1, fSpeed)));
        // LEARN takes 8 pads: 4 voices, then 4 gesture pads
        p.set(kLearn, 1);
        waitWorker();
        for (int k = 0; k < 8; ++k) { block(p, {on(40 + k)}); block(p, {off(40 + k)}); waitWorker(); }
        CHECK(p.getInt(kNote0 + 3) == 43 && p.getInt(kGNote0) == 44 && p.getInt(kGNote0 + 3) == 47 && p.getInt(kLearn) == 0,
              "LEARN: voice notes 40-43, gesture notes 44-47 (%d %d %d)", p.getInt(kNote0 + 3), p.getInt(kGNote0), p.getInt(kGNote0 + 3));
    }
    {
        // a silent voice only moves its position (Ghost): it advances 1 frame per sample and wraps inside its loop
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        blocks(p, 2);
        const double p0 = p.voices_[0].pos;
        blocks(p, 10);
        CHECK(std::fabs((p.voices_[0].pos - p0) - 10 * kFr) < 2, "off voice: position moves on (%f)", p.voices_[0].pos - p0);
        CHECK(g_peak == 0.0f, "off voice: silent");
        p.set(vp(0, fStart), 0.1f); p.set(vp(0, fLen), 0.01f);
        for (int i = 0; i < 300; ++i) { block(p); const auto& vo = p.voices_[0]; CHECK(vo.pos >= vo.a - 1 && vo.pos < vo.b + 1, "off voice wraps inside its loop"); if (g_fail > 20) break; }
    }
    {
        // envelope + crossfade must not click (user 2026-11-29): with a ramp envelope (0 at the start, 1 at the end of
        // each pass) the largest sample-to-sample step stays near the largest step of the flat envelope
        auto maxStep = [](int dir, bool ramp) {
            DriftLoop p;
            p.prepare(44100, 512);
            p.reset();
            p.set(kXfade, 50.0f);
            p.set(vp(0, fLevel), 1.0f); p.set(kAtt0, 0.001f);
            p.set(vp(0, fDir), (float)dir);
            p.set(vp(0, fStart), 0.3f); p.set(vp(0, fLen), 0.05f);
            if (ramp) { p.set(eY(0, 0), 0.0f); p.set(eY(0, 1), 1.0f); }
            static float l[128], r[128]; float* o[2] = {l, r};
            float prev = 0, mx = 0;
            for (int b = 0; b < 1500; ++b)
            {
                std::vector<mpc::MidiEvent> ev;
                if (b == 0) ev.push_back(mpc::MidiEvent::noteOn(0, 72, 100));
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                p.process(c);
                for (int i = 0; i < 128; ++i) { if (b > 10) mx = std::max(mx, std::fabs(l[i] - prev)); prev = l[i]; }
            }
            return mx;
        };
        for (int dir = 0; dir < 3; ++dir)
        {
            const float flat = maxStep(dir, false), ramp = maxStep(dir, true);
            CHECK(ramp < 1.5f * flat, "dir %d: envelope across the crossfade does not click (step %f, flat %f)", dir, ramp, flat);
        }
    }
    {
        // ping-pong turn: with a crossfade the largest sample step at the turns is smaller than with none
        auto maxStep = [](float xf) {
            DriftLoop p;
            p.prepare(44100, 512);
            p.reset();
            p.set(kXfade, xf);
            p.set(vp(1, fLevel), 1.0f);
            p.set(vp(1, fDir), 2);
            p.set(vp(1, fStart), 0.31f); p.set(vp(1, fLen), 0.013f);
            static float l[128], r[128]; float* o[2] = {l, r};
            float prev = 0, mx = 0;
            for (int b = 0; b < 1500; ++b)
            {
                std::vector<mpc::MidiEvent> ev;
                if (b == 0) ev.push_back(mpc::MidiEvent::noteOn(0, 74, 100));
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                p.process(c);
                for (int i = 0; i < 128; ++i) { if (b > 10) mx = std::max(mx, std::fabs(l[i] - prev)); prev = l[i]; }
            }
            return mx;
        };
        const float hard = maxStep(0), soft = maxStep(50);
        CHECK(soft < hard, "ping-pong crossfade smooths the turns (step %f with 50 ms, %f with 0)", soft, hard);
    }
    std::printf(g_fail ? "%d FAILED\n" : "all tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
