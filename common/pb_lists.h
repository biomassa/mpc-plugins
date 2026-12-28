// Which MPC parameters a plugin offers as targets on drum and keygroup tracks (paramBridge API 9 safe lists).
// MIT licence, see LICENSE in the repository root.
//
// paramBridge 9 refuses reads and writes of ids outside its lists (a read of an unlisted id once crashed the MPC
// app, review PB-15 / 2026-12-20). The lists hold only what the MPC's own menus offer and a test on the MPC showed
// working (notes/mpc-plugins/reverse-map-2026-12-20.tsv). A plugin's PARAM list offers the same ids, so it never
// shows a target that paramBridge would refuse. With an older paramBridge (no lists) the plugins keep their old lists.
#pragma once
#include <cstring>
#include <string>
#include "param_bridge_api.h"

namespace pbl {

// paramBridge has the lists (API 9)
inline bool safeLists(const PbApi* pb) { return pb && pb->version >= 9 && pb->param_flags; }

// id may be a target on this track type and target: inst 0..127 a pad (drum) or keygroup, PB_INST_PROG the program.
// Other track types and targets: not limited here.
inline bool ok(const PbApi* pb, const char* ty, int inst, int id)
{
    if (!safeLists(pb)) return true;
    const bool drum = std::string(ty) == "drum", kg = std::string(ty) == "keygroup";
    if (!drum && !kg) return true;
    const int f = pb->param_flags(id);
    if (f < 0) return false;
    if (inst == PB_INST_PROG) return (f & (drum ? PB_PF_PROG_DRUM_OK : PB_PF_PROG_KEYGROUP_OK)) != 0;
    if (inst >= 0 && inst < 128) return (f & (drum ? PB_PF_PAD_OK : PB_PF_KEYGROUP_OK)) != 0;
    return false;
}

// The program parameters of a drum / keygroup track, ascending id: add(id, name) for each one in the list
template <class F> void progList(const PbApi* pb, const char* ty, F add)
{
    for (int id = 0; id < 4096; ++id)
        if (ok(pb, ty, PB_INST_PROG, id))
        {
            char nm[96] = {0};
            pb->param_name(id, nm, sizeof nm, nullptr, nullptr);
            add(id, nm[0] && !std::strchr(nm, '%') ? std::string(nm) : "id " + std::to_string(id));
        }
}

// ---- CV tracks (user 2026-12-28): the 8 CV jacks of the MPC, "CV Out 1" to "CV Out 8", program level ----
constexpr int kCvOut1 = 1417, kCvOuts = 8;
inline bool isCvOut(int inst, int id) { return inst == PB_INST_PROG && id >= kCvOut1 && id < kCvOut1 + kCvOuts; }

// The PARAM list of a CV track: add(id, name) for the 8 outputs, the two of each socket together as on the MPC's panel
// (1 5, 2 6, 3 7, 4 8; user 2026-12-29), then for own, the target that LEARN gave the slot, if it is another parameter of
// the track (own < 0: none)
template <class F> void cvList(const PbApi* pb, int own, F add)
{
    auto name = [&](int id, const std::string& other) {
        char nm[96] = {0};
        if (pb && pb->version >= 3) pb->param_name(id, nm, sizeof nm, nullptr, nullptr);
        return nm[0] && !std::strchr(nm, '%') ? std::string(nm) : other;
    };
    for (int k = 0; k < kCvOuts / 2; ++k)
        for (int o : {k, k + 4}) add(kCvOut1 + o, name(kCvOut1 + o, "CV Out " + std::to_string(o + 1)));
    if (own >= 0 && !isCvOut(PB_INST_PROG, own)) add(own, name(own, "id " + std::to_string(own)));
}

}  // namespace pbl
