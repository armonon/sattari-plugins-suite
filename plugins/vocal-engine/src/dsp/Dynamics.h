// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "../Params.h"

namespace ve
{
// Gentle downward expander that keeps room noise out of the compressor.
class Gate
{
public:
    void prepare (double sampleRate)
    {
        env.set (sampleRate, 1.0, 50.0);
        openCoef = poleCoef (sampleRate, 2.0);
        closeCoef = poleCoef (sampleRate, 80.0);
        reset();
    }

    void reset() { env.value = 0.0f; gain = 1.0f; }

    void process (float* x, int n, float thresholdDb) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            const float levelDb = gainToDb (env.process (std::abs (x[i])));
            const float target = levelDb < thresholdDb ? dbToGain (std::max (-30.0f, levelDb - thresholdDb)) : 1.0f;
            const float c = target < gain ? closeCoef : openCoef;
            gain = target + c * (gain - target);
            x[i] *= gain;
        }
    }

private:
    Envelope env;
    float gain = 1.0f, openCoef = 0.0f, closeCoef = 0.0f;
};

// Impact: main compressor, parallel compression and transient emphasis.
class ImpactProcessor
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate;
        parallel.set (sr, 1.0, 60.0);
        fast.set (sr, 1.0, 20.0);
        slow.set (sr, 15.0, 150.0);
        setMode (ImpactPunch);
        reset();
    }

    void reset() { detector.value = parallel.value = fast.value = slow.value = 0.0f; }

    // speed scales the mode's attack and release (Level 2 "Speed": > 1 is faster).
    void setMode (int newMode, float speed = 1.0f)
    {
        speed = juce::jlimit (0.25f, 4.0f, speed);
        if (newMode == mode && std::abs (speed - modeSpeed) < 0.001f) return;
        mode = newMode;
        modeSpeed = speed;
        switch (mode)
        {
            case ImpactSmooth:     detector.set (sr, 15.0 / speed, 200.0 / speed); transientScale = 0.3f; break;
            case ImpactAggressive: detector.set (sr, 0.8 / speed, 45.0 / speed);   transientScale = 1.2f; break;
            default:               detector.set (sr, 6.0 / speed, 90.0 / speed);   transientScale = 1.0f; break;
        }
    }

    void setParams (int newMode, float thresholdDb, float ratio_, float parallelMix_, float transient_, float speed = 1.0f)
    {
        setMode (newMode, speed);
        threshold = thresholdDb;
        ratio = std::max (1.0f, ratio_);
        parallelMix = std::max (0.0f, parallelMix_);
        transient = std::max (0.0f, transient_) * transientScale;
    }

    void process (float* x, int n) noexcept
    {
        constexpr float knee = 6.0f, parThreshold = -38.0f, parRatio = 12.0f;
        const float slope = 1.0f - 1.0f / ratio;
        const float makeup = std::clamp (-threshold * slope * 0.4f, 0.0f, 12.0f);
        const float parSlope = 1.0f - 1.0f / parRatio;
        const float parMakeup = std::min (20.0f, -parThreshold * parSlope * 0.55f);
        const float norm = 1.0f / (1.0f + parallelMix * 0.5f);

        for (int i = 0; i < n; ++i)
        {
            const float in = x[i], a = std::abs (in);

            const float over = gainToDb (detector.process (a)) - threshold;
            float gr = 0.0f;
            if (over >= knee * 0.5f)       gr = over * slope;
            else if (over > -knee * 0.5f)  { const float t = over + knee * 0.5f; gr = slope * t * t / (2.0f * knee); }
            const float mainOut = in * dbToGain (makeup - gr);

            const float pOver = gainToDb (parallel.process (a)) - parThreshold;
            const float pOut = in * dbToGain (parMakeup - (pOver > 0.0f ? pOver * parSlope : 0.0f));

            const float tr = std::max (0.0f, gainToDb (fast.process (a)) - gainToDb (slow.process (a)));
            const float tGain = dbToGain (std::min (9.0f, transient * tr * 0.8f));

            x[i] = (mainOut + parallelMix * pOut) * tGain * norm;
        }
    }

private:
    double sr = 48000.0;
    Envelope detector, parallel, fast, slow;
    int mode = -1;
    float modeSpeed = 1.0f;
    float threshold = -12.0f, ratio = 3.0f, parallelMix = 0.0f, transient = 0.0f, transientScale = 1.0f;
};

// Stereo peak limiter. Lookahead 0 in Tracking mode; a short lookahead in Mix mode.
class Limiter
{
public:
    void prepare (double sampleRate, int maxLookahead)
    {
        releaseCoef = poleCoef (sampleRate, 80.0);
        delayL.prepare (maxLookahead + 2);
        delayR.prepare (maxLookahead + 2);
        gains.prepare (maxLookahead + 2);
        reset();
    }

    void setLookahead (int samples)
    {
        lookahead = samples;
        attackCoef = samples > 0 ? std::exp (-5.0f / (float) samples) : 0.0f;
        reset();
    }

    int getLookahead() const { return lookahead; }

    void reset() { delayL.reset(); delayR.reset(); gains.reset(); env = 1.0f; }

    void process (float* l, float* r, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            const float pk = std::max (std::abs (l[i]), std::abs (r[i]));
            gains.push (pk > ceiling ? ceiling / pk : 1.0f);   // NaN compares false: unity, and safeClamp silences it
            delayL.push (l[i]);
            delayR.push (r[i]);

            float target = 1.0f;
            for (int k = 0; k <= lookahead; ++k)
                target = std::min (target, gains.read (k));

            if (target < env) env = target + attackCoef * (env - target);
            else              env = target + releaseCoef * (env - target);

            l[i] = safeClamp (delayL.read (lookahead) * env);
            r[i] = safeClamp (delayR.read (lookahead) * env);
        }
    }

    // std::clamp passes NaN through; a non-finite sample becomes silence instead.
    static float safeClamp (float v) noexcept { return std::isfinite (v) ? std::clamp (v, -ceiling, ceiling) : 0.0f; }

    static constexpr float ceiling = 0.891251f; // -1 dBFS sample peak

private:
    DelayLine delayL, delayR, gains;
    int lookahead = 0;
    float env = 1.0f, attackCoef = 0.0f, releaseCoef = 0.0f;
};
} // namespace ve
