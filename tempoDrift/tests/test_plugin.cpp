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
    std::printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
