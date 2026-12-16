// paramBridge v1 test. Runs on the MPC outside the MPC app, with LD_PRELOAD=param_bridge.so.
// MIT licence, see LICENSE in the repository root.
//
// usage: v1test <socket> <percSeq.so> <pbctl> <param_bridge.so> [<a second VST .so, loaded after the scan>]
// Give the installed library, /data/mpc-addins/paramBridge/param_bridge.so, as <param_bridge.so>. percSeq loads
// paramBridge from that path; a library at another path is a second copy, and the track checks then fail.
// The library is loaded with dlopen, as our plugins do (no LD_PRELOAD).
//
// Builds the MPC's object chain with the same RTTI class names and offsets (3.10.1.12):
//   std::vector<Track*>  Track+0xc08 -> program;  program+7056 = AutomationParameterSettable (slot 2 set, slot 4 get)
//   PluginProgram+0x2f10 -> juce::VSTPluginInstance;  +0x148 -> AEffect (a real percSeq instance)
// The fake setter/getter store values in a map, so every command's effect can be checked.

#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include "../../../framework/mpc_vst2_abi.h"
#include "../src/param_bridge_api.h"
}
typedef AEffect* (*VstMain)(audioMasterCallback);
static VstIntPtr host_cb(AEffect*, VstInt32 op, VstInt32, VstIntPtr, void*, float) { return op == 1 ? 2400 : 0; }

static std::map<std::pair<int, int>, float> g_vals;
static std::map<std::pair<int, int>, int> g_sets;

struct Trackable { virtual ~Trackable() {} };
struct AutomationParameterSettable : Trackable {
    virtual void set(int inst, int id, float v) { g_vals[{ inst, id }] = v; g_sets[{ inst, id }]++; }   // slot 2
    virtual void set2(int, int, float) {}                                                              // slot 3
    virtual float get(int inst, int id) { auto it = g_vals.find({ inst, id }); return it == g_vals.end() ? 0.5f : it->second; }   // slot 4
};
struct Big { virtual ~Big() {} char pad[7048]; };
static_assert(sizeof(Big) == 7056, "APS at +7056");
struct DrumProgram : Big, AutomationParameterSettable {};
namespace juce {
struct VSTPluginInstance { virtual ~VSTPluginInstance() {} char pad[0x140]; AEffect* effect = nullptr; };
}
static_assert(offsetof(juce::VSTPluginInstance, effect) == 0x148, "AEffect at +0x148");
struct PluginProgram : Big, AutomationParameterSettable { char pad2[0x2f10 - 7064]; juce::VSTPluginInstance* plugin = nullptr; };
struct SubmixProgram : Big, AutomationParameterSettable {};
struct MasterOutputProgram : Big, AutomationParameterSettable {};
// 0.3.1: a built-in plugin (not a VST): its display name is a text pointer at +0x150 (measured: "OPx-4" in Fm6Synth)
struct Fm6Synth { virtual ~Fm6Synth() {} char pad[0x148 - 8]; const char* vendor = "AIR Music Technology"; const char* name = "OPx-4"; };
static_assert(offsetof(Fm6Synth, name) == 0x150, "display name at +0x150");
struct Track { virtual ~Track() {} char pad[0xc00]; void* program = nullptr; };

// 0.4.0 tempo: the MPC's CommandFactory -> ThreadQueues (+0x30 LockingQueueEnqueuer, slot 2 = post) and SequencerTime
// (+0x208 BPM), with the same class names and offsets as 3.10.1.12. The fake queue copies a posted job the way the MPC
// does (manage op 0 into its own storage) and runs it on its own thread, like the MPC's queue.
// "direct": Project+0x1c8 -> Sequence; Sequence+0x138 = tempo property (value at +0x50 = +0x188), +0x190 = clamp
// std::function (storage {lo, hi}, manager +0x10, invoker +0x18).
static void* g_prop_obj;
static float g_prop_value;
static int g_prop_calls;
static long g_prop_tid;
static float g_clamp_in;
static int g_clamp_calls;
static float fake_clamp(const void* storage, const float* v)
{
    const float* r = (const float*)storage;
    g_clamp_in = *v;
    g_clamp_calls++;
    return *v < r[0] ? r[0] : (*v > r[1] ? r[1] : *v);
}
static void fake_prop_set(void* prop, float v)
{
    g_prop_obj = prop;
    g_prop_value = v;
    g_prop_tid = (long)syscall(SYS_gettid);
    *(float*)((char*)prop + 0x50) = v;
    g_prop_calls++;
}
struct Sequence {
    virtual ~Sequence() {}
    char pad[0x130];
    unsigned char prop[0x50];   // +0x138
    float value = 90.f;         // +0x188
    float pad2 = 0;
    float lo = 20.f, hi = 999.f;   // +0x190
    char pad3[8];
    void* manager = nullptr;    // +0x1a0
    void* invoker = (void*)&fake_clamp;   // +0x1a8
};
static_assert(offsetof(Sequence, value) == 0x188 && offsetof(Sequence, lo) == 0x190 && offsetof(Sequence, invoker) == 0x1a8, "sequence layout");
struct Project { virtual ~Project() {} char pad[0x1c0]; Sequence* sequence = nullptr; };
static_assert(offsetof(Project, sequence) == 0x1c8, "current sequence at +0x1c8");
struct SequencerTime { virtual ~SequencerTime() {} char pad[0x200]; double bpm = 90.0; };
static_assert(offsetof(SequencerTime, bpm) == 0x208, "BPM at +0x208");
struct Posted { void (*invoke)(void*); int (*manage)(int, void*, void*); alignas(16) unsigned char storage[0xa0]; uintptr_t tag; };
static pthread_mutex_t g_qm = PTHREAD_MUTEX_INITIALIZER;
static std::vector<Posted> g_queue;
static int g_posts;
static uintptr_t g_last_tag;
struct LockingQueueEnqueuer {
    virtual ~LockingQueueEnqueuer() {}
    virtual int post(void* job, uintptr_t tag)   // slot 2
    {
        struct Job { void (*invoke)(void*); int (*manage)(int, void*, void*); unsigned char data[0xa0]; };
        Job* j = (Job*)job;
        Posted p = {};
        p.invoke = j->invoke;
        p.manage = j->manage;
        p.tag = tag;
        j->manage(0, j->data, p.storage);
        pthread_mutex_lock(&g_qm);
        g_queue.push_back(p);
        g_posts++;
        g_last_tag = tag;
        pthread_mutex_unlock(&g_qm);
        return 1;
    }
};
struct ThreadQueues { virtual ~ThreadQueues() {} char pad[0x28]; LockingQueueEnqueuer q; };
static_assert(offsetof(ThreadQueues, q) == 0x30, "enqueuer at +0x30");
struct CommandFactory {
    virtual ~CommandFactory() {}
    ThreadQueues* queues = nullptr;   // +0x08
    char pad[0x18];
    Project* project = nullptr;       // +0x28
    char pad2[0x28];
    SequencerTime* seqTime = nullptr; // +0x58
};
static_assert(offsetof(CommandFactory, project) == 0x28 && offsetof(CommandFactory, seqTime) == 0x58, "factory layout");
static void* g_set_factory;
static float g_set_bpm;
static int g_set_calls;
static long g_set_tid, g_runner_tid;
static void fake_set_tempo(void* factory, float bpm)
{
    g_set_factory = factory;
    g_set_bpm = bpm;
    g_set_tid = (long)syscall(SYS_gettid);
    static_cast<CommandFactory*>(factory)->seqTime->bpm = bpm;
    g_set_calls++;
}
static void* queue_runner(void*)
{
    g_runner_tid = (long)syscall(SYS_gettid);
    for (;;) {
        pthread_mutex_lock(&g_qm);
        std::vector<Posted> q;
        q.swap(g_queue);
        pthread_mutex_unlock(&g_qm);
        for (auto& p : q) { p.invoke(p.storage); p.manage(1, p.storage, nullptr); }
        usleep(1000);
    }
    return nullptr;
}


// CPU ticks (utime + stime) of this process's "paramBridge" thread.
static long pb_thread_ticks()
{
    DIR* d = opendir("/proc/self/task");
    if (!d) return -1;
    while (dirent* de = readdir(d)) {
        int tid = std::atoi(de->d_name);
        if (tid <= 0) continue;
        char path[64], comm[32] = { 0 };
        std::snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
        FILE* f = std::fopen(path, "r");
        if (!f) continue;
        if (!std::fgets(comm, sizeof comm, f)) comm[0] = 0;
        std::fclose(f);
        if (std::strncmp(comm, "paramBridge", 11) != 0) continue;
        std::snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
        f = std::fopen(path, "r");
        char st[1024] = { 0 };
        if (f) { if (!std::fgets(st, sizeof st, f)) st[0] = 0; std::fclose(f); }
        char* q = std::strrchr(st, ')');
        long ut = 0, sy = 0;
        if (q) std::sscanf(q + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &ut, &sy);
        closedir(d);
        return ut + sy;
    }
    closedir(d);
    return -1;
}

static int fails;
static void check(bool c, const char* what, const std::string& got = "")
{
    std::printf("%s %s\n", c ? "ok  " : "FAIL", what);
    if (!c) { fails++; if (!got.empty()) std::printf("     got: %s\n", got.c_str()); }
}

static const char* g_sock;
static std::string cmd(const std::string& line)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    std::snprintf(sa.sun_path, sizeof sa.sun_path, "%s", g_sock);
    if (connect(fd, (sockaddr*)&sa, sizeof sa) != 0) { close(fd); return "NOCONNECT"; }
    std::string l = line + "\n";
    if (write(fd, l.data(), l.size()) != (ssize_t)l.size()) { close(fd); return "NOWRITE"; }
    std::string out, cur;
    char b[4096];
    for (;;) {
        ssize_t k = read(fd, b, sizeof b);
        if (k <= 0) break;
        bool done = false;
        for (ssize_t i = 0; i < k; ++i) {
            if (b[i] != '\n') { cur += b[i]; continue; }
            out += cur + "\n";
            if (!cur.compare(0, 2, "OK") || !cur.compare(0, 3, "ERR") || !cur.compare(0, 3, "END")) done = true;
            cur.clear();
        }
        if (done) break;
    }
    close(fd);
    return out;
}

static bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }
static void sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
static float val(int inst, int id) { auto it = g_vals.find({ inst, id }); return it == g_vals.end() ? -1.f : it->second; }

int main(int argc, char** argv)
{
    if (argc < 5) { std::fprintf(stderr, "usage: v1test <socket> <percSeq.so> <pbctl> <param_bridge.so>\n"); return 2; }
    g_sock = argv[1];
    void* h = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!h) { std::printf("FAIL dlopen\nFAILED\n"); return 1; }
    auto m = (VstMain)dlsym(h, "VSTPluginMain");
    AEffect* e = m(host_cb);
    // (Measured on the MPC: 28222 /dev/shm mappings; the VSTs, at higher addresses, came after entry 8192
    // of /proc/self/maps and paramBridge found no VST): 9000 separate /dev/shm mappings below percSeq
    {
        int fd = open("/dev/shm/pb_v1test", O_CREAT | O_RDWR, 0600);
        if (fd >= 0) {
            unlink("/dev/shm/pb_v1test");
            if (ftruncate(fd, 4096) == 0)
                for (int i = 0; i < 9000; ++i) mmap(nullptr, 4096, i % 2 ? PROT_READ : PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            close(fd);
        }
    }
    char nb[256] = { 0 };
    e->dispatcher(e, effOpen, 0, 0, nullptr, 0);
    e->dispatcher(e, effGetEffectName, 0, 0, nb, 0);

    auto* tracks = new std::vector<Track*>();
    for (int i = 0; i < 5; ++i) tracks->push_back(new Track());
    auto* drum = new DrumProgram();
    auto* plug = new PluginProgram();
    auto* empty = new PluginProgram();
    auto* jv = new juce::VSTPluginInstance();
    jv->effect = e;
    plug->plugin = jv;
    (*tracks)[0]->program = drum;
    (*tracks)[1]->program = plug;
    (*tracks)[2]->program = empty;
    (*tracks)[3]->program = new SubmixProgram();   // a master track: not listed by TRACKS
    (*tracks)[4]->program = new MasterOutputProgram();   // every MPC track list has it (measured); paramBridge needs it
    std::printf("tracks array %p\n", (void*)tracks->data());
    // 0.4.0 tempo objects: a decoy factory with wrong fields first, then the real one
    auto* decoy = new CommandFactory();
    auto* factory = new CommandFactory();
    factory->queues = new ThreadQueues();
    factory->project = new Project();
    factory->project->sequence = new Sequence();
    factory->seqTime = new SequencerTime();
    std::printf("decoy factory %p, factory %p\n", (void*)decoy, (void*)factory);
    {
        char fa[32];
        std::snprintf(fa, sizeof fa, "%lx", (unsigned long)(uintptr_t)&fake_set_tempo);
        setenv("PARAMBRIDGE_TEMPO_FN", fa, 1);
        std::snprintf(fa, sizeof fa, "%lx", (unsigned long)(uintptr_t)&fake_prop_set);
        setenv("PARAMBRIDGE_PROPSET_FN", fa, 1);
        pthread_t rt;
        pthread_create(&rt, nullptr, queue_runner, nullptr);
        pthread_detach(rt);
    }
    void* lib = dlopen(argv[4], RTLD_NOW | RTLD_NODELETE);
    check(lib != nullptr, "dlopen param_bridge.so");
    auto getapi = lib ? (PbGetApiFn)dlsym(lib, "paramBridge_api") : nullptr;
    const PbApi* api = getapi ? getapi(PB_API_VERSION) : nullptr;
    check(api != nullptr && api->version == PB_API_VERSION, "paramBridge_api(1) returns the API");
    check(getapi && getapi(99) == nullptr, "a wrong API version gets NULL");
    if (!api) { std::printf("FAILED (%d failures)\n", fails); return 1; }
    for (int i = 0; i < 50 && cmd("HELLO") == "NOCONNECT"; ++i) sleep_ms(50);

    std::string r = cmd("HELLO");
    check(has(r, "OK version=0.7.0") && has(r, "ready=1 tracks=5"), "HELLO: ready, 5 tracks (3 normal + 2 master)", r);

    r = cmd("TRACKS");
    check(has(r, "TRACK n=1 type=drum") && has(r, "TRACK n=2 type=plugin plugin=\"percSeq\"")
              && has(r, "TRACK n=3 type=plugin plugin=\"(empty)\"") && has(r, "END count=3") && !has(r, "Submix"),
          "TRACKS: drum, percSeq, empty plugin; master track hidden", r);

    r = cmd("SET 1 A01 Tuning 24d");
    check(has(r, "OK") && std::fabs(val(0, 513) - 0.6f) < 1e-5, "SET 1 A01 Tuning 24d -> (0, 513) = 0.6", r);
    r = cmd("GET 1 A01 513");
    check(has(r, "OK value=0.600000 display=24"), "GET 1 A01 513 -> value 0.6, display 24", r);
    r = cmd("set 1 a01 \"filter cutoff\" 0.25");
    check(has(r, "OK") && std::fabs(val(0, 514) - 0.25f) < 1e-6, "lower case + quoted name: Filter Cutoff = 0.25", r);
    r = cmd("SET 1 B03 518 0.5");
    check(has(r, "OK") && std::fabs(val(18, 518) - 0.5f) < 1e-6, "pad B03 = instrument 18", r);
    r = cmd("SET 1 prog 1110 0.75");
    check(has(r, "OK") && std::fabs(val(257, 1110) - 0.75f) < 1e-6, "prog = instrument 257", r);
    r = cmd("SET 1 A01 Tuning 1.5");
    check(has(r, "ERR value out of range 0..1"), "value > 1 refused", r);
    r = cmd("GET 1 A01 \"Launch Quantize\"");
    check(has(r, "ERR ambiguous name, use the id"), "duplicate name refused", r);
    r = cmd("GET 1 A01 Nonsense");
    check(has(r, "ERR unknown parameter"), "unknown name refused", r);
    r = cmd("GET 1 plug 0");
    check(has(r, "ERR no plugin on track"), "plug on a drum track refused", r);
    r = cmd("GET 3 plug 0");
    check(has(r, "ERR no plugin on track"), "plug on an empty plugin track refused", r);
    r = cmd("GET 9 A01 513");
    check(has(r, "ERR track number out of range"), "track out of range refused", r);
    r = cmd("FOO");
    check(has(r, "ERR unknown command"), "unknown command refused", r);

    r = cmd("SET 2 plug \"Max Steps\" 0.238095");
    check(has(r, "OK") && std::fabs(val(256, 4096 + 1637) - 0.238095f) < 1e-6, "plug by VST name: id 4096 + 1637", r);
    r = cmd("GET 2 plug 1637");
    check(has(r, "OK value=0.238095 display=\""), "plug GET by index with the plugin's display text", r);
    r = cmd("PARAMS 2 plug \"Max Steps\"");
    check(has(r, "PARAM index=1637 name=\"Max Steps\"") && has(r, "END count=1"), "PARAMS on a plugin track", r);
    r = cmd("PARAMS tuning");
    check(has(r, "PARAM id=513 name=\"Tuning\" min=-120 max=120"), "PARAMS filter on the id table", r);
    r = cmd("SET 2 plug \"Max Steps\" 16d");
    check(has(r, "ERR no display range for this parameter, use 0..1"), "d suffix refused without a table range", r);

    r = cmd("LATENCY 1 A01 530 0.9 5");
    check(has(r, "OK n=5") && has(r, "timeouts=0") && std::fabs(val(0, 530) - 0.5f) < 1e-6, "LATENCY measures 5 tries and puts the value back", r);

    // In-process API.
    check(api->track_count() == 3, "api track_count = 3 normal tracks (master hidden)", std::to_string(api->track_count()));
    char ty[32] = { 0 }, pn[64] = { 0 };
    check(api->track_info(2, ty, sizeof ty, pn, sizeof pn) == 0 && !std::strcmp(ty, "plugin") && !std::strcmp(pn, "percSeq"),
          "api track_info(2) = plugin percSeq", std::string(ty) + " " + pn);
    check(api->track_info(4, ty, sizeof ty, pn, sizeof pn) == -1, "api track_info on the master track fails");
    check(api->plug_param_count(2) == e->numParams, "api plug_param_count(2) = the plugin's numParams", std::to_string(api->plug_param_count(2)));
    char nm[64] = { 0 };
    check(api->plug_param_name(2, 1637, nm, sizeof nm) == 0 && !std::strcmp(nm, "Max Steps"), "api plug_param_name(2, 1637) = Max Steps", nm);
    check(api->plug_param_count(1) == -1, "api plug_param_count on a drum track = -1");
    check(api->set(1, 0, 528, 0.42f) == 1, "api set queued");
    for (int i = 0; i < 100 && val(0, 528) != 0.42f; ++i) sleep_ms(5);
    check(val(0, 528) == 0.42f, "queued set applied by the server thread", std::to_string(val(0, 528)));
    float gv = -1;
    check(api->get(1, 0, 528, &gv) == 0 && gv == 0.42f, "api get reads it back", std::to_string(gv));
    check(api->get(9, 0, 528, &gv) == -1, "api get on a bad track fails");
    char dv[64] = { 0 };
    check(api->display(1, 0, 513, 0.6f, dv, sizeof dv) == 0 && !std::strcmp(dv, "24"), "api display(Tuning 0.6) = 24", dv);
    int id = 0, lo = 0, hi = 0;
    const char* tn = nullptr;
    int found = 0;
    for (int i = 0; i < api->param_table_count(); ++i)
        if (!api->param_table_entry(i, &id, &tn, &lo, &hi) && id == 513 && !std::strcmp(tn, "Tuning") && lo == -120 && hi == 120) found = 1;
    check(found, "api param table has Tuning -120..120");
    // 0.3.4: the API table keeps the old (listed) ids; param_name knows the full registry; API 2 clients still load
    check(api->param_table_count() == 259, "0.3.4: param_table_count = the 259 listed ids", std::to_string(api->param_table_count()));
    {
        char nm[64] = { 0 };
        int l2 = 0, h2 = 0;
        check(api->param_name(1039, nm, sizeof nm, &l2, &h2) == 0 && !std::strcmp(nm, "Layer 1 Level") && l2 == 0 && h2 == 127,
              "0.3.4: param_name(1039) = Layer 1 Level 0..127", nm);
        check(api->param_name(1417, nm, sizeof nm, nullptr, nullptr) == 0 && !std::strcmp(nm, "CV Out 1"), "0.3.4: param_name(1417) = CV Out 1", nm);
        check(api->param_name(9999, nm, sizeof nm, nullptr, nullptr) == -1, "0.3.4: param_name of an unknown id = -1");
        // 0.7.0 (API 6): param_flags. Layer 1 Play Offset is a per-pad / per-keygroup layer parameter (not listed);
        // Velocity to Start is listed and per pad / keygroup; an unknown id = -1
        if (api->version >= 6) {
            check(api->param_flags(990) == (PB_PF_INSTRUMENT | PB_PF_LAYER), "0.7.0: param_flags(990 Layer 1 Play Offset) = instrument + layer",
                  std::to_string(api->param_flags(990)));
            check(api->param_flags(1096) == (PB_PF_LISTED | PB_PF_INSTRUMENT), "0.7.0: param_flags(1096 Velocity to Start) = listed + instrument",
                  std::to_string(api->param_flags(1096)));
            check(api->param_flags(9999) == -1, "0.7.0: param_flags of an unknown id = -1");
        } else check(false, "0.7.0: the API is version 6", std::to_string(api->version));
        check(getapi(2) == api && getapi(3) == api && getapi(PB_API_VERSION + 1) == nullptr, "API 2 and 3 clients get the same table; a newer version is refused");
    }
    int burst = 0;
    for (int i = 0; i < 200; ++i) burst += api->set(1, 0, 529, i / 199.0f);
    for (int i = 0; i < 100 && val(0, 529) != 1.0f; ++i) sleep_ms(5);
    check(burst == 200 && val(0, 529) == 1.0f, "200 queued sets: all accepted, last one wins");

    // Move-to-assign: snapshot, change one value behind paramBridge's back, poll finds it.
    int wn = api->watch_begin();
    check(wn > 5000, "watch_begin snapshots the candidates", std::to_string(wn));
    int wt = 0, wi = 0, wid = 0;
    float wv = 0;
    check(api->watch_poll(&wt, &wi, &wid, &wv) == 0, "watch_poll: nothing moved yet");
    // A value that changes by itself in the first 0.3 s is ignored, also later
    g_vals[{ 38, 517 }] = 0.2f;
    check(api->watch_poll(&wt, &wi, &wid, &wv) == 0, "0.3.4: a change in the first 0.3 s is not a move");
    sleep_ms(350);
    g_vals[{ 38, 517 }] = 0.4f;
    check(api->watch_poll(&wt, &wi, &wid, &wv) == 0, "0.3.4: a value that changed by itself stays ignored");
    // 0.3.4: a value that paramBridge itself writes (a lane, a lock) is not a move
    api->set(1, 40, 518, 0.77f);
    for (int i = 0; i < 100 && std::fabs(val(40, 518) - 0.77f) > 1e-6f; ++i) sleep_ms(5);
    check(api->watch_poll(&wt, &wi, &wid, &wv) == 0, "0.3.4: our own write is not a move");
    g_vals[{ 37, 517 }] = 0.9f;   // "the user moves pad C06 Pan"
    check(api->watch_poll(&wt, &wi, &wid, &wv) == 1 && wt == 1 && wi == 37 && wid == 517 && std::fabs(wv - 0.9f) < 1e-6,
          "watch_poll finds track 1, pad 37, Pan (517)", std::to_string(wt) + " " + std::to_string(wi) + " " + std::to_string(wid));
    g_vals[{ 256, 4096 + 3 }] = 0.3f;    // "the user moves plugin parameter 3 on track 2" (automatable: WATCH ignores the others)
    check(api->watch_poll(&wt, &wi, &wid, &wv) == 1 && wt == 2 && wi == 256 && wid == 4096 + 3, "watch_poll finds a plugin parameter");
    check(api->watch_poll(&wt, &wi, &wid, &wv) == 0, "watch_poll: quiet again");
    api->watch_end();
    r = cmd("WATCH 1");
    check(has(r, "OK none values="), "WATCH command times out with nothing moved", r);

    // Ramps.
    g_vals[{ 0, 518 }] = 0.0f;
    g_sets[{ 0, 518 }] = 0;
    r = cmd("RAMP 1 A01 518 1.0 200ms");
    check(has(r, "OK from=0.000000"), "RAMP starts from the current value", r);
    sleep_ms(80);
    float mid = val(0, 518);
    sleep_ms(250);
    check(mid > 0.1f && mid < 0.9f, "ramp is part way after 80 ms", std::to_string(mid));
    check(std::fabs(val(0, 518) - 1.0f) < 1e-6, "ramp ends exactly at 1.0", std::to_string(val(0, 518)));
    check(g_sets[{ 0, 518 }] >= 12 && g_sets[{ 0, 518 }] <= 30, "about 20 updates in 200 ms (10 ms ticks)", std::to_string(g_sets[{ 0, 518 }]));

    g_vals[{ 0, 519 }] = 0.0f;
    cmd("RAMP 1 A01 519 1.0 1000 exp");
    sleep_ms(500);
    float ex = val(0, 519);
    cmd("STOP");
    check(ex > 0.05f && ex < 0.4f, "exp ramp starts slow (value at half time below 0.4)", std::to_string(ex));
    g_vals[{ 0, 520 }] = 0.0f;
    cmd("RAMP 1 A01 520 1.0 1000 log");
    sleep_ms(500);
    float lg = val(0, 520);
    r = cmd("STOP 1 A01 520");
    check(lg > 0.6f && lg < 0.95f, "log ramp starts fast (value at half time above 0.6)", std::to_string(lg));
    check(has(r, "OK stopped=1"), "STOP one ramp", r);
    float after = val(0, 520);
    sleep_ms(100);
    check(val(0, 520) == after, "stopped ramp stays where it was");

    g_vals[{ 0, 517 }] = 0.0f;
    cmd("RAMP 1 A01 517 1.0 1000");
    sleep_ms(100);
    cmd("SET 1 A01 517 0.2");
    sleep_ms(150);
    check(std::fabs(val(0, 517) - 0.2f) < 1e-6, "SET replaces a running ramp", std::to_string(val(0, 517)));

    int okc = 0;
    for (int i = 0; i < 17; ++i) okc += has(cmd("RAMP 1 A01 " + std::to_string(600 + i) + " 1.0 5000"), "OK");
    r = cmd("RAMP 1 A01 700 1.0 5000");
    check(okc == 16 && has(r, "ERR too many ramps"), "at most 16 ramps", r);
    r = cmd("STOP");
    check(has(r, "OK stopped=16"), "STOP all", r);

    // Cost of a running ramp (informational): server thread CPU during 4 parallel 3 s ramps.
    long c0 = pb_thread_ticks();
    for (int i = 0; i < 4; ++i) cmd("RAMP 1 A01 " + std::to_string(800 + i) + " 1.0 3000");
    sleep_ms(3100);
    long c1 = pb_thread_ticks();
    std::printf("info ramp_cost ticks=%ld for 4 ramps x 3 s (100 ticks = 1 s of one core)\n", c1 - c0);
    cmd("STOP");

    // Project change: the track list array is freed and rebuilt; running ramps stop.
    g_vals[{ 0, 521 }] = 0.0f;
    cmd("RAMP 1 A01 521 1.0 2000");
    sleep_ms(100);
    auto* fresh = new std::vector<Track*>(*tracks);
    tracks->clear();
    tracks->shrink_to_fit();
    std::printf("new tracks array %p\n", (void*)fresh->data());
    sleep_ms(100);
    float frozen = val(0, 521);
    sleep_ms(200);
    check(val(0, 521) == frozen && frozen < 0.5f, "ramp stops when the track list changes", std::to_string(frozen));
    r = cmd("HELLO");
    check(has(r, "ready=1 tracks=5 project=2"), "track list found again (project counter 2)", r);

    std::string pc = std::string(argv[3]) + " get 1 A01 Tuning > /tmp/pbctl_out.txt 2>&1";
    int rc = system(pc.c_str());
    FILE* f = std::fopen("/tmp/pbctl_out.txt", "r");
    char pb[256] = { 0 };
    if (f) { size_t k = std::fread(pb, 1, sizeof pb - 1, f); pb[k] = 0; std::fclose(f); }
    check(rc == 0 && has(pb, "OK value=0.600000 display=24"), "pbctl get prints the reply", pb);
    rc = system((std::string(argv[3]) + " set 1 A01 Tuning 7 > /tmp/pbctl_out.txt 2>&1").c_str());
    check(WEXITSTATUS(rc) == 1, "pbctl exit code 1 on ERR");

    // A VST loaded AFTER
    // paramBridge read the memory map (here: after the scans above) must still be found
    if (argc > 5) {
        void* h2 = dlopen(argv[5], RTLD_NOW | RTLD_LOCAL);
        auto m2 = h2 ? (VstMain)dlsym(h2, "VSTPluginMain") : nullptr;
        AEffect* e2 = m2 ? m2(host_cb) : nullptr;
        check(e2 != nullptr, "a second VST loads after the scan");
        if (e2) {
            e2->dispatcher(e2, effOpen, 0, 0, nullptr, 0);
            char n2[256] = { 0 };
            e2->dispatcher(e2, effGetEffectName, 0, 0, n2, 0);
            auto* j2 = new juce::VSTPluginInstance();
            j2->effect = e2;
            empty->plugin = j2;
            r = cmd("TRACKS");
            check(has(r, (std::string("TRACK n=3 type=plugin plugin=\"") + n2 + "\"").c_str()), "a VST loaded after the scan is found", r);
            empty->plugin = nullptr;
            e2->dispatcher(e2, effClose, 0, 0, nullptr, 0);
        }
    }
    // A built-in plugin shows its display name; a bad name pointer gives the class name
    {
        auto* fm = new Fm6Synth();
        empty->plugin = reinterpret_cast<juce::VSTPluginInstance*>(fm);
        r = cmd("TRACKS");
        check(has(r, "TRACK n=3 type=plugin plugin=\"OPx-4\""), "a built-in plugin shows its display name", r);
        fm->name = nullptr;
        r = cmd("TRACKS");
        check(has(r, "TRACK n=3 type=plugin plugin=\"Fm6Synth\""), "no display name: the class name", r);
        empty->plugin = nullptr;
    }
    std::vector<Track*>* restored = nullptr;
    // After an app restart the MPC restores the project after paramBridge's first search. Measured on the MPC
    // (memread trackruns): paramBridge kept a 2-slot array that held the selected track twice, not the track list, and
    // never searched again. Arrays that repeat a track, or that hold no MasterOutput track, are not track lists.
    {
        Track* saved[10] = {};   // with gaps, so that this copy is not a run of Track pointers
        for (int i = 0; i < 5; ++i) saved[2 * i] = (*fresh)[i];
        auto* dup = new std::vector<Track*>{ saved[2], saved[2] };          // the selected track twice
        auto* normals = new std::vector<Track*>{ saved[0], saved[2], saved[4] };   // normal tracks only
        fresh->clear();
        fresh->shrink_to_fit();   // the project's list is freed; only the two other arrays are left
        std::printf("dup %p normals %p\n", (void*)dup->data(), (void*)normals->data());
        r = cmd("HELLO");
        check(has(r, "ready=0"), "no track list while only a repeated array and a normal-tracks array exist", r);
        auto t0 = std::chrono::steady_clock::now();
        r = cmd("HELLO");
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        check(has(r, "ready=0") && ms < 200, "no new search within 5 s of a failed one", r + " " + std::to_string(ms) + " ms");
        restored = new std::vector<Track*>();
        for (int i = 0; i < 5; ++i) restored->push_back(saved[2 * i]);
        std::printf("restored tracks array %p\n", (void*)restored->data());
        sleep_ms(5200);
        r = cmd("HELLO");
        check(has(r, "ready=1 tracks=5"), "the restored list is found on the next search", r);
        r = cmd("TRACKS");
        check(has(r, "TRACK n=2 type=plugin plugin=\"") && has(r, "END count=3"), "TRACKS after the restore", r);
    }
    // Measured on the MPC (memread trackruns, project with 5 normal tracks): the track list had one stale slot after its
    // end that repeats its last track (the block holds 64 slots), and an array of the 28 master tracks (with the
    // MasterOutput track) started a heap block too. 0.3.6 rejected the list for the repeat and took the master array:
    // TRACKS listed nothing. The list is the run up to its first repeated track.
    {
        auto* stale = new std::vector<Track*>();
        stale->reserve(8);
        for (int i = 0; i < 5; ++i) stale->push_back((*restored)[i]);
        stale->push_back((*restored)[4]);
        stale->pop_back();   // the slot after the end keeps the last track
        auto* masters = new std::vector<Track*>{ (*restored)[3], (*restored)[4] };   // master tracks only
        restored->clear();
        restored->shrink_to_fit();
        std::printf("list with a stale slot %p, masters %p\n", (void*)stale->data(), (void*)masters->data());
        sleep_ms(5200);
        r = cmd("HELLO");
        check(has(r, "ready=1 tracks=5"), "a list with a stale slot after its end is found (not the master array)", r);
        r = cmd("TRACKS");
        check(has(r, "TRACK n=1 type=") && has(r, "END count=3"), "TRACKS lists the 3 normal tracks", r);
        auto t1 = std::chrono::steady_clock::now();
        r = cmd("HELLO");
        auto ms1 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
        check(has(r, "ready=1 tracks=5") && ms1 < 200, "the list stays valid: no new search on the next command",
              r + " " + std::to_string(ms1) + " ms");
    }
    // 0.4.0: TEMPO reads SequencerTime+0x208 and posts a job that runs the MPC's setter on the queue's own thread
    {
        r = cmd("TEMPO");
        check(has(r, "OK bpm=90.000"), "TEMPO reads the BPM of the factory's SequencerTime", r);
        r = cmd("TEMPO 100.37");
        check(has(r, "OK queued bpm=100.370"), "TEMPO 100.37 is queued", r);
        for (int i = 0; i < 200 && g_set_calls < 1; ++i) sleep_ms(5);
        check(g_posts == 1 && g_set_calls == 1, "one job posted to ThreadQueues+0x30 and run once",
              std::to_string(g_posts) + " posts, " + std::to_string(g_set_calls) + " calls");
        check(g_set_factory == factory, "the setter gets the real factory, not the decoy");
        check(std::fabs(g_set_bpm - 100.37f) < 1e-4f, "the setter gets 100.37 (no rounding)", std::to_string(g_set_bpm));
        check(g_set_tid == g_runner_tid && g_set_tid != 0, "the setter runs on the queue's thread, not paramBridge's",
              std::to_string(g_set_tid) + " vs " + std::to_string(g_runner_tid));
        check(g_last_tag != 0 && (g_last_tag & 3) == 0, "the job has a tag with the low two bits clear");
        r = cmd("TEMPO");
        check(has(r, "OK bpm=100.370"), "TEMPO reads the new BPM", r);
        r = cmd("TEMPO fast");
        check(has(r, "ERR bad tempo") && g_posts == 1, "TEMPO with a word is refused, nothing posted", r);
        r = cmd("TEMPO 20");
        for (int i = 0; i < 200 && g_set_calls < 2; ++i) sleep_ms(5);
        check(has(r, "OK queued bpm=20.000") && g_set_calls == 2 && g_set_bpm == 20.f, "TEMPO 20 runs the setter with 20", r);
        // direct: clamp + property setter on the current sequence, no command
        Sequence* sq = factory->project->sequence;
        r = cmd("TEMPO 100.37 direct");
        for (int i = 0; i < 200 && g_prop_calls < 1; ++i) sleep_ms(5);
        check(has(r, "OK queued bpm=100.370 direct"), "TEMPO 100.37 direct is queued", r);
        check(g_prop_calls == 1 && g_set_calls == 2, "direct calls the property setter once and not the command setter",
              std::to_string(g_prop_calls) + " prop, " + std::to_string(g_set_calls) + " cmd");
        check(g_prop_obj == (void*)sq->prop, "direct sets the property at Sequence+0x138");
        check(g_clamp_calls == 1 && std::fabs(g_clamp_in - 100.37f) < 1e-4f && std::fabs(sq->value - 100.37f) < 1e-4f,
              "direct runs the sequence's clamp, 100.37 stays 100.37", std::to_string(sq->value));
        check(g_prop_tid == g_runner_tid, "direct runs on the queue's thread");
        r = cmd("TEMPO 1500 direct");
        for (int i = 0; i < 200 && g_prop_calls < 2; ++i) sleep_ms(5);
        check(g_prop_calls == 2 && g_prop_value == 999.f, "direct 1500 is clamped to 999 by the sequence's range", std::to_string(g_prop_value));
        // API v4: tempo_get reads the running tempo; tempo_set queues the direct (no-undo) path for paramBridge's thread
        double gb = 0;
        check(api->version >= 4 && api->tempo_get && api->tempo_get(&gb) == 0 && std::fabs(gb - factory->seqTime->bpm) < 1e-6,
              "api tempo_get = SequencerTime BPM", std::to_string(gb));
        const int pc0 = g_prop_calls, sc0 = g_set_calls;
        check(api->tempo_set(133.25f) == 1, "api tempo_set is queued");
        for (int i = 0; i < 200 && g_prop_calls == pc0; ++i) sleep_ms(5);
        check(g_prop_calls == pc0 + 1 && g_set_calls == sc0 && std::fabs(g_prop_value - 133.25f) < 1e-4f && g_prop_tid == g_runner_tid,
              "api tempo_set runs the direct path (no command) with 133.25 on the queue's thread", std::to_string(g_prop_value));
        check(api->tempo_set(NAN) == 0, "api tempo_set refuses a value that is not a number");
        const int pc1 = g_prop_calls, sc1 = g_set_calls;
        r = cmd("TEMPO 100 fast");
        sleep_ms(50);
        check(has(r, "ERR usage: tempo [<bpm> [direct]]") && g_prop_calls == pc1 && g_set_calls == sc1, "a wrong third word is refused", r);
    }
    e->dispatcher(e, effClose, 0, 0, nullptr, 0);
    std::printf("%s (%d failures)\n", fails ? "FAILED" : "PASSED", fails);
    return fails ? 1 : 0;
}
