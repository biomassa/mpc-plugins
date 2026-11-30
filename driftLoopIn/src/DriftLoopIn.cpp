// driftLoop In - an MPC insert effect by blackdingus: live input for driftLoop.
//
// Put it on the track that carries the live sound (an audio track with Monitor In, for example). The effect appends the
// audio to a shared memory ring (common/live_in.h, segment /driftloop-in-A) that driftLoop reads. The audio passes
// through unchanged while no driftLoop runs; while a driftLoop reads the input, the effect is silent (driftLoop's
// MONITOR plays the input). No controls. With the measurement switch
// (build.py --define DL_MEASURE=1) it logs once per second to /tmp/dlin-measure.log.
//
// Audio thread: no allocation, no locks, no system calls (the segment is opened in the constructor).

#include "mpc_plugin.h"
#include "../../common/live_in.h"

#include <algorithm>
#include <cmath>
#ifdef DL_MEASURE
#include <cstdio>
#include <thread>
#endif

class DriftLoopIn : public mpc::Plugin
{
public:
    DriftLoopIn() : mpc::Plugin(makeInfo())
    {
        seg_ = livein::openWriter(0);
#ifdef DL_MEASURE
        logThread_ = std::thread([this] { logLoop(); });
#endif
    }
    ~DriftLoopIn() override
    {
#ifdef DL_MEASURE
        quit_.store(true);
        if (logThread_.joinable()) logThread_.join();
#endif
        livein::closeSegment(seg_, true);
    }

    void prepare(double, int) override {}
    void reset() override {}

    void process(mpc::ProcessContext& ctx) override
    {
        const int n = ctx.numFrames;
        const int64_t t0 = livein::nowNs();
        const float* inL = (ctx.inputs && ctx.numInputs > 0) ? ctx.inputs[0] : nullptr;
        const float* inR = (ctx.inputs && ctx.numInputs > 1) ? ctx.inputs[1] : inL;
        if (seg_ && inL) livein::append(seg_, inL, inR, n, t0);   // first: the outputs can be the same memory as the inputs
#ifdef DL_MEASURE
        float pk = 0.0f;
        for (int i = 0; inL && i < n; ++i) pk = std::max(pk, std::max(std::fabs(inL[i]), std::fabs(inR[i])));
        if (pk > mPeak_.load(std::memory_order_relaxed)) mPeak_.store(pk, std::memory_order_relaxed);
        const int64_t last = mLast_.exchange(t0);
        if (last > 0 && (double)(t0 - last) * 1e-6 > mGap_.load()) mGap_.store((double)(t0 - last) * 1e-6);
        mFrames_.fetch_add(n, std::memory_order_relaxed);
#endif
        // pass-through, muted while a driftLoop reads the input (its audio block within the last 200 ms): driftLoop's
        // MONITOR plays it then. The mute fades over 10 ms.
        const bool mute = seg_ && t0 - seg_->h.readerNs.load(std::memory_order_relaxed) < 200000000;
        const float target = mute ? 0.0f : 1.0f, step = 1.0f / 441.0f;
        float g = g_;
        for (int ch = 0; ch < std::min(ctx.numOutputs, 2); ++ch)
        {
            const float* in = ch == 0 ? inL : inR;
            float* out = ctx.outputs[ch];
            if (!in) { std::fill(out, out + n, 0.0f); continue; }
            g = g_;
            for (int i = 0; i < n; ++i)
            {
                g = g < target ? std::min(target, g + step) : std::max(target, g - step);
                out[i] = in[i] * g;
            }
        }
        g_ = g;
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "driftLoop In";
        info.vendor       = "blackdingus";   // must match plugin.json "manufacturer"
        info.uniqueId     = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);   // must match plugin.json "uid"
        info.version      = 100;            // 0.1.0
        info.isInstrument = false;
        info.numInputs    = 2;
        info.numOutputs   = 2;
        info.tailSamples  = 1;
        return info;
    }
    static constexpr char kUid[5] = "BxDi";

    livein::Segment* seg_ = nullptr;
    float g_ = 1.0f;   // pass-through gain (0 while driftLoop reads the input)
#ifdef DL_MEASURE
    void logLoop()
    {
        FILE* f = std::fopen("/tmp/dlin-measure.log", "a");
        if (!f) return;
        std::fprintf(f, "start segment %s writers %u\n", seg_ ? "ok" : "FAILED", seg_ ? seg_->h.writers.load() : 0u);
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::fprintf(f, "%.3f frames %d peak %.4f gap max %.2f ms writePos %llu\n", (double)livein::nowNs() * 1e-9, mFrames_.exchange(0),
                         mPeak_.exchange(0.0f), mGap_.exchange(0.0), seg_ ? (unsigned long long)seg_->h.writePos.load() : 0ull);
            std::fflush(f);
        }
        std::fclose(f);
    }
    std::thread logThread_;
    std::atomic<bool> quit_{false};
    std::atomic<float> mPeak_{0.0f};
    std::atomic<double> mGap_{0.0};
    std::atomic<int64_t> mLast_{0};
    std::atomic<int> mFrames_{0};
#endif
};

MPC_PLUGIN_ENTRY(DriftLoopIn)
