// tempoDrift - changes the MPC tempo over a looping timeline of marks or a drawn curve, with drift / LFO shapes or a
// macro knob, through paramBridge.
// blackdingus, MIT licence.
//
// Signal flow:
//   audio in -> audio out unchanged (an insert effect; it makes no sound of its own)
//   settings + published marks / curve -> td_engine.h Engine, once per audio block (song position from the transport)
//   -> the wanted tempo (atomics) -> control thread every 10 ms: send gate (>= 0.01 BPM, >= 20 ms) -> paramBridge
//   tempo_set (the no-undo path, MPC main thread). The control thread also edits the marks and the curve (touch,
//   knobs, buttons) and draws the screen: at most 6 screen reports per 10 ms (as gestureSeq / driftMod).
// User decisions: ~/Dropbox/MPC/notes/mpc-plugins/tempo-automation-research.md.

#include "mpc_plugin.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../common/param_bridge_api.h"
#include "td_engine.h"
#include "td_params.h"

using namespace tdp;

static const char kUid[] = "BxTd";

class TempoDrift : public mpc::Plugin
{
public:
    static constexpr int kTickMs = 10, kMaxNotify = 6;   // control tick; screen reports per tick (gestureSeq)

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "tempoDrift";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC(kUid[0], kUid[1], kUid[2], kUid[3]);   // must match plugin.json "uid"
        info.version = 200;   // 0.2.0
        info.isInstrument = false;
        info.numInputs = 2;
        info.numOutputs = 2;
        return info;
    }
    TempoDrift() : mpc::Plugin(makeInfo())
    {
        addParams();
        for (float& v : lastSeen_) v = -1.0f;
        for (float& v : curveStore_) v = tde::kCurveEmpty;
        for (float& b : bases_) b = -1.0f;   // no BASE taken yet (per MPC sequence)
        // MARKS starts with one mark at 1.1.1 at 0 % (= BASE; a new tempoDrift is RELATIVE), a flat line (user 2026-12-12)
        marksStore_.n = 1;
        marksStore_.m[0] = {0, 0.0f, tde::kLin};
        publish();
        // no paramBridge call here: the control thread loads it (an audio thread must not)
        ctl_ = std::thread([this] { ctlLoop(); });
    }
    ~TempoDrift() override
    {
        quit_.store(true);
        if (ctl_.joinable()) ctl_.join();
    }

    // ===== parameters ==============================================================================================
    void addDisp(mpc::Param p) { p.automatable = false; addParam(p); }
    void addParams()
    {
        static const char* spNames[kSPs] = {"PW", "Rough", "Pull", "Lorenz", "Roessler", "Logistic", "Change", "Henon",
                                            "Exp Curve", "Shark", "Decay", "Steps"};
        std::vector<std::string> divs, shapes;
        for (int i = 0; i < mshape::kDivs; ++i) divs.push_back(mshape::divName(i));
        for (int i = 0; i < mshape::kShapes; ++i) shapes.push_back(mshape::shapeName(i));
        addDisp(mpc::floatParam("seen", "Seen", 0, 1, 0, "", 0));                                        // 0: harmless
        addParam(mpc::choiceParam("mode", "Mode", {"OFF", "MARKS", "CURVE", "DRIFT", "MACRO"}, 0));   // default OFF
        addParam(mpc::intParam("length", "Length", 1, 16, 4));
        addParam(mpc::choiceParam("snap", "Snap", {"Off", "1/16", "1/8", "1/4", "Bar"}, 1));
        addParam(mpc::floatParam("viewlow", "View Low", 20, 999, 60, "", 2));
        addParam(mpc::floatParam("viewhigh", "View High", 20, 999, 180, "", 2));
        addParam(mpc::floatParam("centre", "Centre", 20, 999, 120, "", 2));
        addParam(mpc::floatParam("depth", "Depth", 0, 100, 8, "", 2));
        addParam(mpc::choiceParam("shape", "Shape", shapes, 0));
        for (int k = 0; k < kSPs; ++k)
            addParam(mpc::floatParam(("sp" + std::to_string(k)).c_str(), spNames[k], 0, 1, mshape::paramSpec(spShape(k)).def, "", 3));
        addParam(mpc::boolParam("sync", "Sync", true));
        addParam(mpc::choiceParam("div", "Div", divs, 25));                                            // 4 bars
        addParam(mpc::logParam("rate", "Rate Hz", 0.01f, 50.0f, 1.0f, "Hz", 2));
        addParam(mpc::floatParam("phase", "Phase", 0, 360, 0, "deg", 0));
        addParam(mpc::boolParam("restart", "Restart", false));
        addParam(mpc::floatParam("macro", "Macro", 0, 100, 50, "%", 0));
        addParam(mpc::floatParam("low", "Low", 20, 999, 80, "", 2));
        addParam(mpc::floatParam("high", "High", 20, 999, 160, "", 2));
        addParam(mpc::floatParam("glide", "Glide", 0, 10, 0.5f, "s", 1));
        addParam(mpc::floatParam("smooth", "Smooth", 0, 100, 0, "%", 0));
        addParam(mpc::floatParam("fillbpm", "Fill BPM", 20, 999, 120, "", 2));
        // ---- UI (not automatable); the order follows td_params.h UiField ----
        addDisp(mpc::intParam("sel", "Sel Mark", 0, kMarksMax, 0));
        addDisp(mpc::floatParam("markbpm", "Mark BPM", 20, 999, 120, "", 2));
        addDisp(mpc::choiceParam("markshape", "Mark Shape", {"JUMP", "LIN", "EXP", "LOG"}, 1));
        addDisp(mpc::intParam("markpos", "Position", 0, kPosMax, 0));
        addDisp(mpc::boolParam("delete", "Delete", false));
        addDisp(mpc::boolParam("clear", "Clear", false));
        addDisp(mpc::floatParam("markcount", "Mark Count", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("seltext", "Sel Text", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("tempotext", "Tempo Text", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("status", "Status", 0, 1, 0, "", 0));
        for (int k = 0; k < kAxis; ++k) addDisp(mpc::floatParam(("axis" + std::to_string(k)).c_str(), ("Axis " + std::to_string(k + 1)).c_str(), 0, 1, 0, "", 0));
        addDisp(mpc::choiceParam("draw", "Draw", {"DRAW", "ERASE"}, 0));
        addDisp(mpc::boolParam("fill", "Fill", false));
        addDisp(mpc::boolParam("cclear", "Curve Clear", false));
        addDisp(mpc::floatParam("mtx", "Marks Touch X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("mty", "Marks Touch Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("ctx", "Curve Touch X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("cty", "Curve Touch Y", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("head", "Head", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("selx", "Sel X", 0, 1, 0, "", 4));
        addDisp(mpc::floatParam("sely", "Sel Y", 0, 1, 0, "", 4));
        for (int k = 0; k < kMarksMax; ++k) addDisp(mpc::floatParam(("mx" + std::to_string(k)).c_str(), ("MX" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        for (int k = 0; k < kMarksMax; ++k) addDisp(mpc::floatParam(("my" + std::to_string(k)).c_str(), ("MY" + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        addDisp(mpc::intParam("markn", "Marks", 0, kMarksMax, 0));
        addDisp(mpc::floatParam("target", "Target", 0, 1, 0, "", 0));
        addDisp(mpc::floatParam("ratem", "Rate", 0, 1, 0.5f, "", 3));
        addDisp(mpc::floatParam("spm", "Shape Param", 0, 1, 0.5f, "", 3));
        addDisp(mpc::floatParam("spname", "SP Name", 0, 1, 0, "", 0));
        addDisp(mpc::intParam("listopen", "List Open", 0, 1, 0));
        const int frames = 2 * (kLevels + 1);   // the line strip: normal and lit (white) frames (round 14)
        for (int c = 0; c < kCols; ++c) addDisp(mpc::intParam(("mc" + std::to_string(c)).c_str(), ("MC " + std::to_string(c)).c_str(), 0, frames - 1, kLevels));   // empty
        for (int c = 0; c < kCols; ++c) addDisp(mpc::intParam(("cc" + std::to_string(c)).c_str(), ("CC " + std::to_string(c)).c_str(), 0, frames - 1, kLevels));
        for (int c = 0; c < kDCols; ++c) addDisp(mpc::intParam(("dc" + std::to_string(c)).c_str(), ("DC " + std::to_string(c)).c_str(), 0, kDLevels, kDLevels));   // empty
        for (int c = 0; c < kCols; ++c) addDisp(mpc::intParam(("ml" + std::to_string(c)).c_str(), ("ML " + std::to_string(c)).c_str(), 0, kLevels, kLevels));
        for (int c = 0; c < kCols; ++c) addDisp(mpc::intParam(("cl" + std::to_string(c)).c_str(), ("CL " + std::to_string(c)).c_str(), 0, kLevels, kLevels));
        for (int c = 0; c < kCols; ++c) addDisp(mpc::intParam(("gr" + std::to_string(c)).c_str(), ("GR " + std::to_string(c)).c_str(), 0, 3, 0));
        for (int k = 0; k < kMarksMax; ++k) addDisp(mpc::intParam(("ms" + std::to_string(k)).c_str(), ("MS" + std::to_string(k)).c_str(), 0, 3, 1));
        // RELATIVE (user 2026-12-12): the switch, the percent values (automatable), the knob mirrors
        addDisp(mpc::choiceParam("rel", "Relative", {"ABSOLUTE", "RELATIVE"}, 1));   // not automatable: the unit of the stored values
        addParam(mpc::floatParam("centrer", "Centre %", tde::kRelLo, tde::kRelHi, 0.0f, "", 1));
        addParam(mpc::floatParam("depthr", "Depth %", 0.0f, tde::kRelDepthHi, 7.0f, "", 1));
        addParam(mpc::floatParam("lowr", "Low %", tde::kRelLo, tde::kRelHi, -25.0f, "", 1));
        addParam(mpc::floatParam("highr", "High %", tde::kRelLo, tde::kRelHi, 25.0f, "", 1));
        addParam(mpc::floatParam("fillr", "Fill %", tde::kRelLo, tde::kRelHi, 0.0f, "", 1));
        addParam(mpc::floatParam("viewlowr", "View Low %", tde::kRelLo, tde::kRelHi, -50.0f, "", 1));
        addParam(mpc::floatParam("viewhighr", "View High %", tde::kRelLo, tde::kRelHi, 50.0f, "", 1));
        for (const char* n : {"Centre M", "Depth M", "Low M", "High M", "Fill M", "View Low M", "View High M"})
        {
            std::string id = "m";
            for (const char* c = n; *c; ++c) if (*c != ' ') id += (char)std::tolower(*c);
            addDisp(mpc::floatParam(id.c_str(), n, 0, 1, 0.5f, "", 3));
        }
        addDisp(mpc::choiceParam("relm", "Relative M", {"ABSOLUTE", "RELATIVE"}, 1));
        addDisp(mpc::boolParam("learntempo", "Learn Tempo", false));
        addDisp(mpc::intParam("learnstate", "Learn State", 0, 1, 0));
        addDisp(mpc::boolParam("tdrag", "T Drag", false));   // review C-2 audit: a finger on the timeline (the columns hide)
        if (numParams() != kNumParams) mpc::log("tempoDrift: parameter count %d != %d", numParams(), kNumParams);
    }
    static constexpr int kPosMax = 16 * 16 * tde::kPosPerBeat - 1;   // 16 bars of up to 16/4, in 1/96 notes

    // ===== audio thread ============================================================================================
    void prepare(double sr, int) override { sr_ = sr; }
    tde::Settings readSettings() const
    {
        tde::Settings s;
        s.mode = std::max(0, std::min(tde::kModes - 1, getInt(kMode)));
        s.lengthBars = getInt(kLength);
        s.rel = relData_.load(std::memory_order_acquire);   // set by the control thread after the values are converted
        s.base = base_.load(std::memory_order_relaxed);   // the current MPC sequence's BASE (control thread)
        s.centre = s.rel ? get(kCentreR) : get(kCentre);
        s.depth = s.rel ? get(kDepthR) : get(kDepth);
        s.shape = std::max(0, std::min(mshape::kShapes - 1, getInt(kShape)));
        const int sl = spSlot(s.shape);
        s.sp = sl >= 0 ? get(kSP0 + sl) : 0.0f;
        s.sync = getBool(kSync);
        s.div = getInt(kDiv);
        s.rateHz = get(kRate);
        s.phase = get(kPhase) / 360.0f;
        s.restart = getBool(kRestart);
        s.macro = get(kMacro) / 100.0f;
        s.low = s.rel ? get(kLowR) : get(kLow);
        s.high = s.rel ? get(kHighR) : get(kHigh);
        s.glide = get(kGlide);
        s.smooth = get(kSmooth) / 100.0f;
        return s;
    }
    void process(mpc::ProcessContext& ctx) override
    {
        // audio passes through unchanged (in place: the same buffers, or a copy when they differ)
        for (int c = 0; c < std::min(ctx.numInputs, ctx.numOutputs); ++c)
            if (ctx.inputs && ctx.inputs[c] != ctx.outputs[c])
                for (int i = 0; i < ctx.numFrames; ++i) ctx.outputs[c][i] = ctx.inputs[c][i];
        tde::TransportIn t;
        t.playing = ctx.transport.playing;
        t.ppqValid = ctx.transport.ppqValid;
        t.bpm = ctx.transport.tempoValid ? ctx.transport.bpm : 120.0;
        t.ppq = ctx.transport.ppqPos;
        t.barBeats = ctx.transport.timeSigDenominator > 0 ? 4.0 * ctx.transport.timeSigNumerator / ctx.transport.timeSigDenominator : 4.0;
        // review TD-14 (user 2026-12-19: skip in OFF): in OFF (after the switch into OFF) no settings, shape or preview work.
        // The own beat counter keeps counting (a tick in OFF does only that): the MPC position is elapsed time x the
        // current tempo, so after a tempo change it is not the musical position; a mode started while playing needs the count.
        if (getInt(kMode) == tde::kOff && engine_.lastMode == tde::kOff)
        {
            tde::Settings off;
            off.mode = tde::kOff;
            off.lengthBars = getInt(kLength);
            off.base = base_.load(std::memory_order_relaxed);
            engine_.tick(ctx.numFrames / (sr_ > 0 ? sr_ : 44100.0), t, off, marksBuf_[front_], curveBuf_[front_], tde::kMaxCurve);
            if (ctx.transport.tempoValid) bpmNow_.store((float)ctx.transport.bpm, std::memory_order_relaxed);
            playing_.store(t.playing && t.ppqValid, std::memory_order_relaxed);
            ppq_.store(engine_.beat, std::memory_order_relaxed);
            barBeats_.store(t.barBeats, std::memory_order_relaxed);
            return;
        }
        tde::Settings s = readSettings();
        // review TD-8 / TD-15: take the newest published buffer (one atomic exchange; the control thread never writes it
        // while it is ours); the data's unit comes with it
        if (mid_.load(std::memory_order_acquire) & kFresh) front_ = mid_.exchange(front_, std::memory_order_acq_rel) & 3;
        s.dataRel = relBuf_[front_];
        engine_.tick(ctx.numFrames / (sr_ > 0 ? sr_ : 44100.0), t, s, marksBuf_[front_], curveBuf_[front_], tde::kMaxCurve);
        if (engine_.haveOut) { want_.store(engine_.out, std::memory_order_relaxed); wantSeq_.fetch_add(1, std::memory_order_release); }
        if (ctx.transport.tempoValid) bpmNow_.store((float)ctx.transport.bpm, std::memory_order_relaxed);
        playing_.store(t.playing && t.ppqValid, std::memory_order_relaxed);
        ppq_.store(engine_.beat, std::memory_order_relaxed);   // the own beat counter (the playhead follows it)
        barBeats_.store(t.barBeats, std::memory_order_relaxed);
        driftRaw_.store(engine_.core.value(s.shape, s.phase, s.sp), std::memory_order_relaxed);
#ifdef TD_DIAG
        {   // diagnostic build only: one record per block into a ring (atomics, no I/O here)
            const uint32_t w = diagW_.load(std::memory_order_relaxed);
            DiagRec& r = diag_[w % kDiag];
            r.ppq = ctx.transport.ppqPos; r.bpm = (float)t.bpm; r.out = engine_.out; r.have = engine_.haveOut;
            r.playing = t.playing; r.frames = ctx.numFrames;
            diagW_.store(w + 1, std::memory_order_release);
        }
#endif
    }

    // ===== texts ===================================================================================================
    static std::string bpmText(float v) { char b[24]; std::snprintf(b, sizeof b, "%.2f", v); return b; }
    // RELATIVE values: "+10.0 % 132.00" (the percent and the tempo it gives with the present BASE; user 2026-12-12)
    std::string relText(float pct) const
    {
        char b[40];
        std::snprintf(b, sizeof b, "%+.1f %% %.2f", pct, tde::toBpm(true, base_.load(std::memory_order_relaxed), pct));
        return b;
    }
    std::string depthRelText(float pct) const
    {
        char b[40];
        std::snprintf(b, sizeof b, "\xc2\xb1%.1f %% %.2f", pct, base_.load(std::memory_order_relaxed) * pct / 100.0f);
        return b;
    }
    bool rel() const { return getInt(kRel) == 1; }
    // the knob mirrors: {mirror, ABSOLUTE parameter, RELATIVE parameter}
    struct MirrorDef { int m, a, r; };
    static const MirrorDef* mirrors()
    {
        static const MirrorDef d[7] = {{kMCentre, kCentre, kCentreR}, {kMDepth, kDepth, kDepthR}, {kMLow, kLow, kLowR},
                                       {kMHigh, kHigh, kHighR}, {kMFill, kFillBpm, kFillR}, {kMViewLow, kViewLow, kViewLowR},
                                       {kMViewHigh, kViewHigh, kViewHighR}};
        return d;
    }
    // the selected mark's value knob (uMarkBpm): ABSOLUTE 20..999 BPM (its own range), RELATIVE -50..+50 %
    float markUnitOf(float norm) const { return rel() ? tde::kRelLo + (tde::kRelHi - tde::kRelLo) * norm : param(up(uMarkBpm)).toPlain(norm); }
    float markNormOf(float u) const { return rel() ? (u - tde::kRelLo) / (tde::kRelHi - tde::kRelLo) : param(up(uMarkBpm)).toNormalised(u); }
    static std::string deg(float v) { return std::to_string((int)std::lround(v)) + "\xc2\xb0"; }
    static std::string spText(int shape, float v)
    {
        const mshape::ParamSpec p = mshape::paramSpec(shape);
        if (p.kind == 0) return "-";
        const int n = mshape::paramShown(shape, v);
        if (p.kind == 3) return std::to_string(n);
        return (p.kind == 2 && n > 0 ? "+" : "") + std::to_string(n) + " %";
    }
    static float rateHzOf(float v) { return 0.01f * std::pow(5000.0f, std::max(0.0f, std::min(1.0f, v))); }   // 0.01..50 Hz
    static int divOf(float v) { return std::max(0, std::min(mshape::kDivs - 1, (int)std::lround(v * (mshape::kDivs - 1)))); }
    static std::string rateText(bool sync, float v)
    {
        if (sync) return mshape::divName(divOf(v));
        char b[32];
        const float hz = rateHzOf(v);
        std::snprintf(b, sizeof b, hz < 1.0f ? "%.3f Hz" : (hz < 10.0f ? "%.2f Hz" : "%.1f Hz"), hz);
        return b;
    }
    // bar.beat.16th, + ".ticks" (MPC ticks, 960 per quarter) off the 1/16 grid (user round 9)
    std::string posText(int pos) const
    {
        const double bb = barBeats_.load(std::memory_order_relaxed);
        const int perBar = (int)std::lround(bb * tde::kPosPerBeat);
        const int bar = perBar > 0 ? pos / perBar : 0, inBar = perBar > 0 ? pos % perBar : pos;
        const int beat = inBar / tde::kPosPerBeat, inBeat = inBar % tde::kPosPerBeat;
        const int six = inBeat / (tde::kPosPerBeat / 4), rest = inBeat % (tde::kPosPerBeat / 4);
        char b[40];
        if (rest == 0) std::snprintf(b, sizeof b, "%d.%d.%d", bar + 1, beat + 1, six + 1);
        else std::snprintf(b, sizeof b, "%d.%d.%d.%d", bar + 1, beat + 1, six + 1, rest * 40);
        return b;
    }
    bool formatValue(int index, float plain, std::string& out) override
    {
        if (index == kSeen) { out = " "; return true; }
        switch (index)
        {
            case kViewLow: case kViewHigh: case kCentre: case kLow: case kHigh: case kFillBpm: out = bpmText(plain); return true;
            case kCentreR: case kLowR: case kHighR: case kFillR: case kViewLowR: case kViewHighR: out = relText(plain); return true;
            case kDepthR: out = depthRelText(plain); return true;
            case kDepth: { char b[24]; std::snprintf(b, sizeof b, "\xc2\xb1%.2f", plain); out = b; return true; }
            case kPhase: out = deg(plain); return true;
            case kGlide: { char b[24]; std::snprintf(b, sizeof b, "%.1f s", plain); out = b; return true; }
            case kMacro: case kSmooth: out = std::to_string((int)std::lround(plain)) + " %"; return true;
            case kLength: { const int n = (int)std::lround(plain); out = std::to_string(n) + (n == 1 ? " bar" : " bars"); return true; }
            default: break;
        }
        if (index >= kSP0 && index < kSP0 + kSPs) { out = spText(spShape(index - kSP0), plain); return true; }
        if (index >= kMCentre && index <= kMViewHigh)   // a mirror shows the active value
        {
            const MirrorDef& d = mirrors()[index - kMCentre];
            const int src = rel() ? d.r : d.a;
            return formatValue(src, param(src).toPlain(getNormalised(index)), out);
        }
        const int u = index - kU0;
        switch (u)
        {
            case uMarkBpm: { (void)plain; const float u = markUnitOf(getNormalised(up(uMarkBpm))); out = rel() ? relText(u) : bpmText(u); return true; }
            case uMarkPos: out = posText((int)std::lround(plain)); return true;
            case uRateM: out = rateText(getBool(kSync), plain); return true;
            case uSPM: out = spText(getInt(kShape), plain); return true;
            case uSPName: out = mshape::paramSpec(getInt(kShape)).name; return true;
            default: break;
        }
        std::lock_guard<std::mutex> l(textM_);
        switch (u)
        {
            case uMarkCount: out = countText_; return true;
            case uSelText: out = selText_; return true;
            case uTempoText: out = tempoText_; return true;
            case uStatus: out = statusText_; return true;
            case uTarget: out = targetText_; return true;
            default: break;
        }
        if (u >= uAxis0 && u < uAxis0 + kAxis) { out = axisText_[u - uAxis0]; return true; }
        return false;
    }

    // ===== state ===================================================================================================
    // Extra state (version 1): the marks (n, then pos, bpm, shape each) and the 256 curve points (<= 0 = empty).
    // Version 2 (user 2026-12-12): the same layout; the values are in the unit of the Relative switch (BPM or %), and
    // an empty curve point is tde::kCurveEmpty. A version 1 project loads ABSOLUTE.
    // Version 3 (user 2026-12-12): + the BASE of each MPC sequence (128 floats, <= 0 = not taken yet).
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        std::lock_guard<std::mutex> l(dataM_);
        out.push_back(3);
        auto put32 = [&](int32_t v) { for (int b = 0; b < 4; ++b) out.push_back((uint8_t)(v >> (8 * b))); };
        auto putF = [&](float f) { int32_t v; std::memcpy(&v, &f, 4); put32(v); };
        put32(marksStore_.n);
        for (int i = 0; i < marksStore_.n; ++i) { put32(marksStore_.m[i].pos); putF(marksStore_.m[i].bpm); put32(marksStore_.m[i].shape); }
        for (int i = 0; i < tde::kMaxCurve; ++i) putF(curveStore_[i]);
        for (int k = 0; k < kSeqs; ++k) putF(bases_[k]);
    }
    void loadExtraState(const uint8_t* d, size_t n) override
    {
        if (n < 1 || d[0] < 1 || d[0] > 3) return;   // unknown version: keep what we have
        const bool v1 = d[0] == 1;
        size_t p = 1;
        bool ok = true;
        auto get32 = [&]() -> int32_t { if (p + 4 > n) { ok = false; return 0; } int32_t v = 0; for (int b = 0; b < 4; ++b) v |= (int32_t)d[p + b] << (8 * b); p += 4; return v; };
        auto getF = [&]() { int32_t v = get32(); float f; std::memcpy(&f, &v, 4); return std::isfinite(f) ? f : 0.0f; };
        tde::Marks mk;
        mk.n = std::max(0, std::min(kMarksMax, (int)get32()));
        for (int i = 0; i < mk.n && ok; ++i)
        {
            mk.m[i].pos = std::max(0, std::min(kPosMax, (int)get32()));
            mk.m[i].bpm = getF();   // clamped to the unit when applied (control thread)
            mk.m[i].shape = std::max(0, std::min(tde::kMarkShapes - 1, (int)get32()));
        }
        std::array<float, tde::kMaxCurve> cv;
        for (int i = 0; i < tde::kMaxCurve && ok; ++i)
        {
            const float v = getF();
            cv[i] = v1 ? (v > 0.0f ? tde::clampBpm(v) : tde::kCurveEmpty) : (tde::drawn(v) ? v : tde::kCurveEmpty);
        }
        std::array<float, kSeqs> bs;
        for (float& b : bs) b = -1.0f;
        if (d[0] >= 3) for (int k = 0; k < kSeqs && ok; ++k) { const float b = getF(); bs[k] = b > 0.0f ? tde::clampBpm(b) : -1.0f; }
        if (!ok) return;
        std::sort(mk.m, mk.m + mk.n, [](const tde::Mark& a, const tde::Mark& b) { return a.pos < b.pos; });
        std::lock_guard<std::mutex> l(dataM_);
        stagedMarks_ = mk;
        stagedCurve_ = cv;
        stagedV1_ = v1;
        stagedBases_ = bs;
        staged_.store(true, std::memory_order_release);   // the control thread applies it
    }

private:
#include "td_control.inc"

    // ---- audio-thread state and the hand-over to the control thread ----
    tde::Engine engine_;
    double sr_ = 44100.0;
    std::atomic<float> want_{120.0f}, bpmNow_{120.0f}, driftRaw_{0.0f};
    std::atomic<float> base_{120.0f};                     // RELATIVE: the BASE in use (the current MPC sequence's)
    std::atomic<bool> relData_{true};                     // the unit of the published values (the Relative default)
    std::atomic<uint64_t> wantSeq_{0};
    std::atomic<bool> playing_{false};
    std::atomic<double> ppq_{0.0}, barBeats_{4.0};
    // marks and curve: the control thread edits the store copies and publishes one of 3 buffers (as driftMod)
    tde::Marks marksStore_;
    float curveStore_[tde::kMaxCurve];
    tde::Marks marksBuf_[3];
    float curveBuf_[3][tde::kMaxCurve] = {};
    // review TD-8 / TD-15: a triple buffer: the control thread fills back_ and swaps it into mid_ (flag kFresh); the
    // audio thread swaps front_ with mid_ when it is fresh. Each side owns its index; no buffer is written while read.
    static constexpr int kFresh = 4;
    bool relBuf_[3] = {true, true, true};
    bool storeRel_ = true;   // the unit of marksStore_ / curveStore_ (control thread)
    std::atomic<int> mid_{1};
    int back_ = 2;           // control thread
    int front_ = 0;          // audio thread
    void publish()
    {
        {
            std::lock_guard<std::mutex> l(dataM_);
            marksBuf_[back_] = marksStore_;
            std::memcpy(curveBuf_[back_], curveStore_, sizeof curveStore_);
            relBuf_[back_] = storeRel_;
        }
        back_ = mid_.exchange(back_ | kFresh, std::memory_order_acq_rel) & 3;
    }
    std::atomic<bool> quit_{false};
    std::thread ctl_;
#ifdef TD_DIAG
    struct DiagRec { double ppq; float bpm, out; bool have, playing; int frames; };
    static constexpr uint32_t kDiag = 16384;
    DiagRec diag_[kDiag];
    std::atomic<uint32_t> diagW_{0};
#endif
};

MPC_PLUGIN_ENTRY(TempoDrift)
