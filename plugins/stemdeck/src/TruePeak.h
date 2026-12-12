#pragma once

// True peak, as ITU-R BS.1770-4 Annex 2 defines it: the signal oversampled 4x and the
// largest absolute value taken. A sample peak misses the crest of a wave that falls
// between two samples; a converter does not, so a file that never touches 0 dBFS in
// its samples can still clip a DAC or a lossy encoder.
//
// The interpolator is a 256-tap windowed sinc (64 taps per phase, Kaiser beta 8),
// flat to about 0.45 of the sample rate (20 kHz at 44.1 kHz). The filter in the
// standard's annex has 48 taps and droops long before that; it is a minimum, not a
// target. Phase 0 is the input sample itself, so only three phases are computed.
//
// Latency: the value for sample n comes out kLatency samples later. Deterministic and
// block-size independent: it is a pure function of the samples pushed.

#include <array>
#include <cmath>
#include <algorithm>

namespace stemdeck
{

class TruePeakOversampler
{
public:
    static constexpr int kTaps = 64;              // per phase
    static constexpr int kLatency = kTaps / 2;    // 32 input samples
    static constexpr int kPhases = 4;

    TruePeakOversampler() noexcept { reset(); }

    void reset() noexcept { history.fill (0.0f); write = 0; }

    // Push one input sample. Fills `out` with the signal at times n - kLatency + k/4,
    // k = 0..3, and returns the largest absolute value among them.
    float push (float x, float* out = nullptr) noexcept
    {
        write = (write + 1) & (kTaps - 1);
        history[(size_t) write] = history[(size_t) (write + kTaps)] = x;
        const float* h = history.data() + write + 1;     // oldest .. newest, contiguous
        const auto& c = coefficients();
        float v[kPhases];
        v[0] = h[kTaps - 1 - kLatency];                  // phase 0: the sample itself
        for (int k = 1; k < kPhases; ++k)
        {
            const float* ck = c[(size_t) k].data();
            float a = 0.0f;
            for (int m = 0; m < kTaps; ++m) a += h[m] * ck[m];
            v[k] = a;
        }
        float peak = 0.0f;
        for (int k = 0; k < kPhases; ++k)
        {
            if (out != nullptr) out[k] = v[k];
            peak = std::max (peak, std::abs (v[k]));
        }
        return peak;
    }

private:
    using Table = std::array<std::array<float, kTaps>, kPhases>;

    // One shared table, built once. c[k][m] multiplies history m (0 = oldest,
    // kTaps - 1 = newest); the interpolation point lies kLatency - k/4 before newest.
    static const Table& coefficients() noexcept
    {
        static const Table table = []
        {
            Table t {};
            const double beta = 8.0, pi = 3.14159265358979323846;
            auto bessel = [] (double x) { double s = 1.0, term = 1.0; for (int i = 1; i < 50; ++i) { term *= (x / 2.0) / i; s += term * term; } return s; };
            const double norm = bessel (beta);
            for (int k = 0; k < kPhases; ++k)
            {
                const double f = (double) k / kPhases;
                double sum = 0.0;
                std::array<double, kTaps> c {};
                for (int m = 0; m < kTaps; ++m)
                {
                    const int j = kTaps - 1 - m;                         // samples back from newest
                    const double tau = (double) j - kLatency + f;        // distance from the point
                    const double r = tau / (double) kLatency;
                    const double w = std::abs (r) < 1.0 ? bessel (beta * std::sqrt (1.0 - r * r)) / norm : 0.0;
                    const double s = tau == 0.0 ? 1.0 : std::sin (pi * tau) / (pi * tau);
                    c[(size_t) m] = s * w;
                    sum += c[(size_t) m];
                }
                for (int m = 0; m < kTaps; ++m) t[(size_t) k][(size_t) m] = (float) (c[(size_t) m] / sum);   // unity at DC
            }
            return t;
        }();
        return table;
    }

    std::array<float, 2 * kTaps> history {};
    int write = 0;
};

} // namespace stemdeck
