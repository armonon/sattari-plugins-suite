// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "../Params.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace ve
{
// Motion: modulation effects on the voice, in five characters. No pitch correction: the
// voice is never moved toward a note. (Chorus and Flanger read a moving delay, which bends
// the copy's pitch by a few cents while the delay changes, as any tape or BBD chorus does.)
//
//   Chorus   two copies on slowly moving 8-24 ms delays, blended under the voice
//   Flanger  one copy on a 0.3-5 ms sweeping delay with feedback: the jet sweep
//   Phaser   six all-pass stages swept between 200 Hz and 3 kHz, with feedback
//   Tremolo  the level pulses with a sine LFO
//   Filter   a resonant band-pass swept by the voice's own level and a slow LFO (auto-wah)
//
// Knob 0 is dry: the wet blend is 0 and the output equals the input sample for sample.
// Rate, depth, feedback and mix are smoothed per sample, so automation does not click. A mode
// change fades the wet path out, switches, and fades it back in (about 10 ms each way).
// Zero latency; no allocation after prepare().
class MotionProcessor
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        const int maxDelay = (int) std::ceil (sr * 0.040) + 8;   // 40 ms covers the chorus sweep
        size = 1;
        while (size < maxDelay) size <<= 1;
        ring.assign ((size_t) size, 0.0f);
        smoothCoef = 1.0f - poleCoef (sr, 20.0);   // per-sample step toward the target
        fadeStep = (float) (1.0 / (0.010 * sr));
        env.set (sr, 4.0, 120.0);
        reset();
    }

    void reset()
    {
        std::fill (ring.begin(), ring.end(), 0.0f);
        write = 0;
        phase = 0.0;
        fb = 0.0f;
        ap.fill (0.0f);
        lp = bp = 0.0f;
        env.value = 0.0f;
        mode = pendingMode;
        fade = 1.0f;
        rate = targetRate; depth = targetDepth; feedback = targetFeedback; mix = targetMix;
    }

    // rateHz 0.05..12, depth 0..1, feedback 0..0.9, mix 0..1 (0 = dry).
    void setParams (int mode_, float rateHz, float depth_, float feedback_, float mix_)
    {
        pendingMode = std::clamp (mode_, 0, 4);
        targetRate = std::clamp (finiteOr (rateHz, 1.0f), 0.05f, 12.0f);
        targetDepth = std::clamp (finiteOr (depth_, 0.0f), 0.0f, 1.0f);
        targetFeedback = std::clamp (finiteOr (feedback_, 0.0f), 0.0f, 0.9f);
        targetMix = std::clamp (finiteOr (mix_, 0.0f), 0.0f, 1.0f);
    }

    int getMode() const { return mode; }

    void process (float* x, int n) noexcept
    {
        if (ring.size() < 8) return;   // not prepared: pass the input through
        const double twoPi = juce::MathConstants<double>::twoPi;
        for (int i = 0; i < n; ++i)
        {
            rate += smoothCoef * (targetRate - rate);
            depth += smoothCoef * (targetDepth - depth);
            feedback += smoothCoef * (targetFeedback - feedback);
            mix += smoothCoef * (targetMix - mix);

            // A mode change: fade the wet path out, then switch with fresh state, then back in.
            if (pendingMode != mode)
            {
                fade -= fadeStep;
                if (fade <= 0.0f) { fade = 0.0f; switchMode(); }
            }
            else if (fade < 1.0f)
            {
                fade = std::min (1.0f, fade + fadeStep);
            }

            const float in = x[i];
            phase += (double) rate / sr;
            if (phase >= 1.0) phase -= 1.0;
            const float lfo = (float) std::sin (twoPi * phase);   // -1..1
            float wet = in, blend = 0.0f;
            // The delay line hears the input in every mode, so switching into Chorus or
            // Flanger reads real history instead of silence (or a stale stretch) that would
            // step in once the tap reached it.
            push (in + (mode == MotionChorus ? 0.25f * feedback * fb : mode == MotionFlanger ? feedback * fb : 0.0f));

            switch (mode)
            {
                case MotionChorus:
                {
                    const float base = 0.012f * (float) sr, sweep = (0.002f + 0.006f * depth) * (float) sr;
                    const float lfo2 = (float) std::sin (twoPi * (phase + 0.25));
                    const float a = read (base + sweep * (0.5f + 0.5f * lfo));
                    const float b = read (base * 1.4f + sweep * (0.5f + 0.5f * lfo2));
                    wet = 0.5f * (a + b);
                    fb = wet;
                    blend = 0.5f * mix;
                    break;
                }
                case MotionFlanger:
                {
                    const float d = (0.0003f + (0.0007f + 0.004f * depth) * (0.5f + 0.5f * lfo)) * (float) sr;
                    wet = read (d);
                    fb = wet;
                    blend = 0.5f * mix;
                    break;
                }
                case MotionPhaser:
                {
                    const float lo = 200.0f, hi = 200.0f + 2800.0f * (0.3f + 0.7f * depth);
                    const float f = lo * std::pow (hi / lo, 0.5f + 0.5f * lfo);
                    const float t = std::tan (juce::MathConstants<float>::pi * std::min (f, 0.45f * (float) sr) / (float) sr);
                    const float c = (t - 1.0f) / (t + 1.0f);
                    float s = in + 0.7f * feedback * fb;
                    for (auto& z : ap)
                    {
                        const float y = c * s + z;
                        z = s - c * y;
                        s = y;
                    }
                    wet = s;
                    fb = s;
                    blend = 0.5f * mix;
                    break;
                }
                case MotionTremolo:
                {
                    wet = in * (1.0f - depth * (0.5f + 0.5f * lfo));
                    blend = mix;
                    break;
                }
                default:   // MotionFilter
                {
                    const float level = env.process (std::abs (in));
                    const float drive = std::clamp (level * 8.0f, 0.0f, 1.0f);
                    const float octaves = 4.0f * depth * drive + 0.6f * depth * lfo;
                    const float f = std::clamp (350.0f * std::exp2 (octaves), 60.0f, 0.4f * (float) sr);
                    const float g = std::tan (juce::MathConstants<float>::pi * f / (float) sr);
                    const float k = 2.0f - 1.7f * feedback;   // feedback = resonance
                    const float hp = (in - (k + g) * bp - lp) / (1.0f + g * (k + g));
                    const float v1 = g * hp;
                    const float bpNew = v1 + bp;
                    const float v2 = g * bpNew;
                    const float lpNew = v2 + lp;
                    bp = bpNew + v1;
                    lp = lpNew + v2;
                    wet = 1.6f * bpNew + 0.4f * lpNew;
                    blend = mix;
                    break;
                }
            }

            if (! std::isfinite (wet)) { resetState(); wet = in; }
            // Flush denormals from the recursive state.
            if (std::abs (fb) < 1.0e-15f) fb = 0.0f;
            const float w = blend * fade;
            x[i] = in + w * (wet - in);
        }
    }

private:
    static float finiteOr (float v, float fallback) { return std::isfinite (v) ? v : fallback; }

    void push (float v) noexcept
    {
        ring[(size_t) write] = v;
        write = (write + 1) & (size - 1);
    }

    // Linear interpolation, `delay` samples behind the newest sample written.
    float read (float delay) const noexcept
    {
        const float d = std::clamp (delay, 1.0f, (float) (size - 4));
        const int whole = (int) d;
        const float frac = d - (float) whole;
        const int i0 = (write - 1 - whole) & (size - 1);
        const int i1 = (i0 - 1) & (size - 1);
        return ring[(size_t) i0] + frac * (ring[(size_t) i1] - ring[(size_t) i0]);
    }

    void resetState() noexcept
    {
        std::fill (ring.begin(), ring.end(), 0.0f);
        clearRecursion();
    }

    void clearRecursion() noexcept
    {
        fb = 0.0f;
        ap.fill (0.0f);
        lp = bp = 0.0f;
        env.value = 0.0f;
    }

    // The wet path is silent here (faded out): the recursive state starts fresh, the input
    // history is kept.
    void switchMode() noexcept
    {
        mode = pendingMode;
        clearRecursion();
    }

    double sr = 48000.0, phase = 0.0;
    std::vector<float> ring;
    int size = 1, write = 0;
    std::array<float, 6> ap {};
    float lp = 0.0f, bp = 0.0f, fb = 0.0f;
    Envelope env;
    int mode = MotionChorus, pendingMode = MotionChorus;
    float fade = 1.0f, fadeStep = 0.001f, smoothCoef = 0.01f;
    float rate = 1.0f, depth = 0.5f, feedback = 0.0f, mix = 0.0f;
    float targetRate = 1.0f, targetDepth = 0.5f, targetFeedback = 0.0f, targetMix = 0.0f;
};
} // namespace ve
