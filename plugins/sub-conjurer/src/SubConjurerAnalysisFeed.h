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
    Biquad stages[2];
    int factor = 1, phase = 0;
    sattari::dsp::PitchDetector detector;
};
}
