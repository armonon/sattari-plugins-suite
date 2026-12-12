#pragma once

// The master limiter: the last stage before the meters, the recorders and the
// speakers. Nothing leaves louder than the ceiling, measured as TRUE peak (TruePeak.h,
// 4x oversampled), not just sample peak.
//
// It looks ahead. The audio is delayed by getLatencySamples() (about 2.7 ms: the
// true-peak interpolator's 32 samples plus a 2 ms attack), so the gain is already
// down when a peak arrives, and it gets there along a straight ramp instead of a
// jump. The previous limiter (OutputLimiter.h, kept for the sound check) had no
// lookahead: it cut the gain on the very sample that needed it, which is a small
// clip on every transient, and it never saw the peaks between samples.
//
// How the gain is made, per sample, stereo-linked:
//   need[m]  = ceiling / true peak around sample m (max of the oversampled values on
//              both sides of m), at most 1
//   held[m]  = lowest need over the last attack + 30 ms (the hold: longer than half a
//              cycle of the lowest bass, so the gain does not ride inside bass waves)
//   free[m]  = held[m], but rising back no faster than a 180 ms release
//   gain[m]  = the mean of free over the last `attack` samples, applied to the sample
//              that came in `attack - 1` samples before m
// Because every value inside that mean is at most the need of the sample it is
// applied to, the gain is always low enough: the ramp ends exactly at the peak. A
// hard clip at the ceiling stays behind it as a guard; clippedSamples() counts how
// often it had to act (it should be never).
//
// Deterministic and block-size independent: the output is a pure function of the
// input samples and the ceiling, so replaying a capture reproduces it exactly.
// No allocation after prepare(). With nothing over the ceiling the gain is exactly
// 1.0f and the output is the input delayed, bit for bit.

#include "TruePeak.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cmath>
#include <vector>

class MasterLimiter
{
public:
    static constexpr int kChannels = 2;
    static constexpr float kTruePeakMargin = 0.99655f;   // -0.03 dB

    static int attackFor (double sampleRate) noexcept    { return juce::jmax (8, (int) std::lround (sampleRateOr (sampleRate) * 0.002)); }
    static int latencyFor (double sampleRate) noexcept   { return stemdeck::TruePeakOversampler::kLatency + attackFor (sampleRate) - 1; }

    void prepare (double sampleRate)
    {
        const double rate = sampleRateOr (sampleRate);
        attack = attackFor (rate);
        window = attack + (int) std::lround (rate * 0.030);
        latency = latencyFor (rate);
        release = 1.0 - std::exp (-1.0 / (rate * 0.180));
        for (auto& d : delay) d.assign ((size_t) latency + 1, 0.0f);
        box.assign ((size_t) attack, 1.0);
        dequeValue.assign ((size_t) window + 1, 1.0f);
        dequeIndex.assign ((size_t) window + 1, 0);
        reset();
    }

    void reset() noexcept
    {
        for (auto& t : tp) t.reset();
        for (auto& d : delay) std::fill (d.begin(), d.end(), 0.0f);
        std::fill (box.begin(), box.end(), 1.0);
        delayWrite = 0; boxWrite = 0; boxSum = (double) attack;
        dqHead = dqTail = 0; index = 0;
        previousInterval = 0.0f; freeGain = 1.0; lastGain = 1.0f;
        clipped = 0;
    }

    int getLatencySamples() const noexcept { return latency; }
    // Samples the guard clip had to touch since prepare/reset. Should stay 0.
    juce::int64 clippedSamples() const noexcept { return clipped; }

    // Returns the lowest gain applied in the block (1 = untouched).
    float process (juce::AudioBuffer<float>& buffer, float ceilingDb) noexcept
    {
        const int chans = juce::jmin (kChannels, buffer.getNumChannels());
        if (chans <= 0 || latency <= 0) return 1.0f;
        float* data[kChannels] { buffer.getWritePointer (0), buffer.getWritePointer (chans > 1 ? 1 : 0) };
        return processRaw (data, chans, buffer.getNumSamples(), ceilingDb);
    }

    float processRaw (float* const* data, int chans, int numSamples, float ceilingDb) noexcept
    {
        // Hosts stress parameters across format changes; a bad setting must stop here.
        ceilingDb = std::isfinite (ceilingDb) ? juce::jlimit (-24.0f, 0.0f, ceilingDb) : -1.0f;
        const float ceiling = juce::Decibels::decibelsToGain (ceilingDb);
        float lowest = 1.0f;
        for (int i = 0; i < numSamples; ++i)
        {
            // 1. True peak around the sample kLatency back.
            float interval = 0.0f;
            float in[kChannels] {};
            for (int c = 0; c < chans; ++c)
            {
                float& s = data[c][i];
                if (! std::isfinite (s)) s = 0.0f;
                in[c] = s;
                interval = juce::jmax (interval, tp[(size_t) c].push (s));
            }
            const float around = juce::jmax (interval, previousInterval);
            previousInterval = interval;
            // Aim 0.03 dB under: the gain still moves across a crest between two
            // samples, which can lift the reconstructed peak by about 0.02 dB.
            const float aim = ceiling * kTruePeakMargin;
            const float need = around > aim ? aim / around : 1.0f;

            // 2. Lowest need over the hold window (monotonic deque).
            while (dqTail != dqHead && dequeValue[(size_t) prev (dqTail)] >= need) dqTail = prev (dqTail);
            dequeValue[(size_t) dqTail] = need; dequeIndex[(size_t) dqTail] = index; dqTail = next (dqTail);
            while (dequeIndex[(size_t) dqHead] <= index - window) dqHead = next (dqHead);
            const double held = dequeValue[(size_t) dqHead];
            ++index;

            // 3. Release, then 4. the attack ramp (moving mean).
            freeGain = juce::jmin (held, freeGain + release * (1.0 - freeGain));
            if (freeGain > 0.999999) freeGain = juce::jmin (held, 1.0);
            boxSum += freeGain - box[(size_t) boxWrite];
            box[(size_t) boxWrite] = freeGain;
            boxWrite = boxWrite + 1 == attack ? 0 : boxWrite + 1;
            float gain = (float) (boxSum / attack);
            if (gain > 1.0f || (boxSum >= (double) attack - 1.0e-9 && held >= 1.0)) gain = 1.0f;   // exactly untouched at rest
            lastGain = gain;
            lowest = juce::jmin (lowest, gain);

            // 5. Delay line: the sample `latency` back gets this gain.
            const int read = delayWrite + 1 == (int) delay[0].size() ? 0 : delayWrite + 1;
            for (int c = 0; c < chans; ++c)
            {
                auto& d = delay[(size_t) c];
                d[(size_t) delayWrite] = in[c];
                float y = d[(size_t) read] * gain;
                if (y > ceiling || y < -ceiling)
                {
                    // Float rounding of gain x sample can land a hair over; only a
                    // real miss (over 0.001 dB) counts.
                    if (std::abs (y) > ceiling * 1.000115f) ++clipped;
                    y = juce::jlimit (-ceiling, ceiling, y);
                }
                data[c][i] = y;
            }
            delayWrite = read;
        }
        return lowest;
    }

    // What the limiter would put out over the next `numSamples` if its input went
    // silent now: the audio still inside the lookahead. Does not change this limiter.
    // For closing a recording that must line up with the input (message thread).
    void renderTail (juce::AudioBuffer<float>& dest, int numSamples, float ceilingDb) const
    {
        MasterLimiter copy (*this);
        dest.setSize (kChannels, numSamples, false, false, true);
        dest.clear();
        float* d[kChannels] { dest.getWritePointer (0), dest.getWritePointer (1) };
        copy.processRaw (d, kChannels, numSamples, ceilingDb);
    }

private:
    static double sampleRateOr (double r) noexcept { return r > 0.0 ? r : 44100.0; }
    int next (int i) const noexcept { return i + 1 == (int) dequeValue.size() ? 0 : i + 1; }
    int prev (int i) const noexcept { return i == 0 ? (int) dequeValue.size() - 1 : i - 1; }

    std::array<stemdeck::TruePeakOversampler, kChannels> tp {};
    std::array<std::vector<float>, kChannels> delay;
    std::vector<double> box;
    std::vector<float> dequeValue;
    std::vector<juce::int64> dequeIndex;
    int attack = 88, window = 1411, latency = 0, delayWrite = 0, boxWrite = 0, dqHead = 0, dqTail = 0;
    juce::int64 index = 0, clipped = 0;
    double release = 0.0001, boxSum = 88.0, freeGain = 1.0;
    float previousInterval = 0.0f, lastGain = 1.0f;
};
