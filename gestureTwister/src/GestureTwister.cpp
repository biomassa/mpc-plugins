// gestureTwister - a gesture looper for the DJ TechTools Midi Fighter Twister on the MPC (One G2).
// blackdingus, MIT licence.
//
// Flow (no audio: the two outputs stay silent):
//   Twister --ALSA--> input thread (own sequencer port, connected from the Twister's port, as scalaMPE's Direct input)
//     -> time-stamped ring -> control thread (wakes at once on input, else every 10 ms):
//        gt_engine.h (64 knob loopers) -> MPC parameters through paramBridge (live turns at once; loops 100 per s,
//        only changes) and back to the Twister (rings 50 per s while a loop plays, colours on state changes) through
//        an own ALSA output client sending straight to the Twister's port (measured 2026-12-11).
//   The audio thread only publishes the transport (song position, tempo, play) for the quantised loops.
// User decisions: ~/Dropbox/MPC/notes/mpc-plugins/gesturetwister-decisions.md.

#include "mpc_plugin.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../common/alsa_in.h"
#include "../../common/alsa_out.h"
#include "../../common/finger_list.h"
#include "../../common/rel_knob.h"   // Q-Links that step: the clicks of a turn
#include "../../common/param_bridge_api.h"
#include "../../common/pb_lists.h"   // the targets paramBridge allows (API 9, 2026-12-20)
#include "../../common/direct_cv.h"   // CV Out targets after every audio block (user 2026-12-28)
#include "../../common/rt_util.h"
#include "../../common/track_keys.h"   // review PB-15: targets follow their track by name
#include "../../common/insert_targets.h"   // insert effects as targets (user 2026-12-26)
#include "../../common/search_kbd.h"   // the PARAM list search (user 2026-12-16)
#include "gt_engine.h"
#include "gt_params.h"

using namespace gtp;

static const char kUid[] = "BxGt";

class GestureTwister : public mpc::Plugin
{
public:
    static constexpr int kKnobs = gte::kKnobs;
    static constexpr double kTick = 0.010, kRingTick = 0.020, kFindSec = 2.0, kBlinkSec = 0.125, kHoldClear = 1.0;
    static constexpr int kMaxNotify = 12;
    static constexpr int kColRec = 85, kColPlay = 53, kColLearn = 67, kColExit = 0;   // Twister colour values (Classic)
    static int idleColour(int bank) { static const int c[4] = {19, 112, 63, 35}; return c[std::max(0, std::min(3, bank))]; }

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "gestureTwister";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);   // must match plugin.json "uid"
        info.version = 300;   // 0.3.0
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        return info;
    }

    struct Target
    {
        int track = 0, inst = 0, id = 0;
        bool on() const { return track > 0; }
        bool same(const Target& o) const { return track == o.track && inst == o.inst && id == o.id; }
    };
    struct Slot { Target t; std::string line1, line2; };

    GestureTwister() : mpc::Plugin(makeInfo())
    {
        addParams();
        for (float& v : lastSeen_) v = -1.0f;
        for (float& v : lastSent_) v = -1.0f;
        for (int& v : ringSent_) v = -1;
        for (int& v : colSent_) v = -1;
        if (!owner().load()) { GestureTwister* none = nullptr; owner().compare_exchange_strong(none, this); }
    }
    // review GT-12: the threads start here, not in the constructor: the framework sets the host and the effect after the
    // constructor, and early screen reports were dropped (prepare comes after effOpen, before the first block)
    void prepare(double, int) override
    {
        if (started_ || testMode_.load()) return;
        started_ = true;
        in_ = std::thread([this] { inLoop(); });
        ctl_ = std::thread([this] { ctlLoop(); });
        pop_ = std::thread([this] { popLoop(); });   // review GT-6
    }
    ~GestureTwister() override
    {
        quit_.store(true);
        wake();
        { std::lock_guard<std::mutex> l(popM_); }
        popCv_.notify_all();
        if (pop_.joinable()) pop_.join();
        if (ctl_.joinable()) ctl_.join();
        if (in_.joinable()) in_.join();
        GestureTwister* me = this;
        owner().compare_exchange_strong(me, nullptr);
    }

    // ===== parameters (all UI; gt_params.h) =========================================================================
    void addDisp(mpc::Param p) { p.automatable = false; addParam(p); }
    void addParams()
    {
        auto n = [](const char* s, int i) { return std::string(s) + std::to_string(i + 1); };
        addDisp(mpc::floatParam("seen", "Seen", 0, 1, 0, "", 0));
        addDisp(mpc::choiceParam("view", "Bank", {"1", "2", "3", "4"}, 0));
        for (int c = 0; c < kCells; ++c) addDisp(mpc::intParam(n("ccol", c).c_str(), n("Cell Col ", c).c_str(), 0, 5, 2));
        for (int c = 0; c < kCells; ++c) addDisp(mpc::boolParam(n("ctgt", c).c_str(), n("Cell Tgt ", c).c_str(), false));
        for (int c = 0; c < kCells; ++c) addDisp(mpc::floatParam(n("cl1_", c).c_str(), n("Cell Track ", c).c_str(), 0, 1, 0, "", 0));
        for (int c = 0; c < kCells; ++c) addDisp(mpc::floatParam(n("cl2_", c).c_str(), n("Cell Param ", c).c_str(), 0, 1, 0, "", 0));
        for (int c = 0; c < kCells; ++c) addDisp(mpc::floatParam(n("ctop", c).c_str(), n("Cell Top ", c).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::intParam("pick", "Pick", 0, kCells, 0));
        addDisp(mpc::boolParam("learn", "Learn", false));
        addDisp(mpc::floatParam("sttw", "Twister", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("stpb", "paramBridge", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("stlearn", "Learn State", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("clrx", "Clear X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("clry", "Clear Y", 0, 1, 0, "", 4));
        addDisp(mpc::boolParam("clrlit", "Clear Lit", false));
        addDisp(mpc::boolParam("resync", "Resync", false));
        addDisp(mpc::boolParam("asopen", "Panel Open", false));
        addDisp(mpc::floatParam("astitle", "Panel Title", 0, 1, 0, "", 0));
        addDisp(mpc::choiceParam("mode", "Mode", {"FREE", "QUANT"}, 0));
        std::vector<std::string> divs;
        for (int i = 0; i < gte::kDivs; ++i) divs.push_back(gte::divName(i));
        addDisp(mpc::choiceParam("div", "Division", divs, gte::kDivDefault));
        addDisp(mpc::intParam("listopen", "List Open", 0, 1, 0));
        addDisp(mpc::boolParam("clearloop", "Clear Loop", false));
        addDisp(mpc::floatParam("tgt1", "Target Track", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("tgt2", "Target Param", 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("aslearn", "Panel Learn", false));
        addDisp(mpc::boolParam("aspop", "Populate", false));
        for (int r = 0; r < kTrRows; ++r) addDisp(mpc::floatParam(n("trrow", r).c_str(), n("Track Row ", r).c_str(), 0, 1, 0, "", 0));
        for (int r = 0; r < kTrRows; ++r) addDisp(mpc::boolParam(n("trsel", r).c_str(), n("Track Sel ", r).c_str(), false));
        addDisp(mpc::floatParam("trtx", "Track X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("trty", "Track Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("trqs", "Track", 0, 1, 0.5f, "", 2));
        for (int p = 0; p < kBar; ++p)
        {
            addDisp(mpc::floatParam(("trbx" + std::to_string(p)).c_str(), ("TBar X" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam(("trby" + std::to_string(p)).c_str(), ("TBar Y" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
        }
        for (int r = 0; r < kPrRows; ++r) addDisp(mpc::floatParam(n("prrow", r).c_str(), n("Param Row ", r).c_str(), 0, 1, 0, "", 0));
        for (int r = 0; r < kPrRows; ++r) addDisp(mpc::boolParam(n("prsel", r).c_str(), n("Param Sel ", r).c_str(), false));
        addDisp(mpc::floatParam("prtx", "Param X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("prty", "Param Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("prqs", "Param", 0, 1, 0.5f, "", 2));
        for (int p = 0; p < kBar; ++p)
        {
            addDisp(mpc::floatParam(("prbx" + std::to_string(p)).c_str(), ("PBar X" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
            addDisp(mpc::floatParam(("prby" + std::to_string(p)).c_str(), ("PBar Y" + std::to_string(p)).c_str(), 0, 1, 0, "", 4));
        }
        addDisp(mpc::floatParam("prpage", "Param Page", 0, 1, 0.5f, "", 2));
        addDisp(mpc::boolParam("sropen", "Search Open", false));   // the PARAM list search (user 2026-12-16)
        addDisp(mpc::floatParam("kbdx", "Kbd X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("kbdy", "Kbd Y", 0, 1, 0, "", 4));
        addDisp(mpc::intParam("kbdlit", "Kbd Lit", 0, skbd::keyCount(), 0));
        addDisp(mpc::boolParam("kbddig", "Kbd Digits", false));
        addDisp(mpc::floatParam("srtext", "Search Text", 0, 1, 0, "", 0));
        addDisp(mpc::boolParam("srempty", "Search Empty", true));
        addDisp(mpc::boolParam("srnone", "Search No Match", false));
        addDisp(mpc::intParam("astgt", "Pad KG", 0, 133, 128));   // PAD / KG (user 2026-12-16: starts on Prog)
        addDisp(mpc::boolParam("tgton", "Target On", false));
        addDisp(mpc::intParam("aslayer", "Layer", 0, 9, 0));
        addDisp(mpc::boolParam("layeron", "Layer On", false));
        if (numParams() != kNumParams) mpc::log("gestureTwister: parameter count %d != %d", numParams(), kNumParams);
    }

    // ===== audio thread: only the transport ==========================================================================
    void process(mpc::ProcessContext& ctx) override
    {
        const dcv::BlockEnd cvEnd{cv_};
        const mpc::Transport& t = ctx.transport;
        // review GT-17: one consistent snapshot (sequence count odd while written); the control thread reads it again if
        // the count moved
        trSeq_.fetch_add(1, std::memory_order_acq_rel);
        trPlaying_.store(t.playing, std::memory_order_relaxed);
        trPpqValid_.store(t.ppqValid, std::memory_order_relaxed);
        trBpm_.store(t.tempoValid ? t.bpm : 120.0, std::memory_order_relaxed);
        trPpq_.store(t.ppqPos, std::memory_order_relaxed);
        // review GT-17: the block's steady time from the sample count (the call time jitters up to about 10 ms)
        sclock_.update(rt::monoNs(), sampleCount_, ctx.sampleRate > 0 ? ctx.sampleRate : 44100.0);
        trT_.store(sclock_.timeOf(sampleCount_) * 1e-9, std::memory_order_relaxed);
        sampleCount_ += (uint64_t)std::max(0, ctx.numFrames);
        trSeq_.fetch_add(1, std::memory_order_release);
        // the outputs stay silent (the framework cleared them)
    }

    // ===== texts =====================================================================================================
    bool formatValue(int index, float plain, std::string& out) override
    {
        (void)plain;
        std::lock_guard<std::mutex> l(textM_);
        if (index == kSeen) { out = " "; return true; }
        if (index >= kCellLine1 && index < kCellLine1 + kCells) { out = cellLine1_[index - kCellLine1]; return true; }
        if (index >= kCellLine2 && index < kCellLine2 + kCells) { out = cellLine2_[index - kCellLine2]; return true; }
        if (index >= kCellTop && index < kCellTop + kCells) { out = cellTop_[index - kCellTop]; return true; }
        if (index >= kTrRow0 && index < kTrRow0 + kTrRows) { out = trRowText_[index - kTrRow0]; return true; }
        if (index >= kPrRow0 && index < kPrRow0 + kPrRows) { out = prRowText_[index - kPrRow0]; return true; }
        switch (index)
        {
            case kStTwister: out = stTwister_; return true;
            case kStBridge: out = stBridge_; return true;
            case kStLearn: out = stLearn_; return true;
            case kAsTitle: out = titleText_; return true;
            case kTgt1: out = tgt1Text_; return true;
            case kTgt2: out = tgt2Text_; return true;
            case kTrQS: out = trQsText_; return true;
            case kPrQS: case kPrPage: out = prQsText_; return true;
            case kSrText: out = srText_; return true;   // user 2026-12-16 (textM_ is held)
            case kAsTgt: out = tgtText_; return true;
            case kAsLayer: out = layerText_; return true;
            default: return false;
        }
    }

    // ===== state =====================================================================================================
    // Extra state version 1: per knob: mode, division, target (track, inst, id, 2 lines), loop (events as phases, hold
    // time, the press song position). The control thread fills a copy (savedM_) whenever something changes.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        std::lock_guard<std::mutex> l(savedM_);
        out = saved_;
    }
    void loadExtraState(const uint8_t* d, size_t n) override
    {
        Staged s;
        if (!parseState(d, n, s)) return;   // unknown version or broken: keep what we have
        std::lock_guard<std::mutex> l(stageM_);
        staged_ = std::move(s);
        stagedReady_.store(true, std::memory_order_release);
        wake();
    }

    struct StagedKnob { uint8_t mode = gte::kFree; int div = gte::kDivDefault; Slot slot; std::vector<gte::Event> ev; double hold = 0; bool ppqValid = false; double pressPpq = 0, lenBeats = 0; };
    struct Staged { std::array<StagedKnob, gte::kKnobs> k; std::vector<uint8_t> keys; };   // keys: version 3 (review PB-15)
    static void put32(std::vector<uint8_t>& o, int32_t v) { for (int b = 0; b < 4; ++b) o.push_back((uint8_t)(v >> (8 * b))); }
    static void putD(std::vector<uint8_t>& o, double d) { uint64_t v; std::memcpy(&v, &d, 8); for (int b = 0; b < 8; ++b) o.push_back((uint8_t)(v >> (8 * b))); }
    static void putS(std::vector<uint8_t>& o, const std::string& s) { put32(o, (int32_t)s.size()); o.insert(o.end(), s.begin(), s.end()); }
    static bool parseState(const uint8_t* d, size_t n, Staged& s)
    {
        if (n < 1 || d[0] < 1 || d[0] > 3) return false;
        const bool v2 = d[0] >= 2;
        size_t p = 1;
        bool ok = true;
        auto get8 = [&]() -> uint8_t { if (p + 1 > n) { ok = false; return 0; } return d[p++]; };
        auto get32 = [&]() -> int32_t { if (p + 4 > n) { ok = false; return 0; } int32_t v = 0; for (int b = 0; b < 4; ++b) v |= (int32_t)d[p + b] << (8 * b); p += 4; return v; };
        auto getD = [&]() -> double { if (p + 8 > n) { ok = false; return 0; } uint64_t v = 0; for (int b = 0; b < 8; ++b) v |= (uint64_t)d[p + b] << (8 * b); p += 8; double x; std::memcpy(&x, &v, 8); return std::isfinite(x) ? x : 0.0; };
        auto getS = [&]() { const int32_t len = get32(); if (len < 0 || len > 4096 || p + (size_t)len > n) { ok = false; return std::string(); } std::string r((const char*)d + p, (size_t)len); p += (size_t)len; return r; };
        for (int i = 0; i < gte::kKnobs && ok; ++i)
        {
            StagedKnob& k = s.k[(size_t)i];
            k.mode = get8() ? gte::kQuant : gte::kFree;
            k.div = std::max(0, std::min(gte::kDivs - 1, (int)get32()));
            k.slot.t.track = get32(); k.slot.t.inst = get32(); k.slot.t.id = get32();
            k.slot.line1 = getS(); k.slot.line2 = getS();
            const int32_t ne = get32();
            if (ne < 0 || ne > gte::kMaxEvents) { ok = false; break; }
            k.hold = getD();
            k.ppqValid = get8() != 0;
            k.pressPpq = getD();
            if (v2) { const double lb = getD(); k.lenBeats = lb > 0.0 && lb < 1e6 ? lb : 0.0; }
            k.ev.resize((size_t)ne);
            for (int j = 0; j < ne && ok; ++j)
            {
                const double ph = getD();
                k.ev[(size_t)j] = {(float)std::max(0.0, std::min(1.0, ph)), (uint8_t)(get8() & 0x7F)};
            }
        }
        if (ok && d[0] >= 3 && p < n) s.keys.assign(d + p, d + n);   // review PB-15: the track key table
        return ok;
    }

    // ===== control thread (public for the tests) =====================================================================
    static double nowSec() { return rt::monoNs() * 1e-9; }   // review GT-17: the same clock as rt::SampleClock
    void wake() { cv_.post(); }
    gte::Transport transport() const
    {
        gte::Transport t;
        for (int tries = 0; tries < 8; ++tries)   // review GT-17: a block written meanwhile: read again
        {
            const uint32_t s0 = trSeq_.load(std::memory_order_acquire);
            t.playing = trPlaying_.load(std::memory_order_relaxed);
            t.ppqValid = trPpqValid_.load(std::memory_order_relaxed);
            t.bpm = trBpm_.load(std::memory_order_relaxed);
            t.ppq = trPpq_.load(std::memory_order_relaxed);
            t.t = trT_.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (!(s0 & 1u) && trSeq_.load(std::memory_order_relaxed) == s0) break;
        }
        return t;
    }
    // One control step at time now: input, state, panel, LEARN, paramBridge, Twister rings and colours, screen.
    void ctlStep(double now)
    {
        if (!pbTried_) { pbTried_ = true; pb_ = pb_load(); statusDirty_ = true; }
        if (pb_ && !layersReady_) buildLayers();
        if (pb_) keys_.refresh(pb_, now);   // review PB-15: targets follow their tracks (every 0.5 s)
        const bool moved = keys_.gen() != keysGen_;
        if (moved) { keysGen_ = keys_.gen(); for (int i = 0; i < kKnobs; ++i) knobChanged(i); targetTexts(); }
        if (pb_ && (moved || now - fxAt_ >= 0.5)) { fxAt_ = now; fxWatch(); }   // insert effects: gone or back
        if (keys_.listGen() != listGen_) { listGen_ = keys_.listGen(); if (populated_) populateReq_ = true; }   // review PB-15: lists follow (user 2026-12-20)   // review GT-1: All Layers targets of a loaded project need the table (param_name never blocks)
        const gte::Transport tr = transport();
        applyStaged(now, tr);
        // review GT-9 (user 2026-12-19: a second instance does nothing): only the owner plays loops, runs LEARN /
        // POPULATE and talks to the Twister; a takeover sends everything again and updates the status
        const bool own = isOwner();
        if (own != wasOwner_)
        {
            wasOwner_ = own;
            statusDirty_ = true;
            if (own) { resyncAfterLoad_ = true; for (float& v : lastSent_) v = -1.0f; }
        }
        inputPass(now, tr);
        if (now < nextTick_ && own && cv_.on.load()) cvPass(now, tr);
        if (now >= nextTick_)
        {
            nextTick_ = now + kTick;
            bool ch[kKnobs];
            int st0[kKnobs];
            for (int i = 0; i < kKnobs; ++i) st0[i] = (int)eng_.k[(size_t)i].state;
            eng_.tick(now, tr, ch);
            // review GT-3: a recording that the 60 s limit ended is a new loop: the saved state follows
            for (int i = 0; i < kKnobs; ++i) if ((int)eng_.k[(size_t)i].state != st0[i]) stateDirty_ = true;
            // review GT-16: a playing loop's value is not shown in its cell: only a state or top-text change redraws it
            for (int i = 0; i < kKnobs; ++i)
            {
                const gte::Knob& x = eng_.k[(size_t)i];
                const int qc = x.mode == gte::kQuant ? gte::Engine::quantCount(x) : 0;
                if ((int)x.state != st0[i] || qc != shownQc_[i]) { shownQc_[i] = qc; knobChanged(i); }
            }
            (void)ch;
            uiPass(now, tr);
            if (pb_ && own) { learnPass(now); fetchPass(); }
            if (own)
            {
                sendPass(now);
                ringPass(now);
                colourPass(now);
            }
            displayPass();
            notifyPass();
            if (stateDirty_) { stateDirty_ = false; saveSnapshot(); }
        }
    }
    bool isOwner() const { return owner().load() == this; }

private:
    // ---- threads ----
    static std::atomic<GestureTwister*>& owner() { static std::atomic<GestureTwister*> o{nullptr}; return o; }
    std::atomic<bool> quit_{false}, testMode_{false};
    std::thread in_, ctl_;
    bool started_ = false;   // review GT-12 (host thread)
    // the control thread's sleep: input and the panel wake it at once; Direct CV: while a loop plays on a CV Out target
    // (cv_.on), so does every audio block
    dcv::Pacer cv_;
    void ctlLoop()
    {
        while (!quit_.load())
        {
            // with the wakes of the audio blocks the 10 ms tick still comes on time
            cv_.sleepMs(cv_.on.load() ? std::max(1, std::min(10, (int)std::ceil((nextTick_ - nowSec()) * 1000.0))) : 10);
            if (quit_.load()) break;
            if (testMode_.load()) continue;
            if (!isOwner()) { GestureTwister* none = nullptr; owner().compare_exchange_strong(none, this); }   // the first instance left
            ctlStep(nowSec());
        }
        if (!testMode_.load()) exitColours();
        if (pb_ && watching_) pb_->watch_end();
    }

    // ---- the Twister: input thread (own ALSA port connected from the Twister), output (own client, direct sends) ----
    rt::TimedRing inRing_;
    std::atomic<int> twClient_{-1};      // the Twister's sequencer client (input thread), -1 = not found
    std::atomic<bool> twFound_{false};
    double nextOpen_ = 0.0;   // review GT-23 (input thread)
    void inLoop()
    {
        alsa::Input in;
        bool opened = false;
        double lastFind = -1e9;
        while (!quit_.load())
        {
            if (testMode_.load() || !isOwner())
            {
                if (opened) { in.close(); opened = false; twClient_.store(-1); }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            if (!opened && nowSec() >= nextOpen_) { opened = in.open("gestureTwister In", "Twister In"); if (!opened) nextOpen_ = nowSec() + 2.0; }   // review GT-23: every 2 s
            const double now = nowSec();
            if (opened && now - lastFind >= kFindSec)
            {
                lastFind = now;
                // re-find by name every time: the client number can change after a replug
                const int client = alsa::Output::findClient("Midi Fighter Twister");
                if (client < 0) { if (in.connectedClient() >= 0) in.disconnect(); }
                else if (client != in.connectedClient()) { if (in.connectFrom(client, 0) < 0) in.disconnect(); }
                twClient_.store(in.connectedClient());
                twFound_.store(in.connectedClient() >= 0);
            }
            uint8_t m[3];
            bool got = false;
            while (opened && in.read(m)) { inRing_.push(m[0], m[1], m[2], (int64_t)(nowSec() * 1e9)); got = true; }
            if (got) wake();
            if (opened) in.wait(20); else std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        in.close();
    }
    alsa::Output out_;
    bool outTried_ = false;
    int outClient_ = -1;
    // a Twister message (ch 1 CC): the ring (turn CC) or the colour (press CC)
    // review GT-13: true when the message was taken (a failed send is sent again by the next pass)
    bool twSend(int cc, int value)
    {
        if (cc < 0 || cc > 127) return false;
        value = std::max(0, std::min(127, value));
        if (testMode_.load()) { if (testSendFail_ == 1) return false; testOut_.push_back({cc, value}); return true; }
        if (outClient_ < 0) return false;
        const uint8_t m[3] = {0xB0, (uint8_t)cc, (uint8_t)value};
        return out_.sendTo(m, outClient_, 0);
    }
    bool twFlush() { return testMode_.load() ? testSendFail_ != 2 : (outClient_ >= 0 && out_.flush()); }

    // ---- engine and knob state (control thread only) ----
    gte::Engine eng_;
    std::array<Slot, gte::kKnobs> slots_;
    float lastSent_[kKnobs];   // the last value written to the target (0..1), -1 = none
    double lastSendT_ = 0, lastRingT_ = 0;
    int ringSent_[kKnobs], colSent_[kKnobs];
    bool knobDirty_[kKnobs] = {};
    int shownQc_[kKnobs] = {};   // review GT-16
    tkey::Table keys_;           // review PB-15: target track keys (control thread; trackOf from any thread)
    uint32_t keysGen_ = 0, listGen_ = 0;
    bool wasOwner_ = false;      // review GT-9
    int lastBankMsg_ = -1;
    bool stateDirty_ = false;
    double nextTick_ = 0;
    const PbApi* pb_ = nullptr;
    bool pbTried_ = false;

    void knobChanged(int i) { knobDirty_[i] = true; }
    void writeTarget(int i, float v01)
    {
        const Target& t = slots_[(size_t)i].t;
        if (!pb_ || !t.on()) return;
        const int tr = keys_.trackOf(t.track);   // review PB-15: today's number of the target's track
        if (!tr) return;                         // its track is gone: nothing is sent (user 2026-12-19)
        if (fxGone_[(size_t)i]) return;          // its insert has another effect: the same (user 2026-12-26)
        if (v01 == lastSent_[i]) return;   // only changes
        if (pbl::isCvOut(t.inst, t.id) && dcv::tooSmall(v01, lastSent_[i])) return;   // 1 mV
        // user 2026-12-16: All Layers writes the 8 layers. Review GT-5: sent only when every write was queued (a full queue
        // or no layer table: the value goes out again next time)
        bool ok;
        if (t.id & kAllLayers) { ok = true; bool any = false; for (int n = 1; n <= 8; ++n) if (const int lid = layerId(t.id, n)) { any = true; ok = pb_->set(tr, t.inst, lid, v01) == 1 && ok; } ok = ok && any; }
        else ok = pb_->set(tr, fx_.pb(t.inst), t.id, v01) == 1;
        if (ok) lastSent_[i] = v01;
    }

    // ---- insert effects as targets (user 2026-12-26; common/insert_targets.h) ----
    fxt::Table fx_;                       // the codes in Target::inst (control thread)
    std::array<bool, kKnobs> fxGone_{};   // the target's effect is not in its insert now: nothing is sent, "? <effect>"
    double fxAt_ = -1.0;
    void fxWatch()
    {
        for (int i = 0; i < kKnobs; ++i)
        {
            const Target& t = slots_[(size_t)i].t;
            const bool gone = t.on() && fxt::isCode(t.inst) && !keys_.gone(t.track) && !fxt::present(pb_, fx_, keys_.trackOf(t.track), t.inst);
            if (gone == fxGone_[(size_t)i]) continue;
            fxGone_[(size_t)i] = gone;
            lastSent_[i] = -1.0f;   // back: the next value goes out also when it did not change
            knobChanged(i);
            if (i == asKnob_) targetTexts();
            if (!gone) resync(i);   // the ring shows its value again
        }
    }
    const fxt::TrackInserts& insOf(int track) const { static const fxt::TrackInserts none; return track >= 1 && track <= 64 ? trFx_[(size_t)track - 1] : none; }
    std::string typeOf(int track) const { return track >= 1 && track <= 64 ? trackType_[track - 1] : std::string(); }
    // paramBridge's inst -> the stored one (an insert effect: its code; -1: none free)
    int storeInst(int pbInst, int track) { return PB_INST_IS_INSERT(pbInst) ? fx_.codeFor(pbInst, insOf(track).ins[PB_INSERT_OF(pbInst) - 1].name.c_str()) : pbInst; }

    void inputPass(double now, const gte::Transport& tr)
    {
        uint8_t m[3];
        int64_t tNs = 0;
        while (inRing_.pop(m, tNs))
        {
            const double t = std::min(now, tNs * 1e-9);
            const gte::Msg msg = gte::decode(m[0], m[1], m[2]);
            if (msg.kind == gte::Kind::None) continue;
            // the view follows the Twister: a bank message, or any knob message (its CC tells the bank)
            const int bank = msg.kind == gte::Kind::Bank ? msg.knob : msg.knob / gte::kPerBank;
            if (bank != getInt(kView)) echo(kView, (float)bank);
            if (msg.kind == gte::Kind::Bank) { lastBankMsg_ = bank; continue; }
            if (getBool(kLearn)) { if (msg.kind == gte::Kind::Turn) learnPick(msg.knob, now); continue; }   // LEARN: picks only
            const gte::State before = eng_.k[(size_t)msg.knob].state;
            const int k = eng_.input(msg, t, tr);
            if (k < 0) continue;
            knobChanged(k);
            const gte::Knob& x = eng_.k[(size_t)k];
            if (x.state != before) stateDirty_ = true;
            if (msg.kind == gte::Kind::Turn) writeTarget(k, x.value / 127.0f);   // live turns (and turns while recording) at once
        }
    }

    // loops: 100 per s, only changes (decision 2026-12-11)
    void sendPass(double now)
    {
        if (now - lastSendT_ < kTick - 1e-4) return;
        lastSendT_ = now;
        for (int i = 0; i < kKnobs; ++i)
            if (eng_.k[(size_t)i].state == gte::kPlay) writeTarget(i, eng_.k[(size_t)i].value / 127.0f);
        bool cv = false;
        for (int i = 0; i < kKnobs; ++i) cv |= cvLoop(i);
        cv_.on.store(cv, std::memory_order_release);
    }
    // Direct CV (user 2026-12-28): the loops on CV Out targets, after every audio block between two ticks
    bool cvLoop(int i) const { const Target& t = slots_[(size_t)i].t; return eng_.k[(size_t)i].state == gte::kPlay && t.on() && pbl::isCvOut(t.inst, t.id); }
    void cvPass(double now, const gte::Transport& tr)
    {
        for (int i = 0; i < kKnobs; ++i)
            if (cvLoop(i)) { eng_.play(i, now, tr); writeTarget(i, eng_.k[(size_t)i].value / 127.0f); }
    }
    // rings follow playing loops 50 per s, only changes
    void ringPass(double now)
    {
        if (now - lastRingT_ < kRingTick - 1e-4) return;
        lastRingT_ = now;
        bool any = false;
        for (int i = 0; i < kKnobs; ++i)
        {
            const gte::Knob& x = eng_.k[(size_t)i];
            if (x.state != gte::kPlay) continue;
            const int v = (int)std::lround(x.value);
            if (v == ringSent_[i]) continue;
            if (!twSend(gte::turnCC(i), v)) continue;   // review GT-13
            ringSent_[i] = v;
            any = true;
        }
        if (any && !twFlush()) for (int& r : ringSent_) r = -1;   // review GT-13: not out: all again
    }
    int stateColour(int i) const
    {
        const gte::Knob& x = eng_.k[(size_t)i];
        return x.state == gte::kRec ? kColRec : (x.state == gte::kPlay ? kColPlay : idleColour(i / gte::kPerBank));
    }
    // colours on state changes; the LEARN knob blinks amber / its state colour 4 per s
    void colourPass(double now)
    {
        bool any = false;
        for (int i = 0; i < kKnobs; ++i)
        {
            if (gte::pressCC(i) < 0) continue;   // knob 64 has no press CC: no colour
            int c = stateColour(i);
            if (getBool(kLearn) && i == learnKnob_ && ((int)((now - learnPickT_) / kBlinkSec) % 2 == 0)) c = kColLearn;
            if (c == colSent_[i]) continue;
            if (!twSend(gte::pressCC(i), c)) continue;   // review GT-13
            colSent_[i] = c;
            any = true;
        }
        if (any && !twFlush()) for (int& c : colSent_) c = -1;   // review GT-13: not out: all again
    }
    void exitColours()
    {
        if (!isOwner() || (!testMode_.load() && outClient_ < 0)) return;
        for (int i = 0; i < kKnobs; ++i) if (gte::pressCC(i) >= 0) twSend(gte::pressCC(i), kColExit);
        twFlush();
    }
    // the rings show the targets' values (load, assign, reconnect, RESYNC RINGS); colours are sent again
    void resync(int only = -1)
    {
        for (int i = 0; i < kKnobs; ++i)
        {
            if (only >= 0 && i != only) continue;
            gte::Knob& x = eng_.k[(size_t)i];
            const Target& t = slots_[(size_t)i].t;
            if (x.state == gte::kLive && t.on() && pb_)
            {
                float v = 0;
                const int gid = t.id & kAllLayers ? layerId(t.id, 1) : t.id;   // review GT-1: the real id of layer 1
                if (gid > 0 && keys_.trackOf(t.track) && pb_->get(keys_.trackOf(t.track), fx_.pb(t.inst), gid, &v) == 0)
                {
                    x.value = std::max(0.0f, std::min(127.0f, v * 127.0f));
                    lastSent_[i] = -1.0f;
                    twSend(gte::turnCC(i), (int)std::lround(x.value));
                }
                else if (gid > 0) resyncRetry_ = true;   // review GT-15: tried again in 1 s
            }
            else if (x.state == gte::kPlay) ringSent_[i] = -1;   // the next ring pass sends it
            colSent_[i] = -1;
            knobChanged(i);
        }
        twFlush();
    }

    // ---- staged state (a loaded project) ----
    std::mutex stageM_;
    Staged staged_;
    std::atomic<bool> stagedReady_{false};
    bool resyncAfterLoad_ = false;
    bool resyncRetry_ = false;   // review GT-15
    double resyncAt_ = 0.0;
    int resyncTries_ = 0;
    void applyStaged(double now, const gte::Transport& tr)
    {
        if (!stagedReady_.exchange(false, std::memory_order_acquire)) return;
        Staged s;
        { std::lock_guard<std::mutex> l(stageM_); s = staged_; }
        { size_t kp = 0; if (s.keys.empty() || !keys_.load(s.keys.data(), s.keys.size(), kp)) keys_.clear(); if (s.keys.empty() || !fx_.load(s.keys.data(), s.keys.size(), kp)) fx_.clear(); fxGone_.fill(false); fxAt_ = -1.0; }   // review PB-15
        for (int i = 0; i < kKnobs; ++i)
        {
            const StagedKnob& k = s.k[(size_t)i];
            gte::Knob& x = eng_.k[(size_t)i];
            x.mode = k.mode == gte::kQuant ? gte::kQuant : gte::kFree;
            x.div = k.div;
            slots_[(size_t)i] = k.slot;
            if (!k.slot.t.on()) slots_[(size_t)i] = Slot();
            eng_.restore(i, k.ev.data(), (int)k.ev.size(), k.hold, k.ppqValid, k.pressPpq, now, tr, k.lenBeats);
            lastSent_[i] = -1.0f;
            ringSent_[i] = -1;
            colSent_[i] = -1;
            knobChanged(i);
        }
        resyncAfterLoad_ = true;
        resyncTries_ = 0;
        listK_[0].seed(getNormalised(kTrQS)); listK_[1].seed(getNormalised(kPrQS)); listK_[2].seed(getNormalised(kPrPage));   // loaded knob values are no turn
        // review GT-10: momentary UI states saved with the project start off (LEARN, panels, lists, POPULATE, CLEAR)
        for (int p : {(int)kLearn, (int)kAsOpen, (int)kAsLearn, (int)kListOpen, (int)kAsPop}) if (getNormalised(p) != 0.0f) echo(p, 0.0f);
        echoNorm(kClearTX, 0.0f); echoNorm(kClearTY, 0.0f);
        learnKnob_ = -1;
        learnText();
        searchInit();   // user 2026-12-16
        if (getBool(kAsOpen)) panelShow();
        saveSnapshot();
    }
    std::mutex savedM_;
    std::vector<uint8_t> saved_ = defaultState();
    static std::vector<uint8_t> defaultState()
    {
        std::vector<uint8_t> o;
        o.push_back(1);
        for (int i = 0; i < gte::kKnobs; ++i)
        {
            o.push_back(0); put32(o, gte::kDivDefault); put32(o, 0); put32(o, 0); put32(o, 0); putS(o, ""); putS(o, "");
            put32(o, 0); putD(o, 0.0); o.push_back(0); putD(o, 0.0);
        }
        return o;
    }
    void saveSnapshot()
    {
        std::vector<uint8_t> o;
        o.reserve(4096);
        o.push_back(3);   // review GT-4: version 2 adds a QUANT loop's length in beats; review PB-15: 3 adds the track keys
        for (int i = 0; i < kKnobs; ++i)
        {
            const gte::Knob& x = eng_.k[(size_t)i];
            const Slot& s = slots_[(size_t)i];
            o.push_back(x.mode == gte::kQuant ? 1 : 0);
            put32(o, x.div);
            put32(o, s.t.track); put32(o, s.t.inst); put32(o, s.t.id);
            putS(o, s.line1); putS(o, s.line2);
            const int ne = x.state == gte::kPlay ? x.n : 0;   // a recording in progress is not saved
            put32(o, ne);
            putD(o, ne ? x.holdSec : 0.0);
            o.push_back(ne && x.pressPpqValid ? 1 : 0);
            putD(o, ne ? x.pressPpq : 0.0);
            putD(o, ne && x.mode == gte::kQuant ? x.lenBeats : 0.0);
            for (int j = 0; j < ne; ++j) { putD(o, x.ev[(size_t)j].pos); o.push_back(x.ev[(size_t)j].v); }
        }
        keys_.save(o);   // review PB-15: the targets' track names
        fx_.save(o);
        std::lock_guard<std::mutex> l(savedM_);
        saved_.swap(o);
    }

    // ---- screen reports (as driftMod: only changes, at most kMaxNotify per tick, round robin) ----
    float lastSeen_[kNumParams];
    std::atomic<bool> notify_[kNumParams] = {};
    int notifyCursor_ = 0;
    void echo(int i, float plain)
    {
        const float n = param(i).toNormalised(plain);
        if (getNormalised(i) != n) setNormalised(i, n);
        lastSeen_[i] = getNormalised(i);
        notify_[i].store(true, std::memory_order_release);
    }
    void echoNorm(int i, float n)
    {
        if (getNormalised(i) != n) setNormalised(i, n);
        lastSeen_[i] = getNormalised(i);
        notify_[i].store(true, std::memory_order_release);
    }
    void setDisp(int i, float plain) { if (getInt(i) == (int)std::lround(plain) && lastSeen_[i] == getNormalised(i)) return; echo(i, plain); }
    void setDispN(int i, float n) { if (getNormalised(i) == n && lastSeen_[i] == n) return; echoNorm(i, n); }
    bool changed(int i) { const float v = getNormalised(i); if (v == lastSeen_[i]) return false; lastSeen_[i] = v; return true; }
    void textNotify(int i) { notify_[i].store(true, std::memory_order_release); }
    void notifyPass()
    {
        int sent = 0, i = notifyCursor_ % kNumParams;
        for (int k = 0; k < kNumParams && sent < kMaxNotify; ++k, i = (i + 1) % kNumParams)
            if (notify_[i].load(std::memory_order_relaxed) && notify_[i].exchange(false, std::memory_order_acquire)) { if (!testMode_.load()) notifyHostParameterChanged(i); ++sent; }   // read first
        notifyCursor_ = i;
    }
    mutable std::mutex textM_;
    std::string cellLine1_[kCells], cellLine2_[kCells], cellTop_[kCells];
    std::string stTwister_ = "not found", stBridge_ = "not loaded", stLearn_ = "off", titleText_, tgt1Text_, tgt2Text_;
    std::string trRowText_[kTrRows], prRowText_[kPrRows], trQsText_, prQsText_;
    std::string srText_, tgtText_ = "Prog", layerText_ = "Pad";   // user 2026-12-16
    bool statusDirty_ = true;
    void setText(std::string& s, const std::string& v, int idx)
    {
        bool ch;
        { std::lock_guard<std::mutex> l(textM_); ch = s != v; if (ch) s = v; }
        if (ch) textNotify(idx);
    }

    // ===== UI pass ===================================================================================================
    int shownView_ = -1;
    double clearDownT_ = -1;
    bool clearDone_ = false;
    float clrX_ = 0, clrY_ = 0;
    bool wasFound_ = false;
    void uiPass(double now, const gte::Transport& tr)
    {
        // the Twister came (back): open the output, send all rings and colours (decision 2026-12-11)
        const bool found = testMode_.load() ? testFound_ : twFound_.load();
        if (!testMode_.load())
        {
            if (!outTried_ && isOwner()) { outTried_ = true; out_.open("gestureTwister", "Twister Out"); }   // review GT-9
            outClient_ = found ? twClient_.load() : -1;
        }
        if (found && (!wasFound_ || resyncAfterLoad_)) { resyncAfterLoad_ = false; resyncRetry_ = false; resync(); if (resyncRetry_) resyncAt_ = now + 1.0; }
        else if (found && resyncRetry_ && now >= resyncAt_ && resyncTries_ < 10)   // review GT-15: up to 10 tries, 1 s apart
        {
            ++resyncTries_;
            resyncRetry_ = false;
            resync();
            if (resyncRetry_) resyncAt_ = now + 1.0;
        }
        if (found != wasFound_) { wasFound_ = found; statusDirty_ = true; }
        if (statusDirty_)
        {
            statusDirty_ = false;
            setText(stTwister_, !isOwner() ? "in use by another instance" : (found ? "connected" : "not found"), kStTwister);
            setText(stBridge_, pb_ ? "loaded" : "not loaded", kStBridge);
        }
        if (getInt(kView) != shownView_) { shownView_ = getInt(kView); for (int i = 0; i < kKnobs; ++i) knobDirty_[i] = true; lastSeen_[kView] = getNormalised(kView); }
        // a tap on a cell opens the panel for that knob
        if (changed(kPick) && getInt(kPick) > 0)
        {
            const int c = getInt(kPick) - 1;
            echo(kPick, 0);
            openPanel(getInt(kView) * kCells + c);
        }
        // SETUP
        if (changed(kLearn))
        {
            learnKnob_ = -1;
            if (pb_ && watching_) { pb_->watch_end(); watching_ = false; }
            if (getBool(kLearn) && getBool(kAsLearn)) echo(kAsLearn, 0);
            learnText();
            for (int& c : colSent_) c = -1;
        }
        if (changed(kResync) && getBool(kResync)) { echo(kResync, 0); resync(); }
        clearHold(now);
        knobDt_ = knobAt_ < 0.0 ? 0.0f : (float)std::max(0.0, std::min(0.1, now - knobAt_)); knobAt_ = now;
        if (getBool(kAsOpen)) panelPass(now, tr);
        else ignorePanelKnobs();
        if (changed(kAsOpen) && !getBool(kAsOpen)) { if (getBool(kAsLearn)) echo(kAsLearn, 0); if (getInt(kListOpen)) echo(kListOpen, 0); searchReset(); }   // user 2026-12-16: closing forgets the search
    }
    // CLEAR ALL LOOPS: a touch pad (finger down / up measured with ResetOnGestureEnd); 1 s held clears; lit while held
    void clearHold(double now)
    {
        const float x = getNormalised(kClearTX), y = getNormalised(kClearTY);
        if (x != clrX_ || y != clrY_)
        {
            clrX_ = x; clrY_ = y;
            const bool both = x != 0.0f && y != 0.0f, rest = x == 0.0f && y == 0.0f;
            if (clearDownT_ < 0 && both) { clearDownT_ = now; clearDone_ = false; setDisp(kClearLit, 1); }
            else if (clearDownT_ >= 0 && !both) { (void)rest; clearDownT_ = -1; setDisp(kClearLit, 0); }   // one axis back to 0 = the lift
        }
        if (clearDownT_ >= 0 && !clearDone_ && now - clearDownT_ >= kHoldClear)
        {
            clearDone_ = true;
            eng_.eraseAll();
            for (int i = 0; i < kKnobs; ++i) knobChanged(i);
            stateDirty_ = true;
        }
    }

    // ===== SETUP LEARN: a turn picks the Twister knob, then an MPC parameter move assigns it; stays armed ===========
    int learnKnob_ = -1;
    double learnPickT_ = 0;
    bool watching_ = false;
    double armedAt_ = 0;
    std::vector<std::array<int, 3>> learnIgnore_;
    void learnPick(int knob, double now)
    {
        if (knob == learnKnob_) return;
        if (learnKnob_ >= 0) colSent_[learnKnob_] = -1;
        learnKnob_ = knob;
        learnPickT_ = now;
        armedAt_ = now;
        learnIgnore_.clear();
        if (pb_ && watching_) { pb_->watch_end(); watching_ = false; }
        learnText();
    }
    void learnText()
    {
        std::string s = "off";
        if (getBool(kLearn)) s = learnKnob_ < 0 ? "turn a Twister knob" : "move an MPC parameter";
        setText(stLearn_, s, kStLearn);
    }
    // the paramBridge watch (every 50 ms), for the SETUP LEARN knob or the panel's knob (panel LEARN, one-shot)
    int learnTick_ = 0;
    void learnPass(double now)
    {
        const bool setup = getBool(kLearn) && learnKnob_ >= 0;
        const bool panel = getBool(kAsOpen) && getBool(kAsLearn);
        if (!setup && !panel) { if (watching_) { pb_->watch_end(); watching_ = false; } return; }
        if (++learnTick_ % 5 != 0) return;
        if (!watching_) { if (pb_->watch_begin() >= 0) watching_ = true; return; }
        int tr = 0, in = 0, pid = 0;
        float val = 0;
        const int rc = pb_->watch_poll(&tr, &in, &pid, &val);
        if (rc == -1) { pb_->watch_begin(); return; }
        if (rc != 1) return;
        char ty[16] = {0}, pn[64] = {0};
        if (tr > 64) return;   // past the TRACK list
        if (pb_->track_info(tr, ty, sizeof ty, pn, sizeof pn) != 0 && fxt::api(pb_)) pb_->track_any(tr, ty, sizeof ty, pn, sizeof pn, nullptr);   // a return ...
        if (in == PB_INST_PLUG && std::strcmp(pn, "gestureTwister") == 0) return;   // our own parameters
        const bool isFx = PB_INST_IS_INSERT(in);
        // changes in the first 0.3 s after arming are noise and stay ignored (as the seqs and driftMod)
        const std::array<int, 3> key = {tr, in, pid};
        if (now - armedAt_ < 0.3) { learnIgnore_.push_back(key); return; }
        for (int i = 0; i < kKnobs; ++i)   // review GT-11: a target of one of our playing loops moves by itself
        {
            const Target& t = slots_[(size_t)i].t;
            if (eng_.k[(size_t)i].state != gte::kPlay || !t.on() || keys_.trackOf(t.track) != tr || fx_.pb(t.inst) != in) continue;
            if (t.id == pid) return;
            if (t.id & kAllLayers) for (int n = 1; n <= 8; ++n) if (layerId(t.id, n) == pid) return;   // All Layers writes these
        }
        for (auto& k : learnIgnore_) if (k == key) return;
        char nm[64] = {0};
        if (in == PB_INST_PLUG) pb_->plug_param_name(tr, pid - PB_PLUG_ID_BASE, nm, sizeof nm);
        else if (isFx) pb_->insert_param_name(tr, PB_INSERT_OF(in), pid - PB_PLUG_ID_BASE, nm, sizeof nm);
        else if (pb_->version >= 3) pb_->param_name(pid, nm, sizeof nm, nullptr, nullptr);
        std::string name = nm[0] ? std::string(nm) : (in == PB_INST_PLUG || isFx ? "Param " + std::to_string(pid - PB_PLUG_ID_BASE) : "id " + std::to_string(pid));
        int ln = 0, lpos = 0;
        if (in != PB_INST_PLUG && !isFx && std::sscanf(name.c_str(), "Layer %d %n", &ln, &lpos) == 1 && lpos > 0) name = layerName(pid, name.substr((size_t)lpos));   // "L2 Level" (user 2026-12-16)
        if (tr >= 1 && tr <= 64) { trackType_[tr - 1] = ty; trackName_[tr - 1] = pn[0] ? pn : ty; }   // review PB-15: also a stale entry (tracks renumbered since POPULATE)
        if (isFx)
        {
            fxt::fetch(pb_, tr, trFx_[(size_t)tr - 1]);   // also an effect loaded after POPULATE
            in = storeInst(in, tr);
            if (in < 0) return;
            if (populated_ && fxt::rowOf(trList_, tr) < 0) populateReq_ = true;   // a return ... that had no effect
        }
        const int knob = panel ? asKnob_ : learnKnob_;
        assign(knob, {keys_.keyOf(pb_, tr), in, pid}, trackLine(tr, in), name);   // review PB-15: a key for the track
        pb_->watch_end(); watching_ = false;
        if (panel) { echo(kAsLearn, 0); brTrack_ = tr; trShown_ = 0; targetFromSlot(); prShowSlot_ = true; listsDirty_ = true; }
        else { colSent_[learnKnob_] = -1; learnKnob_ = -1; learnText(); }   // stays armed for the next knob
    }

    // ===== panel =====================================================================================================
    int asKnob_ = 0, brTrack_ = 1;
    int trackCount_ = 0;
    int trShown_ = 0;   // the track last brought into view (0: bring it at the next redraw)
    bool populated_ = false, populateReq_ = false, listsDirty_ = true, prShowSlot_ = false;
    std::string trackType_[64], trackName_[64];
    std::vector<std::string> plugNames_[64];
    std::vector<uint8_t> plugAuto_[64];   // per name: 1 = automatable (API 4; user 2026-12-11: only these are listed)
    bool plugNoNames_[64] = {};
    std::array<fxt::TrackInserts, 64> trFx_;   // the insert effects per track (POPULATE)
    std::vector<int> trList_;                  // the TRACK rows: track numbers (then the returns ... with an effect)
    int tgtPrev_ = 128;                        // the last PAD / KG step (the direction of a turn)
    flist::List trL_, prL_;
    struct PrEntry { int inst = -1, id = -1; std::string name; };
    std::vector<PrEntry> prEntries_;
    void openPanel(int knob)
    {
        asKnob_ = std::max(0, std::min(kKnobs - 1, knob));
        if (slots_[(size_t)asKnob_].t.on() && keys_.trackOf(slots_[(size_t)asKnob_].t.track)) brTrack_ = keys_.trackOf(slots_[(size_t)asKnob_].t.track);
        if (getBool(kAsLearn)) echo(kAsLearn, 0);
        echo(kAsOpen, 1);
        searchReset();   // user 2026-12-16: a panel opens with an empty search
        targetFromSlot();
        panelShow();
        listsDirty_ = true;
        prShowSlot_ = true;
        trShown_ = 0;
    }
    void panelShow()
    {
        setText(titleText_, "KNOB " + std::to_string(asKnob_ % kCells + 1) + "  BANK " + std::to_string(asKnob_ / kCells + 1), kAsTitle);
        echo(kMode, eng_.k[(size_t)asKnob_].mode == gte::kQuant ? 1.0f : 0.0f);
        echo(kDiv, (float)eng_.k[(size_t)asKnob_].div);
        targetTexts();
    }
    // review PB-15: the track line with today's number ("3 percSeq"), or "? <track name>" when the track is gone
    std::string line1Of(const Slot& s) const
    {
        if (!s.t.on()) return std::string();
        if (keys_.gone(s.t.track)) return tkey::goneLine(keys_, s.t.track);
        if (fxt::isCode(s.t.inst) && fxGone_[(size_t)(&s - slots_.data())]) return fxt::goneLine(fx_, s.t.inst);
        return fxt::renumber(s.line1, keys_.trackOf(s.t.track));
    }
    void targetTexts()
    {
        const Slot& s = slots_[(size_t)asKnob_];
        setText(tgt1Text_, line1Of(s), kTgt1);
        setText(tgt2Text_, s.t.on() ? s.line2 : "no target", kTgt2);
    }
    // the list Q-Links (common/rel_knob.h): 0 TRACK row, 1 PARAM row, 2 PARAM page; returns the clicks
    relk::Knob listK_[3];
    float knobDt_ = 0.0f;       // seconds since the last pass
    double knobAt_ = -1.0;
    int listKnob(int k)
    {
        static const int idx[3] = {kTrQS, kPrQS, kPrPage};
        float d; bool centre;
        const int n = listK_[k].turn(getNormalised(idx[k]), knobDt_, &d, &centre);
        if (centre) echoNorm(idx[k], 0.5f);
        return n;
    }
    // the panel Q-Links act only while the panel is open: a turn while it is closed is put back
    void ignorePanelKnobs()
    {
        if (changed(kMode)) echo(kMode, eng_.k[(size_t)asKnob_].mode == gte::kQuant ? 1.0f : 0.0f);
        if (changed(kDiv)) echo(kDiv, (float)eng_.k[(size_t)asKnob_].div);
        for (int k = 0; k < 3; ++k) listKnob(k);   // counted and dropped
        if (changed(kClearLoop) && getBool(kClearLoop)) echo(kClearLoop, 0);
        if (changed(kAsPop) && getBool(kAsPop)) echo(kAsPop, 0);
        for (int i : {(int)kAsTgt, (int)kAsLayer})   // PAD / KG and LAYER (user 2026-12-16): Q-Links too, only while open
            if (lastSeen_[i] < 0.0f) lastSeen_[i] = getNormalised(i);   // review GT-2: not seen yet (the first tick): keep the value
            else if (getNormalised(i) != lastSeen_[i]) echoNorm(i, lastSeen_[i]);
    }
    void panelPass(double now, const gte::Transport& tr)
    {
        if (changed(kMode)) { eng_.setMode(asKnob_, getInt(kMode) ? gte::kQuant : gte::kFree, now, tr); knobChanged(asKnob_); stateDirty_ = true; }
        if (changed(kDiv))
        {
            eng_.setDiv(asKnob_, getInt(kDiv), now, tr);
            knobChanged(asKnob_);
            stateDirty_ = true;
            if (getInt(kListOpen)) echo(kListOpen, 0);   // a pick in the DIVISION list closes it
        }
        if (changed(kClearLoop) && getBool(kClearLoop)) { echo(kClearLoop, 0); eng_.erase(asKnob_); knobChanged(asKnob_); stateDirty_ = true; }
        bool scroll = false;
        const int tp = trL_.touch(getNormalised(kTrTX), getNormalised(kTrTY), &scroll);
        if (scroll) listsDirty_ = true;
        if (tp >= 0 && tp < trackCount_) { brTrack_ = trList_[(size_t)tp]; targetFromSlot(); listsDirty_ = true; prShowSlot_ = true; }
        searchPass();   // user 2026-12-16
        if (changed(kAsTgt))
        {
            const int k0 = getInt(kAsTgt), k = fxt::snapKnob(k0, tgtPrev_, padType(brTrack_), insOf(brTrack_));   // empty inserts are skipped
            if (k != k0) echo(kAsTgt, (float)k);
            tgtPrev_ = k;
            listsDirty_ = true; prShowSlot_ = true; tgtShow();
        }
        if (changed(kAsLayer)) layerEdit();
        const int pp = prL_.touch(getNormalised(kPrTX), getNormalised(kPrTY), &scroll);
        if (scroll) listsDirty_ = true;
        if (pp >= 0) pickParam(pp);
        if (const int n = listKnob(0)) { trL_.step(n); listsDirty_ = true; }
        if (const int n = listKnob(1)) { prL_.step(n); listsDirty_ = true; }
        if (const int n = listKnob(2)) { prL_.step(n * kPrRows); listsDirty_ = true; }   // one page (kPrRows rows) per click
        if (changed(kAsLearn))
        {
            if (getBool(kAsLearn) && !pb_) echo(kAsLearn, 0);
            armedAt_ = now;
            learnIgnore_.clear();
            if (getBool(kAsLearn) && getBool(kLearn)) { echo(kLearn, 0); learnKnob_ = -1; learnText(); }
            if (watching_) { pb_->watch_end(); watching_ = false; }
        }
        if (changed(kAsPop) && getBool(kAsPop)) { if (pb_) populateReq_ = true; else echo(kAsPop, 0); }   // lit until the fetch is done
    }
    // a PARAM row: 0 = [none] (clears the target), else entry r - 1
    void pickParam(int r)
    {
        if (r == 0) { assign(asKnob_, Target(), "", ""); listsDirty_ = true; return; }
        if (r - 1 >= (int)prEntries_.size()) return;
        const PrEntry e = prEntries_[(size_t)r - 1];
        if (e.id < 0) return;   // a hint row
        const int in = storeInst(e.inst, brTrack_);
        if (in < 0) return;
        assign(asKnob_, {keys_.keyOf(pb_, brTrack_), in, e.id}, trackLine(brTrack_, in), layerName(e.id, e.name));   // "L2 Level" (user 2026-12-16)
        listsDirty_ = true;
    }
    std::string trackLine(int track, int inst) const
    {
        const std::string ty = typeOf(track);
        std::string s = fxt::rowText(track, ty, track >= 1 && track <= 64 ? trackName_[track - 1] : std::string());
        if (fxt::isCode(inst)) return s + ": " + insOf(track).label(std::max(1, fx_.insertOf(inst)));   // "1 drum: vastFX" (user 2026-12-26)
        if (inst == PB_INST_PROG && ty != "cv") s += " Prog";
        else if (inst >= 0 && inst < 128 && ty == "keygroup") s += " KG " + std::to_string(inst + 1);
        else if (inst >= 0 && inst < 128) { char b[8]; std::snprintf(b, sizeof b, " %c%02d", 'A' + inst / 16, inst % 16 + 1); s += b; }
        return s;
    }
    void assign(int knob, const Target& t, const std::string& l1, const std::string& l2)
    {
        Slot& s = slots_[(size_t)knob];
        s.t = t; s.line1 = t.on() ? l1 : ""; s.line2 = t.on() ? l2 : "";
        fxGone_[(size_t)knob] = false;   // picked or learned: it is there
        lastSent_[knob] = -1.0f;
        knobChanged(knob);
        stateDirty_ = true;
        if (knob == asKnob_) targetTexts();
        if (t.on()) resync(knob);   // the ring shows the new target's value (decision 2026-12-11)
    }
    // review GT-6: POPULATE's lookups (up to 2 x 3903 paramBridge calls for a driftLoop track) run on a worker thread;
    // the control thread keeps playing loops and takes the result when it is ready (tests: on the control thread)
    struct PopResult
    {
        int n = 0;
        std::string type[64], name[64];
        std::vector<std::string> names[64];
        std::vector<uint8_t> autoF[64];
        bool noNames[64] = {};
        std::array<fxt::TrackInserts, 64> fx;
        std::vector<int> list;
    };
    static void populateInto(const PbApi* pb, PopResult& r)
    {
        r.n = std::min(64, pb->track_count());
        for (int t = 1; t <= r.n; ++t)
        {
            char ty[16] = {0}, pn[64] = {0};
            if (pb->track_info(t, ty, sizeof ty, pn, sizeof pn) != 0) { r.type[t - 1] = "other"; continue; }
            r.type[t - 1] = ty;
            r.name[t - 1] = pn[0] ? pn : ty;
            if (std::strcmp(ty, "plugin") == 0 && std::strcmp(pn, "(empty)") != 0)
            {
                const int np = pb->plug_param_count(t);
                if (np < 0) r.noNames[t - 1] = true;
                for (int k = 0; k < np && k < 4096; ++k)
                {
                    char nm[64] = {0};
                    pb->plug_param_name(t, k, nm, sizeof nm);
                    r.names[t - 1].push_back(nm);
                    // only automatable parameters are targets (user 2026-12-11); API 3 or -1 (unknown): shown
                    r.autoF[t - 1].push_back(pb->version >= 4 && pb->plug_param_automatable(t, k) == 0 ? 0 : 1);
                }
            }
        }
        fxt::fetchAll(pb, r.n, r.type, r.name, r.fx, r.list);   // insert effects; returns ... with one
    }
    std::thread pop_;
    std::mutex popM_;
    std::condition_variable popCv_;
    bool popWant_ = false, popBusy_ = false;      // under popM_ (popBusy_: also read by the control thread only)
    std::unique_ptr<PopResult> popRes_;           // under popM_
    std::atomic<bool> popReady_{false};
    void popLoop()
    {
        for (;;)
        {
            {
                std::unique_lock<std::mutex> l(popM_);
                popCv_.wait(l, [this] { return popWant_ || quit_.load(); });
                if (quit_.load()) return;
                popWant_ = false;
            }
            std::unique_ptr<PopResult> r(new PopResult());
            populateInto(pb_, *r);
            { std::lock_guard<std::mutex> l(popM_); popRes_.swap(r); }
            popReady_.store(true, std::memory_order_release);
            wake();
        }
    }
    void fetchPass()
    {
        if (populateReq_ && !popBusy_)
        {
            populateReq_ = false;
            popBusy_ = true;
            if (!pop_.joinable())   // the unit tests (no threads started)
            {
                std::unique_ptr<PopResult> r(new PopResult());
                populateInto(pb_, *r);
                { std::lock_guard<std::mutex> l(popM_); popRes_.swap(r); }
                popReady_.store(true, std::memory_order_release);
            }
            else { { std::lock_guard<std::mutex> l(popM_); popWant_ = true; } popCv_.notify_one(); }
        }
        if (!popReady_.exchange(false, std::memory_order_acquire)) return;
        std::unique_ptr<PopResult> r;
        { std::lock_guard<std::mutex> l(popM_); r.swap(popRes_); }
        popBusy_ = false;
        if (!r) return;
        const int n = r->n;
        for (int t = 1; t <= n; ++t)
        {
            trackType_[t - 1] = r->type[t - 1];
            trackName_[t - 1] = r->name[t - 1];
            plugNames_[t - 1].swap(r->names[t - 1]);
            plugAuto_[t - 1].swap(r->autoF[t - 1]);
            plugNoNames_[t - 1] = r->noNames[t - 1];
        }
        trFx_.swap(r->fx);
        trList_.swap(r->list);
        for (int t : trList_) if (t > n) { trackType_[t - 1] = r->type[t - 1]; trackName_[t - 1] = r->name[t - 1]; }
        trackCount_ = (int)trList_.size();
        populated_ = true;
        ++popGen_;   // review GT-7: the lists are new
        echo(kAsPop, 0);
        if (fxt::rowOf(trList_, brTrack_) < 0) brTrack_ = 1;
        targetFromSlot();   // the inserts of the browsed track may be new
        listsDirty_ = true;
        prShowSlot_ = true;
    }
    // PARAM entries of the browsed track: plugin parameters; drum / keygroup: PAD / KG Prog = the program parameters, a
    // pad / keygroup = LAYER 0 its own, 1-8 layer n's, 9 all layers (paramBridge API 6; user 2026-12-16); others: LEARN.
    // The search keeps the entries whose name contains the text (any case).
    bool noMatch_ = false;
    struct EntriesKey
    {
        int track = -1, tgt = -1, layer = -1, gen = -1; bool layers = false; int knob = -1; std::string search; int own = -1;
        bool operator==(const EntriesKey& o) const { return track == o.track && tgt == o.tgt && layer == o.layer && gen == o.gen && layers == o.layers && knob == o.knob && search == o.search && own == o.own; }
    };
    EntriesKey entriesKey_;
    int popGen_ = 0;
public:
    int entriesBuilds_ = 0;   // review GT-7 (tests)
    int cellPasses_ = 0;      // review GT-16 (tests)
private:
    // the knob's program-level target on the browsed track, if that is a CV track (LEARN can give one that is not a CV Out)
    int cvOwn() const
    {
        const Slot& s = slots_[(size_t)asKnob_];
        return typeOf(brTrack_) == "cv" && s.t.on() && s.t.inst == PB_INST_PROG && keys_.trackOf(s.t.track) == brTrack_ ? s.t.id : -1;
    }
    void buildEntries(std::vector<PrEntry>& e)
    {
        e.clear();
        noMatch_ = false;
        const int ti = brTrack_ - 1;
        const std::string ty = ti >= 0 && ti < 64 ? trackType_[ti] : std::string();
        const int tgt = getInt(kAsTgt), L = getInt(kAsLayer);
        if (tgt >= fxt::kKnobFirst)   // an insert effect: its parameters that can be automated
        {
            const fxt::Insert* x = insOf(brTrack_).at(tgt);
            if (!x) { e.push_back({-1, -1, "empty"}); return; }
            for (int k = 0; k < (int)x->params.size(); ++k) if (x->autom[(size_t)k]) e.push_back({x->inst, PB_PLUG_ID_BASE + k, x->params[(size_t)k]});
            if (e.empty()) { e.push_back({-1, -1, "no targets"}); return; }
        }
        else if (ty == "plugin")
        {
            if (trackName_[ti] == "(empty)") { e.push_back({-1, -1, "empty"}); return; }
            if (plugNoNames_[ti]) { e.push_back({-1, -1, "built-in: use LEARN"}); return; }
            for (int k = 0; k < (int)plugNames_[ti].size(); ++k)
                if (k >= (int)plugAuto_[ti].size() || plugAuto_[ti][k]) e.push_back({PB_INST_PLUG, PB_PLUG_ID_BASE + k, plugNames_[ti][k]});
            if (e.empty() && !plugNames_[ti].empty()) { e.push_back({-1, -1, "no targets"}); return; }   // user 2026-12-11: none automatable
        }
        else if ((ty == "drum" || ty == "keygroup") && tgt < 128 && layersOk())
        {
            buildLayers();
            if (L <= 0)   // the pad's / keygroup's own parameters: the pad table ids + the instrument parameters
                for (int id = 0; id < 4096; ++id)
                {
                    const int f = pb_->param_flags(id);
                    if (f < 0) continue;
                    const bool padList = (f & PB_PF_LISTED) && id >= 512 && id <= 553;
                    if (pbl::safeLists(pb_) ? (!pbl::ok(pb_, ty.c_str(), tgt, id) || (f & PB_PF_LAYER))   // API 9: the safe lists (2026-12-20)
                        : (!padList && !((f & PB_PF_INSTRUMENT) && !(f & PB_PF_LAYER)))) continue;
                    char nm[96] = {0};
                    pb_->param_name(id, nm, sizeof nm, nullptr, nullptr);
                    e.push_back({tgt, id, nm[0] && !std::strchr(nm, '%') ? std::string(nm) : "id " + std::to_string(id)});
                }
            else
                for (size_t f = 0; f < fams_.size(); ++f)
                {
                    const int id = L >= 9 ? fams_[f][0] : fams_[f][std::min(8, L) - 1];
                    if (id && pbl::ok(pb_, ty.c_str(), tgt, id)) e.push_back({tgt, L >= 9 ? (id | kAllLayers) : id, famNames_[f]});
                }
        }
        else if (ty == "cv")   // user 2026-12-28
            pbl::cvList(pb_, cvOwn(), [&](int id, const std::string& n) { e.push_back({PB_INST_PROG, id, n}); });
        else if (pb_ && (ty == "drum" || ty == "keygroup") && pbl::safeLists(pb_))   // Prog, API 9: paramBridge's program list (2026-12-20)
            pbl::progList(pb_, ty.c_str(), [&](int id, const std::string& n) { e.push_back({PB_INST_PROG, id, n}); });
        else if (pb_ && (ty == "drum" || (ty == "keygroup" && layersOk())))   // Prog: the program parameters
            for (int i = 0; i < pb_->param_table_count(); ++i)
            {
                int id = 0; const char* nm = nullptr;
                pb_->param_table_entry(i, &id, &nm, nullptr, nullptr);
                if (id >= 512 && id <= 553) continue;   // pad parameters
                std::string s = nm ? nm : std::to_string(id);
                if (s.find('%') != std::string::npos) s = "id " + std::to_string(id);
                e.push_back({PB_INST_PROG, id, s});
            }
        else
        {
            const Slot& s = slots_[(size_t)asKnob_];
            if (s.t.on() && keys_.trackOf(s.t.track) == brTrack_ && !fxt::isCode(s.t.inst)) e.push_back({s.t.inst, s.t.id, s.line2});
            else e.push_back({-1, -1, "use LEARN"});
            return;
        }
        std::string search;
        { std::lock_guard<std::mutex> l(textM_); search = srText_; }
        if (search.empty()) return;
        std::vector<PrEntry> k;
        for (const PrEntry& x : e) if (x.id >= 0 && skbd::matches(x.name, search)) k.push_back(x);
        noMatch_ = k.empty();
        e.swap(k);
    }
    // ---- PAD / KG and LAYER (user 2026-12-16; as driftMod) ----
    static constexpr int kAllLayers = 0x4000;   // a target id | kAllLayers writes the parameter on all 8 layers
    bool layersOk() const { return pb_ && pb_->version >= 6 && pb_->param_flags; }
    void tgtShow()
    {
        const std::string ty = brTrack_ >= 1 && brTrack_ <= 64 ? trackType_[brTrack_ - 1] : std::string();
        const bool dk = ty == "drum" || ty == "keygroup";
        const int k = getInt(kAsTgt), L = getInt(kAsLayer);
        setDisp(kTgtOn, dk || insOf(brTrack_).any() ? 1.0f : 0.0f);
        setDisp(kLayerOn, dk && k < 128 && layersOk() ? 1.0f : 0.0f);
        std::string t;
        if (k >= fxt::kKnobFirst) t = insOf(brTrack_).knobText(k);
        else if (ty == "plugin") t = "Plug";
        else if (k >= 128) t = "Prog";
        else if (ty == "keygroup") t = "KG " + std::to_string(k + 1);
        else { char b[8]; std::snprintf(b, sizeof b, "%c%02d", 'A' + k / 16, k % 16 + 1); t = b; }
        setText(tgtText_, t, kAsTgt);
        setText(layerText_, L <= 0 ? (ty == "keygroup" ? "Keygroup" : "Pad") : L >= 9 ? "All Layers" : "Layer " + std::to_string(L), kAsLayer);
    }
    // the knob's own steps of a track: a plugin track keeps whatever pad step is set (its list does not use it): Prog's step
    std::string padType(int track) const { const std::string ty = typeOf(track); return ty == "plugin" ? std::string("other") : ty; }
    // PAD / KG and LAYER follow the knob's target while its track is browsed
    void targetFromSlot()
    {
        const Slot& s = slots_[(size_t)asKnob_];
        const fxt::TrackInserts& ins = insOf(brTrack_);
        const std::string ty = padType(brTrack_);
        const bool here = s.t.on() && keys_.trackOf(s.t.track) == brTrack_;
        const int kf = here && fxt::isCode(s.t.inst) ? fxt::kKnobFirst - 1 + fx_.insertOf(s.t.inst) : 0;
        if (kf && ins.at(kf)) echo(kAsTgt, (float)kf);
        else if (fxt::isMaster(ty)) echo(kAsTgt, (float)(fxt::kKnobFirst + std::max(0, ins.first())));
        else if (getInt(kAsTgt) > 128 || (ins.any() && ty != "drum" && ty != "keygroup")) echo(kAsTgt, 128);
        else if (here)
        {
            if (s.t.inst >= 0 && s.t.inst < 128) { echo(kAsTgt, (float)s.t.inst); echo(kAsLayer, (float)layerStepOf(s.t.id)); }
            else if (s.t.inst == PB_INST_PROG) echo(kAsTgt, 128);
        }
        tgtPrev_ = getInt(kAsTgt);
        tgtShow();
    }
    // LAYER turned: the list follows; a target on a layer parameter of this pad / keygroup moves to that layer
    void layerEdit()
    {
        tgtShow();
        listsDirty_ = true; prShowSlot_ = true;
        const Slot s = slots_[(size_t)asKnob_];
        const int L = getInt(kAsLayer);
        if (!s.t.on() || L == 0 || keys_.trackOf(s.t.track) != brTrack_ || s.t.inst != getInt(kAsTgt) || layerOfId(s.t.id) == 0) return;
        const int base = s.t.id & (kAllLayers - 1);
        const int nid = L == 9 ? (layerId(base, 1) ? (layerId(base, 1) | kAllLayers) : 0) : layerId(base, L);
        if (nid == 0 || nid == s.t.id) return;
        Target t = s.t;
        t.id = nid;
        const int f = famOf_[base];
        assign(asKnob_, t, s.line1, layerName(nid, f >= 0 ? famNames_[(size_t)f] : s.line2));
    }
    std::array<int8_t, 4096> layerOf_{};
    std::array<int16_t, 4096> famOf_{};
    std::vector<std::array<int16_t, 8>> fams_;
    std::vector<std::string> famNames_;   // a family's name without "Layer n "
    bool layersReady_ = false;
    int layerStepOf(int id) const { if (id & kAllLayers) return 9; return layerOfId(id); }
    std::string layerName(int id, const std::string& name) const   // "L2 Level", "All Layers Level", or the plain name
    {
        if (id & kAllLayers) return "All Layers " + name;
        const int n = layerOfId(id);
        return n ? "L" + std::to_string(n) + " " + name : name;
    }
    void buildLayers()
    {
        if (layersReady_ || !pb_ || pb_->version < 3) return;
        famOf_.fill(-1);
        std::vector<std::string> keys;
        for (int id = 0; id < 4096; ++id)
        {
            char nm[96] = {0};
            int n = 0, pos = 0;
            if (pb_->param_name(id, nm, sizeof nm, nullptr, nullptr) != 0) continue;
            if (std::sscanf(nm, "Layer %d %n", &n, &pos) != 1 || n < 1 || n > 8 || pos <= 0) continue;
            const std::string key = nm + pos;
            int f = -1;
            for (int k = 0; k < (int)keys.size(); ++k) if (keys[k] == key) { f = k; break; }
            if (f < 0) { f = (int)keys.size(); keys.push_back(key); fams_.push_back({}); famNames_.push_back(key); }
            if (fams_[f][n - 1] == 0) fams_[f][n - 1] = (int16_t)id;
            layerOf_[id] = (int8_t)n;
            famOf_[id] = (int16_t)f;
        }
        layersReady_ = true;
    }
    int layerOfId(int id) const { id &= kAllLayers - 1; return layersReady_ && id >= 0 && id < 4096 ? layerOf_[id] : 0; }
    int layerId(int id, int layer) const
    {
        id &= kAllLayers - 1;
        if (!layersReady_ || id < 0 || id >= 4096 || famOf_[id] < 0) return 0;
        return fams_[famOf_[id]][layer - 1];
    }
    // ---- the PARAM list search (user 2026-12-16; common/search_kbd.h) ----
    skbd::Keyboard kbd_;
    void searchText()
    {
        setText(srText_, kbd_.text, kSrText);
        setDisp(kSrEmpty, kbd_.text.empty() ? 1.0f : 0.0f);
        prL_.scroll = 0;
        listsDirty_ = true;
    }
    void searchReset()   // the panel opens or closes: the search is forgotten
    {
        const bool had = !kbd_.text.empty();
        kbd_.reset();
        echo(kSrOpen, 0);
        setDisp(kKbdLit, 0); setDisp(kKbdDig, 0);
        if (had) searchText();
    }
    void searchInit()   // after a load: the keyboard closed, no text; a saved pad position is not a touch
    {
        kbd_.reset();
        kbd_.lastX = getNormalised(kKbdX); kbd_.lastY = getNormalised(kKbdY);
        echo(kSrOpen, 0);
        setDisp(kKbdLit, 0); setDisp(kKbdDig, 0); setDisp(kSrNoMatch, 0);
        searchText();
    }
    void searchPass()
    {
        changed(kSrOpen);   // the field and DONE toggle it; nothing else to do
        bool lit = false;
        const size_t n0 = kbd_.text.size();   // every key that changes the text changes its length
        const bool ch = kbd_.touch(getNormalised(kKbdX), getNormalised(kKbdY), &lit);
        if (lit) setDisp(kKbdLit, (float)(kbd_.lit + 1));
        if (ch) setDisp(kKbdDig, kbd_.digits ? 1.0f : 0.0f);
        if (kbd_.text.size() != n0) searchText();
    }
    void listsPass()
    {
        if (!listsDirty_) return;
        listsDirty_ = false;
        trL_.rows = kTrRowsShown;   // user 2026-12-16
        trL_.count = populated_ ? trackCount_ : 1;
        // the picked track comes into view when it changes, when the panel opens and at the first POPULATE; else the list
        // stays where the finger or the Q-Link put it
        const int trKey = populated_ ? brTrack_ : -brTrack_;
        const int brRow = populated_ ? fxt::rowOf(trList_, brTrack_) : brTrack_ - 1;
        if (trKey != trShown_) { trShown_ = trKey; trL_.show(std::max(0, brRow)); }
        trL_.clampScroll();
        for (int r = 0; r < kTrRowsShown; ++r)
        {
            const int t = trL_.scroll + r;
            std::string s;
            if (!populated_) s = r == 0 ? "touch POPULATE" : "";
            else if (t < trackCount_) { const int n = trList_[(size_t)t]; s = fxt::rowText(n, trackType_[n - 1], trackName_[n - 1]); }
            setText(trRowText_[r], s, kTrRow0 + r);
            setDisp(kTrSel0 + r, populated_ && t == brRow ? 1.0f : 0.0f);
        }
        float bx[kBar], by[kBar];
        trL_.bar(bx, by);
        for (int p = 0; p < kBar; ++p) { setDispN(kTrBar0 + 2 * p, bx[p]); setDispN(kTrBar0 + 2 * p + 1, by[p]); }
        {   // review GT-7: rebuilt only when the browsed track, PAD / KG, LAYER, the populate, the layer table or the search changed
            std::string search;
            { std::lock_guard<std::mutex> l(textM_); search = srText_; }
            EntriesKey k{brTrack_, getInt(kAsTgt), getInt(kAsLayer), popGen_, layersReady_, asKnob_, search, cvOwn()};
            if (!(k == entriesKey_)) { entriesKey_ = k; buildEntries(prEntries_); ++entriesBuilds_; }
        }
        setDisp(kSrNoMatch, noMatch_ ? 1.0f : 0.0f);
        const Slot& s = slots_[(size_t)asKnob_];
        int hi = s.t.on() ? -1 : 0;
        for (int k = 0; k < (int)prEntries_.size() && s.t.on(); ++k)
            if (keys_.trackOf(s.t.track) == brTrack_ && prEntries_[(size_t)k].inst == fx_.pb(s.t.inst) && prEntries_[(size_t)k].id == s.t.id) { hi = k + 1; break; }
        prL_.rows = kPrRows;
        prL_.count = (int)prEntries_.size() + 1;
        if (prShowSlot_) { prShowSlot_ = false; prL_.scroll = hi > 0 ? hi : 0; }
        prL_.clampScroll();
        for (int r = 0; r < kPrRows; ++r)
        {
            const int k = prL_.scroll + r;
            const std::string t = k == 0 ? "[none]" : (k - 1 < (int)prEntries_.size() ? prEntries_[(size_t)k - 1].name : "");
            setText(prRowText_[r], t, kPrRow0 + r);
            setDisp(kPrSel0 + r, k == hi && k < prL_.count ? 1.0f : 0.0f);
        }
        prL_.bar(bx, by);
        for (int p = 0; p < kBar; ++p) { setDispN(kPrBar0 + 2 * p, bx[p]); setDispN(kPrBar0 + 2 * p + 1, by[p]); }
        char b[32];
        std::snprintf(b, sizeof b, "%d / %d", trL_.scroll + 1, std::max(1, trL_.count));
        setText(trQsText_, b, kTrQS);
        std::snprintf(b, sizeof b, "%d / %d", prL_.scroll + 1, prL_.count);
        setText(prQsText_, b, kPrQS);
        textNotify(kPrPage);
    }

    // ===== grid cells ================================================================================================
    static std::string topText(const gte::Knob& x)
    {
        char b[48];
        if (x.mode == gte::kQuant)
        {
            if (x.state == gte::kPlay) std::snprintf(b, sizeof b, "Q %s  %d x %s", gte::divName(x.div), gte::Engine::quantCount(x), gte::divName(x.div));
            else std::snprintf(b, sizeof b, "Q %s", gte::divName(x.div));
            return b;
        }
        if (x.state != gte::kPlay) return "";
        std::snprintf(b, sizeof b, "%.1f s", x.holdSec);
        return b;
    }
    void displayPass()
    {
        listsPass();
        const int view = getInt(kView);
        for (int c = 0; c < kCells; ++c)
        {
            const int i = view * kCells + c;
            if (!knobDirty_[i]) continue;
            ++cellPasses_;
            const gte::Knob& x = eng_.k[(size_t)i];
            const Slot& s = slots_[(size_t)i];
            const int col = x.state == gte::kRec ? 0 : (x.state == gte::kPlay ? 1 : 2 + view);
            setDisp(kCellCol0 + c, (float)col);
            setDisp(kCellTgt0 + c, s.t.on() ? 1.0f : 0.0f);
            setText(cellLine1_[c], line1Of(s), kCellLine1 + c);
            setText(cellLine2_[c], s.t.on() ? s.line2 : "", kCellLine2 + c);
            setText(cellTop_[c], topText(x), kCellTop + c);
        }
        for (int i = 0; i < kKnobs; ++i) knobDirty_[i] = false;
        if (getBool(kAsOpen))   // the panel's MODE / DIVISION follow the knob (re-fit, a load)
        {
            const gte::Knob& x = eng_.k[(size_t)asKnob_];
            if (getInt(kMode) != (x.mode == gte::kQuant ? 1 : 0)) echo(kMode, x.mode == gte::kQuant ? 1.0f : 0.0f);
            if (getInt(kDiv) != x.div) echo(kDiv, (float)x.div);
        }
    }

    // ---- transport (audio thread -> control thread) ----
    std::atomic<bool> trPlaying_{false}, trPpqValid_{false};
    std::atomic<double> trBpm_{120.0}, trPpq_{0.0}, trT_{0.0};
    std::atomic<uint32_t> trSeq_{0};   // review GT-17
    rt::SampleClock sclock_;           // audio thread
    uint64_t sampleCount_ = 0;

public:
    // ---- test hooks ----
    struct TwOut { int cc, value; };
    std::vector<TwOut> testOut_;
    bool testFound_ = true;
    int testSendFail_ = 0;   // review GT-13: 1 = sends fail, 2 = the flush fails
    void testInit(const PbApi* api) { testMode_.store(true); pb_ = api; pbTried_ = true; statusDirty_ = true; }
    void testInput(uint8_t a, uint8_t b, uint8_t c, double t) { inRing_.push(a, b, c, (int64_t)(t * 1e9)); }
    void testTransport(bool playing, double bpm, double ppq, double t) { trPlaying_ = playing; trPpqValid_ = true; trBpm_ = bpm; trPpq_ = ppq; trT_ = t; }
    gte::Engine& engine() { return eng_; }
    Slot slotOf(int i) const { return slots_[(size_t)i]; }
    std::string textOf(int index) { std::string s; formatValue(index, 0, s); return s; }
    void testClaimOwner() { owner().store(this); }
    void testExit() { exitColours(); }
};

MPC_PLUGIN_ENTRY(GestureTwister)
