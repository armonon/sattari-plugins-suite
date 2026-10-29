#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

namespace stemdeck
{
// Background-only model boundary. Keep source duration/sample coordinates when
// converting device-rate audio to the separator's fixed 44.1 kHz training rate.
inline juce::AudioBuffer<float> convertStemRate (const juce::AudioBuffer<float>& input,
                                                double from, double to, int count)
{
    struct ReadOnlySource final : juce::AudioSource
    {
        explicit ReadOnlySource (const juce::AudioBuffer<float>& audio) : data (audio) {}
        const juce::AudioBuffer<float>& data;
        int position = 0;
        void prepareToPlay (int, double) override { position = 0; }
        void releaseResources() override {}
        void getNextAudioBlock (const juce::AudioSourceChannelInfo& info) override
        {
            info.clearActiveBufferRegion();
            const int count = juce::jmax (0, juce::jmin (info.numSamples, data.getNumSamples() - position));
            for (int channel = 0; channel < info.buffer->getNumChannels(); ++channel)
                info.buffer->copyFrom (channel, info.startSample, data,
                                      juce::jmin (channel, data.getNumChannels() - 1), position, count);
            position += count;
        }
    } memory (input);
    juce::ResamplingAudioSource converter (&memory, false, 2);
    converter.setResamplingRatio (from / to);
    converter.prepareToPlay (4096, to);
    juce::AudioBuffer<float> output (2, count);
    for (int offset = 0; offset < count; offset += 4096)
        converter.getNextAudioBlock ({ &output, offset, juce::jmin (4096, count - offset) });
    converter.releaseResources();
    return output;
}
}
