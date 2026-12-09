// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace ve
{
inline float dbToGain (float db)  { return std::pow (10.0f, db * 0.05f); }
inline float gainToDb (float g)   { return 20.0f * std::log10 (std::max (g, 1.0e-9f)); }

// One-pole coefficient for a time constant in milliseconds (0 ms = instant).
inline float poleCoef (double sampleRate, double ms)
{
    return ms <= 0.0 ? 0.0f : (float) std::exp (-1.0 / (sampleRate * ms * 0.001));
}

// Attack/release envelope follower.
struct Envelope
{
    float attack = 0.0f, release = 0.0f, value = 0.0f;

    void set (double sampleRate, double attackMs, double releaseMs)
    {
        attack = poleCoef (sampleRate, attackMs);
        release = poleCoef (sampleRate, releaseMs);
    }

    float process (float x) noexcept
    {
        const float c = x > value ? attack : release;
        value = x + c * (value - x);
        return value;
    }
};

// RBJ biquad, transposed direct form II. Coefficient setters never allocate.
struct Biquad
{
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;

    void reset() noexcept { z1 = z2 = 0.0f; }

    float process (float x) noexcept
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }

    void lowpass (double sr, double f, double q = 0.7071)
    {
        const double w = omega (sr, f), c = std::cos (w), al = std::sin (w) / (2.0 * q);
        set ((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al);
    }

    void highpass (double sr, double f, double q = 0.7071)
    {
        const double w = omega (sr, f), c = std::cos (w), al = std::sin (w) / (2.0 * q);
        set ((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
    }

    void bandpass (double sr, double f, double q)
    {
        const double w = omega (sr, f), c = std::cos (w), al = std::sin (w) / (2.0 * q);
        set (al, 0, -al, 1 + al, -2 * c, 1 - al);
    }

    void peak (double sr, double f, double q, double db)
    {
        const double A = std::pow (10.0, db / 40.0), w = omega (sr, f), c = std::cos (w), al = std::sin (w) / (2.0 * q);
        set (1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
    }

    void lowShelf (double sr, double f, double db)
    {
        const double A = std::pow (10.0, db / 40.0), w = omega (sr, f), c = std::cos (w);
        const double al = std::sin (w) / 2.0 * std::sqrt (2.0), sA = 2.0 * std::sqrt (A) * al;
        set (A * ((A + 1) - (A - 1) * c + sA), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - sA),
             (A + 1) + (A - 1) * c + sA, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - sA);
    }

    void highShelf (double sr, double f, double db)
    {
        const double A = std::pow (10.0, db / 40.0), w = omega (sr, f), c = std::cos (w);
        const double al = std::sin (w) / 2.0 * std::sqrt (2.0), sA = 2.0 * std::sqrt (A) * al;
        set (A * ((A + 1) + (A - 1) * c + sA), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - sA),
             (A + 1) - (A - 1) * c + sA, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - sA);
    }

private:
    static double omega (double sr, double f)
    {
        return 2.0 * juce::MathConstants<double>::pi * std::clamp (f, 10.0, sr * 0.45) / sr;
    }

    void set (double B0, double B1, double B2, double A0, double A1, double A2)
    {
        b0 = (float) (B0 / A0); b1 = (float) (B1 / A0); b2 = (float) (B2 / A0);
        a1 = (float) (A1 / A0); a2 = (float) (A2 / A0);
    }
};

// Power-of-two circular buffer with fractional (Hermite) reads.
struct DelayLine
{
    std::vector<float> data;
    int mask = 0, writePos = 0;

    void prepare (int minSize)
    {
        int size = 1;
        while (size < minSize) size <<= 1;
        data.assign ((size_t) size, 0.0f);
        mask = size - 1;
        writePos = 0;
    }

    void reset() { std::fill (data.begin(), data.end(), 0.0f); writePos = 0; }

    void push (float x) noexcept { data[(size_t) writePos] = x; writePos = (writePos + 1) & mask; }

    // delay in samples behind the most recently pushed sample (0 = newest)
    float read (int delay) const noexcept { return data[(size_t) ((writePos - 1 - delay) & mask)]; }

    float readFrac (float delay) const noexcept
    {
        const int i = (int) delay;
        return readFrac (i, delay - (float) i);
    }

    // The same read with the whole and fractional parts given separately. Callers that read
    // behind the newest sample by a run-dependent offset add it to `whole`: added to a float
    // delay instead, the offset would change the rounding of the fraction, so the result would
    // depend on how a host block was split.
    float readFrac (int i, float f) const noexcept
    {
        const float xm1 = read (i - 1), x0 = read (i), x1 = read (i + 1), x2 = read (i + 2);
        const float c1 = 0.5f * (x1 - xm1);
        const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
        const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
};
} // namespace ve
