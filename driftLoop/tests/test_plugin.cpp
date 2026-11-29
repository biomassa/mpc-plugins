// Tests for driftLoop: pads (Latch / Hold), focus, mirrors, speed / snap, directions, Rand Pos, re-entry,
// touch gestures (field, waveform, list), the waveform display and the state.
#define private public
#include "../src/DriftLoop.cpp"
#undef private

#include <cstdio>
#ifdef __APPLE__
// heap allocations on this thread while g_count is set (macOS malloc logger: called for every malloc / free)
extern "C" void (*malloc_logger)(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
#include <pthread.h>
// no thread_local here: its first use allocates inside the hook (recursion). Count only this (the test's) thread.
static std::atomic<bool> g_count{false};
static pthread_t g_countThread;
static std::atomic<int> g_allocs{0};
static void countAllocs(uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t)
{
    if (g_count.load(std::memory_order_relaxed) && (type & 2) && pthread_equal(pthread_self(), g_countThread)) g_allocs.fetch_add(1);
}
#endif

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
        CHECK(st.size() > 8 && st[0] == 5, "extra state written (paths + gestures + playing voices, version 5)");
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
        std::this_thread::sleep_for(std::chrono::milliseconds(150));   // playheads go out 15 x per second: wait 2 periods
        CHECK(p.focus() == 0 && std::fabs(p.get(mHead(0)) - 0.5f) < 0.05f, "envelope playhead (AMP ENV, focused voice 1) at 50 %% (%f)", p.get(mHead(0)));
        // rate 1/2: one envelope pass over two loop passes
        p.set(eRate(0), 2);
        blocks(p, 2);
        waitWorker();
        const float hd = p.get(mHead(0));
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
    {
        // ---- Stretch mode (user 2026-11-29) ----
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        CHECK(p.getInt(sStretch(0)) == 0 && std::fabs(p.get(sPitch(0))) < 0.01f && std::fabs(timeOf(p.get(sTime(0))) - 1.0) < 1e-6,
              "defaults: VARI, Pitch 0, Time 1x");
        CHECK(DriftLoop::timeText(0.0f) == "Freeze" && DriftLoop::timeText(0.25f) == "0.50x" && DriftLoop::timeText(0.5f) == "1.00x"
              && DriftLoop::timeText(0.75f) == "2.00x" && DriftLoop::timeText(1.0f) == "4.00x", "Time text: Freeze, 0.50x, 1.00x, 2.00x, 4.00x");
        std::string nm;
        CHECK(!p.formatName(mp(fSpeed), nm), "VARI: the Speed knob keeps its name");
        p.set(sStretch(0), 1);
        CHECK(p.formatName(mp(fSpeed), nm) && nm == "Pitch", "STRETCH: the Speed knob is called Pitch (%s)", nm.c_str());
        { std::string t; p.formatValue(mp(fSpeed), 700.0f, t); CHECK(t.rfind("+700.0c", 0) == 0, "STRETCH: mirror text = Pitch (+-2400 c, as Speed) (%s)", t.c_str()); }
        // mirrors: Time and Stretch follow the focused voice; the Speed mirror drives Pitch in STRETCH
        p.set(kFTime, 0.25f); waitWorker();
        CHECK(std::fabs(p.get(sTime(0)) - 0.25f) < 1e-4f, "Time mirror -> voice 1 (%f)", p.get(sTime(0)));
        p.set(mp(fSpeed), 600.0f); waitWorker();
        CHECK(std::fabs(p.get(sPitch(0)) - 600.0f) < 0.5f && std::fabs(p.get(vp(0, fSpeed))) < 0.5f, "Speed mirror -> Pitch 600c in STRETCH, Speed kept (%f %f)", p.get(sPitch(0)), p.get(vp(0, fSpeed)));
        { std::string t; p.formatValue(kHdrSpd, 0, t); CHECK(t == "+600.0c  T 0.50x", "header text in STRETCH (%s)", t.c_str()); }
        p.set(sStretch(0), 0); waitWorker();
        CHECK(std::fabs(p.get(mp(fSpeed))) < 0.5f, "back to VARI: the mirror shows Speed again (%f)", p.get(mp(fSpeed)));
        p.set(sStretch(0), 1); p.set(sPitch(0), 0.0f); waitWorker();

        // sound: voice 1 (drone), whole sample, Time 0.5x: plays, finite, the heard position moves at half rate
        p.set(vp(0, fLevel), 1.0f);
        block(p, {on(72)});
        float pk = 0; bool finite = true;
        for (int b = 0; b < 100; ++b) { block(p); pk = std::max(pk, g_peak); finite = finite && std::isfinite(g_peak); }
        CHECK(finite && pk > 0.01f, "STRETCH plays (peak %f)", pk);
        double p0 = p.posFrames_[0].load();
        blocks(p, 172);   // 0.5 s
        double moved = p.posFrames_[0].load() - p0;
        CHECK(moved > 0.4 * 0.5 * 44100 && moved < 0.6 * 0.5 * 44100, "Time 0.5x: heard position moved %.0f frames in 0.5 s (want ~11025)", moved);
        // Freeze: the position stands still, the sound goes on
        p.set(sTime(0), 0.0f);
        blocks(p, 60);
        p0 = p.posFrames_[0].load(); pk = 0;
        for (int b = 0; b < 100; ++b) { block(p); pk = std::max(pk, g_peak); }
        CHECK(std::fabs(p.posFrames_[0].load() - p0) < 1.0 && pk > 0.01f, "Freeze: position still (%f), sound on (%f)", p.posFrames_[0].load() - p0, pk);
        // Pitch +1200 c: on the metal sample (voice 2) the zero crossings grow as much as with varispeed +1200 c
        // (measured 2026-11-29: varispeed x1.94, Stretch x2.0; on the drone zero crossings do not follow pitch)
        auto zc = [](int mode, float cents) {
            DriftLoop q;
            q.prepare(44100, 512);
            q.reset();
            q.set(vp(1, fLevel), 1.0f);
            if (mode) { q.set(sStretch(1), 1); q.set(sPitch(1), cents); } else q.set(vp(1, fSpeed), cents);
            static float l[128], r[128]; float* o[2] = {l, r};
            int z = 0; float prev = 0;
            for (int b = 0; b < 400; ++b)
            {
                std::vector<mpc::MidiEvent> ev;
                if (b == 0) ev.push_back(mpc::MidiEvent::noteOn(0, 74, 100));
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                q.process(c);
                if (b >= 56) for (int i = 0; i < 128; ++i) { if ((l[i] >= 0) != (prev >= 0)) ++z; prev = l[i]; }
            }
            return (double)z;
        };
        const double rv = zc(0, 1200) / zc(0, 0), rs = zc(1, 1200) / zc(1, 0), rd = zc(1, -1200) / zc(1, 0);
        CHECK(std::fabs(rs - rv) < 0.15 * rv, "Pitch +1200c: zero crossings x%.2f (varispeed +1200c x%.2f)", rs, rv);
        CHECK(rd > 0.4 && rd < 0.6, "Pitch -1200c: zero crossings x%.2f", rd);
        // user 2026-11-29: Pitch +-2400 c
        const double rv2 = zc(0, 2400) / zc(0, 0), rs2 = zc(1, 2400) / zc(1, 0), rd2 = zc(1, -2400) / zc(1, 0);
        CHECK(std::fabs(rs2 - rv2) < 0.15 * rv2, "Pitch +2400c: zero crossings x%.2f (varispeed +2400c x%.2f)", rs2, rv2);
        CHECK(rd2 > 0.17 && rd2 < 0.33, "Pitch -2400c: zero crossings x%.2f", rd2);
        {
            // at a start, Bungee never reads before the pre-filled ring (frames before it would be silence)
            long worst = 1 << 30;
            for (float c : {-2400.0f, -1200.0f, 2400.0f}) for (float tk : {0.0f, 0.5f, 0.75f, 1.0f})
            {
                DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
                q.set(vp(1, fLevel), 1.0f); q.set(sStretch(1), 1); q.set(sPitch(1), c); q.set(sTime(1), tk); waitWorker();
                block(q, {on(74)}); blocks(q, 30);
                worst = std::min(worst, q.str_[1].minBegin);
            }
            CHECK(worst >= 0, "Pitch +-2400 c, Time 0-4x: Bungee reads inside the pre-fill (earliest frame %ld)", worst);
        }
        p.set(sPitch(0), 0.0f);
#ifdef __APPLE__
        // no heap allocation on the audio thread once a Stretch voice runs (after a warm-up)
        blocks(p, 200);
        g_countThread = pthread_self(); malloc_logger = countAllocs; g_allocs = 0; g_count = true;
        { void* (*volatile m)(size_t) = std::malloc; void* x = m(4000); std::free(x); }   // positive control: the counter sees this
        const int control = g_allocs.exchange(0);
        CHECK(control >= 1, "allocation counter works (%d)", control);
        for (int b = 0; b < 400; ++b)
        {
            // parameter writes come from the host, not process(): outside the counting window
            if (b == 100) { g_count = false; p.set(sPitch(0), 500.0f); g_count = true; }
            if (b == 200) { g_count = false; p.set(sTime(0), 0.8f); g_count = true; }
            block(p);
        }
        g_count = false; malloc_logger = nullptr;
        CHECK(g_allocs.load() == 0, "STRETCH: no heap allocations in process() after warm-up (%d)", g_allocs.load());
        p.set(sPitch(0), 0.0f); p.set(sTime(0), 0.5f);
#endif
    }
    {
        // VARI <-> STRETCH while a voice sounds: a 20 ms crossfade, no click (largest step near the steady largest step)
        auto run = [](bool sw) {
            DriftLoop p;
            p.prepare(44100, 512);
            p.reset();
            p.set(vp(0, fLevel), 1.0f);
            static float l[128], r[128]; float* o[2] = {l, r};
            float prev = 0, mx = 0;
            for (int b = 0; b < 700; ++b)
            {
                std::vector<mpc::MidiEvent> ev;
                if (b == 0) ev.push_back(mpc::MidiEvent::noteOn(0, 72, 100));
                if (sw && b == 300) p.set(sStretch(0), 1);
                if (sw && b == 500) p.set(sStretch(0), 0);
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                p.process(c);
                for (int i = 0; i < 128; ++i) { if (b > 100) mx = std::max(mx, std::fabs(l[i] - prev)); prev = l[i]; }
            }
            return mx;
        };
        const float steady = run(false), sw = run(true);
        CHECK(sw < 1.5f * steady, "mode switch while playing does not click (step %f, steady %f)", sw, steady);
    }
    {
        // STRETCH with a stereo sample (stereo stretcher): left = sine, right = silence stays apart; a mono sample uses
        // the mono stretcher
        const std::string wav = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/dl_stereo_test.wav";
        {
            FILE* f = std::fopen(wav.c_str(), "wb");
            const uint32_t rate = 44100, frames = rate * 3, data = frames * 4;
            auto u32 = [&](uint32_t x) { std::fwrite(&x, 4, 1, f); };
            auto u16 = [&](uint16_t x) { std::fwrite(&x, 2, 1, f); };
            std::fwrite("RIFF", 1, 4, f); u32(36 + data); std::fwrite("WAVEfmt ", 1, 8, f); u32(16); u16(1); u16(2); u32(rate); u32(rate * 4); u16(4); u16(16);
            std::fwrite("data", 1, 4, f); u32(data);
            for (uint32_t i = 0; i < frames; ++i) { u16((uint16_t)(int16_t)(12000 * std::sin(2 * 3.14159265 * 220.0 * i / rate))); u16(0); }
            std::fclose(f);
        }
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        CHECK(p.assignVoice(0, wav, false), "stereo test file loads");
        p.set(vp(0, fLevel), 1.0f);
        p.set(vp(0, fPan), 0.0f);
        p.set(sStretch(0), 1);
        static float l[128], r[128]; float* o[2] = {l, r};
        double el = 0, er = 0;
        for (int b = 0; b < 300; ++b)
        {
            std::vector<mpc::MidiEvent> ev;
            if (b == 0) ev.push_back(mpc::MidiEvent::noteOn(0, 72, 100));
            mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
            p.process(c);
            if (b > 50) for (int i = 0; i < 128; ++i) { el += l[i] * l[i]; er += r[i] * r[i]; }
        }
        CHECK(p.str_[0].chans == 2 && el > 1.0 && er < el * 1e-4, "stereo STRETCH keeps the channels apart (L %f, R %f, chans %d)", el, er, p.str_[0].chans);
        std::remove(wav.c_str());
        DriftLoop q;
        q.prepare(44100, 512);
        q.reset();
        q.set(vp(0, fLevel), 1.0f);
        q.set(sStretch(0), 1);
        block(q, {on(72)});
        blocks(q, 20);
        CHECK(q.str_[0].chans == 1 && q.str_[0].st == q.str_[0].st1.get(), "a mono sample uses the mono stretcher");
    }
    {
        // AMP ENV / PAN ENV (user 2026-11-29): one page per envelope for the focused voice
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        p.set(eCount(2), 3); p.set(eX(2, 1), 0.4f); p.set(eY(2, 1), 0.2f); p.set(eX(2, 2), 1.0f);   // voice 3's amp shape
        p.set(kFocus, 2);
        waitWorker(); waitWorker();
        CHECK(p.getInt(mCount(0)) == 3 && std::fabs(p.get(mX(0, 1)) - 0.4f) < 1e-4f && std::fabs(p.get(mY(0, 1)) - 0.2f) < 1e-4f,
              "focus voice 3: AMP ENV shows its points (%d %f %f)", p.getInt(mCount(0)), p.get(mX(0, 1)), p.get(mY(0, 1)));
        CHECK(p.getInt(mCol(0, 0)) / kEnvLevels == 2, "columns carry the colour of voice 3 (%d)", p.getInt(mCol(0, 0)));
        // a touch on the AMP ENV canvas edits the focused voice: tap an empty place = a new point
        auto ex = [](float x) { return (x * DriftLoop::kEnvW + DriftLoop::kPadM) / (DriftLoop::kEnvW + 2 * DriftLoop::kPadM); };
        auto ey = [](float y) { return (y * DriftLoop::kEnvH + DriftLoop::kPadM) / (DriftLoop::kEnvH + 2 * DriftLoop::kPadM); };
        p.setNormalised(mTX(0), ex(0.7f)); p.setNormalised(mTY(0), ey(0.9f)); waitWorker();
        lift(p, mTX(0), mTY(0)); waitWorker(); waitWorker();
        CHECK(p.getInt(eCount(2)) == 4 && p.getInt(eCount(0)) == 2, "canvas tap adds a point to voice 3 only (%d, voice 1 %d)", p.getInt(eCount(2)), p.getInt(eCount(0)));
        CHECK(p.getInt(mCount(0)) == 4, "AMP ENV shows the new point (%d)", p.getInt(mCount(0)));
        // knobs: the mirror Rate / Loop-Free / Pad Attack drive the focused voice; a focus change shows the other voice
        p.set(mSync(1), 1); p.set(kMAtt, 2.0f); waitWorker();
        CHECK(p.getInt(gSync(1, 2)) == 1 && std::fabs(p.get(kAtt0 + 2) - 2.0f) < 0.01f && p.getInt(gSync(1, 0)) == 0,
              "PAN ENV Free and Pad Attack go to voice 3 only");
        p.set(kFocus, 0); waitWorker(); waitWorker();
        CHECK(p.getInt(mSync(1)) == 0 && std::fabs(p.get(kMAtt) - 0.1f) < 0.01f && p.getInt(mCount(0)) == 2,
              "focus voice 1: the pages show voice 1 again (%d %f %d)", p.getInt(mSync(1)), p.get(kMAtt), p.getInt(mCount(0)));
        // CLEAR on AMP ENV resets the focused voice's shape
        p.set(kFocus, 2); waitWorker(); waitWorker();
        p.set(mClear(0), 1); waitWorker(); waitWorker();
        CHECK(p.getInt(eCount(2)) == 2 && p.getInt(mClear(0)) == 0, "AMP ENV CLEAR resets voice 3 (%d)", p.getInt(eCount(2)));
    }
    {
        // user 2026-11-29: at most one STRETCH start per block (4 pads together: voices start in 4 blocks)
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        for (int v = 0; v < 4; ++v) { p.set(vp(v, fLevel), 1.0f); p.set(sStretch(v), 1); }
        block(p, {on(72), on(74), on(76), on(77)});
        int act[4];
        for (int b = 0; b < 4; ++b)
        {
            act[b] = 0;
            for (int v = 0; v < 4; ++v) act[b] += p.str_[v].active ? 1 : 0;
            block(p);
        }
        CHECK(act[0] == 1 && act[1] == 2 && act[2] == 3 && act[3] == 4, "4 pads: one STRETCH start per block (%d %d %d %d)", act[0], act[1], act[2], act[3]);
        CHECK(p.voices_[3].ramp > 0.0f && p.voices_[3].ramp < p.voices_[0].ramp, "a waiting voice's attack starts when the voice starts");
        // 4 playing voices switched to STRETCH: one start per block, VARI plays meanwhile
        DriftLoop q;
        q.prepare(44100, 512);
        q.reset();
        for (int v = 0; v < 4; ++v) q.set(vp(v, fLevel), 1.0f);
        block(q, {on(72), on(74), on(76), on(77)});
        blocks(q, 50);
        for (int v = 0; v < 4; ++v) q.set(sStretch(v), 1);
        int started = 0;
        for (int b = 0; b < 2; ++b) block(q);
        for (int v = 0; v < 4; ++v) started += q.str_[v].active ? 1 : 0;
        CHECK(started == 2 && q.str_[3].mode == 0 && g_peak > 0.01f, "switch of 4 voices: 2 started after 2 blocks, voice 4 still VARI and heard (%d)", started);
        // a second switch (STRETCH -> VARI -> STRETCH) also starts one voice per block
        blocks(q, 20);
        for (int v = 0; v < 4; ++v) q.set(sStretch(v), 0);
        blocks(q, 40);
        for (int v = 0; v < 4; ++v) q.set(sStretch(v), 1);
        block(q);
        int modes = 0;
        for (int v = 0; v < 4; ++v) modes += q.str_[v].mode;
        CHECK(modes == 1, "second switch: one voice switched in the first block (%d)", modes);
    }
    {
        // VARI -> STRETCH while playing continues where the varispeed voice is (not from the loop start)
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        p.set(vp(0, fLevel), 1.0f);
        block(p, {on(72)});
        blocks(p, 300);   // ~0.87 s into the drone
        const double before = p.voices_[0].pos;
        p.set(sStretch(0), 1);
        block(p);
        const double after = p.posFrames_[0].load();
        CHECK(std::fabs(after - before) < 2000.0, "VARI -> STRETCH continues at the varispeed position (%.0f, was %.0f)", after, before);
    }
    {
        // gesture with a Time change: recorded, played back, saved (state version 4)
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        block(p, {on(79)});
        for (int k = 0; k < 20; ++k) { p.set(kFTime, 0.2f + 0.02f * k); waitWorker(); }
        block(p, {off(79)});
        waitWorker();
        CHECK(p.gest_[0].state == 2 && p.gest_[0].hasTime, "Time change recorded in the gesture");
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        DriftLoop q;
        q.loadExtraState(st.data(), st.size());
        CHECK(st[0] == 5 && q.gest_[0].hasTime && q.gest_[0].tm.size() == p.gest_[0].x.size(), "gesture Time restored from the state");
    }
    {
        // ---- effects (user 2026-11-29, PLAN.md "Effects") ----
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        auto txt = [&](int f, float v) { std::string t; DriftLoop::fxText(f, v, t); return t; };
        CHECK(txt(xCutoff, 1200) == "1.20 kHz" && txt(xCutoff, 350) == "350 Hz", "Cutoff texts (%s, %s)", txt(xCutoff, 1200).c_str(), txt(xCutoff, 350).c_str());
        CHECK(txt(xDTime, 350) == "350 ms" && txt(xCrush, 50) == "8.5 bit" && txt(xSrr, 11025) == "11.0 kHz" && txt(xReso, 25) == "25%",
              "texts: %s %s %s %s", txt(xDTime, 350).c_str(), txt(xCrush, 50).c_str(), txt(xSrr, 11025).c_str(), txt(xReso, 25).c_str());
        CHECK(txt(xMorph, 0) == "LP 100%" && txt(xMorph, 0.5f) == "BP 100%" && txt(xMorph, 1) == "HP 100%" && txt(xMorph, 0.25f) == "LP 50%",
              "Morph texts (%s %s %s %s)", txt(xMorph, 0).c_str(), txt(xMorph, 0.5f).c_str(), txt(xMorph, 1).c_str(), txt(xMorph, 0.25f).c_str());
        CHECK(txt(xDTone, 50) == "+6.0 dB" && txt(xDTone, 0) == "Flat" && txt(xDlyTone, 0) == "Flat" && txt(xDlyTone, -100) == "LP 1.00 kHz"
              && txt(xAmRate, 0.1f) == "0.10 Hz" && txt(xAmRate, 1200) == "1.20 kHz",
              "tone / rate texts (%s %s %s %s %s)", txt(xDTone, 50).c_str(), txt(xDlyTone, -100).c_str(), txt(xDlyTone, 50).c_str(),
              txt(xAmRate, 0.1f).c_str(), txt(xAmRate, 1200).c_str());
        bool offs = true;
        for (int v = 0; v < kVoices; ++v) for (int f : {xFiltOn, xDriveOn, xCrushOn, xSrrOn, xAmOn, xDlyOn}) offs = offs && p.getInt(xv(v, f)) == 0;
        CHECK(offs && std::fabs(p.get(xv(0, xDirtMix)) - 100) < 0.01f && std::fabs(p.get(xv(0, xDTime)) - 350) < 0.5f
              && std::fabs(p.get(xv(0, xCutoff)) - 20000) < 1 && std::fabs(p.get(xv(0, xWow)) - 15) < 0.01f, "defaults: all Off, no effect");
        // mirrors follow the focused voice
        p.set(xm(xCutoff), 800.0f); waitWorker();
        CHECK(std::fabs(p.get(xv(0, xCutoff)) - 800) < 2, "Cutoff mirror -> voice 1 (%f)", p.get(xv(0, xCutoff)));
        p.set(kFocus, 2); waitWorker();
        CHECK(std::fabs(p.get(xm(xCutoff)) - 20000) < 20, "focus voice 3: the mirror shows voice 3 (%f)", p.get(xm(xCutoff)));
        p.set(kFocus, 0); waitWorker();
        p.set(xv(0, xCutoff), 20000.0f); waitWorker();

        // render helper (any block size); returns L/R
        auto run = [&](DriftLoop& q, int nb, int fr, std::vector<float>& L, std::vector<float>& R, std::vector<mpc::MidiEvent> first = {}) {
            static float l[512], r[512];
            float* o[2] = {l, r};
            for (int b = 0; b < nb; ++b)
            {
                std::vector<mpc::MidiEvent> ev = b == 0 ? first : std::vector<mpc::MidiEvent>{};
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = fr; c.sampleRate = 44100;
                c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                q.process(c);
                for (int i = 0; i < fr; ++i) { L.push_back(l[i]); R.push_back(r[i]); }
            }
        };
        auto hf = [](const std::vector<float>& x, size_t from) { double d = 0; for (size_t i = from + 1; i < x.size(); ++i) d += (x[i] - x[i - 1]) * (x[i] - x[i - 1]); return d; };   // energy of the first difference (highs)
        {
            // the filter (LP 300 Hz) takes the highs off the metal sample (voice 2)
            auto hfOf = [&](bool on) {
                DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
                q.set(vp(1, fLevel), 1.0f); q.set(xv(1, xCutoff), 300.0f); q.set(xv(1, xFiltOn), on ? 1.0f : 0.0f); waitWorker();
                std::vector<float> L, R; run(q, 200, 128, L, R, {on ? mpc::MidiEvent::noteOn(0, 74, 100) : mpc::MidiEvent::noteOn(0, 74, 100)});
                return hf(L, 128 * 50);
            };
            const double a = hfOf(false), b = hfOf(true);
            CHECK(b < a * 0.1, "Filter LP 300 Hz: high-frequency energy x%.3f", b / a);
        }
        {
            // stability (saturating SVF): Resonance 100 % + Filt Drive 100 %, cutoff 20 Hz-20 kHz, Morph LP/BP/HP, 32-frame blocks
            bool ok = true; float worst = 0;
            for (float m : {0.0f, 0.5f, 1.0f})
                for (float fc : {20.0f, 200.0f, 2000.0f, 20000.0f})
                {
                    DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
                    for (int v = 0; v < kVoices; ++v)
                    {
                        q.set(vp(v, fLevel), 1.0f);
                        q.set(xv(v, xFiltOn), 1); q.set(xv(v, xReso), 100); q.set(xv(v, xFDrive), 100); q.set(xv(v, xCutoff), fc); q.set(xv(v, xMorph), m);
                        q.set(xv(v, xDriveOn), 1); q.set(xv(v, xDrive), 100); q.set(xv(v, xDType), 2);
                        q.set(xv(v, xCrushOn), 1); q.set(xv(v, xCrush), 100); q.set(xv(v, xDither), 100);
                        q.set(xv(v, xSrrOn), 1); q.set(xv(v, xSrr), 50); q.set(xv(v, xJitter), 100);
                        q.set(xv(v, xAmOn), 1); q.set(xv(v, xAmDepth), 100); q.set(xv(v, xAmShape), 2);
                    }
                    waitWorker();
                    std::vector<float> L, R;
                    run(q, 600, 32, L, R, {on(72), on(74), on(76), on(77)});
                    for (size_t i = 0; i < L.size(); ++i) { if (!std::isfinite(L[i]) || !std::isfinite(R[i])) ok = false; worst = std::max(worst, std::max(std::fabs(L[i]), std::fabs(R[i]))); }
                }
            CHECK(ok && worst < 6.0f, "extreme effect settings stay finite and bounded (peak %.2f)", worst);
        }
        {
            // voice off: a self-oscillating filter fades out (10 ms) after the release, then silence and no work
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            q.set(vp(0, fLevel), 1.0f); q.set(kRel0, 0.05f);
            q.set(xv(0, xFiltOn), 1); q.set(xv(0, xReso), 100); q.set(xv(0, xCutoff), 600.0f); q.set(xv(0, xMorph), 0.5f);
            waitWorker();
            std::vector<float> L, R;
            run(q, 100, 128, L, R, {on(72)});
            run(q, 60, 128, L, R, {on(72)});   // Latch: second press = off; release 50 ms + fade 10 ms
            float tail = 0; for (size_t i = L.size() - 128 * 20; i < L.size(); ++i) tail = std::max(tail, std::fabs(L[i]));
            float before = 0; for (size_t i = 128 * 50; i < 128 * 100; ++i) before = std::max(before, std::fabs(L[i]));
            CHECK(before > 0.01f && tail == 0.0f && !q.fx_[0].live_, "voice off: effects faded and stopped (before %.3f, tail %g)", before, tail);
        }
        {
            // delay: Feedback 110 % stays bounded; Off: echoes ring on, then (cap 90 %) die and the delay stops computing
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            q.set(vp(2, fLevel), 1.0f);
            q.set(xv(2, xDlyOn), 1); q.set(xv(2, xDFb), 110); q.set(xv(2, xDMix), 50); q.set(xv(2, xDTime), 120);
            waitWorker();
            std::vector<float> L, R;
            run(q, 350, 128, L, R, {on(76)});   // 1 s
            run(q, 700, 128, L, R, {on(76)});   // voice off, 2 more s at 110 %
            bool fin = true; float pk = 0;
            for (size_t i = 0; i < L.size(); ++i) { fin = fin && std::isfinite(L[i]); pk = std::max(pk, std::fabs(L[i])); }
            float ring = 0; for (size_t i = L.size() - 128 * 50; i < L.size(); ++i) ring = std::max(ring, std::fabs(L[i]));
            CHECK(fin && pk < 4.0f && ring > 0.01f, "delay at 110 %%: bounded (peak %.2f), echoes go on after the voice (%.3f) [dlyOn %d mix %.0f fb %.0f run %d focus %d gate %d lvl %.2f mirrorDly %d]",
                  pk, ring, q.getInt(xv(2, xDlyOn)), q.get(xv(2, xDMix)), q.get(xv(2, xDFb)), q.fx_[2].delayRunning(), q.focus(), q.voices_[2].gate, q.get(vp(2, fLevel)), q.getInt(xm(xDlyOn)));
            if (ring <= 0.01f)
            {
                dfx::Settings st; q.fxSettings(2, st, nullptr);
                float lp = 0; for (int i = 0; i < q.fx_[2].len_; ++i) lp = std::max(lp, std::fabs(q.fx_[2].dl_[0][(size_t)i]));
                float early = 0; for (size_t i = 0; i < 350 * 128; ++i) early = std::max(early, std::fabs(L[i]));
                std::printf("   delay debug: time %.0f fb %.2f tone %.2f mix %.2f wow %.2f flut %.2f sat %.2f ping %d width %.2f | quiet %d tSm %.1f ramp %.2f line peak %g early out %g w %d sound blocks:",
                            st.dTime, st.dFb, st.dTone, st.dMix, st.wow, st.flutter, st.sat, st.ping, st.dWidth, q.fx_[2].quiet_, q.fx_[2].tSm_, q.fx_[2].ramp_[5], lp, early, q.fx_[2].w_);
                for (size_t b = 0; b < L.size() / 128; b += 50) { float m = 0; for (size_t i = b * 128; i < (b + 1) * 128; ++i) m = std::max(m, std::fabs(L[i])); std::printf(" %zu:%.3f", b, m); }
                long firstNan = -1; for (size_t i = 0; i < L.size(); ++i) if (!std::isfinite(L[i])) { firstNan = (long)i; break; }
                const dfx::Voice& F = q.fx_[2];
                std::printf("\n   firstNaN frame %ld (block %ld) ddc %g %g dlp %g %g wowR %g flutR %g wowPh %g flutPh %g side %g rng %u drift %d",
                            firstNan, firstNan / 128, F.ddc_[0], F.ddc_[1], F.dlp_[0], F.dlp_[1], F.wowR_, F.flutR_, F.wowPh_, F.flutPh_, F.side_, F.rng_, F.drift_);
                std::printf("\n   master %.2f focus %d learn %d stopkills %d gates %d%d%d%d read %g playing %d silent-ramp %.3f\n", q.get(kMaster), q.focus(), q.getInt(kLearn), q.getInt(kStopKills),
                            q.voices_[0].gate, q.voices_[1].gate, q.voices_[2].gate, q.voices_[3].gate, q.fx_[2].readHermite(0, q.fx_[2].tSm_ * 44.1f), (int)q.playing_[2].load(), q.voices_[2].ramp);
            }
            q.set(xv(2, xDlyOn), 0); waitWorker();
            std::vector<float> L2, R2;
            run(q, 40, 128, L2, R2);
            float after = 0; for (float x : L2) after = std::max(after, std::fabs(x));
            CHECK(after > 0.001f && q.fx_[2].delayRunning(), "Delay Off: the echoes ring out (%.3f)", after);
            run(q, 344 * 20, 128, L2, R2);   // 20 s (120 ms, capped at 90 %: -90 dB after about 100 echoes)
            CHECK(!q.fx_[2].delayRunning(), "Delay Off at 110 %%: the tail died and the delay stopped");
        }
        {
            // delay read index (bug 2026-11-29: the float position len - 0.0001 rounded to len and read past the end of the
            // line: NaN in the feedback loop, found as a flaky delay test): every index stays inside the line
            bool inside = true;
            for (int w : {0, 1, 2, 88642}) for (float d : {1e-4f, 1e-6f, 0.5f, 0.99999f, 1.0f, 441.0f, 88200.3f})
            {
                int i1; float f; dfx::Voice::hermiteIndex(w, d, 88643, i1, f);
                inside = inside && i1 >= 0 && i1 < 88643 && f >= 0.0f && f < 1.0f;
            }
            CHECK(inside, "delay read index stays inside the line");
        }
        {
            // ping-pong: an impulse in the centre gives echoes L, then R, then L
            dfx::Voice fx; fx.alloc(44100); fx.reset();
            dfx::Settings st; st.on[dfx::kDly] = true; st.ping = true; st.dTime = 100; st.dFb = 0.5f; st.dMix = 1; st.wow = 0; st.flutter = 0; st.sat = 0;
            std::vector<float> L(44100, 0.0f), R(44100, 0.0f);
            std::vector<float> src(128), g(128, 0.7071f);
            for (int b = 0; b < 300; ++b)
            {
                for (int i = 0; i < 128; ++i) src[(size_t)i] = (b * 128 + i == 2000) ? 1.0f : 0.0f;
                fx.process(src.data(), src.data(), g.data(), g.data(), false, true, 128, st, 44100, 1.0f, L.data() + b * 128, R.data() + b * 128);
            }
            auto pk = [&](const std::vector<float>& x, int at) { float m = 0; for (int i = at - 20; i < at + 20; ++i) m = std::max(m, std::fabs(x[(size_t)i])); return m; };
            const int e1 = 2000 + 4410, e2 = 2000 + 8820, e3 = 2000 + 13230;
            CHECK(pk(L, e1) > 0.3f && pk(R, e1) < 0.01f && pk(R, e2) > 0.15f && pk(L, e2) < 0.01f && pk(L, e3) > 0.07f,
                  "ping-pong alternates (L %.3f R %.3f | L %.3f R %.3f | L %.3f)", pk(L, e1), pk(R, e1), pk(L, e2), pk(R, e2), pk(L, e3));
        }
        {
            // ping-pong starts on the voice's side (user 2026-11-29); Dly Width 0 = mono echoes
            auto echo = [](float gl, float gr, float width, std::vector<float>& L, std::vector<float>& R) {
                dfx::Voice fx; fx.alloc(44100); fx.reset();
                dfx::Settings st; st.on[dfx::kDly] = true; st.ping = true; st.dTime = 100; st.dFb = 0.5f; st.dMix = 1; st.wow = 0; st.flutter = 0; st.sat = 0; st.dWidth = width;
                L.assign(44100, 0.0f); R.assign(44100, 0.0f);
                std::vector<float> src(128), gL(128, gl), gR(128, gr);
                for (int b = 0; b < 300; ++b)
                {
                    for (int i = 0; i < 128; ++i) src[(size_t)i] = (b * 128 + i == 2000) ? 1.0f : 0.0f;
                    fx.process(src.data(), src.data(), gL.data(), gR.data(), false, true, 128, st, 44100, 1.0f, L.data() + b * 128, R.data() + b * 128);
                }
            };
            auto pk = [](const std::vector<float>& x, int at) { float m = 0; for (int i = at - 20; i < at + 20; ++i) m = std::max(m, std::fabs(x[(size_t)i])); return m; };
            std::vector<float> L, R;
            echo(0.3f, 0.95f, 1.0f, L, R);   // voice panned right
            CHECK(pk(R, 6410) > 0.2f && pk(L, 6410) < 0.01f && pk(L, 10820) > 0.1f, "ping-pong: a right-panned voice starts its echoes on the right (R %.3f L %.3f, then L %.3f)",
                  pk(R, 6410), pk(L, 6410), pk(L, 10820));
            echo(0.7071f, 0.7071f, 0.0f, L, R);
            float d = 0; for (size_t i = 3000; i < L.size(); ++i) d = std::max(d, std::fabs(L[i] - R[i]));
            CHECK(d < 1e-6f && pk(L, 6410) > 0.1f, "Dly Width 0: the echoes are mono (L-R %g)", d);
        }
        CHECK(std::fabs(p.get(xv(0, xAmRate)) - 12.0f) < 0.01f && std::fabs(p.get(xv(0, xDWidth)) - 100.0f) < 0.01f, "defaults: AM Rate 12 Hz, Dly Width 100 %%");
#ifdef __APPLE__
        {
            // no heap allocation in process() with every effect On (4 voices, STRETCH on two)
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            for (int v = 0; v < kVoices; ++v)
            {
                q.set(vp(v, fLevel), 0.8f);
                for (int f : {xFiltOn, xDriveOn, xCrushOn, xSrrOn, xAmOn, xDlyOn}) q.set(xv(v, f), 1);
                q.set(xv(v, xDMix), 40); q.set(xv(v, xDTime), 2000); q.set(xv(v, xAmDepth), 50); q.set(xv(v, xSrr), 8000);
                if (v >= 2) q.set(sStretch(v), 1);
            }
            waitWorker();
            block(q, {on(72), on(74), on(76), on(77)});
            blocks(q, 200);
            const std::vector<mpc::MidiEvent> none, offs = {on(72), on(74)};   // built outside the counting window
            g_countThread = pthread_self(); malloc_logger = countAllocs; g_allocs = 0; g_count = true;
            for (int b = 0; b < 400; ++b)
            {
                if (b == 150) { g_count = false; q.set(xv(0, xDlyOn), 0); q.set(xv(1, xFiltOn), 0); g_count = true; }
                static float l[128], r[128];
                float* o[2] = {l, r};
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
                const std::vector<mpc::MidiEvent>& ev = b == 300 ? offs : none;
                c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                q.process(c);
            }
            g_count = false; malloc_logger = nullptr;
            CHECK(g_allocs.load() == 0, "effects: no heap allocations in process() (%d)", g_allocs.load());
        }
#endif
    }
    {
        // project load restores the playing voices (user 2026-11-29; state version 5): Latch voices on, Hold voices off
        DriftLoop p; p.prepare(44100, 512); p.reset(); waitWorker();
        p.set(vp(1, fMode), 1);   // voice 2: Hold
        block(p, {on(72), on(74), on(77)});
        blocks(p, 5);
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        CHECK(st[0] == 5 && st.back() == (1 | 2 | 8), "state version 5 with the playing voices (%d, mask %d)", st[0], st.back());
        DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
        q.set(vp(1, fMode), 1);
        q.loadExtraState(st.data(), st.size());
        block(q);
        CHECK(q.voices_[0].gate && !q.voices_[1].gate && !q.voices_[2].gate && q.voices_[3].gate, "load: Latch voices 1 and 4 play again, Hold voice 2 stays off (%d%d%d%d)",
              q.voices_[0].gate, q.voices_[1].gate, q.voices_[2].gate, q.voices_[3].gate);
        std::vector<uint8_t> v4(st.begin(), st.end() - 1); v4[0] = 4;   // an older project: nothing starts
        DriftLoop r; r.prepare(44100, 512); r.reset(); waitWorker();
        r.loadExtraState(v4.data(), v4.size());
        block(r);
        CHECK(!r.voices_[0].gate && !r.voices_[3].gate && r.gest_[0].state == q.gest_[0].state, "version 4 state still loads; no voice starts");
    }
    {
        // PLAY reset buttons (user 2026-11-29): a tap glides back over 1 s; the knob is ignored meanwhile
        DriftLoop p; p.prepare(44100, 512); p.reset(); waitWorker();
        p.set(vp(0, fSpeed), 1200.0f); waitWorker();
        CHECK(p.getInt(kAt1Speed) == 0, "Speed away from 0: the 1x button is not lit");
        auto t0 = std::chrono::steady_clock::now();
        p.set(kRstSpeed, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        p.set(mp(fSpeed), -2000.0f);   // a knob turn during the glide: ignored
        std::this_thread::sleep_for(t0 + std::chrono::milliseconds(500) - std::chrono::steady_clock::now());
        const float mid = p.get(vp(0, fSpeed));
        CHECK(mid > 450.0f && mid < 750.0f, "Speed glide: about half way after 0.5 s (%.0f c)", mid);
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        CHECK(std::fabs(p.get(vp(0, fSpeed))) < 0.05f && std::fabs(p.get(mp(fSpeed))) < 0.05f && p.getInt(kAt1Speed) == 1 && p.getInt(kRstSpeed) == 0,
              "Speed glide ends at 0 c, the knob too, the button is lit (%.2f %.2f)", p.get(vp(0, fSpeed)), p.get(mp(fSpeed)));
        // Time: 2x back to 1x, evenly per doubling (half way = 1.41x = knob 0.625)
        p.set(sStretch(0), 1); p.set(sTime(0), 0.75f); p.set(sPitch(0), -600.0f); waitWorker();
        t0 = std::chrono::steady_clock::now();
        p.set(kRstTime, 1); p.set(kRstPitch, 1);
        std::this_thread::sleep_for(t0 + std::chrono::milliseconds(500) - std::chrono::steady_clock::now());
        const float tk = p.get(sTime(0)), pc = p.get(sPitch(0));
        CHECK(tk > 0.60f && tk < 0.65f && pc > -380.0f && pc < -220.0f, "Time and Pitch glides half way (knob %.3f, %.0f c)", tk, pc);
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        CHECK(std::fabs(p.get(sTime(0)) - 0.5f) < 1e-4f && std::fabs(p.get(sPitch(0))) < 0.05f && p.getInt(kAt1Time) == 1 && p.getInt(kAt1Pitch) == 1,
              "Time 1x, Pitch 0 c, both lit");
        // from Freeze: evenly on the knob
        p.set(sTime(0), 0.0f); waitWorker();
        t0 = std::chrono::steady_clock::now();
        p.set(kRstTime, 1);
        std::this_thread::sleep_for(t0 + std::chrono::milliseconds(500) - std::chrono::steady_clock::now());
        CHECK(std::fabs(p.get(sTime(0)) - 0.25f) < 0.04f, "from Freeze: half way on the knob (%.3f)", p.get(sTime(0)));
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
    }
    {
        // ---- resonator (Rings models, user 2026-11-29) ----
        DriftLoop p; p.prepare(44100, 512); p.reset(); waitWorker();
        CHECK(DriftLoop::noteText(48) == "C3" && DriftLoop::noteText(48.12f) == "C3 +12c" && DriftLoop::noteText(12) == "C0" && DriftLoop::noteText(108) == "C8",
              "Reso Pitch texts (%s %s)", DriftLoop::noteText(48).c_str(), DriftLoop::noteText(48.12f).c_str());
        CHECK(DriftLoop::balText(50) == "Equal" && DriftLoop::balText(30) == "Odd 70%" && DriftLoop::balText(80) == "Even 80%", "Balance texts");
        CHECK(p.getInt(rv(0, rOn)) == 0 && p.getInt(rv(0, rModel)) == 0 && std::fabs(p.get(rv(0, rPitch)) - 48) < 1e-3f && std::fabs(p.get(rv(0, rStruct)) - 25) < 1e-3f
              && std::fabs(p.get(rv(0, rBright)) - 50) < 1e-3f && std::fabs(p.get(rv(0, rDamp)) - 30) < 1e-3f && std::fabs(p.get(rv(0, rWidth)) - 100) < 1e-3f
              && std::fabs(p.get(rv(0, rMix)) - 100) < 1e-3f && p.getInt(rv(0, rOut)) == 0 && std::fabs(p.get(rv(0, rBal)) - 50) < 1e-3f, "resonator defaults (Rings', Off)");
        // the Reso Width knob drives Width in Stereo, Balance in Mono (separate values)
        p.set(rm(rWidth), 60.0f); waitWorker();
        CHECK(std::fabs(p.get(rv(0, rWidth)) - 60) < 0.5f && std::fabs(p.get(rv(0, rBal)) - 50) < 0.5f, "Stereo: the knob sets Width (%.1f, bal %.1f)", p.get(rv(0, rWidth)), p.get(rv(0, rBal)));
        p.set(rv(0, rOut), 1); waitWorker();
        CHECK(std::fabs(p.get(rm(rWidth)) - 50) < 0.5f, "Mono: the knob shows Balance (%.1f)", p.get(rm(rWidth)));
        p.set(rm(rWidth), 20.0f); waitWorker();
        CHECK(std::fabs(p.get(rv(0, rBal)) - 20) < 0.5f && std::fabs(p.get(rv(0, rWidth)) - 60) < 0.5f, "Mono: the knob sets Balance, Width kept");
        { std::string t; p.formatValue(rm(rWidth), 20.0f, t); CHECK(t == "Odd 80%", "Mono: the knob text is the balance (%s)", t.c_str()); }
        p.set(rv(0, rOut), 0); waitWorker();
        // snap: 12-EDO, Snap On -> whole semitones
        CHECK(std::fabs(DriftLoop::snapNote(48.4f, p.snap_.load()) - 48.0f) < 1e-3f && std::fabs(DriftLoop::snapNote(48.6f, p.snap_.load()) - 49.0f) < 1e-3f, "Reso Pitch snaps to the tuning");
        // sound: every model, stereo (odd L / even R) differs per side, mono is equal per side; finite and bounded
        auto renderReso = [](int model, bool mono, float pitch, float damp, float bright, float strc, int fr, int nb, float& pk, bool& fin, double& lrDiff) {
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            q.set(vp(0, fLevel), 1.0f); q.set(vp(0, fPan), 0.0f);
            q.set(rv(0, rOn), 1); q.set(rv(0, rModel), (float)model); q.set(rv(0, rOut), mono ? 1.0f : 0.0f);
            q.set(rv(0, rPitch), pitch); q.set(rv(0, rDamp), damp); q.set(rv(0, rBright), bright); q.set(rv(0, rStruct), strc);
            waitWorker();
            static float l[512], r[512]; float* o[2] = {l, r};
            pk = 0; fin = true; lrDiff = 0;
            for (int b = 0; b < nb; ++b)
            {
                std::vector<mpc::MidiEvent> ev; if (b == 0) ev.push_back(mpc::MidiEvent::noteOn(0, 72, 100));
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = fr; c.sampleRate = 44100; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                q.process(c);
                for (int i = 0; i < fr; ++i) { fin = fin && std::isfinite(l[i]) && std::isfinite(r[i]); pk = std::max(pk, std::max(std::fabs(l[i]), std::fabs(r[i]))); lrDiff += std::fabs(l[i] - r[i]); }
            }
        };
        const char* mn[3] = {"Modal", "Sympathetic", "String"};
        for (int m = 0; m < 3; ++m)
        {
            float pk; bool fin; double d;
            renderReso(m, false, 48, 30, 50, 25, 128, 300, pk, fin, d);
            float pk2; bool fin2; double d2;
            renderReso(m, true, 48, 30, 50, 25, 128, 300, pk2, fin2, d2);
            CHECK(fin && fin2 && pk > 0.005f && d > 0.1 && d2 < 1e-6, "%s: sounds (peak %.3f), stereo differs per side (%.2f), mono equal (%g)", mn[m], pk, d, d2);
            std::printf("   %s default level: peak %.3f\n", mn[m], pk);
            bool ok = true; float worst = 0;
            for (float pitch : {12.0f, 108.0f}) for (float damp : {0.0f, 100.0f}) for (float bright : {0.0f, 100.0f}) for (float strc : {0.0f, 100.0f})
            {
                renderReso(m, false, pitch, damp, bright, strc, 32, 300, pk, fin, d);
                ok = ok && fin; worst = std::max(worst, pk);
            }
            CHECK(ok && worst < 1.5f, "%s: extreme settings (C0/C8, damping 0/100, brightness 0/100, structure 0/100) finite, peak %.2f", mn[m], worst);
        }
        {
            // model change while sounding: fade, no NaN, still sounding after
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            q.set(vp(0, fLevel), 1.0f); q.set(rv(0, rOn), 1); waitWorker();
            block(q, {on(72)}); blocks(q, 100);
            bool fin = true; float after = 0;
            for (int m : {1, 2, 0, 2})
            {
                q.set(rv(0, rModel), (float)m);
                for (int b = 0; b < 60; ++b) { block(q); fin = fin && std::isfinite(g_peak); if (b > 40) after = std::max(after, g_peak); }
            }
            CHECK(fin && after > 0.005f, "model changes while sounding: finite, sounds after (%.3f)", after);
#ifdef __APPLE__
            const std::vector<mpc::MidiEvent> none;
            g_countThread = pthread_self(); malloc_logger = countAllocs; g_allocs = 0; g_count = true;
            for (int b = 0; b < 300; ++b)
            {
                if (b == 100) { g_count = false; q.set(rv(0, rModel), 1.0f); g_count = true; }
                if (b == 200) { g_count = false; q.set(rv(0, rModel), 0.0f); g_count = true; }
                static float l[128], r[128]; float* o[2] = {l, r};
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100; c.midi = none.data(); c.numMidiEvents = 0;
                q.process(c);
            }
            g_count = false; malloc_logger = nullptr;
            CHECK(g_allocs.load() == 0, "resonator: no heap allocations in process() (%d)", g_allocs.load());
#endif
        }
    }
    std::printf(g_fail ? "%d FAILED\n" : "all tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
