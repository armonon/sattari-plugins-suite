#pragma once

#include <algorithm>
#include <cmath>
#include <sattari_audio_core/SattariPitchDetector.h>

namespace sattari::subconjurer
{
// Input pointers remain readable throughout this synchronous feed. Detector must
// copy/consume each chunk before returning (PitchDetector::pushBlock does so).
// No scratch growth occurs here. Empty scratch uses one stack sample.
template <typename Detector>
void feedPitchInput (const float* const* inputs, int channels, int samples,
                     float* scratch, int scratchCapacity, Detector& detector)
{
    float fallback = 0.0f;
    if (scratch == nullptr || scratchCapacity <= 0)
    {
        scratch = &fallback;
        scratchCapacity = 1;
    }

    for (int offset = 0; offset < samples;)
    {
        const int chunk = std::min (samples - offset, scratchCapacity);
        std::fill (scratch, scratch + chunk, 0.0f);
        for (int channel = 0; channel < channels; ++channel)
            for (int i = 0; i < chunk; ++i)
                scratch[i] += inputs[channel][offset + i] / (float) channels;
        detector.pushBlock (scratch, chunk);
        offset += chunk;
    }
}

struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void design (double rate, double hz, double q)
    {
        const double w = 2.0 * 3.14159265358979323846 * hz / rate, c = std::cos (w), alpha = std::sin (w) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = b2 = (1.0 - c) * 0.5 / a0; b1 = (1.0 - c) / a0;
        a1 = -2.0 * c / a0; a2 = (1.0 - alpha) / a0; z1 = z2 = 0;
    }
    double process (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y;
        return y;
    }
};

// The part of the input that decides when the sub plays. A broadband level made
// hats and snares trigger it as loudly as the kick. 4th-order low-pass, 130 Hz.
class LowBand
{
public:
    void prepare (double sampleRate)
    {
        stages[0].design (sampleRate, 130.0, 0.54119610);
        stages[1].design (sampleRate, 130.0, 1.30656296);
    }
    float process (float x) noexcept { return (float) stages[1].process (stages[0].process (x)); }

private:
    Biquad stages[2];
};

// Finds the start of a new hit, so the sub can start each one at the same point of
// its cycle and add to every kick in the same way. It listens up to 300 Hz, because
// a kick starts high: by the time it reaches the sub range, 25 ms can have passed.
class HitDetector
{
public:
    void prepare (double sampleRate)
    {
        fastRelease = coeff (sampleRate, 0.025); slow = coeff (sampleRate, 0.060);
        wait = (int) (sampleRate * 0.060);
        body.design (sampleRate, 300.0, 0.70710678);
        fastLevel = slowLevel = 0.0f; left = 0;
    }
    bool process (float input) noexcept
    {
        value = (float) body.process (input);
        const float level = std::abs (value);
        fastLevel = level > fastLevel ? level : fastLevel + fastRelease * (level - fastLevel);
        slowLevel += slow * (fastLevel - slowLevel);
        if (left > 0) { --left; return false; }
        if (fastLevel < 0.02f || fastLevel < 2.0f * slowLevel) return false;
        left = wait;
        return true;
    }
    bool positive() const noexcept { return value >= 0.0f; }

private:
    static float coeff (double rate, double seconds) { return 1.0f - (float) std::exp (-1.0 / (rate * seconds)); }
    Biquad body;
    float value = 0, fastRelease = 0, slow = 0, fastLevel = 0, slowLevel = 0;
    int wait = 0, left = 0;
};

// True while the low end is near its recent loudest: the body of a kick or a held
// bass note. Snares, bleed and the last of a tail give misleading pitches.
class StrongLow
{
public:
    void prepare (double sampleRate)
    {
        shortRelease = 1.0f - (float) std::exp (-1.0 / (sampleRate * 0.025));
        longRelease = 1.0f - (float) std::exp (-1.0 / (sampleRate * 1.0));
        now = loudest = 0.0f;
    }
    void process (float low) noexcept
    {
        const float level = std::abs (low);
        now = level > now ? level : now + shortRelease * (level - now);
        loudest = now > loudest ? now : loudest + longRelease * (now - loudest);
    }
    float level() const noexcept { return now; }
    bool active() const noexcept { return now > 0.01f && now > 0.15f * loudest; }

private:
    float shortRelease = 0, longRelease = 0, now = 0, loudest = 0;
};

// Accepts a pitch only once consecutive readings agree: two confident ones, or five
// less certain ones. A drum hit sweeps through many pitches with low confidence
// before it settles, and following each reading made the sub jump around.
class SteadyPitch
{
public:
    void reset() noexcept { last = 0.0f; agreed = 0; }
    bool accept (float hz, float confidence) noexcept
    {
        const bool close = last > 0.0f && std::abs (std::log2 (hz / last)) < 35.0f / 1200.0f;
        agreed = close ? agreed + 1 : 0;
        last = hz;
        return agreed >= (confidence >= 0.85f ? 1 : 4);
    }

private:
    float last = 0.0f;
    int agreed = 0;
};

// The note heard on the track. Readings vote and old votes fade, so a kick whose
// pitch ends between two notes keeps one of them, while a held new bass note wins
// within about a tenth of a second.
class TrackNote
{
public:
    void reset() noexcept { for (auto& v : votes) v = 0.0f; note = -1; }
    int current() const noexcept { return note; }   // pitch class, -1 = none yet
    void hear (float hz) noexcept
    {
        for (auto& v : votes) v *= 0.9f;
        const int heard = (((int) std::lround (69.0f + 12.0f * std::log2 (hz / 440.0f))) % 12 + 12) % 12;
        votes[heard] += 1.0f;
        if (note < 0 || votes[heard] > 1.5f * votes[note]) note = heard;
    }

private:
    float votes[12] {};
    int note = -1;
};

// Runs the shared detector at about 8 kHz. The sub range stops at 160 Hz, so the
// full host rate adds no pitch information, but the search cost grows with the
// square of the rate: at 96 kHz it needed several times real time.
class SubPitchTracker
{
public:
    void prepare (double sampleRate, float minHz, float maxHz, float windowSeconds)
    {
        factor = std::max (1, (int) std::lround (sampleRate / 8000.0));
        phase = 0;
        // 4th-order Butterworth low-pass at 800 Hz, so nothing folds into the range.
        stages[0].design (sampleRate, 800.0, 0.54119610);
        stages[1].design (sampleRate, 800.0, 1.30656296);
        detector.prepare (sampleRate / factor, minHz, maxHz, windowSeconds);
    }

    void pushBlock (const float* mono, int samples)
    {
        for (int i = 0; i < samples; ++i)
        {
            const double filtered = stages[1].process (stages[0].process (mono[i]));
            if (++phase >= factor)
            {
                phase = 0;
                const float value = (float) filtered;
                detector.pushBlock (&value, 1);
            }
        }
    }

    sattari::dsp::PitchDetector::Result analyse (float threshold) { return detector.analyse (threshold); }

private:
    Biquad stages[2];
    int factor = 1, phase = 0;
    sattari::dsp::PitchDetector detector;
};
}
