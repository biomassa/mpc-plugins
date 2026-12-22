// mpc_qlink.h - a Q-Link as the MPC One G2 turns it, for the plugin tests (measured, common/rel_knob.h): the MPC counts
// on its own copy of the value, 1/128 per click, and does not take over what the plugin writes, unless adopt() says so.
//
// SPDX-License-Identifier: MIT
#ifndef BLACKDINGUS_MPC_QLINK_H
#define BLACKDINGUS_MPC_QLINK_H

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>

namespace mpcq {

template <class P> struct Qlink
{
    P& p;
    std::function<void()> pass;   // the plugin runs one knob pass
    std::map<int, float> c;       // the MPC's own values
    Qlink(P& plug, std::function<void()> f) : p(plug), pass(std::move(f)) {}
    void click(int h, int n, bool run = true)
    {
        float& v = c.try_emplace(h, p.getNormalised(h)).first->second;
        for (int k = 0; k < std::abs(n); ++k)
        {
            v = std::max(0.0f, std::min(1.0f, v + (n > 0 ? 1.0f : -1.0f) / 128.0f));
            p.setNormalised(h, v);
            if (run && (k % 2 == 1 || k + 1 == std::abs(n))) pass();   // sometimes 2 clicks reach one pass
        }
    }
    void adopt(int h) { c[h] = p.getNormalised(h); }
};

// A turn up and a turn back: knob h moves read() by unit per click, both ways, without a pause between them. With
// still (the plugin's passes of more than 1 s): also 52 clicks up, a rest (the knob goes back to 0.5), 52 down, with an
// MPC that takes the 0.5 over and one that does not. Returns true if all is right; prints what is not.
template <class P>
bool upAndBack(Qlink<P>& q, int h, const std::function<int()>& read, int unit, int up, int back, const std::function<void()>& still, const char* name)
{
    bool ok = true;
    auto want = [&](int v, const char* what) { const int g = read(); if (g != v) { ok = false; std::printf("   %s: %s: %d, should be %d\n", name, what, g, v); } };
    const int s0 = read();
    q.click(h, up); want(s0 + up * unit, "up");
    q.click(h, -back); want(s0 + (up - back) * unit, "back without a pause");
    q.click(h, back - up); want(s0, "at the start again");
    if (!still) return ok;
    for (int adopt = 0; adopt < 2; ++adopt)
    {
        q.click(h, 52); want(s0 + 52 * unit, "52 up");
        still(); want(s0 + 52 * unit, "still");
        if (q.p.getNormalised(h) != 0.5f) { ok = false; std::printf("   %s: not back at 0.5 after 1 s\n", name); }
        if (adopt) q.adopt(h);
        q.click(h, -52); want(s0, adopt ? "52 down, 0.5 taken over" : "52 down, 0.5 not taken over");
    }
    return ok;
}

} // namespace mpcq
#endif
