// SESSION surface wiring: SessionView columns are the TRACK DECK channels in
// list order; every call translates a column to the channel's permanent slot at
// this boundary, exactly once (see MainPluginProcessor::getChannelSlot).
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"

using namespace sdedit;

namespace
{
std::vector<int> trackDeckChannels (const MainPluginProcessor& p)
{
    std::vector<int> out;
    for (int i = 0; i < p.getNumChannels(); ++i)
        if (p.getChannelType (i) == ChannelType::trackDeck)
            out.push_back (i);
    return out;
}
}

void MainPluginEditor::setSessionVisible (bool show)
{
    if (sessionButton.getToggleState() == show && sessionView.isVisible() == show)
        return;
    sessionButton.setToggleState (show, juce::dontSendNotification);
    if (show)
    {
        pianoRollButton.setToggleState (false, juce::dontSendNotification);
        fadeOverlay (pianoRoll, false);
        fadeOverlay (arrangementView, false);
        mixerButton.setToggleState (false, juce::dontSendNotification);
        fadeOverlay (mixerView, false);
        resized();
    }
    fadeOverlay (sessionView, show);
    if (show)
    {
        sessionView.toFront (true);
        sessionView.grabKeyboardFocus();
    }
}

void MainPluginEditor::wireSessionView()
{
    auto& p = processorRef;
    auto slotFor = [&p] (int column) -> int
    {
        const auto decks = trackDeckChannels (p);
        return juce::isPositiveAndBelow (column, (int) decks.size()) ? p.getChannelSlot (decks[(size_t) column]) : -1;
    };

    sessionView.getNumColumns = [&p] { return (int) trackDeckChannels (p).size(); };
    sessionView.getColumn = [&p] (int column)
    {
        SessionView::Column c;
        const auto decks = trackDeckChannels (p);
        if (! juce::isPositiveAndBelow (column, (int) decks.size())) return c;
        const int index = decks[(size_t) column];
        const int slot = p.getChannelSlot (index);
        c.name = p.getChannelDisplayName (index);
        c.colour = deckAccent (slot);
        const auto path = juce::isPositiveAndBelow (slot, MainPluginProcessor::getMaxChannels())
                        ? p.deckAt (slot).getPath() : juce::String();
        c.canGrab = path.isNotEmpty() && p.deckAt (slot).getLoadedAudio() != nullptr;
        if (c.canGrab)
        {
            const auto a = p.getDeckActiveAnalysis (slot);
            juce::String detail = juce::File (path).getFileNameWithoutExtension();
            if (a.detectedBpm > 1.0f) detail << juce::String (juce::CharPointer_UTF8 (" \xc2\xb7 ")) << juce::String (a.detectedBpm, 1);
            if (a.hasKey())
                detail << juce::String (juce::CharPointer_UTF8 (" \xc2\xb7 "))
                       << stemdeck::camelotLabel ({ stemdeck::camelotNumberFor (a.keyPitchClass, a.keyIsMinor), a.keyIsMinor });
            c.detail = detail;
        }
        else
            c.detail = "Load a track to grab clips";
        return c;
    };
    sessionView.getCell = [&p, slotFor] (int column, int scene)
    {
        SessionView::Cell cell;
        const int slot = slotFor (column);
        if (slot < 0) return cell;
        const auto clip = p.getSessionClip (slot, scene);
        cell.valid = clip.isValid();
        cell.name = clip.name;
        cell.lengthBeats = clip.lengthBeats;
        cell.loop = clip.loop;
        return cell;
    };
    sessionView.getState = [&p, slotFor] (int column)
    {
        SessionView::State s;
        const int slot = slotFor (column);
        if (slot < 0) return s;
        const auto st = p.getSessionChannelState (slot);
        s.playingScene = st.playingScene; s.queuedScene = st.queuedScene;
        s.stopping = st.stopping; s.inSession = st.inSession;
        s.loading = st.loadingForLaunch; s.progress = st.progress;
        return s;
    };
    sessionView.launchClip = [this, slotFor] (int column, int scene)
    {
        const int slot = slotFor (column);
        if (slot >= 0 && ! processorRef.launchSessionClip (slot, scene))
            recordStatus.setText ("That clip's track is missing - re-grab it from a loaded track",
                                  juce::dontSendNotification);
    };
    sessionView.grabClip = [this, slotFor] (int column, int scene, double lengthBeats)
    {
        const int slot = slotFor (column);
        if (slot >= 0 && processorRef.captureSessionClipFromDeck (slot, scene, lengthBeats))
            recordStatus.setText ("Clip grabbed - click it to launch on the next "
                                  + juce::String (processorRef.getSessionQuantumBeats() == 0 ? "beat" : "quantum"),
                                  juce::dontSendNotification);
    };
    sessionView.deleteClip = [&p, slotFor] (int column, int scene)
    {
        if (const int slot = slotFor (column); slot >= 0) p.clearSessionClip (slot, scene);
    };
    sessionView.setClipLength = [&p, slotFor] (int column, int scene, double beats)
    {
        const int slot = slotFor (column);
        if (slot < 0) return;
        auto clip = p.getSessionClip (slot, scene);
        if (! clip.isValid()) return;
        clip.lengthBeats = beats;
        p.setSessionClip (slot, scene, clip);
    };
    sessionView.setClipLoop = [&p, slotFor] (int column, int scene, bool loop)
    {
        const int slot = slotFor (column);
        if (slot < 0) return;
        auto clip = p.getSessionClip (slot, scene);
        if (! clip.isValid()) return;
        clip.loop = loop;
        p.setSessionClip (slot, scene, clip);
    };
    sessionView.launchScene  = [&p] (int scene) { p.launchSessionScene (scene); };
    sessionView.getSceneName = [&p] (int scene) { return p.getSessionSceneName (scene); };
    sessionView.setSceneName = [&p] (int scene, juce::String name) { if (name.isNotEmpty()) p.setSessionSceneName (scene, name); };
    sessionView.stopColumn   = [&p, slotFor] (int column) { if (const int slot = slotFor (column); slot >= 0) p.stopSessionChannel (slot); };
    sessionView.stopAll      = [&p] { p.stopAllSessionClips(); };
    sessionView.getQuantum   = [&p] { return p.getSessionQuantumBeats(); };
    sessionView.setQuantum   = [&p] (int beats) { p.setSessionQuantumBeats (beats); };
    sessionView.getTempoText = [&p]
    {
        juce::String text;
        if (auto* bpm = p.parameters().getRawParameterValue ("masterBpm"))
            text << juce::String (bpm->load(), 1) << " BPM";
        return text;
    };

    addChildComponent (sessionView);   // hidden until selected
    sessionView.setComponentID ("session-workspace");
}
