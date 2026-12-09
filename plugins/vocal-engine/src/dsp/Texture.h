// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "../Params.h"
#include <juce_dsp/juce_dsp.h>

namespace ve
{
// Texture: 2x oversampled saturation in four characters, level-matched so it colours without getting louder.
class TextureProcessor
{
public:
    static constexpr int maxChunk = 64;

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        os.initProcessing ((size_t) maxChunk);
        latency = (int) std::lround (os.getLatencyInSamples());
        dryDelay.prepare (latency + maxChunk + 4);
        emph.peak (sr * 2.0, 1500.0, 0.7, 6.0);
        deemph.peak (sr * 2.0, 1500.0, 0.7, -6.0);
        dcBlock.highpass (sr, 15.0);
        dryEnv.set (sr, 300.0, 300.0);
        wetEnv.set (sr, 300.0, 300.0);
        warmLow.lowShelf (sr, 250.0, warmth * 0.6f);
        warmHigh.highShelf (sr, 4500.0, -warmth);
        reset();
    }

    void reset()
    {
        os.reset();
        dryDelay.reset();
        emph.reset(); deemph.reset(); dcBlock.reset(); warmLow.reset(); warmHigh.reset();
        dryEnv.value = wetEnv.value = 0.0f;
        holdValue = 0.0f; holdCount = 0;
    }

    int getLatency() const { return latency; }

    // warmthDb tilts the saturated signal: + is warmer (low shelf up, high shelf down).
    void setParams (int mode_, float driveDb, float mix_, float lofi_, float warmthDb = 0.0f)
    {
        if (std::abs (warmthDb - warmth) > 0.01f)
        {
            warmth = warmthDb;
            warmLow.lowShelf (sr, 250.0, warmth * 0.6f);
            warmHigh.highShelf (sr, 4500.0, -warmth);
        }
        mode = mode_;
        drive = dbToGain (mode == TextureClean ? std::min (driveDb, 6.0f) : driveDb);
        mix = std::clamp (mix_, 0.0f, 1.0f);
        lofi = std::clamp (mode == TextureDigital ? std::max (lofi_, 0.3f) : lofi_, 0.0f, 1.0f);
    }

    void process (float* x, int n) noexcept
    {
        jassert (n <= maxChunk);
        float dry[maxChunk];
        for (int i = 0; i < n; ++i)
        {
            dryDelay.push (x[i]);
            dry[i] = dryDelay.read (latency);
        }

        if (lofi > 0.001f)
        {
            const float steps = std::exp2 (16.0f - 12.0f * lofi) * 0.5f;
            const int holdLen = 1 + (int) (lofi * 7.0f);
            for (int i = 0; i < n; ++i)
            {
                if (holdCount <= 0) { holdValue = std::round (x[i] * steps) / steps; holdCount = holdLen; }
                --holdCount;
                x[i] = holdValue;
            }
        }

        float* channels[] = { x };
        juce::dsp::AudioBlock<float> block (channels, 1, (size_t) n);
        auto up = os.processSamplesUp (block);
        float* u = up.getChannelPointer (0);
        const int un = (int) up.getNumSamples();

        for (int i = 0; i < un; ++i)
        {
            const float v = u[i];
            // Grit's emphasis filters run in every mode, so switching to Grit starts from
            // primed state rather than from whatever Grit last left behind.
            const float g = std::clamp (emph.process (v) * drive, -1.5f, 1.5f);
            const float grit = deemph.process (g - (4.0f / 27.0f) * g * g * g);
            float y;
            switch (mode)
            {
                case TextureAnalog: y = std::tanh (drive * v + 0.25f) - 0.244919f; break;
                case TextureGrit:   y = grit; break;
                default: y = std::tanh (drive * v); break;
            }
            u[i] = y;
        }

        os.processSamplesDown (block);

        for (int i = 0; i < n; ++i)
        {
            const float wet = dcBlock.process (x[i]);
            const float d = dryEnv.process (std::abs (dry[i]));
            const float w = wetEnv.process (std::abs (wet));
            const float match = w > 1.0e-6f ? std::clamp (d / w, 0.25f, 4.0f) : 1.0f;
            x[i] = dry[i] + mix * (wet * match - dry[i]);
            x[i] = warmHigh.process (warmLow.process (x[i]));   // always run, so the state is primed when warmth moves
        }
    }

private:
    double sr = 48000.0;
    juce::dsp::Oversampling<float> os { 1, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, false, true };
    int latency = 0;
    DelayLine dryDelay;
    Biquad emph, deemph, dcBlock, warmLow, warmHigh;
    float warmth = 0.0f;
    Envelope dryEnv, wetEnv;
    int mode = TextureClean, holdCount = 0;
    float drive = 1.0f, mix = 0.0f, lofi = 0.0f, holdValue = 0.0f;
};
} // namespace ve
