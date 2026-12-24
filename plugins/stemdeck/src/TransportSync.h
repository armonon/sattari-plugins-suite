#pragma once

#include <JuceHeader.h>
#include <atomic>

class TransportSync
{
public:
    struct Snapshot
    {
        double bpm = 120.0;
        bool hostPlaying = false;
        double ppqPosition = 0.0;
    };

    // Audio thread: updates the snapshot and publishes it via a seqlock.
    Snapshot update (juce::AudioPlayHead* playHead, double internalBpm = 120.0,
                     bool internalPlaying = false, int frames = 0, double sampleRate = 44100.0);

    // Any thread (typically the message thread): tears a consistent copy of the
    // snapshot. The seqlock retry loop guarantees no torn double/bool reads.
    Snapshot getSnapshot() const;

    // Tempo link and its replay (events clockPosition and clockShift, schema §4.3). Each
    // is taken at the start of the next update(). Called from the audio thread live, or
    // by a replay between blocks.
    // Puts the project beat at `beat`. freeRun: the clock goes on when nothing plays, so
    // it can stay on a shared beat in silence.
    void setPosition (double beat, bool freeRun) noexcept
    {
        wantedBeat.store (beat, std::memory_order_relaxed);
        wantedShift.store (0.0, std::memory_order_relaxed);
        wanted.store (kPosition | (freeRun ? kFreeRun : 0u), std::memory_order_release);
    }
    // Glides the project beat by `beats`, at 0.5% of the tempo (fast: 4%), never a jump.
    void setShift (double beats, bool fast) noexcept
    {
        wantedShift.store (beats, std::memory_order_relaxed);
        wanted.fetch_or (kShift | (fast ? kFast : 0u), std::memory_order_release);
    }
    // Audio thread, between updates: the beat the next block starts on, and what is left
    // of a glide.
    double nextBeat() const noexcept { return internalBeat; }
    double shiftLeft() const noexcept { return shift; }
    bool shiftIsFast() const noexcept { return shiftFast; }
    bool drivenByHost() const noexcept { return fromHost; }

private:
    enum : std::uint32_t { kPosition = 1u, kFreeRun = 2u, kShift = 4u, kFast = 8u };
    std::atomic<double> wantedBeat { 0.0 }, wantedShift { 0.0 };
    std::atomic<std::uint32_t> wanted { 0 };
    double shift = 0.0;                                  // audio thread only, as below
    bool shiftFast = false, freeRunning = false, fromHost = false;
    double internalBeat = 0.0; // audio thread only; integrate, never re-time history
    // Atomic payload: a seqlock around plain fields is still a C++ data race.
    std::atomic<double> publishedBpm { 120.0 }, publishedBeat { 0.0 };
    std::atomic<bool> publishedPlaying { false };
    mutable std::atomic<std::uint32_t> seq { 0 };   // even = stable, odd = writing
};
