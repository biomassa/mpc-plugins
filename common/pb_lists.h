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

}  // namespace pbl
