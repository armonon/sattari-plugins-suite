#pragma once

// Fractional-sample readers for the deck's random-access playback (resampling,
// granular time-stretch, scratch). The default was a 2-point linear read, which
// rolls off highs and adds imaging distortion whenever the file's sample rate
// differs from the output rate. This provides a 32-tap Kaiser-windowed sinc read
// with interpolated phases: near-transparent SR conversion, and still bit-exact when the read lands exactly on a sample (matched-rate,
// no-stretch playback stays a pass-through).

#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>

namespace stemdeck
{

// 2-point linear interpolation (the previous behaviour; kept for A/B measurement).
inline float readLinear (const juce::AudioBuffer<float>& audio, int channel, double position) noexcept
{
    const int numSamples = audio.getNumSamples();
    if (numSamples <= 1)
        return 0.0f;

    const int c  = juce::jlimit (0, audio.getNumChannels() - 1, channel);
    const int i0 = juce::jlimit (0, numSamples - 1, (int) position);
    const int i1 = juce::jmin (i0 + 1, numSamples - 1);
    const float frac = (float) (position - (double) i0);
    const auto* data = audio.getReadPointer (c);
    return data[i0] + frac * (data[i1] - data[i0]);
}

// Windowed-sinc kernel table. 32 taps (half-width 16) × 512 fractional phases, each
// normalised to unit sum so DC / steady tones keep their level. Reads blend the two
// nearest phases: picking the nearest one alone put a noise floor near -60 dB on highs.
// (Was 16 taps until 2026-12-10; on real songs at another sample rate that dulled the
// top octave. Measured by StemDeckSoundCheck.)
// Built once, at static-init time — never allocates on the audio thread.
class SincKernelTable
{
public:
    static constexpr int halfWidth = 16;                // taps span i0-15 .. i0+16
    static constexpr int numTaps   = 2 * halfWidth;     // 32
    static constexpr int numPhases = 512;

    SincKernelTable() noexcept
    {
        for (int p = 0; p <= numPhases; ++p)
        {
            const double frac = (double) p / (double) numPhases;   // [0, 1]
            float* row = weights[p];
            double precise[numTaps], sum = 0.0;

            for (int t = 0; t < numTaps; ++t)
            {
                const int    j = t - (halfWidth - 1);              // -15 .. +16
                const double x = frac - (double) j;                // sinc argument
                const double w = sinc (x) * kaiser (x);
                precise[t] = w;
                sum += w;
            }

            const double inv = (std::abs (sum) > 1.0e-12) ? 1.0 / sum : 1.0;
            for (int t = 0; t < numTaps; ++t)
                row[t] = (float) (precise[t] * inv);                                   // unity DC gain
        }
    }

    // Random-access variant lets immutable progressive chunks use exactly the
    // same kernel as completed files without a temporary AudioBuffer or copies.
    template <typename SampleReader>
    float readWith (double position, SampleReader&& sample) const noexcept
    {
        const auto i0 = (juce::int64) std::floor (position);
        const double frac = position - (double) i0;
        if (frac == 0.0) return (float) sample (i0);                // on a sample: nothing to work out
        const double exact = frac * numPhases;
        const int ph = juce::jlimit (0, numPhases - 1, (int) exact);
        const float blend = (float) (exact - ph);
        const float* a = weights[ph];
        const float* b = weights[ph + 1];
        float acc = 0.0f;
        for (int t = 0; t < numTaps; ++t)
            acc += (float) sample (i0 - (halfWidth - 1) + t) * (a[t] + blend * (b[t] - a[t]));
        return acc;
    }

    // channel/index-clamped windowed-sinc read at a fractional sample position.
    float read (const juce::AudioBuffer<float>& audio, int channel, double position) const noexcept
    {
        const int numSamples = audio.getNumSamples();
        if (numSamples <= 1)
            return 0.0f;

        const int    c    = juce::jlimit (0, audio.getNumChannels() - 1, channel);
        const auto* data  = audio.getReadPointer (c);
        const auto first = (juce::int64) std::floor (position) - (halfWidth - 1);
        if (first >= 0 && first + numTaps <= numSamples)            // the usual case: no edge in reach
            return readWith (position, [data] (juce::int64 index) { return data[index]; });
        return readWith (position, [data, numSamples] (juce::int64 index)
        {
            return data[(int) juce::jlimit<juce::int64> (0, numSamples - 1, index)];
        });
    }

private:
    static double sinc (double x) noexcept
    {
        if (std::abs (x) < 1.0e-9)
            return 1.0;
        const double px = juce::MathConstants<double>::pi * x;
        return std::sin (px) / px;
    }

    // Kaiser window (about -70 dB side lobes) over [-halfWidth, halfWidth]; 0 outside.
    static double kaiser (double x) noexcept
    {
        constexpr double beta = 7.0;
        const double w = x / (double) halfWidth;
        return std::abs (w) >= 1.0 ? 0.0 : bessel (beta * std::sqrt (1.0 - w * w)) / bessel (beta);
    }
    static double bessel (double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        for (int i = 1; i < 32; ++i) { term *= (0.5 * x) / i; sum += term * term; }
        return sum;
    }

    float weights[numPhases + 1][numTaps];
};

inline const SincKernelTable& sincTable() noexcept
{
    static const SincKernelTable table;   // thread-safe one-time init (C++11)
    return table;
}

inline float readSinc (const juce::AudioBuffer<float>& audio, int channel, double position) noexcept
{
    return sincTable().read (audio, channel, position);
}

} // namespace stemdeck
