// param_bridge_api.h: the in-process API of paramBridge for our plugins (percSeq, scalaSeq).
//
// MIT licence, see LICENSE in the repository root.
//
// A plugin loads paramBridge itself with pb_load(). If the library is missing, or the MPC build is not
// supported, pb_load() returns NULL and the plugin must work without it.
//
// Threads:
// - Never call any function from the audio thread.
// - set() never blocks: it puts the change in a queue for paramBridge's own thread. Call it from the plugin's
//   worker thread.
// - All other functions may block, up to about 1 s on the first call or after a project change (track list
//   search).
//
// Addressing: track = 1-based normal track number (as on the MPC screen); inst = pad 0..127, 256 = plugin,
// 257 = program; id = MPC parameter id (plugin parameters: 4096 + index). Values are 0..1.
// Insert effects (version 10): inst = the value insert_info() gives (it holds the insert and the effect's name), id =
// 4096 + index. set / get / display work on it only while that effect is in that insert. track can then also be a return,
// a submix or an output (after the normal tracks, see track_count_all).

#ifndef PARAM_BRIDGE_API_H
#define PARAM_BRIDGE_API_H

#include <dlfcn.h>
#include <stdint.h>

#define PB_API_VERSION 10
#define PB_INST_PLUG 256
#define PB_INST_PROG 257
#define PB_PLUG_ID_BASE 4096
#define PB_LIBRARY_PATH "/data/mpc-addins/paramBridge/param_bridge.so"

typedef struct PbApi {
    int version;
    // 1 = queued, 0 = queue full (the change is lost).
    int (*set)(int track, int inst, int id, float value);
    // 0 = ok, -1 = error (no track list, no such track/parameter).
    int (*get)(int track, int inst, int id, float* value);
    // Number of normal tracks, or 0 if no track list was found.
    int (*track_count)(void);
    // type: "drum", "plugin", "keygroup", "midi", "cv", "audio" or "other"; plugin: name, "(empty)" or "".
    int (*track_info)(int track, char* type, int type_len, char* plugin, int plugin_len);
    // Plugin tracks with a VST plugin: parameter count and names. -1 if not available (built-ins: no names).
    int (*plug_param_count)(int track);
    int (*plug_param_name)(int track, int index, char* out, int out_len);
    // The MPC parameter table (ids, names, display range; lo == hi means no range).
    int (*param_table_count)(void);
    int (*param_table_entry)(int i, int* id, const char** name, int* lo, int* hi);
    // The value v as the target shows it (VST display text, or the table range). 0 = ok.
    int (*display)(int track, int inst, int id, float v, char* out, int out_len);
    // Move-to-assign (version 2): watch_begin takes a snapshot of every candidate value of the normal tracks
    // (returns how many); watch_poll returns 1 and the first parameter that changed since, 0 if none, -1 if the
    // project changed (call watch_begin again); watch_end frees it. Poll every 50 ms or so, only while armed.
    int (*watch_begin)(void);
    int (*watch_poll)(int* track, int* inst, int* id, float* value);
    void (*watch_end)(void);
    // Version 3 (paramBridge 0.3.4): name and display range of any MPC parameter id (the full registry, also ids that
    // are not in param_table_*). 0 = ok, -1 = unknown id. Check version >= 3 before calling.
    int (*param_name)(int id, char* out, int out_len, int* lo, int* hi);
    // Version 4 (paramBridge 0.4.1): whether a VST plugin parameter can be automated (the plugin's own answer to the
    // host's "can be automated" question). 1 = yes, 0 = no, -1 = unknown (no VST plugin, or no such index).
    // Check version >= 4 before calling.
    int (*plug_param_automatable)(int track, int index);
    // Version 4 (paramBridge 0.4.1): the MPC tempo. tempo_get: the running tempo in BPM; 0 = ok, -1 = not found; may
    // block (first call). tempo_set: sets the CURRENT SEQUENCE's tempo without an undo step (clamped by the MPC to
    // 20..999), on the MPC's main thread; queued, never blocks, only the latest value waits; 1 = queued, 0 = refused (not
    // a number). With master tempo on, the sequence tempo changes but the master tempo plays (not measured further).
    // Check version >= 4.
    int (*tempo_get)(double* bpm);
    int (*tempo_set)(float bpm);
    // Version 5: the index (0..127) of the MPC's current sequence (sequence number - 1); -1 = not found. May block
    // (first call). Check version >= 5.
    int (*seq_current)(void);
    // Version 5: the stored tempo (BPM) of sequence slot idx (0..127), also of a sequence that is not current;
    // 0 = ok, -1 = not found. May block (first call).
    int (*seq_tempo)(int idx, float* bpm);
    // Version 6 (paramBridge 0.7.0): what kind of MPC parameter an id is (PB_PF_* bits), -1 = unknown id. The per-pad /
    // per-keygroup parameters include the 8 layers' parameters ("Layer n ..."), which are not in param_table_*.
    // Check version >= 6.
    int (*param_flags)(int id);
    // Version 7 (paramBridge 0.8.0): sets the stored tempo (BPM) of sequence slot idx (0..127), also of a sequence that
    // is not current, without an undo step, clamped by the MPC (20..999), on the MPC's main thread. 1 = queued, 0 =
    // refused (not a number, no such sequence). May block (first call). Check version >= 7.
    int (*seq_tempo_set)(int idx, float bpm);
    // Version 8 (paramBridge 0.8.0, review PB-15): the name of a normal track (unique in a project; the MPC refers to
    // tracks by name) and, in *uid, a session id of the track (the same while the app runs, also when tracks before it
    // are deleted and its number changes; not kept across a project load). 0 = ok, -1 = no such track. May block (first
    // call). Check version >= 8.
    int (*track_name)(int track, char* out, int out_len, uint64_t* uid);
    // Version 10 (paramBridge 0.9.0): the whole track list: the normal tracks (track_count), then the submixes, returns
    // and outputs (0: no track list was found). track_any: type (as track_info, and "return", "submix", "output", "main"),
    // name and session id of any of them (0 = ok, -1 = no such track). Check version >= 10.
    int (*track_count_all)(void);
    int (*track_any)(int track, char* type, int type_len, char* name, int name_len, uint64_t* uid);
    // Version 10: the effect in insert 1..4 of a track. Returns its number of parameters, or -1 (no effect). name: the
    // effect's name; *inst: the inst value of this insert with this effect, for set / get / display (watch_poll gives the
    // same). Each may be NULL. May block (first call).
    int (*insert_info)(int track, int insert, char* name, int len, int* inst);
    // Version 10: a parameter's name (0 = ok, -1 = none; the MPC's own effects too), and whether it can be automated (1 =
    // yes, 0 = no, -1 = unknown).
    int (*insert_param_name)(int track, int insert, int index, char* out, int out_len);
    int (*insert_param_automatable)(int track, int insert, int index);
} PbApi;
#define PB_INST_IS_INSERT(inst) ((inst) >= 0x40000000)
#define PB_INSERT_OF(inst) ((((inst) >> 28) & 3) + 1)   // 1..4
#define PB_PF_LISTED 1        // in param_table_count / param_table_entry (the first 260-id table)
#define PB_PF_INSTRUMENT 2    // a parameter of a drum pad or a keygroup (inst = pad or keygroup index)
#define PB_PF_LAYER 4         // a layer's parameter ("Layer 1 ..." to "Layer 8 ...")
// Version 9 (review 2026-12-20; reading a wrong id can crash the MPC: measured): where an id may be read / written.
// paramBridge refuses get / set / display of any other id on drum and keygroup tracks (plugin parameters and other
// track types are not affected). Plugins list only these for the target kind.
#define PB_PF_PAD_OK 8              // on a drum pad
#define PB_PF_KEYGROUP_OK 16        // on a keygroup of a keygroup track
#define PB_PF_PROG_DRUM_OK 32       // on the program of a drum track (inst 257)
#define PB_PF_PROG_KEYGROUP_OK 64   // on the program of a keygroup track (inst 257)

typedef const PbApi* (*PbGetApiFn)(int version);

// Loads paramBridge (once per process; the library stays loaded). NULL if not available.
static inline const PbApi* pb_load(void)
{
    void* h = dlopen(PB_LIBRARY_PATH, RTLD_NOW | RTLD_NODELETE);
    if (!h) return (const PbApi*)0;
    PbGetApiFn f = (PbGetApiFn)dlsym(h, "paramBridge_api");
    if (!f) return (const PbApi*)0;
    // An older paramBridge refuses a newer version: try the older ones (api->version tells which functions exist)
    for (int v = PB_API_VERSION; v >= 3; --v) { const PbApi* api = f(v); if (api) return api; }
    return (const PbApi*)0;
}

// paramBridge 0.8.0: the loaded library's version text ("0.8.0"), or NULL (not loaded, or older than 0.8.0).
static inline const char* pb_version(void)
{
    void* h = dlopen(PB_LIBRARY_PATH, RTLD_NOW | RTLD_NOLOAD);
    if (!h) return (const char*)0;
    const char* (*f)(void) = (const char* (*)(void))dlsym(h, "paramBridge_version");
    return f ? f() : (const char*)0;
}

#endif
