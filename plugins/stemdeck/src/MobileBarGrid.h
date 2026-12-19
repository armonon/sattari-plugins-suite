#pragma once
// Where a channel's beats fall and which of them open a bar, for every phone screen.
//
// A thin wrapper over MainPluginProcessor::getDeckBarGrid (DeckBarGrid.h): the count that
// Line up, the sound and the desktop board use, built the same way as the desktop's
// facts.grid in MainPluginEditor_Blocks.cpp, so the phone and the desktop cannot disagree.
// Nothing else on the phone counts bars.
#include "BlocksModel.h"
#include "MainPluginProcessor.h"
#include <cmath>

namespace stemdeck::mobile
{
inline stemdeck::blocks::BeatGrid barGridFor (const MainPluginProcessor& processor, int slot)
{
    if (processor.getDeckBeatGridLines (slot).empty()) return {};
    auto bars = processor.getDeckBarGrid (slot);
    int first = 0;   // the first beat that opens a bar
    for (int i = 0; i < (int) bars.count.size(); ++i)
        if (const double c = bars.count[(size_t) i]; c >= 0.0 && std::abs (c - bars.meter * std::round (c / bars.meter)) < 1.0e-6) { first = i; break; }
    return { std::move (bars.seconds), first, bars.meter, std::move (bars.count), bars.unsteady };
}
} // namespace stemdeck::mobile
