// driftLoop resonator: Mutable Instruments Rings' three main models
// (MIT, third_party/mutable-instruments), one resonator per voice, excited by the voice's own sound (like Rings' audio input).
//   Modal: 60 band-pass modes (Rings with polyphony 1). Sympathetic: 8 strings tuned by Structure (Rings' chord logic).
//   String: one Karplus-Strong string with dispersion (Structure = stiffness / inharmonicity).
// The signal path follows Rings' Part::Process / RenderModalVoice / RenderStringVoice for one voice with no internal
// exciter: excitation low-pass (from Brightness), DC blocker, the model, Rings' limiter (model gain as pre-gain). Output 1 = odd modes / strings,
// output 2 = even. Stereo: odd left, even right, Width 0 = both in the middle. Mono: Balance between output 1 and 2.
// A model change fades out 10 ms, re-initialises the model (as Rings does), and fades in.
//
// Audio thread only (no allocation; the object holds its buffers).
#pragma once

// stmlib's TEST switch selects its portable C code instead of Cortex-M inline assembly (ssat / usat / vsqrt.f32 do not
// build for the MPC's ARM targets); the Rings sources are compiled with -DTEST too (plugin.json)
#ifndef TEST
#define TEST
#define DL_UNDEF_TEST
#endif
#include "rings/dsp/resonator.h"
#include "rings/dsp/string.h"
#include "rings/dsp/limiter.h"
#include "stmlib/dsp/filter.h"
#include "stmlib/dsp/units.h"
#ifdef DL_UNDEF_TEST
#undef TEST
#undef DL_UNDEF_TEST
#endif

#include <algorithm>
#include <cmath>

namespace dfx {

struct ResoSettings
{
    int model = 0;            // 0 Modal, 1 Sympathetic, 2 String
    float note = 48.0f;       // MIDI note (C4 = 60), already snapped by the plugin
    float structure = 0.25f, brightness = 0.5f, damping = 0.3f, position = 0.999f;
    float width = 1.0f;       // stereo: 0 = mono in the middle .. 1 = odd left / even right
    float balance = 0.5f;     // mono: 0 = output 1 (odd) only .. 0.5 = equal .. 1 = output 2 (even) only
    bool mono = false;
};

class Reso
{
public:
    static constexpr int kMaxN = 1024;
    static constexpr int kStrings = 8;   // Rings: 2 x kMaxPolyphony / polyphony (1)

    void init()
    {
        modal_.Init();
        modal_.set_resolution(60);   // Rings: 64 / polyphony - 4
        for (rings::String& s : strings_) s.Init(false);
        exc_.Init();
        dc_.Init(1.0f - 10.0f / rings::kSampleRate);
        limiter_.Init();
        model_ = -1; pending_ = -1; gain_ = 0.0f;
    }

    // in: mono excitation (n frames); adds nothing: writes the wet stereo to outL / outR
    void process(const float* in, float* outL, float* outR, int n, const ResoSettings& s)
    {
        // model change: fade out, re-initialise, fade in (10 ms each)
        const float step = 1.0f / (0.010f * rings::kSampleRate);
        if (s.model != model_ && pending_ != s.model) pending_ = s.model;
        if (model_ < 0) { setModel(s.model); pending_ = -1; gain_ = 0.0f; }

        // excitation low-pass (Rings: external input, cutoff from brightness)
        const float cutoff = s.brightness * (2.0f - s.brightness);
        const float fc = std::min(0.4f * stmlib::SemitonesToRatio((cutoff - 1.0f) * 108.0f), 0.499f);
        exc_.set_f_q<stmlib::FREQUENCY_DIRTY>(fc, 0.8f);
        for (int i = 0; i < n; ++i) in_[i] = in[i];
        exc_.Process<stmlib::FILTER_MODE_LOW_PASS>(in_, in_, (size_t)n);

        const float f = std::min(stmlib::SemitonesToRatio(s.note - 69.0f) * rings::a3, 0.49f);
        std::fill(o_, o_ + n, 0.0f);
        std::fill(a_, a_ + n, 0.0f);
        float gain;
        if (model_ == 0)
        {
            modal_.set_frequency(f);
            modal_.set_structure(s.structure);
            modal_.set_brightness(s.brightness * s.brightness);
            modal_.set_position(s.position);
            modal_.set_damping(s.damping);
            modal_.Process(in_, o_, a_, (size_t)n);
            gain = 1.4f;
        }
        else
        {
            const int num = model_ == 1 ? kStrings : 1;
            const float g = 1.0f / std::sqrt((float)num * 2.0f);
            for (int i = 0; i < n; ++i) in_[i] *= g;
            dc_.Process(in_, (size_t)n);
            float freqs[kStrings];
            if (model_ == 1)
            {
                sympatheticNotes(s.note, s.note, s.structure, freqs, kStrings);
                for (int k = 0; k < kStrings; ++k) freqs[k] = std::min(stmlib::SemitonesToRatio(freqs[k] - 69.0f) * rings::a3, 0.49f);
            }
            else freqs[0] = f;
            const float st = s.structure;
            const float dispersion = st < 0.24f ? (st - 0.24f) * 4.166f : (st > 0.26f ? (st - 0.26f) * 1.35135f : 0.0f);
            for (int k = 0; k < num; ++k)
            {
                rings::String& str = strings_[k];
                str.set_dispersion(dispersion);
                str.set_frequency(freqs[k]);
                str.set_brightness(s.brightness);
                str.set_position(s.position);
                str.set_damping(s.damping + (float)k / (float)num * (0.95f - s.damping));
                str.Process(in_, o_, a_, (size_t)n);
            }
            gain = model_ == 1 ? 1.0f : 1.4f;
        }
        // Rings' limiter on both outputs (Part::Process: limiter_.Process(out, aux, size, model_gains_[model_]))
        limiter_.Process(o_, a_, (size_t)n, gain);
        // output: odd / even -> stereo (Width) or mono (Balance), with the model-change fade
        // Width and Balance move from the last block's values across the block (user 2026-12-16: no steps)
        const float wT = std::max(0.0f, std::min(1.0f, s.width));
        const float goT = std::min(1.0f, 2.0f * (1.0f - s.balance)), geT = std::min(1.0f, 2.0f * s.balance);
        if (!outPrimed_) { wPrev_ = wT; goPrev_ = goT; gePrev_ = geT; outPrimed_ = true; }
        const float inv = 1.0f / (float)n;
        const float wS = (wT - wPrev_) * inv, goS = (goT - goPrev_) * inv, geS = (geT - gePrev_) * inv;
        for (int i = 0; i < n; ++i)
        {
            const float w = wPrev_ + wS * (float)(i + 1), go = goPrev_ + goS * (float)(i + 1), ge = gePrev_ + geS * (float)(i + 1);
            if (pending_ >= 0) { gain_ -= step; if (gain_ <= 0.0f) { gain_ = 0.0f; } }
            else if (gain_ < 1.0f) gain_ = std::min(1.0f, gain_ + step);
            const float o = o_[i] * gain_, a = a_[i] * gain_;
            if (s.mono) { outL[i] = outR[i] = 0.5f * (o * go + a * ge); }
            else
            {
                const float hi = 0.5f * (1.0f + w), lo = 0.5f * (1.0f - w);
                outL[i] = o * hi + a * lo;
                outR[i] = a * hi + o * lo;
            }
        }
        if (pending_ >= 0 && gain_ <= 0.0f) { setModel(pending_); pending_ = -1; }
        wPrev_ = wT; goPrev_ = goT; gePrev_ = geT;
    }

    // silence (voice off): the active model starts again from rest
    void clear() { if (model_ >= 0) setModel(model_); }

private:
    void setModel(int m)
    {
        model_ = std::max(0, std::min(2, m));
        if (model_ == 0) { modal_.Init(); modal_.set_resolution(60); }
        else for (rings::String& s : strings_) s.Init(model_ == 2);   // Rings: dispersion only for the String model
        dc_.Init(1.0f - 10.0f / rings::kSampleRate);
    }

    // Rings Part::ComputeSympatheticStringsNotes (MIT, Emilie Gillet), free chords (parameter = Structure 0..1)
    static float squash(float x)
    {
        if (x < 0.5f) { x *= 2.0f; x *= x; x *= x; x *= x; x *= x; x *= 0.5f; }
        else { x = 2.0f - 2.0f * x; x *= x; x *= x; x *= x; x *= x; x = 1.0f - 0.5f * x; }
        return x;
    }
    static void sympatheticNotes(float tonic, float note, float parameter, float* destination, int num_strings)
    {
        const float notes[9] = {tonic, note - 12.0f, note - 7.01955f, note, note + 7.01955f, note + 12.0f, note + 19.01955f, note + 24.0f, note + 24.0f};
        const float detunings[4] = {0.013f, 0.011f, 0.007f, 0.017f};
        const int num_detuned = (num_strings - 1) >> 1;
        const int first_detuned = num_strings - num_detuned;
        for (int i = 0; i < first_detuned; ++i)
        {
            float nt = 3.0f;
            if (i != 0) { nt = parameter * 7.0f; parameter += (1.0f - parameter) * 0.2f; }
            int ni = (int)nt;
            float nf = squash(nt - (float)ni);
            ni = std::max(0, std::min(7, ni));
            const float a = notes[ni], b = notes[ni + 1];
            destination[i] = a + (b - a) * nf;
            if (i + first_detuned < num_strings) destination[i + first_detuned] = destination[i] + detunings[i & 3];
        }
    }

    rings::Resonator modal_;
    rings::String strings_[kStrings];
    stmlib::Svf exc_;
    stmlib::DCBlocker dc_;
    rings::Limiter limiter_;
    int model_ = -1, pending_ = -1;
    float gain_ = 0.0f;
    float wPrev_ = 1.0f, goPrev_ = 1.0f, gePrev_ = 1.0f; bool outPrimed_ = false;   // Width / Balance ramps
    float in_[kMaxN] = {}, o_[kMaxN] = {}, a_[kMaxN] = {};
};

} // namespace dfx
