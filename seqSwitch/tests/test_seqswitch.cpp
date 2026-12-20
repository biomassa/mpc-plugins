// Unit tests for seqSwitch and the sequence bus (common/seq_bus.h). Runs on the build machine.
// Build + run: sh tests/run.sh (from the project folder)
#define SEQBUS_NAME "/blackdingus-seqbus-test"
#define SEQSWITCH_TEST 1
#include "../src/SeqSwitch.cpp"

#include <cstdio>

static int g_fail = 0, g_checks = 0;
#define CHECK(cond, ...) do { ++g_checks; if (!(cond)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static const double kSr = 44100, kBpm = 120, kQps = kBpm / 60.0 / kSr, kBar = 4.0;
static const int kFrames = 128;

static seqbus::Bus* freshBus()
{
    shm_unlink(SEQBUS_NAME);
    seqbus::Bus* b = seqbus::open();
    if (!b) { std::printf("FAIL: cannot open the test bus\n"); std::exit(1); }
    return b;
}

static uint32_t serial(seqbus::Bus* b) { return b->lock.load(); }

// one seqSwitch block (Logic only)
static void sw(ssw::Logic& L, seqbus::Bus* b, int value, int timing, bool playing, double ppq)
{
    L.block(b, value, timing, playing, ppq, kBar, kFrames, kQps);
}

// runs a follower block; returns the switch sample or -1
static int fol(seqbus::Follow& F, seqbus::Bus* b, bool playing, double ppq, int& seq)
{
    seq = -1;
    return F.block(b, playing, ppq, kQps, kFrames, seq);
}

static void testStoppedNow()
{
    seqbus::Bus* b = freshBus();
    seqbus::Follow f1, f2;
    f1.start(b); f2.start(b);
    ssw::Logic L; L.id = 11; L.restore(0);
    sw(L, b, 4, ssw::kNextBar, false, 0);   // stopped: NOW even with NEXT BAR
    int s1, s2;
    CHECK(fol(f1, b, false, 0, s1) == 0 && s1 == 4, "stopped: follower 1 switches at once to 5");
    CHECK(fol(f2, b, false, 0, s2) == 0 && s2 == 4, "stopped: follower 2 switches at once to 5");
    CHECK(L.playing == 4 && !L.waiting, "stopped: seqSwitch shows 5 playing");
    CHECK(fol(f1, b, false, 0, s1) == -1, "a command switches only once");
    seqbus::unmap(b);
}

static void testNextBar()
{
    seqbus::Bus* b = freshBus();
    seqbus::Follow f;
    f.start(b);
    ssw::Logic L; L.id = 12; L.restore(2);
    double ppq = 1.5;
    sw(L, b, 6, ssw::kNextBar, true, ppq);
    CHECK(L.waiting && L.target == 6 && L.playing == 2 && L.atPpq == 4.0, "NEXT BAR: waits for ppq 4 (got %g)", L.atPpq);
    int s, at = -1;
    long blocks = 0;
    // run blocks until the follower switches; the switch sample must be the first sample at or after ppq 4
    for (; blocks < 2000 && at < 0; ++blocks, ppq += kFrames * kQps) at = fol(f, b, true, ppq, s);
    ppq -= kFrames * kQps;
    const double swPpq = ppq + at * kQps;
    CHECK(at >= 0 && s == 6, "NEXT BAR: the follower switches to 7");
    CHECK(swPpq >= 4.0 - 1e-9 && swPpq - kQps < 4.0, "NEXT BAR: at the bar line (ppq %.6f)", swPpq);
    // the seqSwitch display follows in the same block
    sw(L, b, 6, ssw::kNextBar, true, ppq);
    CHECK(!L.waiting && L.playing == 6, "NEXT BAR: seqSwitch shows 7 playing after the bar line");
    seqbus::unmap(b);
}

static void testAtOncePlaying()
{
    seqbus::Bus* b = freshBus();
    seqbus::Follow f;
    f.start(b);
    ssw::Logic L; L.id = 13; L.restore(0);
    sw(L, b, 9, ssw::kAtOnce, true, 5.25);
    int s;
    CHECK(fol(f, b, true, 5.25, s) == 0 && s == 9, "AT ONCE while playing: switch at the next block start");
    CHECK(L.playing == 9 && !L.waiting, "AT ONCE: no waiting");
    seqbus::unmap(b);
}

static void testRetouchCancelReplace()
{
    seqbus::Bus* b = freshBus();
    seqbus::Follow f;
    f.start(b);
    ssw::Logic L; L.id = 14; L.restore(3);
    const uint32_t s0 = serial(b);
    sw(L, b, 3, ssw::kNextBar, true, 1.0);
    CHECK(serial(b) == s0, "re-touch of the playing sequence sends nothing");
    sw(L, b, 7, ssw::kNextBar, true, 1.0);   // waits for ppq 4
    sw(L, b, 9, ssw::kNextBar, true, 2.0);   // replaces it, same bar line
    CHECK(L.waiting && L.target == 9 && L.atPpq == 4.0, "another sequence replaces the waiting one (same bar line)");
    L.block(b, 10, ssw::kNextBar, true, 2.5, 3.0, kFrames, kQps);   // the bar length changes (3/4): the bar line stays
    CHECK(L.waiting && L.target == 10 && L.atPpq == 4.0, "a replace keeps the bar line of the waiting switch (got %g)", L.atPpq);
    int s;
    CHECK(fol(f, b, true, 2.0, s) == -1, "follower waits");
    sw(L, b, 3, ssw::kNextBar, true, 2.5);   // the playing one: cancel
    CHECK(!L.waiting && L.playing == 3, "a touch on the playing sequence cancels the waiting switch");
    int at = -1;
    for (double p = 2.5; p < 6.0 && at < 0; p += kFrames * kQps) at = fol(f, b, true, p, s);
    CHECK(at == -1, "after CANCEL the follower does not switch");
    seqbus::unmap(b);
}

static void testStopWhileWaiting()
{
    seqbus::Bus* b = freshBus();
    seqbus::Follow f;
    f.start(b);
    ssw::Logic L; L.id = 15; L.restore(0);
    sw(L, b, 5, ssw::kNextBar, true, 1.0);
    int s;
    CHECK(fol(f, b, true, 1.0, s) == -1, "waiting while playing");
    CHECK(fol(f, b, false, 1.2, s) == 0 && s == 5, "the MPC stops: the follower switches at once");
    sw(L, b, 5, ssw::kNextBar, false, 1.2);
    CHECK(!L.waiting && L.playing == 5, "the MPC stops: seqSwitch shows 6 playing");
    seqbus::unmap(b);
}

static void testStartIgnoresOld()
{
    seqbus::Bus* b = freshBus();
    ssw::Logic L; L.id = 16; L.restore(0);
    sw(L, b, 8, ssw::kAtOnce, false, 0);
    seqbus::Follow late;
    late.start(b);   // a seq added (or a project loaded) after the command
    int s;
    CHECK(fol(late, b, false, 0, s) == -1, "a follower that starts later keeps its own sequence");
    sw(L, b, 10, ssw::kAtOnce, false, 0);
    CHECK(fol(late, b, false, 0, s) == 0 && s == 10, "it follows the next command");
    seqbus::unmap(b);
}

static void testTwoSwitches()
{
    seqbus::Bus* b = freshBus();
    seqbus::Follow f;
    f.start(b);
    ssw::Logic A; A.id = 21; A.restore(0);
    ssw::Logic B; B.id = 22; B.restore(0);
    sw(A, b, 0, ssw::kAtOnce, false, 0);   // A has seen the bus
    sw(B, b, 12, ssw::kAtOnce, false, 0);  // B sends 13
    const uint32_t s1 = serial(b);
    sw(A, b, 0, ssw::kAtOnce, false, 0);   // A still shows 1 on its parameter
    CHECK(A.showValue == 12 && A.playing == 12, "A shows B's command (13)");
    CHECK(serial(b) == s1, "A does not send its old value again");
    A.showValue = -1;
    sw(A, b, 0, ssw::kAtOnce, false, 0);   // the host has not shown it yet
    CHECK(serial(b) == s1, "A waits until its parameter shows 13");
    sw(A, b, 12, ssw::kAtOnce, false, 0);  // now it does
    sw(A, b, 14, ssw::kAtOnce, false, 0);  // a new touch on A: last command wins
    int s;
    fol(f, b, false, 0, s);
    CHECK(s == 14, "the follower plays the last command (15), got %d", s + 1);
    sw(B, b, 12, ssw::kAtOnce, false, 0);
    CHECK(B.showValue == 14, "B shows A's newer command");
    seqbus::unmap(b);
}

// review SW-1: a new instance (or a project load) does not take over a command posted before it (by any seqSwitch,
// perhaps in another project since the MPC started)
static void testOldCommand()
{
    seqbus::Bus* b = freshBus();
    ssw::Logic A; A.id = 31; A.restore(0);
    sw(A, b, 0, ssw::kAtOnce, false, 0);
    sw(A, b, 20, ssw::kAtOnce, false, 0);   // A sends 21 (an earlier project)
    ssw::Logic N; N.id = 32; N.restore(4);   // a new instance with its saved Bit 5
    sw(N, b, 4, ssw::kAtOnce, false, 0);
    CHECK(N.playing == 4 && N.showValue < 0 && !N.waiting, "SW-1: the new instance keeps its saved Bit 5 (playing %d, show %d)", N.playing + 1, N.showValue + 1);
    sw(A, b, 7, ssw::kAtOnce, false, 0);    // a command after the new instance started still counts
    sw(N, b, 4, ssw::kAtOnce, false, 0);
    CHECK(N.showValue == 7, "SW-1: a newer command is shown (%d)", N.showValue + 1);
    seqbus::unmap(b);
}

static void testCount()
{
    seqbus::Bus* b = freshBus();
    const int a = seqbus::join(b), c = seqbus::join(b);
    CHECK(a >= 0 && c >= 0 && a != c, "two slots");
    const int64_t now = seqbus::nowNs();
    seqbus::alive(b, a, now);
    seqbus::alive(b, c, now - 2000000000LL);
    CHECK(seqbus::count(b, now, 1000000000LL) == 1, "a follower silent for 2 s is not counted");
    seqbus::alive(b, c, now);
    CHECK(seqbus::count(b, now, 1000000000LL) == 2, "both count");
    seqbus::leave(b, a);
    CHECK(seqbus::count(b, now, 1000000000LL) == 1, "a follower that left is not counted");
    seqbus::unmap(b);
}

static void testPlugin()
{
    shm_unlink(SEQBUS_NAME);
    SeqSwitch p;
    std::string t;
    p.formatValue(kFollowing, 0, t); CHECK(t == "NO PLUGINS FOLLOWING", "text 0: %s", t.c_str());
    p.formatValue(kFollowing, 1, t); CHECK(t == "FOLLOWING 1 PLUGIN", "text 1: %s", t.c_str());
    p.formatValue(kFollowing, 4, t); CHECK(t == "FOLLOWING 4 PLUGINS", "text 4: %s", t.c_str());
    for (int i = 0; i < 100 && !p.busForTest(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    seqbus::Bus* b = p.busForTest();
    CHECK(b != nullptr, "the plugin opens the bus");
    if (!b) return;
    seqbus::Follow f;
    f.start(b);
    const int slot = seqbus::join(b);
    float l[kFrames] = {}, r[kFrames] = {};
    float* outs[2] = {l, r};
    mpc::ProcessContext ctx;
    ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = kFrames; ctx.sampleRate = kSr;
    p.process(ctx);   // restore: Sequence 1 plays
    p.set(kSequence, 20);
    p.process(ctx);   // stopped: NOW
    int s;
    CHECK(fol(f, b, false, 0, s) == 0 && s == 19, "plugin: Sequence 20 while stopped -> follower switches to 20");
    seqbus::alive(b, slot, seqbus::nowNs());
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK(p.getInt(kFollowing) == 1, "plugin: Following = 1 (got %d)", p.getInt(kFollowing));
    CHECK(p.getInt(kPlaying) == 20 && p.getInt(kWaiting) == 0, "plugin: Playing 20, not waiting");
    // NEXT BAR while playing: Waiting on
    ctx.transport.valid = ctx.transport.playing = ctx.transport.ppqValid = ctx.transport.tempoValid = true;
    ctx.transport.bpm = kBpm; ctx.transport.ppqPos = 1.0;
    p.set(kSequence, 3);
    p.process(ctx);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK(p.getInt(kWaiting) == 1 && p.getInt(kPlaying) == 20, "plugin: NEXT BAR -> Waiting on, Playing still 20");
    // the host nudges parameter 0: the worker writes it back
    p.set(kFollowing, 64);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK(p.getInt(kFollowing) == 1, "plugin: Following written back after a host write (got %d)", p.getInt(kFollowing));
    seqbus::leave(b, slot);
}

// review SW-4: with no bus the buttons do not show a switch; once the command is on the bus it is shown
static void testShownWhenPosted()
{
    ssw::Logic L; L.id = 77; L.restore(0);
    sw(L, nullptr, 3, ssw::kAtOnce, false, 0.0);
    CHECK(L.playing == 0 && L.havePost, "SW-4: no bus: Bit 4 is not shown as playing (playing %d), the command waits", L.playing);
    seqbus::Bus* b = freshBus();
    sw(L, b, 3, ssw::kAtOnce, false, 0.0);
    CHECK(L.playing == 3 && !L.havePost, "SW-4: once posted it is shown (playing %d)", L.playing);
    seqbus::unmap(b);
}

// review SW-3: with a tempo change before the bar line, NEXT BAR switches at the counted bar line (the music's), not at
// the MPC song position (elapsed time x the current tempo)
static void testCountedBarLine()
{
    seqbus::Bus* b = freshBus();
    seqbus::Client c; c.bus.store(b); c.follow.start(b);
    ssw::Logic L; L.id = 5; L.restore(0);
    seqbus::BeatCounter swc;
    double T = 0.0, counted = 0.0, bpm = 120.0;
    int switched = -1;
    double switchBeat = -1.0, switchPpq = -1.0;
    for (int blk = 0; blk < 4000 && switched < 0; ++blk)
    {
        if (blk == 300) bpm = 90.0;   // a tempo change (tempoDrift): the MPC position is rescaled
        const double qps = bpm / 60.0 / kSr, ppq = T * bpm / 60.0;
        const double cs = swc.update(true, ppq, qps, kFrames);
        L.block(b, blk >= 100 ? 2 : 0, ssw::kNextBar, true, cs, kBar, kFrames, qps);   // Bit 3 touched in bar 1
        int q = -1;
        const int at = c.block(true, ppq, qps, kFrames, q);
        if (at >= 0) { switched = q; switchBeat = c.beats.beat + at * qps; switchPpq = ppq + at * qps; }
        counted += kFrames * qps;
        T += kFrames / kSr;
    }
    CHECK(switched == 2, "SW-3: the follower switched to Bit 3 (%d)", switched);
    CHECK(std::fabs(switchBeat - 4.0) < 0.01, "SW-3: at the counted bar line 4.0 (counted %.4f)", switchBeat);
    CHECK(std::fabs(switchPpq - 4.0) > 0.3, "SW-3: which the MPC position puts elsewhere (MPC position %.4f)", switchPpq);
    seqbus::unmap(b);
}

// review SW-2: the MPC's loop wrap as measured (loopProbe, 2026-12-19): 44.1 kHz, 128 frames, 122.5 BPM, a 20-beat
// loop; the last block before the wrap starts at 19.99375 (ends 7 samples short of 20.0), the next starts at 0.0.
// A NEXT BAR switch posted in the last bar (target 20.0) happens with the wrap block, in seqSwitch and the follower.
static void testLoopWrap()
{
    seqbus::Bus* b = freshBus();
    seqbus::Client c; c.bus.store(b); c.follow.start(b);
    ssw::Logic L; L.id = 6; L.restore(0);
    seqbus::BeatCounter swc;
    const double sr = 44100.0, bpm = 122.5, qps = bpm / 60.0 / sr;
    const int frames = 128;
    double ppq = 19.99375 - 40 * frames * qps;   // 40 blocks before the last block of the loop
    int switched = -1, switchBlock = -1, atSample = -1;
    bool shownBeforeWrap = false;
    for (int blk = 0; blk < 200 && switched < 0; ++blk)
    {
        const double cs = swc.update(true, ppq, qps, frames);
        L.block(b, blk >= 2 ? 3 : 0, ssw::kNextBar, true, cs, 4.0, frames, qps, swc.wrapFrom);   // Bit 4 touched in bar 5
        if (blk < 41 && L.playing == 3) shownBeforeWrap = true;
        int q = -1;
        const int at = c.block(true, ppq, qps, frames, q);
        if (at >= 0) { switched = q; switchBlock = blk; atSample = at; }
        ppq += frames * qps;
        if (ppq > 19.99375 + 1e-6 && ppq < 20.0 + frames * qps) ppq = 0.0;   // the wrap, as measured
    }
    CHECK(switched == 3 && switchBlock == 41 && atSample == 0, "SW-2: the follower switches with the wrap block (bit %d, block %d, sample %d)",
          switched, switchBlock, atSample);
    CHECK(L.playing == 3 && !L.waiting && !shownBeforeWrap, "SW-2: seqSwitch shows Bit 4 from the wrap on (playing %d, waiting %d)", L.playing, (int)L.waiting);
    seqbus::unmap(b);
}

int main()
{
    testStoppedNow();
    testNextBar();
    testAtOncePlaying();
    testRetouchCancelReplace();
    testStopWhileWaiting();
    testStartIgnoresOld();
    testTwoSwitches();
    testOldCommand();
    testCount();
    testPlugin();
    testShownWhenPosted();
    testCountedBarLine();
    testLoopWrap();
    shm_unlink(SEQBUS_NAME);
    std::printf("%s: %d checks, %d failed\n", g_fail ? "FAIL" : "PASS", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
