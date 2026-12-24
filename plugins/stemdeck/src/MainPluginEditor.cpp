// MainPluginEditor: construction, keyboard handling and the remaining core
// handlers. Each surface/subsystem lives in its own MainPluginEditor_<Area>.cpp
// (see CMakeLists.txt); ArrangementRecorderView is in _Arrangement.cpp and the
// shared drawing helpers are in MainPluginEditorInternal.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "MainPluginEditorInternal.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

juce::String MainPluginEditor::deckPrefix (int deckIndex)
{
    return "deck" + juce::String::charToString ((juce_wchar) ('A' + juce::jlimit (0, MainPluginProcessor::numDecks - 1, deckIndex)));
}

juce::String MainPluginEditor::deckLabel (int deckIndex)
{
    return "Deck " + juce::String::charToString ((juce_wchar) ('A' + juce::jlimit (0, MainPluginProcessor::numDecks - 1, deckIndex)));
}

juce::String MainPluginEditor::padKeyLabel (int padIndex)
{
    return juce::String (juce::jlimit (1, PadBank::numPads, padIndex + 1));
}

int MainPluginEditor::padIndexForKeyPress (const juce::KeyPress& key)
{
    const auto c = key.getTextCharacter();
    if (c >= '1' && c <= '8')
        return (int) (c - '1');

    return -1;
}


MainPluginEditor::MainPluginEditor (MainPluginProcessor& p)
    : AudioProcessorEditor (&p),
      processorRef (p),
      presetManager (p.parameters(), "stemdeck")
{
    pendingSlotSeekSec.fill (-1.0);

    setLookAndFeel (&lookAndFeel);
    // paint() covers the complete editor background. Declaring that contract lets
    // JUCE clear vacated child bounds correctly while channel cards animate.
    setOpaque (true);
    thumbnailFormatManager.registerBasicFormats();
#if JUCE_USE_MP3AUDIOFORMAT
    thumbnailFormatManager.registerFormat (new juce::MP3AudioFormat(), true);
#endif

    setTitle ("Sattari Songboard");
    setDescription ("Perform, capture, arrange, and export a live set");
    setResizable (true, true);
    setResizeLimits (1024, 630, 4200, 2600);
    setSize (1680, 1000);
    setWantsKeyboardFocus (true);
    setMouseClickGrabsKeyboardFocus (true);

    setupComboBox (userPresets);
    userPresets.setTextWhenNothingSelected ("User presets...");
    userPresets.onChange = [this]
    {
        const auto name = userPresets.getText();
        if (name.isNotEmpty())
            presetManager.loadUserPreset (name);
    };
    savePresetButton.onClick = [this] { saveCurrentAsUserPreset(); };
    addAndMakeVisible (savePresetButton);
    refreshUserPresets();

    // Progressive disclosure keeps the performance surface calm while leaving
    // project setup, routing and integration tools one click away.
    setupButton (advancedToggle);
    advancedToggle.setClickingTogglesState (true);
    advancedToggle.setToggleState (advancedVisible, juce::dontSendNotification);
    advancedToggle.onClick = [this]
    {
        advancedVisible = advancedToggle.getToggleState();
        resized();
        repaint();
    };
    addAndMakeVisible (advancedToggle);

    // ── Channel add / remove ────────────────────────────────────────────────
    // Live, zero-dropout: the engine publishes a new immutable graph snapshot, so
    // channels already playing are never interrupted (StemDeckChannelDropout gate).
    setupButton (addChannelButton);
    addChannelButton.getProperties().set ("buttonRole", "primary");
    addChannelButton.setTooltip ("Add a channel. Anything playing keeps playing.");
    addChannelButton.onClick = [this] { showAddChannelMenu (&addChannelButton); };
    addAndMakeVisible (addChannelButton);

    setupButton (emptyAddSourceButton);
    emptyAddSourceButton.getProperties().set ("buttonRole", "primary");
    emptyAddSourceButton.getProperties().set ("sourceHero", true);
    emptyAddSourceButton.setTooltip ("Add a musical source");
    emptyAddSourceButton.setTitle ("Add Source");
    emptyAddSourceButton.onClick = [this] { showAddChannelMenu (&emptyAddSourceButton); };
    addAndMakeVisible (emptyAddSourceButton);

    setupButton (removeChannelButton);
    removeChannelButton.getProperties().set ("buttonRole", "danger");
    removeChannelButton.setTooltip ("Remove the last channel. Anything else keeps playing.");
    removeChannelButton.onClick = [this]
    {
        requestChannelRemoval (processorRef.getNumChannels() - 1);
    };
    addAndMakeVisible (removeChannelButton);
    refreshChannelButtons();
    title.setInterceptsMouseClicks (true, false);
    title.addMouseListener (this, false);

    // Discoverable Settings gear (advanced tools + showcase toggle live here).
    setupButton (settingsButton);
    settingsButton.setButtonText ("Settings");             // read by screen readers; drawn as a gear
    settingsButton.getProperties().set ("gearIcon", true);
    settingsButton.setTooltip ("Settings: audio setup, versions, health check, shortcuts");
    settingsButton.setTitle ("Settings");
    settingsButton.onClick = [this] { showSettingsMenu(); };
    addAndMakeVisible (settingsButton);

    setupButton (commandButton);
   #if JUCE_WINDOWS
    commandButton.setButtonText ("Search  Ctrl K");
    commandButton.setTooltip ("Search every Songboard action (Ctrl-K)");
   #else
    commandButton.setButtonText (u8 ("Search  \xe2\x8c\x98K"));
    commandButton.setTooltip ("Search every Songboard action (Command-K)");
   #endif
    commandButton.onClick = [this] { showCommandPalette(); };
    addAndMakeVisible (commandButton);

    setupButton (inspectorButton);
    inspectorButton.setButtonText ("Inspect");
    inspectorButton.setTooltip ("Details, checks and quick actions for the selected channel");
    inspectorButton.onClick = [this] { showQuickInspector(); };
    addAndMakeVisible (inspectorButton);

    setupButton (focusModeButton);
    focusModeButton.setClickingTogglesState (true);
    focusModeButton.setButtonText ("Focus");
    focusModeButton.setTooltip ("Hide the other channels and show only the selected one");
    focusModeButton.onClick = [this] { setFocusMode (focusModeButton.getToggleState()); };
    addAndMakeVisible (focusModeButton);

    setupButton (performanceFlowButton);
    performanceFlowButton.getProperties().set ("buttonRole", "primary");
    performanceFlowButton.setTooltip ("Open transitions, adaptive FX, live looper, rehearsal and continuity");
    performanceFlowButton.onClick = [this] { showPerformanceFlow(); };
    addAndMakeVisible (performanceFlowButton);

    for (int scene = 0; scene < MainPluginProcessor::numPerformanceScenes; ++scene)
    {
        auto& button = sceneButtons[(size_t) scene];
        setupButton (button);
        button.setButtonText ("S" + juce::String (scene + 1));
        button.setTooltip ("Recall performance scene " + juce::String (scene + 1)
                           + "; Shift-click to capture/overwrite it");
        button.onClick = [this, scene]
        {
            const bool capture = juce::ModifierKeys::getCurrentModifiers().isShiftDown()
                              || ! processorRef.hasPerformanceScene (scene);
            const bool ok = capture ? processorRef.capturePerformanceScene (scene)
                                    : processorRef.recallPerformanceScene (scene);
            sceneButtons[(size_t) scene].setToggleState (
                processorRef.hasPerformanceScene (scene), juce::dontSendNotification);
            recordStatus.setText (
                ok ? (capture ? "Captured scene " : "Recalled scene ") + juce::String (scene + 1)
                   : "Scene action failed",
                juce::dontSendNotification);
        };
        addAndMakeVisible (button);
    }

    setupFileBrowser();
    setupLibrary();

    title.setText ("Songboard", juce::dontSendNotification);
    title.setFont (stemdeck::tokens::display (23.0f));
    title.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
    title.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (title);

    subtitle.setText (u8 ("FOUR DECKS  \xe2\x80\xa2  STEM MIXER  \xe2\x80\xa2  ARRANGEMENT"), juce::dontSendNotification);
    subtitle.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    subtitle.setFont (juce::FontOptions (11.5f, juce::Font::bold));
    subtitle.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (subtitle);

    standaloneWorkflowGuide.setText (
        u8 ("RECORD captures the master, every channel and your moves \xe2\x80\xa2 Reload puts them back on the channels to rework"),
        juce::dontSendNotification);
    standaloneWorkflowGuide.setColour (juce::Label::textColourId,
                                       stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.85f));
    standaloneWorkflowGuide.setFont (juce::FontOptions (11.5f, juce::Font::bold));
    standaloneWorkflowGuide.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (standaloneWorkflowGuide);

    tempoLabel.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::signal));
    tempoLabel.setJustificationType (juce::Justification::centredRight);
    tempoLabel.setFont (juce::FontOptions (11.5f, juce::Font::bold));
    addAndMakeVisible (tempoLabel);

    pluginHostStatus.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    pluginHostStatus.setFont (juce::FontOptions (11.5f));
    pluginHostStatus.setJustificationType (juce::Justification::centredLeft);
    pluginHostStatus.setText (processorRef.getPluginHostStatus(), juce::dontSendNotification);
    addAndMakeVisible (pluginHostStatus);

    auto setupSectionLabel = [this] (juce::Label& label, const juce::String& text)
    {
        label.setText (text, juce::dontSendNotification);
        label.setFont (juce::FontOptions (13.0f, juce::Font::bold));
        label.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.82f));
        label.setJustificationType (juce::Justification::centredLeft);
        addAndMakeVisible (label);
    };
    setupSectionLabel (liveMixerLabel, "LIVE MIXER / STEM DECKS");
    setupSectionLabel (arrangementLabel, "ARRANGEMENT CAPTURE");
    setupSectionLabel (samplerLabel, "PERFORMANCE PADS");

    setupButton (scanPluginsButton);
    setupButton (reloadPluginCacheButton);
    setupButton (loadPluginButton);
    setupButton (clearChainButton);
    loadPluginButton.getProperties().set ("buttonRole", "primary");
    clearChainButton.getProperties().set ("buttonRole", "danger");
    setupComboBox (pluginChainSelector);
    setupComboBox (pluginSelector);
    pluginHostMessage.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    pluginHostMessage.setFont (juce::FontOptions (11.5f));
    pluginHostMessage.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (scanPluginsButton);
    addAndMakeVisible (reloadPluginCacheButton);
    addAndMakeVisible (loadPluginButton);
    addAndMakeVisible (clearChainButton);
    addAndMakeVisible (pluginHostMessage);

    masterKeyLabel.setText ("MASTER KEY", juce::dontSendNotification);
    masterKeyLabel.setColour (juce::Label::textColourId,
                              stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.85f));
    masterKeyLabel.setFont (juce::FontOptions (11.5f, juce::Font::bold));
    masterKeyLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (masterKeyLabel);
    setupComboBox (masterKey);
    {
        const auto keyChoices = processorRef.getKeyTargetChoices();
        for (int i = 0; i < keyChoices.size(); ++i)
            masterKey.addItem (keyChoices[i], i + 1);
        masterKey.setSelectedId (1, juce::dontSendNotification);
    }
    masterKeyAttachment = std::make_unique<ComboBoxAttachment> (processorRef.parameters(), "masterKey", masterKey);
    masterKey.setTooltip ("The project key. Channels set to match the key move to it. Off: no channel is moved.");
    setupButton (masterKeyModeButton);
    masterKeyModeButton.setClickingTogglesState (true);
    masterKeyModeButton.setTooltip ("Major or minor. Choose a project key first.");
    masterKeyModeButton.setTitle ("Major or minor");
    masterKeyModeButton.onStateChange = [this]
    {
        const auto text = masterKeyModeButton.getToggleState() ? "min" : "maj";
        if (masterKeyModeButton.getButtonText() != text) masterKeyModeButton.setButtonText (text);
    };
    addAndMakeVisible (masterKeyModeButton);
    // "maj" next to "Off" read as a setting that does something; it does nothing
    // until a key is chosen, so it is greyed until then.
    masterKey.onChange = [this] { masterKeyModeButton.setEnabled (masterKey.getSelectedId() > 1); };
    masterKey.onChange();
    masterKeyModeAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), "masterKeyMinor", masterKeyModeButton);
    setupButton (syncAllDecksButton);
    syncAllDecksButton.getProperties().set ("buttonRole", "sync");
    syncAllDecksButton.getProperties().set ("buttonIcon", "sync");
    syncAllDecksButton.setButtonText ("Match All");
    syncAllDecksButton.setTooltip ("Lock every armed track to the project BPM and match it to the project key");
    syncAllDecksButton.onClick = [this] { syncBpmAll(); syncKeyAll(); };
    addAndMakeVisible (syncAllDecksButton);

    setupButton (masterDeckButton);
    masterDeckButton.setTooltip ("Choose the tempo/key sync leader. This does not route or mute audio.");
    masterDeckButton.onClick = [this] { showMasterDeckMenu(); };
    addAndMakeVisible (masterDeckButton);

    // BEAT SYNC toggle: locks every deck's tempo to the GLOBAL tempo so they play
    // beat-matched, and makes the Global Tempo knob audibly re-time all synced decks.
    // Without this, tempo warp is off and the global tempo does nothing to the decks.
    setupButton (syncBpmButton);
    syncBpmButton.getProperties().set ("buttonRole", "positive");
    syncBpmButton.setClickingTogglesState (true);
    syncBpmButton.setColour (juce::TextButton::buttonOnColourId, stemdeck::tokens::c (stemdeck::tokens::deckA).withAlpha (0.35f));
    syncBpmButton.setColour (juce::TextButton::textColourOnId, stemdeck::tokens::c (stemdeck::tokens::deckA));
    syncBpmButton.setTooltip ("Beat sync: every synced channel plays at the project tempo and follows it when you change it. (B)");
    syncBpmButton.onClick = [this]
    {
        if (syncBpmButton.getToggleState())
            syncBpmAll();   // seed global tempo from the master deck, enable warp, phase-lock
        else if (auto* b = processorRef.parameters().getParameter ("beatSync"))
        {
            b->setValueNotifyingHost (0.0f);
            recordStatus.setText ("Beat sync off. Each channel plays at its own tempo.", juce::dontSendNotification);
        }
    };
    addAndMakeVisible (syncBpmButton);
    setupButton (syncKeyButton);
    syncKeyButton.getProperties().set ("buttonRole", "positive");
    syncKeyButton.setColour (juce::TextButton::buttonOnColourId, stemdeck::tokens::c (stemdeck::tokens::deckA).withAlpha (0.35f));
    syncKeyButton.setColour (juce::TextButton::textColourOnId, stemdeck::tokens::c (stemdeck::tokens::deckA));
    syncKeyButton.setTooltip ("Key sync: move every channel into a key that fits the master channel. (K)");
    syncKeyButton.onClick = [this] { syncKeyAll(); };
    addAndMakeVisible (syncKeyButton);
    setupButton (stemLinkToggle);
    stemLinkAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), "stemLink", stemLinkToggle);
    addAndMakeVisible (stemLinkToggle);

    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        const auto prefix = deckPrefix (d);
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
            processorRef.parameters().addParameterListener (
                prefix + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain", this);
    }

    const auto chainNames = processorRef.getPluginHostChainNames();
    for (int i = 0; i < chainNames.size(); ++i)
        pluginChainSelector.addItem (chainNames[i], i + 1);
    pluginChainSelector.setSelectedId (1, juce::dontSendNotification);
    refreshHostPluginChoices();
    scanPluginsButton.onClick = [this] { runPluginHostScan(); };
    reloadPluginCacheButton.onClick = [this]
    {
        const bool loaded = processorRef.loadPluginHostCache();
        refreshHostPluginChoices();
        pluginHostMessage.setText (loaded ? "Reloaded FX cache" : "No FX cache found yet", juce::dontSendNotification);
    };
    loadPluginButton.onClick = [this] { loadSelectedHostPlugin(); };
    clearChainButton.onClick = [this]
    {
        const int chainIndex = pluginChainSelector.getSelectedId() - 1;
        closeAllPluginWindows();   // clearing destroys the plugin processors
        processorRef.clearHostPluginChain (chainIndex);
        pluginHostMessage.setText ("Cleared " + pluginChainSelector.getText(), juce::dontSendNotification);
        fxRack.repaint();
    };
    setupButton (sattariFxButton);
    sattariFxButton.getProperties().set ("buttonRole", "primary");
    sattariFxButton.setColour (juce::TextButton::buttonColourId, stemdeck::tokens::c (stemdeck::tokens::deckA).withAlpha (0.20f));
    sattariFxButton.setTooltip ("Add a Sattari-suite effect to the selected chain (channel, mic or master)");
    sattariFxButton.onClick = [this] { showSattariFxMenu(); };
    addAndMakeVisible (sattariFxButton);

    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        auto deckName = stemdeck::channelLetterLabel (i).toUpperCase();
        deckWaves[(size_t) i] = std::make_unique<WaveformDisplay> (thumbnailFormatManager, thumbnailCache, deckName);
        // Focus follows the user's hands: dropping a track on a deck focuses it.
        deckWaves[(size_t) i]->setOnFileDropped ([this, i] (const juce::File& f)
                                                 { setFocusedDeck (i); requestDeckLoad (i, f); });
        // Empty decks show a real call to action; clicking it opens the file chooser.
        deckWaves[(size_t) i]->setShowDropHint (true);
        deckWaves[(size_t) i]->setOnBrowseRequest ([this, i] { openDeckChooser (i); });
        addAndMakeVisible (*deckWaves[(size_t) i]);

        deckWaveRegions[(size_t) i] = std::make_unique<stemdeck::WaveformRegion>();
        deckWaveRegions[(size_t) i]->setComponentID (deckPrefix (i) + "-waveform");
        deckWaveRegions[(size_t) i]->onFilesDropped = [this, i] (const juce::StringArray& files)
        {
            if (! files.isEmpty()) { setFocusedDeck (i); requestDeckLoad (i, juce::File (files[0])); }
        };
        deckWaveRegions[(size_t) i]->onSeekNorm = [this, i] (float norm)
        {
            const double total = processorRef.getDeckTotalSeconds (i);
            if (total > 0) processorRef.seekDeckSeconds (i, norm * total);
        };
        deckWaveRegions[(size_t) i]->onStemHeaderClicked = [this, i] (int column, bool solo)
        {
            // Display columns VOX/DRM/BAS/OTH -> processor stems 3/0/1/2. Both
            // switches are dispatched events, so a kill is captured intent and
            // replays; the gain change it writes glides (DeckPlayer).
            constexpr std::array<int, 4> colToStem {{ 3, 0, 1, 2 }};
            if (! juce::isPositiveAndBelow (column, 4)) return;
            const int stem = colToStem[(size_t) column];
            if (solo) processorRef.setStemSoloedDispatched (i, stem, ! processorRef.isStemSoloed (i, stem));
            else      processorRef.setStemMutedDispatched  (i, stem, ! processorRef.isStemMuted  (i, stem));
        };
        deckWaveRegions[(size_t) i]->onSetDownbeatNorm = [this, i] (float norm)
        {
            const double total = processorRef.getDeckTotalSeconds (i);
            const auto prefix = deckPrefix (i);
            const float bpm = processorRef.parameters().getRawParameterValue (
                                  prefix + "Bpm")->load();
            const double sourceBeat = norm * total * juce::jmax (1.0f, bpm) / 60.0;
            if (auto* downbeat = processorRef.parameters().getParameter (prefix + "Downbeat"))
                downbeat->setValueNotifyingHost (downbeat->convertTo0to1 (
                    (float) juce::jlimit (-64.0, 64.0, -sourceBeat)));
            if (auto* offset = processorRef.parameters().getParameter (prefix + "BeatOffset"))
                offset->setValueNotifyingHost (offset->convertTo0to1 (0.0f));
            recordStatus.setText (stemdeck::channelLetterLabel (i)
                                  + " downbeat anchored from the waveform",
                                  juce::dontSendNotification);
        };
        deckWaveRegions[(size_t) i]->onBeginWarpEdit = [this, i]
        {
            beginGridEdit (i, "Warp correction");
        };
        deckWaveRegions[(size_t) i]->onAddWarpMarkerNorm = [this, i] (float norm)
        {
            const int id = processorRef.addDeckUserWarpMarker (
                i, norm * processorRef.getDeckTotalSeconds (i));
            if (id >= 0)
                recordStatus.setText ("Added a warp anchor you can drag on channel "
                                      + stemdeck::channelLetterLabel (i), juce::dontSendNotification);
            return id;
        };
        deckWaveRegions[(size_t) i]->onMoveWarpMarkerNorm = [this, i] (int id, float norm)
        {
            processorRef.moveDeckUserWarpMarker (
                i, id, norm * processorRef.getDeckTotalSeconds (i));
        };
        deckWaveRegions[(size_t) i]->onRemoveWarpMarker = [this, i] (int id)
        {
            processorRef.removeDeckUserWarpMarker (i, id);
        };
        deckWaveRegions[(size_t) i]->setTooltip (
            "Click a stem name to kill it (Option-click solos); click or drag to scrub; Option-click sets downbeat; Shift-drag edits a warp anchor; right-click removes it");
        addChildComponent (*deckWaveRegions[(size_t) i]);   // shown only for loaded decks (resized())

        deckStrips[(size_t) i] = std::make_unique<stemdeck::DeckStrip> (i);
        configureDeckStrip (i);
        addAndMakeVisible (*deckStrips[(size_t) i]);

        setupDeck (deckControls[(size_t) i], deckPrefix (i), u8 ("\xe2\x96\xb6 PLAY"));   // stopped default; timer swaps to STOP
        {
            const auto accent = deckAccent (i);
            auto& dc = deckControls[(size_t) i];
            for (auto* knob : { &dc.low, &dc.mid, &dc.high, &dc.filter })
            {
                knob->setColour (juce::Slider::rotarySliderFillColourId, accent);
                knob->setColour (juce::Slider::trackColourId, accent);
            }
            for (auto& sg : dc.stemGains)
            {
                sg.setColour (juce::Slider::rotarySliderFillColourId, accent);
                sg.setColour (juce::Slider::trackColourId, accent);
            }
            for (auto* fader : { &dc.volume, &dc.fader, &dc.pitch })
                fader->setColour (juce::Slider::trackColourId, accent);
            dc.play   .setColour (juce::TextButton::buttonOnColourId, accent.withAlpha (0.55f));
            dc.cue    .setColour (juce::TextButton::buttonOnColourId, accent.withAlpha (0.55f));
            const std::array<juce::Colour, 4> compactStemColours {{
                juce::Colour (stemdeck::tokens::stemVox),
                juce::Colour (stemdeck::tokens::stemDrm),
                juce::Colour (stemdeck::tokens::stemBas),
                juce::Colour (stemdeck::tokens::stemOth)
            }};
            for (int s = 0; s < 4; ++s)
                dc.compactStemButtons[(size_t) s].setColour (
                    juce::TextButton::buttonOnColourId,
                    compactStemColours[(size_t) s].withAlpha (0.58f));
            dc.liveKey.setColour (juce::ToggleButton::tickColourId, accent);
            dc.keyLock.setColour (juce::ToggleButton::tickColourId, accent);
        }
        deckControls[(size_t) i].load.onClick = [this, i] { openDeckChooser (i); };
        deckControls[(size_t) i].loadStem.onClick = [this, i]
        {
            const int selectedLane = deckControls[(size_t) i].stemLane.getSelectedId() - 1;
            openDeckStemChooser (i, selectedLane < 0 ? DeckPlayer::fullMixStem : selectedLane);
        };
        deckControls[(size_t) i].aiStems.onClick = [this, i]
        {
            if (processorRef.getDeckStemReadiness (i).working) processorRef.cancelDeckAiStems (i);
            else                                               requestStems (i);
        };
        // Compact display order mirrors the vertical performance waveform rather
        // than the processor's storage order (drums, bass, other, vocals).
        constexpr std::array<int, 4> compactToProcessorStem {{ 3, 0, 1, 2 }};
        for (int displayStem = 0; displayStem < 4; ++displayStem)
        {
            auto& button = deckControls[(size_t) i].compactStemButtons[(size_t) displayStem];
            const int processorStem = compactToProcessorStem[(size_t) displayStem];
            button.onClick = [this, i, processorStem]
            {
                processorRef.setStemMutedDispatched (
                    i, processorStem, ! processorRef.isStemMuted (i, processorStem));
            };
        }
        // CUE = return to the cue point (hot cue 1 when set, else track start) —
        // real DJ cue semantics rather than a mislabelled rewind.
        deckControls[(size_t) i].cue.setTooltip ("Jump to the cue point (hot cue 1 if set, else track start)");
        deckControls[(size_t) i].cue.onClick = [this, i]
        {
            const double cuePoint = processorRef.getHotCue (i, 0);
            if (cuePoint >= 0.0)
                processorRef.seekDeckSeconds (i, cuePoint);
            else
                processorRef.rewindDeck (i);
        };

        // Audio→MIDI: extract the deck's melody (YIN) into an arrangement MIDI clip.
        {
            auto& btn = deckControls[(size_t) i].extractMidi;
            setupButton (btn);
            btn.setButtonText (u8 ("\xe2\x86\x92 MIDI"));
            btn.setTooltip ("Turn this channel's melody into a MIDI clip (one note at a time)");
            btn.onClick = [this, i]
            {
                const juce::File file (processorRef.getDeckPath (i));
                auto& dcc = deckControls[(size_t) i];
                if (! file.existsAsFile())
                {
                    dcc.stemStatus.setText ("Load audio first", juce::dontSendNotification);
                    return;
                }
                const bool neural = NeuralTranscriber::isAvailable();
                dcc.stemStatus.setText (neural ? u8 ("Neural transcription (basic-pitch)\xe2\x80\xa6")
                                               : u8 ("Extracting melody (YIN)\xe2\x80\xa6"),
                                        juce::dontSendNotification);
                juce::Component::SafePointer<MainPluginEditor> safe (this);
                uiWorkPool.addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
                    [safe, file, i, neural]() -> juce::ThreadPoolJob::JobStatus
                {
                    // Self-contained: no editor/processor state touched off-thread.
                    std::vector<MelodyExtractor::Note> notes;
                    juce::String msg;
                    bool usedNeural = false;
                    if (neural)
                        usedNeural = NeuralTranscriber::transcribe (file, notes, msg);
                    if (! usedNeural)   // not installed, failed, or produced nothing → YIN
                    {
                        juce::AudioFormatManager fm;
                        fm.registerBasicFormats();
                        if (std::unique_ptr<juce::AudioFormatReader> reader { fm.createReaderFor (file) })
                        {
                            const auto len = (int) juce::jmin<juce::int64> (reader->lengthInSamples,
                                                                            (juce::int64) (reader->sampleRate * 90.0));
                            juce::AudioBuffer<float> buf ((int) reader->numChannels, len);
                            reader->read (&buf, 0, len, 0, true, true);
                            notes = MelodyExtractor::extract (buf, reader->sampleRate);
                        }
                    }
                    juce::MessageManager::callAsync ([safe, extractedNotes = std::move (notes), i, usedNeural]() mutable
                    {
                        if (safe != nullptr)
                            safe->applyExtractedMelody (i, extractedNotes, usedNeural);
                    });
                    return juce::ThreadPoolJob::jobHasFinished;
                }));
            };
            addAndMakeVisible (btn);
        }

        // Beatbox→drums: classify transients into kick/snare/hat, print a drum clip.
        {
            auto& btn = deckControls[(size_t) i].extractDrums;
            setupButton (btn);
            btn.setButtonText (u8 ("\xe2\x86\x92 DRUMS"));
            btn.setTooltip ("Turn beatboxing / percussion into a drum pattern (kick, snare, hat)");
            btn.onClick = [this, i]
            {
                const juce::File file (processorRef.getDeckPath (i));
                auto& dcc = deckControls[(size_t) i];
                if (! file.existsAsFile())
                {
                    dcc.stemStatus.setText ("Load audio first", juce::dontSendNotification);
                    return;
                }
                dcc.stemStatus.setText (u8 ("Detecting drum hits\xe2\x80\xa6"), juce::dontSendNotification);
                juce::Component::SafePointer<MainPluginEditor> safe (this);
                uiWorkPool.addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
                    [safe, file, i]() -> juce::ThreadPoolJob::JobStatus
                {
                    juce::AudioFormatManager fm;
                    fm.registerBasicFormats();
                    std::vector<MelodyExtractor::Note> drumHits;
                    if (std::unique_ptr<juce::AudioFormatReader> reader { fm.createReaderFor (file) })
                    {
                        const auto len = (int) juce::jmin<juce::int64> (reader->lengthInSamples,
                                                                        (juce::int64) (reader->sampleRate * 60.0));
                        juce::AudioBuffer<float> buf ((int) reader->numChannels, len);
                        reader->read (&buf, 0, len, 0, true, true);
                        drumHits = DrumExtractor::extract (buf, reader->sampleRate);
                    }
                    juce::MessageManager::callAsync ([safe, extractedDrumHits = std::move (drumHits), i]() mutable
                    {
                        if (safe != nullptr)
                            safe->applyExtractedDrums (i, extractedDrumHits);
                    });
                    return juce::ThreadPoolJob::jobHasFinished;
                }));
            };
            addAndMakeVisible (btn);
        }

        // Seek on waveform click
        deckWaves[(size_t) i]->setOnSeekRequest ([this, i] (double seconds)
        {
            processorRef.seekDeckSeconds (i, seconds);
        });

        setupHotCueButtons (i);
        setupLoopControls (i);
        setupToolTabs (i);

        // Beat jump buttons — back: bars[0]=4 [1]=8 [2]=16 [3]=32
        {
            static constexpr double kBars[] = { 4.0, 8.0, 16.0, 32.0 };
            static constexpr const char* kBackLabels[] = { "◀4", "◀8", "◀16", "◀32" };
            static constexpr const char* kFwdLabels[]  = { "4▶", "8▶", "16▶", "32▶" };
            auto& dc = deckControls[(size_t) i];
            for (size_t b = 0; b < 4; ++b)
            {
                dc.beatJumpBack[b].setButtonText (u8 (kBackLabels[b]));
                setupButton (dc.beatJumpBack[b]);
                dc.beatJumpBack[b].onClick = [this, i, b] { processorRef.beatJumpDeck (i, -kBars[b]); };
                addAndMakeVisible (dc.beatJumpBack[b]);

                dc.beatJumpFwd[b].setButtonText (u8 (kFwdLabels[b]));
                setupButton (dc.beatJumpFwd[b]);
                dc.beatJumpFwd[b].onClick = [this, i, b] { processorRef.beatJumpDeck (i, kBars[b]); };
                addAndMakeVisible (dc.beatJumpFwd[b]);
            }
        }

        // Built-in FX sliders
        {
            auto& dc = deckControls[(size_t) i];
            setupSlider (dc.reverbMix, true);
            dc.reverbMix.setTooltip ("Reverb mix");
            dc.reverbMix.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            dc.reverbMix.setPopupDisplayEnabled (true, true, this);
            addAndMakeVisible (dc.reverbMix);
            dc.reverbMixAttachment = std::make_unique<SliderAttachment> (
                processorRef.parameters(), deckPrefix (i) + "RevMix", dc.reverbMix);

            setupSlider (dc.echoMix, true);
            dc.echoMix.setTooltip ("Echo mix");
            dc.echoMix.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            dc.echoMix.setPopupDisplayEnabled (true, true, this);
            addAndMakeVisible (dc.echoMix);
            dc.echoMixAttachment = std::make_unique<SliderAttachment> (
                processorRef.parameters(), deckPrefix (i) + "EchoMix", dc.echoMix);

            setupMacroKnob (i);

            // Per-stem FX: filter + space/echo send for drums/bass/music/vocals.
            static const char* stemShort[4] = { "Drums", "Bass", "Music", "Vocals" };
            for (int s = 0; s < 4; ++s)
            {
                const auto id = DeckPlayer::stemLaneId (DeckPlayer::drumsStem + s);
                setupSlider (dc.stemFilt[(size_t) s], true);
                dc.stemFilt[(size_t) s].setTooltip (juce::String (stemShort[s]) + " filter (LP <-> HP)");
                dc.stemFilt[(size_t) s].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
                dc.stemFilt[(size_t) s].setPopupDisplayEnabled (true, true, this);
                addAndMakeVisible (dc.stemFilt[(size_t) s]);
                dc.stemFiltAttachments[(size_t) s] = std::make_unique<SliderAttachment> (
                    processorRef.parameters(), deckPrefix (i) + "Stem" + id + "Filt", dc.stemFilt[(size_t) s]);

                setupSlider (dc.stemSend[(size_t) s], true);
                dc.stemSend[(size_t) s].setTooltip (juce::String (stemShort[s]) + " space/echo send");
                dc.stemSend[(size_t) s].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
                dc.stemSend[(size_t) s].setPopupDisplayEnabled (true, true, this);
                addAndMakeVisible (dc.stemSend[(size_t) s]);
                dc.stemSendAttachments[(size_t) s] = std::make_unique<SliderAttachment> (
                    processorRef.parameters(), deckPrefix (i) + "Stem" + id + "Send", dc.stemSend[(size_t) s]);

                // Independent per-stem pitch (semitones) — e.g. pitch vocals only.
                setupSlider (dc.stemPitch[(size_t) s], true);
                dc.stemPitch[(size_t) s].setTooltip (juce::String (stemShort[s]) + " pitch (semitones, independent)");
                dc.stemPitch[(size_t) s].setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
                dc.stemPitch[(size_t) s].setPopupDisplayEnabled (true, true, this);
                addAndMakeVisible (dc.stemPitch[(size_t) s]);
                dc.stemPitchAttachments[(size_t) s] = std::make_unique<SliderAttachment> (
                    processorRef.parameters(), deckPrefix (i) + "Stem" + id + "Pitch", dc.stemPitch[(size_t) s]);
            }
        }

        setupSlipAndRoll (i);

        // ── Crossfader assign buttons: A / Ctr / B ───────────────────────────
        static const char* const kCfLabels[] = { "A", "Ctr", "B" };
        auto& dc2 = deckControls[(size_t) i];
        for (int s = 0; s < 3; ++s)
        {
            auto& btn = dc2.cfSideBtns[(size_t) s];
            btn.setButtonText (kCfLabels[s]);
            setupButton (btn);
            btn.setClickingTogglesState (false);
            const int side = s;
            const int deckIdx = i;
            btn.onClick = [this, deckIdx, side]
            {
                processorRef.setDeckCfSide (deckIdx, side);
                // Refresh toggle visuals
                for (int ss = 0; ss < 3; ++ss)
                    deckControls[(size_t) deckIdx].cfSideBtns[(size_t) ss]
                        .setToggleState (ss == side, juce::dontSendNotification);
            };
            addAndMakeVisible (btn);
        }
        // Set initial toggle state from state
        const int curSide = processorRef.getDeckCfSide (i);
        for (int s = 0; s < 3; ++s)
            dc2.cfSideBtns[(size_t) s].setToggleState (s == curSide, juce::dontSendNotification);
    }

    // Tap tempo
    setupButton (tapTempoButton);
    tapTempoButton.onClick = [this] { processorRef.tapTempo(); };
    addAndMakeVisible (tapTempoButton);
    setupButton (masterTapButton);
    masterTapButton.onClick = [this] { processorRef.tapTempo(); };
    addAndMakeVisible (masterTapButton);
    setupButton (masterKeyLockButton);
    masterKeyLockButton.onClick = [this] { keyLockAllButton.triggerClick(); };
    masterKeyLockButton.setTooltip ("Toggle key lock for every channel");
    addAndMakeVisible (masterKeyLockButton);

    // Universal transport: one button to play / stop every deck at once. Self-paints
    // via ToolButton (pill + vector icon); `isActive` drives the STOP/playing state.
    masterPlayButton.setTooltip ("Play or stop every channel at once");
    masterPlayButton.setComponentID ("global-play");
    masterPlayButton.isActive = [this]
    {
        for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
            if (processorRef.parameters().getRawParameterValue (deckPrefix (i) + "Play")->load() > 0.5f)
                return true;
        return false;
    };
    masterPlayButton.onClick = [this]
    {
        const bool anyPlaying = masterPlayButton.isActive();
        const float target = anyPlaying ? 0.0f : 1.0f;   // any playing -> stop all, else start all
        // Start only channels with a song: Play used to go on for the empty ones too, so
        // a song dropped on one later started by itself, and a take gave it stem rows.
        for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
            if (auto* playParameter = processorRef.parameters().getParameter (deckPrefix (i) + "Play"))
                if (anyPlaying || processorRef.getDeckPath (i).isNotEmpty())
                    playParameter->setValueNotifyingHost (target);
    };
    addAndMakeVisible (masterPlayButton);

    // Prominent top-bar REC: arm/stop capturing the performance. Turns solid red
    // while recording via `isActive`.
    topRecordButton.setTooltip ("Record your performance into the arrangement. Press again to stop and keep the take.");
    topRecordButton.setComponentID ("global-record");
    topRecordButton.isActive = [this] { return processorRef.isMasterRecording(); };
    topRecordButton.onClick = [this]
    {
        // While a take records this stops it and keeps it (2026-12-19). It used to only
        // say "Hold STOP in the recording bar", a bar the Blocks screens do not show, so
        // the take could not be stopped from the screen at all.
        toggleRecording();
    };
    addAndMakeVisible (topRecordButton);
    // The app holds the last two minutes all the time. In a host it does not: every
    // instance would hold a few hundred megabytes of audio.
    if (juce::JUCEApplicationBase::isStandaloneApp()) processorRef.setRollingCaptureEnabled (true);
    topKeepButton.setTooltip ("Put the last two minutes in Arrange, ready to edit, even if Record was off. The music keeps playing.");
    topKeepButton.setComponentID ("global-keep");
    topKeepButton.setName ("Keep the last two minutes");
    topKeepButton.onClick = [this] { keepLastTwoMinutes(); };
    addChildComponent (topKeepButton);

    automixButton.setTooltip ("Auto-mix: phrase-aligned, tempo- and key-matched transition from the playing channel to the next loaded one");
    automixButton.onClick = [this] { startAutomix(); };
    addAndMakeVisible (automixButton);

    setupButton (safeModeButton);
    safeModeButton.getProperties().set ("buttonRole", "safe");
    safeModeButton.getProperties().set ("buttonIcon", "safe");
    safeModeButton.setClickingTogglesState (true);
    safeModeButton.setColour (juce::TextButton::buttonOnColourId,
                              stemdeck::tokens::c (stemdeck::tokens::warn).withAlpha (0.62f));
    safeModeButton.setTooltip ("Emergency dry path: bypass hosted, stem, channel and master FX; release temporary loops and slip without stopping the music");
    safeModeButton.onClick = [this]
    {
        const bool enabled = safeModeButton.getToggleState();
        processorRef.setPerformanceSafeMode (enabled);
        recordStatus.setText (enabled
            ? "SAFE MODE - dry mix is live; plug-ins and performance FX are bypassed"
            : "Safe mode cleared - plug-ins and performance FX restored",
            juce::dontSendNotification);
    };
    addAndMakeVisible (safeModeButton);

    automixStatusLabel.setFont (juce::FontOptions (10.0f));
    automixStatusLabel.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    automixStatusLabel.setJustificationType (juce::Justification::centredLeft);
    automixStatusLabel.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (automixStatusLabel);

    // Camelot wheel & MIDI learn buttons
    setupButton (camelotButton);
    camelotButton.onClick = [this] { showCamelotWheel (-1); };
    addAndMakeVisible (camelotButton);

    setupButton (midiLearnButton);
    midiLearnButton.onClick = [this] { updateMidiLearnUI(); };
    addAndMakeVisible (midiLearnButton);

    libraryMetaLabel.setFont (juce::FontOptions (10.0f));
    libraryMetaLabel.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    libraryMetaLabel.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (libraryMetaLabel);

    addAndMakeVisible (mixerPanel);
    masterFxPad.setAccent (deckAccent (0));   // product cyan
    masterFxPad.attach (processorRef.parameters(), "masterFxX", "masterFxY");
    // Kept attached so old sessions and automation remain readable, but the fixed
    // XY panel is retired. Master filtering now belongs in the visible FX rack.
    addChildComponent (masterFxPad);
    setupSlider (crossfader, false);
    // A transition's raw 0..1 value is meaningless; the panel names both selected
    // endpoints and reports their complete balance instead of an ambiguous single
    // percentage (for example, "A 83 / C 17").
    crossfader.textFromValueFunction = [this] (double v) -> juce::String
    {
        const bool rev = crossfaderCurve.getSelectedId() == 4;
        const auto leftName  = rev ? transitionTo.getText() : transitionFrom.getText();
        const auto rightName = rev ? transitionFrom.getText() : transitionTo.getText();
        const int rightPct = (int) std::round (juce::jlimit (0.0, 1.0, v) * 100.0);
        return leftName + " " + juce::String (100 - rightPct)
             + " / " + rightName + " " + juce::String (rightPct);
    };
    crossfader.setDoubleClickReturnValue (true, 0.5);
    crossfader.updateText();
    // The CROSSFADER panel header carries the tabular value; hide the slider's own
    // textbox so the fader reads as one clean control (no duplicate 0.5 under it).
    crossfader.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    crossfader.setTooltip ("Transition: hands off between any two selected channels. Double-click to centre.");

    for (auto* box : { &transitionFrom, &transitionTo })
    {
        setupComboBox (*box);
        for (int i = 0; i < MainPluginProcessor::getMaxChannels(); ++i)
            box->addItem (juce::String::charToString ((juce::juce_wchar) ('A' + i)), i + 1);
        addAndMakeVisible (*box);
    }
    transitionFrom.setTooltip ("Channel fading out of this transition");
    transitionTo.setTooltip ("Channel fading into this transition");

    // Response curve: Reverse swaps the endpoints while preserving the smooth law.
    setupComboBox (crossfaderCurve);
    crossfaderCurve.addItem ("Smooth", 1);
    crossfaderCurve.addItem ("Linear", 2);
    crossfaderCurve.addItem ("Sharp",  3);
    crossfaderCurve.addItem ("Reverse", 4);
    crossfaderCurve.setTooltip ("Transition curve: Smooth, Linear, Sharp, or a reversed smooth handoff");
    addAndMakeVisible (crossfaderCurve);

    setupButton (crossfaderCenter);
    crossfaderCenter.getProperties().set ("buttonRole", "secondary");
    crossfaderCenter.setTooltip ("Set an equal 50 / 50 blend. You can also double-click the fader.");
    crossfaderCenter.onClick = [this]
    {
        crossfader.setValue (0.5, juce::sendNotificationSync);
        crossfader.updateText();
    };
    addAndMakeVisible (crossfaderCenter);

    auto refreshTransitionUi = [this]
    {
        const auto colourFor = [] (int selectedId)
        {
            return deckAccent (juce::jlimit (0, MainPluginProcessor::numDecks - 1,
                                             selectedId - 1));
        };
        transitionFrom.setColour (juce::ComboBox::textColourId,
                                  colourFor (transitionFrom.getSelectedId()));
        transitionTo.setColour (juce::ComboBox::textColourId,
                                colourFor (transitionTo.getSelectedId()));
        crossfader.updateText();
    };
    transitionFrom.onChange = refreshTransitionUi;
    transitionTo.onChange = refreshTransitionUi;
    crossfaderCurve.onChange = refreshTransitionUi;

    setupButton (crossfaderReverse);
    crossfaderReverse.setClickingTogglesState (true);
    crossfaderReverse.setColour (juce::TextButton::buttonOnColourId,
                                 stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f));
    crossfaderReverse.setTooltip ("Reverse (hamster): swap which end feeds A/C vs B/D");
    crossfaderReverse.onClick = [this] { crossfader.updateText(); };   // keep the readout in sync
    addAndMakeVisible (crossfaderReverse);

    static const char* const masterStemNames[4] = { "Drums", "Bass", "Other", "Vocals" };
    static const char* const masterStemIds[4] = { "Drums", "Bass", "Music", "Vocals" };
    static constexpr juce::uint32 masterStemColours[] {
        stemdeck::tokens::stemDrm, stemdeck::tokens::stemBas,
        stemdeck::tokens::stemOth, stemdeck::tokens::stemVox
    };
    for (int stem = 0; stem < 4; ++stem)
    {
        auto& gain = masterStemGains[(size_t) stem];
        gain.setStemColour (stemdeck::tokens::c (masterStemColours[stem]));
        gain.setComponentID ("master-stem-gain-" + juce::String (stem));
        gain.setRange (0.0, 300.0, 1.0);
        gain.setSkewFactorFromMidPoint (100.0);
        gain.setDoubleClickReturnValue (true, 100.0);
        gain.setTooltip (juce::String (masterStemNames[stem]) + " contribution to the master bus (0/100/300%)");
        addAndMakeVisible (gain);

        auto& mute = masterStemMutes[(size_t) stem];
        auto& solo = masterStemSolos[(size_t) stem];
        mute.setComponentID ("master-stem-mute-" + juce::String (stem));
        solo.setComponentID ("master-stem-solo-" + juce::String (stem));
        mute.setButtonText ("M"); solo.setButtonText ("S");
        mute.setTooltip (juce::String (masterStemNames[stem]) + ": mute this stem on every channel");
        solo.setTooltip (juce::String (masterStemNames[stem]) + ": solo this stem on every channel");
        for (auto* button : { &mute, &solo })
        {
            setupButton (*button);
            button->setClickingTogglesState (true);
            addAndMakeVisible (*button);
        }
        // Neutral at rest: colour means muted/soloed, not merely available.
        mute.setColour (juce::TextButton::buttonOnColourId, stemdeck::tokens::c (stemdeck::tokens::meterHot));
        solo.setColour (juce::TextButton::buttonOnColourId, stemdeck::tokens::c (stemdeck::tokens::warn));
        const auto prefix = "masterStem" + juce::String (masterStemIds[stem]);
        masterStemGainAttachments[(size_t) stem] = std::make_unique<SliderAttachment> (
            processorRef.parameters(), prefix + "Gain", gain);
        masterStemMuteAttachments[(size_t) stem] = std::make_unique<ButtonAttachment> (
            processorRef.parameters(), prefix + "Mute", mute);
        masterStemSoloAttachments[(size_t) stem] = std::make_unique<ButtonAttachment> (
            processorRef.parameters(), prefix + "Solo", solo);
    }
    setupSlider (masterBpm, false, " BPM");
    setupSlider (master, false, "%");
    master.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 56, 20);
    master.setDoubleClickReturnValue (true, 0.0);   // stored dB; displayed as 100%
    master.setTooltip ("Master output level. Double-click to return to unity (100%).");
    setupSlider (masterFilter, true);
    masterFilter.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    masterFilter.setDoubleClickReturnValue (true, 0.5);
    masterFilter.setTooltip ("Permanent master filter. Add all other master effects in the rack.");
    addAndMakeVisible (masterFilter);
    setupSlider (limiter, true, " dB");
    setupButton (resetOutputButton);
    resetOutputButton.setTooltip (
        "Recover sound: restore channel and output gains/EQ, clear mute/solo, centre the transition, and bypass inserts");
    const auto recoverOutput = [this]
    {
        auto setRealValue = [this] (const juce::String& id, float value)
        {
            if (auto* parameter = processorRef.parameters().getParameter (id))
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
        };
        setRealValue ("master", 0.0f);
        setRealValue ("masterFxX", 0.5f);
        setRealValue ("crossfader", 0.5f);
        setRealValue ("limiterCeiling", -1.0f);

        for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
        {
            const auto prefix = deckPrefix (deck);
            bool hasAllSeparatedStems = true;
            for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
                hasAllSeparatedStems = hasAllSeparatedStems
                                    && processorRef.getDeckStemLoadedAudio (deck, lane) != nullptr;

            setRealValue (prefix + "Volume", 0.0f);
            setRealValue (prefix + "Fader", 1.0f);
            setRealValue (prefix + "Low", 0.0f);
            setRealValue (prefix + "Mid", 0.0f);
            setRealValue (prefix + "High", 0.0f);
            setRealValue (prefix + "Filter", 0.0f);
            setRealValue (prefix + "RevMix", 0.0f);
            setRealValue (prefix + "EchoMix", 0.0f);
            setRealValue (prefix + "StemFullGain",
                          hasAllSeparatedStems ? stemdeck::stemgain::kMin
                                               : stemdeck::stemgain::kUnity);
            for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            {
                const auto stemPrefix = prefix + "Stem" + DeckPlayer::stemLaneId (lane);
                setRealValue (stemPrefix + "Gain", stemdeck::stemgain::kUnity);
                setRealValue (stemPrefix + "Pitch", 0.0f);
                setRealValue (stemPrefix + "Filt", 0.5f);
                setRealValue (stemPrefix + "Send", 0.0f);
            }
            processorRef.setChainBypassDispatched (deck, true);
        }
        for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
        {
            if (processorRef.isChannelMuted (channel))
                processorRef.toggleChannelMute (channel);
            if (processorRef.isChannelSoloed (channel))
                processorRef.toggleChannelSolo (channel);
        }
        for (const auto* stem : { "Drums", "Bass", "Music", "Vocals" })
        {
            const auto prefix = "masterStem" + juce::String (stem);
            setRealValue (prefix + "Gain", stemdeck::stemgain::kUnity);
            setRealValue (prefix + "Mute", 0.0f);
            setRealValue (prefix + "Solo", 0.0f);
        }
        processorRef.setChainBypassDispatched ((int) HostGraph::Chain::master, true);
        processorRef.setMasterMonitorMono (false);
        processorRef.setMasterMonitorDim (false);
        processorRef.setMasterMonitorMute (false);
        monitorMonoButton.setToggleState (false, juce::dontSendNotification);
        monitorDimButton.setToggleState (false, juce::dontSendNotification);
        monitorMuteButton.setToggleState (false, juce::dontSendNotification);
        recordStatus.setText (
            "Sound restored: unity gain, neutral EQ, mute/solo and monitor utilities cleared, inserts bypassed",
            juce::dontSendNotification);
    };
    resetOutputButton.onClick = [this, recoverOutput]
    {
        juce::PopupMenu confirm;
        confirm.addSectionHeader ("Reset gains/EQ, clear mute/solo, centre mix and bypass inserts?");
        confirm.addItem (1, "Recover Audio");
        confirm.addItem (2, "Cancel");
        stemdeck::inBlocksLook (confirm).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&anchorFor (resetOutputButton)),
            [safe = juce::Component::SafePointer<MainPluginEditor> (this), recoverOutput] (int choice)
            {
                if (safe != nullptr && choice == 1) recoverOutput();
            });
    };
    addAndMakeVisible (resetOutputButton);

    for (auto* button : { &monitorMonoButton, &monitorDimButton, &monitorMuteButton })
    {
        setupButton (*button);
        button->setClickingTogglesState (true);
        button->setColour (juce::TextButton::buttonOnColourId,
                           stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.72f));
        addAndMakeVisible (*button);
    }
    monitorMonoButton.setTooltip (
        "Monitor the master in mono to expose phase cancellation. Recordings and exports remain stereo.");
    monitorDimButton.setTooltip (
        "Reduce monitor level by 12 dB without changing the recorded or exported master.");
    monitorMuteButton.setTooltip (
        "Mute only the monitor output. Recording and retrospective capture continue safely.");
    monitorMuteButton.setColour (juce::TextButton::buttonOnColourId,
                                 stemdeck::tokens::c (stemdeck::tokens::danger).withAlpha (0.78f));
    monitorMonoButton.onClick = [this]
    {
        processorRef.setMasterMonitorMono (monitorMonoButton.getToggleState());
    };
    monitorDimButton.onClick = [this]
    {
        processorRef.setMasterMonitorDim (monitorDimButton.getToggleState());
    };
    monitorMuteButton.onClick = [this]
    {
        processorRef.setMasterMonitorMute (monitorMuteButton.getToggleState());
    };

    setupButton (resetMetersButton);
    resetMetersButton.setTooltip ("Restart integrated loudness and stereo-image metering");
    resetMetersButton.onClick = [this]
    {
        processorRef.resetMasterMetering();
    };
    addAndMakeVisible (resetMetersButton);
    // Widen these readouts so "120.0 BPM" / "-60.0 dB" fit without truncation.
    masterBpm.setSliderStyle (juce::Slider::IncDecButtons);
    masterBpm.setIncDecButtonsMode (juce::Slider::incDecButtonsDraggable_Vertical);
    masterBpm.setTextBoxStyle (juce::Slider::TextBoxLeft, false, stemdeck::tokens::tempoReadoutWidth, stemdeck::tokens::hitMin);
    masterBpm.setTooltip ("Project tempo - type a BPM, drag vertically, use +/- or scroll");
    // The master row is 24 px tall. A 16 px below-track box left 8 px for the
    // track, so "100%" sat on top of the thumb (seen in the 1280x800 render).
    // Readout on the left instead, in the same column as the "Ceiling" label
    // on the limiter row beneath it.
    master   .setTextBoxStyle (juce::Slider::TextBoxLeft, false, 45, 20);
    // The limiter lives in a deliberately shallow safety row. A below-knob text
    // box escaped the panel at compact window sizes, so keep the control itself
    // graphical and include the exact ceiling in the adjacent loudness readout.
    limiter.setSliderStyle (juce::Slider::LinearHorizontal);
    limiter.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    limiter.setTooltip ("Limiter ceiling. Exact ceiling and gain reduction appear in the loudness readout.");
    hostSync.setButtonText ("Clock");
    setupButton (hostSync);
    hostSync.setTooltip ("Which clock drives the project grid: the host DAW's tempo when used as a plug-in, or Songboard's own project BPM. The grid stays locked either way.");
    addAndMakeVisible (hostSync);
    beatSync.setButtonText ("Project Grid");
    setupButton (beatSync);
    beatSync.setTooltip ("Project Grid (on by default): every track with SYNC armed is warped onto the project tempo and bar grid, whatever its own BPM - like a DAW. Turn off to let tracks play at their native tempo.");
    addAndMakeVisible (beatSync);
    micMonitor.setButtonText ("Mic Monitor");
    setupButton (micMonitor);
    addAndMakeVisible (micMonitor);
    liveMidiButton.setButtonText ("Live MIDI");
    setupButton (liveMidiButton);
    liveMidiButton.setTooltip ("Play a connected MIDI controller through the built-in instrument (into the mix)");
    addAndMakeVisible (liveMidiButton);
    setupSlider (micGain, false, "%");
    micGain.setDoubleClickReturnValue (true, 0.0);  // stored dB; displayed as 100%
    micGain.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 74, 16);
    setupButton (revealRecordingButton);
    revealRecordingButton.setEnabled (false);
    revealRecordingButton.onClick = [this] { revealLastRecording(); };
    addAndMakeVisible (revealRecordingButton);
    setupButton (reloadIntoDecksButton);
    reloadIntoDecksButton.setEnabled (false);
    reloadIntoDecksButton.onClick = [this] { reloadLastRecordingIntoDecks(); };
    addAndMakeVisible (reloadIntoDecksButton);
    setupButton (bounceEditsButton);
    bounceEditsButton.getProperties().set ("buttonRole", "primary");
    bounceEditsButton.setEnabled (false);
    bounceEditsButton.onClick = [this] { bounceArrangementEdits(); };
    addAndMakeVisible (bounceEditsButton);
    setupButton (snapToggleButton);
    snapToggleButton.setClickingTogglesState (true);
    snapToggleButton.onClick = [this]
    {
        const auto bpm = juce::jlimit (40.0, 240.0, (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
        static constexpr std::array<double, 6> grids { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };
        const int gridIndex = juce::jlimit (0, (int) grids.size() - 1, arrGrid.getSelectedItemIndex());
        arrangementView.setSnap (snapToggleButton.getToggleState(), grids[(size_t) gridIndex], bpm);
        arrangementView.repaint();
    };
    addAndMakeVisible (snapToggleButton);
    arrGrid.addItem ("1 Bar", 1);
    arrGrid.addItem ("1/2", 2);
    arrGrid.addItem ("1/4", 3);
    arrGrid.addItem ("1/8", 4);
    arrGrid.addItem ("1/16", 5);
    arrGrid.addItem ("1/32", 6);
    arrGrid.setSelectedId (5, juce::dontSendNotification);
    arrGrid.setTooltip ("Arrangement edit grid");
    arrGrid.onChange = [this] { snapToggleButton.onClick(); };
    addAndMakeVisible (arrGrid);
    setupButton (razorButton);
    razorButton.setClickingTogglesState (true);
    razorButton.setColour (juce::TextButton::buttonOnColourId,
                           stemdeck::tokens::c (stemdeck::tokens::meterHot).withAlpha (0.6f));
    razorButton.onClick = [this]
    {
        arrangementView.setRazorMode (razorButton.getToggleState());
    };
    addAndMakeVisible (razorButton);
    setupButton (arrAutomationButton);
    arrAutomationButton.setClickingTogglesState (true);
    arrAutomationButton.setColour (juce::TextButton::buttonOnColourId,
                                   stemdeck::tokens::c (stemdeck::tokens::effects).withAlpha (0.55f));
    arrAutomationButton.setTooltip ("Show editable volume automation on all arrangement tracks");
    arrAutomationButton.onClick = [this]
    {
        arrangementView.setAllAutomationVisible (arrAutomationButton.getToggleState());
    };
    addAndMakeVisible (arrAutomationButton);
    setupButton (arrFollowButton);
    arrFollowButton.setClickingTogglesState (true);
    arrFollowButton.setToggleState (true, juce::dontSendNotification);
    arrFollowButton.setColour (juce::TextButton::buttonOnColourId,
                               stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.45f));
    arrFollowButton.setTooltip ("Keep the arrangement playhead visible during playback");
    arrFollowButton.onClick = [this]
    {
        arrangementView.setFollowPlayback (arrFollowButton.getToggleState());
    };
    addAndMakeVisible (arrFollowButton);
    setupButton (playArrButton);
    playArrButton.getProperties().set ("buttonRole", "positive");
    playArrButton.setColour (juce::TextButton::buttonOnColourId,
                             stemdeck::tokens::c (stemdeck::tokens::signal).withAlpha (0.55f));
    playArrButton.onClick = [this] { toggleArrangementPlayback(); };
    addAndMakeVisible (playArrButton);
    setupButton (arrRecordButton);
    arrRecordButton.getProperties().set ("buttonRole", "record");
    arrRecordButton.setButtonText ("Record");
    arrRecordButton.setColour (juce::TextButton::buttonOnColourId, stemdeck::tokens::c (stemdeck::tokens::danger));
    arrRecordButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    arrRecordButton.onClick = [this]
    {
        // While a take records this stops it and keeps it (2026-12-19). It used to only
        // say "Hold STOP in the recording bar", a bar the Blocks screens do not show, so
        // the take could not be stopped from the screen at all.
        toggleRecording();
    };
    addAndMakeVisible (arrRecordButton);
    setupButton (arrAddTrackButton);
    arrAddTrackButton.getProperties().set ("buttonRole", "positive");
    arrAddTrackButton.setTooltip (
        "Add an audio, MIDI, live-input, or stem track to the arrangement");
    arrAddTrackButton.setTitle ("Add arrangement track");
    arrAddTrackButton.setDescription (
        "Creates a typed track ready for audio, MIDI, or a live input");
    arrAddTrackButton.onClick = [this] { showAddArrangementTrackMenu(); };
    addAndMakeVisible (arrAddTrackButton);
    setupButton (keepLastButton);
    const bool rolling = processorRef.isRollingCaptureEnabled();
    keepLastButton.setButtonText (rolling ? "Last 2 min" : "Last 60 s");
    keepLastButton.setTooltip (rolling ? "Put the last two minutes in Arrange, ready to edit, even if Record was off"
                                       : "Save the last 60 seconds of master audio, even when Record was not armed");
    keepLastButton.onClick = [this] { keepLastTwoMinutes(); };
    addAndMakeVisible (keepLastButton);
    setupButton (previousTakeButton);
    previousTakeButton.setTooltip ("Open the previous recorded performance take");
    previousTakeButton.onClick = [this] { selectPerformanceTake (-1); };
    addAndMakeVisible (previousTakeButton);
    setupButton (nextTakeButton);
    nextTakeButton.setTooltip ("Open the next recorded performance take");
    nextTakeButton.onClick = [this] { selectPerformanceTake (1); };
    addAndMakeVisible (nextTakeButton);
    setupButton (undoButton);
    undoButton.onClick = [this] { undoLastAction(); };
    addAndMakeVisible (undoButton);
    setupButton (redoButton);
    redoButton.onClick = [this] { redoLastAction(); };
    addAndMakeVisible (redoButton);
    setupButton (arrZoomOutButton);
    arrZoomOutButton.setTooltip ("Zoom out");
    arrZoomOutButton.onClick = [this] { arrangementView.zoomOut(); };
    addAndMakeVisible (arrZoomOutButton);
    setupButton (arrZoomInButton);
    arrZoomInButton.setTooltip ("Zoom in");
    arrZoomInButton.onClick = [this] { arrangementView.zoomIn(); };
    addAndMakeVisible (arrZoomInButton);
    setupButton (arrZoomFitButton);
    arrZoomFitButton.setTooltip ("Zoom to fit");
    arrZoomFitButton.onClick = [this] { arrangementView.zoomToFit(); };
    addAndMakeVisible (arrZoomFitButton);
    setupButton (arrLoopButton);
    arrLoopButton.setClickingTogglesState (true);
    arrLoopButton.setTooltip ("Loop PLAYBACK of the arrangement region (drag the ruler to set it) - not a loop-record mode");
    arrLoopButton.setColour (juce::TextButton::buttonOnColourId,
                             stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f));
    arrLoopButton.onClick = [this] { arrangementView.setLoopEnabled (arrLoopButton.getToggleState()); };
    addAndMakeVisible (arrLoopButton);

    setupButton (pianoRollButton);
    pianoRollButton.setClickingTogglesState (true);
    pianoRollButton.setColour (juce::TextButton::buttonOnColourId,
                               stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f));
    // REPLAY nav → the full arrangement surface: edit toolbar and capture timeline.
    // The per-clip piano roll still opens separately via onEditMidiClip.
    pianoRollButton.onClick = [this]
    {
        const bool show = pianoRollButton.getToggleState();
        if (show)
        {
            // SETS, PERFORM and REPLAY are destinations, not stackable overlays.
            // Leaving the library active here squeezed it beside the arranger and
            // produced two selected nav items plus clipped Replay controls.
            if (toggleLibraryButton.getToggleState())
            {
                toggleLibraryButton.setToggleState (false, juce::dontSendNotification);
                toggleLibrary();
            }
            if (toggleBrowserButton.getToggleState())
            {
                toggleBrowserButton.setToggleState (false, juce::dontSendNotification);
                toggleFileBrowser();
            }
            mixerButton.setToggleState (false, juce::dontSendNotification);
            fadeOverlay (mixerView, false);
            setSessionVisible (false);
        }
        // resized() routes through layoutArrangerSurface(), which shows or hides the
        // arranger's controls from this toggle — so lay out BEFORE fading in, or the
        // first frame of the fade is the previous size.
        resized();
        const bool timeline = show && ! wantsBlocksArrange();   // Blocks is the default face of Arrange
        fadeOverlay (arrangementView, timeline);
        if (timeline)
            arrangementView.toFront (true);
    };
    addAndMakeVisible (pianoRollButton);

    // Performance FX router — shares the Master Control Band with the live crossfader.
    {
        // The destination is the first decision: Master, named channel/input, or a
        // named stem. Only chains that are connected to the live engine are offered.
        //
        // (This comment used to say per-stem plugin chains "do not exist". They do:
        // HostGraph declares 16 of them — 4 decks x 4 stems, appended after master
        // so the original chain ids keep their persisted numeric values — and
        // MainPluginProcessor drives them from TrackDeckBody::onStemFx.)
        refreshFxScopes();
        fxRack.getPluginCount = [this] { return processorRef.getChainPluginCount (fxRack.currentChainIndex()); };
        fxRack.getPluginName  = [this] (int i) { return processorRef.getChainPluginName (fxRack.currentChainIndex(), i); };
        fxRack.onAdd          = [this] { addSattariFxToChain (fxRack.currentChainIndex()); };
        fxRack.onEdit         = [this] (int i) { openChainPluginEditor (fxRack.currentChainIndex(), i); };
        fxRack.onRemove       = [this] (int i)
        {
            // Close only THIS plugin's editor — removal destroys just that processor.
            if (auto* pluginProcessor = processorRef.getChainPluginProcessor (fxRack.currentChainIndex(), i))
                for (int w = pluginWindows.size(); --w >= 0;)
                    if (pluginWindows[w]->ownedProcessor() == pluginProcessor)
                        pluginWindows.remove (w);

            processorRef.removeChainPlugin (fxRack.currentChainIndex(), i);
            fxRack.repaint();
        };
        fxRack.isBypassed     = [this] (int i) { return processorRef.isChainPluginBypassed (fxRack.currentChainIndex(), i); };
        fxRack.onToggleBypass = [this] (int i)
        {
            const int c = fxRack.currentChainIndex();
            processorRef.setInsertBypassDispatched (
                c, i, ! processorRef.isChainPluginBypassed (c, i));
        };
        fxRack.onReorder      = [this] (int from, int to)
        {
            processorRef.moveChainPlugin (fxRack.currentChainIndex(), from, to);
            fxRack.repaint();
        };
        fxRack.isChainBypassed = [this]
        { return processorRef.isChainBypassed (fxRack.currentChainIndex()); };
        fxRack.onToggleChainBypass = [this]
        {
            const int chain = fxRack.currentChainIndex();
            processorRef.setChainBypassDispatched (
                chain, ! processorRef.isChainBypassed (chain));
        };
        fxRack.getChainMix = [this]
        { return processorRef.getChainMix (fxRack.currentChainIndex()); };
        fxRack.onChainMixChanged = [this] (float mix)
        { processorRef.setChainMixDispatched (fxRack.currentChainIndex(), mix); };
        fxRack.onChainChanged = [this]
        {
            // Keep the older advanced host selector aligned with the performance
            // rack. There must never be two visible notions of the FX destination.
            pluginChainSelector.setSelectedId (fxRack.currentChainIndex() + 1,
                                               juce::dontSendNotification);
            fxRack.setStatus ({});
            fxRack.repaint();
        };
        fxRack.onChooseTarget = [this] (int kind) { showFxTargetMenu (kind); };
        addAndMakeVisible (fxRack);
    }

    // Mix arrangement overlay — hidden until the ARRANGER nav is toggled. Waveforms
    // + structure come from the live deck buffers/analysis via these providers.
    addChildComponent (mixArrangeView);
    mixArrangeView.setAudioProvider ([this] (const juce::String& id, double& rate) -> const juce::AudioBuffer<float>*
    {
        const int deck = id.getIntValue();
        if (auto a = processorRef.getDeckLoadedAudio (deck)) { rate = a->sourceSampleRate; return &a->audio; }
        return nullptr;
    });
    mixArrangeView.setStructureProvider ([this] (const juce::String& id)
    {
        const int deck = id.getIntValue();
        if (auto a = processorRef.getDeckLoadedAudio (deck))
        {
            const double found = processorRef.getDeckAnalysis (deck).detectedBpm;
            const double bpm = found > 1.0 ? found : 124.0;
            return stemdeck::segmentStructure (a->audio, a->sourceSampleRate, bpm);
        }
        return std::vector<stemdeck::Section> {};
    });

    pianoRoll.onClose = [this]
    {
        pianoRoll.setVisible (false);
        pianoRollButton.setToggleState (false, juce::dontSendNotification);
    };
    pianoRoll.onNotesChanged = [this]
    {
        std::vector<ArrangementRecorderView::MidiNote> notes;
        for (const auto& n : pianoRoll.getNotes())
            notes.push_back ({ n.pitch, n.startBeats, n.lengthBeats, n.velocity, n.channel, n.releaseVelocity });
        arrangementView.setMidiClipNotes (pianoRollLane, pianoRollClip, std::move (notes));
    };
    pianoRoll.setBars (8);
    addChildComponent (pianoRoll);   // hidden until toggled

    arrangementView.onEditMidiClip = [this] (int lane, int clip) { openPianoRollForClip (lane, clip); };

    // ── Mixer overlay (deck channel strips: volume + mute/solo) ──
    setupButton (mixerButton);
    mixerButton.setClickingTogglesState (true);
    mixerButton.setColour (juce::TextButton::buttonOnColourId,
                           stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f));
    mixerButton.onClick = [this]
    {
        const bool on = mixerButton.getToggleState();
        if (on) { pianoRollButton.setToggleState (false, juce::dontSendNotification); fadeOverlay (pianoRoll, false); fadeOverlay (arrangementView, false); setSessionVisible (false); resized(); }
        fadeOverlay (mixerView, on);
        if (on) mixerView.toFront (true);
    };
    addAndMakeVisible (mixerButton);

    // ── Three-destination journey: SETS / PERFORM / REPLAY ──────────────────
    // Icon + label are painted in paint(); buttons are naked click targets that
    // only show a subtle highlight when active.
    for (juce::Button* b : { (juce::Button*) &toggleLibraryButton,
                             (juce::Button*) &navDecksButton,
                             (juce::Button*) &pianoRollButton,
                             (juce::Button*) &sessionButton })
    {
        b->setButtonText ({});
        b->getProperties().set ("navNaked", true);
    }
    toggleLibraryButton.setTitle ("Library");
    toggleLibraryButton.setDescription ("Find music and prepare a live set");
    navDecksButton.setTitle ("Perform");
    navDecksButton.setDescription ("Play, mix, loop, add effects, and capture the set");
    sessionButton.setTitle ("Session");
    sessionButton.setDescription ("Launch sections of your tracks on the bar, scene by scene");
    pianoRollButton.setTitle ("Arrange");
    pianoRollButton.setDescription ("Replay, refine, and export the captured performance");
    mixerButton.setButtonText ("Mixer");
    mixerButton.setTitle ("Mixer");
    mixerButton.setDescription ("Open detailed channel routing and metering");
    mixerButton.getProperties().set ("navNaked", false);
    setupButton (navDecksButton);
    navDecksButton.setColour (juce::TextButton::buttonOnColourId,
                              stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f));
    navDecksButton.onClick = [this]
    {
        // Already on Perform: the tab is also the way back to all channels.
        if (isPerformSurfaceActive()) showChannelBoard();
        else                          goToPerform();
    };
    addAndMakeVisible (navDecksButton);
    wireChannelBoard();
    wireBlocksArrange();


    setupButton (sessionButton);
    sessionButton.setColour (juce::TextButton::buttonOnColourId,
                             stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f));
    sessionButton.onClick = [this] { selectPrimarySurface (PrimarySurface::session); };
    addAndMakeVisible (sessionButton);
    wireSessionView();

    // Global Key Lock: engages pitch-preserve on all four decks at once.
    setupButton (keyLockAllButton);
    keyLockAllButton.setClickingTogglesState (true);
    keyLockAllButton.setColour (juce::TextButton::buttonOnColourId,
                                stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f));
    keyLockAllButton.onClick = [this]
    {
        const float v = keyLockAllButton.getToggleState() ? 1.0f : 0.0f;
        for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
            if (auto* keyLockParameter = processorRef.parameters().getParameter (deckPrefix (i) + "KeyLock"))
            {
                keyLockParameter->beginChangeGesture();
                keyLockParameter->setValueNotifyingHost (v);
                keyLockParameter->endChangeGesture();
            }
    };
    addAndMakeVisible (keyLockAllButton);

    // Smart mastering assistant controls (toolbar): toggle + target mode.
    setupButton (aiMasterButton);
    aiMasterButton.setClickingTogglesState (true);
    aiMasterButton.setColour (juce::TextButton::buttonOnColourId,
                              stemdeck::tokens::c (stemdeck::tokens::effects).withAlpha (0.55f));
    // AI-honesty (UI prompt Part 4 / band 3.1): name the outcome, not the technology.
    // The label reflects the target picked in the adjacent selector (updated in the timer).
    aiMasterButton.setButtonText ("Master -14");
    aiMasterButton.setTooltip ("Auto-master the mix to the selected loudness target (EQ balance + bus dynamics + limiting to the target LUFS)");
    addAndMakeVisible (aiMasterButton);
    aiMasterAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (
        processorRef.parameters(), "smartMasterOn", aiMasterButton);

    aiMasterMode.addItem ("Streaming -14", 1);
    aiMasterMode.addItem ("Club -9", 2);
    aiMasterMode.addItem ("Warm -16", 3);
    addAndMakeVisible (aiMasterMode);
    aiMasterModeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (
        processorRef.parameters(), "smartMasterMode", aiMasterMode);

    // AI-master depth (was hardwired at 0.8). Compact rotary — space in the master
    // panel is tight, so no textbox; the % shows on drag + in the tooltip.
    aiMasterAmount.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    aiMasterAmount.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    aiMasterAmount.setPopupDisplayEnabled (true, true, this);
    aiMasterAmount.textFromValueFunction = [] (double v) { return juce::String (juce::roundToInt (v * 100.0)) + "%"; };
    aiMasterAmount.valueFromTextFunction = [] (const juce::String& t) { return t.getDoubleValue() / 100.0; };
    aiMasterAmount.setTooltip ("Auto-master depth: how strongly it pushes toward the target (0 = off, 100% = full).");
    aiMasterAmount.setColour (juce::Slider::rotarySliderFillColourId,
                              stemdeck::tokens::c (stemdeck::tokens::effects).withAlpha (0.7f));
    addAndMakeVisible (aiMasterAmount);
    aiMasterAmountAttachment = std::make_unique<SliderAttachment> (
        processorRef.parameters(), "smartMasterAmount", aiMasterAmount);

    // ── Rekordbox XML interop: export library + cues / import cue points ────
    importedCues = RekordboxIO::loadCueStore();
    setupButton (rbxExportButton);
    rbxExportButton.setTooltip ("Export the analyzed library + hot cues as rekordbox.xml");
    rbxExportButton.onClick = [this]
    {
        rbxChooser = std::make_unique<juce::FileChooser> ("Export rekordbox XML",
            juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("rekordbox.xml"), "*.xml");
        rbxChooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
            [safe = juce::Component::SafePointer<MainPluginEditor> (this)]
            (const juce::FileChooser& fc)
            {
                if (safe == nullptr) return;
                const auto dest = fc.getResult();
                if (dest == juce::File() || safe->libraryView == nullptr)
                    return;
                const auto entries = safe->libraryView->getAnalyzedEntries();
                const bool ok = RekordboxIO::exportXml (dest, entries,
                    [safe] (const juce::String& path, std::vector<RekordboxIO::Cue>& cues)
                    {
                        if (safe == nullptr) return;
                        for (int d = 0; d < MainPluginProcessor::numDecks; ++d)   // loaded decks: live cues
                            if (safe->processorRef.getDeckPath (d) == path)
                                for (int c = 0; c < MainPluginProcessor::numHotCues; ++c)
                                    if (const double s = safe->processorRef.getHotCue (d, c); s >= 0.0)
                                        cues.push_back ({ c, s });
                        if (cues.empty())                                          // else: previously imported
                            if (const auto found = safe->importedCues.find (path);
                                found != safe->importedCues.end())
                                cues = found->second;
                    });
                if (safe != nullptr)
                    safe->recordStatus.setText (
                        ok ? "Exported " + juce::String ((int) entries.size())
                                 + " tracks to " + dest.getFileName()
                           : "Rekordbox export failed",
                        juce::dontSendNotification);
            });
    };
    addAndMakeVisible (rbxExportButton);

    setupButton (rbxImportButton);
    rbxImportButton.setTooltip ("Bring in crates and hot cues from rekordbox (.xml), Traktor (.nml) or Serato (the _Serato_ folder)");
    rbxImportButton.onClick = [this]
    {
        rbxChooser = std::make_unique<juce::FileChooser> ("Choose a rekordbox .xml, a Traktor .nml or a _Serato_ folder",
            juce::File::getSpecialLocation (juce::File::userMusicDirectory), "*.xml;*.nml");
        rbxChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                                   | juce::FileBrowserComponent::canSelectDirectories,
            [safe = juce::Component::SafePointer<MainPluginEditor> (this)]
            (const juce::FileChooser& fc)
            {
                if (safe != nullptr && fc.getResult() != juce::File())
                    safe->importDjLibrary (fc.getResult());
            });
    };
    addAndMakeVisible (rbxImportButton);

    // Live lane mix: mute/solo/gain changes are applied to the running engine
    // immediately (audio lanes + MIDI synth lanes), not just at the next
    // schedule rebuild.
    arrangementView.onLaneMixChanged = [this]
    {
        for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
        {
            const float gain = arrangementView.laneAudible (lane) ? arrangementView.laneGainLinear (lane) : 0.0f;
            processorRef.setArrangementLaneGain (lane, gain);
            processorRef.setMidiLaneGain (lane, gain);
        }
    };
    wireMixer();
    addChildComponent (mixerView);   // hidden until toggled
    mixerView.setComponentID ("mixer-workspace");

    setupButton (saveProjButton);
    saveProjButton.setTooltip ("Save the arrangement + piano-roll to a .stemdeck project");
    saveProjButton.onClick = [this] { saveProject(); };
    addAndMakeVisible (saveProjButton);
    setupButton (openProjButton);
    openProjButton.setTooltip ("Open a .stemdeck project");
    openProjButton.onClick = [this] { loadProject(); };
    addAndMakeVisible (openProjButton);

    setupButton (metronomeButton);
    metronomeButton.setClickingTogglesState (true);
    metronomeButton.setTooltip ("Metronome click during arrangement playback");
    metronomeButton.setColour (juce::TextButton::buttonOnColourId,
                               stemdeck::tokens::c (stemdeck::tokens::signal).withAlpha (0.55f));
    metronomeButton.onClick = [this] { processorRef.setMetronomeEnabled (metronomeButton.getToggleState()); };
    addAndMakeVisible (metronomeButton);

    setupButton (talkoverButton);
    talkoverButton.setClickingTogglesState (true);
    talkoverButton.setTooltip ("Talkover ducking: turns the music down while the mic is in use");
    talkoverButton.setColour (juce::TextButton::buttonOnColourId, stemdeck::tokens::c (stemdeck::tokens::danger).withAlpha (0.65f));
    talkoverButton.onClick = [this] { processorRef.setTalkoverEnabled (talkoverButton.getToggleState()); };
    addAndMakeVisible (talkoverButton);

    setupButton (overlapModeButton);
    overlapModeButton.setTooltip ("Clip overlap mode: Keep / Push / Replace");
    overlapModeButton.onClick = [this]
    {
        // Cycle Keep → Push → Replace → Keep
        const auto mode = arrangementView.getOverlapMode();
        if (mode == ArrangementRecorderView::OverlapMode::Keep)
        {
            arrangementView.setOverlapMode (ArrangementRecorderView::OverlapMode::Push);
            overlapModeButton.setButtonText ("Push");
        }
        else if (mode == ArrangementRecorderView::OverlapMode::Push)
        {
            arrangementView.setOverlapMode (ArrangementRecorderView::OverlapMode::Replace);
            overlapModeButton.setButtonText ("Repl");
        }
        else
        {
            arrangementView.setOverlapMode (ArrangementRecorderView::OverlapMode::Keep);
            overlapModeButton.setButtonText ("Keep");
        }
    };
    addAndMakeVisible (overlapModeButton);

    // Launch-all: queue clip[0] of every occupied deck lane at next beat
    setupButton (launchAllButton);
    launchAllButton.getProperties().set ("buttonRole", "positive");
    launchAllButton.setTooltip ("Queue every channel lane to launch at the next beat");
    launchAllButton.setColour (juce::TextButton::buttonColourId, stemdeck::tokens::c (stemdeck::tokens::signal).withAlpha (0.28f));
    launchAllButton.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.92f));
    launchAllButton.onClick = [this] { arrangementView.triggerAllSlots(); };
    addAndMakeVisible (launchAllButton);

    // Wire follow-action popup request from ArrangementRecorderView
    wireHistory();
    arrangementView.onFollowActionRequest = [this] (int lane, int clip) { showFollowActionMenu (lane, clip); };
    arrangementView.onRouteRequest = [this] (int lane)
    {
        showArrangementRouteMenu (lane);
    };
    arrangementView.onTrackStateChanged = [this] (int lane)
    {
        const auto& track = arrangementView.getTrackState (lane);
        if (track.type != ArrangementRecorderView::TrackType::LiveInput
            || ! track.inputRoute.startsWith ("Channel "))
            return;
        const int channel = track.inputRoute.fromFirstOccurrenceOf (
            "Channel ", false, false).getIntValue() - 1;
        if (juce::isPositiveAndBelow (channel, processorRef.getNumChannels())
            && processorRef.getChannelType (channel) == ChannelType::input)
            processorRef.setInputMonitorDispatched (channel, track.monitoring);
    };
    arrangementView.onGetCompTakeNames = [this]
    {
        syncCurrentTakeToHistory();
        juce::StringArray names;
        for (int take = 0; take < (int) performanceTakeHistory.size(); ++take)
            names.add ("Take " + juce::String (take + 1)
                       + (take == selectedPerformanceTake ? " (current)" : ""));
        return names;
    };
    arrangementView.onCompFromTakeRequest = [this] (int lane, int clip, int take)
    {
        syncCurrentTakeToHistory();
        if (! juce::isPositiveAndBelow (take,
                                        (int) performanceTakeHistory.size()))
            return false;
        const bool ok = arrangementView.compClipFromTakeState (
            lane, clip, take, performanceTakeHistory[(size_t) take]);
        recordStatus.setText (ok
            ? "Comped selected region from Take " + juce::String (take + 1)
            : "That take does not contain audio across the whole selected region",
            juce::dontSendNotification);
        return ok;
    };

    arrangementView.onSeek = [this] (double s)
    {
        arrangementCursorSeconds = s;
        if (processorRef.isArrangementPlaying())
            processorRef.setArrangementPositionSeconds (s);
    };
    arrangementView.onLoopChanged = [this] (double s, double e, bool on)
    {
        arrangementLoopStart = s; arrangementLoopEnd = e; arrangementLoopEnabled = on;
        arrLoopButton.setToggleState (on, juce::dontSendNotification);
        processorRef.setArrangementLoop (s, e, on);
    };
    arrangementView.onStopDeckRequest = [this] (int lane)
    {
        if (lane >= 0 && lane < MainPluginProcessor::numDecks)
            if (auto* playParameter = processorRef.parameters().getParameter (deckPrefix (lane) + "Play"))
                playParameter->setValueNotifyingHost (0.0f);
    };
    arrangementView.onClearDeckRequest = [this] (int lane)
    {
        if (lane >= 0 && lane < MainPluginProcessor::numDecks)
            requestDeckClear (lane);
    };
    recordStatus.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    recordStatus.setFont (juce::FontOptions (11.5f, juce::Font::bold));
    recordStatus.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (recordStatus);
    recordingHealthBar.onRecordRequested = [this] (int countInBars)
    {
        requestRecording (countInBars);
    };
    recordingHealthBar.onStopConfirmed = [this]
    {
        if (processorRef.isMasterRecording())
            toggleRecording();
    };
    recordingHealthBar.onUndo = [this]
    {
        undoLastAction();
    };
    recordingHealthBar.onClearClip = [this]
    {
        processorRef.resetLiveLoudness();
        recordStatus.setText ("Clip hold cleared", juce::dontSendNotification);
    };
    addAndMakeVisible (recordingHealthBar);
    arrangementView.initialise (thumbnailFormatManager, thumbnailCache);
    arrangementView.setIdle ("Hit Record to capture your set across every channel lane.");
    addAndMakeVisible (arrangementView);
    arrangementView.setComponentID ("arrange-workspace");

    crossfaderAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), "crossfader", crossfader);
    transitionFromAttachment = std::make_unique<ComboBoxAttachment> (processorRef.parameters(), "transitionFrom", transitionFrom);
    transitionToAttachment = std::make_unique<ComboBoxAttachment> (processorRef.parameters(), "transitionTo", transitionTo);
    crossfaderCurveAttachment = std::make_unique<ComboBoxAttachment> (processorRef.parameters(), "transitionCurve", crossfaderCurve);
    crossfaderReverseAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), "crossfaderReverse", crossfaderReverse);
    masterBpmAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), "masterBpm", masterBpm);
    // Two decimals: a song's own tempo (127.99) is shown as it is, not as 128.0.
    masterBpm.textFromValueFunction = [] (double v) { return juce::String (v, 2); };
    masterBpm.updateText();
    masterAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), "master", master);
    masterFilterAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), "masterFxX", masterFilter);
    limiterAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), "limiterCeiling", limiter);
    hostSyncAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), "hostSync", hostSync);
    beatSyncAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), "beatSync", beatSync);
    micMonitorAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), "micMonitor", micMonitor);
    liveMidiAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), "liveInstrument", liveMidiButton);
    micGainAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), "micGain", micGain);

    for (int i = 0; i < PadBank::numPads; ++i)
    {
        auto& pad = pads[(size_t) i];
        pad.trigger.setButtonText ({});   // blank interior (mockup pads are unlabeled)
        setupButton (pad.trigger);
        // djay-Pro pads: spectrum colour per pad, drawn as a dark cell with a
        // glowing coloured border (LookAndFeel reads the "padColour" property;
        // the editor paints a soft halo behind each pad).
        {
            const auto pc = juce::Colour (padSpectrum ((int) i));
            pad.trigger.getProperties().set ("padColour", (int) pc.getARGB());
            pad.trigger.setColour (juce::TextButton::textColourOffId, pc.darker (0.6f));
        }
        setupButton (pad.load);
        setupSlider (pad.gain, false, "%");
        pad.gain.setDoubleClickReturnValue (true, 0.0);
        pad.trigger.onClick = [this, i]
        {
            processorRef.triggerPad (i);
            padFlashMs[(size_t) i] = juce::Time::getMillisecondCounterHiRes();
        };
        pad.load.onClick = [this, i] { openPadChooser (i); };
        pad.gainAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), "pad" + juce::String (i + 1) + "Gain", pad.gain);
        addAndMakeVisible (pad.trigger);
        addAndMakeVisible (pad.load);
        addAndMakeVisible (pad.gain);
    }

    setupMidiContextTargets();

    // Resolve accessible names after every control has received its final text and
    // tooltip. This covers icon buttons and dynamically-labelled controls that were
    // configured before their visible caption was assigned.
    std::function<void (juce::Component&)> labelAccessibleControls;
    labelAccessibleControls = [&labelAccessibleControls] (juce::Component& parent)
    {
        for (int i = 0; i < parent.getNumChildComponents(); ++i)
        {
            auto& child = *parent.getChildComponent (i);
            if (child.getTitle().isEmpty())
            {
                juce::String childTitle = child.getName();
                if (auto* button = dynamic_cast<juce::Button*> (&child))
                    if (childTitle.isEmpty()) childTitle = button->getButtonText();
                if (auto* combo = dynamic_cast<juce::ComboBox*> (&child))
                    if (childTitle.isEmpty()) childTitle = combo->getTextWhenNothingSelected();
                if (auto* tooltip = dynamic_cast<juce::TooltipClient*> (&child))
                {
                    const auto hint = tooltip->getTooltip().trim();
                    if (childTitle.isEmpty()) childTitle = hint;
                    if (child.getDescription().isEmpty() && hint.isNotEmpty())
                        child.setDescription (hint);
                }
                if (childTitle.isNotEmpty()) child.setTitle (childTitle);
            }
            labelAccessibleControls (child);
        }
    };
    labelAccessibleControls (*this);

    startTimerHz (10);   // responsive meters/playheads without repainting the full UI at video cadence

    juce::MessageManager::callAsync ([safeThis = juce::Component::SafePointer<MainPluginEditor> (this)]
    {
        if (safeThis != nullptr)
        {
            // Headless render/test editors have a parent but are not on-screen.
            // JUCE correctly asserts if they attempt to take desktop focus.
            if (safeThis->isShowing())
                safeThis->grabKeyboardFocus();
            safeThis->offerRecoveryAutosave();
            // The timer opens onboarding only after recovery has been accepted or
            // dismissed. Launching two callouts together made first-run recovery
            // confusing and could leave one popup stranded behind the other.
            safeThis->onboardingPending = juce::JUCEApplicationBase::isStandaloneApp();
        }
    });
}

bool MainPluginEditor::keyPressed (const juce::KeyPress& key)
{
    const bool onPerformSurface = ! pianoRollButton.getToggleState()
                               && ! libraryVisible && ! browserVisible;
    const auto scope = pianoRollButton.getToggleState()
                         ? stemdeck::KeyboardShortcutManager::Scope::replay
                         : (onPerformSurface
                              ? stemdeck::KeyboardShortcutManager::Scope::perform
                              : stemdeck::KeyboardShortcutManager::Scope::global);
    if (const int commandId = keyboardShortcuts.commandFor (key, scope); commandId > 0)
    {
        performCommand (commandId);
        return true;
    }

    // Escape and Delete remain standard navigation/editing keys rather than
    // actions that can be remapped away from a recoverable interface state.
    if (pianoRollButton.getToggleState()
        && key.getKeyCode() == juce::KeyPress::escapeKey
        && arrangementView.isRazorMode())
    {
        arrangementView.setRazorMode (false);
        razorButton.setToggleState (false, juce::dontSendNotification);
        return true;
    }
    if (onPerformSurface && key.getKeyCode() == juce::KeyPress::escapeKey && (masterFocused || advancedVisible))
    {
        (advancedVisible ? advancedVisible : masterFocused) = false;      // one step back at a time
        advancedToggle.setToggleState (advancedVisible, juce::dontSendNotification);
        resized();
        repaint();
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::deleteKey || key.getKeyCode() == juce::KeyPress::backspaceKey)
    {
        if (arrangementView.getSelectedLane() >= 0)
        {
            // Shift+Delete resets the whole lane; plain Delete removes the
            // selected clip (a no-op on the last remaining clip in a lane).
            if (key.getModifiers().isShiftDown())
                arrangementView.resetSelectedClipEdits();
            else
                arrangementView.deleteSelectedClip();
            return true;
        }
    }

    return false;
}

void MainPluginEditor::setupButton (juce::Button& button)
{
    namespace T = stemdeck::tokens;
    button.setWantsKeyboardFocus (true);
    button.setColour (juce::TextButton::buttonColourId,    T::c (T::bgControl));
    button.setColour (juce::TextButton::buttonOnColourId,  T::c (T::selected));
    button.setColour (juce::TextButton::textColourOffId,   T::c (T::fgSecondary));
    button.setColour (juce::TextButton::textColourOnId,    T::c (T::fgPrimary));
    button.setColour (juce::ToggleButton::textColourId,    T::c (T::fgPrimary));
    button.setColour (juce::ToggleButton::tickColourId,    T::c (T::selected));
    button.setColour (juce::ToggleButton::tickDisabledColourId, T::c (T::borderSubtle));
}

void MainPluginEditor::setupSlider (juce::Slider& slider, bool rotary, const juce::String& suffix)
{
    using namespace stemdeck::palette;
    slider.setWantsKeyboardFocus (true);
    slider.setSliderStyle (rotary ? juce::Slider::RotaryHorizontalVerticalDrag : juce::Slider::LinearHorizontal);
    slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 58, 16);
    slider.setNumDecimalPlacesToDisplay (1);   // clean, untruncated readouts
    slider.setTextValueSuffix (suffix);
    slider.setColour (juce::Slider::rotarySliderFillColourId,    juce::Colour (kAccent));
    slider.setColour (juce::Slider::rotarySliderOutlineColourId, juce::Colour (kHairline));
    slider.setColour (juce::Slider::trackColourId,               juce::Colour (kAccent));
    slider.setColour (juce::Slider::backgroundColourId,          juce::Colour (kPanelDeep));
    slider.setColour (juce::Slider::thumbColourId,               juce::Colour (kTextPrimary));
    slider.setColour (juce::Slider::textBoxTextColourId,         juce::Colour (kTextPrimary));
    slider.setColour (juce::Slider::textBoxOutlineColourId,      juce::Colours::transparentBlack);
    addAndMakeVisible (slider);
}

// Create/refresh a compact strip for every NON-TrackDeck channel and hide the rest.
// Deck channels keep their full stem panel; inputs/instruments get a per-type strip.
// Channel type picker (spec §6: "+" opens a type picker). Only the implemented
// body types are offered; the rest are later build-order steps.
bool MainPluginEditor::isDeckPresented (int deckIndex) const
{
    return juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)
        && (deckHasContent (deckIndex) || revealedEmptyDecks[(size_t) deckIndex]);
}

int MainPluginEditor::firstHiddenEmptyDeck() const
{
    std::array<bool, MainPluginProcessor::numDecks> exists {};
    for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
        if (processorRef.getChannelType (channel) == ChannelType::trackDeck)
            if (const int slot = processorRef.getChannelSlot (channel);
                juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks))
                exists[(size_t) slot] = true;

    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
    {
        if (exists[(size_t) deck] && ! deckHasContent (deck)
            && ! revealedEmptyDecks[(size_t) deck])
            return deck;
    }
    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
        if (! exists[(size_t) deck])
            return deck;
    return -1;
}

void MainPluginEditor::parameterChanged (const juce::String& parameterID, float newValue)
{
    if (stemLinkMirroring) return;
    if (! stemLinkToggle.getToggleState()) return;
    const int srcDeck = parseDeckIndexFromParamID (parameterID);
    const int laneIdx = parseStemLaneFromParamID (parameterID);
    if (srcDeck < 0 || laneIdx < 0) return;
    const juce::ScopedValueSetter<bool> guard (stemLinkMirroring, true);
    auto& params = processorRef.parameters();
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        if (d == srcDeck) continue;
        const auto id = deckPrefix (d) + "Stem" + DeckPlayer::stemLaneId (laneIdx) + "Gain";
        if (auto* p = params.getParameter (id))
        {
            const auto range = params.getParameterRange (id);
            p->setValueNotifyingHost (range.convertTo0to1 (newValue));
        }
    }
}

void MainPluginEditor::syncAllDecksTo (int sourceDeckIndex)
{
    const bool ok = processorRef.matchDecksToLeader (sourceDeckIndex);
    recordStatus.setText (ok ? "Beat alignment requested; source grids and sync modes preserved"
                            : "Load a track in the tempo leader first", juce::dontSendNotification);
}

void MainPluginEditor::showSyncAllDecksMenu()
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Snap all other channels to:");
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        const auto path = processorRef.getDeckPath (i);
        const auto label = "Channel " + juce::String::charToString ((juce_wchar) ('A' + i))
                         + (path.isNotEmpty() ? juce::String (" (") + juce::File (path).getFileName() + ")"
                                              : juce::String ("  (empty)"));
        menu.addItem (i + 1, label, path.isNotEmpty());
    }
    const juce::Component::SafePointer<MainPluginEditor> safeThis (this);
    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&syncAllDecksButton),
        [safeThis] (int choice)
        {
            if (safeThis != nullptr && choice > 0)
                safeThis->syncAllDecksTo (choice - 1);
        });
}

void MainPluginEditor::showMasterDeckMenu()
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Tempo and key sync leader");
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        const auto path = processorRef.getDeckPath (i);
        const auto letter = juce::String::charToString ((juce_wchar) ('A' + i));
        const auto label = "Channel " + letter
                         + (path.isNotEmpty() ? "  /  " + juce::File (path).getFileName()
                                              : "  /  empty");
        menu.addItem (i + 1, label, path.isNotEmpty() || i == masterDeckIndex,
                      i == masterDeckIndex);
    }
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&masterDeckButton),
        [safe] (int choice)
        {
            if (safe != nullptr && choice > 0)
                safe->setMasterDeck (choice - 1);
        });
}

void MainPluginEditor::loadLastArrangementIntoView (juce::String statusLine)
{
    if (! restoringHistory) { landTake ([&] { loadLastArrangementIntoView (statusLine); }); return; }
    const auto masterRec = processorRef.getMasterRecordingTarget();
    const auto canonicalArrangement = processorRef.getLastArrangementFile();
    std::array<juce::File, MainPluginProcessor::numDecks> decks;
    bool anyDeck = false;
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        decks[(size_t) i] = processorRef.getLastDeckRecordingFile (i);
        if (decks[(size_t) i].existsAsFile() && decks[(size_t) i].getSize() > 1024)
            anyDeck = true;
    }

    if (masterRec.existsAsFile() || anyDeck)
    {
        const bool loadedCanonical =
            arrangementView.setArrangementFromCapture (
                canonicalArrangement, statusLine);
        if (! loadedCanonical)
            arrangementView.setArrangement (
                masterRec, decks, std::move (statusLine));
        appendCurrentTakeToHistory();
        revealRecordingButton.setEnabled (true);
        reloadIntoDecksButton.setEnabled (anyDeck);
        bounceEditsButton.setEnabled (anyDeck);

        // Canonical arrangement loading already imports all automation lanes and
        // promotes the captured channel fader into editable automation. The legacy
        // event-log parser is retained only for older takes.
        if (loadedCanonical)
            return;

        const auto eventLog = processorRef.getLastPerformanceEventLogFile();
        if (eventLog.existsAsFile())
        {
            std::array<ArrangementRecorderView::DeckAutomation, MainPluginProcessor::numDecks> automation;
            const auto json = juce::JSON::parse (eventLog);
            if (const auto* events = json.getProperty ("events", {}).getArray())
            {
                struct CurveSpec { const char* param; const char* label; juce::Colour colour; float lo, hi; };
                const std::array<CurveSpec, 3> specs {
                    CurveSpec { "volume", "VOL",    stemdeck::tokens::c (stemdeck::tokens::autoVolume), -60.0f,  stemdeck::gainscale::kMaxDb },
                    CurveSpec { "pitch",  "PITCH",  stemdeck::tokens::c (stemdeck::tokens::autoPitch), -12.0f, 12.0f },
                    CurveSpec { "filter", "FILTER", stemdeck::tokens::c (stemdeck::tokens::autoFilter),  -1.0f,  1.0f }
                };

                for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
                {
                    const auto deckName = "Deck " + juce::String::charToString ((juce_wchar) ('A' + d));
                    std::array<ArrangementRecorderView::AutomationCurve, 3> curves;
                    for (size_t k = 0; k < specs.size(); ++k)
                    {
                        curves[k].label = specs[k].label;
                        curves[k].colour = specs[k].colour;
                        curves[k].minValue = specs[k].lo;
                        curves[k].maxValue = specs[k].hi;
                    }
                    for (const auto& v : *events)
                    {
                        if (v["deck"].toString() != deckName) continue;
                        const auto parameter = v["parameter"].toString();
                        const auto t = (double) v["timeSeconds"];
                        for (size_t k = 0; k < specs.size(); ++k)
                        {
                            if (parameter == specs[k].param)
                            {
                                const auto value = (float) v["value"].toString().getDoubleValue();
                                curves[k].points.emplace_back (t, value);
                                break;
                            }
                        }
                    }
                    for (auto& c : curves)
                        if (! c.points.empty())
                            automation[(size_t) d].push_back (std::move (c));
                }
            }
            arrangementView.setDeckAutomation (std::move (automation));
        }
    }
    else
    {
        arrangementView.setIdle (u8 ("Recording produced no files \xe2\x80\x94 check the destination folder."));
    }
}

void MainPluginEditor::mouseDoubleClick (const juce::MouseEvent& e)
{
    // Double-clicking the "StemDeck PRO" title reveals/hides the advanced toolbar.
    if (e.eventComponent == &title)
    {
        advancedVisible = ! advancedVisible;
        advancedToggle.setToggleState (advancedVisible, juce::dontSendNotification);
        resized();
        repaint();
        return;
    }

    // Double-clicking a deck's BPM chip opens the unified tempo panel (§5).
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
        if (deckBpmChipBounds[(size_t) i].contains (e.getPosition()))
        {
            showTempoPanel (i);
            return;
        }
}

void MainPluginEditor::applyPerStemKeyLock (int deckIndex, int semitones)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)) return;
    const float st = (float) juce::jlimit (-12, 12, semitones);
    // Tonal stems get the shift; drums stay at 0 (no pitch). Also clear the whole-deck
    // KeyTarget so the two key-lock modes don't stack.
    auto setStemPitch = [&] (int lane, float semis)
    {
        if (auto* p = processorRef.parameters().getParameter (deckPrefix (deckIndex) + "Stem" + DeckPlayer::stemLaneId (lane) + "Pitch"))
            p->setValueNotifyingHost (p->convertTo0to1 (semis));
    };
    setStemPitch (DeckPlayer::drumsStem,  0.0f);   // drums untouched
    setStemPitch (DeckPlayer::bassStem,   st);
    setStemPitch (DeckPlayer::musicStem,  st);
    setStemPitch (DeckPlayer::vocalsStem, st);
    if (auto* kt = processorRef.parameters().getParameter (deckPrefix (deckIndex) + "KeyTarget"))
        kt->setValueNotifyingHost (kt->convertTo0to1 (0.0f));   // whole-track lock off
}

int MainPluginEditor::deckTempoInterpretation (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)) return 0;
    if (auto* v = processorRef.parameters().getRawParameterValue (deckPrefix (deckIndex) + "TempoInterpretation"))
        return juce::jlimit (0, 4, (int) std::round (v->load()));
    return 0;
}

double MainPluginEditor::deckTempoFactor (int deckIndex) const
{
    return BeatSyncEngine::interpretationFactor (
        BeatSyncEngine::tempoInterpretationFromChoice (deckTempoInterpretation (deckIndex)));
}

void MainPluginEditor::setDeckTempoInterpretation (int deckIndex, int choice)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)) return;
    // An ordinary APVTS write: TempoInterpretation is in the APVTS <-> event
    // table (ParamId::tempoInterp), so the correction is captured and replayed
    // like any other deck control.
    if (auto* p = processorRef.parameters().getParameter (deckPrefix (deckIndex) + "TempoInterpretation"))
        p->setValueNotifyingHost (p->convertTo0to1 ((float) juce::jlimit (0, 4, choice)));
    repaint();
}

stemdeck::TempoPanelModel MainPluginEditor::makeTempoPanelModel (int deckIndex) const
{
    const int deck = deckIndex;
    const auto ana = processorRef.getDeckActiveAnalysis (deck);
    const double rawBpm = (double) deckControls[(size_t) deck].bpm.getValue();
    const double detected = ana.detectedBpm > 0.0f ? (double) ana.detectedBpm : rawBpm;
    const int interpretation = deckTempoInterpretation (deck);
    const double factor = deckTempoFactor (deck);

    stemdeck::TempoPanelModel m;
    m.trackBpm  = rawBpm * factor;            // what the grid now treats as the track's tempo
    m.nativeBpm = m.trackBpm;
    m.liveBpm   = rawBpm * factor;
    m.interpretation = interpretation;
    m.showCorrectionTools = true;
    m.confidence = -1.0f;                     // unknown: the analysis emits no BPM confidence

    if (interpretation != 0)
    {
        // The user has answered; the engines' dispute no longer applies.
        m.source = "corrected " + BeatSyncEngine::tempoInterpretationChoices()[interpretation]
                 + " from " + juce::String (detected, 1);
    }
    else
    {
        m.source = ana.tempoCheck == TrackAnalysis::TempoCheck::agreed   ? "detected - both engines agree"
                 : ana.tempoCheck == TrackAnalysis::TempoCheck::disputed ? "detected - engines disagree"
                                                                          : "detected";
        if (ana.tempoDisputed() && ana.alternateBpm > 1.0f && detected > 1.0)
        {
            m.alternateBpm = (double) ana.alternateBpm;
            // Offer the other answer as a one-click fix only when it is a simple
            // ratio of this grid, within the same 4% the cross-check uses.
            const double ratio = m.alternateBpm / detected;
            for (int choice = 1; choice <= 4; ++choice)
            {
                const double f = BeatSyncEngine::interpretationFactor (
                    BeatSyncEngine::tempoInterpretationFromChoice (choice));
                if (std::abs (ratio - f) <= TrackAnalysis::kTempoAgreementTolerance * f)
                    m.alternateChoice = choice;
            }
            // Except DSP's signature misread. On 657 GiantSteps tracks
            // (2026-12-08), DSP read exactly 2/3 of the neural tempo in 70
            // disputes (7 after the 3:2 guard was retuned) and was right in
            // none of them, before or after (neural: 61 and 6). One
            // click toward that answer would be a wrong suggestion every time,
            // so the line stays informational there.
            const bool otherIsDsp = ana.beatSource == TrackAnalysis::Source::neural;
            if (otherIsDsp && m.alternateChoice == 4)   // x2/3
                m.alternateChoice = 0;
        }
    }
    m.dynamic = ana.tempoCurve.size() > 2;    // has a real drift curve => dynamic material

    // Detected drift curve -> normalised (beat 0..1, bpm).
    const double totalSamp = ana.durationSeconds * ana.sampleRate;
    if (totalSamp > 0.0)
        for (const auto& pt : ana.tempoCurve)
            m.map.push_back ({ (float) juce::jlimit (0.0, 1.0, pt.first / totalSamp), (double) pt.second * factor });

    // Retroactive lane is the editor-held MASTER lane (normalised); empty until drawn.
    m.lane = masterTempoLaneNorm;
    const double total = processorRef.getDeckTotalSeconds (deck);
    m.playheadNorm = total > 0.0 ? (float) (processorRef.getDeckPlayheadSeconds (deck) / total) : 0.0f;
    return m;
}

void MainPluginEditor::showTempoPanel (int deckIndex)
{
    const int deck = juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks) ? deckIndex : focusedDeck;

    auto panel = std::make_unique<stemdeck::TempoPanel>();
    panel->setSize (720, 240);
    panel->setModel (makeTempoPanelModel (deck));
    panel->onLaneChanged = [safe = juce::Component::SafePointer<MainPluginEditor> (this)]
                           (std::vector<std::pair<float, double>> lane)
    {
        if (safe != nullptr) { safe->masterTempoLaneNorm = std::move (lane); safe->refreshMixArrangement(); }
    };
    panel->onInterpretationChosen = [safe = juce::Component::SafePointer<MainPluginEditor> (this),
                                     panelRef = juce::Component::SafePointer<stemdeck::TempoPanel> (panel.get()),
                                     deck] (int choice)
    {
        if (safe == nullptr) return;
        safe->setDeckTempoInterpretation (deck, choice);
        if (panelRef != nullptr)
            panelRef->setModel (safe->makeTempoPanelModel (deck));
    };

    const auto onBoard = boardReadoutBounds (deck, false);
    auto anchor = ! onBoard.isEmpty() ? onBoard : ! deckBpmChipBounds[(size_t) deck].isEmpty() ? deckBpmChipBounds[(size_t) deck]
                                                               : getLocalBounds().withSizeKeepingCentre (720, 240);
    juce::CallOutBox::launchAsynchronously (std::move (panel), anchor, this);
}

void MainPluginEditor::setDeckBpm (int deckIndex, double bpm)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)) return;
    if (auto* p = processorRef.parameters().getParameter (deckPrefix (deckIndex) + "Bpm"))
        p->setValueNotifyingHost (p->convertTo0to1 ((float) juce::jlimit (40.0, 240.0, bpm)));
    repaint();
}

void MainPluginEditor::showKeyMenuForDeck (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)) return;
    using namespace stemdeck::keymatch;
    const auto trackKey = processorRef.getDeckTrackKey (deckIndex);
    const auto project  = processorRef.getProjectKey();
    const auto mode     = processorRef.getDeckKeyMatchMode (deckIndex);
    const auto choices  = processorRef.getKeyTargetChoices();
    const int  legacy   = (int) std::round (processorRef.parameters().getRawParameterValue (deckPrefix (deckIndex) + "KeyTarget")->load());

    auto shiftText = [] (int st) { return juce::String (" (") + (st >= 0 ? "+" : "") + juce::String (st) + " st)"; };

    juce::PopupMenu menu;
    menu.addSectionHeader ("Track key: " + (trackKey.valid() ? keyName (trackKey) + " " + camelotLabel (trackKey)
                                                             : juce::String ("not detected yet")));
    menu.addSectionHeader ("Match to project key"
                           + (project.valid() ? ": " + keyName (project) + " " + camelotLabel (project) : juce::String (" (adopts one)")));
    menu.addItem (1, "Harmonic - smallest compatible shift"
                       + (trackKey.valid() && project.valid() ? shiftText (shiftFor (trackKey, project, Mode::harmonic)) : juce::String()),
                  trackKey.valid() || project.valid(), mode == Mode::harmonic);
    menu.addItem (2, "Same key"
                       + (trackKey.valid() && project.valid() ? shiftText (shiftFor (trackKey, project, Mode::sameKey)) : juce::String()),
                  trackKey.valid() || project.valid(), mode == Mode::sameKey);
    menu.addItem (3, "Off - play in its own key", true, mode == Mode::off);
    menu.addSeparator();
    menu.addItem (4, "Set project key to this track's key", trackKey.valid());
    menu.addItem (5, "Clear project key", project.valid());

    juce::PopupMenu tonic;   // legacy: tonic-only transpose, kept for old sessions
    for (int c = 0; c < choices.size(); ++c)
        tonic.addItem (100 + c, choices[c], true, c == legacy);
    menu.addSubMenu ("Force tonic (ignores major/minor)", tonic);

    juce::Component::SafePointer<MainPluginEditor> safe (this);
    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options(),
        [safe, deckIndex, trackKey] (int choice)
        {
            if (safe == nullptr || choice <= 0) return;
            auto& proc = safe->processorRef;
            switch (choice)
            {
                case 1: proc.engageDeckKeyMatch (deckIndex, safe->masterDeckIndex, Mode::harmonic); break;
                case 2: proc.engageDeckKeyMatch (deckIndex, safe->masterDeckIndex, Mode::sameKey);  break;
                case 3: proc.setDeckKeyMatchMode (deckIndex, Mode::off); break;
                case 4: proc.setProjectKey (trackKey); break;
                case 5: proc.setProjectKey ({}); break;
                default:
                    if (choice >= 100)
                        if (auto* p = proc.parameters().getParameter (safe->deckPrefix (deckIndex) + "KeyTarget"))
                            p->setValueNotifyingHost (p->convertTo0to1 ((float) (choice - 100)));
                    break;
            }
            safe->repaint();
        });
}

void MainPluginEditor::syncBpmAll()
{
    syncAllDecksTo (masterDeckIndex);
    repaint();
}

void MainPluginEditor::syncKeyAll()
{
    // The tempo leader's key becomes the project key (with its mode), and every
    // loaded channel is harmonically matched to it. Mode-aware: a relative
    // major/minor partner needs no shift, and no channel moves more than 2 st.
    using namespace stemdeck::keymatch;
    const auto masterLetter = juce::String::charToString ((juce_wchar) ('A' + masterDeckIndex));
    const auto leaderKey = processorRef.getDeckTrackKey (masterDeckIndex);
    if (! leaderKey.valid())
    {
        recordStatus.setText ("KEY SYNC: Channel " + masterLetter + " has no analyzed key yet - load/analyze audio first",
                              juce::dontSendNotification);
        return;
    }
    processorRef.setProjectKey (leaderKey);
    int matched = 0;
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        if (! processorRef.getDeckTrackKey (d).valid()) continue;
        processorRef.setDeckKeyMatchMode (d, Mode::harmonic);
        if (auto* kt = processorRef.parameters().getParameter (deckPrefix (d) + "KeyTarget"))
            kt->setValueNotifyingHost (kt->convertTo0to1 (0.0f));   // legacy override off
        ++matched;
    }
    recordStatus.setText ("KEY SYNC: project key " + keyName (leaderKey) + " " + camelotLabel (leaderKey)
                          + " from Channel " + masterLetter + " - " + juce::String (matched)
                          + " channel" + (matched == 1 ? "" : "s") + " matched harmonically",
                          juce::dontSendNotification);
    repaint();
}

void MainPluginEditor::setShowcaseMode (bool on)
{
    showcaseMode = on;
    // Decks A/B/C: demo waveform + PLAY-on only in showcase; otherwise reflect real
    // loaded audio / real transport state.
    for (int i = 0; i < juce::jmin (3, MainPluginProcessor::numDecks); ++i)
    {
        if (auto* w = deckWaves[(size_t) i].get())
        {
            w->setDemoWaveform (on);
            w->setShowDropHint (! on);
        }
        const bool realPlaying = processorRef.parameters().getRawParameterValue (deckPrefix (i) + "Play")->load() > 0.5f;
        deckControls[(size_t) i].play.setToggleState (on ? true : realPlaying, juce::dontSendNotification);
    }
    arrangementView.setShowDemoBlocks (on);
    recordStatus.setText (on ? "Showcase demo content ON" : "Showcase off - showing live loaded audio",
                          juce::dontSendNotification);
    resized();
    repaint();
}
