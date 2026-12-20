// seqSwitch - an MPC instrument plugin by blackdingus
//
// MIT licence, see LICENSE in the repository root.
//
// What it does
//   A silent instrument that switches every running instance of our sequencers (scalaSeq, percSeq, ...) to the same
//   sequence 1-32 from one place. A touch on a sequence button (or automation of Sequence) sends a command; Timing
//   says when the seqs switch: AT ONCE, or NEXT BAR (all seqs together at the next bar line). The new sequence starts
//   at its Range Start.
//
// Signal flow
//   Sequence / Timing -> ssw::Logic (audio thread, once per block) -> the sequence bus (common/seq_bus.h: a POSIX
//   shared memory segment in /dev/shm) -> every seq reads it in its own audio block. The audio outputs stay silent.
//   The seqs write a time stamp into the bus on every block; seqSwitch shows how many did so in the last second.
//
// Threads
//   process() (audio): Sequence changes -> commands; the waiting switch; never a system call.
//   worker (own thread, started in the constructor): opens the bus, counts the followers and writes the readouts to
//   the host (Following, Playing, Waiting, and Sequence when another seqSwitch sent a command). Every 25 ms.
//
// Parameters (ids are permanent; append new ones at the end)
//   0  Following  readout: "FOLLOWING n PLUGINS" (parameter 0 is nudged by the host at load: the worker writes it back)
//   1  Sequence   1-32: the sequence to switch to (the 32 buttons)
//   2  Timing     AT ONCE / NEXT BAR (default NEXT BAR)
//   3  Playing    readout: the sequence the seqs play (amber button)
//   4  Waiting    readout: a switch waits for the bar line (the Sequence button is blue)

#include "mpc_plugin.h"
#include "ssw_logic.h"
#include "../../common/keep_automation.h"   // automation targets (user 2026-12-12)

#include <chrono>
#include <cmath>
#include <thread>

namespace {

enum ParamIndex { kFollowing = 0, kSequence, kTiming, kPlaying, kWaiting, kNumParams };

constexpr auto kTick = std::chrono::milliseconds(25);
constexpr int64_t kAliveWindowNs = 1000000000LL;   // a follower counts while its time stamp is less than 1 s old

} // namespace

class SeqSwitch : public mpc::Plugin
{
public:
    SeqSwitch() : mpc::Plugin(makeInfo())
    {
        addParam(mpc::intParam("following", "Following", 0, seqbus::kSlots, 0));
        addParam(mpc::intParam("sequence", "Bit", 1, seqbus::kSeqs, 1));
        addParam(mpc::choiceParam("timing", "Timing", {"AT ONCE", "NEXT BAR"}, 1));
        addParam(mpc::intParam("playing", "Playing", 1, seqbus::kSeqs, 1));
        addParam(mpc::boolParam("waiting", "Waiting", false));
        // automation targets (user 2026-12-12): Following, Playing and Waiting are screen parameters
        keepauto::apply(params_, {"Bit", "Timing"});
        logic_.id = (uint32_t)(((uintptr_t)this >> 4) ^ (uintptr_t)seqbus::nowNs()) | 1u;
        worker_ = std::thread([this] { run(); });
    }

    ~SeqSwitch() override
    {
        quit_.store(true);
        if (worker_.joinable()) worker_.join();
        seqbus::unmap(bus_.load());
    }

    void reset() override { restore_.store(true); }

    void process(mpc::ProcessContext& ctx) override
    {
        const int value = seqValue();
        if (restore_.load(std::memory_order_relaxed) && restore_.exchange(false)) logic_.restore(value);   // review SW-8: read first
        const mpc::Transport& t = ctx.transport;
        const bool playing = t.valid && t.playing && t.ppqValid;
        const double sr = ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0;
        const double bpm = (t.tempoValid && t.bpm > 1) ? t.bpm : 120.0;
        const double barQ = t.timeSigDenominator > 0 ? 4.0 * t.timeSigNumerator / t.timeSigDenominator : 4.0;
        // review SW-3: the bar line is taken from the counted beats (the followers count the same way)
        const double qps = bpm / 60.0 / sr;
        const double counted = beats_.update(playing, t.ppqPos, qps, ctx.numFrames);
        logic_.block(bus_.load(std::memory_order_acquire), value, getInt(kTiming), playing, counted, barQ > 0 ? barQ : 4.0,
                     ctx.numFrames, qps, beats_.wrapFrom);   // review SW-2
        if (logic_.showValue >= 0) { show_.store(logic_.showValue); logic_.showValue = -1; }
        outPlaying_.store(logic_.playing, std::memory_order_relaxed);
        outWaiting_.store(logic_.waiting, std::memory_order_relaxed);
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        if (index != kFollowing) return false;
        const int n = (int)std::lround(plain);
        out = n <= 0 ? "NO PLUGINS FOLLOWING" : n == 1 ? "FOLLOWING 1 PLUGIN" : "FOLLOWING " + std::to_string(n) + " PLUGINS";
        return true;
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "seqSwitch";
        info.vendor = "blackdingus";                         // must match plugin.json "manufacturer"
        info.uniqueId = MPC_FOURCC('B', 'x', 'S', 'w');     // must match plugin.json "uid"
        info.version = 300;   // 0.3.0 = plugin.json (user 2026-12-19)
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        info.tailSamples = 0;
        return info;
    }

    int seqValue() { const int v = getInt(kSequence) - 1; return v < 0 ? 0 : v >= seqbus::kSeqs ? seqbus::kSeqs - 1 : v; }

    // worker: a readout (or the Sequence shown for another seqSwitch's command) -> the host
    void publish(int index, int value)
    {
        if (getInt(index) == value) return;
        set(index, (float)value);
        notifyHostParameterChanged(index);
    }

    void run()
    {
        seqbus::Bus* bus = nullptr;
        auto nextOpen = std::chrono::steady_clock::now();
        while (!quit_.load())
        {
            if (!bus && std::chrono::steady_clock::now() >= nextOpen)
            {
                bus = seqbus::open(&quit_);   // review SW-8: the destructor does not wait for open()
                if (bus) bus_.store(bus, std::memory_order_release);
                else nextOpen = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            }
            publish(kFollowing, bus ? seqbus::count(bus, seqbus::nowNs(), kAliveWindowNs) : 0);
            publish(kPlaying, outPlaying_.load(std::memory_order_relaxed) + 1);
            publish(kWaiting, outWaiting_.load(std::memory_order_relaxed) ? 1 : 0);
            const int s = show_.exchange(-1);
            if (s >= 0) publish(kSequence, s + 1);
            std::this_thread::sleep_for(kTick);
        }
    }

    seqbus::BeatCounter beats_;   // review SW-3 (audio thread)
    ssw::Logic logic_;   // audio thread only
    std::atomic<seqbus::Bus*> bus_{nullptr};
    std::atomic<bool> restore_{true}, quit_{false}, outWaiting_{false};
    std::atomic<int> outPlaying_{0}, show_{-1};
    std::thread worker_;

#ifdef SEQSWITCH_TEST
public:
    ssw::Logic& logicForTest() { return logic_; }
    seqbus::Bus* busForTest() { return bus_.load(); }
#endif
};

MPC_PLUGIN_ENTRY(SeqSwitch)
