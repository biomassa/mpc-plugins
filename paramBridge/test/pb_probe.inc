// paramBridge research probe (MIT licence, see LICENSE in the repository root). NOT part of the normal build:
// src/param_bridge.c includes this file only when compiled with -DPB_HOOKLOG:
//   zig cc -target aarch64-linux-gnu.2.34 -O2 -fPIC -shared -DPB_HOOKLOG -o param_bridge_hook.so src/param_bridge.c -lpthread -ldl -lm
// Used 2026-12-20 to find the keygroup program's hidden ids (data/kg_hidden.txt). Commands (pbctl <command> ...):
//   HOOK <track>     log the MPC's own calls of the program setter (vtable slot 2) of that track's program class
//   UNHOOK           put the original setter back
//   HOOKLOG          print and empty the log: track inst id value caller
//   RAWGET <track> <inst> <id>, RAWSET <track> <inst> <id> <value>: no table, no safe-list guard; inst 0..258, id 555..604
// Finding: the MPC's screen, Q-Link macros and automation playback do NOT call slot 2; the hidden ids came from a project
// file's automation events and a read-only memory scan instead (notes/mpc-plugins/reverse-map-2026-12-20.tsv).
// PROBE BUILD ONLY (-DPB_HOOKLOG): logs the MPC's own calls of the program setter (vtable slot 2).
// HOOK <track> points slot 2 of that program class's setter vtable at hook_set, which records the call in a
// lock-free ring and calls the original. UNHOOK puts the original back. HOOKLOG prints and empties the ring.
typedef struct { uintptr_t aps, ra; int inst, id; float v; } HookRec;
#define HOOK_N 8192
static HookRec hook_ring[HOOK_N];
static _Atomic unsigned hook_w;
static unsigned hook_r;
typedef struct { uintptr_t vt; ApsSetFn orig; int on; } HookVt;
static HookVt hook_vts[16];
static _Atomic int hook_nvt;

__attribute__((noinline)) static void hook_set(void* aps, int inst, int id, float v)
{
    uintptr_t vt = *(uintptr_t*)aps;
    ApsSetFn f = NULL;
    int n = atomic_load(&hook_nvt);
    for (int i = 0; i < n; ++i) if (hook_vts[i].vt == vt) { f = hook_vts[i].orig; break; }
    unsigned w = atomic_fetch_add(&hook_w, 1);
    HookRec* r = &hook_ring[w % HOOK_N];
    r->aps = (uintptr_t)aps; r->ra = (uintptr_t)__builtin_return_address(0); r->inst = inst; r->id = id; r->v = v;
    if (f) f(aps, inst, id, v);
}

static const char* hook_patch(uintptr_t addr, uintptr_t val)
{
    Map* m = map_of(addr);
    if (!m) return "slot not mapped";
    long pg = sysconf(_SC_PAGESIZE);
    uintptr_t p = addr & ~(uintptr_t)(pg - 1);
    int prot = (m->r ? PROT_READ : 0) | (m->w ? PROT_WRITE : 0) | (m->x ? PROT_EXEC : 0);
    if (mprotect((void*)p, (size_t)pg, prot | PROT_READ | PROT_WRITE)) return "mprotect failed";
    __atomic_store_n((uintptr_t*)addr, val, __ATOMIC_SEQ_CST);
    mprotect((void*)p, (size_t)pg, prot);
    return NULL;
}

static void cmd_hook(Out* o, char** tok, int nt)
{
    if (nt != 2) { out_add(o, "ERR usage: hook <track>\n"); return; }
    Target t;
    const char* e = resolve_track(atoi(tok[1]), &t);
    if (e) { out_add(o, "ERR %s\n", e); return; }
    uintptr_t vt = rd_ptr(t.aps), slot = vt + 8 * SLOT_SET;
    int n = atomic_load(&hook_nvt), k = -1;
    for (int i = 0; i < n; ++i) if (hook_vts[i].vt == vt) k = i;
    if (k >= 0 && hook_vts[k].on) { out_add(o, "OK already hooked %s\n", t.prog_cls); return; }
    if (k < 0) {
        if (n >= 16) { out_add(o, "ERR too many\n"); return; }
        if ((uintptr_t)t.set == (uintptr_t)hook_set) { out_add(o, "ERR slot already ours\n"); return; }
        hook_vts[n].vt = vt; hook_vts[n].orig = t.set;
        k = n; atomic_store(&hook_nvt, n + 1);
    }
    e = hook_patch(slot, (uintptr_t)hook_set);
    if (e) { out_add(o, "ERR %s\n", e); return; }
    hook_vts[k].on = 1;
    out_add(o, "OK hooked %s vt=+%lx orig=+%lx\n", t.prog_cls, (unsigned long)(vt - exe_base), (unsigned long)((uintptr_t)hook_vts[k].orig - exe_base));
}

static void cmd_unhook(Out* o)
{
    int n = atomic_load(&hook_nvt), c = 0;
    for (int i = 0; i < n; ++i)
        if (hook_vts[i].on && !hook_patch(hook_vts[i].vt + 8 * SLOT_SET, (uintptr_t)hook_vts[i].orig)) hook_vts[i].on = 0, ++c;
    out_add(o, "OK unhooked %d\n", c);
}

static void cmd_hooklog(Out* o)
{
    unsigned w = atomic_load(&hook_w);
    if (w - hook_r > HOOK_N) { out_add(o, "# dropped %u\n", w - hook_r - HOOK_N); hook_r = w - HOOK_N; }
    int nt = ensure_tracks() ? run_len : 0;
    for (; hook_r != w; ++hook_r) {
        HookRec r = hook_ring[hook_r % HOOK_N];
        int tn = 0;
        for (int i = 1; i <= nt && !tn; ++i) { uintptr_t tr = track_at(i); if (tr && rd_ptr(tr + OFF_TRACK_PROG) + OFF_APS == r.aps) tn = i; }
        Map* m = map_of(r.ra);
        int ours = r.ra >= own_lo && r.ra < own_hi;
        out_add(o, "%d %d %d %.6f ra=%s+%lx\n", tn, r.inst, r.id, (double)r.v, ours ? "pb" : (m && m->lo <= r.ra ? "app" : "?"),
                (unsigned long)(r.ra - (ours ? own_lo : exe_base)));
    }
    out_add(o, "OK\n");
}

// PROBE: raw access without the parameter table or the guard. Targets 0..258, ids 555..604 only.
static int raw_args(Out* o, char** tok, int nt, int want, Target* t, int* inst, int* id)
{
    if (nt != want) { out_add(o, "ERR usage: rawget <track> <inst> <id> | rawset <track> <inst> <id> <value>\n"); return 0; }
    const char* e = resolve_track(atoi(tok[1]), t);
    if (e) { out_add(o, "ERR %s\n", e); return 0; }
    *inst = atoi(tok[2]); *id = atoi(tok[3]);
    if (*inst < 0 || *inst > 258 || *id < 555 || *id > 604) { out_add(o, "ERR probe allows inst 0..258, id 555..604\n"); return 0; }
    return 1;
}

static void cmd_rawget(Out* o, char** tok, int nt)
{
    Target t; int inst, id;
    if (!raw_args(o, tok, nt, 4, &t, &inst, &id)) return;
    float v = t.get((void*)t.aps, inst, id);
    out_add(o, "OK value=%.6f\n", (double)v);
}

static void cmd_rawset(Out* o, char** tok, int nt)
{
    Target t; int inst, id;
    if (!raw_args(o, tok, nt, 5, &t, &inst, &id)) return;
    float v = strtof(tok[4], NULL);
    if (!(v >= 0.f && v <= 1.f)) { out_add(o, "ERR value 0..1\n"); return; }
    t.set((void*)t.aps, inst, id, v);
    out_add(o, "OK\n");
}

// Returns 1 when c is a probe command (handled).
static int probe_command(const char* c, Out* o, char** tok, int nt)
{
    if (strcasecmp(c, "HOOK") == 0) cmd_hook(o, tok, nt);
    else if (strcasecmp(c, "UNHOOK") == 0) cmd_unhook(o);
    else if (strcasecmp(c, "HOOKLOG") == 0) cmd_hooklog(o);
    else if (strcasecmp(c, "RAWGET") == 0) cmd_rawget(o, tok, nt);
    else if (strcasecmp(c, "RAWSET") == 0) cmd_rawset(o, tok, nt);
    else return 0;
    return 1;
}
