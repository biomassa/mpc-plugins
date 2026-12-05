// touchProbe: a test plugin (no sound) that measures touch on the MPC screen.
//
// The TOUCH page has one invisible XYPad over a large area. Its two handles use the
// ResetOnGestureEnd modifier: the MPC itself returns both values to their defaults (0, 0)
// when the finger lifts. So the plugin gets a real press, drag and release.
//
//   host sets Touch X / Touch Y  ->  parameterChanged() (host thread): time stamp into a ring
//   worker thread (2 ms)         ->  press / drag / release state, counters, the bar, the log
//
// Display: a dot at the finger, and a bar from the press point to the finger, drawn from
// 11 pieces of 1, 2, 4 ... 1024 px (exact length in pixels). The log /tmp/touchprobe.log (RAM)
// has each raw value with a time stamp, for measurement over SSH.
//
// 1.2: AIM page (touch accuracy, tap wobble, double-tap timing): 15 targets in the SEQ roll area
// (x 70-950, y 88-628), 5 single taps and 2 double taps each; an amber ring shows the next target;
// no dot at the finger. MULTI page (pinch topology): the roll area split into 2 x 2 tiles, each its
// own ResetOnGestureEnd XYPad, over one large pad of the whole area. All events go to the log.
#include "mpc_plugin.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

enum ParamIndex
{
    kVolume = 0,                 // parameter 0: harmless (the host nudges it on load)
    kTouchX, kTouchY,            // the touch surface (ResetOnGestureEnd, default 0)
    kState, kPresses, kReleases, kMoves, kRate, kLastX, kLastY,
    kDotX, kDotY,                // the dot at the finger
    kPiece0,                     // 11 bar pieces: x of each
    // 1.1: a second touch area (multi-touch test)
    kTouchX2 = kPiece0 + 11, kTouchY2, kState2, kPresses2, kDot2X, kDot2Y,
    kPieceY0,                    // y of each bar piece: 0.5 shown, 0 parked in the masked strip below
    // 1.2: AIM page
    kAimTX = kPieceY0 + 11, kAimTY,  // touch over the whole tab (ResetOnGestureEnd)
    kRingX, kRingY,              // the amber ring on the next target
    kAimInfo,                    // step 0 .. kAimSteps: "T 4/15  TAP 2/5"
    // 1.2: MULTI page
    kBigTX, kBigTY,              // the large pad under the tiles
    kTileTX0,                    // 4 tiles x (x, y)
    kDotX0 = kTileTX0 + 8,       // 5 dots x (x, y): tiles 0-3, then the large pad
    kNumParams = kDotX0 + 10
};

// geometry of the touch area (must match ui/make_skin.py)
constexpr float kW = 600;       // px (area 1)

// 1.2 geometry (must match skin/make_skin.py): the SEQ roll area of scalaSeq / percSeq
constexpr float kRX = 70, kRY = 88, kRW = 880, kRH = 540;   // tab coordinates (y down)
constexpr float kTabW = 1280, kTabH = 628;
constexpr int kTargets = 15, kSingles = 5, kDoubles = 2, kPerTarget = kSingles + kDoubles;
constexpr int kAimSteps = kTargets * kPerTarget;
constexpr float kRingSize = 48, kDotSize = 16;
constexpr float kPark = 100;   // ring and dot pads reach this far below the tab; value 0 parks the picture there (clipped)
inline float targetX(int t) { return kRX + kRW * ((t % 5) + 0.5f) / 5; }
inline float targetY(int t) { return kRY + kRH * ((t / 5) + 0.5f) / 3; }
// pad value -> pixel from the pad's left / bottom edge (2 px puck: centre = 1 + v * (pad - 2))
inline float padPx(float v, float pad) { return 1.0f + v * (pad - 2.0f); }
// wanted centre (px from the pad's left / bottom edge) -> value for a picture of the given size
inline float padPos(float centre, float size, float pad) { return std::max(0.0f, std::min(1.0f, (centre - size * 0.5f) / (pad - size))); }

double nowMs()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

class TouchProbe : public mpc::Plugin
{
public:
    TouchProbe() : mpc::Plugin(makeInfo())
    {
        addParam(mpc::floatParam("volume",   "Volume",   -40, 6, -6, "dB", 1));
        addParam(mpc::floatParam("touchx",   "Touch X",  0, 1, 0, "", 4));
        addParam(mpc::floatParam("touchy",   "Touch Y",  0, 1, 0, "", 4));
        addParam(mpc::choiceParam("state",   "State",    {"up", "DOWN"}, 0));
        addParam(mpc::intParam   ("presses", "Presses",  0, 100000, 0));
        addParam(mpc::intParam   ("releases","Releases", 0, 100000, 0));
        addParam(mpc::intParam   ("moves",   "Moves",    0, 1000000, 0));
        addParam(mpc::floatParam ("rate",    "Events/s", 0, 1000, 0, "/s", 0));
        addParam(mpc::floatParam ("lastx",   "Last X",   0, 1, 0, "", 4));
        addParam(mpc::floatParam ("lasty",   "Last Y",   0, 1, 0, "", 4));
        addParam(mpc::floatParam ("dotx",    "Dot X",    0, 1, 1, "", 4));
        addParam(mpc::floatParam ("doty",    "Dot Y",    0, 1, 0, "", 4));
        for (int k = 0; k < 11; ++k)
            addParam(mpc::floatParam(("piece" + std::to_string(k)).c_str(), ("Piece " + std::to_string(k)).c_str(), 0, 1, 1, "", 4));
        addParam(mpc::floatParam("touchx2",  "Touch X 2", 0, 1, 0, "", 4));
        addParam(mpc::floatParam("touchy2",  "Touch Y 2", 0, 1, 0, "", 4));
        addParam(mpc::choiceParam("state2",  "State 2",   {"up", "DOWN"}, 0));
        addParam(mpc::intParam   ("presses2","Presses 2", 0, 100000, 0));
        addParam(mpc::floatParam ("dot2x",   "Dot 2 X",   0, 1, 1, "", 4));
        addParam(mpc::floatParam ("dot2y",   "Dot 2 Y",   0, 1, 0, "", 4));
        for (int k = 0; k < 11; ++k)
            addParam(mpc::floatParam(("piecey" + std::to_string(k)).c_str(), ("Piece Y " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        // 1.2
        addParam(mpc::floatParam("aimx", "Aim X", 0, 1, 0, "", 4));
        addParam(mpc::floatParam("aimy", "Aim Y", 0, 1, 0, "", 4));
        addParam(mpc::floatParam("ringx", "Ring X", 0, 1, 0, "", 4));
        addParam(mpc::floatParam("ringy", "Ring Y", 0, 1, 0, "", 4));
        addParam(mpc::intParam("aiminfo", "Aim", 0, kAimSteps, 0));
        addParam(mpc::floatParam("bigx", "Big X", 0, 1, 0, "", 4));
        addParam(mpc::floatParam("bigy", "Big Y", 0, 1, 0, "", 4));
        for (int k = 0; k < 4; ++k)
        {
            addParam(mpc::floatParam(("tilex" + std::to_string(k)).c_str(), ("Tile X " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
            addParam(mpc::floatParam(("tiley" + std::to_string(k)).c_str(), ("Tile Y " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        }
        for (int k = 0; k < 5; ++k)
        {
            addParam(mpc::floatParam(("mdotx" + std::to_string(k)).c_str(), ("MDot X " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
            addParam(mpc::floatParam(("mdoty" + std::to_string(k)).c_str(), ("MDot Y " + std::to_string(k)).c_str(), 0, 1, 0, "", 4));
        }
        if (numParams() != kNumParams) std::abort();
        worker_ = std::thread([this] { workerLoop(); });
    }

    ~TouchProbe() override
    {
        quit_.store(true);
        if (worker_.joinable()) worker_.join();
    }

    void process(mpc::ProcessContext& ctx) override
    {
        for (int c = 0; c < ctx.numOutputs; ++c)
            for (int i = 0; i < ctx.numFrames; ++i) ctx.outputs[c][i] = 0.0f;
    }

    // host thread: record the raw touch values with a time stamp (no work here)
    void parameterChanged(int index, float plain) override
    {
        if (index != kTouchX && index != kTouchY && index != kTouchX2 && index != kTouchY2
            && !(index >= kAimTX && index <= kAimTY) && !(index >= kBigTX && index < kTileTX0 + 8)) return;
        const uint32_t w = ringW_.load(std::memory_order_relaxed);
        ring_[w & (kRing - 1)] = {nowMs(), index, plain};
        ringW_.store(w + 1, std::memory_order_release);
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        char b[32];
        if (index == kRate) { std::snprintf(b, sizeof b, "%.0f/s", plain); out = b; return true; }
        if (index == kAimInfo)
        {
            const int s = (int)std::lround(plain);
            if (s >= kAimSteps) { out = "DONE"; return true; }
            const int t = s / kPerTarget, k = s % kPerTarget;
            if (k < kSingles) std::snprintf(b, sizeof b, "T %d/%d  TAP %d/%d", t + 1, kTargets, k + 1, kSingles);
            else std::snprintf(b, sizeof b, "T %d/%d  DOUBLE %d/%d", t + 1, kTargets, k - kSingles + 1, kDoubles);
            out = b;
            return true;
        }
        return false;
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "touchProbe";
        info.vendor = "blackdingus";
        info.uniqueId = MPC_FOURCC('B', 'o', 'I', 'h');
        info.version = 1200;
        info.isInstrument = true;
        info.numInputs = 0;
        info.numOutputs = 2;
        info.tailSamples = 0;
        return info;
    }

    struct Ev { double t; int idx; float v; };
    static constexpr uint32_t kRing = 4096;
    Ev ring_[kRing];
    std::atomic<uint32_t> ringW_{0};
    uint32_t ringR_ = 0;
    std::atomic<bool> quit_{false};
    std::thread worker_;

    void show(int i, float plain)
    {
        const float n = param(i).toNormalised(plain);
        if (getNormalised(i) == n) return;
        setNormalised(i, n);
        notifyHostParameterChanged(i);
    }

    // bar from pixel a to pixel b (a <= b) in the touch area, from binary pieces
    void showBar(float a, float b)
    {
        int len = (int)std::lround(b - a);
        float x = a;
        for (int k = 10; k >= 0; --k)
        {
            const int w = 1 << k;
            if (len >= w)
            {
                show(kPiece0 + k, std::max(0.0f, std::min(1.0f, x / kW)));   // pad width kW + w: left edge = v * kW
                show(kPieceY0 + k, 0.5f);
                x += w; len -= w;
            }
            else show(kPieceY0 + k, 0.0f);   // parked in the strip below the area (under the mask)
        }
    }

    // ===== 1.2: AIM and MULTI (worker thread) ======================================================
    struct Pad { float x = 0, y = 0; bool down = false; double t0 = 0; float px0 = 0, py0 = 0, px = 0, py = 0, maxMove = 0; };
    Pad aim_, big_, tile_[4];
    int aimStep_ = 0, aimPressInStep_ = 0;
    double lastAimDown_ = -1.0;   // -1: no press yet
    bool newDirty_ = true;
    double lastNotify2_ = 0;

    // pad index: 0 aim, 1 big, 2-5 tiles; geometry of each pad in tab px (y down)
    static void padRect(int pad, float& x, float& y, float& w, float& h)
    {
        if (pad == 0) { x = 0; y = 0; w = kTabW; h = kTabH; return; }
        if (pad == 1) { x = kRX; y = kRY; w = kRW; h = kRH; return; }
        const int k = pad - 2;
        w = kRW / 2; h = kRH / 2; x = kRX + (k % 2) * w; y = kRY + (k / 2) * h;   // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    }
    Pad& padOf(int pad) { return pad == 0 ? aim_ : pad == 1 ? big_ : tile_[pad - 2]; }

    void handleNew(const Ev& e, FILE* log)
    {
        int pad; bool isX;
        if (e.idx == kAimTX || e.idx == kAimTY) { pad = 0; isX = e.idx == kAimTX; }
        else if (e.idx == kBigTX || e.idx == kBigTY) { pad = 1; isX = e.idx == kBigTX; }
        else { pad = 2 + (e.idx - kTileTX0) / 2; isX = ((e.idx - kTileTX0) % 2) == 0; }
        Pad& p = padOf(pad);
        if (isX) p.x = e.v; else p.y = e.v;
        static const char* names[6] = {"aim", "big", "tile0", "tile1", "tile2", "tile3"};
        if (log) std::fprintf(log, "%.3f %s %c %.5f\n", e.t, names[pad], isX ? 'x' : 'y', e.v);
        float rx, ry, rw, rh;
        padRect(pad, rx, ry, rw, rh);
        const bool rest = p.x == 0.0f && p.y == 0.0f, both = p.x != 0.0f && p.y != 0.0f;
        const float px = rx + padPx(p.x, rw), py = ry + rh - padPx(p.y, rh);   // tab px, y down
        if (!p.down && both)
        {
            p.down = true; p.t0 = e.t; p.px0 = p.px = px; p.py0 = p.py = py; p.maxMove = 0;
            if (log)
            {
                std::fprintf(log, "%.3f DOWN %s %.1f %.1f", e.t, names[pad], px, py);
                if (pad == 0 && aimStep_ < kAimSteps)
                {
                    const int t = aimStep_ / kPerTarget, k = aimStep_ % kPerTarget;
                    std::fprintf(log, " target %d (%.1f %.1f) %s %d press %d dx %.1f dy %.1f since_last_down ",
                                 t + 1, targetX(t), targetY(t), k < kSingles ? "single" : "double", k < kSingles ? k + 1 : k - kSingles + 1,
                                 aimPressInStep_ + 1, px - targetX(t), py - targetY(t));
                    if (lastAimDown_ < 0) std::fprintf(log, "-");
                    else std::fprintf(log, "%.1f ms", e.t - lastAimDown_);
                }
                int downs = 0;
                for (int q = 1; q < 6; ++q) if (padOf(q).down) ++downs;
                if (pad >= 1) std::fprintf(log, " (multi pads down: %d)", downs);
                std::fprintf(log, "\n");
            }
            if (pad == 0) lastAimDown_ = e.t;
            newDirty_ = true;
            return;
        }
        if (p.down && rest)
        {
            p.down = false;
            if (log) std::fprintf(log, "%.3f UP %s dur %.1f ms move %.1f px end %.1f %.1f\n", e.t, names[pad], e.t - p.t0, p.maxMove, p.px, p.py);
            if (pad == 0 && aimStep_ < kAimSteps)
            {
                const int k = aimStep_ % kPerTarget;
                ++aimPressInStep_;
                if (k < kSingles || aimPressInStep_ >= 2) { ++aimStep_; aimPressInStep_ = 0; }
                if (aimStep_ >= kAimSteps && log) std::fprintf(log, "%.3f AIM DONE\n", e.t);
            }
            newDirty_ = true;
            return;
        }
        if (p.down && both)
        {
            p.px = px; p.py = py;
            p.maxMove = std::max(p.maxMove, std::hypot(px - p.px0, py - p.py0));
            newDirty_ = true;
        }
    }

    void showNew()
    {
        show(kAimInfo, (float)aimStep_);
        const int t = std::min(aimStep_, kAimSteps - 1) / kPerTarget;
        show(kRingX, aimStep_ < kAimSteps ? padPos(targetX(t), kRingSize, kTabW) : 0.0f);
        show(kRingY, aimStep_ < kAimSteps ? padPos(kTabH + kPark - targetY(t), kRingSize, kTabH + kPark) : 0.0f);
        // dots of the MULTI page (in the roll area; value 0 parks a dot below the tab, where it is clipped)
        for (int q = 0; q < 5; ++q)
        {
            const Pad& p = q < 4 ? tile_[q] : big_;
            const bool on = p.down;
            show(kDotX0 + 2 * q, on ? padPos(p.px - kRX, kDotSize, kRW) : 0.0f);
            show(kDotX0 + 2 * q + 1, on ? padPos(kRY + kRH + kPark - p.py, kDotSize, kRH + kPark) : 0.0f);
        }
    }

    void workerLoop()
    {
        const char* logPath = std::getenv("TOUCHPROBE_LOG");   // 1.2: test runs on a computer write elsewhere
        FILE* log = std::fopen(logPath ? logPath : "/tmp/touchprobe.log", "w");
        float x = 0, y = 0, lx = 0, ly = 0, startX = 0;
        float x2 = 0, y2 = 0, l2x = 0, l2y = 0;
        bool down2 = false;
        int presses2 = 0;
        bool down = false;
        int presses = 0, releases = 0, moves = 0;
        double rateT0 = nowMs(), lastNotify = 0;
        int rateN = 0;
        bool dirty = true;
        while (!quit_.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const uint32_t w = ringW_.load(std::memory_order_acquire);
            for (; ringR_ != w; ++ringR_)
            {
                const Ev& e = ring_[ringR_ & (kRing - 1)];
                if (e.idx >= kAimTX) { handleNew(e, log); dirty = true; continue; }
                if (e.idx == kTouchX2 || e.idx == kTouchY2)
                {
                    if (e.idx == kTouchX2) x2 = e.v; else y2 = e.v;
                    if (log) std::fprintf(log, "%.3f %s %.5f\n", e.t, e.idx == kTouchX2 ? "x2" : "y2", e.v);
                    const bool rest2 = (x2 == 0.0f && y2 == 0.0f);
                    if (!down2 && !rest2) { down2 = true; ++presses2; if (log) std::fprintf(log, "%.3f DOWN2 (area 1 %s)\n", e.t, down ? "down" : "up"); }
                    else if (down2 && rest2) { down2 = false; if (log) std::fprintf(log, "%.3f UP2\n", e.t); }
                    if (x2 != 0.0f && y2 != 0.0f) { l2x = x2; l2y = y2; }
                    dirty = true;
                    continue;
                }
                if (e.idx == kTouchX) x = e.v; else y = e.v;
                ++rateN;
                if (log) std::fprintf(log, "%.3f %c %.5f\n", e.t, e.idx == kTouchX ? 'x' : 'y', e.v);
                const bool atRest = (x == 0.0f && y == 0.0f);
                if (!down && !atRest)
                {
                    down = true; ++presses; startX = x;
                    if (log && down2) std::fprintf(log, "%.3f (area 2 is down: two fingers)\n", e.t);
                    if (x == 0.0f || y == 0.0f) startX = -1;   // the second axis has not arrived yet
                    if (log) std::fprintf(log, "%.3f DOWN %.5f %.5f\n", e.t, x, y);
                }
                else if (down && atRest)
                {
                    down = false; ++releases;
                    if (log) std::fprintf(log, "%.3f UP\n", e.t);
                }
                else if (down && x != 0.0f && y != 0.0f) ++moves;   // one axis at 0 = the lift has begun
                if (x != 0.0f && y != 0.0f) { lx = x; ly = y; }
                dirty = true;
            }
            const double t = nowMs();
            if (t - rateT0 >= 500) { show(kRate, rateN * 1000.0f / (float)(t - rateT0)); rateN = 0; rateT0 = t; }
            // display at most every 16 ms
            if (dirty && t - lastNotify >= 16)
            {
                dirty = false; lastNotify = t;
                show(kState, down ? 1.0f : 0.0f);
                show(kPresses, (float)presses);
                show(kReleases, (float)releases);
                show(kMoves, (float)moves);
                if (down && lx > 0)
                {
                    if (startX < 0) startX = lx;
                    show(kLastX, lx); show(kLastY, ly);
                    show(kDotX, lx); show(kDotY, ly);
                    const float a = std::min(startX, lx) * kW, b = std::max(startX, lx) * kW;
                    showBar(a, b);
                }
                if (!down) lx = ly = 0;
                show(kState2, down2 ? 1.0f : 0.0f);
                show(kPresses2, (float)presses2);
                if (down2 && l2x > 0) { show(kDot2X, l2x); show(kDot2Y, l2y); }
                if (log) std::fflush(log);
            }
            if (newDirty_ && t - lastNotify2_ >= 16) { newDirty_ = false; lastNotify2_ = t; showNew(); if (log) std::fflush(log); }
        }
        if (log) std::fclose(log);
    }
};

MPC_PLUGIN_ENTRY(TouchProbe)
