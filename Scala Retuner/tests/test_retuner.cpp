// Unit tests for Scala Retuner (runs on the Mac/Linux build machine, no ALSA needed).
// Build + run: see tests/run.sh
#define SCALA_RETUNER_TEST 1
#define private public   // the 1.3 list tests read the lists and lit rows
#include "../src/ScalaRetuner.cpp"
#undef private

#include <cstdio>

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++g_fail; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static const double kRange = 24.0;

// Pitch (MIDI, fractional) the target will play for a table entry, under the given curve.
static double played(const scala::RetuneTable& t, int key, bool opx)
{
    const int b = scala::bendFor(t, key, 0.0f);
    double semis = b >= 0 ? b / (opx ? 8064.0 : 8192.0) * kRange : b / 8192.0 * kRange;
    if (opx && b >= 0 && b / 8064.0 > 1.0) semis = kRange;
    return t.note[key] + semis;
}

static void waitWorker() { std::this_thread::sleep_for(std::chrono::milliseconds(30)); }

// 1.3: the knob value (list entry 1-64) of a file in the Scale / Mapping list, or -1
static int indexOf(ScalaRetuner& p, int param, const char* name)
{
    const int e = scales::find(param == kScale ? p.scales_ : p.maps_, name);
    return e < 0 ? -1 : e + 1;
}
// a test file (tests/Scales, the shared folder of the tests via MPC_SCALES_DIR)
static std::string fixture(const char* name) { return rt::sharedScalesDir() + "/" + name; }
static std::string text(ScalaRetuner& p, int i) { std::string s; p.formatValue(i, 0.0f, s); return s; }

static std::vector<std::array<uint8_t, 3>> takeLog(ScalaRetuner& p)
{
    waitWorker();
    std::lock_guard<std::mutex> l(p.testMutex_);
    auto v = p.testLog_;
    p.testLog_.clear();
    return v;
}

static void sendMidi(ScalaRetuner& p, std::vector<mpc::MidiEvent> ev)
{
    float l[64] = {}, r[64] = {};
    float* outs[2] = {l, r};
    mpc::ProcessContext ctx;
    ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = 64;
    ctx.midi = ev.data(); ctx.numMidiEvents = (int)ev.size();
    p.process(ctx);
}

int main()
{
    // --- 1. Pure math --------------------------------------------------------------------
    {
        std::string text; scala::Scale s;
        CHECK(mpc::readTextFile(fixture("ji_7.scl"), text) && scala::parseScl(text, s), "ji_7 parse");
        CHECK(s.size() == 7, "ji_7 size %d", s.size());
        CHECK(std::fabs(s.cents[1] - 1200 * std::log2(10.0 / 9.0)) < 1e-9, "ji_7 10/9");
        CHECK(std::fabs(s.cents[7] - 1200) < 1e-9, "ji_7 period");

        scala::Mapping m = scala::linearMapping(60, 0);
        scala::RetuneTable t;
        for (int curve = 0; curve < 2; ++curve)
        {
            scala::buildTable(s, m, 24, 24, (scala::BendCurve)curve, 2, t);
            double worst = 0;
            for (int k = 0; k < 128; ++k)
            {
                const int off = k - 60, q = scala::detail::floorDiv(off, 7), r = off - q * 7;
                const double want = 60 + (q * 1200 + s.cents[(size_t)r]) / 100.0;
                if (want < -0.5 || want > 127.49) { CHECK(t.note[k] == -1, "ji_7 key %d should be off", k); continue; }
                worst = std::max(worst, std::fabs(played(t, k, curve == 1) - want) * 100);
            }
            CHECK(worst < 0.35, "ji_7 curve %d worst error %.3f cents", curve, worst);
            std::printf("ji_7 linear, curve %s: worst error %.3f cents\n", curve ? "OPx-4" : "Symmetric", worst);
        }

        CHECK(mpc::readTextFile(fixture("22edo.scl"), text) && scala::parseScl(text, s), "22edo parse");
        scala::buildTable(s, scala::linearMapping(60, 0), 24, 24, scala::BendCurve::Symmetric, 2, t);
        double worst = 0;
        for (int k = 0; k < 128; ++k)
        {
            const double want = 60 + (k - 60) * 12.0 / 22.0;
            if (t.note[k] < 0) continue;
            worst = std::max(worst, std::fabs(played(t, k, false) - want) * 100);
        }
        CHECK(worst < 0.35, "22edo worst %.3f", worst);
        std::printf("22edo linear: worst error %.3f cents, key 61 -> note %d bend %d\n", worst, t.note[61], scala::bendFor(t, 61, 0));

        // Small bend ranges give finer steps.
        scala::buildTable(s, scala::linearMapping(60, 0), 2, 2, scala::BendCurve::Symmetric, 2, t);
        CHECK(t.note[61] == 61 && std::abs(scala::bendFor(t, 61, 0) - std::lround(-45.4545 / 200 * 8192)) <= 1, "22edo range 2: %d %d", t.note[61], scala::bendFor(t, 61, 0));

        // In Bend in scale steps: 22edo, 2 steps, range 24
        scala::buildTable(s, scala::linearMapping(60, 0), 24, 24, scala::BendCurve::Symmetric, 2, t);
        auto wheelPitch = [&](int key, float w) { int b = scala::bendFor(t, key, w); return t.note[key] + b / 8192.0 * 24; };
        CHECK(std::fabs(wheelPitch(60, 1.0f) - (60 + 2 * 12.0 / 22)) < 0.004, "wheel up = key+2 steps: %f", wheelPitch(60, 1.0f));
        CHECK(std::fabs(wheelPitch(60, -1.0f) - (60 - 2 * 12.0 / 22)) < 0.004, "wheel down = key-2 steps");
        CHECK(std::fabs(wheelPitch(61, 0.5f) - (60 + 2 * 12.0 / 22)) < 0.004, "half wheel = 1 step");
        scala::Scale j7; std::string jt;
        mpc::readTextFile(fixture("ji_7.scl"), jt); scala::parseScl(jt, j7);
        scala::buildTable(j7, scala::linearMapping(60, 0), 24, 24, scala::BendCurve::Symmetric, 1, t);
        CHECK(std::fabs(wheelPitch(60, 1.0f) - (60 + 1200 * std::log2(10.0 / 9) / 100)) < 0.004, "ji_7 wheel up = 10/9");
        scala::buildTable(j7, scala::linearMapping(60, 0), 24, 24, scala::BendCurve::Symmetric, 0, t);
        CHECK(scala::bendFor(t, 60, 1.0f) == 0, "In Bend 0 ignores the wheel");

        // Root tune and a .kbm
        scala::buildTable(s, scala::linearMapping(57, 50), 24, 24, scala::BendCurve::Symmetric, 2, t);
        CHECK(std::fabs(played(t, 57, false) - 57.5) < 0.004, "root tune");
        scala::Scale s31; scala::Mapping k31;
        CHECK(mpc::readTextFile(fixture("31-edo.scl"), text) && scala::parseScl(text, s31), "31 parse");
        CHECK(mpc::readTextFile(fixture("31edo.kbm"), text) && scala::parseKbm(text, k31), "kbm parse");
        scala::buildTable(s31, k31, 24, 24, scala::BendCurve::Symmetric, 2, t);
        CHECK(std::fabs(played(t, 60, false) - 60) < 0.004 && std::fabs(played(t, 91, false) - 72) < 0.004 &&
              std::fabs(played(t, 61, false) - (60 + 12.0 / 31)) < 0.004, "31edo kbm");

        // bad input
        CHECK(!scala::parseScl("! x\nfoo\n3\n100.\n", s), "short scale rejected");
        CHECK(!scala::parseScl("", s), "empty rejected");
    }

    // --- 2. The plugin: lists, routing, rotation, state ---------------------------------
    {
        ScalaRetuner p;
        p.internalSetSampleRate(44100); p.internalSetBlockSize(64); p.internalResume();
        takeLog(p);
        const int i22 = indexOf(p, kScale, "22edo");
        CHECK(i22 >= 0, "22edo listed");
        CHECK(indexOf(p, kMapping, "31edo") == 2, "kbm listed after Linear");
        CHECK(p.getInt(kScale) == 1 && text(p, kScName) == "12-EDO" && text(p, kMpName) == "Linear", "default: the built-in 12-EDO, Linear");
        CHECK(p.scales_.size() == 4 && p.scales_[0].path.empty() && indexOf(p, kScale, "12-edo") == -1, "the folder's 12-edo.scl is not listed twice");

        // 12-edo: identity, bend 0 (sent once per channel since the channel's bend is unknown)
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 64, 100)});
        auto log = takeLog(p);
        CHECK(log.size() == 2 && log[0][0] == 0xE0 && log[0][1] == 0 && log[0][2] == 64 && log[1][0] == 0x90 && log[1][1] == 64,
              "12-edo passthrough: %zu msgs", log.size());

        p.set(kScale, (float)i22); p.set(kVoices, 3); waitWorker();
        sendMidi(p, {mpc::MidiEvent::noteOff(0, 64)});
        takeLog(p);
        // three notes go to three channels; channel 0 was released longest ago, so it is reused last
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 60, 100), mpc::MidiEvent::noteOn(0, 61, 100), mpc::MidiEvent::noteOn(0, 62, 100)});
        log = takeLog(p);
        std::vector<int> chans;
        for (auto& m : log) if ((m[0] & 0xF0) == 0x90) chans.push_back(m[0] & 15);
        CHECK(chans.size() == 3 && chans[0] != chans[1] && chans[1] != chans[2] && chans[0] != chans[2], "3 voices on 3 channels");
        // bend always precedes its note on the same channel
        for (size_t i = 0; i + 1 < log.size(); ++i)
            if ((log[i + 1][0] & 0xF0) == 0x90 && (log[i][0] & 0xF0) == 0xE0) CHECK((log[i][0] & 15) == (log[i + 1][0] & 15), "bend/note channel");
        // 4th note steals the oldest (key 60)
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 63, 100)});
        log = takeLog(p);
        CHECK(!log.empty() && (log[0][0] & 0xF0) == 0x80 && (log[0][0] & 15) == chans[0], "steal oldest");
        sendMidi(p, {mpc::MidiEvent::noteOff(0, 61), mpc::MidiEvent::noteOff(0, 60)});
        log = takeLog(p);
        CHECK(log.size() == 1 && (log[0][0] & 15) == chans[1], "off for 61 only (60 was stolen): %zu", log.size());
        // the next free channel is the one released longest ago = chans[1]
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 70, 100)});
        log = takeLog(p);
        CHECK(!log.empty() && (log.back()[0] & 15) == chans[1], "reuse longest-released channel");
        // all notes off
        sendMidi(p, {mpc::MidiEvent::cc(0, 123, 0)});
        log = takeLog(p);
        { int offs = 0, ccs = 0; for (auto& m : log) { if ((m[0] & 0xF0) == 0x80) ++offs; if ((m[0] & 0xF0) == 0xB0 && m[1] == 123) ++ccs; }
          CHECK(offs == 3 && ccs == 3, "all off: 3 note-offs + CC123 on 3 channels: %d %d", offs, ccs); }

        // --- forwarding: 22edo, Voices 3 (channels 0..2), In Bend 2 ---
        auto chOf = [](const std::array<uint8_t, 3>& m) { return m[0] & 15; };
        auto typeOf = [](const std::array<uint8_t, 3>& m) { return m[0] & 0xF0; };
        sendMidi(p, {mpc::MidiEvent::cc(0, 1, 77)});
        log = takeLog(p);
        CHECK(log.size() == 3 && typeOf(log[0]) == 0xB0 && log[0][1] == 1 && log[0][2] == 77, "CC1 to 3 channels: %zu", log.size());
        mpc::MidiEvent at; at.size = 2; at.data[0] = 0xD0; at.data[1] = 90;
        sendMidi(p, {at});
        log = takeLog(p);
        CHECK(log.size() == 3 && typeOf(log[0]) == 0xD0 && log[0][1] == 90, "aftertouch to 3 channels");
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 61, 100)});
        log = takeLog(p);
        const int c61 = chOf(log.back());
        mpc::MidiEvent pat; pat.size = 3; pat.data[0] = 0xA0; pat.data[1] = 61; pat.data[2] = 50;
        sendMidi(p, {pat});
        log = takeLog(p);
        CHECK(log.size() == 1 && typeOf(log[0]) == 0xA0 && chOf(log[0]) == c61 && log[0][1] == 61, "poly AT to the note's channel");
        // wheel fully up: key 61 must sound like key 63 (22edo)
        mpc::MidiEvent pb; pb.size = 3; pb.data[0] = 0xE0; pb.data[1] = 0x7F; pb.data[2] = 0x7F;
        mpc::MidiEvent pb0 = pb; pb0.data[1] = 0; pb0.data[2] = 0x40;
        sendMidi(p, {pb0, pb});   // a run of bends: only the last counts
        log = takeLog(p);
        bool found = false;
        for (auto& m : log) if (typeOf(m) == 0xE0 && chOf(m) == c61)
        {
            found = true;
            const int v = (m[1] | (m[2] << 7)) - 8192;
            CHECK(std::fabs(61 + v / 8192.0 * 24 - (60 + 3 * 12.0 / 22)) < 0.004, "wheel up on held note: %d", v);
        }
        CHECK(found, "bend sent to the held note's channel");
        sendMidi(p, {pb0, mpc::MidiEvent::noteOff(0, 61), mpc::MidiEvent::cc(0, 123, 0)});
        takeLog(p);

        // sustain: pedal-held channels stay busy
        sendMidi(p, {mpc::MidiEvent::cc(0, 64, 127), mpc::MidiEvent::noteOn(0, 60, 100), mpc::MidiEvent::noteOff(0, 60)});
        log = takeLog(p);
        int cs = -1;
        for (auto& m : log) if (typeOf(m) == 0x90) cs = chOf(m);
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 62, 100), mpc::MidiEvent::noteOn(0, 64, 100)});
        log = takeLog(p);
        for (auto& m : log) if (typeOf(m) == 0x90) CHECK(chOf(m) != cs, "sustained channel not reused while others are free");
        sendMidi(p, {mpc::MidiEvent::cc(0, 64, 0), mpc::MidiEvent::noteOff(0, 62), mpc::MidiEvent::noteOff(0, 64)});
        takeLog(p);
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 66, 100)});
        log = takeLog(p);
        CHECK(!log.empty() && chOf(log.back()) == cs, "after pedal up, the channel released longest ago is reused");
        sendMidi(p, {mpc::MidiEvent::noteOff(0, 66)});
        takeLog(p);

        // --- ROLL page display parameters (22edo, Voices 3, First Ch 1) ---
        CHECK(std::fabs(p.get(kGrid0 + 1) - 1.0f / 22) < 1e-3, "grid line 2 at 1/22: %f", p.get(kGrid0 + 1));
        CHECK(std::fabs(p.get(kGrid0 + 21) - 21.0f / 22) < 1e-3, "grid line 22 at 21/22");
        CHECK(p.get(kGrid0 + 22) == 0.0f, "unused grid line parked at 0");
        CHECK(std::fabs(p.get(kGridX) - 0.5f) < 1e-6, "grid x");
        // review SR-5: Trace 1-8 are not written any more; the roll's newest column shows the pitch class
        auto newest = [&](int c) { return p.get(kCell0 + (kRollCols - 1) * kNumTraces + c - (p.getInt(kFirstCh) - 1)); };
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 67, 100)});
        log = takeLog(p);
        const int c67 = chOf(log.back());
        const float want = kRollPark + (1 - kRollPark) * 7.0f / 22;
        CHECK(std::fabs(newest(c67) - want) < 1e-3, "roll of key 67 = degree 7: %f vs %f", newest(c67), want);
        for (int i = 0; i < kNumTraces; ++i) CHECK(p.get(kTrace0 + i) == 0.0f, "SR-5: trace %d not written", i);
        std::string txt;
        p.formatValue(kLastDeg, p.get(kLastDeg), txt);
        CHECK(txt == "7\\22", "Last Deg text: %s", txt.c_str());
        p.formatValue(kLastCents, p.get(kLastCents), txt);
        CHECK(txt == "381.8c", "Last Cents text: %s", txt.c_str());
        p.formatValue(kLastOct, p.get(kLastOct), txt);
        CHECK(txt == "Oct +0", "Last Oct text: %s", txt.c_str());
        // wheel full up on a held note: the trace moves 2 steps (In Bend 2)
        mpc::MidiEvent up = pb;
        sendMidi(p, {up});
        takeLog(p);
        CHECK(std::fabs(newest(c67) - (kRollPark + (1 - kRollPark) * 9.0f / 22)) < 1e-3, "the roll follows the wheel");
        sendMidi(p, {pb0, mpc::MidiEvent::noteOff(0, 67)});
        takeLog(p);
        // key 60 - 22 = 38: degree 0, one period down
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 38, 100), mpc::MidiEvent::noteOff(0, 38)});
        takeLog(p);
        p.formatValue(kLastOct, p.get(kLastOct), txt);
        CHECK(txt == "Oct -1", "Last Oct one period down: %s", txt.c_str());

        // --- scrolling roll: a note appears in the newest column, then moves left at each step ---
        {
            const float rp = kRollPark + (1 - kRollPark) * 7.0f / 22;
            sendMidi(p, {mpc::MidiEvent::noteOn(0, 67, 100)});
            log = takeLog(p);
            const int v67 = chOf(log.back()) - (p.getInt(kFirstCh) - 1);
            CHECK(std::fabs(p.get(kCell0 + (kRollCols - 1) * kNumTraces + v67) - rp) < 1e-3, "newest column shows the note");
            sendMidi(p, {mpc::MidiEvent::noteOff(0, 67)});
            // review 2026-12-19: a fixed 400 ms sleep failed 6 of 20 runs on a busy Mac (old code too): wait up to 2 s
            float older = 0;
            for (int w = 0; w < 40 && std::fabs(older - rp) >= 1e-3; ++w)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                older = 0;
                for (int c = 0; c < kRollCols - 1; ++c) older = std::max(older, p.get(kCell0 + c * kNumTraces + v67));
            }
            CHECK(std::fabs(older - rp) < 1e-3, "the note moved into an older column");
            CHECK(p.get(kCell0 + (kRollCols - 1) * kNumTraces + v67) == 0.0f, "newest column empty after note-off");
            CHECK(std::fabs(p.get(kColX0) - 0.5f / kRollCols) < 1e-3, "column 1 x");
            // a note shorter than one step still appears
            sendMidi(p, {mpc::MidiEvent::noteOn(0, 60, 100), mpc::MidiEvent::noteOff(0, 60)});
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            bool seen = false;
            for (int c = 0; c < kRollCols; ++c) for (int v = 0; v < kNumTraces; ++v)
                if (std::fabs(p.get(kCell0 + c * kNumTraces + v) - kRollPark) < 1e-3) seen = true;
            CHECK(seen, "short note captured by the roll");
            takeLog(p);
        }

        // state round trip into a fresh instance whose list may differ
        std::vector<uint8_t> st;
        p.saveExtraState(st);
        ScalaRetuner q;
        q.set(kScale, 1);
        q.loadExtraState(st.data(), st.size());
        waitWorker();
        CHECK(std::memcmp(&q.tableForTest(), &p.tableForTest(), sizeof(scala::RetuneTable)) == 0, "state restores the embedded scale");
        CHECK(q.getInt(kScale) == i22 && q.scLit_ == i22 - 1, "the knob and the lit row follow the saved scale (%d, lit %d)", q.getInt(kScale), q.scLit_);

        // 1.3: the lists
        {
            ScalaRetuner r;
            waitWorker();
            r.set(kScale, 20.0f); waitWorker(); waitWorker();   // past the last entry (4): back to the last one
            CHECK(r.getInt(kScale) == 4 && text(r, kScName) == r.scales_[3].name, "knob past the end: entry 4 (%d %s)", r.getInt(kScale), text(r, kScName).c_str());
            CHECK(r.getInt(kScSel0 + 3) == 1 && r.getInt(kScSel0) == 0, "row 4 lit");
            CHECK(text(r, kScRow0 + 1) == "22edo" && text(r, kMpRow0 + 1) == "31edo", "row texts (%s, %s)", text(r, kScRow0 + 1).c_str(), text(r, kMpRow0 + 1).c_str());
            // a bar piece and a row light moved from outside are put back
            const float bar = r.getNormalised(kScBar0 + 1), sel = r.getNormalised(kScSel0 + 3);
            r.setNormalised(kScBar0 + 1, bar > 0.5f ? 0.1f : 0.9f);
            r.setNormalised(kScSel0 + 3, 0.0f);
            waitWorker(); waitWorker();
            CHECK(r.getNormalised(kScBar0 + 1) == bar && r.getNormalised(kScSel0 + 3) == sel, "moved bar piece / row light put back (%f %f)", r.getNormalised(kScBar0 + 1), r.getNormalised(kScSel0 + 3));
            // a tap on SCALE row 2 (22edo), then on MAPPING row 2 (31edo)
            const float ys = 1.0f - (56.0f * 1 + 26.0f) / flist::padHeight(kScRows), ym = 1.0f - (56.0f * 1 + 26.0f) / flist::padHeight(kMpRows);
            r.set(kScTX, 0.5f); r.set(kScTY, ys); waitWorker(); r.set(kScTX, 0.0f); waitWorker(); r.set(kScTY, 0.0f); waitWorker(); waitWorker();
            CHECK(r.getInt(kScale) == i22 && text(r, kScale) == "22edo", "tap on row 2 picks 22edo (%d %s)", r.getInt(kScale), text(r, kScale).c_str());
            r.set(kMpTX, 0.5f); r.set(kMpTY, ym); waitWorker(); r.set(kMpTX, 0.0f); waitWorker(); r.set(kMpTY, 0.0f); waitWorker(); waitWorker();
            CHECK(r.getInt(kMapping) == 2 && text(r, kMpName) == "31edo" && r.getInt(kMpSel0 + 1) == 1, "tap on MAPPING row 2 picks 31edo (%d %s)", r.getInt(kMapping), text(r, kMpName).c_str());
            // a saved scale that is not in the folder: the name stays, no row lit
            std::vector<uint8_t> s2;
            r.saveExtraState(s2);
            for (size_t i = 8; i + 5 <= s2.size(); ++i)   // the scale name follows "SRT1" + its u32 length
                if (std::memcmp(s2.data() + i, "22edo", 5) == 0) { std::memcpy(s2.data() + i, "gone1", 5); break; }
            ScalaRetuner g;
            waitWorker();
            g.set(kScale, 3.0f); waitWorker();   // as the framework: the knob (entry 3, a file that exists) comes back first
            g.loadExtraState(s2.data(), s2.size());
            waitWorker(); waitWorker();
            bool lit = false;
            for (int k = 0; k < kScRows; ++k) lit |= g.getInt(kScSel0 + k) == 1;
            CHECK(text(g, kScName) == "gone1" && g.scLit_ == -1 && !lit, "missing saved scale: name kept, no row lit (%s, lit %d)", text(g, kScName).c_str(), g.scLit_);
            CHECK(std::memcmp(&g.tableForTest(), &r.tableForTest(), sizeof(scala::RetuneTable)) == 0, "missing saved scale: the saved tuning plays");
            // a tap on the row of the entry the knob shows still loads that file
            const int was = g.getInt(kScale);
            const float yw = 1.0f - (56.0f * (was - 1 - g.scL_.scroll) + 26.0f) / flist::padHeight(kScRows);
            g.set(kScTX, 0.5f); g.set(kScTY, yw); waitWorker(); g.set(kScTX, 0.0f); waitWorker(); g.set(kScTY, 0.0f); waitWorker(); waitWorker();
            CHECK(text(g, kScName) == g.scales_[(size_t)was - 1].name && g.scLit_ == was - 1, "tap on the shown entry loads it (%s)", text(g, kScName).c_str());
        }
    }

    // --- review SR-4 (user 2026-12-19): the lowest free instance number: a reloaded second instance keeps its name ---
    {
        ScalaRetuner* a = new ScalaRetuner;
        ScalaRetuner* b = new ScalaRetuner;
        const std::string nb = b->clientName_;
        delete b;
        ScalaRetuner* c = new ScalaRetuner;
        CHECK(std::string(a->clientName_) == "Scala Retuner" && nb == "Scala Retuner 2" && std::string(c->clientName_) == "Scala Retuner 2",
              "SR-4: names '%s', '%s', reloaded '%s'", a->clientName_, nb.c_str(), c->clientName_);
        delete c; delete a;
    }

    // --- review 2026-12-19, group 1: SR-1, SR-2, SR-3, SR-6, SR-9, SR-14, SR-15, note names ----------------------
    {
        auto typeOf = [](const std::array<uint8_t, 3>& m) { return m[0] & 0xF0; };
        auto chOf = [](const std::array<uint8_t, 3>& m) { return m[0] & 15; };
        auto bendOf = [](const std::array<uint8_t, 3>& m) { return (m[1] | (m[2] << 7)) - 8192; };
        mpc::MidiEvent up; up.size = 3; up.data[0] = 0xE0; up.data[1] = 0x7F; up.data[2] = 0x7F;
        mpc::MidiEvent mid = up; mid.data[1] = 0; mid.data[2] = 0x40;
        const int i22 = indexOf(*new ScalaRetuner, kScale, "22edo");   // (leaked: tests only)

        // SR-1: a tuning change under a held note: the wheel uses the note-on table
        ScalaRetuner p;
        p.set(kScale, (float)i22); p.set(kVoices, 4); waitWorker();
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 67, 100)});
        auto log = takeLog(p);
        const int c = chOf(log.back());
        const scala::RetuneTable old = p.tableForTest();
        p.set(kRootTune, 60.0f); waitWorker(); waitWorker();
        CHECK(p.tableForTest().resid[67] != old.resid[67] || p.tableForTest().note[67] != old.note[67], "SR-1: the tuning changed");
        sendMidi(p, {up});
        log = takeLog(p);
        int got = 99999;
        for (auto& m : log) if (typeOf(m) == 0xE0 && chOf(m) == c) got = bendOf(m);
        CHECK(got == scala::bendFor(old, 67, 1.0f), "SR-1: wheel bend from the note-on table (%d, want %d, new table %d)", got,
              scala::bendFor(old, 67, 1.0f), scala::bendFor(p.tableForTest(), 67, 1.0f));
        sendMidi(p, {mid, mpc::MidiEvent::noteOff(0, 67)});
        takeLog(p);
        p.set(kRootTune, 0.0f); waitWorker(); waitWorker();

        // SR-2: after CC 121 the bend is unknown: the same bend is sent again with the next note on that channel
        p.set(kVoices, 1); waitWorker();
        // key 60 (the root): bend 0, the value the old code assumed after CC 121
        CHECK(scala::bendFor(p.tableForTest(), 60, 0.0f) == 0, "SR-2: key 60 has bend 0");
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 61, 100), mpc::MidiEvent::noteOff(0, 61)});
        takeLog(p);
        sendMidi(p, {mpc::MidiEvent::cc(0, 121, 0)});
        takeLog(p);
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 60, 100), mpc::MidiEvent::noteOff(0, 60)});
        log = takeLog(p);
        bool bendSent = false;
        for (auto& m : log) if (typeOf(m) == 0xE0) bendSent = true;
        CHECK(bendSent, "SR-2: bend sent again after CC 121");

        // SR-14: reset() only asks; process() releases the held notes at its next block
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 62, 100)});
        takeLog(p);
        p.reset();
        log = takeLog(p);
        CHECK(log.empty(), "SR-14: reset() sends nothing itself (%d)", (int)log.size());
        sendMidi(p, {});
        log = takeLog(p);
        bool off = false;
        for (auto& m : log) if (typeOf(m) == 0x80 || (typeOf(m) == 0x90 && m[2] == 0)) off = true;
        CHECK(off, "SR-14: the next block releases the held note");

        // SR-3: a full ring: All Notes Off to the channels that sounded, the held notes forgotten
        p.set(kVoices, 16); waitWorker();
        sendMidi(p, {mpc::MidiEvent::noteOn(0, 64, 100)});
        log = takeLog(p);
        const int ch = chOf(log.back());
        std::vector<mpc::MidiEvent> flood;
        for (int k = 0; k < 600; ++k) flood.push_back(mpc::MidiEvent::cc(0, 1, k & 0x7F));   // 600 x 16 channels > 4096
        { std::lock_guard<std::mutex> l(p.testMutex_); sendMidi(p, flood); }   // the MIDI thread waits on the log: the ring fills
        waitWorker();
        sendMidi(p, {});
        log = takeLog(p);
        bool anOff = false;
        for (auto& m : log) if (typeOf(m) == 0xB0 && m[1] == 123 && chOf(m) == ch) anOff = true;
        CHECK(p.drops_ == 1 && anOff, "SR-3: overflow -> All Notes Off on the sounding channel (drops %d)", p.drops_);
        sendMidi(p, {mpc::MidiEvent::noteOff(0, 64)});
        log = takeLog(p);
        CHECK(log.empty(), "SR-3: the forgotten note sends no note-off (%d)", (int)log.size());

        // SR-6: the roll stops when it shows nothing; a note starts it again (960 BPM: 15.6 ms steps)
        {
            float l[64] = {}, r[64] = {};
            float* outs[2] = {l, r};
            mpc::ProcessContext ctx;
            ctx.outputs = outs; ctx.numOutputs = 2; ctx.numFrames = 64;
            ctx.transport.tempoValid = true; ctx.transport.bpm = 960.0;
            p.process(ctx);
            std::this_thread::sleep_for(std::chrono::milliseconds(600));   // > 16 steps: the roll is empty
            const int s1 = p.rollSteps_.load();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(p.rollSteps_.load() == s1, "SR-6: no roll steps while it is empty (%d)", p.rollSteps_.load() - s1);
            sendMidi(p, {mpc::MidiEvent::noteOn(0, 65, 100)});
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(p.rollSteps_.load() > s1 + 5, "SR-6: a note starts the roll (%d)", p.rollSteps_.load() - s1);
            sendMidi(p, {mpc::MidiEvent::noteOff(0, 65)});
            takeLog(p);
        }

        // note names: the MPC's (60 = C3)
        std::string nm;
        p.formatValue(kRoot, 60.0f, nm);
        CHECK(nm == "C3 (60)", "Root name: %s", nm.c_str());

        // SR-15: the worker's own Scale / Mapping knob moves do not ask for another rebuild
        p.dirty_.store(false);
        ScalaRetuner::tlWorker_ = true;
        p.parameterChanged(kScale, 2.0f);
        ScalaRetuner::tlWorker_ = false;
        CHECK(!p.dirty_.load(), "SR-15: the worker's own knob move is not a change");
        p.parameterChanged(kScale, 2.0f);
        CHECK(p.dirty_.load(), "SR-15: a knob move from elsewhere rebuilds");
        waitWorker();

        // SR-9: with the threads stopped: a value outside 0..1 is reported once, not on every pass
        p.quit_.store(true); p.wake_.post(); p.wakeMidi_.post();
        p.worker_.join(); p.midi_.join();
        p.setDisplay(kGrid0, 1.5f);
        const int n1 = p.notifyPending_;
        for (int k = 0; k < kNumParams; ++k) p.toNotify_[k] = false;
        p.notifyPending_ = 0;
        p.setDisplay(kGrid0, 1.5f);
        CHECK(n1 >= 0 && p.notifyPending_ == 0, "SR-9: a clamped value is not reported again (%d)", p.notifyPending_);
    }

    std::printf(g_fail ? "%d FAILED\n" : "all tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
