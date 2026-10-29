#include "TransportSync.h"

TransportSync::Snapshot TransportSync::update (juce::AudioPlayHead* playHead,
    double internalBpm, bool internalPlaying, int frames, double sampleRate)
{
    Snapshot next { std::isfinite (internalBpm) ? juce::jlimit (40.0, 240.0, internalBpm) : 120.0,
                    internalPlaying, internalBeat };
    if (playHead != nullptr)
        if (auto position = playHead->getPosition())
            if (position->getIsPlaying())
                if (auto ppq = position->getPpqPosition(); ppq && std::isfinite (*ppq))
                {
                    next.ppqPosition = *ppq;
                    next.hostPlaying = true;
                    if (auto bpm = position->getBpm(); bpm && std::isfinite (*bpm) && *bpm > 0.0)
                        next.bpm = *bpm;
                }
    // Continue from the host's final phase on host -> internal handoff.
    internalBeat = next.ppqPosition;
    if (next.hostPlaying && sampleRate > 0.0)
        internalBeat += juce::jmax (0, frames) * next.bpm / (60.0 * sampleRate);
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
