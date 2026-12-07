// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "../Params.h"
#include <juce_audio_basics/juce_audio_basics.h>

namespace ve
{
// Space: fully wet reverb and tempo-synced ping-pong delay returns.
// Both duck while the vocal is active and open up in the gaps (Smart Reverb, Punctuation Delay).
class SpaceProcessor
{
public:
    static constexpr int maxChunk = 64;

    struct Settings
    {
        int mode = SpaceRoom;
        float reverbSend = 0.0f, size = 0.5f, damp = 0.5f, preDelayMs = 20.0f;
        float delaySend = 0.0f, feedback = 0.3f, reverbDuck = 0.5f, delayDuck = 0.7f;
        double bpm = 120.0;
    };

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        reverb.setSampleRate (sr);
        preDelay.prepare ((int) (sr * 0.2) + 8);
        delayL.prepare ((int) (sr * 2.6) + 8);
        delayR.prepare ((int) (sr * 2.6) + 8);
        atmosHp.highpass (sr, 400.0);
        for (auto* f : { &fbLpL, &fbLpR }) f->lowpass (sr, 4000.0);
        for (auto* f : { &fbHpL, &fbHpR }) f->highpass (sr, 200.0);
        delayCoef = poleCoef (sr, 80.0);
        duckCoef = poleCoef (sr, 60.0);
        reset();
    }

    void reset()
    {
        reverb.reset();
        preDelay.reset(); delayL.reset(); delayR.reset();
        for (auto* f : { &atmosHp, &fbLpL, &fbLpR, &fbHpL, &fbHpR }) f->reset();
        delaySamples = -1.0f;
        revGain = delGain = 1.0f;
        lastParams = {};
        lastParams.roomSize = -1.0f;
    }

    void setSettings (const Settings& s)
    {
        settings = s;
        juce::Reverb::Parameters p;
        p.roomSize = std::clamp (s.size, 0.0f, 1.0f);
        p.damping = std::clamp (s.damp, 0.0f, 1.0f);
        p.wetLevel = 0.33f;
        p.dryLevel = 0.0f;
        p.width = s.mode == SpaceAtmosphere ? 1.0f : 0.85f;
        p.freezeMode = 0.0f;
        if (std::abs (p.roomSize - lastParams.roomSize) > 0.002f || std::abs (p.damping - lastParams.damping) > 0.002f
            || std::abs (p.width - lastParams.width) > 0.001f)
        {
            reverb.setParameters (p);
            lastParams = p;
        }

        const double beats = s.mode == SpaceEcho ? 0.5 : s.mode == SpaceAtmosphere ? 1.0 : 0.75;
        const double bpm = std::clamp (s.bpm, 40.0, 300.0);
        targetDelay = (float) std::min (60.0 / bpm * beats * sr, sr * 2.5);
        if (delaySamples < 0.0f) delaySamples = targetDelay;
    }

    // revIn feeds the reverb, delIn feeds the delay; activity (0..1) drives the ducking.
    void process (const float* revIn, const float* delIn, float* outL, float* outR, int n, float activity) noexcept
    {
        jassert (n <= maxChunk);
        const auto& s = settings;
        const int pre = std::clamp ((int) (s.preDelayMs * 0.001f * (float) sr), 0, preDelay.mask - 1);
        const float fb = std::clamp (s.feedback, 0.0f, 0.95f);
        const float revTarget = 1.0f - std::clamp (s.reverbDuck, 0.0f, 1.0f) * activity;
        const float delTarget = 1.0f - std::clamp (s.delayDuck, 0.0f, 1.0f) * activity;

        float wetL[maxChunk], wetR[maxChunk];
        for (int i = 0; i < n; ++i)
        {
            preDelay.push (revIn[i] * s.reverbSend);
            float v = preDelay.read (pre);
            if (s.mode == SpaceAtmosphere) v = atmosHp.process (v);
            wetL[i] = wetR[i] = v;
        }
        reverb.processStereo (wetL, wetR, n);

        for (int i = 0; i < n; ++i)
        {
            delaySamples = targetDelay + delayCoef * (delaySamples - targetDelay);
            const float readL = delayL.readFrac (delaySamples);
            const float readR = delayR.readFrac (delaySamples);
            delayL.push (delIn[i] * s.delaySend + fbHpR.process (fbLpR.process (readR)) * fb);
            delayR.push (fbHpL.process (fbLpL.process (readL)) * fb);

            revGain = revTarget + duckCoef * (revGain - revTarget);
            delGain = delTarget + duckCoef * (delGain - delTarget);
            outL[i] = wetL[i] * revGain + readL * delGain;
            outR[i] = wetR[i] * revGain + readR * delGain;
        }
    }

private:
    double sr = 48000.0;
    juce::Reverb reverb;
    juce::Reverb::Parameters lastParams;
    DelayLine preDelay, delayL, delayR;
    Biquad atmosHp, fbLpL, fbLpR, fbHpL, fbHpR;
    Settings settings;
    float delaySamples = -1.0f, targetDelay = 24000.0f, delayCoef = 0.0f;
    float revGain = 1.0f, delGain = 1.0f, duckCoef = 0.0f;
};
} // namespace ve
