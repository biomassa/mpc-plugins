// driftLoop per-voice effects.
//
// Chain of one voice (after the engine: sample, amp envelope, pad attack / release):
//   Resonator (Rings models, DriftReso.h; makes the voice stereo) -> Filter (saturating state variable filter, Morph LP-BP-HP) -> Drive -> Crush -> SRR -> AM (Dirt Mix = dry/wet of
//   Drive..AM) -> Beads (granular, DriftBeads.h; rings out after the voice stops) -> level / pan -> tape delay (stereo, dry/wet) -> master -> the plugin's output.
// Each effect has an On switch; switching crossfades over 10 ms, and an effect that is Off costs nothing. When the
// voice turns off (release done) the effects fade out over 10 ms and stop; the delay's echoes ring out on their own
// (with Delay Off the loop gain is capped at 90 %, so the tail always dies; then the delay stops computing).
// Mono samples run the chain on one channel up to the pan.
//
// Audio thread only (except alloc()). No allocation, no locks.
#pragma once

#include "dsp/math.h"
#include "DriftReso.h"
#include "DriftBeads.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dfx {

using mpc::dsp::fastTanh;

constexpr float kPi = 3.14159265358979f;

// sin(2 pi t), t in turns (any value); polynomial, error < 2e-4
inline float sinTurn(float t)
{
    t -= std::floor(t);
    float x = t - 0.5f;                       // sin(2 pi t) = -sin(2 pi x)
    if (x > 0.25f) x = 0.5f - x;
    else if (x < -0.25f) x = -0.5f - x;
    const float y = 2.0f * kPi * x, y2 = y * y;
    return -(y * (1.0f - y2 * (1.0f / 6.0f - y2 * (1.0f / 120.0f - y2 * (1.0f / 5040.0f)))));
}

// A value that the host (automation, Q-Links) or driftLoop's MOD changes once per block: it moves linearly from
// the last block's value to the new one across the block, so a change makes no step (user 2026-12-16).
// at(i) depends only on the frame index, so a stage that skips frames stays right.
struct BlockRamp
{
    float prev = 0.0f, tgt = 0.0f, step = 0.0f;
    bool primed = false;
    void begin(float t, int n) { if (!primed) { prev = t; primed = true; } tgt = t; step = (t - prev) / (float)n; }
    float at(int i) const { return prev + step * (float)(i + 1); }
    void end() { prev = tgt; }
};

// one voice's settings, read once per block (plain values)
struct Settings
{
    bool on[7] = {};                 // Filter, Drive, Crush, SRR, AM, Delay, Resonator
    float morph = 0, cutoff = 20000, reso = 0, fdrive = 0;               // 0..1, Hz, 0..1, 0..1
    float drive = 0, dtone = 0, dirtMix = 1; int dtype = 0;              // 0..1, -1..1, 0..1, Soft/Hard/Fold
    float crush = 0, dither = 0, srr = 44100, jitter = 0;               // 0..1, 0..1, Hz, 0..1
    float amDepth = 0, amRate = 12; int amShape = 0;                  // 0..1, Hz (tracking applied), Sine/Square/Random
    float dTime = 350, dFb = 0.4f, dTone = 0, dMix = 0;                  // ms, 0..1.1, -1..1, 0..1
    float wow = 0.15f, flutter = 0.1f, sat = 0.3f; bool ping = false;
    float dWidth = 1.0f;             // stereo width of the echoes, 0 = mono .. 1 = as they are
    ResoSettings rs; float resoMix = 1.0f;      // resonator (the filter's Resonance is 'reso')
    BeadsSettings bs;                           // granular (Beads); its On is bs.on
};
enum { kFilt = 0, kDrv, kCrush, kSrr, kAm, kDly, kReso, kNumFx };

class Voice
{
public:
    static constexpr float kMaxDelayS = 2.0f;            // Dly Time range ends at 2 s
    static constexpr float kWowS = 0.008f, kFlutS = 0.0006f;

    // constructor / prepare (not the audio thread): the stereo delay line
    void alloc(double sr)
    {
        const int len = (int)((kMaxDelayS + kWowS + kFlutS) * sr) + 64;
        if (len == len_) return;
        dl_[0].assign((size_t)len, 0.0f);
        dl_[1].assign((size_t)len, 0.0f);
        len_ = len; w_ = 0; clearPos_ = len_; running_ = false; quiet_ = len_;
        reso_.init();
        beads_.alloc();
    }

    // audio thread (reset): states to zero; the delay line is cleared in pieces over the next blocks
    void reset()
    {
        for (int c = 0; c < 2; ++c) { ic1_[c] = ic2_[c] = tlp_[c] = hold_[c] = dlp_[c] = ddc_[c] = 0.0f; }
        for (float& r : ramp_) r = 0.0f;
        live_ = false; fade_ = 0.0f; srrPh_ = 1.0; amPh_ = 0.0; init_ = false;
        reso_.init();
        if (dirty_) { clearPos_ = 0; dirty_ = false; }
        running_ = false; quiet_ = len_;
        beads_.reset();
    }

    bool delayRunning() const { return running_; }
    // review DL-14: nothing to compute (no effect tail, no delay, no Beads tail, no line clearing): the caller may skip
    // process() for a voice that makes no sound; idleBlock keeps the master ramp where process() would have left it
    bool idle() const { return !live_ && !running_ && !beads_.busy() && clearPos_ >= len_; }
    void idleBlock(float master) { rMaster_.begin(master, 1); rMaster_.end(); }
    bool beadsBusy() const { return beads_.busy(); }

    // srcL/srcR: the voice before the effects (pad gain and envelope applied); gL/gR: level x pan per frame.
    // active: the engine made sound in this block. Adds the result x master to outL/outR.
    void process(const float* srcL, const float* srcR, const float* gL, const float* gR, bool stereo, bool active, int n,
                 const Settings& s, double sr, float master, float* outL, float* outR)
    {
        const float fsr = (float)sr;
        const float rstep = 1.0f / (0.010f * fsr);   // On / Off and voice-off fades: 10 ms
        if (!init_) { init_ = true; cut_ = std::log(std::max(20.0f, s.cutoff)); kSm_ = kOf(s.reso); tSm_ = s.dTime; wowSm_ = s.wow; flutSm_ = s.flutter; }
        rMaster_.begin(master, n);
        struct EndRamps { Voice& v; ~EndRamps() { v.endRamps(); } } endRamps{*this};   // every return: the ramps reach their targets

        // the delay line is being cleared (after a reset): a few pieces per block, the delay waits meanwhile
        if (clearPos_ < len_)
        {
            const int m = std::min(len_ - clearPos_, 8192);
            std::memset(dl_[0].data() + clearPos_, 0, sizeof(float) * (size_t)m);
            std::memset(dl_[1].data() + clearPos_, 0, sizeof(float) * (size_t)m);
            clearPos_ += m;
        }

        bool anyOn = false;
        for (int k = 0; k < kNumFx; ++k) if (k != kDly) anyOn = anyOn || s.on[k] || ramp_[k] > 0.0f;
        // voice-level fade: on while the engine sounds; 10 ms down after it stopped (a ringing filter fades too)
        if (active) { live_ = anyOn; fade_ = 1.0f; }
        const bool fxRun = anyOn && (active || (live_ && fade_ > 0.0f));
        const bool dlyWanted = s.on[kDly] || ramp_[kDly] > 0.0f;
        // review DL-15: the delay starts only with sound to delay (a delay left On on a silent voice computed silence)
        if (dlyWanted && active && clearPos_ >= len_ && !running_) { running_ = true; quiet_ = 0; tSm_ = s.dTime; }
        const bool dlyRun = running_ && clearPos_ >= len_;
        // Beads (after AM, before level / pan): block based, so the frame loop splits around it while it is needed
        const bool beadsCall = beads_.busy() || (s.bs.on && active);

        if (!fxRun && !dlyRun && !beadsCall)
        {
            if (!active) { if (live_) { resetChain(); live_ = false; } return; }
            for (int i = 0; i < n; ++i)
            {
                const float mg = rMaster_.at(i);
                outL[i] += srcL[i] * gL[i] * mg;
                if (outR) outR[i] += srcR[i] * gR[i] * mg;
            }
            return;
        }

        // ---- per block: targets ----
        // resonator (first in the chain): a block at a time (Rings' models are block based); it makes the voice stereo
        const bool resoRun = fxRun && (s.on[kReso] || ramp_[kReso] > 0.0f);
        if (resoRun)
        {
            for (int i = 0; i < n; ++i) exc_[i] = stereo ? 0.5f * (srcL[i] + srcR[i]) : srcL[i];
            reso_.process(exc_, resL_, resR_, n, s.rs);
        }
        const int nch = (stereo || resoRun) ? 2 : 1;
        rResoMix_.begin(s.resoMix, n);
        // filter
        const float cutT = std::log(std::min(std::max(20.0f, s.cutoff), 0.45f * fsr));
        const float kT = kOf(s.reso);
        const float sm16 = 1.0f - std::exp(-16.0f / (0.005f * fsr));   // control smoothing, 5 ms (every 16 frames)
        rFd_.begin(s.fdrive, n);
        rMorph_.begin(s.morph, n);
        // drive: gain 1-40x, tilt around 1 kHz (highs +T/2 dB, lows -T/2 dB, T = +-12 dB)
        rG_.begin(std::pow(40.0f, s.drive), n);
        const float tA = 1.0f - std::exp(-2.0f * kPi * 1000.0f / fsr);
        const float tdb = s.dtone * 12.0f;
        rGHi_.begin(std::pow(10.0f, tdb / 40.0f), n); rGLo_.begin(std::pow(10.0f, -tdb / 40.0f), n);
        // crush: 16 -> 1 bit, continuous; dither TPDF 0-1 LSB
        const float bits = 16.0f - 15.0f * s.crush;
        rQ_.begin(std::exp2(1.0f - bits), n);
        // SRR: hold rate, jitter = each hold length x (1 +- jitter)
        const double srrInc = std::min(1.0, (double)s.srr / sr);
        // AM
        const double amInc = std::min((double)s.amRate, 20000.0) / sr;
        rDirt_.begin(s.dirtMix, n);
        rAmD_.begin(s.amDepth, n);
        const bool dirtOn = s.on[kDrv] || s.on[kCrush] || s.on[kSrr] || s.on[kAm] || ramp_[kDrv] > 0 || ramp_[kCrush] > 0 || ramp_[kSrr] > 0 || ramp_[kAm] > 0;
        // delay
        const float glide = 1.0f - std::exp(-1.0f / (0.1f * fsr));    // Dly Time follows in ~0.3 s (tape glide)
        float toneA = 0.0f; int toneMode = 0;
        if (s.dTone < -0.001f) { toneMode = -1; const float fc = 18000.0f * std::pow(1000.0f / 18000.0f, -s.dTone); toneA = 1.0f - std::exp(-2.0f * kPi * fc / fsr); }
        else if (s.dTone > 0.001f) { toneMode = 1; const float fc = 20.0f * std::pow(1000.0f / 20.0f, s.dTone); toneA = 1.0f - std::exp(-2.0f * kPi * fc / fsr); }
        rToneA_.begin(toneA, n);   // the coefficient glides; the LP / HP switch at the middle stays a switch
        const float dcA = 2.0f * kPi * 5.0f / fsr;
        rSat_.begin(0.5f + 2.5f * s.sat, n); rSatInv_.begin(1.0f / (0.5f + 2.5f * s.sat), n);
        rFbOn_.begin(s.dFb, n); rFbOff_.begin(std::min(s.dFb, 0.9f), n);
        rMix_.begin(s.dMix, n);
        rWidth_.begin(s.dWidth, n);
        const float wfA = 1.0f - std::exp(-1.0f / (0.050f * fsr));   // Wow / Flutter depth: 50 ms (user 2026-12-16)
        const float sideA = 1.0f - std::exp(-1.0f / (0.010f * fsr));   // ping-pong start side follows the pan (10 ms)

        float peakW = 0.0f;
        ctl_ = 0;   // filter coefficients at the first frame of every block (a filter just switched On is right at once)
        // pre: resonator .. AM of frame i into y[2]
        auto pre = [&](int i, float* y)
        {
            for (int k = 0; k < kNumFx; ++k)
            {
                float& r = ramp_[k];
                if (s.on[k]) { if (r < 1.0f) r = std::min(1.0f, r + rstep); }
                else if (r > 0.0f) r = std::max(0.0f, r - rstep);
            }
            if (!active && fxRun) fade_ = std::max(0.0f, fade_ - rstep);

            y[0] = srcL[i]; y[1] = stereo ? srcR[i] : srcL[i];
            dsend_[i] = ramp_[kDly];
            if (resoRun)
            {
                const float r = ramp_[kReso], resoMix = rResoMix_.at(i);
                y[0] += ((y[0] * (1.0f - resoMix) + resL_[i] * resoMix) - y[0]) * r;
                y[1] += ((y[1] * (1.0f - resoMix) + resR_[i] * resoMix) - y[1]) * r;
            }
            if (fxRun)
            {
                // filter coefficients every 16 frames (smoothed cutoff and damping)
                // review DL-22: only while the filter sounds (tan + exp); off, the smoothed values sit at their targets, and
                // the first frame on computes them at once
                const bool fltOn = s.on[kFilt] || ramp_[kFilt] > 0.0f;
                if (!fltOn) { cut_ = cutT; kSm_ = kT; coefOk_ = false; }
                else if ((ctl_++ & 15) == 0 || !coefOk_)
                {
                    coefOk_ = true;
                    cut_ += (cutT - cut_) * sm16;
                    kSm_ += (kT - kSm_) * sm16;
                    const float g = std::tan(kPi * std::exp(cut_) / fsr);
                    a1_ = 1.0f / (1.0f + g * (g + kSm_)); a2_ = g * a1_; a3_ = g * a2_;
                }
                // shared per frame: SRR hold clock, AM oscillator
                bool take = false;
                if (ramp_[kSrr] > 0.0f)
                {
                    srrPh_ += srrInc * jit_;
                    if (srrPh_ >= 1.0) { srrPh_ -= std::floor(srrPh_); take = true; const float f = 1.0f + s.jitter * (2.0f * rnd() - 1.0f); jit_ = 1.0 / std::max(0.05f, f); }
                }
                float amU = 1.0f;
                if (ramp_[kAm] > 0.0f)
                {
                    amPh_ += amInc;
                    if (amPh_ >= 1.0) { amPh_ -= std::floor(amPh_); amRnd_ = rnd(); }
                    const float ph = (float)amPh_;
                    amU = s.amShape == 0 ? 0.5f + 0.5f * sinTurn(ph) : s.amShape == 1 ? (ph < 0.5f ? 1.0f : 0.0f) : amRnd_;
                }
                const float amD = rAmD_.at(i), amG = 1.0f - amD + amD * amU;
                const float q = rQ_.at(i), qInv = 1.0f / q;   // the inverse from the same step (separate ramps would change the level)
                const float dth = s.dither * q;
                const float G = rG_.at(i), gHi = rGHi_.at(i), gLo = rGLo_.at(i), dirtMix = rDirt_.at(i), m = rMorph_.at(i);
                float dg = 1.0f, dgInv = 1.0f, fdw = 0.0f;
                if (ramp_[kFilt] > 0.0f) { const float fd = rFd_.at(i); dg = 1.0f + 7.0f * fd; dgInv = 1.0f / std::sqrt(dg); fdw = std::min(1.0f, fd * 10.0f); }
                const float d1 = (dth > 0.0f && ramp_[kCrush] > 0.0f) ? (rnd() + rnd() - 1.0f) * dth : 0.0f;   // same dither on both channels
                for (int c = 0; c < nch; ++c)
                {
                    float x = y[c];
                    if (ramp_[kFilt] > 0.0f)
                    {
                        float xi = x;
                        if (fdw > 0.0f) xi = x + (fastTanh(dg * x) * dgInv - x) * fdw;
                        const float v3 = xi - ic2_[c];
                        const float v1 = a1_ * ic1_[c] + a2_ * v3;
                        const float v2 = ic2_[c] + a2_ * ic1_[c] + a3_ * v3;
                        ic1_[c] = 2.0f * v1 - ic1_[c];
                        ic2_[c] = 2.0f * v2 - ic2_[c];
                        ic1_[c] = 1.5f * fastTanh(ic1_[c] * (1.0f / 1.5f));   // saturating resonance path (saturating SVF)
                        const float lp = v2, bp = v1 * std::max(0.5f, kSm_), hp = xi - kSm_ * v1 - v2;
                        const float f = m < 0.5f ? lp + (bp - lp) * (2.0f * m) : bp + (hp - bp) * (2.0f * m - 1.0f);
                        x += (f - x) * ramp_[kFilt];
                    }
                    if (dirtOn)
                    {
                        float d = x;
                        if (ramp_[kDrv] > 0.0f)
                        {
                            const float u = G * d;
                            float sh = s.dtype == 0 ? fastTanh(u) : s.dtype == 1 ? std::max(-1.0f, std::min(1.0f, u)) : sinTurn(0.25f * u);
                            tlp_[c] += tA * (sh - tlp_[c]);
                            sh = tlp_[c] * gLo + (sh - tlp_[c]) * gHi;
                            d += (sh - d) * ramp_[kDrv];
                        }
                        if (ramp_[kCrush] > 0.0f)
                        {
                            const float cq = std::floor(d * qInv + 0.5f + d1 * qInv) * q;
                            d += (cq - d) * ramp_[kCrush];
                        }
                        if (ramp_[kSrr] > 0.0f)
                        {
                            if (take) hold_[c] = d;
                            d += (hold_[c] - d) * ramp_[kSrr];
                        }
                        if (ramp_[kAm] > 0.0f) d += (d * amG - d) * ramp_[kAm];
                        x += (d - x) * dirtMix;
                    }
                    y[c] = x * fade_;
                }
                if (nch == 1) y[1] = y[0];
            }
        };
        // post: level / pan, tape delay, output of frame i
        auto post = [&](int i, float y0, float y1)
        {
            const float yl = y0 * gL[i], yr = y1 * gR[i];
            float oL = yl, oR = yr;
            if (dlyRun)
            {
                tSm_ += (s.dTime - tSm_) * glide;
                wowSm_ += (s.wow - wowSm_) * wfA; flutSm_ += (s.flutter - flutSm_) * wfA;
                const float toneA = rToneA_.at(i), satDr = rSat_.at(i), satInv = rSatInv_.at(i), mix = rMix_.at(i);
                // wow (0.4-0.9 Hz) and flutter (5-9 Hz): rates drift to new random targets
                if (--drift_ <= 0) { drift_ = (int)(fsr * (0.4f + 0.6f * rnd())); wowT_ = 0.4f + 0.5f * rnd(); flutT_ = 5.0f + 4.0f * rnd(); }
                wowR_ += (wowT_ - wowR_) * 2e-5f; flutR_ += (flutT_ - flutR_) * 2e-5f;
                wowPh_ += wowR_ / fsr; if (wowPh_ >= 1.0f) wowPh_ -= 1.0f;
                flutPh_ += flutR_ / fsr; if (flutPh_ >= 1.0f) flutPh_ -= 1.0f;
                const float dly = tSm_ * 0.001f * fsr + (wowSm_ * kWowS * sinTurn(wowPh_) + flutSm_ * kFlutS * sinTurn(flutPh_)) * fsr;
                float rd[2];
                for (int c = 0; c < 2; ++c)
                {
                    float r = readHermite(c, dly);
                    if (toneMode < 0) { dlp_[c] += toneA * (r - dlp_[c]); r = dlp_[c]; }
                    else if (toneMode > 0) { dlp_[c] += toneA * (r - dlp_[c]); r = r - dlp_[c]; }
                    ddc_[c] += dcA * (r - ddc_[c]);
                    rd[c] = r - ddc_[c];
                }
                const float send = dsend_[i];
                const float fbOn = rFbOn_.at(i), fbOff = rFbOff_.at(i);
                const float fb = fbOff + (fbOn - fbOff) * send;
                float inL, inR;
                if (s.ping)
                {
                    // the first echo starts on the voice's side (right of centre = right, else left)
                    side_ += ((gR[i] > gL[i] + 1e-4f ? 1.0f : 0.0f) - side_) * sideA;
                    const float mono = (yl + yr) * 0.70710678f * send;
                    inL = mono * (1.0f - side_); inR = mono * side_;
                }
                else { inL = yl * send; inR = yr * send; }
                const float wL = fastTanh((inL + fb * (s.ping ? rd[1] : rd[0])) * satDr) * satInv;
                const float wR = fastTanh((inR + fb * (s.ping ? rd[0] : rd[1])) * satDr) * satInv;
                dl_[0][(size_t)w_] = wL; dl_[1][(size_t)w_] = wR;
                if (++w_ >= len_) w_ = 0;
                peakW = std::max(peakW, std::max(std::fabs(wL), std::fabs(wR)));
                const float dry = 1.0f - mix * send;
                // Dly Width: mid / side of the echoes, 0 = mono, 1 = as they are
                const float mid = 0.5f * (rd[0] + rd[1]), sd = 0.5f * (rd[0] - rd[1]) * rWidth_.at(i);
                oL = yl * dry + (mid + sd) * mix;
                oR = yr * dry + (mid - sd) * mix;
            }
            const float mg = rMaster_.at(i);
            outL[i] += oL * mg;
            if (outR) outR[i] += oR * mg;
        };
        if (!beadsCall)
            for (int i = 0; i < n; ++i) { float y[2]; pre(i, y); post(i, y[0], y[1]); }
        else
        {
            for (int i = 0; i < n; ++i) { float y[2]; pre(i, y); bL_[i] = y[0]; bR_[i] = y[1]; }
            beads_.process(bL_, bR_, n, active, s.bs);
            for (int i = 0; i < n; ++i) post(i, bL_[i], bR_[i]);
        }
        if (fxRun && !active && fade_ <= 0.0f) { resetChain(); live_ = false; }
        if (dlyRun)
        {
            dirty_ = true;
            // stop when Off, faded and the whole line is below -90 dB; the rest is cleared over the next blocks
            quiet_ = peakW < 3e-5f ? quiet_ + n : 0;
            // stop when Off and faded, or when the voice is silent (review DL-15), once the line is quiet
            if (((!s.on[kDly] && ramp_[kDly] <= 0.0f) || !active) && quiet_ >= len_) { running_ = false; clearPos_ = 0; dirty_ = false; }
        }
    }

    // the ramps reach their targets at the end of every block (also when a stage did not run)
    void endRamps()
    {
        for (BlockRamp* r : {&rMaster_, &rResoMix_, &rFd_, &rMorph_, &rG_, &rGHi_, &rGLo_, &rQ_, &rDirt_, &rAmD_,
                             &rToneA_, &rSat_, &rSatInv_, &rFbOn_, &rFbOff_, &rMix_, &rWidth_}) r->end();
    }
private:
    static float kOf(float reso)   // damping: 2 (no resonance) .. slightly negative near the top (self-oscillation)
    {
        const float r = std::max(0.0f, std::min(1.0f, reso));
        return 2.0f * std::pow(1.0f - r, 1.3f) - 0.08f * std::pow(r, 6.0f);
    }
    void resetChain()
    {
        for (int c = 0; c < 2; ++c) { ic1_[c] = ic2_[c] = tlp_[c] = hold_[c] = 0.0f; }
        srrPh_ = 1.0;
        reso_.clear();   // the resonance stops with the voice's other effects (10 ms fade before)
    }
public:
    // read index of a delay of d frames behind write index w in a line of len frames: 0 <= i1 < len, 0 <= f < 1
    static void hermiteIndex(int w, float d, int len, int& i1, float& f)
    {
        double pos = (double)w - (double)d;   // was float: len - 0.0001 rounded to len -> a read past the end (NaN)
        while (pos < 0.0) pos += (double)len;
        i1 = (int)pos;
        f = (float)(pos - (double)i1);
        if (i1 >= len) { i1 -= len; }
        if (i1 < 0) { i1 = 0; f = 0.0f; }
    }
private:
    float readHermite(int c, float d) const
    {
        int i1; float f;
        hermiteIndex(w_, d, len_, i1, f);
        const float* b = dl_[c].data();
        const int i0 = i1 == 0 ? len_ - 1 : i1 - 1;
        const int i2 = i1 + 1 >= len_ ? i1 + 1 - len_ : i1 + 1;
        const int i3 = i2 + 1 >= len_ ? i2 + 1 - len_ : i2 + 1;
        const float y0 = b[i0], y1 = b[i1], y2 = b[i2], y3 = b[i3];
        const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * f + c2) * f + c1) * f + y1;
    }
    float rnd()   // 0..1
    {
        rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
        return (float)(rng_ & 0xFFFFFF) / 16777216.0f;
    }

    float ramp_[kNumFx] = {};
    Reso reso_;
    float exc_[Reso::kMaxN] = {}, resL_[Reso::kMaxN] = {}, resR_[Reso::kMaxN] = {};
    Beads beads_;
    float bL_[Reso::kMaxN] = {}, bR_[Reso::kMaxN] = {}, dsend_[Reso::kMaxN] = {};
    bool init_ = false, live_ = false;
    float fade_ = 0.0f;
    uint32_t ctl_ = 0, rng_ = 0x2545F491u;
    // filter
    float ic1_[2] = {}, ic2_[2] = {}, cut_ = 0.0f, kSm_ = 2.0f, a1_ = 1.0f, a2_ = 0.0f, a3_ = 0.0f;
    bool coefOk_ = false;   // review DL-22: a1_..a3_ belong to the current cut_ / kSm_
    // dirt
    float tlp_[2] = {}, hold_[2] = {}, amRnd_ = 0.5f;
    double srrPh_ = 1.0, jit_ = 1.0, amPh_ = 0.0;
    // delay
    std::vector<float> dl_[2];
    int len_ = 0, w_ = 0, clearPos_ = 0, quiet_ = 0, drift_ = 0;
    bool running_ = false, dirty_ = false;
    float tSm_ = 350.0f, dlp_[2] = {}, ddc_[2] = {}, side_ = 0.0f;
    float wowPh_ = 0.0f, flutPh_ = 0.0f, wowR_ = 0.6f, flutR_ = 7.0f, wowT_ = 0.6f, flutT_ = 7.0f;
    float wowSm_ = 0.15f, flutSm_ = 0.1f;   // Wow / Flutter depth after the 50 ms smoothing
    // per-block ramps (see BlockRamp)
    BlockRamp rMaster_, rResoMix_, rFd_, rMorph_, rG_, rGHi_, rGLo_, rQ_, rDirt_, rAmD_,
              rToneA_, rSat_, rSatInv_, rFbOn_, rFbOff_, rMix_, rWidth_;
};

} // namespace dfx
