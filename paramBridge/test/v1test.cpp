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
// review PB-8: set() of (0, 533) calls back into paramBridge on the same thread (the MPC setter -> plugin -> paramBridge)
static const struct PbApi* g_reenter_api;
static volatile int g_reenter_rc = 99;

struct Trackable { virtual ~Trackable() {} };
struct AutomationParameterSettable : Trackable {
    virtual void set(int inst, int id, float v)   // slot 2
    {
        g_vals[{ inst, id }] = v; g_sets[{ inst, id }]++;
        if (inst == 0 && id == 533 && g_reenter_api) { float x; g_reenter_rc = g_reenter_api->get(1, 0, 528, &x); }
    }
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
struct KeygroupProgram : Big, AutomationParameterSettable {};   // review 2026-12-20: safe lists and keygroup fan-out
struct MasterOutputProgram : Big, AutomationParameterSettable {};
// 0.3.1: a built-in plugin (not a VST): its display name is a text pointer at +0x150 (measured: "OPx-4" in Fm6Synth)
struct Fm6Synth { virtual ~Fm6Synth() {} char pad[0x148 - 8]; const char* vendor = "AIR Music Technology"; const char* name = "OPx-4"; };
static_assert(offsetof(Fm6Synth, name) == 0x150, "display name at +0x150");
// 0.9.0: insert effects. Program+0xa30 -> the list object (begin/end of the insert pointers at +0xc0/+0xc8) -> InsertEffect
// (+0xd0: the JUCE plugin). An MPC effect (AirEffect): count and names by virtual calls, slots +0xc0 and +0xc8.
struct FakeString { const char* t; explicit FakeString(const char* s) : t(s) {} FakeString(const FakeString& o) : t(o.t) {} ~FakeString() {} };
struct AirEffect {
    virtual ~AirEffect() {}
#define V(n) virtual int v##n() { return -(n); }
    V(2) V(3) V(4) V(5) V(6) V(7) V(8) V(9) V(10) V(11) V(12) V(13) V(14) V(15) V(16) V(17) V(18) V(19) V(20) V(21) V(22) V(23)
#undef V
    virtual int getNumParameters() { return count; }                                          // slot 24 (+0xc0)
    virtual FakeString getParameterName(int i) { static const char* n[4] = {"Time", "Sync", "Feedback", "Mix"}; return FakeString(n[i & 3]); }   // slot 25
    char pad[0x150 - 8];
    const char* name = "Fake Delay";
    int count = 4;
};
static_assert(offsetof(AirEffect, name) == 0x150, "effect name at +0x150");
struct InsertEffect { virtual ~InsertEffect() {} char pad[0xd0 - 8]; void* juce = nullptr; };
static_assert(offsetof(InsertEffect, juce) == 0xd0, "plugin at +0xd0");
struct Inserts { virtual ~Inserts() {} char pad[0xc0 - 8]; InsertEffect** b = nullptr; InsertEffect** e = nullptr; };
static_assert(offsetof(Inserts, b) == 0xc0, "insert list at +0xc0");
static InsertEffect* add_inserts(void* program)   // 4 empty inserts
{
    auto* l = new Inserts();
    l->b = new InsertEffect*[4];
    for (int i = 0; i < 4; ++i) l->b[i] = new InsertEffect();
    l->e = l->b + 4;
    *(Inserts**)((char*)program + 0xa30) = l;
    return l->b[0];
}
static InsertEffect* insert_of(void* program, int n) { return (*(Inserts**)((char*)program + 0xa30))->b[n - 1]; }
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
struct Project { virtual ~Project() {} char pad[0x1c0]; Sequence* sequence = nullptr; char pad2[0x13b8 - 0x1d0]; Sequence** seqs = nullptr; int allocated = 0; int used = 0; };
static_assert(offsetof(Project, sequence) == 0x1c8, "current sequence at +0x1c8");
static_assert(offsetof(Project, seqs) == 0x13b8 && offsetof(Project, used) == 0x13c4, "sequence slots at +0x13b8");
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
    setvbuf(stdout, nullptr, _IOLBF, 0);   // a crash keeps the lines before it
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
    void* const submix = (*tracks)[3]->program;
    const uint64_t submixTrack = (uint64_t)(uintptr_t)(*tracks)[3];
    auto* delay = new AirEffect();
    add_inserts(drum); add_inserts(plug); add_inserts(submix);
    insert_of(drum, 1)->juce = jv;      // a VST effect (percSeq stands for one)
    insert_of(drum, 3)->juce = delay;   // an effect of the MPC; insert 2 stays empty
    insert_of(submix, 2)->juce = delay;
    // review PB-15: the track names (Track+0x870, a juce::String text pointer, measured on 3.11.0.12)
    {
        static const char* names[5] = {"Drum 001", "Plugin 001", "Plugin 002", "Submix 1", "Output"};
        for (int i = 0; i < 5; ++i) *(const char**)((char*)(*tracks)[i] + 0x870) = names[i];
    }
    std::printf("tracks array %p\n", (void*)tracks->data());
    // 0.4.0 tempo objects: a decoy factory with wrong fields first, then the real one
    auto* decoy = new CommandFactory();
    auto* factory = new CommandFactory();
    factory->queues = new ThreadQueues();
    factory->project = new Project();
    factory->project->sequence = new Sequence();
    {   // TD-6: three sequence slots; slot 1 is the current sequence
        static Sequence* slots[3];
        slots[0] = factory->project->sequence;
        slots[1] = new Sequence();
        slots[2] = new Sequence();
        factory->project->seqs = slots;
        factory->project->allocated = 3;
        factory->project->used = 3;
    }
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
    {   // review TD-16: the version text for a plugin's status line
        auto ver = lib ? (const char* (*)(void))dlsym(lib, "paramBridge_version") : nullptr;
        check(ver && !std::strcmp(ver(), "0.9.0"), "paramBridge_version() = 0.9.0", ver ? ver() : "none");
    }
    if (!api) { std::printf("FAILED (%d failures)\n", fails); return 1; }
    for (int i = 0; i < 50 && cmd("HELLO") == "NOCONNECT"; ++i) sleep_ms(50);

    std::string r = cmd("HELLO");
    check(has(r, "OK version=0.9.0") && has(r, "ready=1 tracks=5"), "HELLO: ready, 5 tracks (3 normal + 2 master)", r);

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

    int maxIdx = -1;   // the index of percSeq's "Max Steps" (it moves when percSeq's parameter list changes)
    for (int i = 0; i < e->numParams && maxIdx < 0; ++i) { char pn2[64] = { 0 }; e->dispatcher(e, effGetParamName, i, 0, pn2, 0); if (!std::strcmp(pn2, "Max Steps")) maxIdx = i; }
    const std::string maxS = std::to_string(maxIdx);
    r = cmd("SET 2 plug \"Max Steps\" 0.238095");
    check(has(r, "OK") && std::fabs(val(256, 4096 + maxIdx) - 0.238095f) < 1e-6, "plug by VST name: id 4096 + index", r);
    r = cmd("GET 2 plug " + maxS);
    check(has(r, "OK value=0.238095 display=\""), "plug GET by index with the plugin's display text", r);
    r = cmd("PARAMS 2 plug \"Max Steps\"");
    check(has(r, ("PARAM index=" + maxS + " name=\"Max Steps\"").c_str()) && has(r, "END count=1"), "PARAMS on a plugin track", r);
    r = cmd("PARAMS tuning");
    check(has(r, "PARAM id=513 name=\"Tuning\" min=-120 max=120"), "PARAMS filter on the id table", r);
    r = cmd("SET 2 plug \"Max Steps\" 16d");
    check(has(r, "ERR no display range for this parameter, use 0..1"), "d suffix refused without a table range", r);

    r = cmd("LATENCY 1 A01 530 0.9 5");
    check(has(r, "OK n=5") && has(r, "timeouts=0") && std::fabs(val(0, 530) - 0.5f) < 1e-6, "LATENCY measures 5 tries and puts the value back", r);

    // In-process API.
    check(api->track_count() == 3, "api track_count = 3 normal tracks (master hidden)", std::to_string(api->track_count()));
    // review PB-15 (API 8): track names and session ids
    if (api->version >= 8) {
        char tn[64];
        uint64_t u1 = 0, u2 = 0;
        check(api->track_name(1, tn, sizeof tn, &u1) == 0 && !std::strcmp(tn, "Drum 001") && u1 == (uint64_t)(uintptr_t)(*tracks)[0],
              "PB-15: track_name(1) = Drum 001, uid = its Track object", tn);
        check(api->track_name(2, tn, sizeof tn, &u2) == 0 && !std::strcmp(tn, "Plugin 001") && u2 != u1, "PB-15: track_name(2) = Plugin 001", tn);
        check(api->track_name(4, tn, sizeof tn, &u2) == -1 && api->track_name(0, tn, sizeof tn, nullptr) == -1, "PB-15: no name for a master or no track");
        const std::string tr = cmd("TRACKS");
        check(has(tr, "TRACK n=1 type=drum name=\"Drum 001\"") && has(tr, "name=\"Plugin 002\""), "PB-15: TRACKS lists the names", tr);
    } else check(false, "PB-15: the API is version 8", std::to_string(api->version));
    char ty[32] = { 0 }, pn[64] = { 0 };
    check(api->track_info(2, ty, sizeof ty, pn, sizeof pn) == 0 && !std::strcmp(ty, "plugin") && !std::strcmp(pn, "percSeq"),
          "api track_info(2) = plugin percSeq", std::string(ty) + " " + pn);
    check(api->track_info(4, ty, sizeof ty, pn, sizeof pn) == -1, "api track_info on the master track fails");
    check(api->plug_param_count(2) == e->numParams, "api plug_param_count(2) = the plugin's numParams", std::to_string(api->plug_param_count(2)));
    char nm[64] = { 0 };
    check(api->plug_param_name(2, maxIdx, nm, sizeof nm) == 0 && !std::strcmp(nm, "Max Steps"), "api plug_param_name(2, Max Steps index) = Max Steps", nm);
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
            check((api->param_flags(990) & 7) == (PB_PF_INSTRUMENT | PB_PF_LAYER), "0.7.0: param_flags(990 Layer 1 Play Offset) = instrument + layer",
                  std::to_string(api->param_flags(990)));
            check((api->param_flags(1096) & 7) == (PB_PF_LISTED | PB_PF_INSTRUMENT), "0.7.0: param_flags(1096 Velocity to Start) = listed + instrument",
                  std::to_string(api->param_flags(1096)));
            // API 9 (review 2026-12-20): where an id may be used
            check(api->param_flags(1008) >= 0 && !(api->param_flags(1008) & PB_PF_PAD_OK), "API 9: DrumFX 9 (1008, crashes the MPC on a pad) is not pad-safe",
                  std::to_string(api->param_flags(1008)));
            check((api->param_flags(1001) & PB_PF_PAD_OK) && (api->param_flags(518) & PB_PF_PAD_OK) && (api->param_flags(518) & PB_PF_KEYGROUP_OK),
                  "API 9: DrumFX 2 and Level are pad-safe, Level keygroup-safe");
            check((api->param_flags(1110) & PB_PF_PROG_DRUM_OK) && !(api->param_flags(1126) & PB_PF_PAD_OK) && !(api->param_flags(3183) & PB_PF_PAD_OK),
                  "API 9: Global Semi Tune drum-program-safe; Layer End and Random Seed (raw) not pad-safe");
            check(api->param_flags(9999) == -1, "0.7.0: param_flags of an unknown id = -1");
        } else check(false, "0.7.0: the API is version 6", std::to_string(api->version));
        check(getapi(2) == api && getapi(3) == api && getapi(PB_API_VERSION + 1) == nullptr, "API 2 and 3 clients get the same table; a newer version is refused");
    }
    int burst = 0;
    for (int i = 0; i < 200; ++i) burst += api->set(1, 0, 529, i / 199.0f);
    for (int i = 0; i < 100 && val(0, 529) != 1.0f; ++i) sleep_ms(5);
    check(burst == 200 && val(0, 529) == 1.0f, "200 queued sets: all accepted, last one wins");

    // ---- review fixes (0.8.0) ----
    // PB-3: a value that is not a number is refused (API and socket)
    check(api->set(1, 0, 528, NAN) == 0, "PB-3: api set refuses NaN");
    r = cmd("SET 1 A01 528 nan");
    check(has(r, "ERR value out of range 0..1"), "PB-3: SET with nan is refused", r);
    // PB-4: targets the MPC does not know are refused before they reach its setter
    check(api->set(1, 300, 528, 0.5f) == 0 && api->set(1, -1, 528, 0.5f) == 0, "PB-4: api set refuses a bad instrument index");
    check(api->set(1, 0, 99999, 0.5f) == 0 && api->set(1, 0, 9999, 0.5f) == 0, "PB-4: api set refuses an id the MPC does not have");
    check(api->set(1, 256, 100, 0.5f) == 0, "PB-4: a plugin target needs id 4096 + index");
    check(api->get(1, 0, 528, nullptr) == -1, "PB-4: api get with no value pointer fails");
    {
        const int past = 4096 + e->numParams + 5;
        const int before = g_sets[{ 256, past }];
        check(api->set(2, 256, past, 0.5f) == 1, "PB-4: a plugin index past numParams is queued (the queue cannot know)");
        sleep_ms(100);
        float pv = 0;
        check(g_sets[{ 256, past }] == before && api->get(2, 256, past, &pv) == -1, "PB-4: ... but not applied, and get fails");
    }
    // PB-12: 32 sets to one track in one batch all land
    for (int i = 0; i < 32; ++i) api->set(1, i, 522, 0.01f * i);
    for (int i = 0; i < 100 && std::fabs(val(31, 522) - 0.31f) > 1e-6f; ++i) sleep_ms(5);
    {
        int okb = 0;
        for (int i = 0; i < 32; ++i) okb += std::fabs(val(i, 522) - 0.01f * i) < 1e-6f;
        check(okb == 32, "PB-12: 32 sets to one track in one batch all land", std::to_string(okb));
    }
    // PB-8: the MPC setter calls back into paramBridge on paramBridge's own thread: the call fails, nothing hangs
    g_reenter_api = api;
    api->set(1, 0, 533, 0.3f);
    for (int i = 0; i < 200 && g_reenter_rc == 99; ++i) sleep_ms(5);
    g_reenter_api = nullptr;
    check(g_reenter_rc == -1, "PB-8: a call back into paramBridge while it holds its lock fails (no hang)", std::to_string(g_reenter_rc));
    api->set(1, 0, 528, 0.11f);
    for (int i = 0; i < 100 && val(0, 528) != 0.11f; ++i) sleep_ms(5);
    check(val(0, 528) == 0.11f, "PB-8: the server thread goes on after that");
    // PB-18: the tail of an overlong line is not run as a command
    {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un sa{};
        sa.sun_family = AF_UNIX;
        std::snprintf(sa.sun_path, sizeof sa.sun_path, "%s", g_sock);
        std::string out;
        if (connect(fd, (sockaddr*)&sa, sizeof sa) == 0) {
            std::string big(2100, 'x');
            big += "FOO\nHELLO\n";
            ssize_t w = write(fd, big.data(), big.size()); (void)w;
            char b[4096];
            for (int i = 0; i < 40 && !has(out, "OK version"); ++i) { ssize_t k = read(fd, b, sizeof b); if (k <= 0) break; out.append(b, (size_t)k); }
        }
        close(fd);
        check(has(out, "OK version") && !has(out, "ERR unknown command"), "PB-18: an overlong line's tail is dropped, the next line runs", out);
    }
    // PB-16: a client that sends a long reply's command and never reads does not stop the server thread
    {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        int small = 4096;
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
        sockaddr_un sa{};
        sa.sun_family = AF_UNIX;
        std::snprintf(sa.sun_path, sizeof sa.sun_path, "%s", g_sock);
        if (connect(fd, (sockaddr*)&sa, sizeof sa) == 0) {
            std::string c;   // 20 long replies (about 2.7 MB): more than the socket buffers hold
            for (int i = 0; i < 20; ++i) c += "PARAMS 2 plug\n";
            ssize_t w = write(fd, c.data(), c.size()); (void)w;
            sleep_ms(100);
            api->set(1, 0, 528, 0.33f);
            auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 400 && val(0, 528) != 0.33f; ++i) sleep_ms(5);
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            check(val(0, 528) == 0.33f && ms < 1500, "PB-16: a client that does not read stops the server for 1 s at most",
                  std::to_string(ms) + " ms");
        } else check(false, "PB-16: connect");
        close(fd);
        r = cmd("HELLO");
        check(has(r, "OK version"), "PB-16: the server answers again", r);
    }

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
    // PB-9: one LEARN at a time: another thread is refused while the owner polls; its watch_end does not end the owner's
    {
        struct Other { const PbApi* a; int begin = 99, poll = 99; static void* run(void* p) {
            Other* o = (Other*)p; int t, i, d; float v;
            o->begin = o->a->watch_begin(); o->poll = o->a->watch_poll(&t, &i, &d, &v); o->a->watch_end(); return nullptr; } };
        Other o; o.a = api;
        pthread_t th; pthread_create(&th, nullptr, Other::run, &o); pthread_join(th, nullptr);
        check(o.begin == -1 && o.poll == -1, "PB-9: a second LEARN (another thread) is refused while the first runs",
              std::to_string(o.begin) + " " + std::to_string(o.poll));
        g_vals[{ 36, 517 }] = 0.55f;
        check(api->watch_poll(&wt, &wi, &wid, &wv) == 1 && wi == 36, "PB-9: the other thread's watch_end did not end the owner's LEARN");
    }
    api->watch_end();
    {
        struct Other { const PbApi* a; int begin = 99; static void* run(void* p) { Other* o = (Other*)p; o->begin = o->a->watch_begin(); o->a->watch_end(); return nullptr; } };
        Other o; o.a = api;
        pthread_t th; pthread_create(&th, nullptr, Other::run, &o); pthread_join(th, nullptr);
        check(o.begin > 5000, "PB-9: after watch_end another thread can LEARN", std::to_string(o.begin));
        // an owner that goes away without watch_end frees LEARN after 2 s
        api->watch_begin();
        Other o2; o2.a = api;
        pthread_create(&th, nullptr, Other::run, &o2); pthread_join(th, nullptr);
        sleep_ms(2100);
        Other o3; o3.a = api;
        pthread_create(&th, nullptr, Other::run, &o3); pthread_join(th, nullptr);
        check(o2.begin == -1 && o3.begin > 5000, "PB-9: refused at once, free 2 s after the owner's last poll",
              std::to_string(o2.begin) + " " + std::to_string(o3.begin));
        api->watch_end();
    }
    // PB-2: while a socket WATCH runs (on the server thread), queued sets are still applied
    {
        struct W { std::string r; static void* run(void* p) { ((W*)p)->r = cmd("WATCH 2"); return nullptr; } };
        W w;
        pthread_t th; pthread_create(&th, nullptr, W::run, &w);
        sleep_ms(300);
        api->set(1, 0, 528, 0.66f);
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 300 && val(0, 528) != 0.66f; ++i) sleep_ms(5);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        pthread_join(th, nullptr);
        check(val(0, 528) == 0.66f && ms < 500, "PB-2: a set is applied while WATCH runs (not after it)", std::to_string(ms) + " ms");
        check(has(w.r, "OK"), "PB-2: WATCH still answers", w.r);
    }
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

    int okc = 0;   // 17 pad-safe ids (review 2026-12-20: only those can be ramped on a pad): DrumFX 1-8, Type1-8, Layer 1 Pitch Random
    for (int i = 0; i < 17; ++i) okc += has(cmd("RAMP 1 A01 " + std::to_string(i < 8 ? 1000 + i : i < 16 ? 1001 + i : 1186) + " 1.0 5000"), "OK");
    r = cmd("RAMP 1 A01 1187 1.0 5000");
    check(okc == 16 && has(r, "ERR too many ramps"), "at most 16 ramps", r);
    r = cmd("STOP");
    check(has(r, "OK stopped=16"), "STOP all", r);

    {   // review 2026-12-20 (measured: one READ of id 1008 on a drum pad crashed the MPC): only the safe ids per track type
        g_vals[{ 0, 1008 }] = 0.25f;
        g_sets[{ 0, 1008 }] = 0;
        r = cmd("GET 1 A01 1008");
        check(has(r, "ERR not a safe parameter"), "safe: GET of DrumFX 9 on a drum pad is refused", r);
        r = cmd("SET 1 A01 1008 0.5");
        float x = -1.f;
        check(has(r, "ERR not a safe parameter") && api->get(1, 0, 1008, &x) == -1, "safe: SET and api get of DrumFX 9 on a pad are refused", r);
        api->set(1, 0, 1008, 0.7f);
        r = cmd("RAMP 1 A01 1008 1.0 0");
        sleep_ms(150);
        check(g_sets[{ 0, 1008 }] == 0 && has(r, "ERR"), "safe: no write reached DrumFX 9 (api set, RAMP)", std::to_string(g_sets[{ 0, 1008 }]));
        check(has(cmd("GET 1 A01 1001"), "OK value="), "safe: DrumFX 2 on a pad is read");
        check(has(cmd("GET 1 prog 1110"), "OK value=") && has(cmd("GET 1 prog 514"), "ERR not a safe parameter"),
              "safe: drum program: Global Semi Tune yes, Filter Cutoff no");
        char d[64] = { 0 };
        check(api->display(1, 0, 1008, 0.5f, d, sizeof d) == -1, "safe: api display of DrumFX 9 on a pad is refused");
        check(has(cmd("GET 2 plug \"Max Steps\""), "OK value="), "safe: plugin parameters are not affected");
    }
    {   // 2026-12-20 keygroup program: hidden ids (measured: Filter Cutoff 514 does nothing on a keygroup program; the MPC
        // uses 555 at target 258, one value for all keygroups). paramBridge swaps the id: data/kg_hidden.txt.
        void* was = (*tracks)[2]->program;
        auto* kgp = new KeygroupProgram();
        (*tracks)[2]->program = kgp;
        for (int k = 0; k < 3; ++k) { g_vals[{ k, 514 }] = 0.1f; g_sets[{ k, 514 }] = 0; }
        g_vals[{ 257, 514 }] = 0.1f; g_sets[{ 257, 514 }] = 0;
        g_vals[{ 258, 555 }] = 0.1f; g_sets[{ 258, 555 }] = 0;
        r = cmd("SET 3 prog 514 0.3");
        check(has(r, "OK") && val(258, 555) == 0.3f, "hidden id: SET prog Filter Cutoff writes 555 at target 258", r);
        check(g_sets[{ 257, 514 }] == 0 && g_sets[{ 0, 514 }] == 0 && g_sets[{ 1, 514 }] == 0, "hidden id: nothing written to 514 (program or keygroups)");
        g_vals[{ 258, 555 }] = 0.6f;
        r = cmd("GET 3 prog 514");
        check(has(r, "value=0.600000"), "hidden id: GET prog Filter Cutoff reads 555 at target 258", r);
        api->set(3, 257, 514, 0.45f);
        sleep_ms(150);
        check(val(258, 555) == 0.45f, "hidden id: api set uses the hidden id");
        cmd("RAMP 3 prog 520 0.9 0");
        sleep_ms(150);
        check(val(258, 559) == 0.9f && g_sets[{ 257, 520 }] == 0, "hidden id: RAMP of Amp Env Decay (520) writes 559");
        cmd("SET 3 prog 1095 0.7");
        check(val(258, 599) == 0.7f, "hidden id: Velocity To Pan 1095 -> 599");
        cmd("SET 3 prog 1091 1");
        check(val(258, 595) == 1.f, "hidden id: LFO Reset 1091 -> 595");
        cmd("SET 3 prog 256 0.6");
        check(val(257, 256) == 1.f, "Mute: 0.6 is written as 1 (the MPC switches only at 1.0)");
        cmd("SET 3 prog 257 0.49");
        check(val(257, 257) == 0.f, "Solo: 0.49 is written as 0");
        check(has(cmd("GET 3 prog 1251"), "ERR not a safe parameter") && has(cmd("GET 1 prog 1175"), "ERR not a safe parameter"),
              "lists: harmonizer Note 1 Vel Scale (keygroup) and Portamento Time (drum program) are refused");
        check(has(cmd("GET 3 prog 537"), "ERR not a safe parameter") && has(cmd("GET 3 prog 1206"), "ERR not a safe parameter")
              && has(cmd("GET 3 0 1202"), "ERR not a safe parameter"),
              "keygroup: the 16 without a hidden id are refused (Amp Env Attack Curve, Total Random Amount, Attack Random per keygroup)");
        g_vals[{ 257, 1163 }] = 0.2f;
        cmd("SET 3 prog 1163 0.8");
        check(val(257, 1163) == 0.8f && val(258, 1163) == -1.f, "hidden id: a program id (Global LFO 1 Level) stays at the program");
        g_vals[{ 1, 514 }] = 0.1f;
        cmd("SET 1 A02 514 0.35");
        check(val(1, 514) == 0.35f, "hidden id: a drum pad's Filter Cutoff stays 514");
        check(has(cmd("GET 3 0 1008"), "ERR not a safe parameter") && has(cmd("GET 3 0 518"), "OK value="), "safe: keygroup: DrumFX 9 no, Level yes");
        (*tracks)[2]->program = was;
    }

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
        // TD-6 (API 7): seq_tempo_set sets one sequence slot's tempo (also not the current one) on the queue's thread
        if (api->version >= 7) {
            Sequence* s2 = factory->project->seqs[2];
            const float curBefore = factory->project->sequence->value;
            const int pc2 = g_prop_calls;
            check(api->seq_tempo_set(2, 77.5f) == 1, "TD-6: seq_tempo_set(2, 77.5) is queued");
            for (int i = 0; i < 200 && g_prop_calls == pc2; ++i) sleep_ms(5);
            float b2 = 0;
            check(g_prop_calls == pc2 + 1 && g_prop_obj == (void*)s2->prop && std::fabs(s2->value - 77.5f) < 1e-4f && g_prop_tid == g_runner_tid,
                  "TD-6: slot 3's tempo property is set to 77.5 on the queue's thread", std::to_string(s2->value));
            check(factory->project->sequence->value == curBefore, "TD-6: the current sequence keeps its tempo");
            check(api->seq_tempo(2, &b2) == 0 && std::fabs(b2 - 77.5f) < 1e-4f, "TD-6: seq_tempo(2) reads 77.5 back", std::to_string(b2));
            check(api->seq_tempo_set(3, 80.f) == 0 && api->seq_tempo_set(-1, 80.f) == 0, "TD-6: a slot that does not exist is refused");
            check(api->seq_tempo_set(1, NAN) == 0, "TD-6: a value that is not a number is refused");
            const int pc3 = g_prop_calls;
            api->seq_tempo_set(1, 1500.f);
            for (int i = 0; i < 200 && g_prop_calls == pc3; ++i) sleep_ms(5);
            check(factory->project->seqs[1]->value == 999.f, "TD-6: clamped by the sequence's range (1500 -> 999)",
                  std::to_string(factory->project->seqs[1]->value));
        } else check(false, "TD-6: the API is version 7", std::to_string(api->version));
    }
    if (api->version >= 10) {   // 0.9.0 (API 10): insert effects
        const int I1 = 0x6000, I2 = 0x7000, I3 = 0x8000;   // the MPC's ids of inserts 1, 2, 3 at the program level (257)
        auto wait_set = [](int id, int before) { for (int i = 0; i < 100 && g_sets[{ 257, id }] == before; ++i) sleep_ms(5); return g_sets[{ 257, id }] - before; };
        // 1. found by track and name, empty ones left out
        r = cmd("INSERTS");
        check(has(r, "INSERT track=1 type=drum name=\"Drum 001\" target=ins1 effect=\"percSeq\"") && has(r, "track=1 type=drum name=\"Drum 001\" target=ins3 effect=\"Fake Delay\" params=4")
                  && has(r, "INSERT track=4 type=submix name=\"Submix 1\" target=ins2 effect=\"Fake Delay\"") && has(r, "END count=3"), "INSERTS: the 3 loaded inserts, submix included, empty ones left out", r);
        char nm[128] = { 0 };
        int i1 = 0, i3 = 0, s2 = 0;
        check(api->track_count() == 3 && api->track_count_all() == 5, "API: 3 normal tracks, 5 in all");
        check(api->insert_info(1, 1, nm, sizeof nm, &i1) == e->numParams && !std::strcmp(nm, "percSeq") && PB_INST_IS_INSERT(i1) && PB_INSERT_OF(i1) == 1, "API: insert 1 = percSeq, its parameter count", nm);
        check(api->insert_info(1, 3, nm, sizeof nm, &i3) == 4 && !std::strcmp(nm, "Fake Delay") && PB_INSERT_OF(i3) == 3, "API: insert 3 = the MPC effect", nm);
        check(api->insert_info(4, 2, nm, sizeof nm, &s2) == 4 && PB_INSERT_OF(s2) == 2, "API: insert 2 of the submix");
        check(api->insert_info(1, 2, nm, sizeof nm, nullptr) == -1 && api->insert_info(1, 5, nm, sizeof nm, nullptr) == -1 && api->insert_info(1, 0, nm, sizeof nm, nullptr) == -1
                  && api->insert_info(3, 1, nm, sizeof nm, nullptr) == -1 && api->insert_info(9, 1, nm, sizeof nm, nullptr) == -1, "API: empty insert, wrong insert, no mixer, no track: -1");
        check(api->insert_param_name(1, 3, 2, nm, sizeof nm) == 0 && !std::strcmp(nm, "Feedback") && api->insert_param_name(1, 3, 4, nm, sizeof nm) == -1, "API: parameter name of an MPC effect", nm);
        check(api->insert_param_name(1, 1, 0, nm, sizeof nm) == 0 && nm[0] && api->insert_param_automatable(1, 3, 0) == 1, "API: parameter name of a VST effect");
        char ty[16] = { 0 };
        uint64_t u4 = 0;
        check(api->track_any(4, ty, sizeof ty, nm, sizeof nm, &u4) == 0 && !std::strcmp(ty, "submix") && !std::strcmp(nm, "Submix 1") && u4 == submixTrack
                  && api->track_any(5, ty, sizeof ty, nm, sizeof nm, nullptr) == 0 && !std::strcmp(ty, "main") && api->track_any(6, ty, sizeof ty, nm, sizeof nm, nullptr) == -1, "API: type and name after the normal tracks", ty);
        // 2. reads and writes reach the right insert; wrong ones are refused
        int b = g_sets[{ 257, I3 + 2 }];
        check(api->set(1, i3, 4096 + 2, 0.7f) == 1 && wait_set(I3 + 2, b) == 1 && std::fabs(val(257, I3 + 2) - 0.7f) < 1e-6, "set: insert 3, parameter 2 -> (257, 0x8002)");
        float v = 0;
        check(api->get(1, i3, 4096 + 2, &v) == 0 && std::fabs(v - 0.7f) < 1e-6, "get reads it back");
        b = g_sets[{ 257, I1 + 5 }];
        check(api->set(1, i1, 4096 + 5, 0.3f) == 1 && wait_set(I1 + 5, b) == 1, "set: insert 1, parameter 5 -> (257, 0x6005)");
        const int all0 = [] { int n = 0; for (auto& p : g_sets) n += p.second; return n; }();
        api->set(1, i3, 4096 + 4, 0.5f);            // past the effect's last parameter
        api->set(1, i1 ^ i3 ^ i1 ^ 1, 4096, 0.5f);  // insert 3 with another effect's code
        api->set(3, i3, 4096, 0.5f);                // a track without inserts
        api->set(2, i3, 4096, 0.5f);                // a track whose insert 3 is empty
        sleep_ms(60);
        const int all1 = [] { int n = 0; for (auto& p : g_sets) n += p.second; return n; }();
        check(all1 == all0, "set: past the end, another effect's code, no or empty insert: nothing written", std::to_string(all1 - all0));
        check(api->get(1, i3, 4096 + 4, &v) == -1 && api->get(2, i3, 4096, &v) == -1 && api->set(1, i3, 100, 0.5f) == 0, "get / set refuse them too");
        r = cmd("SET 1 ins3 Feedback 0.2");
        check(has(r, "OK") && std::fabs(val(257, I3 + 2) - 0.2f) < 1e-6, "SET 1 ins3 Feedback 0.2", r);
        r = cmd("GET 1 ins3 2");
        check(has(r, "OK value=0.200000"), "GET 1 ins3 2", r);
        r = cmd("GET 1 ins2 0");
        check(has(r, "ERR no effect in this insert"), "GET 1 ins2 0: empty", r);
        r = cmd("PARAMS 4 ins2");
        check(has(r, "PARAM index=3 name=\"Mix\"") && has(r, "END count=4"), "PARAMS 4 ins2", r);
        // 3. another effect in the insert: nothing is written, a ramp stops; the old one is back: it works again
        auto* reverb = new AirEffect();
        reverb->name = "Fake Reverb";
        cmd("RAMP 1 ins3 0 1.0 3000");
        sleep_ms(50);
        insert_of(drum, 3)->juce = reverb;
        sleep_ms(50);
        b = g_sets[{ 257, I3 }];
        api->set(1, i3, 4096, 0.9f);
        sleep_ms(80);
        check(g_sets[{ 257, I3 }] == b && api->get(1, i3, 4096, &v) == -1 && api->display(1, i3, 4096, 0.5f, nm, sizeof nm) == -1, "swapped effect: no write, no read, the ramp stopped");
        int r3 = 0;
        check(api->insert_info(1, 3, nm, sizeof nm, &r3) == 4 && !std::strcmp(nm, "Fake Reverb") && r3 != i3, "swapped effect: the new name, another code", nm);
        insert_of(drum, 3)->juce = delay;
        check(api->set(1, i3, 4096, 0.9f) == 1 && wait_set(I3, b) == 1, "the old effect is back: writes work again");
        delay->name = "Fake Chorus";   // another effect at the same address
        b = g_sets[{ 257, I3 }];
        api->set(1, i3, 4096, 0.1f);
        sleep_ms(60);
        check(g_sets[{ 257, I3 }] == b, "another effect at the same address: no write");
        delay->name = "Fake Delay";
        // 4. LEARN catches a control moved on an insert, also on a submix
        int wt = 0, wi = 0, wid = 0;
        g_vals[{ 257, I2 + 1 }] = 0.1f;
        sleep_ms(1100);   // paramBridge's own writes of the last second do not count
        check(api->watch_begin() > 5000, "LEARN: snapshot");
        for (int i = 0; i < 8; ++i) { api->watch_poll(&wt, &wi, &wid, &v); sleep_ms(50); }
        g_vals[{ 257, I3 + 1 }] = 0.42f;
        check(api->watch_poll(&wt, &wi, &wid, &v) == 1 && wt == 1 && wi == i3 && wid == 4096 + 1 && std::fabs(v - 0.42f) < 1e-6, "LEARN: insert 3, parameter 1 on track 1", std::to_string(wi) + " " + std::to_string(wid));
        g_vals[{ 257, I2 + 1 }] = 0.66f;
        check(api->watch_poll(&wt, &wi, &wid, &v) == 1 && wt == 4 && wi == s2 && wid == 4096 + 1, "LEARN: insert 2 of the submix", std::to_string(wt));
        insert_of(drum, 3)->juce = reverb;
        check(api->watch_poll(&wt, &wi, &wid, &v) == -1, "LEARN: a swapped effect asks for a new snapshot");
        insert_of(drum, 3)->juce = delay;
        api->watch_end();
    } else check(false, "the API is version 10", std::to_string(api->version));
    e->dispatcher(e, effClose, 0, 0, nullptr, 0);
    std::printf("%s (%d failures)\n", fails ? "FAILED" : "PASSED", fails);
    return fails ? 1 : 0;
}
