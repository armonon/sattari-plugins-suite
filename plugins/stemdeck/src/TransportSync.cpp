#include "TransportSync.h"

TransportSync::Snapshot TransportSync::update (juce::AudioPlayHead* playHead,
    double internalBpm, bool internalPlaying, int frames, double sampleRate)
{
    if (const auto w = wanted.exchange (0, std::memory_order_acquire); w != 0)
    {
        if ((w & kPosition) != 0)
        {
            if (const double beat = wantedBeat.load (std::memory_order_relaxed); std::isfinite (beat)) internalBeat = beat;
            freeRunning = (w & kFreeRun) != 0;
            shift = 0.0;
        }
        if ((w & kShift) != 0)
        {
            const double beats = wantedShift.load (std::memory_order_relaxed);
            shift = std::isfinite (beats) ? beats : 0.0;
            shiftFast = (w & kFast) != 0;
        }
    }
    fromHost = false;
    Snapshot next { std::isfinite (internalBpm) ? juce::jlimit (40.0, 240.0, internalBpm) : 120.0,
                    internalPlaying || freeRunning, internalBeat };
    if (playHead != nullptr)
        if (auto position = playHead->getPosition())
            if (position->getIsPlaying())
                if (auto ppq = position->getPpqPosition(); ppq && std::isfinite (*ppq))
                {
                    next.ppqPosition = *ppq;
                    next.hostPlaying = true;
                    fromHost = true;
                    if (auto bpm = position->getBpm(); bpm && std::isfinite (*bpm) && *bpm > 0.0)
                        next.bpm = *bpm;
                }
    // Continue from the host's final phase on host -> internal handoff.
    internalBeat = next.ppqPosition;
    if (next.hostPlaying && sampleRate > 0.0)
        internalBeat += juce::jmax (0, frames) * next.bpm / (60.0 * sampleRate);
    if (fromHost) shift = 0.0;                           // the host's clock is the clock
    else if (shift != 0.0 && next.hostPlaying && sampleRate > 0.0)
    {
        const double most = (shiftFast ? 0.04 : 0.005) * juce::jmax (0, frames) * next.bpm / (60.0 * sampleRate);
        const double now = juce::jlimit (-most, most, shift);
        internalBeat += now;
        shift = std::abs (shift - now) < 1.0e-12 ? 0.0 : shift - now;
    }
    seq.fetch_add (1, std::memory_order_seq_cst);
    publishedBpm.store (next.bpm, std::memory_order_seq_cst);
    publishedBeat.store (next.ppqPosition, std::memory_order_seq_cst);
    publishedPlaying.store (next.hostPlaying, std::memory_order_seq_cst);
    seq.fetch_add (1, std::memory_order_seq_cst);
    return next;
}

TransportSync::Snapshot TransportSync::getSnapshot() const
{
    for (;;)
    {
        const auto before = seq.load (std::memory_order_seq_cst);
        if (before & 1u) continue;
        Snapshot copy { publishedBpm.load (std::memory_order_seq_cst),
                        publishedPlaying.load (std::memory_order_seq_cst),
                        publishedBeat.load (std::memory_order_seq_cst) };
        if (seq.load (std::memory_order_seq_cst) == before) return copy;
    }
}
