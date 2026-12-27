// insert_targets.h - insert effects as targets (paramBridge API 10; user 2026-12-26).
//
// SPDX-License-Identifier: MIT
//
// A target keeps its track field (a key, track_keys.h) and its inst field. For an insert effect inst holds a CODE
// (512..639, it fits an int16). This table maps each code to paramBridge's inst value, which names the insert (1-4) AND
// the effect (by its name), and to the effect's name for the texts. The table is saved with the project.
// paramBridge does nothing on such a target while another effect (or none) is in that insert, so a changed insert is safe
// at once; present() tells a plugin when the effect is there, for the "? <effect>" text and to send again when it is back.
//
// Threads: pb() from any thread (atomics only). codeFor(), nameOf(), save(), load(), clear(): any thread (a short mutex, no
// allocation in codeFor()). The rest: the plugin's control / worker thread (paramBridge may block).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "param_bridge_api.h"

namespace fxt {

constexpr int kBase = 512, kCodes = 128;   // codes 512..639
constexpr int kName = 48;
constexpr int kKnobFirst = 130;            // the TARGET knob: 0-127 pad / keygroup, 128 Prog, 129 Plug, 130-133 Insert 1-4
constexpr int kKnobLast = 133;

inline bool isCode(int inst) { return inst >= kBase && inst < kBase + kCodes; }
inline bool api(const PbApi* pb) { return pb && pb->version >= 10 && pb->insert_info; }

class Table
{
public:
    Table() { for (auto& v : v_) v.store(0, std::memory_order_relaxed); }
    // paramBridge's inst of a stored inst: itself, or the insert of a code (-1: an unknown code, never a target).
    int pb(int inst) const
    {
        if (!isCode(inst)) return inst;
        const int v = v_[inst - kBase].load(std::memory_order_acquire);
        return v ? v : -1;
    }
    int insertOf(int inst) const { const int v = pb(inst); return isCode(inst) && v > 0 ? PB_INSERT_OF(v) : 0; }   // 1..4, 0 = not an insert
    std::string nameOf(int inst) const
    {
        if (!isCode(inst)) return std::string();
        std::lock_guard<std::mutex> l(m_);
        return name_[inst - kBase];
    }
    // The stored inst for paramBridge's inst: itself, or the code of this insert and effect (made if new). 0 codes left: -1.
    int codeFor(int pbInst, const char* name)
    {
        if (!PB_INST_IS_INSERT(pbInst)) return pbInst;
        std::lock_guard<std::mutex> l(m_);
        int k = -1;
        for (int i = 0; i < kCodes; ++i)
        {
            const int v = v_[i].load(std::memory_order_relaxed);
            if (v == pbInst) return kBase + i;
            if (!v && k < 0) k = i;
        }
        if (k < 0) return -1;
        std::snprintf(name_[k], kName, "%s", name ? name : "");
        v_[k].store(pbInst, std::memory_order_release);
        return kBase + k;
    }
    // Format: 'F','X',1, count, then per code: index (1 byte), paramBridge's inst (4 bytes), name length (1 byte), name.
    void save(std::vector<uint8_t>& o) const
    {
        std::lock_guard<std::mutex> l(m_);
        o.push_back('F'); o.push_back('X'); o.push_back(1);
        int n = 0;
        for (const auto& v : v_) n += v.load(std::memory_order_relaxed) ? 1 : 0;
        o.push_back((uint8_t)n);
        for (int i = 0; i < kCodes; ++i)
        {
            const int v = v_[i].load(std::memory_order_relaxed);
            if (!v) continue;
            o.push_back((uint8_t)i);
            for (int b = 0; b < 4; ++b) o.push_back((uint8_t)((uint32_t)v >> (8 * b)));
            const size_t len = std::strlen(name_[i]);
            o.push_back((uint8_t)len);
            o.insert(o.end(), name_[i], name_[i] + len);
        }
    }
    // Reads a table written by save() at d[pos]; pos moves past it. False (and nothing changed) if it is not there.
    bool load(const uint8_t* d, size_t size, size_t& pos)
    {
        if (pos + 4 > size || d[pos] != 'F' || d[pos + 1] != 'X' || d[pos + 2] != 1) return false;
        size_t p = pos + 4;
        int nv[kCodes] = {0};
        std::vector<std::string> nn((size_t)kCodes);
        for (int i = 0, n = d[pos + 3]; i < n; ++i)
        {
            if (p + 6 > size) return false;
            const int k = d[p];
            uint32_t v = 0;
            for (int b = 0; b < 4; ++b) v |= (uint32_t)d[p + 1 + (size_t)b] << (8 * b);
            const size_t len = d[p + 5];
            p += 6;
            if (k >= kCodes || len >= (size_t)kName || p + len > size || v < 0x40000000u || v > 0x7fffffffu) return false;
            nv[k] = (int)v;
            nn[(size_t)k].assign((const char*)d + p, len);
            p += len;
        }
        {
            std::lock_guard<std::mutex> l(m_);
            for (int i = 0; i < kCodes; ++i) { std::snprintf(name_[i], kName, "%s", nn[(size_t)i].c_str()); v_[i].store(nv[i], std::memory_order_release); }
        }
        pos = p;
        return true;
    }
    void clear()
    {
        std::lock_guard<std::mutex> l(m_);
        for (int i = 0; i < kCodes; ++i) { name_[i][0] = 0; v_[i].store(0, std::memory_order_release); }
    }

private:
    std::atomic<int> v_[kCodes];
    char name_[kCodes][kName] = {};
    mutable std::mutex m_;
};

// Is the target's effect in its insert now? True for every target that is not an insert.
inline bool present(const PbApi* pb, const Table& t, int track, int inst)
{
    if (!isCode(inst)) return true;
    const int v = t.pb(inst);
    int now = 0;
    return v > 0 && api(pb) && track > 0 && pb->insert_info(track, PB_INSERT_OF(v), nullptr, 0, &now) >= 0 && now == v;
}
inline std::string goneLine(const Table& t, int inst) { return "? " + t.nameOf(inst); }

// ---- the ASSIGN lists (POPULATE) ----
struct Insert
{
    std::string name;                  // "" = empty
    int inst = 0;                      // paramBridge's inst
    std::vector<std::string> params;   // names by index
    std::vector<uint8_t> autom;        // 1 = can be automated (only these are targets)
};
struct TrackInserts
{
    Insert ins[4];
    bool any() const { for (const Insert& i : ins) if (!i.name.empty()) return true; return false; }
    uint8_t mask() const { uint8_t m = 0; for (int k = 0; k < 4; ++k) if (!ins[k].name.empty()) m |= (uint8_t)(1u << k); return m; }
    int first() const { for (int k = 0; k < 4; ++k) if (!ins[k].name.empty()) return k; return -1; }
    // the insert of a TARGET knob step, or null
    const Insert* at(int knob) const { return knob >= kKnobFirst && knob <= kKnobLast && !ins[knob - kKnobFirst].name.empty() ? &ins[knob - kKnobFirst] : nullptr; }
    // "vastFX", or "vastFX (3)" when the track has the same effect twice
    std::string label(int insert) const
    {
        const std::string& n = ins[insert - 1].name;
        int same = 0;
        for (const Insert& i : ins) same += i.name == n ? 1 : 0;
        return same > 1 ? n + " (" + std::to_string(insert) + ")" : n;
    }
    // the TARGET knob's text: "Insert 1 vastFX"
    std::string knobText(int knob) const { const Insert* i = at(knob); return i ? "Insert " + std::to_string(knob - kKnobFirst + 1) + " " + i->name : std::string(); }
};
inline void fetch(const PbApi* pb, int track, TrackInserts& out)
{
    out = TrackInserts();
    if (!api(pb)) return;
    for (int n = 1; n <= 4; ++n)
    {
        char nm[96] = {0};
        int inst = 0;
        const int np = pb->insert_info(track, n, nm, sizeof nm, &inst);
        if (np < 0 || !nm[0]) continue;
        Insert& i = out.ins[n - 1];
        i.name = nm; i.inst = inst;
        for (int k = 0; k < np && k < 4096; ++k)
        {
            char pn[96] = {0};
            if (pb->insert_param_name(track, n, k, pn, sizeof pn) != 0 || !pn[0]) std::snprintf(pn, sizeof pn, "Param %d", k);
            i.params.emplace_back(pn);
            i.autom.push_back(pb->insert_param_automatable(track, n, k) == 0 ? 0 : 1);
        }
    }
}
// Returns, submixes and outputs come after the normal tracks in the track list.
inline bool isMaster(const std::string& type) { return type == "return" || type == "submix" || type == "output" || type == "main"; }

// POPULATE: the inserts of the n normal tracks; the returns, submixes and outputs with an effect get their type and name.
// list: the track numbers of the TRACK rows (the normal tracks, then those). Arrays of 64, index = track number - 1.
template <class Strs, class Ins> void fetchAll(const PbApi* pb, int n, Strs& type, Strs& name, Ins& ins, std::vector<int>& list)
{
    list.clear();
    for (int t = 1; t <= 64; ++t) ins[(size_t)t - 1] = TrackInserts();
    for (int t = 1; t <= n; ++t) { list.push_back(t); fetch(pb, t, ins[(size_t)t - 1]); }
    const int all = api(pb) ? pb->track_count_all() : 0;
    for (int t = n + 1; t <= all && t <= 64; ++t)
    {
        char ty[16] = {0}, nm[64] = {0};
        if (pb->track_any(t, ty, sizeof ty, nm, sizeof nm, nullptr) != 0) continue;
        TrackInserts x;
        fetch(pb, t, x);
        if (!x.any()) continue;
        type[(size_t)t - 1] = ty; name[(size_t)t - 1] = nm; ins[(size_t)t - 1] = x;
        list.push_back(t);
    }
}
inline int rowOf(const std::vector<int>& list, int track) { for (int i = 0; i < (int)list.size(); ++i) if (list[(size_t)i] == track) return i; return -1; }
// "1 drum", or "Return 1" (they have no track number on the MPC)
inline std::string rowText(int track, const std::string& type, const std::string& name) { return isMaster(type) ? name : std::to_string(track) + (name.empty() ? std::string() : " " + name); }
// today's track number in a saved line: "3 drum: vastFX" -> "4 drum: vastFX"; "Return 1: AIR Reverb" stays
inline std::string renumber(const std::string& line, int track)
{
    if (line.empty() || line[0] < '0' || line[0] > '9') return line;
    const size_t sp = line.find(' ');
    return std::to_string(track) + (sp == std::string::npos ? std::string() : line.substr(sp));
}

// The TARGET knob step for a track: k if the track has it, else the next one in the direction of the turn (from prev),
// else the nearest the other way. A track's own steps: drum / keygroup 0-128, plugin 129, others 128.
// mask: bit n-1 = insert n is loaded.
inline bool knobOk(int k, const std::string& type, unsigned mask)
{
    if (k >= kKnobFirst) return k <= kKnobLast && (mask >> (k - kKnobFirst) & 1u);
    if (isMaster(type)) return false;
    if (type == "drum" || type == "keygroup") return k >= 0 && k <= 128;
    return k == (type == "plugin" ? 129 : 128);
}
template <class Ok> int snapStep(int k, int prev, Ok ok)
{
    if (ok(k)) return k;
    const int dir = k >= prev ? 1 : -1;
    for (int d : {dir, -dir})
        for (int i = k + d; i >= 0 && i <= kKnobLast; i += d) if (ok(i)) return i;
    return k;
}
inline int snapKnob(int k, int prev, const std::string& type, const TrackInserts& ins)
{
    const unsigned m = ins.mask();
    return snapStep(k, prev, [&](int i) { return knobOk(i, type, m); });
}

} // namespace fxt
