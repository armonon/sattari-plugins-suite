// The channel tools page: one track channel's stem effects, timing, jumps and exports.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "ModelAvailability.h"

using namespace sdedit;
namespace blk = stemdeck::blocks;

namespace
{
using Page = blk::BlocksTrackToolsView;
juce::String stemParam (int displayStem, int tone)
{
    static constexpr const char* ids[] { "Filt", "Send", "Pitch" };
    return "Stem" + juce::String (DeckPlayer::stemLaneId (blk::kDisplayToProcessorStem[(size_t) displayStem] + DeckPlayer::drumsStem)) + ids[tone];
}
juce::String signedText (float v, int places) { return std::abs (v) < 0.005f ? juce::String ("0") : (v > 0.0f ? "+" : "") + juce::String (v, places); }
const juce::StringArray& sideWords()   { static const juce::StringArray w { "Left", "Both ends", "Right" }; return w; }
const juce::StringArray& snapWords()   { static const juce::StringArray w { "Off", "Bar", "1/2 beat", "1/4 beat", "1/8 beat" }; return w; }
const juce::StringArray& tempoWords()  { static const juce::StringArray w { "As read", "Half", "Double", "x1.5", "x2/3" }; return w; }
}

bool MainPluginEditor::wantsTrackTools() const
{
    return isPerformSurfaceActive() && channelDetailOpen && ! masterFocused && ! advancedVisible
        && processorRef.getChannelType (focusedChannelIndex) == ChannelType::trackDeck;
}

void MainPluginEditor::layoutTrackTools()
{
    const bool show = wantsTrackTools(), arriving = show && ! trackToolsPage.isVisible();
    trackToolsPage.setBounds (show ? getLocalBounds().withTop (headerBarBounds.getBottom()) : juce::Rectangle<int>());
    trackToolsPage.setVisible (show);
    if (! show) return;
    hidePerformSurface();
    if (arriving) { refreshTrackTools(); if (isShowing()) trackToolsPage.grabKeyboardFocus(); }
}

void MainPluginEditor::refreshTrackTools()
{
    if (wantsTrackTools() != trackToolsPage.isVisible()) { resized(); repaint(); return; }
    if (! trackToolsPage.isVisible()) return;
    const int slot = processorRef.getChannelSlot (focusedChannelIndex);
    if (! juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks)) return;
    const auto prefix = deckPrefix (slot);
    auto norm = [&] (const juce::String& id) { auto* p = processorRef.parameters().getParameter (prefix + id); return p != nullptr ? p->getValue() : 0.0f; };
    auto raw  = [&] (const juce::String& id) { auto* p = processorRef.parameters().getRawParameterValue (prefix + id); return p != nullptr ? p->load() : 0.0f; };

    Page::Facts f;
    const auto path = processorRef.getDeckPath (slot);
    f.loaded = processorRef.deckAt (slot).getLoadedAudio() != nullptr;
    f.letter = juce::String::charToString ((juce_wchar) ('A' + slot));
    f.title = path.isNotEmpty() ? juce::File (path).getFileNameWithoutExtension() : juce::String ("No song yet");
    for (int s = 0; s < blk::kNumStems; ++s)
    {
        for (int t = 0; t < Page::numStemTones; ++t) f.stem[(size_t) s][(size_t) t] = norm (stemParam (s, t));
        const float filt = raw (stemParam (s, Page::stemFilter)) - 0.5f, send = raw (stemParam (s, Page::stemEcho));
        f.stemText[(size_t) s] = { std::abs (filt) < 0.01f ? "Open" : filt < 0.0f ? "Lows" : "Highs",
                                   send < 0.005f ? juce::String ("Off") : juce::String (juce::roundToInt (send * 100.0f)),
                                   signedText (raw (stemParam (s, Page::stemPitch)), 1) };
    }
    f.choice[Page::tempoReading] = tempoWords()[juce::roundToInt (raw ("TempoInterpretation"))];
    f.choice[Page::syncMode]     = processorRef.getSyncModeChoices()[juce::roundToInt (raw ("SyncMode"))];
    f.choice[Page::keyTarget]    = processorRef.getKeyTargetChoices()[juce::roundToInt (raw ("KeyTarget"))];
    f.choice[Page::side]         = sideWords()[processorRef.getDeckCfSide (slot)];
    f.choice[Page::snap]         = snapWords()[juce::jlimit (0, 4, stripQuant[(size_t) slot])];
    const float macro = (float) deckControls[(size_t) slot].macroKnob.getValue();
    f.dial = { norm ("BeatOffset"), norm ("Downbeat"), macro };
    f.dialText = { signedText (raw ("BeatOffset"), 2), signedText (raw ("Downbeat"), 1),
                   macro < 0.005f ? juce::String ("Off") : juce::String (juce::roundToInt (macro * 100.0f)) };
    f.slipOn = processorRef.isDeckSlipEnabled (slot);
    f.keyOn = raw ("LiveKey") > 0.5f;
    f.introSet = processorRef.getIntroEnd (slot) >= 0.0;
    f.outroSet = processorRef.getOutroStart (slot) >= 0.0;
    f.looping = processorRef.getDeckLoopInSeconds (slot) >= 0.0 && processorRef.getDeckLoopOutSeconds (slot) > processorRef.getDeckLoopInSeconds (slot);

    const auto stems = processorRef.getDeckStemReadiness (slot);
    const float split = stems.progress;
    const bool splitting = stems.working, ready = split >= 0.999f;
    static const auto noStems = stemdeck::noAiStemsWords();
    f.canGetStems = stems.canPrepare;
    f.stemsWords = splitting ? "Stop getting stems" : ready ? "Get stems again" : "Get stems";
    // Strict and Groove play a song like this at its average speed.
    const int syncMode = juce::roundToInt (raw ("SyncMode"));
    const auto syncWarning = f.loaded && raw ("Sync") > 0.5f && syncMode <= 1 && processorRef.isDeckTempoUneven (slot)
        ? processorRef.getSyncModeChoices()[syncMode] + " cannot follow this song's uneven tempo, so it can drift off the beat. Try Anchor." : juce::String();
    f.status = ! f.loaded ? juce::String ("Load a song to use these.")
             : splitting  ? "Getting stems, " + juce::String (juce::roundToInt (split * 100.0f)) + "% done. " + (stems.hasStemAudio ? "Quick stems play" : "The whole song plays") + " until they are ready."
             : trackToolsNote.isNotEmpty() ? trackToolsNote
             : syncWarning.isNotEmpty() ? syncWarning
             : ready      ? juce::String ("Stems are ready.")
             : ! stems.canPrepare ? noStems + " Switches use the quick stems, which are rougher."
             : stems.hasStemAudio ? juce::String ("Stems stopped part way. Get stems to finish them.")
                                  : juce::String ("No stems yet. Switches use a quick split until you get them.");
    trackToolsPage.setFacts (f);
}

void MainPluginEditor::wireTrackTools()
{
    auto slot = [this] { return juce::jlimit (0, MainPluginProcessor::numDecks - 1, processorRef.getChannelSlot (focusedChannelIndex)); };
    auto set = [this, slot] (const juce::String& id, float norm)
    { if (auto* p = processorRef.parameters().getParameter (deckPrefix (slot()) + id)) p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm)); };
    auto openEffects = [this] (int chain)
    {
        refreshFxScopes();
        fxRack.selectChain (chain);
        advancedVisible = true;                       // Tools, with the rack on this stem; Close comes back here
        advancedToggle.setToggleState (true, juce::dontSendNotification);
        resized(); repaint();
    };

    auto& cb = trackToolsPage.callbacks;
    cb.onClose = [this] { showChannelDetail (focusedChannelIndex); };
    cb.onStemTone = [set] (int s, Page::StemTone t, float n) { set (stemParam (s, t), n); };
    cb.onStemFile = [this, slot] (int s) { openDeckStemChooser (slot(), blk::kDisplayToProcessorStem[(size_t) s] + DeckPlayer::drumsStem); };
    cb.onStemEffects = [slot, openEffects] (int s) { openEffects ((int) HostGraph::stemChain (slot(), blk::kDisplayToProcessorStem[(size_t) s])); };
    cb.onDial = [this, slot, set] (Page::Dial d, float n)
    {
        if (d == Page::sweep) deckControls[(size_t) slot()].macroKnob.setValue (n, juce::sendNotificationSync);
        else set (d == Page::gridShift ? "BeatOffset" : "Downbeat", n);
    };
    cb.onJump = [this, slot] (int bars) { processorRef.beatJumpDeck (slot(), bars); };
    cb.onRoll = [this] (double beats)
    {
        if (rollingSlot >= 0) processorRef.endDeckLoopRoll (rollingSlot);      // the channel it began on, even if the focus moved
        rollingSlot = -1;
        if (beats <= 0.0) return;
        rollingSlot = juce::jlimit (0, MainPluginProcessor::numDecks - 1, processorRef.getChannelSlot (focusedChannelIndex));
        const float bpm = processorRef.parameters().getRawParameterValue (deckPrefix (rollingSlot) + "Bpm")->load();
        processorRef.beginDeckLoopRoll (rollingSlot, beats * 60.0 / juce::jmax (1.0f, bpm));
    };
    cb.onChoice = [this, slot] (Page::Choice c, juce::Component& from)
    {
        static constexpr const char* ids[] { "TempoInterpretation", "SyncMode", "KeyTarget" };
        const int s = slot();
        const auto words = c == Page::tempoReading ? tempoWords() : c == Page::syncMode ? processorRef.getSyncModeChoices()
                         : c == Page::keyTarget ? processorRef.getKeyTargetChoices() : c == Page::side ? sideWords() : snapWords();
        const int now = c == Page::side ? processorRef.getDeckCfSide (s) : c == Page::snap ? stripQuant[(size_t) s]
                      : juce::roundToInt (processorRef.parameters().getRawParameterValue (deckPrefix (s) + ids[c])->load());
        juce::PopupMenu menu;
        for (int i = 0; i < words.size(); ++i) menu.addItem (i + 1, words[i], true, i == now);
        stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (from),
            [safe = juce::Component::SafePointer<MainPluginEditor> (this), c, s] (int picked)
            {
                if (safe == nullptr || picked == 0) return;
                if (c == Page::side) safe->processorRef.setDeckCfSide (s, picked - 1);
                else if (c == Page::snap) safe->stripQuant[(size_t) s] = picked - 1;
                else if (auto* p = safe->processorRef.parameters().getParameter (deckPrefix (s) + ids[c])) p->setValueNotifyingHost (p->convertTo0to1 ((float) (picked - 1)));
                safe->refreshTrackTools();
            });
    };
    cb.onAct = [this, slot, set, openEffects] (Page::Act a)
    {
        const int s = slot();
        auto& dc = deckControls[(size_t) s];
        auto press = [] (juce::Button& b) { if (b.onClick) b.onClick(); };
        const double now = processorRef.getDeckPlayheadSeconds (s);
        switch (a)
        {
            case Page::loopIn:       press (dc.loopIn); break;
            case Page::loopOut:      press (dc.loopOut); break;
            case Page::loopHalf:     press (dc.loopHalf); break;
            case Page::loopDouble:   press (dc.loopDouble); break;
            case Page::introEnd:     if (processorRef.getIntroEnd (s) >= 0.0) processorRef.clearIntroEnd (s); else processorRef.setIntroEnd (s, now); break;
            case Page::outroStart:   if (processorRef.getOutroStart (s) >= 0.0) processorRef.clearOutroStart (s); else processorRef.setOutroStart (s, now); break;
            case Page::slip:         processorRef.setDeckSlipEnabled (s, ! processorRef.isDeckSlipEnabled (s)); break;
            case Page::listenForKey: set ("LiveKey", processorRef.parameters().getRawParameterValue (deckPrefix (s) + "LiveKey")->load() > 0.5f ? 0.0f : 1.0f); break;
            case Page::loadSong:     openDeckChooser (s); break;
            case Page::getStems:     press (dc.aiStems); break;
            case Page::melodyToMidi: press (dc.extractMidi); trackToolsNote = "Writing the melody down. It lands in Arrange."; break;
            case Page::drumsToMidi:  press (dc.extractDrums); trackToolsNote = "Writing the drums down. They land in Arrange."; break;
            case Page::channelEffects: openEffects ((int) HostGraph::channelChain (s)); break;
            case Page::numActs:      break;
        }
        refreshTrackTools();
    };
    addChildComponent (trackToolsPage);
}
