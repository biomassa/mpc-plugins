// autostep: does a parameter jump at an audio-block edge make a step (click / zipper) in the output?
//
// The MPC applies automation and Q-Link turns once per audio block (128 frames), without smoothing
// (mpc-sdk features/code/plugins/docs/host-behaviour.md). This tool loads a built plugin (native .dylib/.so)
// the way a VST2 host does, plays a steady tone, and for each case jumps one parameter between two values at
// block edges. It high-passes the output at 4 kHz (4th-order Butterworth), which removes the steady tone, and
// compares the peak of what is left in the second after each jump with the same peak in the steady sound at both
// values. A value that jumps at a block edge makes a broadband click; a value ramped across the block makes
// almost none.
//
// Each change is made two ways and compared:
//   jump       the whole change at one 128-frame block edge (what the MPC does)
//   staircase  the same change in 16 equal steps, one per 32-frame block (the MPC's smallest block size),
//              about 12 ms in all: a reference that is close to smooth
//   ratio = high-passed peak after the jumps / high-passed peak after the staircases
//   STEP     ratio >= 3   the plugin passes the jump on (up to 16 for a plain step; less on dB or log scales)
//   ok       ratio <  3   the plugin smooths the change itself (about 1)
//   A STEP also needs the jump's high-passed peak to be at least 1/100 (-40 dB) of the output RMS: the corner
//   of a ramp can pass the ratio but stays far below that.
//   NOT EXERCISED  the steady sound at the two values does not differ: the case says nothing
//
// Usage: autostep <plugin.dylib> <cases.txt> [--wav dir]   (env MPC_PLUGIN_FOLDER etc. as the plugin needs)
// cases.txt, one command per line (a line that starts with # is a comment):
//   input sine <Hz>          feed a sine (effects); default: no input (silence)
//   note <n> [vel]           send a note-on before the warm-up (instruments)
//   set <Name>=<0..1>        set a parameter (normalised) before the next case / warm-up
//   program <n>              select program n (effSetProgram)
//   warm <s>                 render this long, in real time, before the first case (default 1): plugins that
//                            load files or react on their own threads need the time
//   minlevel <rms>           fail (exit 2) if the output RMS after the warm-up is below this (default 0.001)
//   case <Name> <from> <to>  measure a jump of <Name> between two normalised values
//   measure <label>          no jump: settle 1 s, then print the high-passed peak and the RMS of the next 2 s
//                            (for example the plugin's own modulation on versus off)
// Exit code: 0 all ok, 1 at least one STEP, 2 error.
#include <dlfcn.h>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include "mpc_vst2_abi.h"

static const int kBlock = 128;
static const double kRate = 44100.0;

static VstTimeInfo g_time;
static double g_pos = 0;

static VstIntPtr host(AEffect*, VstInt32 op, VstInt32, VstIntPtr, void* ptr, float)
{
    switch (op)
    {
    case audioMasterVersion: return 2400;
    case audioMasterGetTime:
        std::memset(&g_time, 0, sizeof g_time);
        g_time.samplePos = g_pos; g_time.sampleRate = kRate; g_time.tempo = 120.0;
        g_time.ppqPos = g_pos / kRate * 2.0; g_time.timeSigNumerator = 4; g_time.timeSigDenominator = 4;
        g_time.flags = 2 | 512 | 1024;   // transport playing, ppq valid, tempo valid
        return (VstIntPtr)&g_time;
    case audioMasterGetSampleRate: return (VstIntPtr)kRate;
    case audioMasterGetBlockSize: return kBlock;
    case audioMasterGetVendorString: if (ptr) std::strcpy((char*)ptr, "autostep"); return 1;
    case audioMasterGetProductString: if (ptr) std::strcpy((char*)ptr, "autostep"); return 1;
    default: return 0;
    }
}

struct Host
{
    AEffect* fx = nullptr;
    std::map<std::string, int> idx;
    double sinHz = 0, sinPh = 0;
    std::vector<VstMidiEvent> pending;
    std::vector<float> in[2], out[8];

    bool open(const char* path)
    {
        void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!h) { std::fprintf(stderr, "dlopen: %s\n", dlerror()); return false; }
        auto entry = (AEffect* (*)(audioMasterCallback))dlsym(h, "VSTPluginMain");
        if (!entry) { std::fprintf(stderr, "no VSTPluginMain\n"); return false; }
        fx = entry(host);
        if (!fx || fx->magic != kEffectMagic) { std::fprintf(stderr, "bad AEffect\n"); return false; }
        fx->dispatcher(fx, effOpen, 0, 0, nullptr, 0);
        fx->dispatcher(fx, effSetSampleRate, 0, 0, nullptr, (float)kRate);
        fx->dispatcher(fx, effSetBlockSize, 0, kBlock, nullptr, 0);
        fx->dispatcher(fx, effMainsChanged, 0, 1, nullptr, 0);
        for (int i = 0; i < fx->numParams; ++i)
        {
            char n[256] = {0};
            fx->dispatcher(fx, effGetParamName, i, 0, n, 0);
            if (!idx.count(n)) idx[n] = i;
        }
        for (auto& v : in) v.assign(kBlock, 0.f);
        for (auto& v : out) v.assign(kBlock, 0.f);
        return true;
    }
    int param(const std::string& n)
    {
        if (n.size() > 1 && n[0] == '#') return std::stoi(n.substr(1));   // by index: plugins with unnamed slots
        auto it = idx.find(n);
        if (it == idx.end()) { std::fprintf(stderr, "unknown parameter '%s'\n", n.c_str()); std::exit(2); }
        return it->second;
    }
    void set(const std::string& n, float v) { fx->setParameter(fx, param(n), v); }
    void note(int n, int vel)
    {
        VstMidiEvent e{};
        e.type = 1; e.byteSize = sizeof e; e.midiData[0] = (char)0x90; e.midiData[1] = (char)n; e.midiData[2] = (char)vel;
        pending.push_back(e);
    }
    // one block; appends the output channels 0/1 to L/R
    void block(std::vector<float>& L, std::vector<float>& R, int frames = kBlock)
    {
        if (!pending.empty())
        {
            std::vector<char> buf(sizeof(VstInt32) * 2 + sizeof(void*) * pending.size() + 16);
            VstEvents* ev = (VstEvents*)buf.data();
            ev->numEvents = (VstInt32)pending.size();
            for (size_t i = 0; i < pending.size(); ++i) ev->events[i] = (VstEvent*)&pending[i];
            fx->dispatcher(fx, effProcessEvents, 0, 0, ev, 0);
        }
        for (int i = 0; i < frames; ++i)
        {
            const float s = sinHz > 0 ? 0.5f * (float)std::sin(sinPh) : 0.f;
            sinPh += 2 * M_PI * sinHz / kRate; if (sinPh > 2 * M_PI) sinPh -= 2 * M_PI;
            in[0][i] = in[1][i] = s;
        }
        float* ins[2] = {in[0].data(), in[1].data()};
        float* outs[8];
        for (int c = 0; c < 8; ++c) { std::fill(out[c].begin(), out[c].end(), 0.f); outs[c] = out[c].data(); }
        fx->processReplacing(fx, ins, outs, frames);
        pending.clear();
        g_pos += frames;
        const std::vector<float>& r = fx->numOutputs > 1 ? out[1] : out[0];
        L.insert(L.end(), out[0].begin(), out[0].begin() + frames);
        R.insert(R.end(), r.begin(), r.begin() + frames);
    }
    void render(double secs, std::vector<float>& L, std::vector<float>& R, bool realtime = false)
    {
        const int n = (int)std::ceil(secs * kRate / kBlock);
        const auto t0 = std::chrono::steady_clock::now();
        for (int b = 0; b < n; ++b)
        {
            block(L, R);
            if (realtime) std::this_thread::sleep_until(t0 + std::chrono::microseconds((long long)((b + 1) * kBlock * 1e6 / kRate)));
        }
    }
};

struct Stats { double dmax = 0, rms[2] = {0, 0}, drms[2] = {0, 0}; };

// 4th-order Butterworth high-pass at 4 kHz: two biquads (Q 0.5412, 1.3066), RBJ cookbook
struct Biquad
{
    double b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
    Biquad(double fc, double q)
    {
        const double w = 2 * M_PI * fc / kRate, c = std::cos(w), al = std::sin(w) / (2 * q), a0 = 1 + al;
        b0 = (1 + c) / 2 / a0; b1 = -(1 + c) / a0; b2 = (1 + c) / 2 / a0; a1 = -2 * c / a0; a2 = (1 - al) / a0;
    }
    double run(double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
};

static Stats stats(const std::vector<float>& L, const std::vector<float>& R)
{
    Stats s;
    const std::vector<float>* ch[2] = {&L, &R};
    for (int c = 0; c < 2; ++c)
    {
        const auto& y = *ch[c];
        double e = 0, d = 0;
        Biquad h1(4000, 0.5412), h2(4000, 1.3066);
        for (size_t n = 0; n < y.size(); ++n)
        {
            const double hp = std::fabs(h2.run(h1.run(y[n])));
            if (n >= 64 && hp > s.dmax) s.dmax = hp;   // skip the filter's own start
            e += (double)y[n] * y[n]; d += hp * hp;
        }
        const double m = y.size() > 1 ? (double)(y.size() - 1) : 1.0;
        s.rms[c] = std::sqrt(e / m); s.drms[c] = std::sqrt(d / m);
    }
    return s;
}

// debug: AUTOSTEP_DUMP=<dir> writes the first jump and staircase of every case as 32-bit float mono WAV (left)
static void dumpWav(const std::string& path, const std::vector<float>& x)
{
    FILE* f = std::fopen(path.c_str(), "wb"); if (!f) return;
    const uint32_t n = (uint32_t)x.size() * 4, sr = (uint32_t)kRate, br = sr * 4;
    const uint16_t fmt = 3, ch = 1, ba = 4, bits = 32;
    const uint32_t riff = 36 + n, fl = 16;
    std::fwrite("RIFF", 1, 4, f); std::fwrite(&riff, 4, 1, f); std::fwrite("WAVEfmt ", 1, 8, f); std::fwrite(&fl, 4, 1, f);
    std::fwrite(&fmt, 2, 1, f); std::fwrite(&ch, 2, 1, f); std::fwrite(&sr, 4, 1, f); std::fwrite(&br, 4, 1, f);
    std::fwrite(&ba, 2, 1, f); std::fwrite(&bits, 2, 1, f); std::fwrite("data", 1, 4, f); std::fwrite(&n, 4, 1, f);
    std::fwrite(x.data(), 4, x.size(), f); std::fclose(f);
}

static bool differ(double a, double b) { const double m = std::max(std::fabs(a), std::fabs(b)); return m > 1e-6 && std::fabs(a - b) / m > 0.02; }

int main(int argc, char** argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: autostep <plugin> <cases.txt>\n"); return 2; }
    Host h;
    if (!h.open(argv[1])) return 2;
    std::ifstream f(argv[2]);
    if (!f) { std::fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }
    double warm = 1.0, minlevel = 0.001; bool warmed = false; int nstep = 0, cases = 0;
    std::vector<float> L, R;
    std::string line;
    std::printf("%-26s %8s %8s  %10s %10s %10s %10s  %6s  %s\n", "parameter", "from", "to", "steady-a", "steady-b", "jump", "staircase", "ratio", "verdict");
    while (std::getline(f, line))
    {
        if (const auto p = line.find_first_not_of(" \t"); p == std::string::npos || line[p] == '#') continue;   // blank or comment line
        std::istringstream ls(line);
        std::string cmd; if (!(ls >> cmd)) continue;
        if (cmd == "input") { std::string k; ls >> k >> h.sinHz; }
        else if (cmd == "note") { int n, v = 100; ls >> n; if (!(ls >> v)) v = 100; h.note(n, v); }
        else if (cmd == "warm") ls >> warm;
        else if (cmd == "program") { int n; ls >> n; h.fx->dispatcher(h.fx, effSetProgram, 0, n, nullptr, 0); }
        else if (cmd == "minlevel") ls >> minlevel;
        else if (cmd == "set")
        {
            std::string rest; std::getline(ls, rest);
            rest.erase(0, rest.find_first_not_of(' '));
            const auto eq = rest.rfind('=');
            h.set(rest.substr(0, eq), std::stof(rest.substr(eq + 1)));
        }
        else if (cmd == "case")
        {
            // "case <Name with spaces> <from> <to>": the last two words are the values
            std::vector<std::string> w; std::string t; while (ls >> t) w.push_back(t);
            if (w.size() < 3) { std::fprintf(stderr, "bad case line: %s\n", line.c_str()); return 2; }
            const float a = std::stof(w[w.size() - 2]), b = std::stof(w.back());
            std::string name = w[0]; for (size_t i = 1; i + 2 < w.size(); ++i) name += " " + w[i];
            if (!warmed)
            {
                L.clear(); R.clear(); h.render(warm, L, R, true); warmed = true;
                std::vector<float> l2(L.end() - std::min<size_t>(L.size(), 22050), L.end()), r2(R.end() - std::min<size_t>(R.size(), 22050), R.end());
                const Stats w = stats(l2, r2);
                std::printf("output after warm-up: RMS %.4f / %.4f\n", w.rms[0], w.rms[1]);
                if (std::max(w.rms[0], w.rms[1]) < minlevel) { std::fprintf(stderr, "output too quiet: the setup does not play\n"); return 2; }
            }
            // steady at a, then 4 jumps a->b->a (1 s each; 1 s = 344.5 blocks, so the tone's phase differs per jump),
            // then steady at b
            h.set(name, a); L.clear(); R.clear(); h.render(1.0, L, R);
            L.clear(); R.clear(); h.render(0.5, L, R); const Stats sa = stats(L, R);
            // 4 rounds of: jump a->b, jump b->a, staircase a->b, staircase b->a (1 s each; 1 s = 344.5 blocks, so
            // the tone's phase differs every time)
            double after = 0, stair = 0;
            const char* dumpDir = std::getenv("AUTOSTEP_DUMP");
            int dumped = 0;
            auto safe = [&]() { std::string n = name; for (char& c : n) if (c == ' ' || c == '/') c = '_'; return n; };
            // every window starts with the last 256 samples before the change, so the change itself is inside it
            auto preroll = [&]() {
                const size_t k = std::min<size_t>(256, L.size());
                std::vector<float> l(L.end() - k, L.end()), r(R.end() - k, R.end()); L.swap(l); R.swap(r);
            };
            auto jump = [&](float from, float to) {
                (void)from; preroll(); h.set(name, to); h.render(1.0, L, R); after = std::max(after, stats(L, R).dmax);
                if (dumpDir && !(dumped & 1)) { dumpWav(std::string(dumpDir) + "/" + safe() + "-jump.wav", L); dumped |= 1; }
            };
            auto steps = [&](float from, float to) {
                preroll();
                for (int i = 1; i <= 16; ++i) { h.set(name, from + (to - from) * i / 16.0f); h.block(L, R, 32); }
                h.render(1.0, L, R); stair = std::max(stair, stats(L, R).dmax);
                if (dumpDir && !(dumped & 2)) { dumpWav(std::string(dumpDir) + "/" + safe() + "-stair.wav", L); dumped |= 2; }
            };
            for (int k = 0; k < 4; ++k) { jump(a, b); jump(b, a); steps(a, b); steps(b, a); }
            h.set(name, b); L.clear(); R.clear(); h.render(1.0, L, R);
            L.clear(); R.clear(); h.render(0.5, L, R); const Stats sb = stats(L, R);
            h.set(name, a);                                   // leave the parameter where it started
            const double ratio = after / std::max(stair, 1e-9);
            const bool exercised = differ(sa.rms[0], sb.rms[0]) || differ(sa.rms[1], sb.rms[1])
                                || differ(sa.drms[0], sb.drms[0]) || differ(sa.drms[1], sb.drms[1]);
            const double floor = 0.01 * std::max({sa.rms[0], sa.rms[1], sb.rms[0], sb.rms[1]});
            const bool step = ratio >= 3.0 && after >= floor;
            const char* verdict = !exercised ? "NOT EXERCISED" : step ? "STEP" : "ok";
            if (exercised && step) ++nstep;
            ++cases;
            std::printf("%-26s %8.3f %8.3f  %10.6f %10.6f %10.6f %10.6f  %6.2f  %s\n", name.c_str(), a, b, sa.dmax, sb.dmax, after, stair, ratio, verdict);
            std::fflush(stdout);
        }
        else if (cmd == "measure")
        {
            std::string label; std::getline(ls, label); label.erase(0, label.find_first_not_of(' '));
            if (!warmed) { L.clear(); R.clear(); h.render(warm, L, R, true); warmed = true; }
            L.clear(); R.clear(); h.render(1.0, L, R);
            L.clear(); R.clear(); h.render(2.0, L, R);
            const Stats m = stats(L, R);
            std::printf("measure %-30s high-passed peak %10.6f   RMS %.4f / %.4f\n", label.c_str(), m.dmax, m.rms[0], m.rms[1]);
        }
        else { std::fprintf(stderr, "unknown command '%s'\n", cmd.c_str()); return 2; }
    }
    std::printf("%d cases, %d STEP\n", cases, nstep);
    return nstep ? 1 : 0;
}
