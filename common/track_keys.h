// track_keys.h - targets follow their MPC track by name (review PB-15, user 2026-12-19).
//
// SPDX-License-Identifier: MIT
//
// Measured on the MPC (2026-12-19): deleting a track renumbers the tracks after it, so a target stored as a track
// number points at another track or at nothing. Track names are unique in a project (the MPC refers to tracks by name),
// and paramBridge API 8 gives each track's name and a session id (the same while the app runs, also when the number
// changes). API 10 adds the returns, submixes and outputs after the normal tracks (up to number 64).
//
// A plugin keeps the track field of its targets, but stores a KEY there (1..64) instead of a track number. This table
// maps each key to a track name (saved with the project) and finds today's number for it:
//   - by session id first (a renamed track keeps its key; the new name is taken over),
//   - then by name (after a project load the ids are new),
//   - no such track: the key is "gone": nothing is sent, the target stays, and it works again when a track with that
//     name comes back (user 2026-12-19); its track line shows "? <name>".
// Without paramBridge API 8 (or before the first refresh) a key is its own track number, as before.
//
// Threads: refresh(), keyOf() and the state functions on one plugin thread (the control / worker thread); trackOf()
// and keyFast() from any thread, the audio thread included (atomics only, no paramBridge call); nameOf() from any
// thread (a mutex, not on the audio thread).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "param_bridge_api.h"

namespace tkey {

constexpr int kKeys = 64;                 // keys 1..64 (an int8 track field holds them)
constexpr int kName = 48;                 // name bytes kept (MPC track names are short)
constexpr double kRefreshSec = 0.5;       // the track list is read at most this often

class Table
{
public:
    Table() { for (int k = 0; k <= kKeys; ++k) { map_[k].store((int8_t)k, std::memory_order_relaxed); inv_[k].store(0, std::memory_order_relaxed); pend_[k].store(0, std::memory_order_relaxed); } }

    // ---- any thread ----
    // Today's track number of key k; 0 = gone (no track with its name). An unbound key is its own number.
    int trackOf(int k) const { return k >= 1 && k <= kKeys ? map_[k].load(std::memory_order_acquire) : 0; }
    bool gone(int k) const { return k >= 1 && k <= kKeys && map_[k].load(std::memory_order_acquire) == 0; }
    // The saved name of key k ("" = unbound).
    std::string nameOf(int k) const
    {
        if (k < 1 || k > kKeys) return std::string();
        std::lock_guard<std::mutex> l(m_);
        return e_[k].name;
    }
    // Bumped whenever a key's number or name changes (track lines, lists).
    uint32_t gen() const { return gen_.load(std::memory_order_acquire); }
    // Bumped when the project's track list itself changed (a track added, deleted, moved or renamed, also one without
    // targets): the plugins' per-number caches (POPULATE) are then read again (user 2026-12-20).
    uint32_t listGen() const { return listGen_.load(std::memory_order_acquire); }
    // The key for a new assignment to today's track t, without calling paramBridge (the audio thread): the key mapped
    // to t, else a free key (t itself when free), reserved now and bound to t's name by the next refresh(). Without
    // API 8 keys stay unbound, so a reserved key is t's own number and behaves as before.
    int keyFast(int t)
    {
        if (t < 1 || t > kKeys) return 0;
        if (const int k = inv_[t].load(std::memory_order_acquire)) return k;
        uint64_t u = used_.load(std::memory_order_acquire);
        for (;;)
        {
            int k = !(u & bit(t)) ? t : 0;
            for (int i = 1; i <= kKeys && !k; ++i) if (!(u & bit(i))) k = i;
            if (!k) return t;   // all keys used: as before
            if (used_.compare_exchange_weak(u, u | bit(k), std::memory_order_acq_rel))
            {
                pend_[k].store((int8_t)t, std::memory_order_release);
                map_[k].store((int8_t)t, std::memory_order_release);
                inv_[t].store((int8_t)k, std::memory_order_release);
                return k;
            }
        }
    }

    // ---- the plugin's control thread ----
    // Reads the track names (at most every kRefreshSec, or now with force) and updates every bound key.
    void refresh(const PbApi* pb, double now, bool force = false)
    {
        if (forceNext_.exchange(false, std::memory_order_acq_rel)) force = true;   // a load: at once
        if (!force && now - lastRefresh_ < kRefreshSec) return;
        lastRefresh_ = now;
        if (!pb || pb->version < 8 || !pb->track_name) return;
        if (!readTracks(pb)) return;
        {
            uint64_t h = 1469598103934665603ull;   // FNV-1a over the uids and names by number
            for (int i = 0; i < n_; ++i)
            {
                h = (h ^ uid_[i]) * 1099511628211ull;
                for (const char* c = name_[i]; *c; ++c) h = (h ^ (uint8_t)*c) * 1099511628211ull;
            }
            if (listSeen_ && h != listHash_) listGen_.fetch_add(1, std::memory_order_acq_rel);
            listHash_ = h; listSeen_ = true;
        }
        bool changed = false;
        {
            std::lock_guard<std::mutex> l(m_);
            for (int k = 1; k <= kKeys; ++k)   // keys reserved by keyFast(): bound to the name of their track now
            {
                const int t = pend_[k].exchange(0, std::memory_order_acq_rel);
                if (t >= 1 && t <= n_ && name_[t - 1][0]) { std::snprintf(e_[k].name, sizeof e_[k].name, "%s", name_[t - 1]); e_[k].uid = uid_[t - 1]; changed = true; }
                else if (t) used_.fetch_and(~bit(k), std::memory_order_acq_rel);   // no such track any more: free again
            }
            for (int k = 1; k <= kKeys; ++k)
            {
                Entry& e = e_[k];
                if (!e.name[0]) continue;   // unbound: its own number
                int at = 0;
                if (e.uid) for (int i = 0; i < n_ && !at; ++i) if (uid_[i] == e.uid) at = i + 1;
                if (at && std::strcmp(name_[at - 1], e.name) != 0) { std::snprintf(e.name, sizeof e.name, "%s", name_[at - 1]); changed = true; }   // renamed
                if (!at) for (int i = 0; i < n_ && !at; ++i) if (std::strcmp(name_[i], e.name) == 0) at = i + 1;
                e.uid = at ? uid_[at - 1] : 0;
                if (map_[k].load(std::memory_order_relaxed) != at) { map_[k].store((int8_t)at, std::memory_order_release); changed = true; }
            }
            rebuildInv();
        }
        if (changed) gen_.fetch_add(1, std::memory_order_acq_rel);
    }
    // The key for a new assignment to today's track number t (1-based): the key already bound to that track, else a
    // free key (t itself when free), bound to it. Without names (no API 8): t. 0 for no track.
    int keyOf(const PbApi* pb, int t)
    {
        if (t < 1 || t > kKeys) return 0;
        char nm[kName] = {0};
        uint64_t uid = 0;
        if (!pb || pb->version < 8 || !pb->track_name || nameAt(pb, t, nm, sizeof nm, &uid) != 0 || !nm[0]) return t;
        int key = 0;
        {
            std::lock_guard<std::mutex> l(m_);
            for (int k = 1; k <= kKeys && !key; ++k) if (e_[k].name[0] && ((uid && e_[k].uid == uid) || std::strcmp(e_[k].name, nm) == 0)) key = k;
            if (!key && !e_[t].name[0]) key = t;
            for (int k = 1; k <= kKeys && !key; ++k) if (!e_[k].name[0]) key = k;
            // all 64 keys bound: take one whose track is gone (its old targets then point at the new track)
            for (int k = 1; k <= kKeys && !key; ++k) if (map_[k].load(std::memory_order_relaxed) == 0) key = k;
            if (!key) return t;
            std::snprintf(e_[key].name, sizeof e_[key].name, "%s", nm);
            e_[key].uid = uid;
            used_.fetch_or(bit(key), std::memory_order_acq_rel);
            pend_[key].store(0, std::memory_order_release);
        }
        map_[key].store((int8_t)t, std::memory_order_release);
        { std::lock_guard<std::mutex> l(m_); rebuildInv(); }
        gen_.fetch_add(1, std::memory_order_acq_rel);
        return key;
    }

    // ---- state (any non-audio thread; the host's save / load) ----
    // Format: 'T','K',1, count, then per bound key: key (1 byte), name length (1 byte), name bytes.
    void save(std::vector<uint8_t>& o) const
    {
        std::lock_guard<std::mutex> l(m_);
        o.push_back('T'); o.push_back('K'); o.push_back(1);
        int n = 0;
        for (int k = 1; k <= kKeys; ++k) n += e_[k].name[0] ? 1 : 0;
        o.push_back((uint8_t)n);
        for (int k = 1; k <= kKeys; ++k)
        {
            if (!e_[k].name[0]) continue;
            const size_t len = std::strlen(e_[k].name);
            o.push_back((uint8_t)k); o.push_back((uint8_t)len);
            o.insert(o.end(), e_[k].name, e_[k].name + len);
        }
    }
    // Reads a table written by save() at d[pos]; pos moves past it. False (and nothing changed) if it is not there.
    bool load(const uint8_t* d, size_t size, size_t& pos)
    {
        if (pos + 4 > size || d[pos] != 'T' || d[pos + 1] != 'K' || d[pos + 2] != 1) return false;
        size_t p = pos + 4;
        Entry ne[kKeys + 1];
        for (int i = 0, n = d[pos + 3]; i < n; ++i)
        {
            if (p + 2 > size) return false;
            const int k = d[p], len = d[p + 1];
            p += 2;
            if (k < 1 || k > kKeys || len >= kName || p + (size_t)len > size) return false;
            std::memcpy(ne[k].name, d + p, (size_t)len);
            ne[k].name[len] = 0;
            p += (size_t)len;
        }
        for (int k = 0; k <= kKeys; ++k) map_[k].store((int8_t)k, std::memory_order_release);   // until the next refresh
        {
            std::lock_guard<std::mutex> l(m_);
            uint64_t u = 0;
            for (int k = 1; k <= kKeys; ++k) { e_[k] = ne[k]; pend_[k].store(0, std::memory_order_relaxed); if (e_[k].name[0]) u |= bit(k); }
            used_.store(u, std::memory_order_release);
            rebuildInv();
        }
        forceNext_.store(true, std::memory_order_release);
        gen_.fetch_add(1, std::memory_order_acq_rel);
        pos = p;
        return true;
    }
    void clear()
    {
        for (int k = 0; k <= kKeys; ++k) map_[k].store((int8_t)k, std::memory_order_release);
        {
            std::lock_guard<std::mutex> l(m_);
            for (Entry& e : e_) e = Entry();
            for (int k = 0; k <= kKeys; ++k) pend_[k].store(0, std::memory_order_relaxed);
            used_.store(0, std::memory_order_release);
            rebuildInv();
        }
        gen_.fetch_add(1, std::memory_order_acq_rel);
    }

private:
    struct Entry { char name[kName] = {0}; uint64_t uid = 0; };
    mutable std::mutex m_;
    Entry e_[kKeys + 1];
    std::atomic<int8_t> map_[kKeys + 1];   // key -> today's track (0 = gone)
    std::atomic<int8_t> inv_[kKeys + 1];   // today's track -> its bound key (0 = none)
    std::atomic<int8_t> pend_[kKeys + 1];  // keyFast(): key -> the track to bind it to at the next refresh
    std::atomic<uint64_t> used_{0};        // bit k-1: key k is bound or reserved
    static uint64_t bit(int k) { return 1ull << (k - 1); }
    // under m_: inv_ from the bound keys and their map
    void rebuildInv()
    {
        int8_t inv[kKeys + 1] = {0};
        for (int k = 1; k <= kKeys; ++k)
        {
            const int t = map_[k].load(std::memory_order_relaxed);
            if (t >= 1 && t <= kKeys && (e_[k].name[0] || pend_[k].load(std::memory_order_relaxed)) && !inv[t]) inv[t] = (int8_t)k;
        }
        for (int t = 0; t <= kKeys; ++t) inv_[t].store(inv[t], std::memory_order_release);
    }
    std::atomic<uint32_t> gen_{0};
    std::atomic<bool> forceNext_{false};   // load() (any thread) asks the control thread for a refresh
    std::atomic<uint32_t> listGen_{0};
    uint64_t listHash_ = 0;                // control thread
    bool listSeen_ = false;
    double lastRefresh_ = -1e9;            // control thread
    // the last read of the project's tracks (control thread)
    int n_ = 0;
    char name_[kKeys][kName];
    uint64_t uid_[kKeys];
    static bool all(const PbApi* pb) { return pb->version >= 10 && pb->track_count_all && pb->track_any; }
    static int nameAt(const PbApi* pb, int t, char* out, int len, uint64_t* uid)
    {
        return all(pb) ? pb->track_any(t, nullptr, 0, out, len, uid) : pb->track_name(t, out, len, uid);
    }
    bool readTracks(const PbApi* pb)
    {
        const int n = all(pb) ? pb->track_count_all() : pb->track_count();   // API 10: returns, submixes, outputs too
        if (n <= 0) return false;   // no track list yet (app start, a project loading): keep the last map
        n_ = n < kKeys ? n : kKeys;
        for (int i = 0; i < n_; ++i)
        {
            uid_[i] = 0;
            if (nameAt(pb, i + 1, name_[i], kName, &uid_[i]) != 0) name_[i][0] = 0;
        }
        return true;
    }
};

// The track line of a target key: "<number> <text>" (text: what the plugin shows today, e.g. the plugin or track
// type), or "? <name>" when the track is gone (user 2026-12-19).
inline std::string goneLine(const Table& t, int key) { return "? " + t.nameOf(key); }

} // namespace tkey
