#pragma once
// Where a channel's beats fall and which of them open a bar, for every phone screen.
//
// STOPGAP, to be replaced at the merge: the timing work has one shared count,
// MainPluginProcessor::getDeckBarGrid (BarGrid.h), which the Line up button will use
// too. Fill this function from it and delete the rest; nothing else on the phone counts bars.
//
// What is wrong with the count here: it numbers the marked beats one by one, so after a
// half-time stretch (where the grid has a line only every second beat) the bars are off.
#include "BlocksModel.h"
#include "MainPluginProcessor.h"
#include <algorithm>
#include <cmath>

namespace stemdeck::mobile
{
inline stemdeck::blocks::BeatGrid barGridFor (const MainPluginProcessor& processor, int slot)
{
    stemdeck::blocks::BeatGrid grid;
    const auto analysis = processor.getDeckActiveAnalysis (slot);
    int first = -1, second = -1;
    for (const auto& line : processor.getDeckBeatGridLines (slot))
    {
        if (line.downbeat) { if (first < 0) first = (int) grid.seconds.size(); else if (second < 0) second = (int) grid.seconds.size(); }
        grid.seconds.push_back (line.sourceSeconds);
    }
    grid.firstDownbeat = juce::jmax (0, first);
    grid.meter = second > first && first >= 0 ? second - first : juce::jlimit (1, 12, analysis.beatsPerBar);

    // With no downbeat set by hand those lines count from the song's first beat, while
    // matchDecksToLeader counts from the detected downbeat. Count like the line-up.
    const auto setByHand = [&] (const char* id)
    {
        const auto* p = processor.parameters().getRawParameterValue ("deck" + juce::String::charToString ((juce::juce_wchar) ('A' + slot)) + id);
        return p != nullptr && std::abs (p->load()) > 1.0e-6f;
    };
    const auto audio = processor.getDeckLoadedAudio (slot);
    if (audio == nullptr || audio->sourceSampleRate <= 0.0 || grid.seconds.empty() || setByHand ("Downbeat") || setByHand ("BeatOffset")) return grid;
    const double downbeat = analysis.downbeatSample / audio->sourceSampleRate;
    const auto nearest = std::min_element (grid.seconds.begin(), grid.seconds.end(),
                                           [downbeat] (double a, double b) { return std::abs (a - downbeat) < std::abs (b - downbeat); });
    grid.firstDownbeat = (int) (nearest - grid.seconds.begin()) % grid.meter;
    return grid;
}
} // namespace stemdeck::mobile
