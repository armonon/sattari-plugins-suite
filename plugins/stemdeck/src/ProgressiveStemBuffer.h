#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <memory>
#include <vector>

// Immutable, source-timeline windows. A missing region is explicitly unavailable,
// never an apparently valid stretch of silent stem audio. Shared windows avoid
// copying the entire song on every inference callback.
struct ProgressiveStemBuffer
{
    struct Window
    {
        juce::int64 start = 0;
        std::array<juce::AudioBuffer<float>, 4> stems;
        double publishedMs = 0.0;
    };
    static constexpr size_t maxWindows = 4;
    std::vector<std::shared_ptr<const Window>> windows;
    double sampleRate = 44100.0;

    const Window* find (double position) const noexcept
    {
        for (const auto& window : windows)
            if (position >= window->start
                && position + 1 < window->start + window->stems[0].getNumSamples())
                return window.get();
        return nullptr;
    }

    float weight (const Window& window, double position, double nowMs) const noexcept
    {
        const double fade = juce::jmax (1.0, sampleRate * 0.025);
        const double offset = position - window.start;
        const double remaining = window.stems[0].getNumSamples() - 1.0 - offset;
        const double edge = juce::jlimit (0.0, 1.0, juce::jmin (offset, remaining) / fade);
        return (float) (edge * juce::jlimit (0.0, 1.0, (nowMs - window.publishedMs) / 30.0));
    }

    static float sample (const Window& window, int stem, int channel, double position) noexcept
    {
        const auto& audio = window.stems[(size_t) stem];
        const double local = position - window.start;
        const int i = (int) local;
        if (i < 0 || i + 1 >= audio.getNumSamples()) return 0.0f;
        const auto* samples = audio.getReadPointer (juce::jmin (channel, audio.getNumChannels() - 1));
        return samples[i] + (float) (local - i) * (samples[i + 1] - samples[i]);
    }
};
