// rel_knob.h - a Q-Link knob that steps something (a list row, a page, a target): the clicks of a turn, from the value
// the MPC sends.
//
// SPDX-License-Identifier: MIT
//
// Measured on the MPC One G2: the MPC turns a Q-Link on its own copy of the parameter value, 1/128 per click, and does
// not take over what the plugin writes while the knob turns (sometimes not even seconds later). So a knob that the
// plugin puts back to 0.5 after each step counts wrong: 10 clicks up and then 4 down moved a list 14 rows up.
//
// So the turn is the change from the last value the MPC sent, and the parameter stays where the MPC put it. Only near
// its ends (more than kEdge from 0.5) and after kStill seconds without a turn does it go back to 0.5. The next value
// then counts from the base that gives the smaller step: the MPC's old value (it did not take the 0.5 over) or 0.5 (it
// did). One turn without a pause moves at most about 64 clicks from the middle.
//
// The parameter must be continuous or have a fine range (0 to 1000), with 0.5 as its middle. No threads, no allocation.

#ifndef BLACKDINGUS_REL_KNOB_H
#define BLACKDINGUS_REL_KNOB_H

#include <cmath>

namespace relk {

constexpr float kClick = 1.0f / 128.0f;
constexpr float kEdge = 50.0f * kClick;
constexpr float kStill = 1.0f;   // seconds

struct Knob
{
    float base = 0.5f, old = 0.5f, still = 0.0f;
    bool seen = false, reset = false;

    // the parameter was loaded or set: v is no turn
    void seed(float v) { base = v; still = 0.0f; seen = true; reset = false; }
    // the plugin has just written 0.5 over the value v
    void centred(float v) { old = v; base = 0.5f; still = 0.0f; seen = true; reset = true; }

    // One pass, dt seconds after the last one, v = the parameter's value. Returns the clicks turned since the last pass
    // (0: none, up > 0); *d = the same as a change of the value. *centre: the caller must write 0.5 to the parameter.
    int turn(float v, float dt, float* d, bool* centre)
    {
        *centre = false; *d = 0.0f;
        if (!seen) seed(v);
        if (v == base)
        {
            if (!reset && std::fabs(v - 0.5f) > kEdge && (still += dt) >= kStill) { centred(v); *centre = true; }
            return 0;
        }
        float c = v - base;
        if (reset && std::fabs(v - old) < std::fabs(c)) c = v - old;
        base = v; still = 0.0f; reset = false;
        if (c == 0.0f) return 0;   // the MPC sent its old value again
        *d = c;
        const int n = (int)std::lround(c / kClick);
        return n != 0 ? n : (c > 0.0f ? 1 : -1);
    }
};

} // namespace relk

#endif
