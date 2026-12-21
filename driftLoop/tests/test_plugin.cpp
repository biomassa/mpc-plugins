// Tests for driftLoop: pads (Latch / Hold), focus, mirrors, speed / snap, directions, Rand Pos, re-entry,
// touch gestures (field, waveform, list), the waveform display and the state.
#define private public
#define DL_TEST_HOOKS 1
#define SEQBUS_NAME "/blackdingus-seqbus-dltest"   // a bus of its own (seqSwitch's tests do the same)
#include "../src/DriftLoop.cpp"
#undef private

#include <cstdio>
#include <cstring>
#ifdef __APPLE__
// heap allocations on this thread while g_count is set (macOS malloc logger: called for every malloc / free)
extern "C" void (*malloc_logger)(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t);
#include <pthread.h>
// no thread_local here: its first use allocates inside the hook (recursion). Count only this (the test's) thread.
static std::atomic<bool> g_count{false};
static pthread_t g_countThread;
static std::atomic<int> g_allocs{0};
// review DL-13: allocations of 8 MB or more fail while g_failBig is set (as the kernel refuses one larger than free RAM)
static std::atomic<bool> g_failBig{false};
void* operator new(std::size_t n)
{
    if (g_failBig.load(std::memory_order_relaxed) && n >= (8u << 20)) throw std::bad_alloc();
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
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

// live recording: the input comes through the shared memory ring (as from driftLoop In); REC pad, a growing first take,
// BUF LEN, the take's WAV file, and the fade where the play head crosses the write head
static void recTests()
{
    livein::Segment* sg = livein::openWriter(0);
    CHECK(sg != nullptr, "test writer segment (shm)");
    if (!sg) return;
    const std::string dir = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/driftloop_rec_test";
    std::system(("rm -rf '" + dir + "'").c_str());
    DriftLoop p;
    p.recDir_ = dir;
    p.prepare(44100, 512); p.reset(); waitWorker();
#ifdef __APPLE__
    g_allocs = 0;
#endif
    double ph = 0;
    float in[kFr], ol[kFr], orr[kFr];
    std::vector<float> out;   // the left output, collected by run(.., true)
    auto run = [&](int nb, double hz, std::vector<mpc::MidiEvent> ev = {}, bool keep = false) {
        for (int b = 0; b < nb; ++b)
        {
            for (int i = 0; i < kFr; ++i) { in[i] = 0.5f * (float)std::sin(ph); ph += 2.0 * M_PI * hz / 44100.0; }
            livein::append(sg, in, in, kFr, livein::nowNs());
            float* outs[2] = {ol, orr};
            mpc::ProcessContext ctx;
            ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = kFr; ctx.sampleRate = 44100;
            std::vector<mpc::MidiEvent> e = b == 0 ? ev : std::vector<mpc::MidiEvent>{};
            ctx.midi = e.data(); ctx.numMidiEvents = (int)e.size();
#ifdef __APPLE__
            g_countThread = pthread_self(); malloc_logger = countAllocs; g_count = true;   // process() only
#endif
            p.process(ctx);
#ifdef __APPLE__
            g_count = false; malloc_logger = nullptr;
#endif
            if (keep) out.insert(out.end(), ol, ol + kFr);
        }
    };
    // CLEAR: the voice is empty
    p.set(kRecClr, 1); waitWorker(); run(1, 220); waitWorker();
    CHECK(p.sampleOf(0) == nullptr && p.vpath_[0].empty(), "CLEAR empties voice 1");
    // first take on the empty voice: grows from 0 up to BUF LEN (1 s), then the write head wraps (REC stays on)
    p.set(cv(0, cBuf), 1.0f); waitWorker();
    run(1, 220, {on(93)}); waitWorker(); run(1, 220);
    const Sample* B = p.recMem_[0].get();
    CHECK(B && p.sampleOf(0) == B, "REC pad: the voice plays its REC buffer");
    if (!B) return;
    run(100, 220);
    CHECK(std::abs(B->len() - 100 * kFr) <= 2 * kFr && p.recRun_[0].load(), "the first take grows with the write head (%d frames)", B->len());
    run(300, 220);
    CHECK(B->len() == 44100 && p.recRun_[0].load(), "at BUF LEN (1 s) the length stays and REC stays on (%d)", B->len());
    // stop: the take's file (IN 1 = mono, 32-bit float, 1 s)
    run(1, 220, {on(93)}); run(10, 220);
    waitWorker(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); waitWorker();
    const std::string path = p.vpath_[0];
    CHECK(path.compare(0, dir.size() + 10, dir + "/LiveLoop-") == 0 && path.size() > 15 && path.substr(path.size() - 11) == "-Voice1.wav", "the take is the voice's file (%s)", path.c_str());
    {
        ::dsp::WavData w;
        const bool ok = ::dsp::loadWav(path, w);
        float pk = 0; bool fin = true;
        if (ok) for (float x : w.channels[0]) { pk = std::max(pk, std::fabs(x)); fin = fin && std::isfinite(x); }
        CHECK(ok && w.channels.size() == 1 && w.numFrames() == 44100 && w.sampleRate == 44100.0 && fin && pk > 0.85f && pk < 0.90f,
              "take file: mono, 44100 frames at 44.1 kHz; after the wrap the input layers at FEEDBACK 75 %% (0.5 + 0.75 x 0.5) (ok %d, ch %d, %d frames, peak %.3f)", (int)ok, ok ? w.numChannels() : 0, ok ? (int)w.numFrames() : 0, pk);
    }
    // the crossing fade: FEEDBACK 0 (new audio replaces the old), the voice plays at 0.5x while the write head (1x) runs
    // through the buffer with a sine of another pitch. Without the fade the crossings jump; with it the output stays smooth.
    p.set(cv(0, cFb), 0.0f); p.set(cv(0, cFade), 1.0f); p.set(vp(0, fSpeed), -1200.0f); p.set(vp(0, fLevel), 1.0f); waitWorker();
    run(1, 330, {on(72)}); run(100, 330);   // the voice plays (pad attack 0.1 s)
    run(1, 330, {on(93)});
    out.clear();
    run(700, 330, {}, true);   // 2 s: the write head overtakes the play head
    float step = 0; int at = 0;
    for (size_t i = 1; i < out.size(); ++i) if (std::fabs(out[i] - out[i - 1]) > step) { step = std::fabs(out[i] - out[i - 1]); at = (int)i; }
    CHECK(step < 0.05f, "play head crosses the write head: no jump in the output (max step %.4f at %d)", step, at);
    run(1, 330, {on(93)}); run(10, 330);
    waitWorker(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); waitWorker();
    CHECK(p.vpath_[0] == path, "the second take overwrites the voice's LiveLoop file (%s)", p.vpath_[0].c_str());
    // RELOAD: voice 1's original (the plugin sample it played before its first REC) comes back; a running take stops and
    // is saved first; the original survives a state save / load; CLEAR forgets it
    {
        p.set(kFocus, 0); waitWorker();
        CHECK(p.origPath_[0].compare(0, 8, "content:") == 0 && p.getInt(kHasOrig) == 1, "CLEAR at the start: the plugin sample voice 1 played is its original (%s)", p.origPath_[0].c_str());
        p.assignVoice(0, "content:" + listContent("Samples", ".wav")[0].name + ".wav", true, true); waitWorker();
        run(1, 330, {on(93)}); waitWorker(); run(30, 330);
        CHECK(p.recRun_[0].load() && p.origPath_[0].compare(0, 8, "content:") == 0 && p.getInt(kHasOrig) == 1, "REC on a plugin sample: it is the original (%s)", p.origPath_[0].c_str());
        std::vector<uint8_t> st; p.saveExtraState(st);
        std::this_thread::sleep_for(std::chrono::milliseconds(350));   // the worker holds still 300 ms after a save
        p.set(kReload, 1); waitWorker(); run(5, 330); waitWorker(); run(2, 330); waitWorker();
        std::this_thread::sleep_for(std::chrono::milliseconds(300)); waitWorker();
        CHECK(!p.recRun_[0].load() && p.sampleOf(0) && !p.sampleOf(0)->live && p.vpath_[0] == p.origPath_[0], "RELOAD: the take stops, the voice plays its original (%s; run %d, sample %d, live %d)", p.vpath_[0].c_str(), (int)p.recRun_[0].load(), (int)(p.sampleOf(0) != nullptr), p.sampleOf(0) ? (int)p.sampleOf(0)->live : -1);
        DriftLoop q; q.loadExtraState(st.data(), st.size());
        CHECK(st[0] == 10 && q.origPath_[0] == p.origPath_[0], "the original is saved with the project (%s)", q.origPath_[0].c_str());
        // RELOAD deletes the voice's take file (a finished take), but not while another voice plays it
        {
            run(1, 330, {on(93)}); waitWorker(); run(30, 330); run(1, 330, {on(93)}); run(10, 330);   // a take: saved
            waitWorker(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); waitWorker();
            const std::string take = p.vpath_[0];
            struct stat sb;
            CHECK(take.find("LiveLoop-") != std::string::npos && stat(take.c_str(), &sb) == 0, "a take file exists (%s)", take.c_str());
            p.assignVoice(3, take, true, true); waitWorker();   // voice 4 plays the same file
            p.set(kReload, 1); waitWorker(); run(2, 330); waitWorker(); waitWorker(); std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(p.vpath_[0] == p.origPath_[0] && stat(take.c_str(), &sb) == 0, "RELOAD: the take file stays while voice 4 plays it");
            p.assignVoice(3, p.origPath_[0], true, true); waitWorker();
            run(1, 330, {on(93)}); waitWorker(); run(30, 330); run(1, 330, {on(93)}); run(10, 330);
            waitWorker(); std::this_thread::sleep_for(std::chrono::milliseconds(300)); waitWorker();
            const std::string take2 = p.vpath_[0];
            run(1, 330, {on(93)}); waitWorker(); run(20, 330);   // a new take runs: RELOAD discards it and deletes take2
            p.set(kReload, 1); waitWorker(); run(4, 330); waitWorker(); waitWorker(); std::this_thread::sleep_for(std::chrono::milliseconds(300));
            CHECK(p.vpath_[0] == p.origPath_[0] && stat(take2.c_str(), &sb) != 0 && take2 != take, "RELOAD during a take: not saved, the voice's take file deleted (%s)", take2.c_str());
            int n = 0;
            if (DIR* d = opendir(dir.c_str())) { while (dirent* e = readdir(d)) if (std::strncmp(e->d_name, "LiveLoop-", 9) == 0) ++n; closedir(d); }
            CHECK(n >= 1, "older takes stay (%d files)", n);
        }
        // CLEAR keeps the original: RELOAD brings it back afterwards
        const std::string orig = p.origPath_[0];
        p.set(kRecClr, 1); waitWorker(); run(2, 330); waitWorker();
        CHECK(!p.sampleOf(0) && p.origPath_[0] == orig && p.getInt(kHasOrig) == 1, "CLEAR empties the voice and keeps its original (%s)", p.origPath_[0].c_str());
        p.set(kReload, 1); waitWorker(); run(2, 330); waitWorker(); waitWorker();
        CHECK(p.sampleOf(0) && p.vpath_[0] == orig, "RELOAD after CLEAR: the original again (%s)", p.vpath_[0].c_str());
    }
    // ROLLING (voice 2): the region trails the write head; the play head jumps one region length (crossfaded) when it
    // drifts out. The output stays smooth at 1x (a delay), 0.5x and 2x, and in STRETCH.
    run(1, 330, {on(72)}); run(60, 330);   // voice 1 off (Latch), its release done
    p.set(kFocus, 1);
    p.set(cv(1, cMode), 1); p.set(cv(1, cBuf), 2.0f); p.set(cv(1, cFb), 0.0f); p.set(vp(1, fLen), 0.25f); p.set(vp(1, fStart), 0.0f);
    p.set(vp(1, fLevel), 1.0f); p.set(vp(1, fSpeed), 0.0f); p.set(kXfade, 20.0f); waitWorker();
    run(1, 220, {on(95)}); waitWorker(); run(1, 220); waitWorker(); run(2, 220); waitWorker(); run(2, 220);
    const Sample* B2 = p.recMem_[1].get();
    CHECK(B2 && p.sampleOf(1) == B2 && B2->len() == 88200 && p.recRun_[1].load() && p.rollingOf(1, *B2), "ROLLING: a 2 s ring, writing (len %d)", B2 ? B2->len() : -1);
    run(1, 220, {on(74)}); run(400, 220);   // voice 2 plays; the ring fills
    auto smooth = [&](const char* what, float lim) {
        out.clear(); run(700, 220, {}, true);
        float st = 0, pk = 0; int at2 = 0; bool fin = true;
        for (size_t i = 1; i < out.size(); ++i) { fin = fin && std::isfinite(out[i]); pk = std::max(pk, std::fabs(out[i])); if (std::fabs(out[i] - out[i - 1]) > st) { st = std::fabs(out[i] - out[i - 1]); at2 = (int)i; } }
        CHECK(fin && pk > 0.05f && st < lim, "ROLLING %s: sounds, no jump (peak %.3f, max step %.4f at %d)", what, pk, st, at2);
    };
    smooth("1x", 0.05f);
    p.set(vp(1, fSpeed), -1200.0f); waitWorker(); run(20, 220);
    smooth("0.5x", 0.05f);
    p.set(vp(1, fSpeed), 1200.0f); waitWorker(); run(20, 220);
    smooth("2x", 0.08f);
    p.set(vp(1, fDir), 2); waitWorker(); run(20, 220);
    smooth("2x Ping", 0.08f);
    p.set(vp(1, fDir), 0); p.set(vp(1, fSpeed), 0.0f); p.set(sStretch(1), 1); waitWorker(); run(100, 220);
    smooth("STRETCH", 0.08f);
    p.set(sTime(1), 0.25f); waitWorker(); run(100, 220);   // Time 0.5x: the virtual head falls behind the region
    smooth("STRETCH Time 0.5x", 0.08f);
    p.set(sTime(1), 0.75f); waitWorker(); run(100, 220);   // Time 2x
    smooth("STRETCH Time 2x", 0.08f);
    p.set(sTime(1), 0.5f);
    p.set(sStretch(1), 0); waitWorker(); run(20, 220);
    run(1, 220, {on(95)}); run(20, 220);   // REC off: frozen, the voice loops the last region
    CHECK(!p.recRun_[1].load(), "ROLLING: REC off stops the write head");
    smooth("frozen", 0.05f);
#ifdef __APPLE__
    CHECK(g_allocs.load() == 0, "no heap allocation in process() while recording (LOOP, crossing, ROLLING VARI and STRETCH): %d", g_allocs.load());
#endif
    // MONITOR (voice 3, off, no REC): its INPUT through its effects, level and pan; Off = silent. driftLoop marks the
    // segment as read (driftLoop In mutes its own output then)
    {
        run(1, 220, {on(74)}); run(300, 220);   // voice 2 off (its 0.5 s release done)
        p.set(vp(1, fLevel), 0.0f); p.set(kMonV0 + 2 * 2, 0); waitWorker();
        out.clear(); run(50, 220, {}, true);
        float pk0 = 0; for (float x : out) pk0 = std::max(pk0, std::fabs(x));
        p.set(vp(2, fLevel), 1.0f); p.set(vp(2, fPan), 0.0f); p.set(cv(2, cIn), 0); p.set(kMonV0 + 2 * 2, 1); p.set(kMonV0 + 2 * 2 + 1, 0.0f); waitWorker();
        out.clear(); run(100, 220, {}, true);
        float pk = 0; for (size_t i = 2000; i < out.size(); ++i) pk = std::max(pk, std::fabs(out[i]));
        CHECK(pk0 < 1e-4f && pk > 0.3f && pk < 0.4f, "MONITOR on voice 3 (off): the input at 0 dB, centre pan (silent before %.5f, peak %.3f, expected 0.354)", pk0, pk);
        CHECK(livein::nowNs() - sg->h.readerNs.load() < 100000000, "driftLoop marks the segment as read (driftLoop In mutes)");
        p.set(kMonV0 + 2 * 2, 0); waitWorker(); run(20, 220);
        out.clear(); run(50, 220, {}, true);
        pk = 0; for (float x : out) pk = std::max(pk, std::fabs(x));
        CHECK(pk < 1e-4f, "MONITOR off: silent (%.5f)", pk);
    }
    // SYNC: while the MPC plays, REC starts and stops on a bar line (4/4, 120 BPM: a bar = 88200 frames)
    {
        DriftLoop q;
        q.recDir_ = dir;
        q.prepare(44100, 512); q.reset(); waitWorker();
        q.set(cv(0, cSync), 1); q.set(cv(0, cFb), 0.0f); waitWorker();
        double ppq = 3.0;   // the last beat of bar 1
        long frame = 0, startAt = -1, stopAt = -1;
        auto tblock = [&](std::vector<mpc::MidiEvent> ev) {
            for (int i = 0; i < kFr; ++i) in[i] = 0.5f;
            livein::append(sg, in, in, kFr, livein::nowNs());
            float* outs[2] = {ol, orr};
            mpc::ProcessContext ctx;
            ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = kFr; ctx.sampleRate = 44100;
            ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
            ctx.transport.valid = ctx.transport.playing = ctx.transport.ppqValid = ctx.transport.tempoValid = true;
            ctx.transport.bpm = 120.0; ctx.transport.ppqPos = ppq; ctx.transport.barStartPpq = std::floor(ppq / 4.0) * 4.0;
            ctx.transport.timeSigNumerator = 4; ctx.transport.timeSigDenominator = 4;
            const bool was = q.recRun_[0].load();
            q.process(ctx);
            const bool now = q.recRun_[0].load();
            if (!was && now && startAt < 0) startAt = frame;
            if (was && !now && stopAt < 0) stopAt = frame;
            frame += kFr; ppq += kFr * 2.0 / 44100.0;
        };
        tblock({on(93)}); waitWorker();   // REC wanted: the buffer is made, then it waits for the bar
        for (int b = 0; b < 400; ++b) tblock({});
        CHECK(startAt >= 0 && std::fabs(3.0 + startAt * 2.0 / 44100.0 - 4.0) < 2.5 * kFr * 2.0 / 44100.0, "SYNC: the take starts at the bar line (ppq %.4f)", 3.0 + startAt * 2.0 / 44100.0);
        tblock({on(93)});
        for (int b = 0; b < 800 && stopAt < 0; ++b) tblock({});
        const double stopPpq = 3.0 + stopAt * 2.0 / 44100.0;
        CHECK(stopAt >= 0 && std::fabs(stopPpq - std::round(stopPpq / 4.0) * 4.0) < 0.05 && stopPpq > 7.9, "SYNC: the take stops at the next bar line, after its fade (ppq %.4f)", stopPpq);
    }
    // a project saved while REC was on (and with CLEAR pressed) does not record or clear when it is loaded
    {
        DriftLoop a;
        a.prepare(44100, 512); a.reset(); waitWorker();
        a.set(cm(cRec), 1); a.set(kRecClr, 1);
        const std::vector<uint8_t> st = a.internalSaveState();
        DriftLoop b2;
        b2.prepare(44100, 512); b2.reset(); waitWorker();
        b2.internalLoadState(st.data(), st.size());
        for (int i = 0; i < 12; ++i) { block(b2); waitWorker(); }
        CHECK(b2.recWant_[0].load() == 0 && b2.getInt(cm(cRec)) == 0 && b2.sampleOf(0) != nullptr && b2.getInt(kRecClr) == 0,
              "a loaded project does not start REC or CLEAR (want %d, mirror %d, sample %d)", b2.recWant_[0].load(), b2.getInt(cm(cRec)), (int)(b2.sampleOf(0) != nullptr));
    }
    livein::closeSegment(sg, true);
    // review C-8: the last driftLoop In removes its segment; driftLoop lets the old one go and reads the next one
    {
        DriftLoop q;
        q.prepare(44100, 512); q.reset(); waitWorker();
        livein::Segment* w1 = livein::openWriter(0);
        float z[kFr] = {};
        for (int i = 0; i < 40 && !q.seg_.load(); ++i) { livein::append(w1, z, z, kFr, livein::nowNs()); block(q); waitWorker(); }
        CHECK(q.seg_.load() != nullptr, "C-8: driftLoop maps the segment");
        livein::closeSegment(w1, true);
        const int fd = shm_open(livein::segName(0), O_RDWR, 0);
        CHECK(fd < 0, "C-8: the last writer removed the name");
        if (fd >= 0) close(fd);
        livein::Segment* w2 = livein::openWriter(0);   // a new driftLoop In
        for (int i = 0; i < 60 && w2->h.readerNs.load() == 0; ++i) { livein::append(w2, z, z, kFr, livein::nowNs()); block(q); waitWorker(); }
        CHECK(w2->h.readerNs.load() != 0, "C-8: driftLoop reads the new driftLoop In's segment");
        livein::closeSegment(w2, true);
    }
}

// zipper: Start moves back and forth across the play head (as a MOD LFO on Start does). A clean sine sample: every jump
// of the play head that is not crossfaded shows as a step in the output.
static void zipTest(bool stretch)
{
    DriftLoop p;
    p.prepare(44100, 512); p.reset(); waitWorker();
    static Sample sine;
    if (sine.l.empty())
    {
        sine.l.resize(88200);
        for (size_t i = 0; i < sine.l.size(); ++i) sine.l[i] = 0.5f * (float)std::sin(2.0 * M_PI * 220.0 * (double)i / 44100.0);
        sine.setLen(88200); sine.rate = 44100.0; sine.peak.assign(88200 / Sample::kPeakBlock + 1, 0.5f);
    }
    p.vsmp_[0].store(&sine);
    p.set(vp(0, fLevel), 1.0f); p.set(vp(0, fLen), 0.2f); p.set(vp(0, fStart), 0.3f); p.set(kXfade, 20.0f);
    if (stretch) p.set(sStretch(0), 1);
    waitWorker();
    block(p, {on(72)}); blocks(p, 100);
    static float l[512], r[512];
    float last = 0, step = 0; int at = 0;
    for (int b = 0; b < 1400; ++b)
    {
        p.set(vp(0, fStart), 0.3f + 0.25f * (float)std::sin(2.0 * M_PI * 1.3 * b * kFr / 44100.0));   // 1.3 Hz sweep, +-0.5 s
        float* outs[2] = {l, r};
        mpc::ProcessContext ctx;
        ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = kFr; ctx.sampleRate = 44100;
        p.process(ctx);
        for (int i = 0; i < kFr; ++i) { if (b > 0 && std::fabs(l[i] - last) > step) { step = std::fabs(l[i] - last); at = b * kFr + i; } last = l[i]; }
    }
    p.vsmp_[0].store(nullptr);
    CHECK(step < 0.05f, "%s: Start sweeps across the play head, no jump in the output (max step %.4f at %d)", stretch ? "STRETCH" : "VARI", step, at);
}

// a knob turn that reaches the worker in the same pass as the switch of its partner (STRETCH: Speed -> Pitch; Reso Out
// Mono: Width -> Balance; Sync On: LFO Rate / ENV Time / MSEG Time -> division) goes to the new partner, not lost
static void partnerSwitchTest()
{
    struct Case { const char* name; int sw; float swv; int mir; int partner; float target; };
    const Case cases[] = {
        {"STRETCH Speed -> Pitch", sStretch(0), 1, mp(fSpeed), sPitch(0), -1200.0f},
        {"Reso Mono: Width -> Balance", rv(0, rOut), 1, rm(rWidth), rv(0, rBal), 0.0f},
        {"LFO 1 Sync: Rate -> division", lv(0, 0, lSync), 1, lm(0, lRate), lv(0, 0, lDiv), 0.0f},
        {"ENV 2 Sync: Time -> division", qv(0, 1, qSync), 1, qm(1, qTime), qv(0, 1, qDiv), 0.0f},
        {"MSEG 1 Sync: Time -> division", msv(0, 0, wSync), 1, msm(0, wTime), msv(0, 0, wDiv), 0.0f},
        {"LFO 1 SHAPE Lorenz: PW fader -> Lorenz value", lv(0, 0, lShape), 10, lm(0, lPW), -1, 0.0f},   // -1: "V1 L1 Lorenz" by name
    };
    for (const Case& c : cases)
    {
        DriftLoop p;
        p.prepare(44100, 512); p.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(400));   // past the start-up hold
        const float n = c.target != 0.0f ? p.param(c.mir).toNormalised(c.target) : 0.8f;
        p.testHold_.store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));   // a pass in progress ends
        p.set(c.sw, c.swv);
        p.setNormalised(c.mir, n);   // the turn in the same pass as the switch
        p.testHold_.store(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        int partner = c.partner;
        if (partner < 0) for (int i = 0; i < p.numParams(); ++i) if (p.param(i).name == "V1 L1 Lorenz") partner = i;
        CHECK(partner >= 0, "%s: partner found", c.name);
        if (partner < 0) continue;
        const mpc::Param& pp = p.param(partner);
        const float want = c.target != 0.0f ? c.target : pp.toPlain(0.8f), got = pp.toPlain(p.getNormalised(partner));
        const bool ok = pp.choices.empty() ? std::fabs(got - want) < 1e-3f * (pp.max - pp.min) : std::lround(got) == std::lround(want);   // a division: the same step
        CHECK(ok, "%s: a turn with the switch reaches the new partner (%.2f, want %.2f)", c.name, got, want);
    }
}

// Speed stop zone (VARI): the leftmost 10 % of the knob slows from 0.25x to 0; the cents part is unchanged
static void speedStopTest()
{
    DriftLoop p;
    p.prepare(44100, 512); p.reset(); waitWorker();
    const mpc::Param& sp = p.param(vp(0, fSpeed));
    CHECK(std::fabs(sp.toNormalised(-2400.0f) - 0.1f) < 1e-4f && std::fabs(sp.toNormalised(2400.0f) - 1.0f) < 1e-6f, "Speed: -2400 c at 10 %% of the knob (%.4f)", sp.toNormalised(-2400.0f));
    CHECK(std::fabs(p.speedRatio(-1200.0f, nullptr) - 0.5) < 1e-6 && std::fabs(p.speedRatio(-2400.0f, nullptr) - 0.25) < 1e-6
          && std::fabs(p.speedRatio(sp.toPlain(0.05f), nullptr) - 0.125) < 1e-4 && p.speedRatio(sp.toPlain(0.0f), nullptr) == 0.0,
          "Speed ratios: -1200 c 0.5x, -2400 c 0.25x, half the stop zone 0.125x, left end 0 (%.4f)", p.speedRatio(sp.toPlain(0.05f), nullptr));
    std::string t; p.formatValue(vp(0, fSpeed), sp.toPlain(0.0f), t);
    CHECK(t == "x0.000", "Speed text at the left end (%s)", t.c_str());
    p.setNormalised(vp(0, fSpeed), 0.0f); p.set(vp(0, fLevel), 1.0f); waitWorker();
    block(p, {on(72)}); blocks(p, 10);
    const double p0 = p.voices_[0].pos; blocks(p, 20);
    CHECK(std::fabs(p.voices_[0].pos - p0) < 1e-6, "Speed at the left end: the play head stands still (%.3f -> %.3f)", p0, p.voices_[0].pos);
    // STRETCH: the Speed mirror drives Pitch with the same cents (the ranges differ)
    p.set(sStretch(0), 1); waitWorker();
    p.setNormalised(mp(fSpeed), p.param(mp(fSpeed)).toNormalised(-1200.0f)); waitWorker();
    CHECK(std::fabs(p.get(sPitch(0)) + 1200.0f) < 1.0f, "STRETCH: the Speed knob at -1200 c sets Pitch -1200 c (%.1f)", p.get(sPitch(0)));
}

// pad colours: the colour of each pad from the voice states; only an instance whose page is shown (heartbeat) paints
static void padTest()
{
    DriftLoop p, q;
    p.prepare(44100, 512); p.reset(); q.prepare(44100, 512); q.reset(); waitWorker();
    CHECK(DriftLoop::padOwner().load() == nullptr, "no page shown: nobody paints");
    std::string t;
    p.formatValue(kSeen, 0, t); waitWorker();
    CHECK(DriftLoop::padOwner().load() == &p, "p's page shown: p paints");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    q.formatValue(kSeen, 0, t); waitWorker(); waitWorker();
    CHECK(DriftLoop::padOwner().load() == &q, "q's page shown later: q paints");
    for (int i = 0; i < 25; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(60)); p.formatValue(kSeen, 0, t); }
    CHECK(DriftLoop::padOwner().load() == &p, "q's page closed (no heartbeat for 1.5 s): p paints");
    for (int k = 0; k < 16; ++k) CHECK(p.padColour(k, 0) == 0, "nothing going on: pad %d dark", k + 1);
    block(p, {on(72)}); waitWorker();
    CHECK(p.padColour(0, 0) == DriftLoop::rgb(76, 48, 0) && p.padColour(1, 0) == 0, "voice 1 plays: pad 1 amber, pad 2 dark");
    p.set(qv(0, 0, qOn), 1); waitWorker(); block(p, {on(86)}); blocks(p, 2);
    CHECK(p.padColour(8, 0) == DriftLoop::rgb(76, 48, 0), "a ONCE MOD envelope runs: pad 9 in voice 1's colour");
    p.set(qv(1, 1, qOn), 1); p.set(qv(1, 1, qMode), 1); waitWorker(); blocks(p, 2);
    CHECK(p.padColour(9, 0) == DriftLoop::rgb(0, 67, 76), "voice 2's ENV 2 in LOOP: pad 10 lit in voice 2's colour, no trigger needed");
    block(p, {on(79)}); waitWorker();
    CHECK(p.padColour(4, 0) == DriftLoop::rgb(76, 30, 0), "gesture pad held (recording): pad 5 orange");
    block(p, {off(79)}); blocks(p, 2); waitWorker();
    CHECK(p.padColour(4, 0) == DriftLoop::rgb(0, 76, 0) || p.padColour(4, 0) == 0, "gesture released: pad 5 green (plays back) or dark (too short)");
}

// MOD ENV polarity: Unipolar 0..+1 (default, a flat line at 100 %); Bipolar like PAN ENV (centre = no change); CLEAR resets
// the shape to the default line of the polarity
static void envPolarityTest()
{
    DriftLoop p;
    p.prepare(44100, 512); p.reset(); waitWorker();
    CHECK(p.getInt(qv(0, 0, qCount)) == 2 && p.get(qv(0, 0, qY0)) == 1.0f && p.get(qv(0, 0, qY0 + 1)) == 1.0f && p.getInt(kQPolV0) == 1,
          "new ENV 1: Unipolar, a flat line at 100 %%");
    p.set(qv(0, 0, qOn), 1); p.set(qv(0, 0, qMode), 1); p.set(qv(0, 0, qDest0), 1); p.set(qv(0, 0, qAmt0), 100); waitWorker();
    blocks(p, 4); waitWorker();
    CHECK(std::fabs(p.dOffOf(vp(0, fStart)) - 1.0f) < 0.01f, "Unipolar 100 %%, Amount 100 %%: Start + its full range (%.3f)", p.dOffOf(vp(0, fStart)));
    p.set(kQPolV0, 0); waitWorker(); blocks(p, 4); waitWorker();
    CHECK(std::fabs(p.dOffOf(vp(0, fStart)) - 0.5f) < 0.01f && p.get(qv(0, 0, qY0)) == 1.0f, "switch to Bipolar keeps the shape (top: + half the range, %.3f)", p.dOffOf(vp(0, fStart)));
    p.set(kFocus, 0); p.set(kQClr0, 1); waitWorker(); blocks(p, 4); waitWorker();
    CHECK(p.get(qv(0, 0, qY0)) == 0.5f && std::fabs(p.dOffOf(vp(0, fStart))) < 0.01f, "CLEAR in Bipolar: the centre line, no change (%.3f)", p.dOffOf(vp(0, fStart)));
    p.set(qv(0, 0, qY0), 0.0f); p.set(qv(0, 0, qY0 + 1), 0.0f); waitWorker(); blocks(p, 4); waitWorker();
    CHECK(std::fabs(p.dOffOf(vp(0, fStart)) + 0.5f) < 0.01f, "Bipolar bottom: - half the range (%.3f)", p.dOffOf(vp(0, fStart)));
}

// Start / Length knobs with the waveform zoomed in: a turn moves 1 / Zoom as far
// review DL-27: the cubic reading of a sample: exact at whole positions, a 16-sample sine within 0.005 between them
// (linear: about 0.019)
static void cubicTest()
{
    Sample s;
    s.l.resize(256);
    for (int k = 0; k < 256; ++k) s.l[(size_t)k] = (float)std::sin(2.0 * M_PI * k / 16.0);
    s.setLen(256);
    float err = 0, exact = 0;
    for (int k = 4; k < 240; ++k)
    {
        exact = std::max(exact, std::fabs(s.at(s.l, k) - s.l[(size_t)k]));
        for (int j = 1; j < 10; ++j)
        {
            const double pos = k + j / 10.0;
            err = std::max(err, (float)std::fabs(s.at(s.l, pos) - std::sin(2.0 * M_PI * pos / 16.0)));
        }
    }
    CHECK(exact < 1e-6f && err < 0.005f, "DL-27: cubic reading (whole positions %g, between %g)", exact, err);
}

static void zoomKnobTest()
{
    DriftLoop p;
    p.prepare(44100, 512); p.reset(); waitWorker();
    p.set(kFocus, 0); p.set(vp(0, fStart), 0.30f); p.set(vp(0, fLen), 0.20f); waitWorker(); waitWorker();
    p.setNormalised(mp(fStart), p.getNormalised(mp(fStart)) + 0.04f); waitWorker();
    CHECK(std::fabs(p.get(vp(0, fStart)) - 0.34f) < 1e-3f, "Zoom 1x: a Start step of 0.04 moves Start 0.04 (%.4f)", p.get(vp(0, fStart)));
    // review DL-17: the waveform columns are cached; a zoom, a value set elsewhere and a new sample still show
    std::vector<float> w1(kCols), w2(kCols), w3(kCols);
    for (int c = 0; c < kCols; ++c) w1[(size_t)c] = p.getNormalised(kWave0 + c);
    p.set(kZoom, 4.0f); waitWorker();
    int diff = 0;
    for (int c = 0; c < kCols; ++c) { w2[(size_t)c] = p.getNormalised(kWave0 + c); diff += w2[(size_t)c] != w1[(size_t)c]; }
    CHECK(diff > 20, "DL-17: Zoom 4x draws the waveform again (%d columns changed)", diff);
    p.setNormalised(kWave0 + 7, w2[7] == 0.0f ? 0.5f : 0.0f); waitWorker();
    CHECK(p.getNormalised(kWave0 + 7) == w2[7], "DL-17: a column value set elsewhere is put back");
    {
        const auto files = listContent("Samples", ".wav");
        p.assignVoice(0, "content:" + files[files.size() > 1 ? 1 : 0].name + ".wav", true, true); waitWorker(); waitWorker();
        int d2 = 0;
        for (int c = 0; c < kCols; ++c) d2 += p.getNormalised(kWave0 + c) != w2[(size_t)c];
        CHECK(files.size() < 2 || d2 > 20, "DL-17: a new sample draws its waveform (%d columns changed)", d2);
        p.set(vp(0, fStart), 0.34f); p.set(vp(0, fLen), 0.20f); waitWorker(); waitWorker();
    }
    p.setNormalised(mp(fStart), p.getNormalised(mp(fStart)) + 0.04f); waitWorker();
    CHECK(std::fabs(p.get(vp(0, fStart)) - 0.35f) < 1e-3f && std::fabs(p.getNormalised(mp(fStart)) - p.getNormalised(vp(0, fStart))) < 1e-4f,
          "Zoom 4x: the same step moves Start 0.01, the knob shows the value (%.4f, knob %.4f)", p.get(vp(0, fStart)), p.getNormalised(mp(fStart)));
    p.setNormalised(mp(fLen), p.getNormalised(mp(fLen)) - 0.08f); waitWorker();
    CHECK(std::fabs(p.get(vp(0, fLen)) - 0.18f) < 1e-3f, "Zoom 4x: a Length step of -0.08 moves Length -0.02 (%.4f)", p.get(vp(0, fLen)));
}


// MSEG editor (user 2026-12-13): short taps reach the editor; a selection past the last mark is cleared; with no mark
// selected the VALUE knob stays where it was
static void msegEditorTest()
{
    DriftLoop p;
    p.prepare(44100, 512); p.reset(); waitWorker(); waitWorker();
    p.page_.store(16);   // MSEG 1 on screen
    p.setNormalised(mse(zSnap), 0.0f); waitWorker();   // SNAP Off: every tap is a new mark
    const int f = p.focus();
    auto marks = [&]() { std::lock_guard<std::mutex> l(p.msM_); return p.msStore_[f][0].n; };
    const int n0 = marks();
    for (int t = 0; t < 10; ++t)   // 15 ms taps (shorter than the old 30 ms editor tick), each on an empty spot
    {
        p.setNormalised(mse(zTouchX), 0.12f + 0.08f * t); p.setNormalised(mse(zTouchY), 0.5f);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        p.setNormalised(mse(zTouchX), 0.0f); p.setNormalised(mse(zTouchY), 0.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    CHECK(marks() == n0 + 10, "10 short taps add 10 marks (%d -> %d)", n0, marks());
    // a selection past the last mark (Ms Sel 14 of 16, 11 marks): the editor selects nothing
    p.setNormalised(mse(zSel), 14.0f / mseg::kMax); waitWorker();
    CHECK(p.getInt(mse(zSel)) == 0, "Ms Sel past the last mark is cleared (%d)", p.getInt(mse(zSel)));
    // no mark selected: a turn of VALUE is undone
    const float rest = p.getNormalised(mse(zValue));
    p.setNormalised(mse(zValue), rest < 0.5f ? 0.9f : 0.1f); waitWorker();
    CHECK(std::fabs(p.getNormalised(mse(zValue)) - rest) < 1e-6f, "no mark selected: VALUE stays put (%.3f, was %.3f)", p.getNormalised(mse(zValue)), rest);
    // review C-2 (user 2026-12-19): while a finger is on the editor Ms Drag is 1 (the skin hides the curve) and the columns
    // do not change; on release Ms Drag is 0 and the columns show the new curve
    {
        { std::lock_guard<std::mutex> l(p.msM_); p.msStore_[f][0] = mseg::flat(false); }
        p.msPublish(); p.msRedraw_.store(true); waitWorker();
        const int col = mseg::kCols / 2;
        const float before = p.getNormalised(mse(zHi0 + col));
        int dragOn = 0, colChanges = 0;
        for (int k = 0; k <= 15; ++k)   // press in the middle (a new mark), drag up
        {
            p.setNormalised(mse(zTouchX), 0.5f); p.setNormalised(mse(zTouchY), 0.2f + 0.04f * k);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            dragOn += p.getInt(kMsDrag) == 1;
            colChanges += p.getNormalised(mse(zHi0 + col)) != before;
        }
        p.setNormalised(mse(zTouchX), 0.0f); p.setNormalised(mse(zTouchY), 0.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(dragOn >= 12 && colChanges == 0, "C-2: during the drag Ms Drag is on (%d of 16) and the curve waits (%d changes)", dragOn, colChanges);
        CHECK(p.getInt(kMsDrag) == 0 && p.getNormalised(mse(zHi0 + col)) != before, "C-2: on release Ms Drag is off (%d) and the curve is drawn", p.getInt(kMsDrag));
    }
}


// BITS (user 2026-12-14, notes/mpc-plugins/driftloop-bits-decisions.md)
static void blockT(DriftLoop& p, bool playing, double ppq, std::vector<mpc::MidiEvent> ev = {})
{
    static float l[512], r[512];
    float* outs[2] = {l, r};
    mpc::ProcessContext c;
    c.outputs = outs; c.numOutputs = 2; c.numFrames = kFr; c.sampleRate = 44100;
    c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
    c.transport.valid = true; c.transport.playing = playing; c.transport.ppqValid = true; c.transport.tempoValid = true;
    c.transport.bpm = 120.0; c.transport.ppqPos = ppq; c.transport.timeSigNumerator = 4; c.transport.timeSigDenominator = 4;
    p.process(c);
}
static int bitPos(int param) { const auto& ix = DriftLoop::bitIdx(); for (size_t k = 0; k < ix.size(); ++k) if (ix[k] == param) return (int)k; return -1; }
static void bitsTest()
{
    shm_unlink(SEQBUS_NAME);
    DriftLoop p;
    p.prepare(44100, 512); p.reset(); waitWorker(); waitWorker();
    const float lv0 = p.getNormalised(vp(0, fLevel));
    // ---- (1) capture / restore: the voice settings, MOD (DEST too) and the MSEG marks change; SETUP, Sample, REC stay ----
    p.setNormalised(vp(0, fLevel), 0.3f); p.set(lv(0, 0, lDest0), 7); p.set(kXfade, 50); p.set(kNote0, 60); p.set(cv(0, cMode), 1);
    { std::lock_guard<std::mutex> l(p.msM_); p.msStore_[0][0].n = 3; p.msStore_[0][0].m[1] = {0.3f, 0.8f, mseg::kExp}; p.msStore_[0][0].m[2] = {0.6f, 0.2f, mseg::kLin}; }
    const int smp = p.getInt(vp(0, fSample));
    waitWorker();
    p.set(kBitP, 2); waitWorker(); block(p); waitWorker();
    CHECK(p.bitCur_ == 1 && p.getInt(kBitCur) == 1, "stopped: the BIT knob switches at once (bit 2 plays)");
    CHECK(std::fabs(p.getNormalised(vp(0, fLevel)) - lv0) < 1e-6f && p.getInt(lv(0, 0, lDest0)) == 0, "bit 2: the default Level and DEST");
    { std::lock_guard<std::mutex> l(p.msM_); CHECK(p.msStore_[0][0].n == 1, "bit 2: the default MSEG (one mark)"); }
    CHECK(std::fabs(p.get(kXfade) - 50.0f) < 0.01f && p.getInt(kNote0) == 60 && p.getInt(vp(0, fSample)) == smp && p.getInt(cv(0, cMode)) == 1,
          "SETUP (Crossfade, pad note), Sample and REC MODE stay the same in all bits");
    CHECK(std::fabs(p.getNormalised(mp(fLevel)) - lv0) < 1e-4f, "the mirror shows the focused voice's restored Level (%.3f)", p.getNormalised(mp(fLevel)));
    p.set(kBitP, 1); waitWorker(); block(p); waitWorker();
    CHECK(p.bitCur_ == 0 && std::fabs(p.getNormalised(vp(0, fLevel)) - 0.3f) < 1e-6f && p.getInt(lv(0, 0, lDest0)) == 7, "back to bit 1: its Level and DEST");
    { std::lock_guard<std::mutex> l(p.msM_); CHECK(p.msStore_[0][0].n == 3 && p.msStore_[0][0].m[1].shape == mseg::kExp, "back to bit 1: its MSEG marks"); }
    // ---- (2) timing: playing, the knob waits for the bar line; a seqSwitch command at its time ----
    blockT(p, true, 1.0); waitWorker();
    p.set(kBitP, 3); waitWorker(); blockT(p, true, 1.1); waitWorker();
    CHECK(p.bitCur_ == 0 && p.getInt(kBitWait) == 3, "playing: bit 3 waits (blue) for the bar line");
    blockT(p, true, 3.999); waitWorker(); waitWorker();
    CHECK(p.bitCur_ == 2 && p.getInt(kBitWait) == 0, "the bar line: bit 3 plays");
    {
        seqbus::Bus* b = seqbus::open();
        CHECK(b != nullptr, "the test bus opens");
        if (b)
        {
            seqbus::Cmd c; c.kind = seqbus::kNow; c.seq = 5;
            seqbus::post(b, c);
            blockT(p, true, 4.2); waitWorker(); waitWorker();
            CHECK(p.bitCur_ == 5, "a seqSwitch command (NOW, bit 6) switches (%d)", p.bitCur_);
        }
    }
    blockT(p, false, 0.0);
    p.set(kBitP, 1); waitWorker(); block(p); waitWorker();
    // ---- (3) voices and gestures ----
    // a switch: the worker sees the knob, a block decides, the worker applies it, the next block applies the voices
    auto sw = [&](int n) { p.set(kBitP, (float)n); waitWorker(); block(p); waitWorker(); block(p); waitWorker(); };
    block(p);   // the switch to bit 1 has posted its voices: the audio thread applies them in this block
    block(p, {on(60)}); waitWorker();   // bit 1: voice 1 on (LATCH; its pad note is 60 since part 1)
    { std::lock_guard<std::mutex> l(p.gestM_);
      DriftLoop::Gesture& g = p.gest_[0]; g.x.assign(10, 0.4f); g.y.assign(10, 0.3f); g.sp.clear(); g.tm.clear(); g.hasSpeed = g.hasTime = false; g.state = 2; g.t0 = nowMs() - 5000.0; }
    block(p); waitWorker();
    CHECK(p.voices_[0].gate, "bit 1: voice 1 plays (its gate is on)");
    sw(2);
    CHECK(!p.voices_[0].gate, "bit 2 (no voices): voice 1 stops");
    { std::lock_guard<std::mutex> l(p.gestM_); CHECK(p.gest_[0].state == 0 && p.gest_[0].x.empty(), "bit 2: no gesture"); }
    block(p, {on(74)}); waitWorker(); block(p); waitWorker();   // bit 2: voice 2 on
    sw(1);
    CHECK(p.voices_[0].gate && !p.voices_[1].gate, "back to bit 1: voice 1 starts, voice 2 stops");
    { std::lock_guard<std::mutex> l(p.gestM_); CHECK(p.gest_[0].state == 2 && p.gest_[0].x.size() == 10 && nowMs() - p.gest_[0].t0 < 1000.0, "bit 1: its gesture plays again from its start"); }
    // a HOLD voice of the new bit does not start
    sw(3);
    p.set(vp(2, fMode), 1); waitWorker();
    block(p, {on(76)}); waitWorker(); block(p); waitWorker();   // held: voice 3 plays while the pad is held
    const bool held = p.voices_[2].gate;
    sw(1);
    CHECK(held && !p.voices_[2].gate, "a switch stops the held HOLD voice");
    sw(3);
    CHECK(p.getInt(vp(2, fMode)) == 1 && !p.voices_[2].gate, "a switch never starts a HOLD voice");
    sw(1);
    // ---- (4) COPY / PASTE / CLEAR; all 32 bits come back after save / load ----
    p.set(kBitCopy, 1); waitWorker();
    p.set(kBitP, 4); waitWorker(); block(p); waitWorker();
    // PASTE mode (user 2026-12-15): on with a touch; a bit button pastes into its bit without switching; off with a touch
    p.set(kBitPaste, 1); waitWorker();
    CHECK(p.getInt(kBitPaste) == 1, "PASTE: a touch switches PASTE mode on (it stays lit)");
    p.set(kBitPick, 4); waitWorker(); block(p); waitWorker();
    CHECK(p.bitCur_ == 3 && std::fabs(p.getNormalised(vp(0, fLevel)) - 0.3f) < 1e-6f, "PASTE mode, the playing bit tapped: the copy, at once");
    {   // while playing: another bit gets the copy, no switch, nothing waits
        blockT(p, true, 1.0); waitWorker();
        p.set(kBitPick, 6); waitWorker(); blockT(p, true, 1.1); waitWorker();
        const int lvk = bitPos(vp(0, fLevel));
        {
            std::lock_guard<std::mutex> l(p.bitM_);
            CHECK(lvk >= 0 && std::fabs(p.bits_[5].v[(size_t)lvk] - 0.3f) < 1e-6f, "PASTE mode: bit 6 tapped gets the copy");
        }
        blockT(p, true, 3.999); waitWorker(); waitWorker();
        CHECK(p.bitCur_ == 3 && p.getInt(kBitWait) == 0, "PASTE mode: no switch, no bit waits (the playback goes on)");
        blockT(p, false, 0.0);
    }
    p.set(kBitPaste, 0); waitWorker();
    p.set(kBitPick, 5); waitWorker(); block(p); waitWorker(); block(p); waitWorker();
    CHECK(p.bitCur_ == 4, "PASTE off: a bit button switches again");
    p.set(kBitP, 4); waitWorker(); block(p); waitWorker(); block(p); waitWorker();
    // CLEAR mode (user 2026-12-15): as PASTE; the two modes exclude each other
    p.set(kBitPaste, 1); waitWorker();
    p.set(kBitClear, 1); waitWorker();
    CHECK(p.getInt(kBitClear) == 1 && p.getInt(kBitPaste) == 0, "CLEAR mode on switches PASTE mode off");
    p.set(kBitPick, 4); waitWorker(); block(p); waitWorker();
    CHECK(p.bitCur_ == 3 && std::fabs(p.getNormalised(vp(0, fLevel)) - lv0) < 1e-6f, "CLEAR mode, the playing bit tapped: the defaults, at once");
    p.set(kBitClear, 0); waitWorker();
    {   // paste / clear feedback (user 2026-12-16): the tapped tile flashes for 1 s (Bit Flash: bit / bit + 32)
        const auto ms = [](int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); };
        ms(1200); waitWorker();   // an earlier tap's flash is over
        CHECK(p.getInt(kBitFlash) == 0, "flash: none before the test (%d)", p.getInt(kBitFlash));
        { std::lock_guard<std::mutex> l(DriftLoop::bitCopyM()); DriftLoop::bitCopyValid() = false; }   // an empty clipboard
        p.set(kBitPaste, 1); waitWorker();
        p.set(kBitPick, 5); waitWorker();
        CHECK(p.getInt(kBitFlash) == 0, "flash: a PASTE with an empty clipboard does not flash (%d)", p.getInt(kBitFlash));
        p.set(kBitCopy, 1); waitWorker();
        p.set(kBitPick, 5); waitWorker();
        CHECK(p.getInt(kBitFlash) == 5, "flash: PASTE into bit 5 flashes lime (5): %d", p.getInt(kBitFlash));
        ms(700); waitWorker();
        CHECK(p.getInt(kBitFlash) == 5, "flash: still on after 0.7 s");
        ms(500); waitWorker();
        CHECK(p.getInt(kBitFlash) == 0, "flash: off after 1 s (%d)", p.getInt(kBitFlash));
        p.set(kBitClear, 1); waitWorker();
        p.set(kBitPick, 6); waitWorker();
        CHECK(p.getInt(kBitFlash) == 6 + kBits, "flash: CLEAR of bit 6 flashes red (38): %d", p.getInt(kBitFlash));
        p.set(kBitClear, 0); ms(1200); waitWorker();
        CHECK(p.getInt(kBitFlash) == 0, "flash: the red flash is off after 1 s");
        p.set(kBitFlash, 7); waitWorker();   // as a project saved during a flash brings it back
        ms(500); waitWorker();
        CHECK(p.getInt(kBitFlash) == 7, "flash: a flash from a project stays on at first");
        ms(700); waitWorker();
        CHECK(p.getInt(kBitFlash) == 0, "flash: ... and goes off 1 s after it was first seen");
        p.set(kBitP, 4); waitWorker(); block(p); waitWorker(); block(p); waitWorker();
    }
    p.setNormalised(vp(0, fLevel), 0.6f); waitWorker();
    std::vector<uint8_t> st;
    p.saveExtraState(st);
    CHECK(!st.empty() && st[0] == 10, "state version 10 (with the bits)");
    DriftLoop q;
    q.prepare(44100, 512); q.reset(); waitWorker();
    q.loadExtraState(st.data(), st.size());
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const int k = bitPos(vp(0, fLevel));
    {
        std::lock_guard<std::mutex> l(q.bitM_);
        CHECK(q.bitCur_ == 3 && k >= 0, "load: bit 4 plays (%d)", q.bitCur_);
        CHECK(k >= 0 && std::fabs(q.bits_[0].v[(size_t)k] - 0.3f) < 1e-6f && std::fabs(q.bits_[3].v[(size_t)k] - 0.6f) < 1e-6f,
              "load: bit 1 (Level 0.3) and bit 4 (0.6) come back");
        CHECK(q.bits_[0].ms[0][0].n == 3 && q.bits_[0].g[0].play && q.bits_[0].g[0].x.size() == 10, "load: bit 1's MSEG marks and gesture come back");
    }
    shm_unlink(SEQBUS_NAME);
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
        // tunings from the shared folder (tests/Scales via MPC_SCALES_DIR): the built-in 12-EDO first, the folder's
        // 12-edo.scl not listed twice (0.4.0)
        CHECK(p.scales_.size() == 4 && p.scales_[0].name == "12-EDO" && p.scales_[0].path.empty(), "4 tunings, built-in 12-EDO first (%d)", (int)p.scales_.size());
        CHECK(p.getInt(kTuning) == 1 && p.tnName_ == "12-EDO", "new instance: 12-EDO (%d %s)", p.getInt(kTuning), p.tnName_.c_str());

        // new instance: bottom of the field (silent), side by side in the middle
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

        // LEARN: 16 pads (voices, gesture pads, envelope trigger pads, Freeze pads), then Learn turns off; pads do not play
        p.set(kLearn, 1);
        waitWorker();
        const int learnNotes[16] = {60, 62, 64, 65, 67, 69, 71, 72, 74, 76, 77, 79, 81, 83, 84, 86};
        for (int k = 0; k < 16; ++k) { block(p, {on(learnNotes[k])}); block(p, {off(learnNotes[k])}); waitWorker(); }
        for (int v = 0; v < 4; ++v) CHECK(p.getInt(kNote0 + v) == learnNotes[v], "learned note of voice %d (%d)", v + 1, p.getInt(kNote0 + v));
        CHECK(p.getInt(kLearn) == 0, "Learn off after 16 notes (voices, gesture, envelope and Freeze pads)");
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
        // 0.6.0: Sample, Pad and Re-entry (fields 8-10) are not automation targets; the other voice fields are
        for (int k = 0; k < kVF; ++k)
        {
            const bool want = !(k >= 8 && k <= 10);
            CHECK(!p.param(mp(k)).automatable && p.param(vp(0, k)).automatable == want, "mirror %d not automatable, voice param automatable %d", k, (int)want);
        }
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
        p.set(kTuning, (float)(i22 + 1));   // the knob: list entry 1-64
        waitWorker();
        CHECK(p.tnName_ == "22edo" && p.tnLit_ == i22, "knob step %d: 22edo (%s, lit %d)", i22 + 1, p.tnName_.c_str(), p.tnLit_);
        block(p);
        p0 = p.voices_[0].pos;
        blocks(p, 10);
        d1 = p.voices_[0].pos - p0;
        const double want22 = 10 * kFr * std::pow(2.0, (1200.0 * 2 / 22) / 1200.0);
        CHECK(std::fabs(d1 - want22) < 2, "snap 22edo 130c -> 109.1c (%f want %f)", d1, want22);
        {   // 0.4.0: the TUNING list and knob
            p.set(kTuning, 10.0f);   // past the last entry (4): back to the last one
            waitWorker();
            CHECK(p.getInt(kTuning) == 4 && p.tnName_ == p.scales_[3].name, "knob past the end: entry 4 (%d %s)", p.getInt(kTuning), p.tnName_.c_str());
            CHECK(p.getInt(kTnSel0 + 3) == 1 && p.getInt(kTnSel0 + 1) == 0, "row 4 lit");
            std::string row;
            p.formatValue(kTnRow0 + 1, 0.0f, row);
            CHECK(row == "22edo", "row 2 text (%s)", row.c_str());
            // a tap on row 2 (22edo): press (both values), then the lift (the MPC resets X, then Y)
            const float ph = flist::padHeight(kTnRows), y = 1.0f - (56.0f * 1 + 26.0f) / ph;
            p.set(kTnTX, 0.5f); p.set(kTnTY, y); waitWorker();
            p.set(kTnTX, 0.0f); waitWorker();
            p.set(kTnTY, 0.0f); waitWorker(); waitWorker();
            CHECK(p.getInt(kTuning) == i22 + 1 && p.tnName_ == "22edo", "tap on row 2 picks 22edo (%d %s)", p.getInt(kTuning), p.tnName_.c_str());
            // a short tap (15 ms press) on row 1 (12-EDO) is not missed
            const float y1 = 1.0f - 26.0f / ph;
            p.set(kTnTX, 0.5f); p.set(kTnTY, y1); std::this_thread::sleep_for(std::chrono::milliseconds(15));
            p.set(kTnTX, 0.0f); std::this_thread::sleep_for(std::chrono::milliseconds(15));
            p.set(kTnTY, 0.0f); waitWorker();
            CHECK(p.getInt(kTuning) == 1 && p.tnName_ == "12-EDO", "short tap on row 1 picks 12-EDO (%d %s)", p.getInt(kTuning), p.tnName_.c_str());
            p.set(kTuning, (float)(i22 + 1)); waitWorker();
            // a bar piece moved from outside (a touch beside the list) is put back
            const float bar = p.getNormalised(kTnBar0 + 1);
            p.setNormalised(kTnBar0 + 1, bar > 0.5f ? 0.1f : 0.9f);
            waitWorker();
            CHECK(p.getNormalised(kTnBar0 + 1) == bar, "a moved bar piece is put back (%f %f)", p.getNormalised(kTnBar0 + 1), bar);
            // the project keeps the tuning (name + text) even if the file is gone
            std::vector<uint8_t> st;
            p.saveExtraState(st);
            std::string text = p.tnText_;
            for (size_t i = 0; i + 5 <= st.size(); ++i)   // rename it in the state: "22edo" -> "gone1" (its first place is the tuning's name; the MSEG marks and the bits follow, versions 9-10)
                if (std::memcmp(st.data() + i, "22edo", 5) == 0) { std::memcpy(st.data() + i, "gone1", 5); break; }
            DriftLoop q;
            q.prepare(44100, 512);
            q.set(kTuning, 3.0f);   // as the framework: the knob (here entry 3, a file that exists) comes back before the extra state
            q.loadExtraState(st.data(), st.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(450));   // the worker holds still 300 ms after a load
            CHECK(q.tnName_ == "gone1" && q.tnText_ == text && q.tnLit_ == -1, "saved tuning not in the folder: name kept, no row lit (%s, lit %d)", q.tnName_.c_str(), q.tnLit_);
            bool lit = false;
            for (int r = 0; r < kTnRows; ++r) lit |= q.getInt(kTnSel0 + r) == 1;
            CHECK(!lit, "no row lit");
            std::string cell;
            q.formatValue(kTnName, 0.0f, cell);
            CHECK(cell == "gone1", "the Tuning cell shows the saved name (%s)", cell.c_str());
            // the same state with the file there: its row is lit and the knob follows
            DriftLoop r2;
            r2.prepare(44100, 512);
            std::vector<uint8_t> st2;
            p.saveExtraState(st2);
            r2.loadExtraState(st2.data(), st2.size());
            std::this_thread::sleep_for(std::chrono::milliseconds(450));
            CHECK(r2.tnName_ == "22edo" && r2.tnLit_ == i22 && r2.getInt(kTuning) == i22 + 1, "saved 22edo: row and knob (%s %d %d)", r2.tnName_.c_str(), r2.tnLit_, r2.getInt(kTuning));
        }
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
        const double st = 0.1 * s.len(), L = 0.02 * s.len();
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
        // review DL-3: other values dirty in every pass (playing gestures) do not starve a waiting waveform column
        {
            DriftLoop q;
            q.prepare(44100, 512);
            int passes = 0;
            q.dirty_[kWave0 + 7] = true;
            for (; passes < 5 && q.dirty_[kWave0 + 7]; ++passes)
            {
                for (int v = 0; v < kVoices; ++v) for (int f = 0; f < 3; ++f) q.dirty_[vp(v, f)] = true;   // 12 values every pass
                q.flush();
            }
            CHECK(!q.dirty_[kWave0 + 7], "DL-3: the column is reported although 12 other values wait every pass (%d passes)", passes);
        }
        // review DL-1: the DEST list opened from an MSEG page has an MSEG title (it read past a 4-name array)
        {
            DriftLoop q;
            q.prepare(44100, 512);
            q.pickSlot_ = 17; q.destBrowse(0);
            CHECK(q.title_ == "MSEG 1 DEST 1", "MSEG 1 slot 1: title '%s'", q.title_.c_str());
            q.pickSlot_ = 24; q.destBrowse(0);
            CHECK(q.title_ == "MSEG 2 DEST 4", "MSEG 2 slot 4: title '%s'", q.title_.c_str());
        }
        // review DL-2: Restart on a STRETCH voice uses the voice's current sample (it was the VARI path's old pointer, which
        // the worker frees after a sample change: a read of freed memory on the audio thread)
        DriftLoop p;
        p.prepare(44100, 512);
        p.reset();
        waitWorker();
        p.set(vp(0, fEntry), 1);              // Restart
        p.set(vp(0, fStart), 0.5f);
        p.set(vp(0, fLen), 0.1f);
        block(p, {on(72)}); blocks(p, 10);    // VARI: the voice uses sample A
        const Sample* A = p.sampleOf(0);
        p.set(sStretch(0), 1); blocks(p, 10);   // STRETCH
        const auto files = listContent("Samples", ".wav");
        p.assignVoice(0, "content:" + files[files.size() - 1].name + ".wav", false); waitWorker();
        const Sample* B = p.sampleOf(0);
        CHECK(B && B != A && B->len() < A->len(), "a shorter sample B replaced A (%d %d)", B ? (int)B->len() : -1, A ? (int)A->len() : -1);
        blocks(p, 6);                          // A is retired and freed
        block(p, {on(72)});                    // off (Latch)
        block(p, {on(72)});                    // on: Restart
        // the voice's own loop (gateOn sets it; nothing in STRETCH recomputes it): from B, not from the freed A
        const DriftLoop::Voice& vo = p.voices_[0];
        CHECK(B && vo.b <= B->len() + 1 && vo.a >= 0 && std::fabs(vo.a - 0.5 * B->len()) < 2,
              "STRETCH Restart: the loop of the new sample B (a %f b %f, B len %d)", vo.a, vo.b, B ? (int)B->len() : -1);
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
        waitWorker();   // the circle is drawn there first (touches hit the circles as shown)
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
        CHECK(st.size() > 8 && st[0] == 10, "extra state written (paths + gestures + playing voices + originals + tuning + MSEG marks + bits, version 10)");
        std::vector<uint8_t> bad = {1, 3, 'x', 'y', 'z', 0, 0, 0};   // a 0.1.0 project with a file that is gone
        p.loadExtraState(bad.data(), bad.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(p.missing_[0].load() && !p.sampleOf(0), "a missing file is flagged");
        p.formatValue(vp(0, fSample), 0, t);
        CHECK(t == "(missing) xyz", "missing shown (%s)", t.c_str());
        p.loadExtraState(st.data(), st.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(!p.missing_[0].load() && vname(p, 2) == "test2-metal" && vname(p, 0) == "test1-drone", "paths restored (%s)", vname(p, 2).c_str());
        // review DL-13: no memory for a REC buffer: REC goes off with a status text, no crash
        {
            int v = -1;
            for (int k = kVoices - 1; k >= 0 && v < 0; --k) if (!p.recMem_[k] && p.sampleOf(k)) v = k;
            CHECK(v >= 0, "DL-13: a voice with a sample and no REC buffer");
            if (v >= 0)
            {
                g_failBig.store(true);
                p.recWant_[v].store(1);
                for (int i = 0; i < 20; ++i) { block(p); waitWorker(); if (p.recWant_[v].load() == 0) break; }
                g_failBig.store(false);
                p.formatValue(kListTitle, 0, t);
                CHECK(p.recWant_[v].load() == 0 && !p.recMem_[v] && t.find("not enough memory") != std::string::npos,
                      "DL-13: REC off, no buffer, status (%d, '%s')", p.recWant_[v].load(), t.c_str());
            }
        }
        // review DL-8: REC armed on voices that are not focused ends with a project load
        p.recWant_[1].store(1); p.recWant_[3].store(1);
        p.loadExtraState(st.data(), st.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        CHECK(p.recWant_[1].load() == 0 && p.recWant_[3].load() == 0, "DL-8: a load ends REC on every voice (%d %d)", p.recWant_[1].load(), p.recWant_[3].load());
        // after a load the mirrors come from the focused voice, not the other way round
        p.set(kFocus, 2);
        waitWorker();
        p.loadedAt_.store(nowMs());   // a real chunk writes > 40 parameters, which holds the worker (foreign_); two writes do not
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
        while (p.voices_[0].pos < 0.5 * s0.len() - 2000) block(p);
        blocks(p, 10);
        CHECK(g_peak < early * 0.1f, "envelope near 0 in the middle of the loop (%f vs %f)", g_peak, early);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));   // playheads go out 15 x per second: wait 2 periods
        CHECK(p.focus() == 0 && std::fabs(p.get(mHead(0)) - 0.5f) < 0.05f, "envelope playhead (AMP ENV, focused voice 1) at 50 %% (%f)", p.get(mHead(0)));
        // rate 1/2: one envelope pass over two loop passes
        p.set(eRate(0), 2);
        blocks(p, 2);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));   // playheads go out every 66.7 ms: wait 2 periods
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
        p.set(kFocus, 1); waitWorker();   // review DL-20: the AMP ENV canvas (mirror) edits the focused voice
        touch(p, mTX(0), mTY(0), epx(0.3f), epy(0.4f));
        lift(p, mTX(0), mTY(0));
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 3 && std::fabs(p.get(eX(1, 1)) - 0.3f) < 0.01f && std::fabs(p.get(eY(1, 1)) - 0.4f) < 0.01f,
              "tap adds a point at 0.3 / 0.4 (%d, %f, %f)", p.getInt(eCount(1)), p.get(eX(1, 1)), p.get(eY(1, 1)));
        touch(p, mTX(0), mTY(0), epx(0.3f), epy(0.4f));
        touch(p, mTX(0), mTY(0), epx(0.6f), epy(0.8f));
        lift(p, mTX(0), mTY(0));
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 3 && std::fabs(p.get(eX(1, 1)) - 0.6f) < 0.01f && std::fabs(p.get(eY(1, 1)) - 0.8f) < 0.01f,
              "drag moves the point (%f, %f)", p.get(eX(1, 1)), p.get(eY(1, 1)));
        // review C-2 audit (user 2026-12-19): while a finger is on the canvas E Drag is on and the columns wait
        {
            const int col = 45;   // x 0.3: the point is dragged from 0.6 / 0.8 to 0.3 / 0.2
            const float before = p.getNormalised(mCol(0, col));
            int on = 0, ch = 0;
            for (int k = 0; k <= 8; ++k)
            {
                touch(p, mTX(0), mTY(0), epx(0.6f - 0.0375f * k), epy(0.8f - 0.075f * k));
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                on += p.getInt(kEDrag) == 1; ch += p.getNormalised(mCol(0, col)) != before;
            }
            lift(p, mTX(0), mTY(0));
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CHECK(on >= 7 && ch == 0, "C-2 audit: during a canvas drag E Drag is on (%d of 9) and the columns wait (%d changes)", on, ch);
            CHECK(p.getInt(kEDrag) == 0 && p.getNormalised(mCol(0, col)) != before, "C-2 audit: on release E Drag is off and the columns are drawn");
            touch(p, mTX(0), mTY(0), epx(0.3f), epy(0.2f));   // back to 0.6 / 0.8 for the checks below
            touch(p, mTX(0), mTY(0), epx(0.6f), epy(0.8f));
            lift(p, mTX(0), mTY(0));
            waitWorker();
        }
        touch(p, mTX(0), mTY(0), epx(1.0f), epy(1.0f));   // the last point (at 1 / 1): up / down only
        touch(p, mTX(0), mTY(0), epx(0.7f), epy(0.3f));
        lift(p, mTX(0), mTY(0));
        waitWorker();
        CHECK(std::fabs(p.get(eX(1, 2)) - 1.0f) < 0.001f && std::fabs(p.get(eY(1, 2)) - 0.3f) < 0.02f, "last point moves up / down only (%f, %f)", p.get(eX(1, 2)), p.get(eY(1, 2)));
        for (int k = 0; k < 2; ++k) { touch(p, mTX(0), mTY(0), epx(0.6f), epy(0.8f)); lift(p, mTX(0), mTY(0)); std::this_thread::sleep_for(std::chrono::milliseconds(30)); }
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 2, "double tap removes the point (%d)", p.getInt(eCount(1)));
        // CLEAR resets the shape (2 points, flat at 100 %)
        touch(p, mTX(0), mTY(0), epx(0.5f), epy(0.2f)); lift(p, mTX(0), mTY(0));
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 3, "a point was added before CLEAR");
        p.set(kClear0 + 1, 1);
        waitWorker();
        CHECK(p.getInt(eCount(1)) == 2 && p.get(eY(1, 0)) == 1.0f && p.get(eY(1, 1)) == 1.0f && p.getInt(kClear0 + 1) == 0, "CLEAR: flat at 100 %%, button back off");
        p.set(gY(1, 1, 0), 0.9f); p.set(kClear0 + kVoices + 1, 1);
        waitWorker();
        CHECK(p.get(gY(1, 1, 0)) == 0.5f, "pan CLEAR: flat at the centre (%f)", p.get(gY(1, 1, 0)));
        // set the lowered end again for the column check below
        touch(p, mTX(0), mTY(0), epx(1.0f), epy(1.0f)); touch(p, mTX(0), mTY(0), epx(1.0f), epy(0.3f)); lift(p, mTX(0), mTY(0));
        // columns follow the shape
        waitWorker();
        CHECK(p.vCol(0, 1, 0) == kEnvLevels - 1, "column 0 at the top (%d)", p.vCol(0, 1, 0));
        CHECK(p.vCol(0, 1, kEnvCols - 1) < kEnvLevels / 2, "last column follows the lowered end (%d)", p.vCol(0, 1, kEnvCols - 1));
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
        const_cast<Sample*>(p.sampleOf(0))->setStereo(true);   // (a loaded file sets it from its channels)
        energy(el, er);
        CHECK(std::fabs(el - er) < 0.05f * (el + er), "stereo: pan envelope off (L %f R %f)", el, er);
        waitWorker();
        CHECK(p.getInt(mStereo(1)) == 1, "stereo flag shown (PE Stereo of the focused voice 1)");
    }
    {
        // crossfade must not leave a gap : the quietest 10 ms window around the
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
        // a tap on the playing circle selects its voice (no drag: the gesture keeps moving it)
        p.set(kFocus, 1); waitWorker();
        {   // (the shown circle moves; its display is updated 15 times a second: up to 3 tries)
            int tg = 0;
            for (int tr = 0; tr < 3 && p.getInt(kFocus) != 0; ++tr)
            {
                const float px = p.getNormalised(kFPan0) * (DriftLoop::kFieldW - DriftLoop::kMarker) + DriftLoop::kMarker * 0.5f;
                const float py = p.getNormalised(kFLvl0) * (DriftLoop::kFieldH - DriftLoop::kMarker) + DriftLoop::kMarker * 0.5f;
                touch(p, kFTouchX, kFTouchY, fpx(px), fpy(py)); waitWorker();
                tg = p.ft_.target;
                touch(p, kFTouchX, kFTouchY, 0, 0); waitWorker();
            }
            CHECK(p.getInt(kFocus) == 0 && tg < 0, "a tap on a gesture-playing circle selects voice 1 (focus %d), no drag (target %d)", p.getInt(kFocus), tg);
        }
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
        // LEARN takes 16 pads: 4 voices, 4 gesture pads, 4 envelope trigger pads (row 3), 4 Freeze pads (row 4)
        CHECK(p.getInt(kENote0) == 86 && p.getInt(kENote0 + 3) == 91 && p.getInt(kFNote0) == 93 && p.getInt(kFNote0 + 3) == 98,
              "defaults: E1-E4 Note 86-91, F1-F4 Note 93-98 (measured rows 3 and 4)");
        p.set(kLearn, 1);
        waitWorker();
        for (int k = 0; k < 16; ++k) { block(p, {on(40 + k)}); block(p, {off(40 + k)}); waitWorker(); }
        CHECK(p.getInt(kNote0 + 3) == 43 && p.getInt(kGNote0) == 44 && p.getInt(kGNote0 + 3) == 47 && p.getInt(kENote0) == 48
              && p.getInt(kENote0 + 3) == 51 && p.getInt(kFNote0) == 52 && p.getInt(kFNote0 + 3) == 55 && p.getInt(kLearn) == 0,
              "LEARN: voices 40-43, gestures 44-47, envelopes 48-51, Freeze 52-55 (%d %d %d %d %d)", p.getInt(kNote0 + 3), p.getInt(kGNote0),
              p.getInt(kENote0), p.getInt(kFNote0 + 3), p.getInt(kLearn));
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
        // envelope + crossfade must not click: with a ramp envelope (0 at the start, 1 at the end of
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
        // ---- Stretch mode ----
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
        // Pitch +-2400 c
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
        // AMP ENV / PAN ENV: one page per envelope for the focused voice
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
        // at most one STRETCH start per block (4 pads together: voices start in 4 blocks)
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
        CHECK(st[0] == 10 && q.gest_[0].hasTime && q.gest_[0].tm.size() == p.gest_[0].x.size(), "gesture Time restored from the state");
    }
    {
        // ---- effects ----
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
            // review DL-15: Delay On on a voice that went silent: the echoes ring out, then the delay stops computing; sound
            // starts it again
            dfx::Voice fx; fx.alloc(44100); fx.reset();
            dfx::Settings st; st.on[dfx::kDly] = true; st.dTime = 100; st.dFb = 0.5f; st.dMix = 1; st.wow = 0; st.flutter = 0; st.sat = 0;
            std::vector<float> src(128, 0.0f), g(128, 0.7071f), L(128), R(128);
            float ring = 0;
            for (int b = 0; b < 2000; ++b)   // 5.8 s
            {
                const bool act = b < 20;
                for (int i = 0; i < 128; ++i) src[(size_t)i] = (b * 128 + i == 1000) ? 1.0f : 0.0f;
                std::fill(L.begin(), L.end(), 0.0f); std::fill(R.begin(), R.end(), 0.0f);
                fx.process(src.data(), src.data(), g.data(), g.data(), false, act, 128, st, 44100, 1.0f, L.data(), R.data());
                if (b >= 20 && b < 200) for (float x : L) ring = std::max(ring, std::fabs(x));
            }
            CHECK(ring > 0.05f, "DL-15: the echoes ring on after the voice (%.3f)", ring);
            CHECK(!fx.delayRunning(), "DL-15: Delay On, silent voice: the delay stopped after its tail");
            for (int b = 0; b < 40; ++b) fx.process(src.data(), src.data(), g.data(), g.data(), false, true, 128, st, 44100, 1.0f, L.data(), R.data());
            CHECK(fx.delayRunning(), "DL-15: sound starts the delay again");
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
            // ping-pong starts on the voice's side; Dly Width 0 = mono echoes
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
        // project load restores the playing voices (state version 5): Latch voices on, Hold voices off
        DriftLoop p; p.prepare(44100, 512); p.reset(); waitWorker();
        p.set(vp(1, fMode), 1);   // voice 2: Hold
        block(p, {on(72), on(74), on(77)});
        blocks(p, 5);
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        CHECK(st[0] == 10, "state version 10 (%d)", st[0]);   // the playing voices: checked by the load below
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
        // PLAY reset buttons: a tap glides back over 1 s; the knob is ignored meanwhile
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
        // ---- resonator (Rings models) ----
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
    {
        // ---- Beads (granular, FX 4) ----
        DriftLoop p; p.prepare(44100, 512); p.reset(); waitWorker();
        auto near = [&](int i, float x) { return std::fabs(p.get(i) - x) < 1e-3f; };
        CHECK(p.getInt(bv(0, bOn)) == 0 && near(bv(0, bTime), 0) && near(bv(0, bSize), 50) && near(bv(0, bShape), 50) && near(bv(0, bPitch), 0)
              && near(bv(0, bTimeRnd), 0) && near(bv(0, bPitchRnd), 0) && near(bv(0, bDensity), 75) && near(bv(0, bFeedback), 0)
              && near(bv(0, bMix), 50) && near(bv(0, bReverb), 0) && p.getInt(bv(0, bMedia)) == 2 && p.getInt(bv(0, bOut)) == 0
              && p.getInt(bv(0, bFreeze)) == 0 && p.getInt(bv(0, bSeed)) == 2, "Beads defaults (Off, Clean tape, Stereo, Seed Locked, Time 0, Size / Shape 50, Density 75, Mix 50)");
        auto txt = [&](int i, float x) { std::string t; p.formatValue(i, x, t); return t; };
        CHECK(txt(bv(0, bDensity), 0) == "Clock 100%" && txt(bv(0, bDensity), 50) == "Off" && txt(bv(0, bDensity), 75) == "Random 48%"
              && txt(bv(0, bDensity), 100) == "Random 100%", "Density texts (%s %s %s)", txt(bv(0, bDensity), 0).c_str(), txt(bv(0, bDensity), 50).c_str(), txt(bv(0, bDensity), 75).c_str());
        CHECK(txt(bv(0, bTimeRnd), 30) == "+30%" && txt(bv(0, bTimeRnd), -30) == "-30%" && txt(bv(0, bTimeRnd), 0) == "0%" && txt(bv(0, bMix), 50) == "50%",
              "Rnd / amount texts");
        p.set(vp(0, fSnap), 0); waitWorker();
        CHECK(txt(bv(0, bPitch), 7.3f) == "+7.3 st", "Grain Pitch text, Snap Off (%s)", txt(bv(0, bPitch), 7.3f).c_str());
        p.set(vp(0, fSnap), 1); waitWorker();
        CHECK(txt(bv(0, bPitch), 7.3f) == "+7.0 st" && txt(bv(0, bPitch), -11.6f) == "-12.0 st", "Grain Pitch text, Snap On, 12-EDO (%s)", txt(bv(0, bPitch), 7.3f).c_str());
        p.set(vp(0, fSnap), 0); waitWorker();
        for (int v = 0; v < kVoices; ++v)
            for (int row : {kNote0, kGNote0, kENote0, kFNote0})
                CHECK(txt(row + v, 95) == txt(kNote0, 95), "pad note texts are alike (index %d: %s, V1 Note: %s)", row + v, txt(row + v, 95).c_str(), txt(kNote0, 95).c_str());
        CHECK(txt(kNote0, 95).find('%') == std::string::npos, "V1 Note text is not a percentage (%s)", txt(kNote0, 95).c_str());
        CHECK(std::fabs(dfx::beadsAttenuverter(0.5f)) < 1e-6f && std::fabs(dfx::beadsAttenuverter(1.0f) - 1.0f) < 1e-5f && std::fabs(dfx::beadsAttenuverter(0.0f) + 1.0f) < 1e-5f
              && std::fabs(dfx::beadsAttenuverter(0.52f)) < 1e-6f, "Rnd knob law: Beads' attenuverter curve (dead zone at the centre)");
        // mirrors: FX 4 knobs drive the focused voice
        p.set(bm(bTime), 20.0f); waitWorker();
        CHECK(std::fabs(p.get(bv(0, bTime)) - 20) < 0.5f && near(bv(1, bTime), 0), "Grain Time mirror drives voice 1 only (%.1f)", p.get(bv(0, bTime)));
        // pads 13-16 (row 4) are the REC pads now: no Freeze from a pad; a press toggles REC of the voice
        p.set(bv(0, bOn), 1); p.set(bv(1, bOn), 1); waitWorker();
        block(p, {on(93)});
        { dfx::Settings a; p.fxSettings(0, a, nullptr); CHECK(!a.bs.freeze && p.recWant_[0].load() == 1 && p.recWant_[1].load() == 0, "pad 93: REC wanted on voice 1, no Freeze"); }
        block(p, {off(93)}); block(p, {on(93)});
        CHECK(p.recWant_[0].load() == 0, "pad 93 again: REC off");
        p.set(bv(0, bFreeze), 1); waitWorker();
        { dfx::Settings a; p.fxSettings(0, a, nullptr); CHECK(a.bs.freeze, "Freeze parameter On: frozen"); }
        p.set(bv(0, bFreeze), 0); p.set(bv(1, bOn), 0); waitWorker();
        // sound: Beads Mix 100 % (grains only), short Grain Time; finite, sounds; then the ring-out after the pad stops the voice
        p.set(vp(0, fLevel), 1.0f); p.set(bv(0, bMix), 100); p.set(bv(0, bTime), 5); waitWorker();
        block(p, {on(72)});
        bool fin = true; float pk = 0;
        for (int b = 0; b < 700; ++b) { block(p); fin = fin && std::isfinite(g_peak); if (b > 200) pk = std::max(pk, g_peak); }
        CHECK(fin && pk > 0.01f, "Beads On, Mix 100 %%: grains (peak %.3f)", pk);
        CHECK(p.fx_[0].beads_.underflows() == 0, "no FIFO underflow in the plugin (%d)", p.fx_[0].beads_.underflows());
        block(p, {on(72)});   // Latch: stop
        // pad release 0.5 s; the grains are sparse (Density 75 %: a few per second), so listen 1 s from 0.6 s on
        float tail = 0; for (int b = 0; b < 560; ++b) { block(p); if (b > 210) tail = std::max(tail, g_peak); }
        CHECK(tail > 1e-3f && p.fx_[0].beads_.running(), "after the voice stops, the grains ring out (%.4f)", tail);
        // BEADS Off: during the 10 ms fade, Beads still gets the voice's values (not the defaults)
        p.set(bv(0, bReverb), 40); waitWorker(); block(p);
        p.set(bv(0, bOn), 0); waitWorker();
        { dfx::Settings a; p.fxSettings(0, a, nullptr); CHECK(p.fx_[0].beads_.busy() && !a.bs.on && std::fabs(a.bs.mix - 1.0f) < 1e-4f && std::fabs(a.bs.reverb - 0.4f) < 1e-4f && std::fabs(a.bs.time - 0.05f) < 1e-4f,
                                                     "Off fade: the voice's Mix / Reverb / Time (%.2f %.2f %.2f, busy %d)", a.bs.mix, a.bs.reverb, a.bs.time, (int)p.fx_[0].beads_.busy()); }
        blocks(p, 10);
        CHECK(!p.fx_[0].beads_.busy(), "Off: stopped after the fade");
#ifdef __APPLE__
        {
            // no heap allocation in process() with Beads On (2 voices, every Media mode, Reverb, a Media change and Off)
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            for (int v = 0; v < 2; ++v) { q.set(vp(v, fLevel), 0.8f); q.set(bv(v, bOn), 1); q.set(bv(v, bReverb), 50); q.set(bv(v, bTime), 5); }
            waitWorker();
            block(q, {on(72), on(74)});
            blocks(q, 100);
            const std::vector<mpc::MidiEvent> none;
            g_countThread = pthread_self(); malloc_logger = countAllocs; g_allocs = 0; g_count = true;
            for (int b = 0; b < 800; ++b)
            {
                if (b % 150 == 100) { g_count = false; q.set(bv(0, bMedia), (float)((b / 150) % 4)); q.set(bv(1, bOut), (float)((b / 150) % 2)); g_count = true; }
                if (b == 700) { g_count = false; q.set(bv(0, bOn), 0); g_count = true; }
                static float l[128], r[128]; float* o[2] = {l, r};
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100; c.midi = none.data(); c.numMidiEvents = 0;
                q.process(c);
            }
            g_count = false; malloc_logger = nullptr;
            CHECK(g_allocs.load() == 0, "Beads: no heap allocations in process() (%d)", g_allocs.load());
        }
#endif
    }
    {
        // ---- 0.5.0: the 19 LFO shapes of common/mod_shapes.h, one SHAPE PARAM per shape (parameters looked up by name) ----
        DriftLoop p; p.prepare(44100, 512); p.reset(); waitWorker();
        auto idx = [&](const char* nm) { for (int i = 0; i < p.numParams(); ++i) if (p.param(i).name == nm) return i; return -1; };
        auto txt = [&](int i, float x) { std::string t; if (i >= 0) p.formatValue(i, x, t); return t; };
        auto pget = [&](int i) { return i >= 0 ? p.get(i) : -99.0f; };   // a missing parameter (before 0.5.0) fails, not crashes
        CHECK(p.numParams() == 3234, "3234 parameters with MSEG 1-2, RUN, BITS and Bit Flash, without the per-voice envelope columns, heads, touches, P# Stereo and the spare page probe (review DL-20) (%d)", p.numParams());
        static const char* shapes[19] = {"Sine", "Triangle", "Saw", "Inv Saw", "Square", "Step Rnd", "Smooth Rnd", "Perlin", "Fractal", "Drift",
                                         "Lorenz", "Roessler", "Logistic", "Turing", "Henon", "Exp Ramp", "Shark", "Bounce", "Stepped"};
        { bool ok = true;
          for (int sh = 0; sh < 19; ++sh) { p.set(lv(0, 0, lShape), (float)sh); ok = ok && p.getInt(lv(0, 0, lShape)) == sh && p.param(lv(0, 0, lShape)).display((float)sh) == shapes[sh] && p.param(lm(0, lShape)).display((float)sh) == shapes[sh]; }
          CHECK(ok, "SHAPE: 19 shapes in driftMod's order"); }
        p.set(lv(0, 0, lShape), 0);
        // the 11 new SHAPE PARAMs per LFO: names, defaults (0..1 stored), value texts
        static const char* spn[11] = {"Rough", "Pull", "Lorenz", "Roessler", "Logistic", "Change", "Henon", "Exp Curve", "Shark", "Decay", "Steps"};
        static const float spd[11] = {0.50f, 0.30f, 0.53f, 0.70f, 0.80f, 0.10f, 1.00f, 0.75f, 0.50f, 0.50f, 6.0f / 14.0f};
        { bool ok = true;
          for (int v = 0; v < kVoices; ++v)
              for (int k = 0; k < 2; ++k)
                  for (int s = 0; s < 11; ++s)
                  {
                      const std::string nm = "V" + std::to_string(v + 1) + " L" + std::to_string(k + 1) + " " + spn[s];
                      const int i = idx(nm.c_str());
                      ok = ok && i >= 0 && std::fabs(p.get(i) - spd[s]) < 1e-4f && p.param(i).automatable;
                  }
          CHECK(ok, "88 SHAPE PARAMs 'V1 L1 Rough' .. 'V4 L2 Steps', automatable, driftMod's defaults"); }
        CHECK(txt(idx("V1 L1 Lorenz"), 0.53f) == "53%" && txt(idx("V1 L1 Exp Curve"), 0.75f) == "+50%" && txt(idx("V1 L1 Exp Curve"), 0.25f) == "-50%"
              && txt(idx("V1 L1 Steps"), 6.0f / 14.0f) == "8" && txt(idx("V1 L1 PW"), 50) == "50%",
              "SHAPE PARAM texts (%s %s %s)", txt(idx("V1 L1 Lorenz"), 0.53f).c_str(), txt(idx("V1 L1 Exp Curve"), 0.75f).c_str(), txt(idx("V1 L1 Steps"), 6.0f / 14.0f).c_str());
        CHECK(idx("L1 SP Name") >= 0 && idx("L2 SP Name") >= 0 && idx("Shape List") >= 0 && !p.param(std::max(0, idx("Shape List"))).automatable, "hidden: L1 / L2 SP Name, Shape List");
        CHECK(txt(lv(0, 0, lDest0), 51) == "L1 Shape Prm" && txt(lv(0, 0, lDest0), 52) == "L2 Shape Prm", "destinations 51 / 52: 'L1 Shape Prm' (%s)", txt(lv(0, 0, lDest0), 51).c_str());
        // the PW fader (mirror) follows the shape: name line and value; a turn sets that shape's value; '-' does nothing
        p.set(lv(0, 0, lShape), 10); waitWorker(); waitWorker();
        CHECK(txt(lm(0, lPW), p.get(lm(0, lPW))) == "53%" && txt(idx("L1 SP Name"), 0) == "CHAOS", "Lorenz: the fader shows CHAOS 53%% (%s %s)",
              txt(idx("L1 SP Name"), 0).c_str(), txt(lm(0, lPW), p.get(lm(0, lPW))).c_str());
        p.setNormalised(lm(0, lPW), 0.2f); waitWorker(); waitWorker();
        CHECK(std::fabs(pget(idx("V1 L1 Lorenz")) - 0.2f) < 1e-3f && std::fabs(p.get(lv(0, 0, lPW)) - 50.0f) < 1e-3f, "a turn sets Lorenz's value only (%.3f)", pget(idx("V1 L1 Lorenz")));
        p.set(lv(0, 0, lShape), 0); waitWorker(); waitWorker();
        CHECK(txt(lm(0, lPW), p.get(lm(0, lPW))) == "-" && txt(idx("L1 SP Name"), 0) == "-", "Sine: the fader shows '-'");
        p.setNormalised(lm(0, lPW), 0.8f); waitWorker(); waitWorker();
        CHECK(std::fabs(p.get(lv(0, 0, lPW)) - 50.0f) < 1e-3f && std::fabs(pget(idx("V1 L1 Lorenz")) - 0.2f) < 1e-3f && p.getNormalised(lm(0, lPW)) == 0.0f,
              "Sine: turning the fader changes nothing (back to 0)");
        // the SHAPE pop-up closes on a pick
        if (idx("Shape List") >= 0) p.set(idx("Shape List"), 1); p.set(lm(0, lShape), 16); waitWorker(); waitWorker();
        CHECK(idx("Shape List") >= 0 && p.getInt(idx("Shape List")) == 0 && p.getInt(lv(0, 0, lShape)) == 16, "a pick in the SHAPE pop-up closes it");
        // every shape stays within -1..+1 (LFO 1 -> Level, 100 %)
        p.set(vp(0, fLevel), 0.5f); p.set(lv(0, 0, lOn), 1); p.set(lv(0, 0, lDest0), 7); p.set(lv(0, 0, lAmt0), 100);
        { bool ok = true;
          for (int sh = 0; sh < 19; ++sh) { p.set(lv(0, 0, lShape), (float)sh); ok = ok && p.getInt(lv(0, 0, lShape)) == sh;
              for (int r = 0; r < 3; ++r) { p.set(lv(0, 0, lRate), r == 0 ? 0.05f : r == 1 ? 3.0f : 50.0f);
                  for (int b = 0; b < 150; ++b) { block(p); const float o = p.modOff_[0][7] / 0.5f; ok = ok && o >= -1.0001f && o <= 1.0001f && std::isfinite(o); } } }
          CHECK(ok, "all 19 shapes stay within -1..+1 at 0.05 / 3 / 50 Hz"); }
        // Exp Ramp CURVE +50 %: slow start (mean below 0); L2 -> 'L1 Shape Prm' -100 % bends it the other way (mean above 0)
        p.set(lv(0, 0, lShape), 15); p.set(lv(0, 0, lRate), 5.0f);
        auto mean = [&](int nb) { double s = 0; for (int b = 0; b < nb; ++b) { block(p); s += p.modOff_[0][7]; } return s / nb; };
        const double m1 = mean(690);
        p.set(lv(0, 1, lOn), 1); p.set(lv(0, 1, lShape), 4); p.set(lv(0, 1, lPW), 95); p.set(lv(0, 1, lRate), 0.01f);   // high for 95 s
        p.set(lv(0, 1, lDest0), 51); p.set(lv(0, 1, lAmt0), -100);
        blocks(p, 2);
        const double m2 = mean(690);
        CHECK(p.getInt(lv(0, 0, lShape)) == 15 && m1 < -0.1 && m2 > 0.1, "'L1 Shape Prm' moves Exp Ramp's CURVE (mean %.3f -> %.3f)", m1, m2);
        p.set(lv(0, 1, lOn), 0);
        // each LFO its own chaos: V1 L1 and V2 L1 on Lorenz with the same settings differ
        p.set(lv(1, 0, lOn), 1); p.set(vp(1, fLevel), 0.5f); p.set(lv(1, 0, lDest0), 7); p.set(lv(1, 0, lAmt0), 100);
        for (int v = 0; v < 2; ++v) { p.set(lv(v, 0, lShape), 10); p.set(lv(v, 0, lRate), 2.0f); p.set(lv(v, 0, lReset), 1); }
        auto run = [&](std::vector<float>* a, std::vector<float>* b) {
            static float l[128], r[128]; float* o[2] = {l, r};
            mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
            c.transport.valid = true; c.transport.ppqValid = true; c.transport.ppqPos = 0;
            c.transport.playing = false; p.process(c);
            c.transport.playing = true;   // play start: RESET On restarts both
            for (int n = 0; n < 300; ++n) { p.process(c); c.transport.ppqPos += 128 / 44100.0 * 2; a->push_back(p.modOff_[0][7]); b->push_back(p.modOff_[1][7]); }
            c.transport.playing = false; p.process(c);
        };
        std::vector<float> a1, b1, a2, b2;
        run(&a1, &b1);
        blocks(p, 100);
        run(&a2, &b2);
        float dab = 0, drep = 0;
        for (size_t i = 0; i < a1.size(); ++i) { dab = std::max(dab, std::fabs(a1[i] - b1[i])); drep = std::max(drep, std::fabs(a1[i] - a2[i])); }
        CHECK(p.getInt(lv(0, 0, lShape)) == 10 && dab > 0.1f, "Lorenz: V1 L1 and V2 L1 differ (max %.3f)", dab);
        CHECK(p.getInt(lv(0, 0, lShape)) == 10 && drep > 0.1f, "Lorenz + RESET: the phase only, the curve does not repeat (max diff %.3f)", drep);
        // random seeds: every LFO its own, and a new instance gets new ones (nothing repeats between loads)
        { DriftLoop q2; bool own = true;
          for (int v = 0; v < kVoices; ++v)
              for (int k = 0; k < 2; ++k)
              {
                  own = own && q2.mod_[v].lfo[k].seed != p.mod_[v].lfo[k].seed && q2.mod_[v].lfo[k].rng != p.mod_[v].lfo[k].rng;
                  for (int w = 0; w < kVoices; ++w) for (int j = 0; j < 2; ++j) if (w * 2 + j != v * 2 + k) own = own && p.mod_[w].lfo[j].seed != p.mod_[v].lfo[k].seed;
              }
          CHECK(own, "random seeds: own per LFO, new per instance"); }
        p.set(lv(1, 0, lOn), 0);
    }
    {
        // the LFO picture: Shark (periodic) is drawn static: 2 cycles in 2 s -> column 1/4 = column 3/4
        DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
        q.set(lv(0, 0, lShape), 16); q.set(lv(0, 0, lRate), 1.0f); blocks(q, 5); std::this_thread::sleep_for(std::chrono::milliseconds(150));
        int lo = 99, hi = -1; for (int c = 0; c < kLfoCols; ++c) { const int l = q.getInt(kLfoCol0 + c) % kLfoLevels; lo = std::min(lo, l); hi = std::max(hi, l); }
        CHECK(q.getInt(lv(0, 0, lShape)) == 16 && lo <= 1 && hi >= kLfoLevels - 2
              && std::abs(q.getInt(kLfoCol0 + kLfoCols / 4) % kLfoLevels - q.getInt(kLfoCol0 + 3 * kLfoCols / 4) % kLfoLevels) <= 1,
              "LFO picture: Shark static, full height, 2 cycles in 2 s (%d..%d)", lo, hi);
    }
    {
        // ---- MOD (LFO 1-2, ENV 1-2 per voice) ----
        DriftLoop p; p.prepare(44100, 512); p.reset(); waitWorker();
        auto near = [&](int i, float x) { return std::fabs(p.get(i) - x) < 1e-3f; };
        auto txt = [&](int i, float x) { std::string t; p.formatValue(i, x, t); return t; };
        bool def = true;
        for (int v = 0; v < kVoices; ++v)
            for (int s2 = 0; s2 < 4; ++s2) def = def && p.getInt(srcOn(v, s2)) == 0;
        CHECK(def, "MOD: every source is Off in a new instance");
        CHECK(near(lv(0, 0, lRate), 1.0f) && p.getInt(lv(0, 0, lShape)) == 0 && near(lv(0, 0, lPW), 50) && near(lv(0, 0, lPhase), 0)
              && p.getInt(lv(0, 0, lSync)) == 0 && p.getInt(lv(0, 0, lReset)) == 0 && p.param(lv(0, 0, lDiv)).display(p.get(lv(0, 0, lDiv))) == "1 bar",
              "LFO defaults: 1 Hz Sine, PW 50, Phase 0, Sync Off (1 bar), Reset Off (%s)", p.param(lv(0, 0, lDiv)).display(p.get(lv(0, 0, lDiv))).c_str());
        CHECK(p.getInt(qv(0, 0, qMode)) == 0 && near(qv(0, 0, qTime), 2.0f) && p.getInt(qv(0, 0, qPad)) == 1 && p.getInt(qv(0, 0, qCount)) == 2
              && near(qv(0, 0, qX0 + 1), 1.0f) && near(qv(0, 0, qY0), 1.0f) && near(qv(0, 0, qY0 + 1), 1.0f),
              "ENV defaults: ONCE, 2 s, Pad Trig On, a flat line at 100 %%");
        // the tests below use the rise-fall shape (0 -> 1 at 1/3 -> 0) on voice 1's ENV 1
        p.set(qv(0, 0, qCount), 3); p.set(qv(0, 0, qX0 + 1), 1.0f / 3.0f); p.set(qv(0, 0, qX0 + 2), 1.0f);
        p.set(qv(0, 0, qY0), 0.0f); p.set(qv(0, 0, qY0 + 1), 1.0f); p.set(qv(0, 0, qY0 + 2), 0.0f);
        CHECK(txt(lv(0, 0, lRate), 0.25f) == "0.25 Hz" && txt(lv(0, 0, lRate), 12.0f) == "12.0 Hz" && txt(lv(0, 0, lPhase), 90) == "90\xC2\xB0"
              && txt(lv(0, 0, lAmt0), 50) == "+50%" && txt(lv(0, 0, lAmt0), -50) == "-50%" && txt(lv(0, 0, lAmt0), 0) == "0%"
              && txt(lv(0, 0, lDest0), 17) == "Cutoff" && txt(lv(0, 0, lDest0), 0) == "-" && txt(qv(0, 0, qTime), 2) == "2.00 s",
              "MOD texts (%s %s %s)", txt(lv(0, 0, lRate), 0.25f).c_str(), txt(lv(0, 0, lPhase), 90).c_str(), txt(lv(0, 0, lDest0), 17).c_str());
        // Off: no work, no offsets
        blocks(p, 20);
        bool zero = true; for (int v = 0; v < kVoices; ++v) { for (float o : p.modOff_[v]) zero = zero && o == 0.0f; zero = zero && !p.mod_[v].any; }
        CHECK(zero, "MOD Off: no offsets, nothing computed");
        // LFO 1 -> Level, 1 Hz sine, Amount 50 %: the level moves +-0.5 of its range, the knob stays
        p.set(vp(0, fLevel), 0.5f);
        p.set(lv(0, 0, lOn), 1); p.set(lv(0, 0, lRate), 1.0f); p.set(lv(0, 0, lDest0), 7); p.set(lv(0, 0, lAmt0), 100);   // Bipolar: 100 % = half the range each way
        float lo = 1, hi = -1;
        for (int b = 0; b < 400; ++b) { block(p); lo = std::min(lo, p.modOff_[0][7]); hi = std::max(hi, p.modOff_[0][7]); }
        CHECK(hi > 0.49f && hi <= 0.5001f && lo < -0.49f && lo >= -0.5001f && std::fabs(p.get(vp(0, fLevel)) - 0.5f) < 1e-4f,
              "LFO -> Level, Amount 100 %%: offset +-0.5 (%.3f .. %.3f), knob unchanged", lo, hi);
        { const float n0 = p.getNormalised(vp(0, fLevel)), o = p.modOff_[0][7];
          CHECK(std::fabs(p.gm(vp(0, fLevel)) - p.param(vp(0, fLevel)).toPlain(std::max(0.0f, std::min(1.0f, n0 + o)))) < 1e-5f, "gm = knob + offset (clamped)"); }
        // rate: 1 Hz -> one cycle per second
        { const double ph0 = p.mod_[0].lfo[0].ph; blocks(p, 86); double d = p.mod_[0].lfo[0].ph - ph0; if (d < 0) d += 1.0;
          CHECK(std::fabs(d - 86 * 128 / 44100.0) < 1e-6, "LFO 1 Hz: phase advances by the time (%f)", d); }
        // Sync: 1/4 at 120 bpm = 2 Hz while the MPC plays; stopped, a synced LFO waits (user 2026-12-13)
        p.set(lv(0, 0, lSync), 1); p.set(lv(0, 0, lDiv), 13); block(p);
        { static float l[128], r[128]; float* o[2] = {l, r};
          mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
          c.transport.valid = true; c.transport.tempoValid = true; c.transport.bpm = 120.0; c.transport.ppqValid = true; c.transport.playing = true;
          p.process(c);
          const double ph0 = p.mod_[0].lfo[0].ph;
          for (int b = 0; b < 43; ++b) { p.process(c); c.transport.ppqPos += 128 / 44100.0 * 2; }
          double d = p.mod_[0].lfo[0].ph - ph0; if (d < 0) d += 1.0;
          CHECK(std::fabs(d - 2.0 * 43 * 128 / 44100.0) < 1e-6, "Sync 1/4 at 120 bpm, playing: 2 Hz (%f)", d);
          const double ph1 = p.mod_[0].lfo[0].ph; blocks(p, 10);
          CHECK(p.mod_[0].lfo[0].ph != ph1, "Sync On, RUN FREE, the MPC stopped: the LFO runs (RUN decides, user 2026-12-14)"); }
        waitWorker();
        { std::string t; p.formatValue(lm(0, lRate), p.get(lm(0, lRate)), t); CHECK(t == "1/4", "Sync On: the Rate knob shows the division (%s)", t.c_str()); }
        p.set(lv(0, 0, lSync), 0); waitWorker();
        // square PW 25 %: positive a quarter of the time
        p.set(lv(0, 0, lShape), 4); p.set(lv(0, 0, lPW), 25); p.set(lv(0, 0, lRate), 2.0f);
        { int pos = 0, nb = 0; for (int b = 0; b < 690; ++b) { block(p); if (p.modOff_[0][7] > 0) ++pos; ++nb; }
          CHECK(std::fabs(pos / (float)nb - 0.25f) < 0.03f, "Square PW 25 %%: high a quarter of the time (%.3f)", pos / (float)nb); }
        // all shapes stay in -1..1
        { bool ok = true;
          for (int sh = 0; sh < 7; ++sh) { p.set(lv(0, 0, lShape), (float)sh); p.set(lv(0, 0, lRate), 37.0f);
              for (int b = 0; b < 200; ++b) { block(p); const float o = p.modOff_[0][7] / 0.5f; ok = ok && o >= -1.0001f && o <= 1.0001f && std::isfinite(o); } }
          CHECK(ok, "every LFO shape stays within -1..+1"); }
        // a playing gesture sets the centre; MOD on Level / Pan goes on on top of it (no pause)
        p.gestMask_[0].store(1); { float mx = 0; for (int b = 0; b < 30; ++b) { block(p); mx = std::max(mx, std::fabs(p.modOff_[0][7])); }
        CHECK(mx > 0.1f, "gesture playing: MOD on Level goes on (max offset %f)", mx); }
        p.gestMask_[0].store(0); blocks(p, 6);
        p.set(lv(0, 0, lOn), 0); block(p);
        CHECK(!p.mod_[0].any && p.modOff_[0][7] == 0.0f, "source Off: offsets back to 0");
        // ENV 1 ONCE -> Cutoff: before a trigger it gives its first point; a voice start runs the rise-fall
        p.set(qv(0, 0, qOn), 1); p.set(qv(0, 0, qDest0), 17); p.set(qv(0, 0, qAmt0), 100); p.set(qv(0, 0, qTime), 1.0f);
        blocks(p, 10);
        CHECK(p.modOff_[0][17] == 0.0f && p.mod_[0].env[0].ph == 0.0, "ONCE before a trigger: first point (0)");
        block(p, {on(72)});
        float peak = 0; int peakB = 0;
        for (int b = 0; b < 400; ++b) { block(p); if (p.modOff_[0][17] > peak) { peak = p.modOff_[0][17]; peakB = b; } }
        CHECK(peak > 0.99f && peak <= 1.0001f && std::abs(peakB - 115) < 4 && p.modOff_[0][17] == 0.0f && !p.mod_[0].env[0].running,
              "voice start: rise-fall over 1 s (Unipolar, Amount 100 %%: peak = the full range, %.3f at block %d), then holds the end", peak, peakB);
        // row-3 pad (E1 Note 86) starts it again; with Pad Trig Off it does not
        block(p, {on(86)}); blocks(p, 30);   // 31 blocks = 0.09 of 1 s: the rise reaches about 0.54
        CHECK(p.modOff_[0][17] > 0.1f && p.mod_[0].env[0].running, "row-3 pad 86 starts ENV 1 of voice 1 (%.3f)", p.modOff_[0][17]);
        blocks(p, 400);
        p.set(qv(0, 0, qPad), 0);
        block(p, {on(86)}); blocks(p, 30);
        CHECK(p.modOff_[0][17] == 0.0f, "Pad Trig Off: the row-3 pad does nothing");
        // LOOP runs free
        p.set(qv(0, 0, qMode), 1); blocks(p, 60);
        CHECK(p.mod_[0].env[0].ph > 0.0, "LOOP runs free");
        p.set(qv(0, 0, qOn), 0);
        // LFO Reset: the MPC starts playing -> phase 0
        p.set(lv(0, 1, lOn), 1); p.set(lv(0, 1, lReset), 1); p.set(lv(0, 1, lRate), 3.0f);
        blocks(p, 20);
        {
            static float l[128], r[128]; float* o[2] = {l, r};
            mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
            c.transport.valid = true; c.transport.playing = true; c.transport.ppqValid = true; c.transport.ppqPos = 0;
            p.process(c);
            CHECK(std::fabs(p.mod_[0].lfo[1].ph - 3.0 * 128 / 44100.0) < 1e-6, "Reset On: play start restarts the LFO (%f)", p.mod_[0].lfo[1].ph);
            c.transport.ppqPos = 3.0; p.process(c);
            const double before = p.mod_[0].lfo[1].ph;
            c.transport.ppqPos = 0.5; p.process(c);   // loop wrap
            CHECK(before > 0.01 && std::fabs(p.mod_[0].lfo[1].ph - 3.0 * 128 / 44100.0) < 1e-6, "Reset On: a loop wrap restarts the LFO");
            // review (user 2026-12-19, as tempoDrift TD-1): a falling tempo far from the song start is no wrap (the MPC
            // position is elapsed time x the current tempo)
            double T = 60.0, bpm = 120.0;
            c.transport.tempoValid = true;
            int resets = 0;
            for (int k = 0; k < 400; ++k)
            {
                c.transport.bpm = bpm; c.transport.ppqPos = T * bpm / 60.0;
                const double b0 = p.mod_[0].lfo[1].ph;
                p.process(c);
                (void)b0;
                if (k > 0 && std::fabs(p.mod_[0].lfo[1].ph - 3.0 * 128 / 44100.0) < 1e-6) ++resets;   // the phase a restart leaves
                T += 128.0 / 44100.0; bpm -= 0.02;
            }
            CHECK(resets == 0, "Reset On: a falling tempo does not restart the LFO (%d)", resets);
        }
        p.set(lv(0, 1, lOn), 0);
        // review DL-4 (user 2026-12-19): under MOD the loop markers stay on the knob loop
        {
            p.set(kFocus, 0); p.set(vp(0, fStart), 0.3f); p.set(vp(0, fLen), 0.4f);
            p.set(lv(0, 0, lOn), 1); p.set(lv(0, 0, lShape), 0); p.set(lv(0, 0, lRate), 2.0f);
            p.set(lv(0, 0, lDest0), 1); p.set(lv(0, 0, lAmt0), 50);   // Start
            blocks(p, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));   // the markers go out every 66.7 ms: wait 2 periods
            float lo = 2, hi = -1;
            for (int k = 0; k < 40; ++k)
            {
                blocks(p, 20); waitWorker();
                const float m = p.getNormalised(kMkStart);
                lo = std::min(lo, m); hi = std::max(hi, m);
            }
            CHECK(hi - lo < 1e-6f, "DL-4: the start marker stays under MOD (moved %.4f)", hi - lo);
            p.set(lv(0, 0, lDest0), 0); p.set(lv(0, 0, lAmt0), 0); p.set(lv(0, 0, lOn), 0);
        }
        // own Amounts are not destinations; LFO 2 -> LFO 1 Amt 1 works
        p.set(lv(0, 0, lOn), 1); p.set(lv(0, 0, lShape), 0); p.set(lv(0, 0, lDest0), dmod::amtDest(0, 1)); p.set(lv(0, 0, lAmt0), 100);
        p.set(lv(0, 0, lDest0 + 1), 7); p.set(lv(0, 0, lAmt0 + 1), 0);
        blocks(p, 50);
        CHECK(p.modOff_[0][dmod::amtDest(0, 1)] == 0.0f, "a source cannot modulate its own Amounts");
        p.set(lv(0, 1, lOn), 1); p.set(lv(0, 1, lShape), 4); p.set(lv(0, 1, lPW), 95); p.set(lv(0, 1, lDest0), dmod::amtDest(0, 1)); p.set(lv(0, 1, lAmt0), 100);
        blocks(p, 50);
        float mx = 0; for (int b = 0; b < 200; ++b) { block(p); mx = std::max(mx, std::fabs(p.modOff_[0][7])); }
        CHECK(mx > 0.3f, "LFO 2 -> L1 Amt 2 opens LFO 1's slot 2 on Level (%.3f)", mx);
        for (int s2 = 0; s2 < 4; ++s2) p.set(srcOn(0, s2), 0);
        // the DEST knob skips the source's own Amounts
        p.set(lm(0, lDest0), (float)dmod::amtDest(0, 0)); waitWorker(); waitWorker();
        CHECK(dmod::allowed(0, p.getInt(lv(0, 0, lDest0))), "Q-Link on DEST: LFO 1's own Amounts are skipped (%d)", p.getInt(lv(0, 0, lDest0)));
        // PLAY field mark: an On source with a slot on Level / Pan
        p.set(lv(1, 0, lOn), 1); p.set(lv(1, 0, lDest0), 8); waitWorker();
        CHECK(p.getInt(kModMark0 + 1) == 1 && p.getInt(kModMark0) == 0, "field mark on voice 2 (Pan modulated)");
        p.set(lv(1, 0, lOn), 0); waitWorker();
        CHECK(p.getInt(kModMark0 + 1) == 0, "field mark off with the source Off");
        // DEST field tap: the list shows the groups, then the parameters; a pick sets the slot and closes the list
        {
            const float H = DriftLoop::listPadH(), pitch = DriftLoop::kListPitch;
            auto row = [&](int r) { touch(p, kLTouchX, kLTouchY, 0.5f, 1.0f - ((r + 0.5f) * pitch) / H); lift(p, kLTouchX, kLTouchY); waitWorker(); };
            p.set(kPickSlot, 3); waitWorker();   // LFO 1, slot 3
            std::string t0, t3; p.formatValue(kListRow0, 0, t0); p.formatValue(kListRow0 + 3, 0, t3);
            CHECK(p.getInt(kListOpen) == 1 && t0 == "none" && t3 == "Filter / Dirt/", "DEST tap opens the groups (%s, %s)", t0.c_str(), t3.c_str());
            row(3);
            std::string u0, u2; p.formatValue(kListRow0, 0, u0); p.formatValue(kListRow0 + 2, 0, u2);
            CHECK(u0 == ".." && u2 == "Cutoff", "group opens its parameters (%s, %s)", u0.c_str(), u2.c_str());
            row(2);
            CHECK(p.getInt(lv(0, 0, lDest0 + 2)) == 17 && p.getInt(kListOpen) == 0, "pick: slot 3 = Cutoff, list closed (%d)", p.getInt(lv(0, 0, lDest0 + 2)));
            waitWorker();
            CHECK(p.getInt(lm(0, lDest0 + 2)) == 17, "pick: the DEST field (mirror) shows Cutoff (%d)", p.getInt(lm(0, lDest0 + 2)));
            p.set(kPickSlot, 9); waitWorker(); row(3); row(2); waitWorker();   // ENV 1 slot 1
            CHECK(p.getInt(qv(0, 0, qDest0)) == 17 && p.getInt(qm(0, qDest0)) == 17, "ENV 1 pick: voice and mirror show Cutoff (%d %d)", p.getInt(qv(0, 0, qDest0)), p.getInt(qm(0, qDest0)));
            p.set(kListOpen, 1); waitWorker();
            std::string w0; p.formatValue(kListRow0, 0, w0);
            CHECK(w0 != "none", "the list shows samples again (%s)", w0.c_str());
            p.set(kListOpen, 0); waitWorker();
            // Modulation group of LFO 1: 6 + 2 MSEG Times + 20 (not its own Amounts)
            p.set(kPickSlot, 1); waitWorker(); row(6);
            int cnt; { std::lock_guard<std::mutex> l(p.browseM_); cnt = (int)p.entries_.size(); }
            CHECK(cnt == 1 + 28, "Modulation group for LFO 1: 28 entries (%d)", cnt - 1);
            p.set(kListOpen, 0); waitWorker();
        }
        // MOD ENV 1 canvas: a tap on the mirror canvas adds a point to the focused voice's ENV 1
        {
            auto qx = [](float f) { return (f * DriftLoop::kEnvW + DriftLoop::kPadM) / (DriftLoop::kEnvW + 2 * DriftLoop::kPadM); };
            auto qy = [](float f) { return (f * DriftLoop::kQEnvH + DriftLoop::kPadM) / (DriftLoop::kQEnvH + 2 * DriftLoop::kPadM); };
            touch(p, qcTX(0), qcTY(0), qx(0.6f), qy(0.5f)); lift(p, qcTX(0), qcTY(0)); waitWorker();
            CHECK(p.getInt(qv(0, 0, qCount)) == 4 && std::fabs(p.get(qv(0, 0, qX0 + 2)) - 0.6f) < 0.01f && std::fabs(p.get(qv(0, 0, qY0 + 2)) - 0.5f) < 0.01f,
                  "ENV 1 canvas: tap adds a point (%d, %.3f, %.3f)", p.getInt(qv(0, 0, qCount)), p.get(qv(0, 0, qX0 + 2)), p.get(qv(0, 0, qY0 + 2)));
            waitWorker();
            CHECK(p.getInt(qm(0, qCount)) == 4, "ENV 1 mirror shows 4 points");
        }
        // the audio paths use the modulated values: Cutoff (effects), Level (output), Pitch (STRETCH rate)
        {
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            q.set(vp(0, fLevel), 0.6f); q.set(xv(0, xCutoff), 1000.0f);
            q.set(lv(0, 0, lOn), 1); q.set(lv(0, 0, lShape), 4); q.set(lv(0, 0, lPW), 95); q.set(lv(0, 0, lRate), 0.5f);
            q.set(lv(0, 0, lDest0), 17); q.set(lv(0, 0, lAmt0), 100); q.set(lv(0, 0, lDest0 + 1), 7); q.set(lv(0, 0, lAmt0 + 1), 80);
            waitWorker(); block(q, {on(72)}); blocks(q, 20);
            dfx::Settings st; q.fxSettings(0, st, nullptr);
            CHECK(st.cutoff > 5000.0f, "fxSettings: Cutoff modulated (%.0f Hz, knob 1000 Hz)", st.cutoff);
            float pkOn = 0; for (int b = 0; b < 40; ++b) { block(q); pkOn = std::max(pkOn, g_peak); }
            q.set(lv(0, 0, lOn), 0); waitWorker();
            float pkOff = 0; for (int b = 0; b < 40; ++b) { block(q); pkOff = std::max(pkOff, g_peak); }
            CHECK(pkOn > pkOff * 1.5f, "Level modulated: louder with MOD (peak %.3f vs %.3f)", pkOn, pkOff);
            // STRETCH: Pitch +1 octave from MOD (square at +100 %: +2400 c of the 4800 c range = Amount 50 %)
            q.set(sStretch(0), 1); q.set(lv(0, 0, lDest0), 4); q.set(lv(0, 0, lAmt0), 50); q.set(lv(0, 0, lDest0 + 1), 0); q.set(lv(0, 0, lOn), 1);
            waitWorker(); blocks(q, 20);
            CHECK(std::fabs(q.gm(sPitch(0)) - 1200.0f) < 1.0f, "STRETCH Pitch modulated to +1200 c (%.1f)", q.gm(sPitch(0)));
        }
        // display like the MPC's LFOs: knobs and circles show the modulated value (the loop markers do not: review DL-4); a turn
        // sets the centre
        {
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            q.set(vp(0, fLevel), 0.5f); q.set(vp(0, fStart), 0.2f); q.set(vp(0, fLen), 0.3f);
            q.set(lv(0, 0, lOn), 1); q.set(lv(0, 0, lShape), 4); q.set(lv(0, 0, lPW), 95); q.set(lv(0, 0, lRate), 0.05f);   // square, high 95 %
            q.set(lv(0, 0, lDest0), 7); q.set(lv(0, 0, lAmt0), 40);    // Level +0.2 (Bipolar: 100 % = half the range)
            q.set(lv(0, 0, lDest0 + 1), 1); q.set(lv(0, 0, lAmt0 + 1), 20);   // Start +0.1
            waitWorker(); block(q, {on(72)}); blocks(q, 5); waitWorker(); std::this_thread::sleep_for(std::chrono::milliseconds(100));
            CHECK(std::fabs(q.getNormalised(mp(fLevel)) - 0.7f) < 0.01f && std::fabs(q.get(vp(0, fLevel)) - 0.5f) < 1e-4f,
                  "the Level knob shows 0.5 + 0.2 (%.3f), the saved value stays 0.5", q.getNormalised(mp(fLevel)));
            CHECK(std::fabs(q.getNormalised(kFLvl0) - 0.7f) < 0.01f, "the field circle shows the modulated level (%.3f)", q.getNormalised(kFLvl0));
            const float mk = q.get(kMkStart);
            q.set(lv(0, 0, lAmt0 + 1), 0); blocks(q, 3); std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CHECK(std::fabs(mk - q.get(kMkStart)) < 1e-4f, "the start marker stays on the knob loop under MOD (%.3f -> %.3f)", mk, q.get(kMkStart));
            q.set(mp(fLevel), 0.9f); waitWorker(); waitWorker();   // a turn to 0.9 on the knob that shows 0.7
            CHECK(std::fabs(q.get(vp(0, fLevel)) - 0.7f) < 0.01f, "turning the knob sets the centre (0.9 - 0.2 = %.3f)", q.get(vp(0, fLevel)));
            // LFO picture: a sine over 2 s at 1 Hz = 2 cycles; the dot moves
            q.set(lv(0, 0, lShape), 0); q.set(lv(0, 0, lRate), 1.0f); blocks(q, 5); std::this_thread::sleep_for(std::chrono::milliseconds(150));
            int lo = 99, hi = -1; for (int c = 0; c < kLfoCols; ++c) { const int l = q.getInt(kLfoCol0 + c) % kLfoLevels; lo = std::min(lo, l); hi = std::max(hi, l); }
            CHECK(lo <= 1 && hi >= kLfoLevels - 2, "LFO picture: the sine spans the box (%d..%d)", lo, hi);
            CHECK(std::fabs(q.getInt(kLfoCol0 + kLfoCols / 4) % kLfoLevels - q.getInt(kLfoCol0 + 3 * kLfoCols / 4) % kLfoLevels) <= 1, "2 cycles in 2 s: column 1/4 = column 3/4");
            // Unipolar: 0..+1 (a square at 95 % high stays at or above the knob), drawn from the bottom
            q.set(lv(0, 0, lShape), 4); q.set(kLfoPolV0, 1); q.set(lv(0, 0, lDest0), 7); q.set(lv(0, 0, lAmt0), 40); q.set(lv(0, 0, lDest0 + 1), 0);
            float mn = 1; for (int b = 0; b < 300; ++b) { block(q); mn = std::min(mn, q.modOff_[0][7]); }
            CHECK(mn >= 0.0f, "Unipolar: the LFO only pushes up (min offset %.3f)", mn);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CHECK(q.getInt(kLfoCol0) >= kVoices * kLfoLevels, "Unipolar picture frames (%d)", q.getInt(kLfoCol0));
            CHECK(q.getInt(kLfoPolM0) == 1, "the Polarity button (mirror) follows the voice");
        }
        // a voice change recolours every column picture: at most 60 waveform + 90 envelope / MOD / LFO columns per pass
        // (the precaution after percSeq's crackles with 51-252 reports at once)
        {
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker(); waitWorker();
            for (int v : {1, 2, 3, 0})
            {
                q.maxColReports_ = 0; q.maxOtherReports_ = 0;
                q.set(kFocus, (float)v);
                std::this_thread::sleep_for(std::chrono::milliseconds(400));
                std::printf("   voice %d selected: other reports in one pass %d\n", v + 1, q.maxOtherReports_);
                CHECK(q.maxColReports_ <= 150, "voice %d selected: column reports per pass %d (limit 150)", v + 1, q.maxColReports_);
            }
        }
        // PLAY shown: a voice change redraws the waveform within 0.5 s (was 1.2 s: the MSEG picture's 150 columns and the
        // other values went first, at 600 reports per second; measured 0.33 s with the fix)
        {
            DriftLoop q; q.prepare(44100, 512); q.reset();
            std::string t; q.formatValue(kProbe0, 0, t);   // PLAY shown
            auto anyDirty = [&] { for (int i = 0; i < kNumParams; ++i) if (q.dirty_[i]) return true; return false; };
            for (int k = 0; k < 500 && anyDirty(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));   // the load reports
            q.set(kFocus, 1);
            const auto t0 = std::chrono::steady_clock::now();
            double ms = -1;
            std::this_thread::sleep_for(std::chrono::milliseconds(60));   // the display pass marks the columns
            for (int k = 0; k < 300 && ms < 0; ++k)
            {
                bool w = false;
                for (int c = 0; c < kCols && !w; ++c) w = q.dirty_[kWave0 + c];
                if (!w) ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                else std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            int recoloured = 0;
            for (int c = 0; c < kCols; ++c) recoloured += q.getInt(kWave0 + c) / kLevels == 1;
            std::printf("   PLAY: waveform redrawn %.0f ms after a voice change\n", ms);
            CHECK(ms >= 0 && ms <= 500 && recoloured == kCols, "PLAY: a voice change redraws the waveform within 500 ms (%.0f ms, %d of %d columns)", ms, recoloured, kCols);
        }
        // the MSEG picture waits while another page is shown, and is drawn in the focused voice's colour when MSEG 1 opens
        {
            DriftLoop q; q.prepare(44100, 512); q.reset();
            std::string t; q.formatValue(kProbe0, 0, t);   // PLAY shown
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            const int c = mse(zHi0) + 10, before = q.getInt(c);
            q.set(kFocus, 2); std::this_thread::sleep_for(std::chrono::milliseconds(400));
            const int onPlay = q.getInt(c);
            q.formatValue(kMsProbe0, 0, t); std::this_thread::sleep_for(std::chrono::milliseconds(400));   // MSEG 1 opens
            const int opened = q.getInt(c);
            CHECK(onPlay == before && opened / (kMsLevels + 1) == 2, "MSEG picture: kept on PLAY (%d -> %d), voice 3's colour when MSEG 1 opens (%d)", before, onPlay, opened);
        }
        // the page shown (the MPC asks for the page's probe text): hidden column pictures wait, and are drawn when the page opens
        {
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker(); waitWorker();
            std::string t; q.formatValue(kProbe0 + 8, 0, t);   // FX 1 shown
            CHECK(q.page_.load() == 9, "probe 9 = FX 1 page (%d)", q.page_.load());
            const int before = q.getInt(kLfoCol0 + 3), wbefore = q.getInt(kWave0 + 10);
            q.set(kFocus, 2); std::this_thread::sleep_for(std::chrono::milliseconds(300));
            CHECK(q.getInt(kLfoCol0 + 3) == before && q.getInt(kWave0 + 10) / kLevels == 2, "FX 1 shown: the LFO picture keeps its old colour, the waveform is redrawn (%d %d)", wbefore, q.getInt(kWave0 + 10));
            q.formatValue(kProbe0 + 4, 0, t); std::this_thread::sleep_for(std::chrono::milliseconds(300));   // LFO 1 opens
            CHECK(q.getInt(kLfoCol0 + 3) / kLfoLevels == 2, "LFO 1 opens: its picture is drawn in voice 3's colour (%d)", q.getInt(kLfoCol0 + 3));
        }
        // stress: a 50 Hz square at +-100 % on every destination, VARI and STRETCH, every effect + Reso + Beads On, 32-frame blocks,
        // plus the mod-of-mod loops; finite and bounded
        {
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            for (int v = 0; v < 2; ++v)
            {
                q.set(vp(v, fLevel), 0.8f);
                for (int f : {xFiltOn, xDriveOn, xCrushOn, xSrrOn, xAmOn, xDlyOn}) q.set(xv(v, f), 1);
                q.set(rv(v, rOn), 1); q.set(bv(v, bOn), 1); q.set(bv(v, bTime), 5); q.set(xv(v, xDMix), 40);
                q.set(lv(v, 0, lOn), 1); q.set(lv(v, 0, lShape), 4); q.set(lv(v, 0, lRate), 50.0f);
                q.set(lv(v, 1, lOn), 1); q.set(lv(v, 1, lShape), 6); q.set(lv(v, 1, lRate), 7.0f);
                q.set(lv(v, 1, lDest0), dmod::kDestRate0); q.set(lv(v, 1, lAmt0), 100);          // L2 -> L1 Rate
                q.set(lv(v, 0, lDest0 + 1), dmod::amtDest(1, 0)); q.set(lv(v, 0, lAmt0 + 1), -100); // L1 -> L2 Amt 1
            }
            q.set(sStretch(1), 1);
            waitWorker();
            static float l[32], r[32]; float* o[2] = {l, r};
            bool fin = true; float pk = 0;
            for (int d = 1; d < dmod::kDests; ++d)
            {
                for (int v = 0; v < 2; ++v) { q.set(lv(v, 0, lDest0), (float)d); q.set(lv(v, 0, lAmt0), d % 2 ? 100.0f : -100.0f); }
                for (int b = 0; b < 120; ++b)
                {
                    std::vector<mpc::MidiEvent> ev; if (d == 1 && b == 0) { ev.push_back(on(72)); ev.push_back(on(74)); }
                    mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 32; c.sampleRate = 44100; c.midi = ev.data(); c.numMidiEvents = (int)ev.size();
                    q.process(c);
                    for (int i = 0; i < 32; ++i) { fin = fin && std::isfinite(l[i]) && std::isfinite(r[i]); pk = std::max(pk, std::max(std::fabs(l[i]), std::fabs(r[i]))); }
                }
            }
            CHECK(fin && pk < 8.0f, "MOD stress (every destination, 50 Hz square +-100 %%, VARI + STRETCH, all effects): finite, peak %.2f", pk);
            CHECK(q.mod_[0].lfo[0].rng != q.mod_[1].lfo[0].rng && q.mod_[0].lfo[0].rng != q.mod_[0].lfo[1].rng, "each LFO has its own random sequence");
        }
#ifdef __APPLE__
        {
            // no heap allocation in process() with every MOD source On (4 voices, all slots used)
            DriftLoop q; q.prepare(44100, 512); q.reset(); waitWorker();
            for (int v = 0; v < kVoices; ++v)
            {
                q.set(vp(v, fLevel), 0.7f);
                for (int s2 = 0; s2 < 4; ++s2) { q.set(srcOn(v, s2), 1); for (int j = 0; j < 4; ++j) { q.set(srcDest(v, s2, j), (float)(1 + (s2 * 4 + j) * 4 % 70)); q.set(srcAmt(v, s2, j), 30); } }
                q.set(lv(v, 0, lShape), 6); q.set(qv(v, 1, qMode), 1);
            }
            waitWorker();
            block(q, {on(72), on(74), on(76), on(77)}); blocks(q, 100);
            const std::vector<mpc::MidiEvent> none;
            g_countThread = pthread_self(); malloc_logger = countAllocs; g_allocs = 0; g_count = true;
            for (int b = 0; b < 300; ++b)
            {
                static float l[128], r[128]; float* o[2] = {l, r};
                mpc::ProcessContext c; c.outputs = o; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100; c.midi = none.data(); c.numMidiEvents = 0;
                q.process(c);
            }
            g_count = false; malloc_logger = nullptr;
            CHECK(g_allocs.load() == 0, "MOD: no heap allocations in process() (%d)", g_allocs.load());
        }
#endif
    }
    msegEditorTest();
    bitsTest();
    recTests();
    zipTest(false);
    speedStopTest();
    partnerSwitchTest();
    padTest();
    envPolarityTest();
    cubicTest();
    zoomKnobTest();
    zipTest(true);
    std::printf(g_fail ? "%d FAILED\n" : "all tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
