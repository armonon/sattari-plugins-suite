// MainPluginProcessor: one channel's beat-grid work as a value, for the app-wide undo
// history (MainPluginEditor_Undo.cpp). Message thread.
#include "MainPluginProcessor.h"
#include "MainPluginProcessorInternal.h"

using namespace stemdeck::processor_detail;

namespace { constexpr const char* kGridParameters[] { "Bpm", "BeatOffset", "Downbeat", "TempoInterpretation", "SyncMode" }; }

juce::ValueTree MainPluginProcessor::captureDeckGridState (int deckIndex) const
{
    juce::ValueTree state ("GRID");
    state.setProperty ("deck", deckIndex, nullptr);
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return state;
    for (const auto* name : kGridParameters)
        if (const auto* p = apvts.getParameter (deckPrefix (deckIndex) + name)) state.setProperty (name, p->getValue(), nullptr);
    const auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    for (int i = 0; i < root.getNumChildren(); ++i)
        if ((int) root.getChild (i).getProperty ("deck", -1) == deckIndex) state.appendChild (root.getChild (i).createCopy(), nullptr);
    return state;
}

void MainPluginProcessor::restoreDeckGridState (const juce::ValueTree& state)
{
    const int deckIndex = state.getProperty ("deck", -1);
    if (! state.hasType ("GRID") || ! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    auto root = apvts.state.getOrCreateChildWithName ("USER_WARP_MARKERS", nullptr);
    for (int i = root.getNumChildren(); --i >= 0;)
        if ((int) root.getChild (i).getProperty ("deck", -1) == deckIndex) root.removeChild (i, nullptr);
    for (int i = 0; i < state.getNumChildren(); ++i) root.appendChild (state.getChild (i).createCopy(), nullptr);
    for (const auto* name : kGridParameters)
        if (auto* p = apvts.getParameter (deckPrefix (deckIndex) + name); p != nullptr && state.hasProperty (name))
            if (const float v = (float) state.getProperty (name); ! juce::approximatelyEqual (v, p->getValue())) p->setValueNotifyingHost (v);
    beatGridUndo.clearUndoHistory();      // its steps no longer describe this state
    publishAllBeatGridEdits();
}
