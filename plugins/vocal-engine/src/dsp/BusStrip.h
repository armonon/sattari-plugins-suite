// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include <array>

namespace ve
{
// One internal bus's channel strip: low/high cut, leveling compressor, drive, width,
// pan and level with mute and solo. Stereo, in place, allocation-free.
// Every value is smoothed, so automation and mixer moves never click.
struct BusSettings
{
    float levelDb = 0.0f, pan = 0.0f, width = 1.0f;
    bool mute = false, solo = false;
    float lowCutHz = 20.0f, highCutHz = 20000.0f, drive = 0.0f, comp = 0.0f;
    float reverbSend = 1.0f, delaySend = 1.0f, atmosSend = 1.0f;
};

class BusStrip
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate;
        smooth = poleCoef (sr, 15.0);
        env.set (sr, 8.0, 150.0);
        lastLow = lastHigh = -1.0f;
        reset();
    }

    void reset()
    {
        for (auto& f : lowL) f.reset();
        for (auto& f : lowR) f.reset();
        for (auto& f : highL) f.reset();
        for (auto& f : highR) f.reset();
        env.value = 0.0f;
        gain = target;
        soloGain = soloTarget;
        gainL = gainR = 1.0f;
        widthNow = 1.0f;
        driveNow = compNow = 0.0f;
        primed = false;
    }

    // `soloed` is false when another bus is soloed and this one is not: its direct output
    // is silenced, but its post-fader sends keep feeding the returns (solo-in-place).
    void set (const BusSettings& s, bool soloed)
    {
        settings = s;
        target = s.mute ? 0.0f : dbToGain (juce::jlimit (-60.0f, 12.0f, s.levelDb));
        if (s.levelDb <= -59.9f) target = 0.0f;
        soloTarget = soloed ? 1.0f : 0.0f;
        const float lo = juce::jlimit (20.0f, 1000.0f, s.lowCutHz);
        const float hi = juce::jlimit (1000.0f, 20000.0f, s.highCutHz);
        if (std::abs (lo - lastLow) > 0.5f)
        {
            lastLow = lo;
            lowActive = lo > 21.0f;
            for (auto* f : { &lowL[0], &lowL[1], &lowR[0], &lowR[1] }) f->highpass (sr, lo);
        }
        if (std::abs (hi - lastHigh) > 1.0f)
        {
            lastHigh = hi;
            highActive = hi < 19900.0f;
            for (auto* f : { &highL[0], &highL[1], &highR[0], &highR[1] }) f->lowpass (sr, hi);
        }
        if (! primed) { gain = target; soloGain = soloTarget; widthNow = s.width; driveNow = s.drive; compNow = s.comp; primed = true; }
    }

    // Post-fader gain this chunk ended on (for send scaling by callers that need it).
    float currentGain() const { return gain; }
    const BusSettings& current() const { return settings; }

    // In place. When sendL/sendR are given they receive the post-fader signal before the
    // solo gate, for the caller's sends.
    void process (float* l, float* r, int n, float* sendL = nullptr, float* sendR = nullptr) noexcept
    {
        const auto& s = settings;
        const float panL = std::cos ((juce::jlimit (-1.0f, 1.0f, s.pan) + 1.0f) * juce::MathConstants<float>::pi * 0.25f) * juce::MathConstants<float>::sqrt2;
        const float panR = std::sin ((juce::jlimit (-1.0f, 1.0f, s.pan) + 1.0f) * juce::MathConstants<float>::pi * 0.25f) * juce::MathConstants<float>::sqrt2;
        for (int i = 0; i < n; ++i)
        {
            float a = l[i], b = r[i];
            if (lowActive)  { a = lowL[1].process (lowL[0].process (a));   b = lowR[1].process (lowR[0].process (b)); }
            if (highActive) { a = highL[1].process (highL[0].process (a)); b = highR[1].process (highR[0].process (b)); }

            compNow = s.comp + smooth * (compNow - s.comp);
            if (compNow > 0.001f)
            {
                // Leveling: threshold falls to -30 dB and ratio rises to 4:1 as Comp goes up.
                const float level = gainToDb (env.process (std::max (std::abs (a), std::abs (b))));
                const float threshold = -6.0f - 24.0f * compNow, ratio = 1.0f + 3.0f * compNow;
                const float over = level - threshold;
                const float gr = over > 0.0f ? over * (1.0f - 1.0f / ratio) : 0.0f;
                const float g = dbToGain (-gr + compNow * 6.0f);
                a *= g; b *= g;
            }

            driveNow = s.drive + smooth * (driveNow - s.drive);
            if (driveNow > 0.001f)
            {
                const float d = 1.0f + driveNow * 9.0f, norm = 1.0f / std::tanh (d);
                a = std::tanh (a * d) * norm * (1.0f / (1.0f + driveNow));
                b = std::tanh (b * d) * norm * (1.0f / (1.0f + driveNow));
            }

            widthNow = s.width + smooth * (widthNow - s.width);
            const float mid = 0.5f * (a + b), side = 0.5f * (a - b) * widthNow;
            a = mid + side; b = mid - side;

            gain = target + smooth * (gain - target);
            soloGain = soloTarget + smooth * (soloGain - soloTarget);
            gainL = panL + smooth * (gainL - panL);
            gainR = panR + smooth * (gainR - panR);
            a *= gain * gainL;
            b *= gain * gainR;
            if (sendL != nullptr) { sendL[i] = a; sendR[i] = b; }
            l[i] = a * soloGain;
            r[i] = b * soloGain;
        }
    }

private:
    double sr = 48000.0;
    BusSettings settings;
    std::array<Biquad, 2> lowL, lowR, highL, highR;
    Envelope env;
    float smooth = 0.0f, gain = 1.0f, target = 1.0f, soloGain = 1.0f, soloTarget = 1.0f, gainL = 1.0f, gainR = 1.0f;
    float widthNow = 1.0f, driveNow = 0.0f, compNow = 0.0f, lastLow = -1.0f, lastHigh = -1.0f;
    bool lowActive = false, highActive = false, primed = false;
};

// Mixer state for every bus, published to the stages once per control chunk.
struct MixerSettings
{
    std::array<BusSettings, 8> bus {};
    bool anySolo = false;
    bool soloed (int b) const { return ! anySolo || bus[(size_t) b].solo; }
};
} // namespace ve
