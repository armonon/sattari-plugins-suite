#pragma once

#include <algorithm>
#include <sattari_audio_core/SattariPitchDetector.h>

namespace sattari::subconjurer
{
// The tracker only needs 25–160 Hz. Low-pass before decimation so drum
// transients do not alias into the analysis band.
class SubPitchTracker
{
public:
    void prepare (double rate)
    {
        stride = std::max (1, (int) (rate / 4000.0));
        coefficient = (float) (1.0 - std::exp (-2.0 * 3.141592653589793 * 320.0 / rate));
        detector.prepare (rate / stride, 25.0f, 160.0f, 0.090f);
        reset();
    }

    void reset()
    {
        detector.reset();
        samplesUntilPush = stride;
        firstPole = secondPole = 0.0f;
    }

    void pushBlock (const float* input, int count) noexcept
    {
        for (int i = 0; i < count; ++i)
        {
            firstPole += coefficient * (input[i] - firstPole);
            secondPole += coefficient * (firstPole - secondPole);
            if (--samplesUntilPush == 0)
            {
                detector.pushBlock (&secondPole, 1);
                samplesUntilPush = stride;
            }
        }
    }

    auto analyse() { return detector.analyse (0.85f); }

private:
    sattari::dsp::PitchDetector detector;
    int stride = 1, samplesUntilPush = 1;
    float coefficient = 1.0f, firstPole = 0.0f, secondPole = 0.0f;
};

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
}
