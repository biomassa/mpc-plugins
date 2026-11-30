// driftLoop: streaming sample-rate converter for the Beads effect (44.1 kHz <-> 24 / 32 / 48 kHz, the rates of the Beads
// Media modes). Windowed-sinc (Blackman), polyphase table with linear interpolation between phases, stereo.
//   Resampler r; r.init(inRate, outRate);          (allocates: constructor / prepare only)
//   int m = r.process(inL, inR, n, outL, outR, maxOut);   consumes all n input frames, returns the output frames made
// The cut-off is 0.45 x the lower of the two rates (anti-aliasing / anti-imaging). Latency: kTaps / 2 input frames.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace dfx {

class Resampler
{
public:
    static constexpr int kTaps = 32;      // taps per phase (even)
    static constexpr int kPhases = 256;   // phases in the table (linear interpolation between them)

    void init(double inRate, double outRate)
    {
        step_ = inRate / outRate;                       // input frames per output frame
        const double fc = 0.45 * std::min(inRate, outRate) / inRate;   // cut-off in cycles per input frame
        table_.assign((size_t)(kPhases + 1) * kTaps, 0.0f);
        for (int p = 0; p <= kPhases; ++p)
        {
            const double frac = (double)p / kPhases;
            double sum = 0.0;
            for (int k = 0; k < kTaps; ++k)
            {
                const double x = (double)(k - kTaps / 2 + 1) - frac;   // distance of tap k from the output point
                const double sinc = std::fabs(x) < 1e-9 ? 2.0 * fc : std::sin(2.0 * M_PI * fc * x) / (M_PI * x);
                const double w = (x + kTaps / 2.0) / kTaps;               // 0..1 over the window
                const double win = w <= 0.0 || w >= 1.0 ? 0.0 : 0.42 - 0.5 * std::cos(2.0 * M_PI * w) + 0.08 * std::cos(4.0 * M_PI * w);
                const double h = sinc * win;
                table_[(size_t)p * kTaps + (size_t)k] = (float)h;
                sum += h;
            }
            for (int k = 0; k < kTaps; ++k) table_[(size_t)p * kTaps + (size_t)k] = (float)(table_[(size_t)p * kTaps + (size_t)k] / sum);   // unity DC gain
        }
        reset();
    }

    void reset()
    {
        for (float& v : hl_) v = 0.0f;
        for (float& v : hr_) v = 0.0f;
        pos_ = 0; phase_ = 0.0;
    }

    // consumes all n input frames; writes up to maxOut output frames; returns how many it wrote
    int process(const float* inL, const float* inR, int n, float* outL, float* outR, int maxOut)
    {
        int out = 0;
        for (int i = 0; i < n; ++i)
        {
            // history ring (doubled, so a window is one contiguous read)
            hl_[pos_] = hl_[pos_ + kTaps] = inL[i];
            hr_[pos_] = hr_[pos_ + kTaps] = inR[i];
            pos_ = (pos_ + 1) % kTaps;
            // output frames that fall between this input frame and the next one
            while (phase_ < 1.0 && out < maxOut)
            {
                const double fp = phase_ * kPhases;
                const int p0 = std::min(kPhases - 1, (int)fp);
                const float t = (float)(fp - p0);
                const float* a = &table_[(size_t)p0 * kTaps];
                const float* b = a + kTaps;
                const float* xl = &hl_[pos_];   // oldest .. newest
                const float* xr = &hr_[pos_];
                float sl = 0.0f, sr = 0.0f;
                for (int k = 0; k < kTaps; ++k)
                {
                    const float h = a[k] + (b[k] - a[k]) * t;
                    sl += h * xl[k];
                    sr += h * xr[k];
                }
                outL[out] = sl; outR[out] = sr; ++out;
                phase_ += step_;
            }
            phase_ -= 1.0;
        }
        return out;
    }

    double step() const { return step_; }

private:
    std::vector<float> table_;
    float hl_[2 * kTaps] = {}, hr_[2 * kTaps] = {};
    int pos_ = 0;
    double step_ = 1.0, phase_ = 0.0;
};

} // namespace dfx
