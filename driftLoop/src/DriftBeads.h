// driftLoop: granular effect from Mutable Instruments Beads (MIT, third_party/mutable-instruments/beads), one per voice.
//
// Place in the voice's chain: after AM, before level / pan (DriftFx.h).
//   in (44.1 kHz) -> resample to the Media rate (Dirty tape 24 kHz, Vintage 32 kHz, Clean tape / Digital 48 kHz)
//   -> Beads' granular part in blocks of 32 frames (grains only: Processor::ProcessWet; Dirty tape adds wow / flutter)
//   -> resample back to 44.1 kHz -> dry / wet with Beads' law, but the dry at 1.0 at Mix 0 (Beads: 0.75; the dry is the clean input,
//   not delayed)
//   -> Beads' pre-reverb limiter -> Beads' reverb -> Beads' output limiter (all at 44.1 kHz).
// The grains are about 3 ms late (resampling + the 32-frame blocks); the dry is on time.
//
// Running: BEADS On and the voice sounds. After the voice stops, Beads rings out until the input and the output were
// below -90 dB for the whole buffer length (4-33 s, by Media and Beads Out), then it stops and costs nothing. Freeze
// keeps it running. Off: a 10 ms crossfade to the dry, then it stops. A Media or Beads Out change: a 10 ms fade to the
// dry, the buffer is cleared (in pieces, 64 KB per block), then Beads starts again in the new mode.
//
// alloc(): constructor only (allocates 768 KB + 64 KB and the resampler tables). Everything else: audio thread, no
// allocation, no locks.
#pragma once

#include "beads/dsp/processor.h"
#include "beads/dsp/fx/reverb.h"
#include "beads/dsp/limiter.h"
#include "beads/dsp/mu_law.h"
#include "DriftResample.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace dfx {

struct BeadsSettings
{
    bool on = false;
    float time = 0.5f, size = 0.5f, shape = 0.5f;          // 0..1
    float timeRnd = 0.0f, sizeRnd = 0.0f, shapeRnd = 0.0f;  // Beads attenuverters, -1..1 (after the knob law)
    float pitch = 0.0f, pitchRnd = 0.0f;                   // semitones (already snapped), attenuverter
    float density = 0.75f, feedback = 0.0f, mix = 0.5f, reverb = 0.0f;   // 0..1
    int media = 2;               // 0 Digital, 1 Vintage, 2 Clean tape, 3 Dirty tape (the UI order)
    bool mono = false, freeze = false;
    int seed = 2;                // 0 Off, 1 On, 2 Locked
};

// Beads' attenuverter knob law (beads/cv_reader.h, LAW_ATTENUVERTER): knob 0..1 -> -1..1, small dead zone at the centre
inline float beadsAttenuverter(float knob01)
{
    float v = knob01 - 0.5f;
    return (2.0f / 0.47f) * v * std::max(std::fabs(v) - 0.03f, 0.0f);
}

class Beads
{
public:
    static constexpr int kChunk = 32;         // Beads' block size
    static constexpr int kMaxIn = 1024;       // frames per process() call (DriftLoop's kMaxN)
    static constexpr int kPrefill = 72;       // output FIFO start (44.1 kHz frames): covers the 32-frame blocking
    static constexpr int kBank = 262144, kBanks = 3;

    void alloc()
    {
        if (!mem_.empty()) return;
        mem_.assign((size_t)kBank * kBanks, 0);
        rev_.assign(32768, 0);
        for (int b = 0; b < kBanks; ++b) bufs_[b] = mem_.data() + (size_t)b * kBank;
        p_.Init(bufs_, rev_.data());          // Configure(Digital, stereo) with a full clear: zero bytes
        cleanByte_ = 0;
        reverb_.Init(rev_.data(), 44100.0f);
        primeReverb();
        preLim_.Init(1.0f / (44100.0f * 4.0f), 0.9f);
        outLim_.Init(1.0f / (44100.0f * 6.0f), 0.9f);
        static const double rates[3] = {24000.0, 32000.0, 48000.0};
        for (int k = 0; k < 3; ++k) { down_[k].init(44100.0, rates[k]); up_[k].init(rates[k], 44100.0); }
        clear8_ = beads::Lin2MuLaw(0);
    }

    // not the audio thread (tests): clear the whole buffer now for a Media mode (UI order), so the next start is immediate
    void clearFor(int uiMedia)
    {
        const int bm = 3 - std::max(0, std::min(3, uiMedia));
        const uint8_t b = bm == beads::Processor::MEDIA_DIRTY_TAPE ? clear8_ : 0;
        std::memset(mem_.data(), b, mem_.size());
        std::memset(mem_.data() + mem_.size() - 256 * sizeof(beads::FloatFrame), 0, 256 * sizeof(beads::FloatFrame));
        cleanByte_ = b; dirty_ = false; clearing_ = false;
    }

    // audio thread: stop at once (the buffer keeps its bytes and is cleared before the next start)
    void reset()
    {
        if (run_) dirty_ = true;
        run_ = false; clearing_ = false; ramp_ = 0.0f;
        stopReverb();
    }

    bool running() const { return run_; }
    bool busy() const { return run_ || clearing_; }
    int underflows() const { return underflows_; }

    // in place: L / R hold the voice after AM (n <= kMaxIn); active = the voice made sound in this block
    void process(float* L, float* R, int n, bool active, const BeadsSettings& s)
    {
        const int bm = 3 - std::max(0, std::min(3, s.media));     // beads::Processor::Media (Dirty tape = 0 .. Digital = 3)
        const float rstep = 1.0f / (0.010f * 44100.0f);

        // a running Beads stops: Off or a new mode (after the fade), or quiet for the whole buffer
        if (run_)
        {
            const bool fadeOut = !s.on || bm != media_ || s.mono != mono_;
            if (fadeOut && ramp_ <= 0.0f) { run_ = false; dirty_ = true; stopReverb(); }
            else if (!fadeOut && !active && !s.freeze && quiet_ >= idleFrames_)
            {
                // input and grains were silent for the whole buffer: it holds silence in this format, no clear needed
                run_ = false; ramp_ = 0.0f; stopReverb();
                dirty_ = false; cleanByte_ = media_ == beads::Processor::MEDIA_DIRTY_TAPE ? clear8_ : 0;
            }
        }
        // start: clear the buffer first if it holds sound (or bytes of another format)
        const uint8_t want = bm == beads::Processor::MEDIA_DIRTY_TAPE ? clear8_ : 0;
        if (!run_ && s.on && active)
        {
            if (!clearing_ && (dirty_ || cleanByte_ != want)) { clearing_ = true; clearPos_ = 0; clearByte_ = want; }
            if (clearing_ && clearByte_ != want) { clearPos_ = 0; clearByte_ = want; }
        }
        if (clearing_)
        {
            if (!s.on) clearing_ = false;   // stays dirty
            else
            {
                const size_t total = (size_t)kBank * kBanks, m = std::min<size_t>(65536, total - clearPos_);
                std::memset(mem_.data() + clearPos_, clearByte_, m);
                clearPos_ += m;
                if (clearPos_ >= total)
                {
                    // Beads' freeze tail (float frames at the end of the last bank) is zero bytes
                    std::memset(mem_.data() + total - 256 * sizeof(beads::FloatFrame), 0, 256 * sizeof(beads::FloatFrame));
                    clearing_ = false; dirty_ = false; cleanByte_ = clearByte_;
                }
            }
        }
        if (!run_ && !clearing_ && !dirty_ && cleanByte_ == want && s.on && active) start(bm, s.mono, s.mix);
        const float m = s.mix;
        const float dryT = (1.0f - m) * (1.0f + m), wetT = m * (2.0f - m) * 1.5f;   // Beads' law without its 0.75 on the dry
        // bypass level: Beads' dry level while BEADS is On (also while the buffer is cleared), 1 when Off; glides in 10 ms
        const float byT = s.on ? dryT : 1.0f;
        if (!run_)
        {
            if (byG_ == byT && byT == 1.0f) return;   // bypass: L / R stay as they are
            for (int i = 0; i < n; ++i)
            {
                byG_ = byG_ < byT ? std::min(byT, byG_ + rstep) : std::max(byT, byG_ - rstep);
                L[i] *= byG_; R[i] *= byG_;
            }
            return;
        }

        // ---- running ----
        const int k = rateIndex_;
        // 1) to the Media rate, appended to the input FIFO
        const int made = down_[k].process(L, R, n, inL_ + inN_, inR_ + inN_, kFifo - inN_);
        inN_ += made;
        // 2) Beads in blocks of 32, each block back to 44.1 kHz into the output FIFO
        beads::Parameters par;
        par.time = {s.time, s.timeRnd, 0.0f, false};
        par.size = {s.size, s.sizeRnd, 0.0f, false};
        par.shape = {s.shape, s.shapeRnd, 0.0f, false};
        par.pitch = {s.pitch, s.pitchRnd, 0.0f, false};
        par.monophonic_mode = false;
        const beads::ModulatedParameter dens{s.density, 0.0f};
        const beads::SeedButtonState seed = s.seed == 0 ? beads::SEED_BUTTON_STATE_OFF
                                          : s.seed == 1 ? beads::SEED_BUTTON_STATE_ON : beads::SEED_BUTTON_STATE_LOCKED;
        bool fz[kChunk];
        for (bool& f : fz) f = s.freeze;
        int used = 0;
        while (inN_ - used >= kChunk)
        {
            beads::FloatFrame fi[kChunk], fo[kChunk];
            for (int i = 0; i < kChunk; ++i) { fi[i].l = inL_[used + i]; fi[i].r = inR_[used + i]; }
            p_.ProcessWet(seed, fz, dens, par, s.feedback, fi, fo, kChunk);
            float wl[kChunk], wr[kChunk];
            for (int i = 0; i < kChunk; ++i) { wl[i] = fo[i].l; wr[i] = fo[i].r; }
            outN_ += up_[k].process(wl, wr, kChunk, outL_ + outN_, outR_ + outN_, kFifo - outN_);
            used += kChunk;
        }
        if (used > 0)
        {
            inN_ -= used;
            std::memmove(inL_, inL_ + used, sizeof(float) * (size_t)inN_);
            std::memmove(inR_, inR_ + used, sizeof(float) * (size_t)inN_);
        }
        // 3) n frames of grains out of the output FIFO (an underflow cannot happen with kPrefill; counted for the tests)
        const int got = std::min(n, outN_);
        if (got < n) ++underflows_;
        // 4) dry / wet (Beads' law), limiter, reverb, limiter; then the On / Off crossfade with the dry
        const float dd = (dryT - dryG_) / (float)n, dw = (wetT - wetG_) / (float)n;
        float peak = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            dryG_ += dd; wetG_ += dw;
            const float gl = i < got ? outL_[i] : 0.0f, gr = i < got ? outR_[i] : 0.0f;
            grL_[i] = gl; grR_[i] = gr;
            fr_[i].l = L[i] * dryG_ + gl * wetG_;
            fr_[i].r = R[i] * dryG_ + gr * wetG_;
        }
        outN_ -= got;
        std::memmove(outL_, outL_ + got, sizeof(float) * (size_t)outN_);
        std::memmove(outR_, outR_ + got, sizeof(float) * (size_t)outN_);
        preLim_.Process(fr_, (size_t)n);
        runReverb(s, bm, n);
        outLim_.Process(fr_, (size_t)n);
        const bool fadeOut = !s.on || bm != media_ || s.mono != mono_;
        for (int i = 0; i < n; ++i)
        {
            const float gl = i < got ? std::max(std::fabs(grL_[i]), std::fabs(grR_[i])) : 0.0f;   // the grains themselves (also at Beads Mix 0)
            peak = std::max(peak, std::max(std::max(std::fabs(L[i]), std::fabs(R[i])), std::max(gl, std::max(std::fabs(fr_[i].l), std::fabs(fr_[i].r)))));
            if (fadeOut) ramp_ = std::max(0.0f, ramp_ - rstep);
            else if (ramp_ < 1.0f) ramp_ = std::min(1.0f, ramp_ + rstep);
            byG_ = byG_ < byT ? std::min(byT, byG_ + rstep) : std::max(byT, byG_ - rstep);
            const float bl = L[i] * byG_, br = R[i] * byG_;
            L[i] = bl + (fr_[i].l - bl) * ramp_;
            R[i] = br + (fr_[i].r - br) * ramp_;
        }
        quiet_ = peak < 3e-5f ? quiet_ + n : 0;
    }

private:
    void start(int bm, bool mono, float mix)
    {
        media_ = bm; mono_ = mono;
        p_.Configure((beads::Processor::Media)bm, mono, false);
        rateIndex_ = bm == beads::Processor::MEDIA_DIRTY_TAPE ? 0 : bm == beads::Processor::MEDIA_VINTAGE_DIGITAL ? 1 : 2;
        down_[rateIndex_].reset(); up_[rateIndex_].reset();
        inN_ = 0;
        outN_ = kPrefill;
        for (int i = 0; i < kPrefill; ++i) outL_[i] = outR_[i] = 0.0f;
        // the buffer length in 44.1 kHz frames (bytes per stereo frame and storage rate of each Media mode; mono = 2x)
        static const double bytesPerFrame[4] = {2.0, 3.0, 3.0, 4.0};    // Dirty, Clean, Vintage, Digital
        static const double storeRate[4] = {24000.0, 24000.0, 32000.0, 48000.0};
        const double sec = (double)kBank * kBanks / bytesPerFrame[bm] / storeRate[bm] * (mono ? 2.0 : 1.0);
        idleFrames_ = (int)(sec * 44100.0) + 4410;
        quiet_ = 0; ramp_ = 0.0f;
        dryG_ = (1.0f - mix) * (1.0f + mix); wetG_ = mix * (2.0f - mix) * 1.5f;   // the crossfade from the dry hides the step
        run_ = true; dirty_ = true;
    }

    // Beads' reverb settings at 44.1 kHz; it runs while Reverb > 0 and until its tail is below -90 dB for 0.5 s
    void runReverb(const BeadsSettings& s, int bm, int n)
    {
        if (s.reverb <= 0.0f && !revOn_) { revPrev_ = 0.0f; revPrimed_ = true; return; }   // off: the next start ramps up from 0
        revOn_ = true;
        const bool caveman = bm != beads::Processor::MEDIA_DIGITAL;
        reverb_.set_lp(caveman ? 0.4f : (bm == beads::Processor::MEDIA_VINTAGE_DIGITAL ? 0.75f : 0.6f));
        // Reverb moves from the last block's amount across the block: the reverb runs in 8-frame pieces, each with
        // its own mix and time (user 2026-12-16: no steps; Beads' reverb takes its settings per call)
        const float r1 = s.reverb, r0 = revPrimed_ ? revPrev_ : r1;
        revPrev_ = r1; revPrimed_ = true;
        auto settings = [&](float r) {
            reverb_.set_mix(r * r * 0.9f);
            reverb_.set_time(caveman ? (0.45f + 0.5f * r * r * r) : (0.3f + 0.6f * r * r * r));
        };
        auto run = [&]() {
            if (r0 == r1) { settings(r1); reverb_.Process(fr_, (size_t)n); return; }
            for (int o = 0; o < n; o += 8)
            {
                const int k = std::min(8, n - o);
                settings(r0 + (r1 - r0) * (float)(o + k) / (float)n);
                reverb_.Process(fr_ + o, (size_t)k);
            }
        };
        if (s.reverb > 0.0f) { run(); revQuiet_ = 0; return; }
        float before[2 * kMaxIn];
        for (int i = 0; i < n; ++i) { before[2 * i] = fr_[i].l; before[2 * i + 1] = fr_[i].r; }
        run();
        float pk = 0.0f;
        for (int i = 0; i < n; ++i) pk = std::max(pk, std::max(std::fabs(fr_[i].l - before[2 * i]), std::fabs(fr_[i].r - before[2 * i + 1])));
        revQuiet_ = pk < 3e-5f ? revQuiet_ + n : 0;
        if (revQuiet_ >= 22050) stopReverb();
    }
    void stopReverb()
    {
        if (!revOn_) return;
        revOn_ = false; revQuiet_ = 0;
        reverb_.Clear();               // 64 KB
        reverb_.Reset(44100.0f);
        primeReverb();
    }
    // Beads' Reset() sets the reverb's dry gain to 0, and the next Process() fades the dry back in within that
    // call: a dip (a click) each time the reverb starts. One silent frame at mix 0 sets dry 1, wet send 0 first.
    void primeReverb()
    {
        beads::FloatFrame f{0.0f, 0.0f};
        reverb_.set_mix(0.0f);
        reverb_.set_time(0.3f);
        reverb_.Process(&f, 1);
    }

    static constexpr int kFifo = 4096;
    beads::Processor p_;
    beads::Reverb reverb_;
    float revPrev_ = 0.0f; bool revPrimed_ = false;   // Reverb ramp
    beads::Limiter preLim_, outLim_;
    Resampler down_[3], up_[3];
    std::vector<uint8_t> mem_;
    std::vector<uint16_t> rev_;
    uint8_t* bufs_[kBanks] = {};
    float inL_[kFifo] = {}, inR_[kFifo] = {}, outL_[kFifo] = {}, outR_[kFifo] = {};
    beads::FloatFrame fr_[kMaxIn] = {};
    float grL_[kMaxIn] = {}, grR_[kMaxIn] = {};
    int inN_ = 0, outN_ = 0, rateIndex_ = 2, media_ = 1, quiet_ = 0, idleFrames_ = 0, revQuiet_ = 0, underflows_ = 0;
    size_t clearPos_ = 0;
    uint8_t clearByte_ = 0, cleanByte_ = 0, clear8_ = 0;
    bool mono_ = false, run_ = false, dirty_ = false, clearing_ = false, revOn_ = false;
    float ramp_ = 0.0f, dryG_ = 1.0f, wetG_ = 0.0f, byG_ = 1.0f;
};

} // namespace dfx
