// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"

namespace ve
{
// Layers > Double: two artificial double-tracks with slowly drifting timing and pitch, panned apart.
// Drift comes from a fixed-seed generator, so renders are repeatable.
class Doubler
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate;
        buffer.prepare ((int) (sr * 0.2) + 8);
        driftCoef = poleCoef (sr, 250.0);
        for (auto& v : voices) v.tone.lowpass (sr, 7000.0);
        reset();
    }

    void reset()
    {
        buffer.reset();
        for (int i = 0; i < 2; ++i)
        {
            auto& v = voices[(size_t) i];
            v.rng.setSeed (1000 + i * 77);
            v.drift = v.target = 0.0f;
            v.count = 0;
            v.tone.reset();
        }
    }

    void setParams (float mix_, float width_, float detuneCents, float delayMs_)
    {
        mix = std::max (0.0f, mix_);
        width = std::clamp (width_, 0.0f, 1.0f);
        // Drift amplitude that gives roughly +/- detuneCents of pitch movement at a ~0.7 Hz wander.
        driftAmp = std::max (0.0f, detuneCents) / 1200.0f * 0.693f * (float) sr / (juce::MathConstants<float>::twoPi * 0.7f);
        delayMs = std::max (1.0f, delayMs_);
    }

    void process (const float* in, float* outL, float* outR, int n) noexcept
    {
        const float base = delayMs * 0.001f * (float) sr;
        for (int i = 0; i < n; ++i)
        {
            buffer.push (in[i]);
            float l = 0.0f, r = 0.0f;
            for (int k = 0; k < 2; ++k)
            {
                auto& v = voices[(size_t) k];
                if (--v.count <= 0)
                {
                    v.count = (int) (sr * (0.35 + 0.2 * k));
                    v.target = v.rng.nextFloat() * 2.0f - 1.0f;
                }
                v.drift = v.target + driftCoef * (v.drift - v.target);
                const float d = base * (k == 0 ? 1.0f : 1.37f) + driftAmp * (1.0f + v.drift) + 2.0f;
                const float s = v.tone.process (buffer.readFrac (d)) * 0.9f;
                const float near = 0.5f + 0.5f * width, far = 0.5f - 0.5f * width;
                if (k == 0) { l += s * near; r += s * far; }
                else        { l += s * far;  r += s * near; }
            }
            outL[i] = l * mix;
            outR[i] = r * mix;
        }
    }

private:
    struct Voice
    {
        juce::Random rng;
        float drift = 0.0f, target = 0.0f;
        int count = 0;
        Biquad tone;
    };

    double sr = 48000.0;
    DelayLine buffer;
    std::array<Voice, 2> voices;
    float mix = 0.0f, width = 0.7f, driftAmp = 0.0f, delayMs = 15.0f, driftCoef = 0.0f;
};
} // namespace ve
