#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// RollingAudio — the last two minutes of what a take would have recorded, held in
// memory while no take runs (always-on capture, slice 3).
//
// One lane per file a take writes and a kept window needs: the master, the raw input,
// the send return, and one per channel (a track channel's clean source before its
// fader, any other channel's print). Lanes sit on the rolling clock, so a window
// [from, to) means the same samples in every lane and in the event window.
//
// The audio thread only copies into memory that is already there: no lock, no
// allocation, no queue that can fill. Each lane is a ring longer than the longest
// window by kMarginSeconds, which is how long a reader has before the audio thread
// reaches the samples it is reading. A reader checks that afterwards, so a window that
// was overrun is refused rather than written with a hole in it.
//
// Lanes are made and dropped on the message thread, swapped in with the callback held.
// Float, stereo: about 53 MB per lane at 48 kHz.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace stemdeck::capture
{
class RollingAudioLane
{
public:
    RollingAudioLane (int numChannels, int numSamples) : ring (numChannels, numSamples)
    { ring.clear(); }   // touches every page here, not on the audio thread

    // Audio thread. `at` is the rolling sample of the block's first frame.
    void write (std::int64_t at, const juce::AudioBuffer<float>& source, int n) noexcept
    {
        const auto from = open (at, n);
        for (int c = 0; c < ring.getNumChannels(); ++c)
            forPieces (from, n, [&] (int position, int offset, int count)
            {
                if (source.getNumChannels() == 0) ring.clear (c, position, count);
                else ring.copyFrom (c, position, source, juce::jmin (c, source.getNumChannels() - 1), offset, count);
            });
        end.store (from + n, std::memory_order_release);
    }
    // Audio thread, at the end of a block: a lane nobody wrote holds silence there.
    void fillTo (std::int64_t at, int n) noexcept
    {
        if (end.load (std::memory_order_relaxed) >= at + n) return;
        const auto from = open (at, n);
        for (int c = 0; c < ring.getNumChannels(); ++c)
            forPieces (from, n, [&] (int position, int, int count) { ring.clear (c, position, count); });
        end.store (from + n, std::memory_order_release);
    }

    // Any other thread. Copies [from, from + n) into dest; what was before the lane
    // existed is silence. False when the audio thread has overwritten part of it.
    bool read (std::int64_t from, juce::AudioBuffer<float>& dest, int n) const noexcept
    {
        dest.clear();
        const auto written = end.load (std::memory_order_acquire);
        const auto first = juce::jmax (from, begin.load (std::memory_order_acquire));
        const auto last = juce::jmin (from + n, written);
        if (from + n > written) return false;   // not played yet
        if (last > first)
            for (int c = 0; c < dest.getNumChannels(); ++c)
                forPieces (first, (int) (last - first), [&] (int position, int offset, int count)
                { dest.copyFrom (c, (int) (first - from) + offset, ring, juce::jmin (c, ring.getNumChannels() - 1), position, count); });
        std::atomic_thread_fence (std::memory_order_acquire);
        // The block being written now may already be past `end`: allow for one.
        return end.load (std::memory_order_relaxed) + kGuard - ring.getNumSamples() <= first || last <= first;
    }

    int channels() const noexcept { return ring.getNumChannels(); }
    std::int64_t beginSample() const noexcept { return begin.load (std::memory_order_acquire); }
    static constexpr int kGuard = 16384;        // no block is longer

private:
    std::int64_t open (std::int64_t at, int n) noexcept
    {
        // A gap (the lane is new, or the clock restarted): it holds nothing from before.
        const auto e = end.load (std::memory_order_relaxed);
        if (e != at && e != at + n) begin.store (at, std::memory_order_release);
        return at;
    }
    template <typename Fn> void forPieces (std::int64_t from, int n, Fn&& piece) const noexcept
    {
        const int size = ring.getNumSamples();
        for (int done = 0; done < n;)
        {
            const int position = (int) ((from + done) % size);
            const int count = juce::jmin (n - done, size - position);
            piece (position, done, count);
            done += count;
        }
    }
    juce::AudioBuffer<float> ring;
    std::atomic<std::int64_t> begin { 0 }, end { -1 };
};

class RollingAudio
{
public:
    static constexpr int kChannels = 8;
    enum Lane { master = 0, input, sendReturn, firstChannel, count = firstChannel + kChannels };
    static constexpr double kMaxWindowSeconds = 126.0;   // two minutes and one state copy
    static constexpr double kMarginSeconds = 14.0;

    // Message thread, with the callback held only for the swap (the caller's lock).
    std::shared_ptr<RollingAudioLane> lane (int index) const { return owned[(size_t) index]; }
    static std::shared_ptr<RollingAudioLane> make (int channels, double sampleRate)
    {
        return std::make_shared<RollingAudioLane> (juce::jlimit (1, 2, channels),
            (int) std::ceil ((kMaxWindowSeconds + kMarginSeconds) * sampleRate) + 2 * RollingAudioLane::kGuard);
    }
    std::shared_ptr<RollingAudioLane> swap (int index, std::shared_ptr<RollingAudioLane> next)
    {
        live[(size_t) index] = next.get();
        return std::exchange (owned[(size_t) index], std::move (next));   // freed by the caller, outside the lock
    }

    // Audio thread.
    void write (int index, std::int64_t at, const juce::AudioBuffer<float>& source, int n) noexcept
    { if (auto* l = live[(size_t) index]) l->write (at, source, n); }
    void endBlock (std::int64_t at, int n) noexcept
    { for (auto* l : live) if (l != nullptr) l->fillTo (at, n); }

private:
    std::array<std::shared_ptr<RollingAudioLane>, count> owned;
    std::array<RollingAudioLane*, count> live {};        // read by the callback, changed only with it held
};
} // namespace stemdeck::capture
