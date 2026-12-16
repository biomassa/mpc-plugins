// paramBridge 0.6.0: control MPC parameters directly, without MIDI Learn.
//
// MIT licence, see LICENSE in the repository root.
//
// A library for the MPC app (MPC OS 3.11.0.12, Gen 2 / aarch64 only; 0.5.0 and older: 3.10.1.12). Our plugins load it with dlopen (see
// param_bridge_api.h); LD_PRELOAD also works. It gives plugins an in-process API and serves a text protocol on the
// Unix socket /run/paramBridge.sock (commands HELLO, TRACKS, PARAMS, GET, SET, RAMP, STOP, WATCH, LATENCY, TEMPO; see README.md).
//
// How it reaches a parameter:
//   1. Tracks: one pass over the app's writable memory finds every complete object of class Track (RTTI name
//      "5Track") and the longest contiguous array of Track pointers. That array is the app's track list:
//      normal tracks first (numbered from 1 here), then master tracks.
//   2. Program: Track+0xc08 points to the track's program (DrumProgram, PluginProgram, KeygroupProgram, ...).
//   3. Setter/getter: every program has an AutomationParameterSettable sub-object at +7056. Its vtable slot 2
//      sets (instrumentIndex, paramId, value 0..1) and slot 4 gets (instrumentIndex, paramId) -> value.
//      Pads: instrumentIndex 0..127, program level 257, plugin parameters 256 with paramId 4096 + index.
//   4. Plugin names: PluginProgram+0x2f10 points to the JUCE plugin object; for a VST plugin (class
//      juce::VSTPluginInstance), +0x148 holds its AEffect, so paramBridge can ask the plugin for parameter names
//      and display text. No hooks: nothing of paramBridge runs on the audio thread.
// The offsets are for one MPC build. The library arms only if the app's GNU build ID matches.
// 0.6.0 (port to 3.11.0.12, 2026-12-15, offline from the 3.11.0 update image): every offset, vtable slot and the
// parameter registry are the same as in 3.10.1.12 (same code at every place that uses them); only the two tempo
// functions moved (RVA_SET_TEMPO, RVA_PROP_SET) and one word of the property setter's code check changed.
// Evidence: notes/mpc-plugins/parambridge-3.11-port.md.
//
// Threads: one server thread does the socket, the queue and the ramps. Every call into the MPC app is made under
// g_work (server thread, or a plugin's non-audio thread through the API). The server sleeps in poll() with no
// timeout while no ramp runs: no constant cost.

#define _GNU_SOURCE
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../../../framework/mpc_vst2_abi.h"
#include "param_table.h"
#include "param_bridge_api.h"

typedef struct AEffect AEffect;

#define PB_VERSION      "0.7.0"
#define PB_MPC_VERSION  "3.11.0.12"
#define PB_DEFAULT_SOCK "/run/paramBridge.sock"
#define PB_DISABLE_FILE "/data/mpc-addins/paramBridge/disabled"

// GNU build ID of /usr/bin/MPC 3.11.0.12 (3.10.1.12 was 8b28179d89277a5f73c30be90740766e6166b837)
static const unsigned char pb_build_id[20] = { 0x85, 0x90, 0xa2, 0x35, 0x11, 0xe3, 0x1d, 0x5d, 0x0b, 0xa2,
                                               0x68, 0xab, 0x0e, 0xd2, 0xa0, 0xcd, 0xdb, 0xf2, 0x7c, 0x44 };

#define OFF_TRACK_PROG  0xc08
#define OFF_APS         7056
#define OFF_PROG_PLUGIN 0x2f10
#define OFF_JUCE_EFFECT 0x148
// A built-in plugin's display name: a juce::String (a text pointer) at +0x150 of the JUCE
// object (measured on 3.10.1.12: "OPx-4" in Fm6Synth, "Solina" in XpandSolina; +0x148 = the vendor)
#define OFF_JUCE_NAME   0x150
#define SLOT_SET        2
#define SLOT_GET        4
#define INST_PLUG       256
#define INST_PROG       257
#define PLUG_ID_BASE    4096

#define MAX_RAMPS   16
#define RAMP_TICK_MS 10
#define MAX_CLIENTS 8

static void logf_(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[paramBridge] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// The values paramBridge itself wrote in the last second (queued sets, ramps, SET). WATCH
// (LEARN) ignores a change of one of these: it is our own write (a lane, a lock, an op), not a move by the user.
#define RW_N 512
typedef struct { int16_t track, inst; int32_t id; uint64_t t; } RecentWrite;
static RecentWrite rw_ring[RW_N];
static unsigned rw_pos;
static void note_write(int track, int inst, int id)
{
    RecentWrite* w = &rw_ring[rw_pos++ % RW_N];
    w->track = (int16_t)track; w->inst = (int16_t)inst; w->id = id; w->t = now_ns();
}
static int recently_written(int track, int inst, int id, uint64_t now)
{
    for (int i = 0; i < RW_N; ++i) {
        const RecentWrite* w = &rw_ring[i];
        if (w->t && now - w->t < 1000000000ull && w->id == id && w->inst == inst && w->track == track) return 1;
    }
    return 0;
}


// =====================================================================================================
// Part 1: state shared by the server thread and the API
// =====================================================================================================

static int armed;
static pthread_mutex_t g_work = PTHREAD_MUTEX_INITIALIZER;   // held for every call into the MPC app

static AEffect* effect_of_juce(uintptr_t juce);

// =====================================================================================================
// Part 2: memory reading (process_vm_readv: a bad address gives an error, never a crash)
// =====================================================================================================

typedef struct { uintptr_t lo, hi; char r, w, x, file; char path[160]; } Map;
// (Measured: the MPC app had 28875 mappings, 28222 of them /dev/shm; the VSTs were past entry
// 8192, so no VST was found): /dev/shm mappings (image data, never code or objects) are not stored
#define PB_MAPS 8192
static Map maps[PB_MAPS];
static int nmaps;
static uintptr_t own_lo, own_hi;

static void load_maps(void)
{
    nmaps = 0;
    FILE* f = fopen("/proc/self/maps", "r");
    if (!f) return;
    char line[512];
    while (nmaps < PB_MAPS && fgets(line, sizeof line, f)) {
        unsigned long lo, hi, off, ino;
        unsigned dmaj, dmin;
        char perm[8];
        int pos = 0;
        if (sscanf(line, "%lx-%lx %7s %lx %x:%x %lu %n", &lo, &hi, perm, &off, &dmaj, &dmin, &ino, &pos) < 7) continue;
        if (strstr(line + pos, "/dev/shm/")) continue;
        Map* m = &maps[nmaps++];
        m->lo = lo; m->hi = hi;
        m->r = perm[0] == 'r'; m->w = perm[1] == 'w'; m->x = perm[2] == 'x';
        m->file = ino != 0;
        char* p = line + pos;
        p[strcspn(p, "\n")] = 0;
        snprintf(m->path, sizeof m->path, "%s", p);
    }
    fclose(f);
    Dl_info di;
    own_lo = own_hi = 0;
    if (dladdr((void*)&load_maps, &di) && di.dli_fname)
        for (int i = 0; i < nmaps; ++i)
            if (strcmp(maps[i].path, di.dli_fname) == 0) {
                if (!own_lo) own_lo = maps[i].lo;
                own_hi = maps[i].hi;
                if (i + 1 < nmaps && maps[i + 1].lo == maps[i].hi && !maps[i + 1].file) own_hi = maps[i + 1].hi;
            }
}

static Map* map_of(uintptr_t a)
{
    int lo = 0, hi = nmaps - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (a < maps[mid].lo) hi = mid - 1;
        else if (a >= maps[mid].hi) lo = mid + 1;
        else return &maps[mid];
    }
    return NULL;
}

static int safe_read(uintptr_t addr, void* buf, size_t n)
{
    struct iovec l = { buf, n }, r = { (void*)addr, n };
    return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == (ssize_t)n;
}

static uintptr_t rd_ptr(uintptr_t a)
{
    uintptr_t v = 0;
    return safe_read(a, &v, 8) ? v : 0;
}

// RTTI class name of vtable address v (Itanium ABI: v[-1] = typeinfo, typeinfo+8 = name).
static int class_of_vptr(uintptr_t v, char* name, size_t nn)
{
    if (!v || (v & 7)) return 0;
    Map* m = map_of(v);
    if (!m || !m->file || m->x || !m->r) return 0;
    uintptr_t ti = 0, nm = 0;
    if (!safe_read(v - 8, &ti, 8) || !ti || (ti & 7)) return 0;
    Map* mt = map_of(ti);
    if (!mt || !mt->file || !mt->r) return 0;
    if (!safe_read(ti + 8, &nm, 8)) return 0;
    Map* mn = map_of(nm);
    if (!mn || !mn->file || !mn->r) return 0;
    char buf[128];
    size_t len = sizeof buf - 1;
    if (nm + len > mn->hi) len = mn->hi - nm;
    if (!safe_read(nm, buf, len)) return 0;
    buf[len] = 0;
    if (!(isdigit((unsigned char)buf[0]) || buf[0] == 'N' || buf[0] == 'S' || buf[0] == 'Z')) return 0;
    size_t k = 0;
    while (buf[k] && (isalnum((unsigned char)buf[k]) || buf[k] == '_')) k++;
    if (k < 2 || buf[k] != 0) return 0;
    snprintf(name, nn, "%s", buf);
    return 1;
}

// Class name of the complete object at o (primary vptr, offset-to-top 0), or 0.
static int class_of_obj(uintptr_t o, char* name, size_t nn)
{
    uintptr_t v = rd_ptr(o);
    intptr_t top = 1;
    if (!v || !safe_read(v - 16, &top, 8) || top != 0) return 0;
    return class_of_vptr(v, name, nn);
}

static int ends_with(const char* s, const char* t)
{
    size_t a = strlen(s), b = strlen(t);
    return a >= b && strcmp(s + a - b, t) == 0;
}

// =====================================================================================================
// Part 3: track list
// =====================================================================================================

#define PB_MAXTRACKS 512
#define PB_CHUNK (1u << 20)

static uintptr_t trk_obj[PB_MAXTRACKS];
static int n_trk;
static uintptr_t trk_vptr;        // primary vptr of class Track
static uintptr_t run_addr;        // the track list array
static int run_len;
static uint32_t project_epoch;    // +1 each time the track list is found again after a change

typedef struct { uintptr_t at; int idx; } TPtr;
static TPtr tptr[65536];

static int cmp_tptr(const void* a, const void* b)
{
    uintptr_t x = ((const TPtr*)a)->at, y = ((const TPtr*)b)->at;
    return x < y ? -1 : x > y;
}

static int skip_map(const Map* m, uintptr_t buf_lo, uintptr_t stack_probe)
{
    if (!m->r || !m->w) return 1;
    if (m->lo < own_hi && m->hi > own_lo) return 1;
    if (m->lo <= buf_lo && buf_lo < m->hi) return 1;
    if (m->lo <= stack_probe && stack_probe < m->hi) return 1;
    if (strncmp(m->path, "[vvar", 5) == 0 || strncmp(m->path, "/dev/", 5) == 0) return 1;
    return 0;
}

// Full scan. Returns 1 if a track list was found.
static int build_track_list(void)
{
    load_maps();
    n_trk = 0;
    run_addr = 0;
    run_len = 0;
    uint8_t* buf = mmap(NULL, PB_CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) return 0;
    int here;
    uintptr_t probe = (uintptr_t)&here;

    // Pass 1: Track objects. Candidate vptrs are words that point into read-only file mappings; the class name
    // is resolved once per distinct value (small open-addressing cache).
    enum { VC = 262144 };
    static uintptr_t vc_v[VC];
    static signed char vc_k[VC];
    int vc_used = 0;
    memset(vc_v, 0, sizeof vc_v);
    trk_vptr = 0;
    for (int mi = 0; mi < nmaps; ++mi) {
        Map* m = &maps[mi];
        if (skip_map(m, (uintptr_t)buf, probe)) continue;
        for (uintptr_t a = m->lo; a < m->hi; a += PB_CHUNK) {
            size_t n = m->hi - a < PB_CHUNK ? m->hi - a : PB_CHUNK;
            if (!safe_read(a, buf, n)) continue;
            const uintptr_t* w = (const uintptr_t*)buf;
            for (size_t i = 0; i < n / 8; ++i) {
                uintptr_t v = w[i];
                if (!v || (v & 7)) continue;
                if (trk_vptr) {
                    if (v != trk_vptr) continue;
                } else {
                    Map* mv = map_of(v);
                    if (!mv || !mv->file || !mv->r || mv->x || mv->w) continue;
                    size_t h = (v >> 3) * 2654435761u % VC;
                    int kind = -1;
                    for (size_t k = 0; k < 64; ++k, h = (h + 1) % VC) {
                        if (vc_v[h] == v) { kind = vc_k[h]; break; }
                        if (vc_v[h] == 0) {
                            char nm[128];
                            intptr_t top = 1;
                            kind = class_of_vptr(v, nm, sizeof nm) && strcmp(nm, "5Track") == 0
                                   && safe_read(v - 16, &top, 8) && top == 0;
                            if (vc_used < VC / 2) { vc_v[h] = v; vc_k[h] = (signed char)kind; vc_used++; }
                            break;
                        }
                    }
                    if (kind != 1) continue;
                    trk_vptr = v;
                }
                if (n_trk < PB_MAXTRACKS) trk_obj[n_trk++] = a + i * 8;
            }
        }
    }
    if (!n_trk) { munmap(buf, PB_CHUNK); return 0; }

    // Pass 2: arrays of Track pointers; the longest contiguous run is the track list.
    static TPtr sorted[PB_MAXTRACKS];
    for (int t = 0; t < n_trk; ++t) { sorted[t].at = trk_obj[t]; sorted[t].idx = t; }
    qsort(sorted, (size_t)n_trk, sizeof sorted[0], cmp_tptr);
    uintptr_t tmin = sorted[0].at, tmax = sorted[n_trk - 1].at;
    int nt = 0;
    for (int mi = 0; mi < nmaps; ++mi) {
        Map* m = &maps[mi];
        if (skip_map(m, (uintptr_t)buf, probe)) continue;
        for (uintptr_t a = m->lo; a < m->hi; a += PB_CHUNK) {
            size_t n = m->hi - a < PB_CHUNK ? m->hi - a : PB_CHUNK;
            if (!safe_read(a, buf, n)) continue;
            const uintptr_t* w = (const uintptr_t*)buf;
            for (size_t i = 0; i < n / 8; ++i) {
                uintptr_t v = w[i];
                if (v < tmin || v > tmax) continue;
                int lo = 0, hi = n_trk - 1;
                while (lo <= hi) {
                    int mid = (lo + hi) / 2;
                    if (sorted[mid].at == v) {
                        if (nt < (int)(sizeof tptr / sizeof tptr[0])) { tptr[nt].at = a + i * 8; tptr[nt].idx = sorted[mid].idx; nt++; }
                        break;
                    }
                    if (sorted[mid].at < v) lo = mid + 1; else hi = mid - 1;
                }
            }
        }
    }
    munmap(buf, PB_CHUNK);
    qsort(tptr, (size_t)nt, sizeof tptr[0], cmp_tptr);
    // The track list is the longest run that starts a heap block, holds each track once and holds the MasterOutput track.
    // Measured on the MPC: other arrays hold the selected track twice, or normal tracks only; at app start, before the
    // project is restored, such an array was the longest run and paramBridge kept it.
    // A run counts up to its first repeated track (0.3.7). Measured on the MPC: the track list (5 normal + 28 master
    // tracks) had a stale slot after its end that repeats its last track, and an array of the 28 master tracks also
    // started a heap block; 0.3.6 rejected the whole list and took the master array.
    int best = -1, blen = 0;
    static unsigned char seen[PB_MAXTRACKS];
    for (int i = 0; i < nt;) {
        int j = i + 1;
        while (j < nt && tptr[j].at == tptr[j - 1].at + 8) j++;
        int len = 0, master = 0;
        memset(seen, 0, sizeof seen);
        while (i + len < j && !seen[tptr[i + len].idx]) { seen[tptr[i + len].idx] = 1; len++; }
        // A list starts at the start of its heap block: the word before it is the glibc block size (measured: 0x211 before
        // the MPC's list of 37). A freed list keeps its tail (glibc overwrites only the first two words), which fails here.
        uintptr_t head = 0;
        const int at_block = safe_read(tptr[i].at - 8, &head, 8) && (head & ~(uintptr_t)7) >= (uintptr_t)len * 8 + 8
                             && (head & ~(uintptr_t)7) <= (uintptr_t)PB_MAXTRACKS * 16;
        if (len > blen && at_block) {
            for (int k = i; k < i + len; ++k) {
                char cls[128];
                uintptr_t prog = rd_ptr(trk_obj[tptr[k].idx] + OFF_TRACK_PROG);
                if (!master && prog && class_of_obj(prog, cls, sizeof cls) && strcmp(cls, "19MasterOutputProgram") == 0) master = 1;
            }
            if (master) { blen = len; best = i; }
        }
        i = j;
    }
    if (best < 0) return 0;
    run_addr = tptr[best].at;
    run_len = blen;
    project_epoch++;
    return 1;
}

// Cheap check that the cached track list is still live: every slot still points to a Track object.
// A freed glibc chunk has its first words overwritten (tcache/bin pointers), so a freed list fails here.
static int track_list_valid(void)
{
    if (!run_addr || run_len <= 0 || run_len > PB_MAXTRACKS) return 0;
    // Two system calls in all: the list (plus one slot after it), then the first word of every track at once.
    static uintptr_t w[PB_MAXTRACKS + 1], first[PB_MAXTRACKS + 1];
    static struct iovec loc[PB_MAXTRACKS + 1], rem[PB_MAXTRACKS + 1];
    size_t n = (size_t)run_len + 1;
    if (!safe_read(run_addr, w, n * 8)) w[run_len] = 0, n = (size_t)run_len;
    if (n == (size_t)run_len && !safe_read(run_addr, w, n * 8)) return 0;
    for (size_t i = 0; i < n; ++i) {
        if (!w[i]) { if (i < (size_t)run_len) return 0; n = (size_t)run_len; break; }
        loc[i].iov_base = &first[i]; loc[i].iov_len = 8;
        rem[i].iov_base = (void*)w[i]; rem[i].iov_len = 8;
    }
    ssize_t got = process_vm_readv(getpid(), loc, n, rem, n, 0);
    if (got < (ssize_t)((size_t)run_len * 8)) return 0;
    for (int i = 0; i < run_len; ++i) if (first[i] != trk_vptr) return 0;
    // One more Track right after the run means the list grew in place, unless that track is already in the list (a stale
    // slot after the end, see build_track_list).
    if (n == (size_t)run_len + 1 && got == (ssize_t)(n * 8) && first[run_len] == trk_vptr) {
        int dup = 0;
        for (int i = 0; i < run_len && !dup; ++i) dup = w[i] == w[run_len];
        if (!dup) return 0;
    }
    return 1;
}

static void stop_all_ramps(void);

// Makes sure the track list is valid; rescans if not. Returns 1 if usable.
// After a failed search, the next one waits PB_RETRY_NS (a search takes about 1 s of one core).
#define PB_RETRY_NS 5000000000ull

static int ensure_tracks(void)
{
    static uint64_t failed_at;
    static int failed;
    if (track_list_valid()) return 1;
    if (run_addr) { stop_all_ramps(); run_addr = 0; run_len = 0; }
    if (failed && now_ns() - failed_at < PB_RETRY_NS) return 0;
    int ok = build_track_list();
    if (ok) logf_("track list: %d tracks", run_len);
    else { if (!failed) logf_("no track list found yet; searching again every 5 s"); failed_at = now_ns(); }
    failed = !ok;
    return ok;
}

static uintptr_t track_at(int track_no)   // 1-based
{
    if (track_no < 1 || track_no > run_len) return 0;
    return rd_ptr(run_addr + (uintptr_t)(track_no - 1) * 8);
}

// =====================================================================================================
// Part 4: targets
// =====================================================================================================

typedef void (*ApsSetFn)(void* aps, int instrumentIndex, int paramId, float value);
typedef float (*ApsGetFn)(void* aps, int instrumentIndex, int paramId);

typedef struct {
    int track_no;
    uintptr_t track, prog, aps;
    ApsSetFn set;
    ApsGetFn get;
    char prog_cls[128];
} Target;

// Fills t for track_no. Returns NULL or an error text.
static const char* resolve_track(int track_no, Target* t)
{
    memset(t, 0, sizeof *t);
    t->track_no = track_no;
    if (!ensure_tracks()) return "no track list found";
    t->track = track_at(track_no);
    if (!t->track) return "track number out of range";
    t->prog = rd_ptr(t->track + OFF_TRACK_PROG);
    if (!t->prog || !class_of_obj(t->prog, t->prog_cls, sizeof t->prog_cls)) return "track has no program";
    if (!ends_with(t->prog_cls, "Program")) return "track has no program";
    uintptr_t pvt = rd_ptr(t->prog);
    t->aps = t->prog + OFF_APS;
    uintptr_t vt = rd_ptr(t->aps);
    intptr_t top = 1;
    if (!vt || !safe_read(vt - 16, &top, 8) || top != -OFF_APS || rd_ptr(vt - 8) != rd_ptr(pvt - 8))
        return "program layout not recognised";
    uintptr_t fs = rd_ptr(vt + 8 * SLOT_SET), fg = rd_ptr(vt + 8 * SLOT_GET);
    Map* ms = map_of(fs);
    Map* mg = map_of(fg);
    if (!ms || !ms->x || !mg || !mg->x) return "program layout not recognised";
    t->set = (ApsSetFn)fs;
    t->get = (ApsGetFn)fg;
    return NULL;
}

// JUCE plugin object on a PluginProgram (0 if none).
static uintptr_t plugin_obj(const Target* t)
{
    if (strcmp(t->prog_cls, "13PluginProgram") != 0) return 0;
    return rd_ptr(t->prog + OFF_PROG_PLUGIN);
}

static AEffect* effect_of_juce(uintptr_t juce)
{
    if (!juce) return NULL;
    char cls[128];
    if (!class_of_obj(juce, cls, sizeof cls) || strcmp(cls, "N4juce17VSTPluginInstanceE") != 0) return NULL;
    uintptr_t e = rd_ptr(juce + OFF_JUCE_EFFECT);
    VstInt32 magic = 0;
    if (!e || !safe_read(e, &magic, 4) || magic != kEffectMagic) return NULL;
    uintptr_t disp = rd_ptr(e + offsetof(AEffect, dispatcher));
    Map* m = map_of(disp);
    if (!m) {
        // 0.3.2: a VST loaded after the last full scan has its code in a mapping we have not read yet: read the
        // maps again (at most once per second; the caller holds g_work, as for every maps use)
        static uint64_t last_reload;
        const uint64_t now = now_ns();
        if (now - last_reload > 1000000000ull) { last_reload = now; load_maps(); m = map_of(disp); }
    }
    return m && m->x ? (AEffect*)e : NULL;
}

// 0.4.1 (API 4): the plugin's own answer to "can be automated" (opcode 26). The MPC asks it at load and keeps it;
// SDK plugins answer from a flag that is set in their constructor.
static int vst_automatable(AEffect* e, int index)
{
    return e->dispatcher(e, effCanBeAutomated, index, 0, NULL, 0) != 0;
}

static const char* strip_len_prefix(const char* cls)
{
    while (isdigit((unsigned char)*cls)) cls++;
    return cls;
}

static void plugin_name(const Target* t, char* out, size_t n)
{
    uintptr_t j = plugin_obj(t);
    if (!j) { snprintf(out, n, "(empty)"); return; }
    AEffect* e = effect_of_juce(j);
    if (e) {
        char buf[256] = { 0 };
        e->dispatcher(e, effGetEffectName, 0, 0, buf, 0);
        snprintf(out, n, "%s", buf[0] ? buf : "?");
        return;
    }
    // 0.3.1: the display name, if it is a short printable text; else the class name
    char nm[64];
    const uintptr_t sp = rd_ptr(j + OFF_JUCE_NAME);
    if (sp && safe_read(sp, nm, sizeof nm)) {
        size_t k = 0;
        while (k < sizeof nm && nm[k] >= 32 && nm[k] < 127) k++;
        if (k > 0 && k < sizeof nm && nm[k] == 0) { snprintf(out, n, "%s", nm); return; }
    }
    char cls[128];
    if (class_of_obj(j, cls, sizeof cls)) snprintf(out, n, "%s", strip_len_prefix(cls));
    else snprintf(out, n, "?");
}

static const char* track_type(const char* cls)
{
    if (strcmp(cls, "11DrumProgram") == 0) return "drum";
    if (strcmp(cls, "13PluginProgram") == 0) return "plugin";
    if (strcmp(cls, "15KeygroupProgram") == 0) return "keygroup";
    if (strcmp(cls, "11MidiProgram") == 0) return "midi";
    if (strcmp(cls, "9CVProgram") == 0) return "cv";
    if (strcmp(cls, "12AudioProgram") == 0) return "audio";
    return NULL;
}

// =====================================================================================================
// Part 5: command parsing
// =====================================================================================================

#define MAXTOK 12
static int tokenize(char* s, char** tok)
{
    int n = 0;
    while (*s && n < MAXTOK) {
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) break;
        if (*s == '"') {
            tok[n++] = ++s;
            while (*s && *s != '"') s++;
            if (*s) *s++ = 0;
        } else {
            tok[n++] = s;
            while (*s && *s != ' ' && *s != '\t') s++;
            if (*s) *s++ = 0;
        }
    }
    return n;
}

static int parse_int(const char* s, int* out)
{
    char* e;
    long v = strtol(s, &e, 10);
    if (!*s || *e) return 0;
    *out = (int)v;
    return 1;
}

// Target word: A01..H16 -> 0..127, prog -> 257, plug -> 256, or a number 0..257.
static int parse_inst(const char* s, int* out)
{
    if (strcasecmp(s, "prog") == 0) { *out = INST_PROG; return 1; }
    if (strcasecmp(s, "plug") == 0) { *out = INST_PLUG; return 1; }
    int c = toupper((unsigned char)s[0]);
    if (c >= 'A' && c <= 'H' && isdigit((unsigned char)s[1]) && isdigit((unsigned char)s[2]) && !s[3]) {
        int p = (s[1] - '0') * 10 + (s[2] - '0');
        if (p < 1 || p > 16) return 0;
        *out = (c - 'A') * 16 + p - 1;
        return 1;
    }
    int v;
    if (parse_int(s, &v) && v >= 0 && v <= INST_PROG) { *out = v; return 1; }
    return 0;
}

typedef struct {
    int inst, id;
    const PbParam* table;   // table row for MPC ids, NULL for plugin parameters
    AEffect* effect;        // plugin parameters on a VST plugin
    int vst_index;
} Param;

// Resolves the parameter word for target t. Returns NULL or an error text.
static const char* resolve_param(const Target* t, int inst_idx, const char* word, Param* p)
{
    memset(p, 0, sizeof *p);
    p->inst = inst_idx;
    p->vst_index = -1;
    int num;
    int is_num = parse_int(word, &num);
    if (inst_idx == INST_PLUG) {
        uintptr_t j = plugin_obj(t);
        if (!j) return "no plugin on track";
        p->effect = effect_of_juce(j);
        if (is_num) {
            if (num < 0 || num > 0xfff) return "unknown parameter";
            if (p->effect && num >= p->effect->numParams) return "unknown parameter";
            p->vst_index = num;
        } else {
            if (!p->effect) return "parameter names need a VST plugin, use the index";
            int found = -1, count = 0;
            for (int i = 0; i < p->effect->numParams; ++i) {
                char nm[256] = { 0 };
                p->effect->dispatcher(p->effect, effGetParamName, i, 0, nm, 0);
                if (strcasecmp(nm, word) == 0) { if (found < 0) found = i; count++; }
            }
            if (count == 0) return "unknown parameter";
            if (count > 1) return "ambiguous name, use the id";
            p->vst_index = found;
        }
        p->id = PLUG_ID_BASE + p->vst_index;
        return NULL;
    }
    if (is_num) {
        p->id = num;
        for (int i = 0; i < PB_NPARAMS; ++i) if (pb_params[i].id == num) { p->table = &pb_params[i]; break; }
        return NULL;
    }
    int count = 0;
    for (int i = 0; i < PB_NPARAMS; ++i)
        if (strcasecmp(pb_params[i].name, word) == 0) { if (!count) p->table = &pb_params[i]; count++; }
    if (count == 0) return "unknown parameter";
    if (count > 1) { p->table = NULL; return "ambiguous name, use the id"; }
    p->id = p->table->id;
    return NULL;
}

// Value word: "0.25" (0..1) or "24d" (display number in the table range).
static const char* parse_value(const Param* p, const char* s, float* out)
{
    size_t L = strlen(s);
    if (L == 0) return "bad value";
    int disp = s[L - 1] == 'd' || s[L - 1] == 'D';
    char buf[64];
    snprintf(buf, sizeof buf, "%.*s", (int)(disp ? L - 1 : L), s);
    char* e;
    double v = strtod(buf, &e);
    if (!buf[0] || *e) return "bad value";
    if (disp) {
        if (!p->table || p->table->lo == p->table->hi) return "no display range for this parameter, use 0..1";
        v = (v - p->table->lo) / (double)(p->table->hi - p->table->lo);
    }
    if (v < 0.0 || v > 1.0) return "value out of range 0..1";
    *out = (float)v;
    return NULL;
}

static void format_display(const Param* p, float v, char* out, size_t n)
{
    if (p->effect && p->vst_index >= 0) {
        char d[256] = { 0 };
        p->effect->dispatcher(p->effect, effGetParamDisplay, p->vst_index, 0, d, 0);
        snprintf(out, n, "\"%s\"", d);
        return;
    }
    if (p->table && p->table->lo != p->table->hi) {
        double x = p->table->lo + v * (double)(p->table->hi - p->table->lo);
        snprintf(out, n, "%ld", lround(x));   // the table ranges are whole numbers, like the MPC screen
        return;
    }
    snprintf(out, n, "?");
}

// =====================================================================================================
// Part 6: ramps
// =====================================================================================================

typedef struct {
    int active;
    int track_no, inst, id;
    uintptr_t track, prog, aps;
    ApsSetFn set;
    float from, to;
    uint64_t t0, dur;
    int curve;   // 0 lin, 1 exp (starts slow), 2 log (starts fast)
} Ramp;

static Ramp ramps[MAX_RAMPS];

static void stop_all_ramps(void)
{
    for (int i = 0; i < MAX_RAMPS; ++i) ramps[i].active = 0;
}

static float shape(int curve, float f)
{
    const float k = 3.0f, ek = 19.085537f;   // e^3
    if (curve == 1) return (expf(k * f) - 1.0f) / (ek - 1.0f);
    if (curve == 2) return 1.0f - (expf(k * (1.0f - f)) - 1.0f) / (ek - 1.0f);
    return f;
}

static int ramp_find(int track_no, int inst_idx, int id)
{
    for (int i = 0; i < MAX_RAMPS; ++i)
        if (ramps[i].active && ramps[i].track_no == track_no && ramps[i].inst == inst_idx && ramps[i].id == id) return i;
    return -1;
}

static void ramps_tick(void)
{
    int any = 0;
    for (int i = 0; i < MAX_RAMPS; ++i) any |= ramps[i].active;
    if (!any) return;
    if (!track_list_valid()) { stop_all_ramps(); return; }
    uint64_t now = now_ns();
    for (int i = 0; i < MAX_RAMPS; ++i) {
        Ramp* r = &ramps[i];
        if (!r->active) continue;
        // Stop if the track now has a different program (program changed, plugin replaced). One system call.
        uintptr_t got[2] = { 0, 0 };
        struct iovec l[2] = { { &got[0], 8 }, { &got[1], 8 } };
        struct iovec rv[2] = { { (void*)(run_addr + (uintptr_t)(r->track_no - 1) * 8), 8 }, { (void*)(r->track + OFF_TRACK_PROG), 8 } };
        if (process_vm_readv(getpid(), l, 2, rv, 2, 0) != 16 || got[0] != r->track || got[1] != r->prog) { r->active = 0; continue; }
        float f = r->dur ? (float)((double)(now - r->t0) / (double)r->dur) : 1.0f;
        if (f >= 1.0f) {
            r->set((void*)r->aps, r->inst, r->id, r->to);
            note_write(r->track_no, r->inst, r->id);
            r->active = 0;
            continue;
        }
        r->set((void*)r->aps, r->inst, r->id, r->from + (r->to - r->from) * shape(r->curve, f));
        note_write(r->track_no, r->inst, r->id);
    }
}

// =====================================================================================================
// Part 7: commands
// =====================================================================================================

typedef struct { char* buf; size_t len, cap; } Out;

static void out_add(Out* o, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void out_add(Out* o, const char* fmt, ...)
{
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int n = vsnprintf(o->buf + o->len, o->cap - o->len, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        if (o->len + (size_t)n < o->cap) { o->len += (size_t)n; return; }
        size_t nc = o->cap * 2 + (size_t)n + 64;
        char* nb = realloc(o->buf, nc);
        if (!nb) return;
        o->buf = nb;
        o->cap = nc;
    }
}

static int contains_ci(const char* hay, const char* needle)
{
    if (!needle || !*needle) return 1;
    size_t n = strlen(needle);
    for (; *hay; ++hay) if (strncasecmp(hay, needle, n) == 0) return 1;
    return 0;
}

static void cmd_hello(Out* o)
{
    int ok = ensure_tracks();
    out_add(o, "OK version=%s mpc=%s ready=%d tracks=%d project=%u\n", PB_VERSION, PB_MPC_VERSION, ok, ok ? run_len : 0,
            project_epoch);
}

// Program classes of the MPC's master tracks, which come after the normal tracks in the track list.
static int is_master_class(const char* cls)
{
    return strcmp(cls, "13SubmixProgram") == 0 || strcmp(cls, "11SendProgram") == 0
        || strcmp(cls, "13OutputProgram") == 0 || strcmp(cls, "19MasterOutputProgram") == 0;
}

static void cmd_tracks(Out* o)
{
    if (!ensure_tracks()) { out_add(o, "ERR no track list found\n"); return; }
    int count = 0;
    for (int n = 1; n <= run_len; ++n) {
        Target t;
        const char* err = resolve_track(n, &t);
        if (err) { out_add(o, "TRACK n=%d type=none\n", n); count++; continue; }
        if (is_master_class(t.prog_cls)) continue;   // master tracks (submixes, returns, outputs) are not listed
        const char* type = track_type(t.prog_cls);
        if (strcmp(t.prog_cls, "13PluginProgram") == 0) {
            char pn[128];
            plugin_name(&t, pn, sizeof pn);
            out_add(o, "TRACK n=%d type=plugin plugin=\"%s\"\n", n, pn);
        } else if (type) {
            out_add(o, "TRACK n=%d type=%s\n", n, type);
        } else {
            out_add(o, "TRACK n=%d type=other class=\"%s\"\n", n, strip_len_prefix(t.prog_cls));
        }
        count++;
    }
    out_add(o, "END count=%d\n", count);
}

static void cmd_params(Out* o, char** tok, int nt)
{
    // PARAMS [filter]  |  PARAMS <track> plug [filter]
    int track_no;
    if (nt >= 3 && parse_int(tok[1], &track_no) && strcasecmp(tok[2], "plug") == 0) {
        Target t;
        const char* err = resolve_track(track_no, &t);
        if (err) { out_add(o, "ERR %s\n", err); return; }
        uintptr_t j = plugin_obj(&t);
        if (!j) { out_add(o, "ERR no plugin on track\n"); return; }
        AEffect* e = effect_of_juce(j);
        if (!e) { out_add(o, "ERR parameter names need a VST plugin, use the index\n"); return; }
        const char* filter = nt >= 4 ? tok[3] : NULL;
        int count = 0;
        for (int i = 0; i < e->numParams; ++i) {
            char nm[256] = { 0 }, d[256] = { 0 };
            e->dispatcher(e, effGetParamName, i, 0, nm, 0);
            if (!contains_ci(nm, filter)) continue;
            e->dispatcher(e, effGetParamDisplay, i, 0, d, 0);
            out_add(o, "PARAM index=%d name=\"%s\" display=\"%s\" automatable=%d\n", i, nm, d, vst_automatable(e, i));
            count++;
        }
        out_add(o, "END count=%d\n", count);
        return;
    }
    const char* filter = nt >= 2 ? tok[1] : NULL;
    int count = 0;
    for (int i = 0; i < PB_NPARAMS; ++i) {
        if (!contains_ci(pb_params[i].name, filter)) continue;
        out_add(o, "PARAM id=%d name=\"%s\" min=%d max=%d\n", pb_params[i].id, pb_params[i].name, pb_params[i].lo,
                pb_params[i].hi);
        count++;
    }
    out_add(o, "END count=%d\n", count);
}

static const char* parse_tpp(char** tok, int nt, int need, Target* t, Param* p)
{
    int track_no, inst_idx;
    if (nt < need) return "missing words";
    if (!parse_int(tok[1], &track_no)) return "bad track number";
    if (!parse_inst(tok[2], &inst_idx)) return "bad target, use A01..H16, prog, plug or a number";
    const char* err = resolve_track(track_no, t);
    if (err) return err;
    return resolve_param(t, inst_idx, tok[3], p);
}

static void cmd_get(Out* o, char** tok, int nt)
{
    Target t;
    Param p;
    const char* err = parse_tpp(tok, nt, 4, &t, &p);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    float v = t.get((void*)t.aps, p.inst, p.id);
    char d[300];
    format_display(&p, v, d, sizeof d);
    out_add(o, "OK value=%.6f display=%s\n", v, d);
}

static void cmd_set(Out* o, char** tok, int nt)
{
    Target t;
    Param p;
    const char* err = parse_tpp(tok, nt, 5, &t, &p);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    float v;
    err = parse_value(&p, tok[4], &v);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    int r = ramp_find(t.track_no, p.inst, p.id);
    if (r >= 0) ramps[r].active = 0;   // a new SET replaces a running ramp
    t.set((void*)t.aps, p.inst, p.id, v);
    note_write(t.track_no, p.inst, p.id);
    out_add(o, "OK\n");
}

static void cmd_ramp(Out* o, char** tok, int nt)
{
    // RAMP <track> <target> <param> <value> <ms>[ms] [lin|exp|log]
    Target t;
    Param p;
    const char* err = parse_tpp(tok, nt, 6, &t, &p);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    float to;
    err = parse_value(&p, tok[4], &to);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    char msb[32];
    snprintf(msb, sizeof msb, "%s", tok[5]);
    size_t L = strlen(msb);
    if (L > 2 && strcasecmp(msb + L - 2, "ms") == 0) msb[L - 2] = 0;
    int ms;
    if (!parse_int(msb, &ms) || ms < 0 || ms > 3600000) { out_add(o, "ERR bad duration, use milliseconds\n"); return; }
    int curve = 0;
    if (nt >= 7) {
        if (strcasecmp(tok[6], "lin") == 0) curve = 0;
        else if (strcasecmp(tok[6], "exp") == 0) curve = 1;
        else if (strcasecmp(tok[6], "log") == 0) curve = 2;
        else { out_add(o, "ERR bad curve, use lin, exp or log\n"); return; }
    }
    int slot = ramp_find(t.track_no, p.inst, p.id);
    if (slot < 0)
        for (int i = 0; i < MAX_RAMPS; ++i) if (!ramps[i].active) { slot = i; break; }
    if (slot < 0) { out_add(o, "ERR too many ramps\n"); return; }
    Ramp* r = &ramps[slot];
    r->active = 0;
    float from = t.get((void*)t.aps, p.inst, p.id);   // replaces a running ramp from where it is now
    r->track_no = t.track_no;
    r->inst = p.inst;
    r->id = p.id;
    r->track = t.track;
    r->prog = t.prog;
    r->aps = t.aps;
    r->set = t.set;
    r->from = from;
    r->to = to;
    r->t0 = now_ns();
    r->dur = (uint64_t)ms * 1000000ull;
    r->curve = curve;
    r->active = 1;
    if (ms == 0) ramps_tick();
    out_add(o, "OK from=%.6f\n", from);
}

static void cmd_stop(Out* o, char** tok, int nt)
{
    int stopped = 0;
    if (nt == 1) {
        for (int i = 0; i < MAX_RAMPS; ++i) if (ramps[i].active) { ramps[i].active = 0; stopped++; }
        out_add(o, "OK stopped=%d\n", stopped);
        return;
    }
    Target t;
    Param p;
    const char* err = parse_tpp(tok, nt, 4, &t, &p);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    int r = ramp_find(t.track_no, p.inst, p.id);
    if (r >= 0) { ramps[r].active = 0; stopped = 1; }
    out_add(o, "OK stopped=%d\n", stopped);
}

// LATENCY <track> <target> <param> <value> [repeats]: sets the value, then reads it every 100 us until it shows
// the new value (at most 1 s). Reports the time from the set call to the first read that shows it. With repeats,
// it goes back and forth between the current value and <value> and reports min / median / max.
static int cmp_u64(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return x < y ? -1 : x > y;
}

static void cmd_latency(Out* o, char** tok, int nt)
{
    Target t;
    Param p;
    const char* err = parse_tpp(tok, nt, 5, &t, &p);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    float v;
    err = parse_value(&p, tok[4], &v);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    int reps = 1;
    if (nt >= 6 && (!parse_int(tok[5], &reps) || reps < 1 || reps > 50)) { out_add(o, "ERR repeats 1..50\n"); return; }
    float orig = t.get((void*)t.aps, p.inst, p.id);
    uint64_t us[50];
    int n = 0, timeouts = 0;
    for (int i = 0; i < reps; ++i) {
        float target = (i % 2 == 0) ? v : orig;
        if (fabsf(target - t.get((void*)t.aps, p.inst, p.id)) < 1e-6f) target = (i % 2 == 0) ? orig : v;
        uint64_t t0 = now_ns();
        t.set((void*)t.aps, p.inst, p.id, target);
        int seen = 0;
        while (now_ns() - t0 < 1000000000ull) {
            if (fabsf(t.get((void*)t.aps, p.inst, p.id) - target) < 1e-4f) { seen = 1; break; }
            struct timespec ts = { 0, 100000 };
            nanosleep(&ts, NULL);
        }
        if (seen) us[n++] = (now_ns() - t0) / 1000ull; else timeouts++;
        struct timespec gap = { 0, 20000000 };   // 20 ms between tries
        nanosleep(&gap, NULL);
    }
    t.set((void*)t.aps, p.inst, p.id, orig);   // back where it was
    if (!n) { out_add(o, "ERR value never showed within 1 s\n"); return; }
    qsort(us, (size_t)n, sizeof us[0], cmp_u64);
    out_add(o, "OK n=%d min_us=%llu median_us=%llu max_us=%llu timeouts=%d\n", n, (unsigned long long)us[0],
            (unsigned long long)us[n / 2], (unsigned long long)us[n - 1], timeouts);
}

// WATCH [seconds]: snapshot, then poll every 50 ms until a parameter changes (default 10 s).
static int api_watch_begin(void);
static int api_watch_poll(int* track, int* inst, int* id, float* value);
static void api_watch_end(void);
static void cmd_watch(Out* o, char** tok, int nt)
{
    int secs = 10;
    if (nt >= 2 && (!parse_int(tok[1], &secs) || secs < 1 || secs > 120)) { out_add(o, "ERR seconds 1..120\n"); return; }
    pthread_mutex_unlock(&g_work);   // the watch calls lock by themselves
    uint64_t t0 = now_ns();
    int n = api_watch_begin();
    uint64_t snap_us = (now_ns() - t0) / 1000ull;
    int tr = 0, in = 0, id = 0, rc = 0;
    float v = 0;
    uint64_t poll_us = 0;
    int polls = 0;
    while (now_ns() - t0 < (uint64_t)secs * 1000000000ull) {
        uint64_t p0 = now_ns();
        rc = api_watch_poll(&tr, &in, &id, &v);
        poll_us += (now_ns() - p0) / 1000ull;
        polls++;
        if (rc != 0) break;
        struct timespec ts = { 0, 50000000 };
        nanosleep(&ts, NULL);
    }
    api_watch_end();
    pthread_mutex_lock(&g_work);
    if (rc == 1) {
        const char* nm = "";
        for (int i = 0; i < PB_NPARAMS; ++i) if (pb_params[i].id == id) { nm = pb_params[i].name; break; }
        out_add(o, "OK track=%d inst=%d id=%d value=%.6f name=\"%s\" values=%d snapshot_us=%llu poll_us=%llu\n", tr, in, id, v,
                in == INST_PLUG ? "" : nm, n, (unsigned long long)snap_us, (unsigned long long)(polls ? poll_us / (uint64_t)polls : 0));
    } else if (rc == -1) {
        out_add(o, "ERR the project changed\n");
    } else {
        out_add(o, "OK none values=%d snapshot_us=%llu poll_us=%llu\n", n, (unsigned long long)snap_us,
                (unsigned long long)(polls ? poll_us / (uint64_t)polls : 0));
    }
}

// =====================================================================================================
// Part 7a: tempo (0.4.0)
// =====================================================================================================
//
// Measured / read on MPC 3.10.1.12 (notes/mpc-plugins/tempo-automation-research.md); the same code in 3.11.0.12 at the
// addresses below (notes/mpc-plugins/parambridge-3.11-port.md):
// - One object of class CommandFactory: +0x08 ThreadQueues*, +0x28 Project*, +0x58 SequencerTime*.
// - SequencerTime+0x208: the running tempo (double, BPM).
// - The MPC's tempo setter (the one the tempo field on the screen uses): void setTempo(CommandFactory*, float bpm) at
//   load base + 0x2022f68 (3.10.1.12: 0x1fddbe0). It sets the master tempo when master tempo is on, else the sequence tempo, through an
//   undoable command. It is not virtual, so paramBridge calls it by address (valid for this build only).
// - The Q-Link tempo knob does not call it directly: it posts a job to the LockingQueueEnqueuer at ThreadQueues+0x30
//   (vtable slot 2 = post(job, tag)). paramBridge posts the same kind of job, so the setter runs on the same thread.
// - A job = { invoke(storage), manage(op, src, dst), inline storage }. manage op 0 = copy src to dst, op 1 = destroy,
//   op 2 answers 1 (as the MPC's own jobs).

#define OFF_CF_QUEUES   0x08
#define OFF_CF_PROJECT  0x28
#define OFF_CF_SEQTIME  0x58
#define OFF_ST_BPM      0x208
#define OFF_TQ_ENQUEUER 0x30
#define RVA_SET_TEMPO   0x2022f68   // 3.10.1.12: 0x1fddbe0
#define SLOT_POST       2
// "direct" (no undo step): Project+0x1c8 = the current Sequence. Sequence+0x138 = its tempo property (a float property:
// value at +0x50 = Sequence+0x188); Sequence+0x190 = a std::function that clamps the tempo (invoker at +0x1a8, range
// 20..999 in its storage). The MPC's SetSequenceTempoCommand does clamp + property set (rva 0x14f70e0); "direct" does
// the same without the command, so the MPC adds no undo step.
#define OFF_PJ_SEQUENCE 0x1c8
// The project's sequence slots (MEASURED 2026-12-12, notes/mpc-plugins/tempo-automation-research.md): Project+0x13b8 =
// a juce::Array of 8Sequence pointers (data, int allocated, int used = 128). The current sequence's number = its index.
#define OFF_PJ_SEQS     0x13b8
#define OFF_SQ_TEMPO_V  0x188     // the tempo property's value (float, BPM) = the sequence's stored tempo (measured)
#define OFF_SQ_TEMPO    0x138
#define OFF_SQ_CLAMP    0x190
#define OFF_FN_INVOKER  0x18
#define RVA_PROP_SET    0x150ba60   // 3.10.1.12: 0x14f70e0

typedef void (*SetTempoFn)(void* factory, float bpm);
typedef int (*PostFn)(void* enqueuer, void* job, uintptr_t tag);

typedef void (*PropSetFn)(void* property, float value);
typedef float (*ClampFn)(const void* storage, const float* value);
typedef struct { uintptr_t factory; float bpm; int direct; } TempoJobData;
typedef struct { void (*invoke)(void*); int (*manage)(int, void*, void*); TempoJobData data; } TempoJob;

static uintptr_t exe_base;          // load base of the MPC app (set at start-up)
static uintptr_t cf_obj, cf_vptr;   // the CommandFactory found by the last search
static SetTempoFn set_tempo_fn;
static PropSetFn prop_set_fn;
static _Atomic long tempo_ran;      // jobs run (for the log and the test)
static uint64_t tempo_tag_anchor;   // our jobs' tag: a static address, never freed

static int is_class(uintptr_t o, const char* want);

static void tempo_job_invoke(void* storage)
{
    const TempoJobData* d = (const TempoJobData*)storage;
    char tn[32] = "";
    pthread_getname_np(pthread_self(), tn, sizeof tn);
    if (!d->direct) {
        set_tempo_fn((void*)d->factory, d->bpm);
        atomic_fetch_add(&tempo_ran, 1);
        logf_("tempo %.3f set on thread %ld \"%s\"", (double)d->bpm, (long)syscall(SYS_gettid), tn);
        return;
    }
    // Read the current sequence again here (on the MPC's thread): the user may have changed it after the post.
    uintptr_t seq = rd_ptr(rd_ptr(d->factory + OFF_CF_PROJECT) + OFF_PJ_SEQUENCE);
    uintptr_t inv = seq ? rd_ptr(seq + OFF_SQ_CLAMP + OFF_FN_INVOKER) : 0;
    Map* mi = inv ? map_of(inv) : NULL;
    if (!is_class(seq, "8Sequence") || !mi || !mi->x) { logf_("tempo %.3f direct: no current sequence", (double)d->bpm); return; }
    float v = ((ClampFn)inv)((const void*)(seq + OFF_SQ_CLAMP), &d->bpm);
    prop_set_fn((void*)(seq + OFF_SQ_TEMPO), v);
    atomic_fetch_add(&tempo_ran, 1);
    logf_("tempo %.3f (clamped %.3f) set direct on thread %ld \"%s\"", (double)d->bpm, (double)v, (long)syscall(SYS_gettid), tn);
}

static int tempo_job_manage(int op, void* src, void* dst)
{
    if (op == 0) { memcpy(dst, src, sizeof(TempoJobData)); return 0; }
    return op == 2;
}

static int is_class(uintptr_t o, const char* want)
{
    char nm[128];
    return o && class_of_obj(o, nm, sizeof nm) && strcmp(nm, want) == 0;
}

static int factory_ok(uintptr_t o)
{
    return o && rd_ptr(o) == cf_vptr && is_class(rd_ptr(o + OFF_CF_QUEUES), "12ThreadQueues")
           && is_class(rd_ptr(o + OFF_CF_PROJECT), "7Project") && is_class(rd_ptr(o + OFF_CF_SEQTIME), "13SequencerTime");
}

// One pass over the writable memory for the CommandFactory (about as long as the track search, once per app run).
static uintptr_t find_factory(void)
{
    if (cf_obj && factory_ok(cf_obj)) return cf_obj;
    cf_obj = 0;
    load_maps();
    uint8_t* buf = mmap(NULL, PB_CHUNK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) return 0;
    int here;
    uintptr_t probe = (uintptr_t)&here;
    uintptr_t last_bad = 0;
    for (int mi = 0; mi < nmaps && !cf_obj; ++mi) {
        Map* m = &maps[mi];
        if (skip_map(m, (uintptr_t)buf, probe)) continue;
        for (uintptr_t a = m->lo; a < m->hi && !cf_obj; a += PB_CHUNK) {
            size_t n = m->hi - a < PB_CHUNK ? m->hi - a : PB_CHUNK;
            if (!safe_read(a, buf, n)) continue;
            const uintptr_t* w = (const uintptr_t*)buf;
            for (size_t i = 0; i < n / 8; ++i) {
                uintptr_t v = w[i];
                if (!v || (v & 7) || v == last_bad) continue;
                if (!cf_vptr) {
                    Map* mv = map_of(v);
                    if (!mv || !mv->file || !mv->r || mv->x || mv->w) continue;
                    char nm[128];
                    intptr_t top = 1;
                    if (!(class_of_vptr(v, nm, sizeof nm) && strcmp(nm, "14CommandFactory") == 0 && safe_read(v - 16, &top, 8)
                          && top == 0)) { last_bad = v; continue; }
                    cf_vptr = v;
                } else if (v != cf_vptr) continue;
                if (factory_ok(a + i * 8)) { cf_obj = a + i * 8; break; }
            }
        }
    }
    munmap(buf, PB_CHUNK);
    return cf_obj;
}

// The setter's first instructions (bti c; ldr x1, [x0, #0x28]; ldrb w1, [x1, #0xa48]; the same in 3.10.1.12 and 3.11.0.12): a second check
// besides the build ID before paramBridge calls a fixed address.
static const uint32_t set_tempo_code[3] = { 0xd503245f, 0xf9401401, 0x39692021 };

// The property setter's first instructions on 3.11.0.12 (paciasp; sub sp, sp, #0x70; adrp x1, ...; the adrp word
// depends on the build: 3.10.1.12 had 0x900352e1).
static const uint32_t prop_set_code[3] = { 0xd503233f, 0xd101c3ff, 0x90035cc1 };

static const char* tempo_prop_setter(void)
{
    if (prop_set_fn) return NULL;
    const char* t = getenv("PARAMBRIDGE_PROPSET_FN");   // tests only: the address of a fake property setter
    uintptr_t f = t && *t ? (uintptr_t)strtoull(t, NULL, 16) : (exe_base ? exe_base + RVA_PROP_SET : 0);
    if (!f) return "tempo property setter not found";
    if (!(t && *t)) {
        uint32_t code[3];
        Map* m = map_of(f);
        if (!m || !m->x || !safe_read(f, code, sizeof code) || memcmp(code, prop_set_code, sizeof code) != 0)
            return "tempo property setter not recognised";
    }
    prop_set_fn = (PropSetFn)f;
    return NULL;
}

static const char* tempo_setter(void)
{
    if (set_tempo_fn) return NULL;
    const char* t = getenv("PARAMBRIDGE_TEMPO_FN");   // tests only: the address of a fake setter
    uintptr_t f = t && *t ? (uintptr_t)strtoull(t, NULL, 16) : (exe_base ? exe_base + RVA_SET_TEMPO : 0);
    if (!f) return "tempo setter not found";
    if (!(t && *t)) {
        uint32_t code[3];
        Map* m = map_of(f);
        if (!m || !m->x || !safe_read(f, code, sizeof code) || memcmp(code, set_tempo_code, sizeof code) != 0)
            return "tempo setter not recognised";
    }
    set_tempo_fn = (SetTempoFn)f;
    return NULL;
}

// The running tempo (SequencerTime+0x208). NULL = ok, else an error text. Caller holds g_work.
static const char* tempo_read(double* bpm)
{
    uintptr_t cf = find_factory();
    if (!cf) return "no command factory found";
    uintptr_t st = rd_ptr(cf + OFF_CF_SEQTIME);
    if (!st || !safe_read(st + OFF_ST_BPM, bpm, sizeof *bpm)) return "tempo not readable";
    return NULL;
}

// The index (0..) of the current sequence in the project's sequence slots. NULL = ok, else an error text.
static const char* seq_read(int* idx)
{
    uintptr_t cf = find_factory();
    if (!cf) return "no command factory found";
    uintptr_t pj = rd_ptr(cf + OFF_CF_PROJECT);
    uintptr_t cur = pj ? rd_ptr(pj + OFF_PJ_SEQUENCE) : 0;
    if (!is_class(cur, "8Sequence")) return "no current sequence";
    uintptr_t arr = rd_ptr(pj + OFF_PJ_SEQS);
    int32_t used = 0;
    if (!arr || !safe_read(pj + OFF_PJ_SEQS + 12, &used, sizeof used) || used < 1 || used > 4096) return "sequence list not readable";
    for (int k = 0; k < used; ++k)
        if (rd_ptr(arr + 8 * (uintptr_t)k) == cur) { *idx = k; return NULL; }
    return "current sequence not in the list";
}

// The stored tempo of sequence slot idx (0..). NULL = ok, else an error text.
static const char* seq_tempo_read(int idx, float* bpm)
{
    uintptr_t cf = find_factory();
    if (!cf) return "no command factory found";
    uintptr_t pj = rd_ptr(cf + OFF_CF_PROJECT);
    uintptr_t arr = pj ? rd_ptr(pj + OFF_PJ_SEQS) : 0;
    int32_t used = 0;
    if (!arr || !safe_read(pj + OFF_PJ_SEQS + 12, &used, sizeof used) || used < 1 || used > 4096) return "sequence list not readable";
    if (idx < 0 || idx >= used) return "no such sequence";
    uintptr_t sq = rd_ptr(arr + 8 * (uintptr_t)idx);
    if (!is_class(sq, "8Sequence") || !safe_read(sq + OFF_SQ_TEMPO_V, bpm, sizeof *bpm) || !isfinite(*bpm)) return "sequence tempo not readable";
    return NULL;
}

// Posts one tempo job to the MPC's main-thread queue (as the Q-Link tempo knob). NULL = queued, else an error text.
// Caller holds g_work.
static const char* tempo_post(double v, int direct)
{
    uintptr_t cf = find_factory();
    if (!cf) return "no command factory found";
    const char* err = direct ? tempo_prop_setter() : tempo_setter();
    if (err) return err;
    uintptr_t tq = rd_ptr(cf + OFF_CF_QUEUES);
    uintptr_t enq = tq + OFF_TQ_ENQUEUER;
    uintptr_t vt = rd_ptr(enq);
    char nm[128];
    if (!tq || !class_of_vptr(vt, nm, sizeof nm) || strcmp(nm, "20LockingQueueEnqueuer") != 0) return "tempo queue not recognised";
    PostFn post = (PostFn)rd_ptr(vt + 8 * SLOT_POST);
    Map* mp = map_of((uintptr_t)post);
    if (!mp || !mp->x) return "tempo queue not recognised";
    TempoJob job = { tempo_job_invoke, tempo_job_manage, { cf, (float)v, direct } };
    int ok = post((void*)enq, &job, (uintptr_t)&tempo_tag_anchor & ~(uintptr_t)3) & 0xff;
    tempo_job_manage(1, &job.data, NULL);
    return ok ? NULL : "tempo queue full";
}

static void cmd_tempo(Out* o, char** tok, int nt)
{
    if (nt < 2) {
        double bpm = 0;
        const char* e = tempo_read(&bpm);
        if (e) { out_add(o, "ERR %s\n", e); return; }
        out_add(o, "OK bpm=%.3f\n", bpm);
        return;
    }
    char* end = NULL;
    double v = strtod(tok[1], &end);
    if (!end || *end || !isfinite(v)) { out_add(o, "ERR bad tempo\n"); return; }
    int direct = 0;
    if (nt >= 3) {
        if (strcasecmp(tok[2], "direct") != 0 || nt > 3) { out_add(o, "ERR usage: tempo [<bpm> [direct]]\n"); return; }
        direct = 1;
    }
    const char* err = tempo_post(v, direct);
    if (err) { out_add(o, "ERR %s\n", err); return; }
    out_add(o, "OK queued bpm=%.3f%s\n", (double)(float)v, direct ? " direct" : "");
}

// SEQ: the number (1..) of the current sequence and its tempo (0.5.0)
static void cmd_seq(Out* o)
{
    int k = -1;
    const char* e = seq_read(&k);
    if (e) { out_add(o, "ERR %s\n", e); return; }
    float t = 0;
    if (seq_tempo_read(k, &t)) { out_add(o, "OK seq=%d\n", k + 1); return; }
    out_add(o, "OK seq=%d tempo=%.3f\n", k + 1, (double)t);
}

static void handle_line(char* line, Out* o)
{
    char* tok[MAXTOK];
    int nt = tokenize(line, tok);
    if (nt == 0) return;
    const char* c = tok[0];
    if (strcasecmp(c, "HELLO") == 0) cmd_hello(o);
    else if (strcasecmp(c, "TRACKS") == 0) cmd_tracks(o);
    else if (strcasecmp(c, "PARAMS") == 0) cmd_params(o, tok, nt);
    else if (strcasecmp(c, "GET") == 0) cmd_get(o, tok, nt);
    else if (strcasecmp(c, "SET") == 0) cmd_set(o, tok, nt);
    else if (strcasecmp(c, "RAMP") == 0) cmd_ramp(o, tok, nt);
    else if (strcasecmp(c, "STOP") == 0) cmd_stop(o, tok, nt);
    else if (strcasecmp(c, "LATENCY") == 0) cmd_latency(o, tok, nt);
    else if (strcasecmp(c, "WATCH") == 0) cmd_watch(o, tok, nt);
    else if (strcasecmp(c, "TEMPO") == 0) cmd_tempo(o, tok, nt);
    else if (strcasecmp(c, "SEQ") == 0) cmd_seq(o);
    else out_add(o, "ERR unknown command\n");
}

// =====================================================================================================
// Part 7b: in-process API (param_bridge_api.h)
// =====================================================================================================

// Bounded MPMC queue (Vyukov): set() from any non-audio thread, drained by the server thread.
#define PB_QSIZE 1024
typedef struct { _Atomic size_t seq; int track, inst, id; float value; } QCell;
static QCell q_cells[PB_QSIZE];
static _Atomic size_t q_head, q_tail;
static int q_efd = -1;   // eventfd: wakes the server thread

static void q_init(void)
{
    for (size_t i = 0; i < PB_QSIZE; ++i) atomic_store_explicit(&q_cells[i].seq, i, memory_order_relaxed);
}

static int q_push(int track, int inst, int id, float value)
{
    size_t pos = atomic_load_explicit(&q_tail, memory_order_relaxed);
    for (;;) {
        QCell* c = &q_cells[pos % PB_QSIZE];
        size_t seq = atomic_load_explicit(&c->seq, memory_order_acquire);
        intptr_t d = (intptr_t)seq - (intptr_t)pos;
        if (d == 0) {
            if (atomic_compare_exchange_weak_explicit(&q_tail, &pos, pos + 1, memory_order_relaxed, memory_order_relaxed)) {
                c->track = track; c->inst = inst; c->id = id; c->value = value;
                atomic_store_explicit(&c->seq, pos + 1, memory_order_release);
                return 1;
            }
        } else if (d < 0) {
            return 0;   // full
        } else {
            pos = atomic_load_explicit(&q_tail, memory_order_relaxed);
        }
    }
}

static int q_pop(int* track, int* inst, int* id, float* value)
{
    size_t pos = atomic_load_explicit(&q_head, memory_order_relaxed);
    for (;;) {
        QCell* c = &q_cells[pos % PB_QSIZE];
        size_t seq = atomic_load_explicit(&c->seq, memory_order_acquire);
        intptr_t d = (intptr_t)seq - (intptr_t)(pos + 1);
        if (d == 0) {
            if (atomic_compare_exchange_weak_explicit(&q_head, &pos, pos + 1, memory_order_relaxed, memory_order_relaxed)) {
                *track = c->track; *inst = c->inst; *id = c->id; *value = c->value;
                atomic_store_explicit(&c->seq, pos + PB_QSIZE, memory_order_release);
                return 1;
            }
        } else if (d < 0) {
            return 0;   // empty
        } else {
            pos = atomic_load_explicit(&q_head, memory_order_relaxed);
        }
    }
}

// API v4 tempo_set: only the latest value waits; the server thread posts it (the no-undo "direct" path).
static _Atomic uint32_t tempo_api_bits;   // the float's bits
static _Atomic int tempo_api_pending;
static void tempo_api_drain(void)
{
    if (!atomic_exchange(&tempo_api_pending, 0)) return;
    uint32_t b = atomic_load(&tempo_api_bits);
    float v;
    memcpy(&v, &b, sizeof v);
    const char* e = tempo_post(v, 1);
    if (e) logf_("tempo_set %.3f: %s", (double)v, e);
}

// Server thread, under g_work: applies every queued change (and a pending API tempo). A queued change also replaces a
// running ramp.
static void q_drain(void)
{
    tempo_api_drain();
    int track, inst, id;
    float v;
    while (q_pop(&track, &inst, &id, &v)) {
        if (v < 0.f) v = 0.f;
        if (v > 1.f) v = 1.f;
        Target t;
        if (resolve_track(track, &t)) continue;
        int r = ramp_find(track, inst, id);
        if (r >= 0) ramps[r].active = 0;
        t.set((void*)t.aps, inst, id, v);
        note_write(track, inst, id);
    }
}

static int api_set(int track, int inst, int id, float value)
{
    if (!q_push(track, inst, id, value)) return 0;
    uint64_t one = 1;
    if (q_efd >= 0) { ssize_t w = write(q_efd, &one, 8); (void)w; }
    return 1;
}

static int api_get(int track, int inst, int id, float* value)
{
    pthread_mutex_lock(&g_work);
    Target t;
    int ok = resolve_track(track, &t) == NULL;
    if (ok) *value = t.get((void*)t.aps, inst, id);
    pthread_mutex_unlock(&g_work);
    return ok ? 0 : -1;
}

// Normal tracks: the track list up to the first master track.
static int normal_track_count_locked(void)
{
    if (!ensure_tracks()) return 0;
    for (int n = 1; n <= run_len; ++n) {
        Target t;
        if (!resolve_track(n, &t) && is_master_class(t.prog_cls)) return n - 1;
    }
    return run_len;
}

static int api_track_count(void)
{
    pthread_mutex_lock(&g_work);
    int n = normal_track_count_locked();
    pthread_mutex_unlock(&g_work);
    return n;
}

static int api_track_info(int track, char* type, int tl, char* plugin, int pl)
{
    pthread_mutex_lock(&g_work);
    Target t;
    int rc = -1;
    if (track >= 1 && track <= normal_track_count_locked() && !resolve_track(track, &t)) {
        const char* ty = track_type(t.prog_cls);
        if (type && tl > 0) snprintf(type, (size_t)tl, "%s", ty ? ty : "other");
        if (plugin && pl > 0) {
            if (strcmp(t.prog_cls, "13PluginProgram") == 0) plugin_name(&t, plugin, (size_t)pl);
            else plugin[0] = 0;
        }
        rc = 0;
    }
    pthread_mutex_unlock(&g_work);
    return rc;
}

static AEffect* track_effect_locked(int track)
{
    Target t;
    if (resolve_track(track, &t)) return NULL;
    return effect_of_juce(plugin_obj(&t));
}

static int api_plug_param_count(int track)
{
    pthread_mutex_lock(&g_work);
    AEffect* e = track_effect_locked(track);
    int n = e ? e->numParams : -1;
    pthread_mutex_unlock(&g_work);
    return n;
}

static int api_plug_param_automatable(int track, int index)
{
    pthread_mutex_lock(&g_work);
    AEffect* e = track_effect_locked(track);
    int rc = -1;
    if (e && index >= 0 && index < e->numParams) rc = vst_automatable(e, index);
    pthread_mutex_unlock(&g_work);
    return rc;
}

static int api_plug_param_name(int track, int index, char* out, int n)
{
    pthread_mutex_lock(&g_work);
    AEffect* e = track_effect_locked(track);
    int rc = -1;
    if (e && index >= 0 && index < e->numParams && out && n > 0) {
        char nm[256] = { 0 };
        e->dispatcher(e, effGetParamName, index, 0, nm, 0);
        snprintf(out, (size_t)n, "%s", nm);
        rc = 0;
    }
    pthread_mutex_unlock(&g_work);
    return rc;
}

// 0.3.4: the API table is the old (listed) part of pb_params, so the seqs' lists stay as they were
static int listed_idx[PB_NPARAMS];
static int n_listed = -1;
static void build_listed(void)
{
    if (n_listed >= 0) return;
    n_listed = 0;
    for (int i = 0; i < PB_NPARAMS; ++i) if (pb_params[i].flags & PB_F_LISTED) listed_idx[n_listed++] = i;
}
static int api_param_table_count(void) { build_listed(); return n_listed; }

static int api_param_table_entry(int i, int* id, const char** name, int* lo, int* hi)
{
    build_listed();
    if (i < 0 || i >= n_listed) return -1;
    const PbParam* p = &pb_params[listed_idx[i]];
    if (id) *id = p->id;
    if (name) *name = p->name;
    if (lo) *lo = p->lo;
    if (hi) *hi = p->hi;
    return 0;
}

// 0.7.0 (API 6): the kind of a parameter id: PB_PF_LISTED, PB_PF_INSTRUMENT (per pad / keygroup: the PB_F_KG set,
// layers included), PB_PF_LAYER ("Layer n ..."); -1 = unknown id.
static int api_param_flags(int id)
{
    for (int i = 0; i < PB_NPARAMS; ++i)
        if (pb_params[i].id == id) {
            int f = 0;
            if (pb_params[i].flags & PB_F_LISTED) f |= PB_PF_LISTED;
            if (pb_params[i].flags & PB_F_KG) f |= PB_PF_INSTRUMENT;
            const char* n = pb_params[i].name;
            if (strncmp(n, "Layer ", 6) == 0 && n[6] >= '1' && n[6] <= '8' && n[7] == ' ') f |= PB_PF_LAYER;
            return f;
        }
    return -1;
}

// 0.3.4 (API 3): name and display range of any MPC parameter id (the full registry). 0 = ok, -1 = unknown id.
static int api_param_name(int id, char* out, int n, int* lo, int* hi)
{
    for (int i = 0; i < PB_NPARAMS; ++i)
        if (pb_params[i].id == id) {
            if (out && n > 0) snprintf(out, (size_t)n, "%s", pb_params[i].name);
            if (lo) *lo = pb_params[i].lo;
            if (hi) *hi = pb_params[i].hi;
            return 0;
        }
    return -1;
}

static int api_display(int track, int inst, int id, float v, char* out, int n)
{
    if (!out || n <= 0) return -1;
    pthread_mutex_lock(&g_work);
    Target t;
    int rc = -1;
    if (!resolve_track(track, &t)) {
        Param p;
        memset(&p, 0, sizeof p);
        p.inst = inst;
        p.id = id;
        p.vst_index = -1;
        if (inst == INST_PLUG && id >= PLUG_ID_BASE) {
            p.effect = effect_of_juce(plugin_obj(&t));
            p.vst_index = id - PLUG_ID_BASE;
            // The plugin shows its current value; for another value, use the table/plain number.
            if (p.effect && p.vst_index < p.effect->numParams) {
                float cur = p.effect->getParameter(p.effect, p.vst_index);
                if (fabsf(cur - v) > 1e-6f) p.effect = NULL;
            } else {
                p.effect = NULL;
            }
        } else {
            for (int i = 0; i < PB_NPARAMS; ++i) if (pb_params[i].id == id) { p.table = &pb_params[i]; break; }
        }
        char d[300];
        format_display(&p, v, d, sizeof d);
        size_t L = strlen(d);
        if (L >= 2 && d[0] == '"' && d[L - 1] == '"') { d[L - 1] = 0; memmove(d, d + 1, L - 1); }
        if (strcmp(d, "?") == 0) snprintf(d, sizeof d, "%.3f", v);
        snprintf(out, (size_t)n, "%s", d);
        rc = 0;
    }
    pthread_mutex_unlock(&g_work);
    return rc;
}

// ---- move-to-assign: watch for the parameter the user moves ----
// watch_begin takes a snapshot of every candidate value of the normal tracks: drum pads (inst 0..127, pad ids
// 512..553), the program level (inst 257, every table id), plugins (inst 256, id 4096 + index; VST: numParams,
// built-ins: the first 256). watch_poll reads them again and returns the first one that changed.
#define W_MAX 40000
#define W_KEYGROUPS 16        // LEARN watches keygroups 1-16
#define W_SETTLE_NS 300000000ull   // 0.3.4: a value that changes in the first 0.3 s changes by itself: ignored
static uint64_t w_t0;
typedef struct { int16_t track, inst; int32_t id; float v; uint8_t noisy; } WItem;
static WItem w_items[W_MAX];
static int w_n;
static uint32_t w_epoch;

static void w_add(int track, int inst, int id, float v)
{
    if (w_n < W_MAX) { w_items[w_n].track = (int16_t)track; w_items[w_n].inst = (int16_t)inst; w_items[w_n].id = id; w_items[w_n].v = v; w_items[w_n].noisy = 0; w_n++; }
}

static int api_watch_begin(void)
{
    pthread_mutex_lock(&g_work);
    w_n = 0;
    int nt = normal_track_count_locked();
    for (int tr = 1; tr <= nt; ++tr) {
        Target t;
        if (resolve_track(tr, &t)) continue;
        void* a = (void*)t.aps;
        if (strcmp(t.prog_cls, "11DrumProgram") == 0)
            for (int pad = 0; pad < 128; ++pad)
                for (int id = 512; id <= 553; ++id) w_add(tr, pad, id, t.get(a, pad, id));
        if (strcmp(t.prog_cls, "13PluginProgram") == 0) {
            uintptr_t j = plugin_obj(&t);
            if (j) {
                AEffect* e = effect_of_juce(j);
                int np = e ? e->numParams : 256;
                if (np > 4095) np = 4095;
                for (int i = 0; i < np; ++i) {
                    if (e && !vst_automatable(e, i)) continue;   // 0.4.1: not an automation target (display, setup)
                    w_add(tr, INST_PLUG, PLUG_ID_BASE + i, t.get(a, INST_PLUG, PLUG_ID_BASE + i));
                }
            }
        }
        // Keygroup tracks: keygroups 1-16, every per-keygroup parameter (PB_F_KG)
        const int is_kg = strcmp(t.prog_cls, "15KeygroupProgram") == 0, is_cv = strcmp(t.prog_cls, "9CVProgram") == 0;
        if (is_kg)
            for (int k = 0; k < W_KEYGROUPS; ++k)
                for (int i = 0; i < PB_NPARAMS; ++i)
                    if (pb_params[i].flags & PB_F_KG) w_add(tr, k, pb_params[i].id, t.get(a, k, pb_params[i].id));
        // program level: the listed ids (as before); keygroup and CV tracks: every other id too (CV Out, LFO, Env ...)
        for (int i = 0; i < PB_NPARAMS; ++i) {
            int id = pb_params[i].id;
            if (id >= 512 && id <= 553) continue;   // pad ids: per pad above
            if (!(pb_params[i].flags & PB_F_LISTED) && !is_cv && !is_kg) continue;
            if (is_kg && (pb_params[i].flags & PB_F_KG)) continue;   // per keygroup above
            w_add(tr, INST_PROG, id, t.get(a, INST_PROG, id));
        }
    }
    w_epoch = project_epoch;
    w_t0 = now_ns();
    int n = w_n;
    pthread_mutex_unlock(&g_work);
    return n;
}

// 1 = found (track, inst, id, value), 0 = nothing moved yet, -1 = the project changed (call watch_begin again).
static int api_watch_poll(int* track, int* inst, int* id, float* value)
{
    pthread_mutex_lock(&g_work);
    int rc = 0;
    if (!ensure_tracks() || project_epoch != w_epoch) { rc = -1; goto done; }
    int last_tr = -1;
    Target t;
    int tok = 0;
    for (int k = 0; k < w_n; ++k) {
        WItem* w = &w_items[k];
        if (w->track != last_tr) { last_tr = w->track; tok = resolve_track(w->track, &t) == NULL; }
        if (!tok) continue;
        float v = t.get((void*)t.aps, w->inst, w->id);
        if (fabsf(v - w->v) > 1e-4f) {
            // Not a move by the user: a value that changes by itself (in the first 0.3 s
            // or before), or one that paramBridge wrote in the last second
            const uint64_t now = now_ns();
            if (w->noisy || now - w_t0 < W_SETTLE_NS) { w->noisy = 1; w->v = v; continue; }
            if (recently_written(w->track, w->inst, w->id, now)) { w->v = v; continue; }
            *track = w->track; *inst = w->inst; *id = w->id; *value = v;
            w->v = v;
            rc = 1;
            goto done;
        }
    }
done:
    pthread_mutex_unlock(&g_work);
    return rc;
}

static void api_watch_end(void)
{
    pthread_mutex_lock(&g_work);
    w_n = 0;
    pthread_mutex_unlock(&g_work);
}

// Version 4 (paramBridge 0.4.1): the MPC tempo. tempo_get may block (first call: the CommandFactory search, about as
// long as the track search). tempo_set never blocks: the latest value is posted by paramBridge's thread.
static int api_tempo_get(double* bpm)
{
    pthread_mutex_lock(&g_work);
    const char* e = tempo_read(bpm);
    pthread_mutex_unlock(&g_work);
    return e ? -1 : 0;
}
static int api_tempo_set(float bpm)
{
    if (!isfinite(bpm)) return 0;
    uint32_t b;
    memcpy(&b, &bpm, sizeof b);
    atomic_store(&tempo_api_bits, b);
    atomic_store(&tempo_api_pending, 1);
    uint64_t one = 1;
    if (q_efd >= 0) { ssize_t w = write(q_efd, &one, 8); (void)w; }
    return 1;
}

// Version 5: the current sequence's index (0..), -1 = not found. May block (first call: the CommandFactory search).
static int api_seq_current(void)
{
    int k = -1;
    pthread_mutex_lock(&g_work);
    const char* e = seq_read(&k);
    pthread_mutex_unlock(&g_work);
    return e ? -1 : k;
}

// Version 5: the stored tempo of sequence slot idx (0..); 0 = ok, -1 = not found. May block (first call).
static int api_seq_tempo(int idx, float* bpm)
{
    pthread_mutex_lock(&g_work);
    const char* e = seq_tempo_read(idx, bpm);
    pthread_mutex_unlock(&g_work);
    return e ? -1 : 0;
}

static const PbApi pb_api = {
    PB_API_VERSION, api_set, api_get, api_track_count, api_track_info, api_plug_param_count,
    api_plug_param_name, api_param_table_count, api_param_table_entry, api_display,
    api_watch_begin, api_watch_poll, api_watch_end, api_param_name, api_plug_param_automatable,
    api_tempo_get, api_tempo_set, api_seq_current, api_seq_tempo, api_param_flags,
};

__attribute__((visibility("default"))) const PbApi* paramBridge_api(int version)
{
    if (!armed || version < 2 || version > PB_API_VERSION) return NULL;   // 0.3.4: API 3 extends API 2; 0.4.1: API 4 extends 3; 5 extends 4; 6 extends 5
    return &pb_api;
}

// =====================================================================================================
// Part 8: socket server
// =====================================================================================================

typedef struct { int fd; char in[2048]; size_t n; } Client;

static char sock_path[108] = PB_DEFAULT_SOCK;

static void write_all(int fd, const char* p, size_t n)
{
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0) { if (errno == EINTR) continue; return; }
        p += k;
        n -= (size_t)k;
    }
}

static void* server_thread(void* arg)
{
    (void)arg;
    pthread_setname_np(pthread_self(), "paramBridge");
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (ls < 0) { logf_("socket() failed"); return NULL; }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", sock_path);
    unlink(sock_path);
    if (bind(ls, (struct sockaddr*)&sa, sizeof sa) != 0 || listen(ls, 8) != 0) {
        logf_("bind/listen %s failed", sock_path);
        close(ls);
        return NULL;
    }
    chmod(sock_path, 0660);
    logf_("listening on %s", sock_path);

    Client cl[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; ++i) cl[i].fd = -1;
    Out o = { malloc(4096), 0, 4096 };
    uint64_t next_tick = now_ns();

    for (;;) {
        struct pollfd pf[MAX_CLIENTS + 2];
        int np = 0;
        pf[np].fd = ls; pf[np].events = POLLIN; np++;
        pf[np].fd = q_efd; pf[np].events = POLLIN; np++;
        for (int i = 0; i < MAX_CLIENTS; ++i) if (cl[i].fd >= 0) { pf[np].fd = cl[i].fd; pf[np].events = POLLIN; np++; }
        int any = 0;
        for (int i = 0; i < MAX_RAMPS; ++i) any |= ramps[i].active;
        int timeout = -1;   // sleep until a command, a queued change or a ramp tick
        if (any) {
            uint64_t now = now_ns();
            timeout = next_tick > now ? (int)((next_tick - now + 999999ull) / 1000000ull) : 0;   // round up: no spinning
        }
        int r = poll(pf, (nfds_t)np, timeout);
        if (pf[1].revents & POLLIN) {
            uint64_t cnt;
            ssize_t rr = read(q_efd, &cnt, 8);
            (void)rr;
        }
        pthread_mutex_lock(&g_work);
        q_drain();
        pthread_mutex_unlock(&g_work);
        if (any && now_ns() >= next_tick) {
            pthread_mutex_lock(&g_work);
            ramps_tick();
            pthread_mutex_unlock(&g_work);
            next_tick = now_ns() + (uint64_t)RAMP_TICK_MS * 1000000ull;
        } else if (!any) {
            next_tick = now_ns();
        }
        if (r <= 0) continue;
        if (pf[0].revents & POLLIN) {
            int fd = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
            if (fd >= 0) {
                int placed = 0;
                for (int i = 0; i < MAX_CLIENTS; ++i)
                    if (cl[i].fd < 0) { cl[i].fd = fd; cl[i].n = 0; placed = 1; break; }
                if (!placed) { write_all(fd, "ERR too many clients\n", 21); close(fd); }
            }
        }
        for (int k = 2; k < np; ++k) {
            if (!(pf[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            Client* c = NULL;
            for (int i = 0; i < MAX_CLIENTS; ++i) if (cl[i].fd == pf[k].fd) c = &cl[i];
            if (!c) continue;
            ssize_t n = read(c->fd, c->in + c->n, sizeof c->in - 1 - c->n);
            if (n <= 0) { close(c->fd); c->fd = -1; continue; }
            c->n += (size_t)n;
            for (;;) {
                char* nl = memchr(c->in, '\n', c->n);
                if (!nl) {
                    if (c->n >= sizeof c->in - 1) c->n = 0;   // overlong line: drop it
                    break;
                }
                *nl = 0;
                if (nl > c->in && nl[-1] == '\r') nl[-1] = 0;
                o.len = 0;
                o.buf[0] = 0;
                pthread_mutex_lock(&g_work);
                handle_line(c->in, &o);
                pthread_mutex_unlock(&g_work);
                if (o.len) write_all(c->fd, o.buf, o.len);
                size_t used = (size_t)(nl - c->in) + 1;
                memmove(c->in, nl + 1, c->n - used);
                c->n -= used;
            }
        }
    }
    return NULL;
}

// =====================================================================================================
// Part 9: start-up
// =====================================================================================================

// GNU build ID of the main executable, read from its PT_NOTE in memory.
static int exe_build_id_matches(void)
{
    load_maps();
    char exe[512];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k <= 0) return 0;
    exe[k] = 0;
    uintptr_t base = 0;
    for (int i = 0; i < nmaps; ++i) if (strcmp(maps[i].path, exe) == 0) { base = maps[i].lo; break; }
    if (!base) return 0;
    exe_base = base;
    unsigned char eh[64];
    if (!safe_read(base, eh, sizeof eh) || memcmp(eh, "\x7f" "ELF", 4) != 0) return 0;
    uint64_t phoff;
    uint16_t phes, phn;
    memcpy(&phoff, eh + 32, 8);
    memcpy(&phes, eh + 54, 2);
    memcpy(&phn, eh + 56, 2);
    for (int i = 0; i < phn; ++i) {
        unsigned char ph[56];
        if (!safe_read(base + phoff + (uint64_t)i * phes, ph, sizeof ph)) return 0;
        uint32_t type;
        uint64_t vaddr, filesz;
        memcpy(&type, ph, 4);
        memcpy(&vaddr, ph + 16, 8);
        memcpy(&filesz, ph + 32, 8);
        if (type != 4 || filesz > 4096) continue;
        unsigned char note[4096];
        if (!safe_read(base + vaddr, note, filesz)) return 0;
        size_t p = 0;
        while (p + 12 <= filesz) {
            uint32_t nn, ds, nt;
            memcpy(&nn, note + p, 4);
            memcpy(&ds, note + p + 4, 4);
            memcpy(&nt, note + p + 8, 4);
            size_t q = p + 12 + ((nn + 3) & ~3u);
            if (nt == 3 && nn == 4 && memcmp(note + p + 12, "GNU", 4) == 0 && ds == 20 && q + 20 <= filesz)
                return memcmp(note + q, pb_build_id, 20) == 0;
            p = q + ((ds + 3) & ~3u);
        }
    }
    return 0;
}

__attribute__((constructor)) static void pb_init(void)
{
    const char* want = getenv("PARAMBRIDGE_EXE");   // tests only
    int test = want && *want;
    if (!test) want = "/usr/bin/MPC";
    char exe[512];
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k <= 0) return;
    exe[k] = 0;
    if (strcmp(exe, want) != 0) return;
    const char* dis = getenv("PARAMBRIDGE_DISABLE");
    if (dis && strcmp(dis, "1") == 0) return;
    struct stat st;
    if (stat(PB_DISABLE_FILE, &st) == 0) { logf_("disabled by %s", PB_DISABLE_FILE); return; }
    if (!test && !exe_build_id_matches()) { logf_("MPC build not supported (build ID differs); staying inert"); return; }
    const char* sp = getenv("PARAMBRIDGE_SOCK");    // tests only
    if (test && sp && *sp) snprintf(sock_path, sizeof sock_path, "%s", sp);

    q_init();
    q_efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    armed = 1;
    pthread_t th;
    if (pthread_create(&th, NULL, server_thread, NULL) == 0) pthread_detach(th);
    logf_("paramBridge %s armed", PB_VERSION);
}
