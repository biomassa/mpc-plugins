// Tests of common/rel_knob.h: clicks both ways, two clicks in one pass, the reset near the ends after 1 s, a loaded value.
#include "../rel_knob.h"
#include <cstdio>
#include <initializer_list>

static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { ++fails; std::printf("FAIL %d: %s\n", __LINE__, msg); } } while (0)

int main()
{
    for (float dt : {0.01f, 64.0f / 48000.0f})   // a control thread's tick, an audio block
    {
        relk::Knob k; float d; bool c; int sum = 0; float v = 0.5f;
        auto to = [&](float x) { v = x; const int n = k.turn(v, dt, &d, &c); sum += n; return n; };
        CHECK(to(0.5f) == 0, "the first value is no turn");
        for (int i = 1; i <= 10; ++i) CHECK(to(0.5f + i / 128.0f) == 1, "a click up");
        CHECK(to(0.5f + 9 / 128.0f) == -1, "the first click back is down, though the value is above 0.5");
        CHECK(to(0.5f + 6 / 128.0f) == -3 && d == -3 / 128.0f, "3 clicks in one pass count 3");
        auto wait = [&](float sec) { bool any = false; for (float t = 0; t < sec; t += dt) { CHECK(k.turn(v, dt, &d, &c) == 0, "no turn"); if (c) { any = true; v = 0.5f; } } return any; };
        CHECK(!wait(3.0f), "near the middle it stays where the MPC put it");
        to(0.5f + 52 / 128.0f);
        CHECK(!wait(0.9f), "no reset before 1 s");
        CHECK(wait(0.2f), "reset after 1 s near the end");
        CHECK(to(0.5f + 51 / 128.0f) == -1, "the MPC did not take the 0.5 over");
        CHECK(wait(1.1f), "reset again");
        CHECK(to(0.5f - 1 / 128.0f) == -1, "the MPC took the 0.5 over");
        k.seed(0.9f);
        CHECK(to(0.9f) == 0, "a loaded value is no turn");
        CHECK(to(0.9f + 1 / 128.0f) == 1, "and the next click counts from it");
    }
    std::printf(fails ? "rel_knob: %d FAILED\n" : "rel_knob: all passed\n", fails);
    return fails ? 1 : 0;
}
