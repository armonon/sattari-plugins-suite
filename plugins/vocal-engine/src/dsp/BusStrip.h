// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include <array>

namespace ve
{
// One internal bus's channel strip: low/high cut, leveling compressor, drive, width,
// pan and level with mute and solo. Stereo, in place, allocation-free.
// Every value is smoothed, so automation and mixer moves never click. The cut filters
// always run (their state stays primed) and are blended in and out over 10 ms rather than
// switched, and Drive has unity small-signal gain, so turning it on never jumps in level.
struct BusSettings
{
    float levelDb = 0.0f, pan = 0.0f, width = 1.0f;
    bool mute = false, solo = false;
    float lowCutHz = 20.0f, highCutHz = 20000.0f, drive = 0.0f, comp = 0.0f;
    float reverbSend = 1.0f, delaySend = 1.0f, atmosSend = 1.0f;
};

// Two-pole TPT state-variable filter (Zavalishin): the same bilinear, pre-warped response
// as an RBJ biquad, but its state stays meaningful when the cut-off moves, so the bus cuts
// can glide while they are heard.
struct BusSvf
{
    float g = 0.0f, k = 1.41421356f, a1 = 1.0f, a2 = 0.0f, a3 = 0.0f, ic1 = 0.0f, ic2 = 0.0f;
    void set (double sampleRate, double hz, double q = 0.7071)
    {
        g = (float) std::tan (juce::MathConstants<double>::pi * std::clamp (hz, 10.0, sampleRate * 0.45) / sampleRate);
        k = (float) (1.0 / q);
        a1 = 1.0f / (1.0f + g * (g + k)); a2 = g * a1; a3 = g * a2;
    }
    void reset() noexcept { ic1 = ic2 = 0.0f; }
    float lowpass (float x) noexcept  { float lp, hp; tick (x, lp, hp); return lp; }
    float highpass (float x) noexcept { float lp, hp; tick (x, lp, hp); return hp; }
    void tick (float x, float& lp, float& hp) noexcept
    {
        const float v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1; ic2 = 2.0f * v2 - ic2;
        lp = v2; hp = x - k * v1 - v2;
    }
};

class BusStrip
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate;
        smooth = poleCoef (sr, 15.0);
        cutStep = 1.0f / (float) std::max (1.0, sr * 0.01);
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
        lowOn = lo > 21.0f;
        highOn = hi < 19900.0f;
        // A cut is switched in at its new corner while its blend is still at zero, switched out
        // at its old corner until the blend has reached zero, and only a corner that moves
        // while the cut is fully heard glides (in octaves, once per control chunk). So a running
        // filter never jumps its coefficients while it is heard.
        const auto corner = [this] (float now, float goal, bool on, float mix)
        {
            if (! primed || mix <= 0.0f) return goal;
            if (! on || mix < 1.0f) return now;
            const float next = goal * std::pow (now / goal, 0.9f);
            return std::abs (next / goal - 1.0f) < 1.0e-3f ? goal : next;
        };
        lowHz = corner (lowHz, lo, lowOn, lowMix);
        highHz = corner (highHz, hi, highOn, highMix);
        if (std::abs (lowHz - lastLow) > 0.01f * lastLow || (juce::exactlyEqual (lowHz, lo) && ! juce::exactlyEqual (lowHz, lastLow)))
        {
            lastLow = lowHz;
            for (auto* f : { &lowL[0], &lowL[1], &lowR[0], &lowR[1] }) f->set (sr, lowHz);
        }
        if (std::abs (highHz - lastHigh) > 0.01f * lastHigh || (juce::exactlyEqual (highHz, hi) && ! juce::exactlyEqual (highHz, lastHigh)))
        {
            lastHigh = highHz;
            for (auto* f : { &highL[0], &highL[1], &highR[0], &highR[1] }) f->set (sr, highHz);
        }
        if (! primed)
        {
            gain = target; soloGain = soloTarget; widthNow = s.width; driveNow = s.drive; compNow = s.comp;
            lowMix = lowOn ? 1.0f : 0.0f; highMix = highOn ? 1.0f : 0.0f;
            primed = true;
        }
    }

    // Post-fader gain this chunk ended on (for send scaling by callers that need it).
    float currentGain() const { return gain; }
    const BusSettings& current() const { return settings; }

    // In place. When sendL/sendR are given they receive the post-fader signal before the
    // solo gate, for the caller's sends.
    void process (float* l, float* r, int n, float* sendL = nullptr, float* sendR = nullptr) noexcept
    {
        // A silent bus at rest: zero input, every filter and the envelope at exactly zero and
        // every smoother where its next step would leave it. Running the loop would write zeros
        // and leave every state as it is, so skipping it is exact (an empty layer or return
        // costs a scan of its input instead of a strip per sample).
        if (atRest (l, r, n))
        {
            std::fill (l, l + n, 0.0f);
            std::fill (r, r + n, 0.0f);
            if (sendL != nullptr) { std::fill (sendL, sendL + n, 0.0f); std::fill (sendR, sendR + n, 0.0f); }
            return;
        }
        const auto& s = settings;
        const float panL = std::cos ((juce::jlimit (-1.0f, 1.0f, s.pan) + 1.0f) * juce::MathConstants<float>::pi * 0.25f) * juce::MathConstants<float>::sqrt2;
        const float panR = std::sin ((juce::jlimit (-1.0f, 1.0f, s.pan) + 1.0f) * juce::MathConstants<float>::pi * 0.25f) * juce::MathConstants<float>::sqrt2;
        for (int i = 0; i < n; ++i)
        {
            float a = l[i], b = r[i];
            // Cuts: always filtered, blended by a 10 ms S-curve; exact when settled.
            lowMix = lowOn ? std::min (1.0f, lowMix + cutStep) : std::max (0.0f, lowMix - cutStep);
            highMix = highOn ? std::min (1.0f, highMix + cutStep) : std::max (0.0f, highMix - cutStep);
            {
                const float fa = lowL[1].highpass (lowL[0].highpass (a)), fb = lowR[1].highpass (lowR[0].highpass (b));
                if (lowMix >= 1.0f) { a = fa; b = fb; }
                else if (lowMix > 0.0f) { const float m = sCurve (lowMix); a += m * (fa - a); b += m * (fb - b); }
            }
            {
                const float fa = highL[1].lowpass (highL[0].lowpass (a)), fb = highR[1].lowpass (highR[0].lowpass (b));
                if (highMix >= 1.0f) { a = fa; b = fb; }
                else if (highMix > 0.0f) { const float m = sCurve (highMix); a += m * (fa - a); b += m * (fb - b); }
            }

            compNow = s.comp + smooth * (compNow - s.comp);
            if (compNow > 0.001f)
            {
                // Leveling: threshold falls to -30 dB and ratio rises to 4:1 as Comp goes up.
                const float e = env.process (std::max (std::abs (a), std::abs (b)));
                const float threshold = -6.0f - 24.0f * compNow, ratio = 1.0f + 3.0f * compNow;
                if (! juce::exactlyEqual (compNow, cachedComp))
                {
                    // Below the threshold the gain is the make-up alone: worked out once per
                    // Comp value. The envelope is compared in gain, with 0.1 % (0.009 dB) of
                    // margin so a level right at the threshold still takes the exact dB path.
                    cachedComp = compNow;
                    cachedMakeup = dbToGain (compNow * 6.0f);
                    quietBelow = dbToGain (threshold) * 0.999f;
                }
                float g = cachedMakeup;
                if (e >= quietBelow)
                {
                    const float over = gainToDb (e) - threshold;
                    const float gr = over > 0.0f ? over * (1.0f - 1.0f / ratio) : 0.0f;
                    g = dbToGain (-gr + compNow * 6.0f);
                }
                a *= g; b *= g;
            }

            driveNow = s.drive + smooth * (driveNow - s.drive);
            if (driveNow > 1.0e-4f)
            {
                // tanh (d x) / d: unity gain for small signals at every setting and continuous
                // from drive 0 (it tends to x as d -> 0); louder peaks are rounded off, never
                // raised, so Drive adds harmonics without adding level.
                const float d = driveNow * maxDrive, inv = 1.0f / d;
                a = std::tanh (a * d) * inv;
                b = std::tanh (b * d) * inv;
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
    bool atRest (const float* l, const float* r, int n) const noexcept
    {
        const auto& s = settings;
        const auto still = [this] (float now, float goal) { return juce::exactlyEqual (goal + smooth * (now - goal), now); };
        if (! juce::exactlyEqual (env.value, 0.0f)) return false;
        if (! (lowMix <= 0.0f || lowMix >= 1.0f) || ! (highMix <= 0.0f || highMix >= 1.0f)) return false;
        if (lowOn != (lowMix >= 1.0f) || highOn != (highMix >= 1.0f)) return false;
        for (auto* bank : { &lowL, &lowR, &highL, &highR })
            for (auto& f : *bank)
                if (! juce::exactlyEqual (f.ic1, 0.0f) || ! juce::exactlyEqual (f.ic2, 0.0f)) return false;
        const float panL = std::cos ((juce::jlimit (-1.0f, 1.0f, s.pan) + 1.0f) * juce::MathConstants<float>::pi * 0.25f) * juce::MathConstants<float>::sqrt2;
        const float panR = std::sin ((juce::jlimit (-1.0f, 1.0f, s.pan) + 1.0f) * juce::MathConstants<float>::pi * 0.25f) * juce::MathConstants<float>::sqrt2;
        if (! still (compNow, s.comp) || ! still (driveNow, s.drive) || ! still (widthNow, s.width) || ! still (gain, target)
            || ! still (soloGain, soloTarget) || ! still (gainL, panL) || ! still (gainR, panR)) return false;
        for (int i = 0; i < n; ++i)
            if (! juce::exactlyEqual (l[i], 0.0f) || ! juce::exactlyEqual (r[i], 0.0f)) return false;
        return true;
    }

    double sr = 48000.0;
    float cachedComp = -1.0f, cachedMakeup = 1.0f, quietBelow = 0.0f;
    BusSettings settings;
    std::array<BusSvf, 2> lowL, lowR, highL, highR;
    static float sCurve (float x) noexcept { return 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * x); }
    Envelope env;
    float smooth = 0.0f, gain = 1.0f, target = 1.0f, soloGain = 1.0f, soloTarget = 1.0f, gainL = 1.0f, gainR = 1.0f;
    float widthNow = 1.0f, driveNow = 0.0f, compNow = 0.0f, lastLow = -1.0f, lastHigh = -1.0f;
    float lowMix = 0.0f, highMix = 0.0f, cutStep = 0.002f, lowHz = 20.0f, highHz = 20000.0f;
    bool lowOn = false, highOn = false, primed = false;
    static constexpr float maxDrive = 6.0f;
};

// Mixer state for every bus, published to the stages once per control chunk.
struct MixerSettings
{
    std::array<BusSettings, 8> bus {};
    bool anySolo = false;
    bool soloed (int b) const { return ! anySolo || bus[(size_t) b].solo; }
};
} // namespace ve
