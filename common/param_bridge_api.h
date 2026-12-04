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

#ifndef PARAM_BRIDGE_API_H
#define PARAM_BRIDGE_API_H

#include <dlfcn.h>

#define PB_API_VERSION 3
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
} PbApi;

typedef const PbApi* (*PbGetApiFn)(int version);

// Loads paramBridge (once per process; the library stays loaded). NULL if not available.
static inline const PbApi* pb_load(void)
{
    void* h = dlopen(PB_LIBRARY_PATH, RTLD_NOW | RTLD_NODELETE);
    if (!h) return (const PbApi*)0;
    PbGetApiFn f = (PbGetApiFn)dlsym(h, "paramBridge_api");
    return f ? f(PB_API_VERSION) : (const PbApi*)0;
}

#endif
