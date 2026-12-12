#pragma once

#include <JuceHeader.h>
#include <cmath>

// The last stage before the meters, the recorders and the speakers: nothing leaves
// louder than the ceiling. Adds no delay, so the recorded master stays in line with
// the channel recordings, sample for sample.
//
// It HOLDS. The gain drops on the peak that needs it and then stays put for longer
// than one cycle of the lowest bass before easing back. The previous version let go
// at once (about 10 ms), so on loud material the gain rode up and down inside every
// bass cycle, which is distortion rather than limiting.
class OutputLimiter
{
public:
    void prepare (double sampleRate) noexcept
    {
        const double rate = sampleRate > 0.0 ? sampleRate : 44100.0;
        holdSamples = (int) std::lround (rate * 0.030);          // one cycle at 33 Hz
        release = (float) (1.0 - std::exp (-1.0 / (rate * 0.180)));
        reset();
    }
    void reset() noexcept { gain = 1.0f; held = 0; }

    // Returns the lowest gain used in the block (1 = untouched).
    float process (juce::AudioBuffer<float>& buffer, float ceilingDb) noexcept
    {
        // Hosts stress parameters across format changes; a bad sample or setting must
        // stop here rather than poison the gain for every later block.
        ceilingDb = std::isfinite (ceilingDb) ? juce::jlimit (-24.0f, 0.0f, ceilingDb) : -0.1f;
        const float ceiling = juce::Decibels::decibelsToGain (ceilingDb);
        if (! std::isfinite (gain) || gain <= 0.0f || gain > 1.0f) reset();

        float lowest = 1.0f;
        const int channels = buffer.getNumChannels();
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            float peak = 0.0f;
            for (int ch = 0; ch < channels; ++ch)
            {
                float& s = *buffer.getWritePointer (ch, i);
                if (! std::isfinite (s)) s = 0.0f;
                peak = juce::jmax (peak, std::abs (s));
            }
            const float needed = peak > ceiling ? ceiling / peak : 1.0f;
            if (needed <= gain * kNear && needed < 1.0f)         // at, or close to, what we already do
            {
                gain = juce::jmin (gain, needed);
                held = holdSamples;
            }
            else if (held > 0) --held;
            else if (gain < 1.0f)
            {
                gain += release * (1.0f - gain);
                if (gain > 0.99999f) gain = 1.0f;                // back to untouched, exactly
            }
            gain = juce::jmin (gain, needed);
            lowest = juce::jmin (lowest, gain);
            if (gain < 1.0f)
                for (int ch = 0; ch < channels; ++ch)
                {
                    float& s = *buffer.getWritePointer (ch, i);
                    s = juce::jlimit (-ceiling, ceiling, s * gain);
                }
        }
        return lowest;
    }

private:
    static constexpr float kNear = 1.06f;                        // within half a dB counts as the same peak
    float gain = 1.0f, release = 0.0001f;
    int held = 0, holdSamples = 1440;
};
