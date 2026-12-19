#pragma once

#include "LargeAudioBuffer.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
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
        std::array<std::shared_ptr<void>, 4> stemPages;   // owns large stems' samples (LargeAudioBuffer.h)
        double publishedMs = 0.0;
        // Fast DSP tier (SpectralStemSeparator over the source, 2026-12-12). Neural
        // windows win where both cover a position; a fast window under a neural
        // one is the underlay the neural window blends over, so a switch between
        // tiers is a short crossfade, not a step.
        bool fast = false;
        juce::int64 end() const noexcept { return start + stems[0].getNumSamples(); }
    };
    // About 31 s of separated audio. Was 4 windows of 7.8 s; streaming now uses
    // separate()'s 25%-overlap grid, so windows are 5.85 s apart (2026-12-12).
    static constexpr size_t maxWindows = 6;
    // Fast windows are about 4 s each; their cap is separate from maxWindows.
    static constexpr size_t maxFastWindows = 12;
    std::vector<std::shared_ptr<const Window>> windows;
    double sampleRate = 44100.0;
    // Native regions are finalized PCM, not dry-mix correction previews. Their
    // common boundaries must not be faded or independently renormalized.
    bool directStemPlayback = false;
    // Holds (or may hold) fast-tier windows: a non-realtime render may compute the
    // missing ones itself, with the same function the worker uses (DeckPlayer).
    bool fastTier = false;

    // Contiguous coverage around each window, filled by finalise(). A window's
    // edge fades only where coverage actually ends: fast windows are exact slices
    // of one continuous run, so joined windows meet without a dip. Without
    // finalise() (runs empty) every window fades at its own edges, as before.
    struct Run { juce::int64 anyStart = 0, anyEnd = 0, kindStart = 0, kindEnd = 0; };
    std::vector<Run> runs;

    // Worker thread, on a buffer nobody reads yet: sort and compute the runs.
    void finalise()
    {
        std::sort (windows.begin(), windows.end(), [] (const auto& a, const auto& b)
                   { return a->start != b->start ? a->start < b->start : (! a->fast && b->fast); });
        runs.assign (windows.size(), {});
        auto extend = [this] (size_t i, bool anyKind, juce::int64& lo, juce::int64& hi)
        {
            lo = windows[i]->start; hi = windows[i]->end();
            for (bool grew = true; grew;)
            {
                grew = false;
                for (const auto& w : windows)
                {
                    if (! anyKind && w->fast != windows[i]->fast) continue;
                    if (w->start <= hi && w->end() >= lo && (w->start < lo || w->end() > hi))
                    { lo = juce::jmin (lo, w->start); hi = juce::jmax (hi, w->end()); grew = true; }
                }
            }
        };
        for (size_t i = 0; i < windows.size(); ++i)
        {
            extend (i, true,  runs[i].anyStart,  runs[i].anyEnd);
            extend (i, false, runs[i].kindStart, runs[i].kindEnd);
        }
    }

    int findIndex (double position, int kind = -1) const noexcept   // kind: -1 any (neural first), 0 neural, 1 fast
    {
        int fastHit = -1;
        for (size_t i = 0; i < windows.size(); ++i)
        {
            const auto& window = windows[i];
            if (position < window->start || position >= window->end()) continue;
            if (! window->fast) { if (kind != 1) return (int) i; }
            else if (fastHit < 0) fastHit = (int) i;
        }
        return kind == 0 ? -1 : fastHit;
    }

    const Window* find (double position) const noexcept
    {
        const int i = findIndex (position);
        return i >= 0 ? windows[(size_t) i].get() : nullptr;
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
            // A neural window may end inside a fast one: step to whichever ends first.
            auto next = window->end();
            if (! window->fast)
                if (const int f = findIndex ((double) first, 1); f >= 0) next = juce::jmax (next, windows[(size_t) f]->end());
            first = next;
        }
        return true;
    }

    // How a position is read: neural value n (weight a) over fast underlay f
    // (weight 1 - a), times the coverage weight. Pure function of the position,
    // the windows and the clock.
    struct Blend { const Window* n = nullptr; const Window* f = nullptr; float a = 0.0f; float cover = 0.0f; };

    Blend blendAt (double position, double nowMs) const noexcept
    {
        Blend b;
        const int ni = findIndex (position, 0), fi = findIndex (position, 1);
        if (ni >= 0) b.n = windows[(size_t) ni].get();
        if (fi >= 0) b.f = windows[(size_t) fi].get();
        if (b.n == nullptr && b.f == nullptr) return b;
        if (b.n == nullptr) b.a = 0.0f;
        else if (b.f == nullptr) b.a = 1.0f;
        else
        {
            // Inside a neural run the neural window takes over from the underlay
            // at publication and over 150 ms at the run's edges, on an S curve:
            // a 25 ms straight ramp between two different estimates left a few dB
            // of extra high-frequency energy at the seam (tierSeamCheck).
            const auto& r = runFor (ni);
            const double fromEdge = juce::jmin (position - (double) r.kindStart, (double) r.kindEnd - 1.0 - position);
            const double x = juce::jlimit (0.0, 1.0, fromEdge / juce::jmax (1.0, sampleRate * 0.150));
            b.a = (float) (publishGain (*b.n, nowMs) * x * x * (3.0 - 2.0 * x));
        }
        b.cover = juce::jmax (ni >= 0 ? coverGain (ni, position, nowMs) : 0.0f,
                              fi >= 0 ? coverGain (fi, position, nowMs) : 0.0f);
        return b;
    }

    float sampleAt (int stem, int channel, double position, juce::int64 totalFrames, double nowMs = 1.0e300) const noexcept
    {
        if (totalFrames <= 0) return 0.0f;
        const auto b = blendAt (position, nowMs);
        if (b.n == nullptr && b.f == nullptr) return 0.0f;
        float value = 0.0f;
        if (b.n != nullptr && b.a > 0.0f) value += b.a * sincFrom (*b.n, stem, channel, position, totalFrames);
        if (b.f != nullptr && b.a < 1.0f) value += (1.0f - b.a) * sincFrom (*b.f, stem, channel, position, totalFrames);
        return value;
    }

    // Per-window weight, kept for callers that hold one window (and the
    // contracts): its edge fade, where coverage ends, times its publication fade.
    float weight (const Window& window, double position, double nowMs) const noexcept
    {
        for (size_t i = 0; i < windows.size(); ++i)
            if (windows[i].get() == &window) return coverGain ((int) i, position, nowMs);
        const double offset = position - window.start;
        const double remaining = window.stems[0].getNumSamples() - 1.0 - offset;
        const double edge = juce::jlimit (0.0, 1.0, juce::jmin (offset, remaining) / fadeSamples());
        return (float) (edge * publishGain (window, nowMs));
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

private:
    double fadeSamples() const noexcept { return juce::jmax (1.0, sampleRate * 0.025); }
    static double publishGain (const Window& w, double nowMs) noexcept
    { return juce::jlimit (0.0, 1.0, (nowMs - w.publishedMs) / 30.0); }

    Run runFor (int i) const noexcept
    {
        if (runs.size() == windows.size()) return runs[(size_t) i];
        const auto& w = *windows[(size_t) i];
        return { w.start, w.end(), w.start, w.end() };
    }

    float coverGain (int i, double position, double nowMs) const noexcept
    {
        const auto r = runFor (i);
        const double fromEdge = juce::jmin (position - (double) r.anyStart, (double) r.anyEnd - 1.0 - position);
        return (float) (juce::jlimit (0.0, 1.0, fromEdge / fadeSamples()) * publishGain (*windows[(size_t) i], nowMs));
    }

    // Sinc read from one window, crossing into a neighbour of the same kind (then
    // any kind) only for taps past its edge.
    float sincFrom (const Window& current, int stem, int channel, double position, juce::int64 totalFrames) const noexcept
    {
        const auto centre = (juce::int64) std::floor (position);
        const auto end = current.end();
        if ((current.start == 0 || centre - (stemdeck::SincKernelTable::halfWidth - 1) >= current.start)
            && (end == totalFrames || centre + stemdeck::SincKernelTable::halfWidth < end))
            return stemdeck::readSinc (current.stems[(size_t) stem], channel, position - current.start);
        const int kind = current.fast ? 1 : 0;
        return stemdeck::sincTable().readWith (position, [this, &current, kind, stem, channel, totalFrames] (juce::int64 index)
        {
            index = juce::jlimit<juce::int64> (0, totalFrames - 1, index);
            const Window* window = index >= current.start && index < current.end() ? &current : nullptr;
            if (window == nullptr) { const int k = findIndex ((double) index, kind); if (k >= 0) window = windows[(size_t) k].get(); }
            if (window == nullptr) window = find ((double) index);
            if (window == nullptr) return 0.0f; // caller preflights the complete sinc footprint
            const auto& audio = window->stems[(size_t) stem];
            if (audio.getNumChannels() == 0) return 0.0f;
            return audio.getSample (juce::jlimit (0, audio.getNumChannels() - 1, channel),
                                    (int) (index - window->start));
        });
    }
};
