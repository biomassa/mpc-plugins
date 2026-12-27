// fake_inserts.h - the insert functions of a fake paramBridge (API 10) for the plugins' tests.
#pragma once
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "../param_bridge_api.h"
namespace fakefx {
struct Fx { std::string name; int np = 0; };
inline std::map<std::pair<int, int>, Fx> g_fx;                       // (track, insert 1-4) -> effect
inline int g_normal = 0;                                             // normal tracks; after them:
inline std::vector<std::pair<std::string, std::string>> g_masters;   // type, name
inline int (*g_info)(int, char*, int, char*, int) = nullptr;
inline int inst(int insert, const std::string& name)
{
    uint32_t h = 2166136261u;
    for (char c : name) h = (h ^ (uint8_t)c) * 16777619u;
    return (int)(0x40000000u | ((uint32_t)(insert - 1) << 28) | ((h ^ (h >> 28)) & 0x0fffffffu));
}
inline int countAll() { return g_normal + (int)g_masters.size(); }
inline int any(int t, char* ty, int tl, char* nm, int nl, uint64_t* uid)
{
    if (t < 1 || t > countAll()) return -1;
    if (t <= g_normal)
    {
        char pn[64];
        if (ty && g_info) g_info(t, ty, tl, pn, sizeof pn);
        if (nm) std::snprintf(nm, (size_t)nl, "Track %d", t);
    }
    else
    {
        const auto& m = g_masters[(size_t)(t - g_normal - 1)];
        if (ty) std::snprintf(ty, (size_t)tl, "%s", m.first.c_str());
        if (nm) std::snprintf(nm, (size_t)nl, "%s", m.second.c_str());
    }
    if (uid) *uid = 1000u + (uint64_t)(t <= g_normal ? t : 500 + t - g_normal);
    return 0;
}
inline int name8(int t, char* nm, int nl, uint64_t* uid) { return t <= g_normal ? any(t, nullptr, 0, nm, nl, uid) : -1; }
inline int info(int t, int n, char* nm, int nl, int* in)
{
    const auto it = g_fx.find({t, n});
    if (it == g_fx.end()) return -1;
    if (nm) std::snprintf(nm, (size_t)nl, "%s", it->second.name.c_str());
    if (in) *in = inst(n, it->second.name);
    return it->second.np;
}
inline int pname(int t, int n, int i, char* out, int len)
{
    const int np = info(t, n, nullptr, 0, nullptr);
    if (i < 0 || i >= np) return -1;
    std::snprintf(out, (size_t)len, "FxPar %d", i);
    return 0;
}
inline int pauto(int, int, int i) { return i == 1 ? 0 : 1; }   // parameter 1 cannot be automated
// does paramBridge act on this inst now?
inline bool live(int t, int in) { int now = 0; return PB_INST_IS_INSERT(in) && info(t, PB_INSERT_OF(in), nullptr, 0, &now) >= 0 && now == in; }
inline PbApi make(PbApi a, int normal)
{
    g_normal = normal; g_info = a.track_info; g_fx.clear(); g_masters.clear();
    a.version = 10;
    a.track_name = name8; a.track_count_all = countAll; a.track_any = any;
    a.insert_info = info; a.insert_param_name = pname; a.insert_param_automatable = pauto;
    return a;
}
} // namespace fakefx
