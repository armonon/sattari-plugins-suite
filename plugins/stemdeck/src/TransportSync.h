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

private:
    double internalBeat = 0.0; // audio thread only; integrate, never re-time history
    // Atomic payload: a seqlock around plain fields is still a C++ data race.
    std::atomic<double> publishedBpm { 120.0 }, publishedBeat { 0.0 };
    std::atomic<bool> publishedPlaying { false };
    mutable std::atomic<std::uint32_t> seq { 0 };   // even = stable, odd = writing
};
