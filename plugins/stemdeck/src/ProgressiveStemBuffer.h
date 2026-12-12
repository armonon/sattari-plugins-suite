#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <memory>
#include <vector>
#include "Interpolation.h"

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
    // About 31 s of separated audio. Was 4 windows of 7.8 s; streaming now uses
    // separate()'s 25%-overlap grid, so windows are 5.85 s apart (2026-12-12).
    static constexpr size_t maxWindows = 6;
    std::vector<std::shared_ptr<const Window>> windows;
    double sampleRate = 44100.0;
    // Native regions are finalized PCM, not dry-mix correction previews. Their
    // common boundaries must not be faded or independently renormalized.
    bool directStemPlayback = false;

    const Window* find (double position) const noexcept
    {
        for (const auto& window : windows)
            if (position >= window->start
                && position < window->start + window->stems[0].getNumSamples())
                return window.get();
        return nullptr;
    }

    bool hasReadCoverage (double position, juce::int64 totalFrames) const noexcept
    {
        if (totalFrames <= 0 || position < 0.0 || position >= (double) totalFrames) return false;
        const auto centre = (juce::int64) std::floor (position);
        auto first = juce::jmax<juce::int64> (0, centre - (stemdeck::SincKernelTable::halfWidth - 1));
        const auto last = juce::jmin<juce::int64> (totalFrames - 1, centre + stemdeck::SincKernelTable::halfWidth);
        while (first <= last)
        {
            const auto* window = find ((double) first);
            if (window == nullptr) return false;
            first = window->start + window->stems[0].getNumSamples();
        }
        return true;
    }

    float sampleAt (int stem, int channel, double position, juce::int64 totalFrames) const noexcept
    {
        if (totalFrames <= 0) return 0.0f;
        const auto* current = find (position);
        if (current == nullptr) return 0.0f;
        const auto centre = (juce::int64) std::floor (position);
        const auto end = current->start + current->stems[0].getNumSamples();
        // Almost every read lies wholly inside one chunk: use the contiguous
        // pointer path, reserving per-tap lookup for the few boundary samples.
        if ((current->start == 0 || centre - (stemdeck::SincKernelTable::halfWidth - 1) >= current->start)
            && (end == totalFrames || centre + stemdeck::SincKernelTable::halfWidth < end))
            return stemdeck::readSinc (current->stems[(size_t) stem], channel, position - current->start);
        return stemdeck::sincTable().readWith (position, [this, stem, channel, totalFrames] (juce::int64 index)
        {
            index = juce::jlimit<juce::int64> (0, totalFrames - 1, index);
            const auto* window = find ((double) index);
            if (window == nullptr) return 0.0f; // caller preflights the complete sinc footprint
            const auto& audio = window->stems[(size_t) stem];
            if (audio.getNumChannels() == 0) return 0.0f;
            return audio.getSample (juce::jlimit (0, audio.getNumChannels() - 1, channel),
                                    (int) (index - window->start));
        });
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
