// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include <array>

namespace ve
{
// Stereo feedback-delay-network reverb, fully wet. Replaces the v0.2 Freeverb placeholder.
//   * input diffusion: two allpass stages per channel
//   * early reflections: six taps whose spacing follows Size, level follows `early`
//   * 8-line FDN with a Householder matrix (energy preserving), per-line decay gains set
//     from the decay time (T60), damping low-pass in every loop and slow delay modulation
//     against metallic ringing
// Size changes glide (the line lengths are smoothed), so automation does not click.
class FdnReverb
{
public:
    static constexpr int lines = 8;

    struct Settings
    {
        float decaySeconds = 2.0f;   // T60
        float size = 0.5f;           // 0..1 room dimension (line lengths and reflection spacing)
        float damp = 0.5f;           // 0 bright .. 1 dark
        float width = 0.85f;         // 0 mono .. 1 full
        float early = 0.3f;          // early reflection level
        float modulation = 0.4f;     // 0..1
        float lowCutHz = 120.0f;     // input high-pass
    };

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        const int maxLine = (int) (sr * 0.16) + 16;
        for (auto& d : delays) d.prepare (maxLine);
        for (auto& d : diffuseL) d.prepare ((int) (sr * 0.02) + 8);
        for (auto& d : diffuseR) d.prepare ((int) (sr * 0.02) + 8);
        erLine.prepare ((int) (sr * 0.12) + 8);
        for (size_t i = 0; i < diffuseLen.size(); ++i) diffuseLen[i] = (int) (diffuseMs[i] * 0.001 * sr);
        // Every buffer the network writes: once this many samples of zeros have gone into all of
        // them, the whole network holds zeros.
        horizon = erLine.mask + 1;
        for (auto& d : delays) horizon = std::max (horizon, d.mask + 1);
        for (auto& d : diffuseL) horizon = std::max (horizon, d.mask + 1);
        for (auto& d : diffuseR) horizon = std::max (horizon, d.mask + 1);
        lengthCoef = poleCoef (sr, 250.0);
        lastLowCut = -1.0f;
        reset();
    }

    void reset()
    {
        for (auto& d : delays) d.reset();
        for (auto& d : diffuseL) d.reset();
        for (auto& d : diffuseR) d.reset();
        erLine.reset();
        lowCutL.reset(); lowCutR.reset();
        damping.fill (0.0f);
        zeroRun = horizon;   // reset() leaves every buffer empty
        lfoPhase = { 0.0f, 0.13f, 0.27f, 0.41f, 0.55f, 0.69f, 0.83f, 0.97f };
        primed = false;
    }

    void set (const Settings& s)
    {
        settings = s;
        const float sizeScale = 0.45f + 1.15f * juce::jlimit (0.0f, 1.0f, s.size);
        for (int i = 0; i < lines; ++i)
        {
            targetLength[(size_t) i] = (float) (baseMs[(size_t) i] * 0.001 * sr * sizeScale);
            if (! primed) length[(size_t) i] = targetLength[(size_t) i];
        }
        primed = true;
        const float t60 = juce::jlimit (0.1f, 20.0f, s.decaySeconds);
        for (int i = 0; i < lines; ++i)
            decay[(size_t) i] = std::pow (10.0f, -3.0f * targetLength[(size_t) i] / (t60 * (float) sr));
        // Damping: one-pole low-pass in the loop, 16 kHz (bright) to 1.8 kHz (dark).
        const float cutoff = 16000.0f * std::pow (1800.0f / 16000.0f, juce::jlimit (0.0f, 1.0f, s.damp));
        dampCoef = std::exp (-juce::MathConstants<float>::twoPi * cutoff / (float) sr);
        modDepth = juce::jlimit (0.0f, 1.0f, s.modulation) * 0.0012f * (float) sr;
        if (std::abs (s.lowCutHz - lastLowCut) > 0.5f)
        {
            lastLowCut = s.lowCutHz;
            lowCutL.highpass (sr, s.lowCutHz);
            lowCutR.highpass (sr, s.lowCutHz);
        }
        erSpacing = (float) (sr * 0.001) * (4.0f + 9.0f * juce::jlimit (0.0f, 1.0f, s.size));
    }

    // Fully wet stereo out from stereo in.
    void process (const float* inL, const float* inR, float* outL, float* outR, int n) noexcept
    {
        const auto& s = settings;
        const float lfoInc = 1.0f / (float) sr;
        const float erLevel = juce::jlimit (0.0f, 1.0f, s.early);
        const float w = juce::jlimit (0.0f, 1.0f, s.width);

        // Nothing in and nothing left in the network (an unused send, or a tail long since
        // gone): the loop below would output zeros, so only its smoothers and LFOs advance,
        // exactly as they would have. A ring of zeros reads the same wherever its write
        // position stands, so skipping the pushes changes nothing later either.
        if (zeroRun >= horizon && silentInput (inL, inR, n))
        {
            for (int i = 0; i < n; ++i)
                for (int k = 0; k < lines; ++k)
                {
                    auto& len = length[(size_t) k];
                    len = targetLength[(size_t) k] + lengthCoef * (len - targetLength[(size_t) k]);
                    auto& ph = lfoPhase[(size_t) k];
                    ph += lfoInc * lfoRates[(size_t) k];
                    if (ph >= 1.0f) ph -= 1.0f;
                }
            std::fill (outL, outL + n, 0.0f);
            std::fill (outR, outR + n, 0.0f);
            return;
        }

        // The reflection taps and gains are fixed for the call.
        std::array<int, 6> erTap {};
        std::array<float, 6> erGain {};
        for (size_t t = 0; t < erTap.size(); ++t)
        {
            erTap[t] = std::min (erLine.mask - 1, (int) (erSpacing * erTimes[t]));
            erGain[t] = erGains[t] * erLevel;
        }
        bool wroteSignal = false;
        for (int i = 0; i < n; ++i)
        {
            const float l = lowCutL.process (inL[i]), r = lowCutR.process (inR[i]);

            // Early reflections from the mono sum, alternating sides.
            const float erIn = 0.5f * (l + r);
            erLine.push (erIn);
            wroteSignal |= ! juce::exactlyEqual (erIn, 0.0f);
            float erL = 0.0f, erR = 0.0f;
            for (int t = 0; t < 6; ++t)
            {
                const float tap = erLine.read (erTap[(size_t) t]);
                const float g = erGain[(size_t) t];
                if (t % 2 == 0) { erL += tap * g; erR += tap * g * 0.35f; }
                else            { erR += tap * g; erL += tap * g * 0.35f; }
            }

            const float dl = diffuse (diffuseL, l, 0, wroteSignal), dr = diffuse (diffuseR, r, 1, wroteSignal);

            // Read the loop, with slow modulation on every line.
            std::array<float, lines> x {};
            float sum = 0.0f;
            for (int k = 0; k < lines; ++k)
            {
                auto& len = length[(size_t) k];
                len = targetLength[(size_t) k] + lengthCoef * (len - targetLength[(size_t) k]);
                auto& ph = lfoPhase[(size_t) k];
                ph += lfoInc * lfoRates[(size_t) k];
                if (ph >= 1.0f) ph -= 1.0f;
                const float mod = modDepth * std::sin (juce::MathConstants<float>::twoPi * ph);
                float v = delays[(size_t) k].readFrac (std::max (2.0f, len + mod));
                // Loop damping and decay.
                auto& z = damping[(size_t) k];
                z = v + dampCoef * (z - v);
                v = z * decay[(size_t) k];
                x[(size_t) k] = v;
                sum += v;
            }

            // Householder feedback: y = x - (2/N) * sum(x).
            const float h = sum * (2.0f / (float) lines);
            float wetL = 0.0f, wetR = 0.0f;
            for (int k = 0; k < lines; ++k)
            {
                const float fb = x[(size_t) k] - h;
                const float in = k < lines / 2 ? dl : dr;
                const float pushed = fb + in * 0.6f;
                delays[(size_t) k].push (pushed);
                wroteSignal |= ! juce::exactlyEqual (pushed, 0.0f);
                wetL += x[(size_t) k] * outSignL[(size_t) k];
                wetR += x[(size_t) k] * outSignR[(size_t) k];
            }
            wetL *= 0.35f; wetR *= 0.35f;

            // Width on the late field; reflections keep their own panning.
            const float mid = 0.5f * (wetL + wetR), side = 0.5f * (wetL - wetR) * w;
            outL[i] = mid + side + erL;
            outR[i] = mid - side + erR;
        }
        zeroRun = wroteSignal ? 0 : std::min (horizon, zeroRun + n);
    }

private:
    bool silentInput (const float* inL, const float* inR, int n) const noexcept
    {
        if (! juce::exactlyEqual (lowCutL.z1, 0.0f) || ! juce::exactlyEqual (lowCutL.z2, 0.0f)
            || ! juce::exactlyEqual (lowCutR.z1, 0.0f) || ! juce::exactlyEqual (lowCutR.z2, 0.0f)) return false;
        for (float z : damping) if (! juce::exactlyEqual (z, 0.0f)) return false;
        for (int i = 0; i < n; ++i)
            if (! juce::exactlyEqual (inL[i], 0.0f) || ! juce::exactlyEqual (inR[i], 0.0f)) return false;
        return true;
    }

    float diffuse (std::array<DelayLine, 2>& ap, float x, int channel, bool& wroteSignal) noexcept
    {
        constexpr float g = 0.62f;
        for (int s = 0; s < 2; ++s)
        {
            const int len = diffuseLen[(size_t) (channel * 2 + s)];
            const float delayed = ap[(size_t) s].read (len);
            const float v = x + g * delayed;
            ap[(size_t) s].push (v);
            wroteSignal |= ! juce::exactlyEqual (v, 0.0f);
            x = delayed - g * v;
        }
        return x;
    }

    double sr = 48000.0;
    Settings settings;
    std::array<DelayLine, lines> delays;
    std::array<DelayLine, 2> diffuseL, diffuseR;
    DelayLine erLine;
    Biquad lowCutL, lowCutR;
    std::array<float, lines> length {}, targetLength {}, decay {}, damping {}, lfoPhase {};
    std::array<int, 4> diffuseLen {};
    int horizon = 1, zeroRun = 0;   // zeroRun: samples since anything but zero was written
    float lengthCoef = 0.0f, dampCoef = 0.0f, modDepth = 0.0f, erSpacing = 400.0f, lastLowCut = -1.0f;
    bool primed = false;

    static constexpr std::array<double, lines> baseMs { 29.7, 37.1, 41.1, 43.7, 53.3, 59.9, 67.7, 73.1 };
    static constexpr std::array<float, lines> lfoRates { 0.11f, 0.17f, 0.23f, 0.29f, 0.37f, 0.43f, 0.53f, 0.61f };
    static constexpr std::array<float, lines> outSignL { 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f, -1.0f, -1.0f };
    static constexpr std::array<float, lines> outSignR { 1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f };
    static constexpr std::array<double, 4> diffuseMs { 4.7, 11.3, 5.9, 13.1 };
    static constexpr std::array<float, 6> erTimes { 1.0f, 1.9f, 2.6f, 3.7f, 4.4f, 5.3f };
    static constexpr std::array<float, 6> erGains { 0.55f, 0.45f, 0.38f, 0.3f, 0.24f, 0.18f };
};
} // namespace ve
