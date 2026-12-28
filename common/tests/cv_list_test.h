// cv_list_test.h - the PARAM list of a CV track (user 2026-12-28), the same checks for each plugin with an ASSIGN panel:
// the 8 CV outputs, a learned parameter that is not one of them, the search, and Q-Link 15 on MATRIX.
#pragma once
#include <array>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#include "../param_bridge_api.h"
#include "../search_kbd.h"

namespace fakecv {
constexpr int kTrack = 2, kOther = 1500;   // track 2 is a CV track; "Track Volume": a parameter of it that is not a CV Out
inline int count() { return 3; }
inline int info(int t, char* ty, int tl, char* pn, int pl)
{
    if (t < 1 || t > 3) return -1;
    std::snprintf(ty, (size_t)tl, "%s", t == 1 ? "drum" : "cv");
    if (pl > 0) pn[0] = 0;
    return 0;
}
inline int name(int id, char* o, int n, int*, int*)
{
    if (id >= 1417 && id <= 1424) { std::snprintf(o, (size_t)n, "CV Out %d", id - 1416); return 0; }
    if (id >= 1565 && id <= 1572) { std::snprintf(o, (size_t)n, "CV Out %d", id - 1556); return 0; }   // 9-16: no jacks on the G2
    if (id == kOther) { std::snprintf(o, (size_t)n, "Track Volume"); return 0; }
    return -1;
}
// API 6 of a plugin's fake, with these tracks and names (keys by track number: no track_name)
inline PbApi make(PbApi a) { a.version = 6; a.track_count = count; a.track_info = info; a.param_name = name; return a; }

struct Hooks
{
    std::function<std::vector<std::string>()> names;    // the list without [none]
    std::function<std::string()> amber;                 // the lit row's text
    std::function<void(int)> pick;                      // row k (0 = [none]) of the whole list
    std::function<std::array<int, 3>()> target;         // track, paramBridge inst, id ({0, 0, 0}: none)
    std::function<void(int)> learn;                     // LEARN gets this id on kTrack
    std::function<void(int)> key;                       // a tap on key i of the search keyboard (skbd::keyBox)
    std::function<void(int)> step;                      // Q-Link 15 on the MATRIX row, +-1; empty: no MATRIX
    std::function<void(bool, const std::string&)> check;
};
inline std::string join(const std::vector<std::string>& v) { std::string s; for (auto& x : v) s += (s.empty() ? "" : "|") + x; return s; }
// the plugin shows the CV track in its panel, the slot has no target
inline void test(const Hooks& h)
{
    // the two outputs of a socket together (user 2026-12-29)
    const std::string outs = "CV Out 1|CV Out 5|CV Out 2|CV Out 6|CV Out 3|CV Out 7|CV Out 4|CV Out 8";
    auto is = [&](int id) { const auto t = h.target(); return t[0] == kTrack && t[1] == PB_INST_PROG && t[2] == id; };
    auto at = [&] { const auto t = h.target(); return " (" + std::to_string(t[0]) + " " + std::to_string(t[1]) + " " + std::to_string(t[2]) + ", lit '" + h.amber() + "', list " + join(h.names()) + ")"; };
    h.check(join(h.names()) == outs, "CV list: the outputs, socket by socket" + at());
    h.check(h.amber() == "[none]", "CV list: no target: [none] is lit" + at());
    h.pick(5);
    h.check(is(1419) && h.amber() == "CV Out 3", "CV list: row 5 picks CV Out 3" + at());
    if (h.step)
    {
        h.step(1);
        h.check(is(1423), "CV list: Q-Link 15 up: CV Out 7" + at());
        h.step(1);
        h.check(is(1420), "CV list: Q-Link 15 again: CV Out 4" + at());
        for (int k = 0; k < 9; ++k) h.step(-1);
        h.check(is(1417), "CV list: Q-Link 15 stops at CV Out 1" + at());
        for (int k = 0; k < 10; ++k) h.step(1);
        h.check(is(1424), "CV list: Q-Link 15 stops at CV Out 8" + at());
    }
    h.key(27); h.key(2);   // 123, "3"
    h.check(join(h.names()) == "CV Out 3", "CV list: the search finds an output" + at());
    h.pick(1);
    h.check(is(1419), "CV list: a pick from the search" + at());
    h.key(29);   // CLEAR
    h.check(join(h.names()) == outs, "CV list: whole again after CLEAR" + at());
    h.learn(kOther);
    h.check(is(kOther) && join(h.names()) == outs + "|Track Volume" && h.amber() == "Track Volume", "CV list: a learned parameter that is no CV Out: a lit row at the end" + at());
    h.pick(1);
    h.check(is(1417) && join(h.names()) == outs && h.amber() == "CV Out 1", "CV list: another pick: that row goes" + at());
    h.learn(1421);
    h.check(is(1421) && join(h.names()) == outs && h.amber() == "CV Out 5", "CV list: LEARN of CV Out 5: no extra row" + at());
    h.pick(0);
    h.check(h.target()[0] == 0 && h.amber() == "[none]", "CV list: [none] clears" + at());
    h.pick(8);   // the caller goes on with CV Out 8
    h.check(is(1424), "CV list: CV Out 8" + at());
}
}  // namespace fakecv
