// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "Lock.h"

namespace ve
{
// Performance Map analysis. Measures energy (whisper -> projected) and delivery (rap -> sung),
// then moves the dot with smoothing and hysteresis, inside the Expression radius.
// Samples are accumulated one at a time and evaluated at fixed chunk boundaries, so results
// do not depend on the host's block size.
class PerformanceAnalyzer
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate;
        bright.highpass (sr, 3000.0);
        reset();
    }

    void reset()
    {
        bright.reset();
        sumSq = sumBright = 0.0;
        count = 0;
        activity = 0.0f;
        slowDb = -60.0f;
        brightness = 0.0f;
        voicedAvg = 0.0f;
        targetX = targetY = rawX = rawY = 0.5f;
        onsetPulse = sustain = whisper = 0.0f;
        fastDb = -90.0f;
        refractory = 0;
        onsets = 0;
        posX = posY = 0.5f;
        dotX = dotY = 0.5f;
    }

    void push (float x) noexcept
    {
        const float b = bright.process (x);
        sumSq += (double) x * x;
        sumBright += (double) b * b;
        ++count;
    }

    // `pitch` is the first Lock in the rack, or nullptr when no slot holds Lock (the
    // delivery axis then reads as unvoiced).
    void finishChunk (const LockStage* pitch, float expression) noexcept
    {
        if (count == 0) return;
        const float sec = (float) count / (float) sr;
        const float levelDb = gainToDb ((float) std::sqrt (sumSq / count));
        const float brightRatio = sumSq > 1.0e-12 ? (float) (sumBright / sumSq) : 0.0f;
        sumSq = sumBright = 0.0;
        count = 0;

        auto smooth = [sec] (float& v, float target, float ms)
        {
            v = target + std::exp (-sec / (ms * 0.001f)) * (v - target);
        };

        // Syllable onsets: a jump of the chunk level well above its recent floor.
        if (refractory > 0) --refractory;
        if (levelDb > -45.0f && levelDb - fastDb > 9.0f && refractory == 0)
        {
            onsetPulse = 1.0f;
            refractory = (int) (0.06f / sec);
            ++onsets;
        }
        smooth (fastDb, levelDb, levelDb > fastDb ? 25.0f : 60.0f);
        onsetPulse *= std::exp (-sec / 0.08f);

        const float actTarget = std::clamp ((levelDb + 50.0f) / 14.0f, 0.0f, 1.0f);
        smooth (activity, actTarget, actTarget > activity ? 20.0f : 250.0f);

        if (activity > 0.35f)
        {
            smooth (slowDb, levelDb, levelDb > slowDb ? 60.0f : 400.0f);
            smooth (brightness, brightRatio, 150.0f);
            smooth (voicedAvg, pitch != nullptr && pitch->isVoiced() ? 1.0f : 0.0f, 400.0f);

            const float energy = std::clamp ((slowDb + 42.0f) / 30.0f, 0.0f, 1.0f) * 0.8f
                               + std::clamp (brightness * 4.0f, 0.0f, 1.0f) * 0.2f
                               - (1.0f - voicedAvg) * 0.1f;
            const float hold = std::clamp ((pitch != nullptr ? pitch->getHoldSec() : 0.0f) / 0.45f, 0.0f, 1.0f);
            const float steady = 1.0f - std::clamp ((pitch != nullptr ? pitch->getJitter() : 0.0f) / 0.6f, 0.0f, 1.0f);
            const float sung = voicedAvg * (0.55f * hold + 0.45f * steady);

            smooth (sustain, std::clamp ((pitch != nullptr ? pitch->getHoldSec() : 0.0f) - 0.35f, 0.0f, 0.5f) * 2.0f, 60.0f);
            smooth (whisper, std::clamp (brightness * 6.0f, 0.0f, 1.0f) * (1.0f - voicedAvg), 200.0f);

            rawX = std::clamp (sung, 0.0f, 1.0f);
            rawY = std::clamp (energy, 0.0f, 1.0f);

            // Hysteresis: the target only moves after a clear change.
            if (std::abs (rawX - targetX) > 0.05f) targetX = rawX;
            if (std::abs (rawY - targetY) > 0.05f) targetY = rawY;
        }
        else
        {
            smooth (sustain, 0.0f, 60.0f);
        }
        // While silent the target holds, so the dot stays where the last phrase left it.

        smooth (posX, targetX, 250.0f);
        smooth (posY, targetY, 250.0f);

        const float radius = std::clamp (expression, 0.0f, 1.0f) * 0.7072f;
        float dx = posX - homeX, dy = posY - homeY;
        const float len = std::sqrt (dx * dx + dy * dy);
        if (len > radius)
        {
            const float scale = len > 1.0e-9f ? radius / len : 0.0f;
            dx *= scale;
            dy *= scale;
        }
        dotX = std::clamp (homeX + dx, 0.0f, 1.0f);
        dotY = std::clamp (homeY + dy, 0.0f, 1.0f);
    }

    float getActivity() const { return activity; }
    // Expression features (0..1): syllable onset pulse, held note, breathy/whispered delivery.
    float getOnset() const    { return onsetPulse; }
    float getSustain() const  { return sustain; }
    float getWhisper() const  { return whisper; }
    float getEnergy() const   { return rawY; }
    float getDelivery() const { return rawX; }
    int getOnsetCount() const { return onsets; }
    float getDotX() const     { return dotX; }
    float getDotY() const     { return dotY; }

    static constexpr float homeX = 0.5f, homeY = 0.5f;

private:
    double sr = 48000.0;
    Biquad bright;
    double sumSq = 0.0, sumBright = 0.0;
    int count = 0;
    float activity = 0.0f, slowDb = -60.0f, brightness = 0.0f, voicedAvg = 0.0f;
    float targetX = 0.5f, targetY = 0.5f, rawX = 0.5f, rawY = 0.5f;
    float posX = 0.5f, posY = 0.5f, dotX = 0.5f, dotY = 0.5f;
    float onsetPulse = 0.0f, sustain = 0.0f, whisper = 0.0f, fastDb = -90.0f;
    int refractory = 0, onsets = 0;
};
} // namespace ve
