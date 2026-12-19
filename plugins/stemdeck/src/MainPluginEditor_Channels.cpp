// MainPluginEditor — channel add/remove menus, channel strips, deck setup, track/stem loading and choosers.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "MainPluginEditorInternal.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#include "DjLibraryImport.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

void MainPluginEditor::showAddChannelMenu (juce::Component* target)
{
    const bool hasFreeDeckSlot = firstHiddenEmptyDeck() >= 0
                              || processorRef.getNumTrackDecks() < MainPluginProcessor::numDecks;

    juce::PopupMenu m;
    m.addSectionHeader ("Add source");
    m.addItem (3, "Mic     Sing or speak through a microphone");
    m.addItem (4, "Input     Guitar, synth or audio interface");
    m.addItem (1, "Song     Choose a music file", hasFreeDeckSlot);
    m.addSeparator();
    juce::PopupMenu more;
    more.addItem (2, "Software instrument");
    more.addItem (5, "Audio track in arrangement");
    more.addItem (6, "MIDI instrument track");
    m.addSubMenu ("More sources", more);

    auto opts = juce::PopupMenu::Options();
    if (target != nullptr) opts = opts.withTargetComponent (target);
    else                   opts = opts.withTargetScreenArea (juce::Rectangle<int> (addChannelTileBounds).translated (getScreenX(), getScreenY()));

    m.showMenuAsync (opts,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this)] (int r)
        {
            if (safe == nullptr || r == 0) return;
            safe->checkpointSessionUndo ("Add source");

            if (r == 1)
            {
                int deck = safe->firstHiddenEmptyDeck();
                if (deck < 0)
                    return;
                bool channelExists = false;
                for (int ch = 0; ch < safe->processorRef.getNumChannels(); ++ch)
                    channelExists = channelExists
                        || (safe->processorRef.getChannelType (ch) == ChannelType::trackDeck
                            && safe->processorRef.getChannelSlot (ch) == deck);
                if (! channelExists)
                {
                    const int added = safe->processorRef.addChannel (ChannelType::trackDeck);
                    if (added < 0) { safe->recordStatus.setText (safe->processorRef.whyChannelCannotBeAdded (ChannelType::trackDeck), juce::dontSendNotification); return; }
                    deck = safe->processorRef.getChannelSlot (added);
                }
                if (! juce::isPositiveAndBelow (deck, MainPluginProcessor::numDecks)) return;
                safe->revealedEmptyDecks[(size_t) deck] = true;
                safe->setFocusedDeck (deck);
                safe->refreshChannelStrips();
                safe->refreshChannelButtons();
                safe->refreshFxScopes();
                safe->resized();
                safe->repaint();
                // A first-time user clicks the empty board with no file to drag:
                // revealing another empty drop target left them where they started.
                safe->openDeckChooser (deck);
                return;
            }

            if (r == 5)
            {
                safe->deckChooser.launchAsync (
                    juce::FileBrowserComponent::openMode
                        | juce::FileBrowserComponent::canSelectFiles,
                    [safe] (const juce::FileChooser& chooser)
                    {
                        if (safe == nullptr) return;
                        const auto file = chooser.getResult();
                        if (! file.existsAsFile()) return;
                        safe->pianoRollButton.setToggleState (true, juce::sendNotification);
                        juce::StringArray paths { file.getFullPathName() };
                        safe->arrangementView.filesDropped (paths, 320, 120);
                    });
                return;
            }

            const auto type = (r == 3 || r == 4) ? ChannelType::input
                                                   : ChannelType::midiInstrument;
            const int added = safe->processorRef.addChannel (type);
            if (added < 0) { safe->recordStatus.setText (safe->processorRef.whyChannelCannotBeAdded (type), juce::dontSendNotification); return; }
            safe->processorRef.setChannelName (
                added, r == 3 ? "Vocal"
                       : r == 4 ? "Guitar / Line"
                       : r == 6 ? "MIDI Instrument"
                                : "Software Instrument");
            safe->focusedChannelIndex = added;
            safe->masterFocused = false;
            safe->refreshChannelStrips();
            safe->refreshChannelButtons();
            safe->refreshFxScopes();
            safe->resized();
            safe->repaint();
        });
}

void MainPluginEditor::showAddArrangementTrackMenu()
{
    using TrackType = ArrangementRecorderView::TrackType;
    juce::PopupMenu menu;
    menu.addSectionHeader ("Add Arrangement Track");
    menu.addItem (1, "Audio Track     Drop or import recordings and samples");
    menu.addItem (2, "MIDI Instrument     Creates a clip and opens the piano roll");
    menu.addItem (3, "Live Input     Microphone, guitar, synth, or interface input");
    menu.addItem (4, "Stem Layer     Vocals, drums, bass, or instrumental layer");

    const auto options = juce::PopupMenu::Options().withTargetComponent (
        &arrAddTrackButton);
    menu.showMenuAsync (options,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this)] (int result)
        {
            if (safe == nullptr || result == 0) return;

            if (result == 1)
            {
                const int lane = safe->arrangementView.addTrack (TrackType::Audio);
                if (lane < 0)
                {
                    safe->recordStatus.setText (
                        "Arrangement track limit reached (16)",
                        juce::dontSendNotification);
                    return;
                }
                safe->deckChooser.launchAsync (
                    juce::FileBrowserComponent::openMode
                        | juce::FileBrowserComponent::canSelectFiles
                        | juce::FileBrowserComponent::canSelectMultipleItems,
                    [safe, lane] (const juce::FileChooser& chooser)
                    {
                        if (safe == nullptr) return;
                        juce::StringArray paths;
                        for (const auto& file : chooser.getResults())
                            if (file.existsAsFile())
                                paths.add (file.getFullPathName());
                        if (! paths.isEmpty())
                            safe->arrangementView.importAudioFiles (
                                lane, paths, safe->arrangementCursorSeconds);
                    });
                return;
            }

            if (result == 2)
            {
                const int lane = safe->arrangementView.addTrack (TrackType::Midi);
                if (lane < 0) return;
                safe->arrangementView.setTrackRecordArmed (lane, true);
                const int clip = safe->arrangementView.addMidiClip (
                    lane, safe->arrangementCursorSeconds);
                safe->openPianoRollForClip (lane, clip);
                return;
            }

            if (result == 3)
            {
                const int channel = safe->processorRef.addChannel (ChannelType::input);
                if (channel < 0)
                {
                    safe->recordStatus.setText (
                        safe->processorRef.whyChannelCannotBeAdded (ChannelType::input),
                        juce::dontSendNotification);
                    return;
                }
                safe->processorRef.setChannelName (
                    channel, "Arrangement Input " + juce::String (channel + 1));
                const int lane = safe->arrangementView.addTrack (
                    TrackType::LiveInput,
                    safe->processorRef.getChannelDisplayName (channel));
                if (lane < 0)
                {
                    safe->processorRef.removeChannel (channel);
                    return;
                }
                safe->arrangementView.setTrackInputRoute (
                    lane, "Channel " + juce::String (channel + 1));
                safe->arrangementView.setTrackRecordArmed (lane, true);
                safe->arrangementView.setTrackMonitoring (lane, true);
                safe->refreshChannelStrips();
                safe->refreshChannelButtons();
                safe->refreshFxScopes();
                return;
            }

            const int lane = safe->arrangementView.addTrack (
                TrackType::StemLayer, "Stem Layer");
            if (lane >= 0)
                safe->arrangementView.setTrackInputRoute (lane, "Stem source");
        });
}

void MainPluginEditor::showArrangementRouteMenu (int lane)
{
    if (! juce::isPositiveAndBelow (
            lane, ArrangementRecorderView::numLanes))
        return;
    const auto track = arrangementView.getTrackState (lane);
    juce::PopupMenu menu;
    menu.addSectionHeader (track.name + " Routing");

    if (track.type == ArrangementRecorderView::TrackType::LiveInput)
    {
        bool found = false;
        for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
            if (processorRef.getChannelType (channel) == ChannelType::input)
            {
                found = true;
                const auto route = "Channel " + juce::String (channel + 1);
                menu.addItem (1000 + channel,
                              route + "  /  " + processorRef.getChannelDisplayName (channel),
                              true, track.inputRoute == route);
            }
        if (! found)
            menu.addItem (999, "No input channels available", false, false);
        menu.addSeparator();
    }
    else if (track.type == ArrangementRecorderView::TrackType::Midi)
    {
        menu.addItem (2001, "MIDI All", true,
                      track.inputRoute == "MIDI All");
        menu.addSeparator();
    }

    menu.addSectionHeader ("Output");
    menu.addItem (3001, "Master", true, track.outputRoute == "Master");
    menu.showMenuAsync (
        juce::PopupMenu::Options().withTargetComponent (&arrangementView),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), lane]
        (int result)
        {
            if (safe == nullptr || result == 0) return;
            if (result >= 1000 && result < 2000)
                safe->arrangementView.setTrackInputRoute (
                    lane, "Channel " + juce::String (result - 999));
            else if (result == 2001)
                safe->arrangementView.setTrackInputRoute (lane, "MIDI All");
            else if (result == 3001)
                safe->arrangementView.setTrackOutputRoute (lane, "Master");
        });
}

void MainPluginEditor::refreshChannelStrips()
{
    const int total = processorRef.getNumChannels();
    for (int i = 0; i < (int) channelStrips.size(); ++i)
    {
        const bool fullDeck = i < total
                           && processorRef.getChannelType (i) == ChannelType::trackDeck
                           && juce::isPositiveAndBelow (processorRef.getChannelSlot (i),
                                                       MainPluginProcessor::numDecks);
        const bool wanted = i < total && ! fullDeck;
        auto& strip = channelStrips[(size_t) i];

        if (! wanted)
        {
            if (strip != nullptr) { strip->setVisible (false); strip->setBounds ({}); }
            continue;
        }

        if (strip == nullptr)
        {
            strip = std::make_unique<stemdeck::ChannelStrip>();
            addAndMakeVisible (*strip);
            const int idx = i;
            strip->onRequestFocus = [this, idx] { setFocusedChannel (idx); };
            strip->onToggleMonitor = [this, idx]
            {
                if (auto* b = processorRef.getChannelBody (idx))
                    if (auto* in = dynamic_cast<InputBody*> (b))
                    {
#if JucePlugin_Build_Standalone
                        if (!in->isMonitorEnabled())
                            if (auto* holder = juce::StandalonePluginHolder::getInstance())
                                holder->getMuteInputValue() = false;
#endif
                        processorRef.setInputMonitorDispatched (idx, ! in->isMonitorEnabled());
                    }
            };
            strip->onGainChanged = [this, idx] (float gain)
            {
                if (auto* b = processorRef.getChannelBody (idx))
                {
                    if (dynamic_cast<InputBody*> (b) != nullptr)
                        processorRef.setInputGainDispatched (idx, gain);
                    else if (dynamic_cast<MidiInstrumentBody*> (b) != nullptr)
                        processorRef.setInstGainDispatched (idx, gain);
                }
            };
            strip->onEqChanged = [this, idx] (int band, float db)
            {
                auto* b = processorRef.getChannelBody (idx);
                if (b == nullptr) return;
                auto* in = dynamic_cast<InputBody*> (b);
                auto* mi = dynamic_cast<MidiInstrumentBody*> (b);
                if (band == 0)      { if (in) in->setLowDb (db);  else if (mi) mi->setLowDb (db); }
                else if (band == 1) { if (in) in->setMidDb (db);  else if (mi) mi->setMidDb (db); }
                else                { if (in) in->setHighDb (db); else if (mi) mi->setHighDb (db); }
            };
            strip->onFilterChanged = [this, idx] (float f)
            {
                if (auto* b = processorRef.getChannelBody (idx))
                {
                    if (auto* in = dynamic_cast<InputBody*> (b))               in->setFilter (f);
                    else if (auto* mi = dynamic_cast<MidiInstrumentBody*> (b)) mi->setFilter (f);
                }
            };
            // Mute/solo live on the Channel FRAME (not the body) so they mean the same
            // thing for every channel type and solo can be resolved mix-wide.
            strip->onRemove = [this, idx]
            {
                requestChannelRemoval (idx);
            };
            strip->onToggleMute = [this, idx] { processorRef.toggleChannelMute (idx); };
            strip->onToggleSolo = [this, idx] { processorRef.toggleChannelSolo (idx); };
            strip->onCycleSource = [this, idx]
            {
                auto* b = processorRef.getChannelBody (idx);
                if (b == nullptr) return;
                if (auto* in = dynamic_cast<InputBody*> (b))
                {
                    juce::PopupMenu menu;
                    menu.addItem (1, "Auto / stereo", true, in->getSourceChannel() < 0);
                    for (int channel = 0; channel < processorRef.getTotalNumInputChannels(); ++channel)
                        menu.addItem (channel + 2, "Mono input " + juce::String (channel + 1), true, in->getSourceChannel() == channel);
                    menu.addSeparator();
                    menu.addItem (1000, "Audio device / buffer settings...");
                    const auto channelId = processorRef.getChannelId (idx);
                    menu.showMenuAsync (juce::PopupMenu::Options(),
                        [safe = juce::Component::SafePointer<MainPluginEditor> (this), channelId] (int result)
                        {
                            if (safe == nullptr || result == 0) return;
                            if (result == 1000) { safe->showAudioSettings(); return; }
                            for (int c = 0; c < safe->processorRef.getNumChannels(); ++c)
                                if (safe->processorRef.getChannelId (c) == channelId)
                                    safe->processorRef.setInputSourceDispatched (c, result - 2);
                        });
                }
                else if (auto* mi = dynamic_cast<MidiInstrumentBody*> (b))
                    processorRef.setInstMidiChannelDispatched (
                        idx, (mi->getMidiChannel() + 1) % 17);   // 0 = omni, then 1..16
            };
            strip->onSelectEditorPage = [this, idx] (int page)
            {
                processorRef.setChannelEditorPage (idx, page);
            };
            strip->onOpenFx = [this, idx]
            {
                const int slot = processorRef.getChannelSlot (idx);
                if (! juce::isPositiveAndBelow (slot, HostGraph::kNumChannelChains)) return;
                advancedVisible = true;
                advancedToggle.setToggleState (true, juce::dontSendNotification);
                focusMode = false;
                fxRack.selectChain ((int) HostGraph::channelChain (slot));
                recordStatus.setText ("Channel FX  /  " + processorRef.getChannelDisplayName (idx),
                                      juce::dontSendNotification);
                resized();
                repaint();
            };
        }

        stemdeck::ChannelStrip::State st;
        st.type    = processorRef.getChannelType (i);
        st.name    = processorRef.getChannelDisplayName (i);
        const auto lowerName = st.name.toLowerCase();
        st.vocalInput = lowerName.contains ("vocal") || lowerName.contains ("mic");
        st.editorPage = processorRef.getChannelEditorPage (i);
        st.accent  = deckAccent (i % MainPluginProcessor::numDecks);
        st.focused = (i == focusedChannelIndex) && ! masterFocused;
        channelStrips[(size_t) i]->onToggleArm = [this, i]
        {
            if (auto* input = dynamic_cast<InputBody*> (processorRef.getChannelBody (i)))
            {
#if JucePlugin_Build_Standalone
                if (!input->isRecordArmed())
                    if (auto* holder = juce::StandalonePluginHolder::getInstance())
                        holder->getMuteInputValue() = false;
#endif
                processorRef.setInputArmedDispatched (i, !input->isRecordArmed());
            }
        };
        channelStrips[(size_t) i]->onToggleLowLatency = [this, i]
        {
            if (auto* input = dynamic_cast<InputBody*> (processorRef.getChannelBody (i)))
                processorRef.setInputLowLatencyDispatched (i, !input->bypassChannelLatency());
        };
        channelStrips[(size_t) i]->setTooltip ("Low latency bypasses input EQ, filter, inserts and channel delay compensation. Master FX and interface latency still apply. Record arm controls the channel lane; the raw safety capture is retained.");
        if (auto* b = processorRef.getChannelBody (i))
        {
            if (auto* in = dynamic_cast<InputBody*> (b))
            {
                st.gain = in->getInputGain();
                st.level = juce::jlimit (0.0f, 1.0f, in->getInputPeak());
                st.clipping = in->isClipping();
                st.monitor = in->isMonitorEnabled();
                st.armed = in->isRecordArmed();
                st.lowLatency = in->bypassChannelLatency();
                st.connected = in->isConnected();
                st.lowDb = in->getLowDb(); st.midDb = in->getMidDb(); st.highDb = in->getHighDb();
                st.filter = in->getFilter();
                st.sourceChannel = in->getSourceChannel();
                // Receded until this input is actually carrying something: an explicit
                // device channel was picked, or signal is arriving on the auto source.
                st.hasContent = in->getSourceChannel() >= 0 || in->getInputPeak() > 0.002f;
            }
            else if (auto* mi = dynamic_cast<MidiInstrumentBody*> (b))
            {
                st.gain = mi->getGain();
                st.active = mi->isActive();
                st.level = mi->isActive() ? 0.6f : 0.0f;
                st.midiChannel = mi->getMidiChannel();
                st.lowDb = mi->getLowDb(); st.midDb = mi->getMidDb(); st.highDb = mi->getHighDb();
                st.filter = mi->getFilter();
                st.hasContent = mi->hasReceivedMidi();
            }
        }
        st.muted  = processorRef.isChannelMuted (i);
        st.soloed = processorRef.isChannelSoloed (i);
        strip->setState (st);
        strip->setVisible (true);
    }
}

void MainPluginEditor::refreshChannelButtons()
{
    const int total = processorRef.getNumChannels();
    const int decks = processorRef.getNumTrackDecks();
    // The engine's parameter pool bounds adding; the editor only draws numDecks deck
    // strips, so extra TrackDecks beyond that exist in the engine but have no strip.
    addChannelButton.setEnabled (total < MainPluginProcessor::getMaxChannels());
    removeChannelButton.setEnabled (total > 1);
    // ONE noun. The model is "channel" (a channel is a track deck, an input, or a
    // MIDI instrument), so the buttons, the add-tile and the arranger lanes all say
    // channel. The old readout was "4D+2I", which is only legible if you already
    // know the architecture — the count is what a user actually wants, and the
    // breakdown belongs in the tooltip.
    addChannelButton.setButtonText ("+ Channel");
    removeChannelButton.setButtonText (juce::String (total) + " CH");
    addChannelButton.setTooltip ("Add a channel - a track, an audio input or a MIDI instrument");
    removeChannelButton.setTooltip (
        juce::String (total) + " channels: " + juce::String (decks) + " for tracks"
        + (total > decks ? ", " + juce::String (total - decks) + " input/instrument" : juce::String())
        + ". Click to remove the last one");
}

void MainPluginEditor::setupComboBox (juce::ComboBox& comboBox)
{
    using namespace stemdeck::palette;
    comboBox.setWantsKeyboardFocus (true);
    comboBox.setColour (juce::ComboBox::backgroundColourId,    juce::Colour (kPanelRaised));
    comboBox.setColour (juce::ComboBox::textColourId,          juce::Colour (kTextPrimary).withAlpha (0.92f));
    comboBox.setColour (juce::ComboBox::outlineColourId,       juce::Colour (kHairline));
    comboBox.setColour (juce::ComboBox::arrowColourId,         juce::Colour (kAccent));
    comboBox.setColour (juce::PopupMenu::backgroundColourId,   juce::Colour (kPanelDeep));
    comboBox.setColour (juce::PopupMenu::textColourId,         juce::Colour (kTextPrimary));
    comboBox.setColour (juce::PopupMenu::highlightedBackgroundColourId, juce::Colour (kAccent).withAlpha (0.20f));
    comboBox.setColour (juce::PopupMenu::highlightedTextColourId,       juce::Colour (kTextPrimary));
    // Style only — do NOT steal a combo that already belongs to a sub-panel. This
    // used to unconditionally addAndMakeVisible(), which reparented e.g. the FX
    // rack's chain selector onto the editor at (0,0), on top of the nav bar.
    if (comboBox.getParentComponent() == nullptr)
        addAndMakeVisible (comboBox);
}

void MainPluginEditor::setupDeck (DeckControls& controls, const juce::String& prefix, const juce::String& playText)
{
    juce::ignoreUnused (playText);
    setupButton (controls.load);
    setupButton (controls.loadStem);
    setupButton (controls.aiStems);
    controls.load.getProperties().set ("buttonRole", "primary");
    controls.aiStems.getProperties().set ("buttonRole", "primary");
    constexpr std::array<const char*, 4> compactStemNames {{ "Vocals", "Drums", "Bass", "Other" }};
    for (int s = 0; s < 4; ++s)
    {
        auto& button = controls.compactStemButtons[(size_t) s];
        setupButton (button);
        button.setButtonText (compactStemNames[(size_t) s]);
        button.setTooltip (juce::String (compactStemNames[(size_t) s])
                           + " stem: click to mute/unmute");
        button.setWantsKeyboardFocus (true);
    }
    setupButton (controls.play);
    controls.play.setComponentID (prefix + "-play");
    controls.cue.setComponentID (prefix + "-cue");
    controls.play.getProperties().set ("playIcon", true);
    setupButton (controls.cue);
    setupComboBox (controls.stemLane);
    setupComboBox (controls.tempoInterpretation);
    setupComboBox (controls.syncMode);
    setupComboBox (controls.keyTarget);
    const auto stemLabels = processorRef.getStemLaneLabels();
    for (int i = 0; i < stemLabels.size(); ++i)
        controls.stemLane.addItem (stemLabels[i], i + 1);
    controls.stemLane.setSelectedId (DeckPlayer::fullMixStem + 1, juce::dontSendNotification);
    const auto tempoChoices = processorRef.getTempoInterpretationChoices();
    for (int i = 0; i < tempoChoices.size(); ++i)
        controls.tempoInterpretation.addItem (tempoChoices[i], i + 1);
    controls.tempoInterpretation.setSelectedId (1, juce::dontSendNotification);
    const auto syncChoices = processorRef.getSyncModeChoices();
    for (int i = 0; i < syncChoices.size(); ++i)
        controls.syncMode.addItem (syncChoices[i], i + 1);
    controls.syncMode.setSelectedId (1, juce::dontSendNotification);
    const auto keyTargets = processorRef.getKeyTargetChoices();
    for (int i = 0; i < keyTargets.size(); ++i)
        controls.keyTarget.addItem (keyTargets[i], i + 1);
    controls.keyTarget.setSelectedId (1, juce::dontSendNotification);
    controls.keyLock.setButtonText ("Key Lock");
    setupButton (controls.keyLock);
    controls.liveKey.setButtonText ("Live Key");
    setupButton (controls.liveKey);
    controls.keyInfo.setColour (juce::Label::textColourId, stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    controls.keyInfo.setJustificationType (juce::Justification::centredLeft);
    controls.keyInfo.setFont (juce::FontOptions (10.0f));
    addAndMakeVisible (controls.keyInfo);
    controls.stemStatus.setColour (juce::Label::textColourId,
                                   stemdeck::tokens::c (stemdeck::tokens::signal).withAlpha (0.85f));
    controls.stemStatus.setJustificationType (juce::Justification::centredLeft);
    controls.stemStatus.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    controls.stemStatus.setText ("AI stems: load a full mix", juce::dontSendNotification);
    addAndMakeVisible (controls.stemStatus);
    setupSlider (controls.bpm, false, " BPM");
    setupSlider (controls.beatOffset, false, " beat");
    setupSlider (controls.downbeat, false, " beat");
    setupSlider (controls.volume, false, "%");
    setupSlider (controls.fader, false);
    setupSlider (controls.pitch, false, " st");
    setupSlider (controls.low, true, "%");
    setupSlider (controls.mid, true, "%");
    setupSlider (controls.high, true, "%");
    setupSlider (controls.filter, true);

    controls.volume.setSliderStyle (juce::Slider::LinearVertical);
    controls.fader.setSliderStyle (juce::Slider::LinearVertical);
    controls.pitch.setSliderStyle (juce::Slider::LinearVertical);
    // djay-Pro feel: vertical faders read by position; values via tooltip on hover.
    controls.volume.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    controls.fader .setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    controls.pitch .setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    controls.volume.setPopupDisplayEnabled (true, true, this);
    controls.fader .setPopupDisplayEnabled (true, true, this);
    controls.pitch .setPopupDisplayEnabled (true, true, this);
    controls.volume.setDoubleClickReturnValue (true, 0.0); // 100% / unity
    // Clean EQ knobs — no inline value text; value shows on hover (matches stems/faders).
    for (auto* eq : { &controls.low, &controls.mid, &controls.high, &controls.filter })
    {
        eq->setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        eq->setPopupDisplayEnabled (true, true, this);
    }
    for (auto* eq : { &controls.low, &controls.mid, &controls.high })
        eq->setDoubleClickReturnValue (true, 0.0);          // 100% / flat
    controls.bpm.setTextBoxStyle (juce::Slider::TextBoxRight, false, 58, 18);
    controls.beatOffset.setTextBoxStyle (juce::Slider::TextBoxRight, false, 52, 18);
    controls.downbeat.setTextBoxStyle (juce::Slider::TextBoxRight, false, 52, 18);

    addAndMakeVisible (controls.load);
    addAndMakeVisible (controls.loadStem);
    addAndMakeVisible (controls.aiStems);
    for (auto& button : controls.compactStemButtons)
        addAndMakeVisible (button);
    addAndMakeVisible (controls.play);
    addAndMakeVisible (controls.cue);
    addAndMakeVisible (controls.keyLock);
    addAndMakeVisible (controls.liveKey);

    controls.playAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), prefix + "Play", controls.play);
    controls.keyLockAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), prefix + "KeyLock", controls.keyLock);
    controls.liveKeyAttachment = std::make_unique<ButtonAttachment> (processorRef.parameters(), prefix + "LiveKey", controls.liveKey);
    controls.tempoInterpretationAttachment = std::make_unique<ComboBoxAttachment> (processorRef.parameters(), prefix + "TempoInterpretation", controls.tempoInterpretation);
    controls.syncModeAttachment = std::make_unique<ComboBoxAttachment> (processorRef.parameters(), prefix + "SyncMode", controls.syncMode);
    controls.keyTargetAttachment = std::make_unique<ComboBoxAttachment> (processorRef.parameters(), prefix + "KeyTarget", controls.keyTarget);
    controls.bpmAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Bpm", controls.bpm);
    controls.beatOffsetAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "BeatOffset", controls.beatOffset);
    controls.downbeatAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Downbeat", controls.downbeat);
    controls.volumeAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Volume", controls.volume);
    controls.faderAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Fader", controls.fader);
    controls.pitchAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Pitch", controls.pitch);
    controls.lowAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Low", controls.low);
    controls.midAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Mid", controls.mid);
    controls.highAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "High", controls.high);
    controls.filterAttachment = std::make_unique<SliderAttachment> (processorRef.parameters(), prefix + "Filter", controls.filter);

    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
    {
        auto& knob = controls.stemGains[(size_t) lane];
        // StemGainKnob's ctor sets rotary / range 0..300 / unity-at-top / dbl-click 100.
        knob.setStemColour (stemLaneColour (lane));
        knob.setName (DeckPlayer::stemLaneLabel (lane));
        knob.setTooltip (DeckPlayer::stemLaneLabel (lane) + " stem gain (100 = unity, 300 = +9.54 dB)");
        addAndMakeVisible (knob);
        controls.stemGainAttachments[(size_t) lane] = std::make_unique<SliderAttachment> (
            processorRef.parameters(),
            prefix + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain",
            knob);
    }
}

void MainPluginEditor::applyExtractedMelody (int deckIndex, const std::vector<MelodyExtractor::Note>& notes, bool neural)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks))
        return;
    auto& dc = deckControls[(size_t) deckIndex];
    if (notes.empty())
    {
        dc.stemStatus.setText ("No melody found (needs a clear monophonic line)", juce::dontSendNotification);
        trackToolsNote = "No tune found. This needs one clear line, such as a solo vocal.";
        return;
    }

    // Seconds → beats at the current project tempo, then into a MIDI clip on
    // this deck's arrangement lane (editable in the piano roll).
    const double bpm = juce::jlimit (40.0, 240.0,
        (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
    const double beatsPerSec = bpm / 60.0;

    std::vector<ArrangementRecorderView::MidiNote> midiNotes;
    midiNotes.reserve (notes.size());
    for (const auto& n : notes)
        midiNotes.push_back ({ n.pitch,
                               n.startSeconds * beatsPerSec,
                               juce::jmax (0.125, n.lengthSeconds * beatsPerSec),
                               n.velocity });

    const int idx = arrangementView.addMidiClip (deckIndex, 0.0);
    arrangementView.setMidiClipNotes (deckIndex, idx, std::move (midiNotes));
    trackToolsNote = "The melody is in Arrange: " + juce::String ((int) notes.size()) + " notes.";
    dc.stemStatus.setText (juce::String (neural ? "Neural: " : "YIN: ")
                             + juce::String ((int) notes.size()) + u8 (" notes \xe2\x86\x92 MIDI clip"),
                           juce::dontSendNotification);
}

namespace
{
juce::String plural (int n, const char* one, const char* many)
{
    return juce::String (n) + " " + (n == 1 ? one : many);
}
}

juce::String MainPluginEditor::importDjLibrary (const juce::File& chosen)
{
    namespace dj = stemdeck::djimport;
    auto lib = std::make_shared<const dj::Library> (dj::read (chosen));
    juce::String status;
    if (lib->problem.isNotEmpty())
        status = "Nothing imported: " + lib->problem;
    else
    {
        int cueTracks = 0, onDisk = 0, usableGrids = 0;
        for (const auto& t : lib->tracks)
        {
            onDisk += juce::File::isAbsolutePath (t.path) && juce::File (t.path).existsAsFile() ? 1 : 0;
            usableGrids += dj::gridSettings (t.grid).valid ? 1 : 0;
            if (t.cues.empty()) continue;
            std::vector<RekordboxIO::Cue> cues;
            for (const auto& c : t.cues) cues.push_back ({ c.num, c.seconds });
            importedCues[t.path] = std::move (cues);
            ++cueTracks;
        }
        RekordboxIO::saveCueStore (importedCues);
        std::vector<MusicLibraryView::ImportedCrate> crates;
        MusicLibraryView::ImportedCrate all { lib->source + ": all tracks", {} };
        for (const auto& t : lib->tracks) all.paths.add (t.path);
        if (! all.paths.isEmpty()) crates.push_back (std::move (all));
        for (const auto& p : lib->playlists)
            crates.push_back ({ lib->source + ": " + p.name, p.paths });
        if (libraryView != nullptr)
        {
            libraryView->addImportedCrates (crates);
            libraryView->addImportedLibrary (*lib);   // grids go back to "ours" for this import's tracks
        }

        for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
            applyImportedCues (d);

        // What came over, in the order a DJ checks it.
        const int grids = lib->gridsFound();
        status = "From " + lib->source + ": " + plural ((int) lib->playlists.size(), "crate", "crates") + ". "
               + "Hot cues on " + plural (cueTracks, "track", "tracks")
               + " (" + plural (lib->cuesFound(), "cue", "cues") + ", " + juce::String (lib->namedCuesFound()) + " named, "
               + juce::String (lib->colouredCuesFound()) + " coloured). ";
        if (lib->memoryCuesFound() + lib->loopsFound() > 0)
            status << plural (lib->memoryCuesFound(), "memory cue", "memory cues") << " and "
                   << plural (lib->loopsFound(), "loop", "loops") << " are with the song in the Library (a hot loop's start is on its pad). ";
        if (grids > 0)
            status << plural (grids, "beat grid", "beat grids") << ": our analysis stands"
                   << (grids > usableGrids ? " (" + juce::String (grids - usableGrids) + " change tempo and are not offered)" : juce::String()) << ". ";
        status << juce::String (onDisk) << " of " << juce::String ((int) lib->tracks.size()) << " tracks are on this computer.";

        // The library's grids are offered, never assumed: our analysis is the
        // default, and the choice is for this import only.
        if (usableGrids > 0)
        {
            const auto source = lib->source;
            juce::AlertWindow::showOkCancelBox (
                juce::MessageBoxIconType::QuestionIcon,
                "Use " + source + "'s beat grids?",
                plural (usableGrids, "track comes", "tracks come") + " with " + source + "'s beat grid. "
                    "Our own analysis is used unless you choose theirs.\n\n"
                    "With theirs, a channel plays at " + source + "'s tempo, with bar 1 where " + source
                    + " puts it. Where the two tempos differ, both are shown when the track loads.",
                "Use " + source + "'s", "Keep ours", nullptr,
                juce::ModalCallbackFunction::create (
                    [safe = juce::Component::SafePointer<MainPluginEditor> (this), lib, usableGrids, base = status] (int result)
                    {
                        if (safe == nullptr || result == 0) return;
                        if (safe->libraryView != nullptr) safe->libraryView->setUseImportedGrids (*lib, true);
                        for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
                            safe->applyImportedCues (d);
                        safe->recordStatus.setText (base + " Using " + lib->source + "'s beat grids on "
                                                      + plural (usableGrids, "track.", "tracks."),
                                                    juce::dontSendNotification);
                    }));
        }
    }
    recordStatus.setText (status, juce::dontSendNotification);
    return status;
}

void MainPluginEditor::applyImportedCues (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks))
        return;
    const auto path = processorRef.getDeckPath (deckIndex);
    if (path.isEmpty())
        return;
    if (const auto found = importedCues.find (path); found != importedCues.end())
    {
        for (const auto& cue : found->second)
            processorRef.setHotCue (deckIndex, cue.num, cue.seconds);
        refreshHotCueButtonColours (deckIndex);
        updateWaveformHotCues (deckIndex);
    }

    // The library's beat grid. Wait for our analysis to land (it sets the channel's
    // tempo when it does), then either put the library's grid on through the
    // channel's captured parameters, if the user chose that for this import, or
    // say where the library's tempo and ours disagree.
    const auto* stored = libraryView != nullptr ? libraryView->findImported (path) : nullptr;
    if (stored == nullptr || stored->grid.empty())
        return;
    auto watch = std::make_shared<std::function<void (int, int)>>();
    std::weak_ptr<std::function<void (int, int)>> weak = watch;
    *watch = [safe = juce::Component::SafePointer<MainPluginEditor> (this), deckIndex, path, weak] (int tries, int seen)
    {
        if (safe == nullptr || safe->processorRef.getDeckPath (deckIndex) != path)
            return;
        const auto analysis = safe->processorRef.getDeckAnalysis (deckIndex);
        // Until this file's analysis lands, the channel can still report the last
        // track's (the refined slot is not cleared on load), so the length must
        // match. Two ticks in a row: the analysis callback publishes the analysis
        // and then sets the tempo, and that tempo must not land on top of ours.
        const bool landed = analysis.detectedBpm > 1.0f
            && std::abs (analysis.durationSeconds - safe->processorRef.getDeckTotalSeconds (deckIndex)) < 0.5;
        seen = landed ? seen + 1 : 0;
        if (seen < 2)
        {
            if (tries < 240)   // a minute: long files on a busy machine
                if (auto self = weak.lock())
                    juce::Timer::callAfterDelay (250, [self, tries, seen] { (*self) (tries + 1, seen); });
            return;
        }
        const auto* it = safe->libraryView != nullptr ? safe->libraryView->findImported (path) : nullptr;
        if (it == nullptr || it->grid.empty())
            return;
        namespace dj = stemdeck::djimport;
        const auto entry = *it;
        const auto g = dj::gridSettings (entry.grid);
        const double ours = analysis.detectedBpm;
        const auto label = stemdeck::channelLetterLabel (deckIndex);
        juce::String text;
        if (entry.useGrid && g.valid)
        {
            dj::applyGridToParameters (safe->processorRef.parameters(), deckPrefix (deckIndex), g);
            const auto differ = dj::tempoDisagreement (entry.source, g.bpm, ours);
            text = label + ": " + entry.source + "'s beat grid, " + juce::String (g.bpm, 2) + " BPM"
                 + (differ.isNotEmpty() ? " (ours read " + juce::String (ours, 2) + ")" : juce::String());
        }
        else if (const auto differ = dj::tempoDisagreement (entry.source, entry.grid.front().bpm, ours); differ.isNotEmpty())
            text = label + ": " + differ + ". Ours stands"
                 + (entry.useGrid ? " (" + entry.source + "'s grid " + g.whyNot + ")." : juce::String ("."));
        if (text.isNotEmpty())
            safe->recordStatus.setText (text, juce::dontSendNotification);
    };
    (*watch) (0, 0);
}

// A memory cue or loop start from the Library's song details, onto a pad of the
// channel that has the song. It stays with the song: the pad is set again next time
// it is loaded, and keeps its name and colour (MusicLibraryView::getPadLabel).
void MainPluginEditor::putSavedCueOnPad (const juce::File& song, const stemdeck::djimport::Cue& cue, int pad)
{
    int deck = -1;
    for (int d = 0; d < MainPluginProcessor::numDecks && deck < 0; ++d)
        if (processorRef.getDeckPath (d) == song.getFullPathName()) deck = d;
    if (deck < 0) { libraryView->showStatus ("Load this song onto a channel first, then put the cue on a pad"); return; }
    const auto channel = "channel " + juce::String::charToString ((juce::juce_wchar) ('A' + deck));
    for (int p = 0; p < MainPluginProcessor::numHotCues; ++p)
        if (const double at = processorRef.getHotCue (deck, p); at >= 0.0 && std::abs (at - cue.seconds) < 0.02 && pad < 0)
        { libraryView->showStatus ("Already on pad " + juce::String (p + 1) + " of " + channel); return; }
    for (int p = 0; p < MainPluginProcessor::numHotCues && pad < 0; ++p)
        if (processorRef.getHotCue (deck, p) < 0.0) pad = p;
    if (pad < 0)
    {
        juce::PopupMenu menu;
        menu.addSectionHeader ("Every pad is in use. Replace which one?");
        for (int p = 0; p < MainPluginProcessor::numHotCues; ++p)
        {
            const double at = processorRef.getHotCue (deck, p);
            const auto label = libraryView->getPadLabel (song, p, at).name;
            menu.addItem (p + 1, "Pad " + juce::String (p + 1) + "  " + juce::String ((int) at / 60) + ":" + juce::String ((int) at % 60).paddedLeft ('0', 2)
                                 + (label.isNotEmpty() ? "  " + label : juce::String()));
        }
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (libraryView.get()),
            [safe = juce::Component::SafePointer<MainPluginEditor> (this), song, cue] (int choice)
            { if (safe != nullptr && choice > 0) safe->putSavedCueOnPad (song, cue, choice - 1); });
        return;
    }
    processorRef.setHotCue (deck, pad, cue.seconds);
    libraryView->rememberPad (song, pad, cue);
    auto& cues = importedCues[song.getFullPathName()];
    std::erase_if (cues, [pad] (const auto& c) { return c.num == pad; });
    cues.push_back ({ pad, cue.seconds });
    if (processorRef.wrapperType != juce::AudioProcessor::wrapperType_Undefined) RekordboxIO::saveCueStore (importedCues);
    refreshHotCueButtonColours (deck);
    updateWaveformHotCues (deck);
    libraryView->showStatus ((cue.name.isNotEmpty() ? cue.name : juce::String ("Cue")) + " is on pad " + juce::String (pad + 1) + " of " + channel);
}

void MainPluginEditor::useSavedLoop (const juce::File& song, const stemdeck::djimport::Loop& loop)
{
    int deck = -1;
    for (int d = 0; d < MainPluginProcessor::numDecks && deck < 0; ++d)
        if (processorRef.getDeckPath (d) == song.getFullPathName()) deck = d;
    if (deck < 0) { libraryView->showStatus ("Load this song onto a channel first, then use the loop"); return; }
    const auto channel = "channel " + juce::String::charToString ((juce::juce_wchar) ('A' + deck));
    // Switching a loop on jumps back if the song is already past its end. Never do
    // that to a song people are hearing: the loop is set, and switched on by hand.
    const bool playing = processorRef.parameters().getRawParameterValue (deckPrefix (deck) + "Play")->load() > 0.5f;
    const bool past = playing && processorRef.getDeckPlayheadSeconds (deck) >= loop.end;
    if (past) processorRef.setDeckLoopActive (deck, false);
    processorRef.setDeckLoopSeconds (deck, loop.start, loop.end);
    if (! past) processorRef.setDeckLoopActive (deck, true);
    const auto name = loop.name.isNotEmpty() ? loop.name : juce::String ("The loop");
    libraryView->showStatus (past ? name + " is set on " + channel + " but off: the song is already past it"
                                  : name + " is on, on " + channel);
}

void MainPluginEditor::applyExtractedDrums (int deckIndex, const std::vector<MelodyExtractor::Note>& hits)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks))
        return;
    auto& dc = deckControls[(size_t) deckIndex];
    if (hits.empty())
    {
        dc.stemStatus.setText ("No drum hits detected", juce::dontSendNotification);
        trackToolsNote = "No drum hits found.";
        return;
    }

    const double bpm = juce::jlimit (40.0, 240.0,
        (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
    const double beatsPerSec = bpm / 60.0;

    int kicks = 0, snares = 0, hats = 0;
    std::vector<ArrangementRecorderView::MidiNote> midiNotes;
    midiNotes.reserve (hits.size());
    for (const auto& h : hits)
    {
        midiNotes.push_back ({ h.pitch, h.startSeconds * beatsPerSec, 0.25, h.velocity });
        if (h.pitch == 36) ++kicks; else if (h.pitch == 42) ++hats; else ++snares;
    }

    const int idx = arrangementView.addMidiClip (deckIndex, 0.0);
    arrangementView.setMidiClipNotes (deckIndex, idx, std::move (midiNotes));
    trackToolsNote = "The drums are in Arrange: " + juce::String ((int) hits.size()) + " hits.";
    dc.stemStatus.setText ("Drums: " + juce::String (kicks) + " kick / " + juce::String (snares)
                             + " snare / " + juce::String (hats) + u8 (" hat \xe2\x86\x92 MIDI clip"),
                           juce::dontSendNotification);
}

void MainPluginEditor::openDeckStemChooser (int deckIndex, int stemLaneIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)
        || ! juce::isPositiveAndBelow (stemLaneIndex, DeckPlayer::numStemLanes))
        return;

    deckChooser.launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this),
         deckIndex, stemLaneIndex] (const juce::FileChooser& chooser)
        {
            if (safe == nullptr) return;
            const auto file = chooser.getResult();
            if (file.existsAsFile())
                safe->requestDeckStemLoad (deckIndex, stemLaneIndex, file);
        });
}

juce::String MainPluginEditor::supportedPattern() const
{
    return "*.wav;*.aif;*.aiff;*.flac;*.mp3";
}

void MainPluginEditor::openDeckChooser (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks))
        return;

    deckChooser.launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this),
         deckIndex] (const juce::FileChooser& chooser)
        {
            if (safe == nullptr) return;
            const auto file = chooser.getResult();
            if (file.existsAsFile())
                safe->requestDeckLoad (deckIndex, file);
        });
}

void MainPluginEditor::requestDeckLoad (int deckIndex, const juce::File& file,
                                        std::function<void(bool)> completion)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)
        || ! file.existsAsFile())
    {
        if (completion) completion (false);
        return;
    }

    noteSongLoadForTempo (deckIndex);
    const auto current = processorRef.getDeckPath (deckIndex);
    const bool playing = processorRef.parameters().getRawParameterValue (
        deckPrefix (deckIndex) + "Play")->load() > 0.5f;
    const bool protectedDeck = current.isNotEmpty()
                            && (playing || processorRef.isMasterRecording());

    auto performLoad = [safe = juce::Component::SafePointer<MainPluginEditor> (this),
                        deckIndex, file, completion]
    {
        if (safe == nullptr)
        {
            if (completion) completion (false);
            return;
        }
        if (auto* play = safe->processorRef.parameters().getParameter (
                deckPrefix (deckIndex) + "Play"))
            play->setValueNotifyingHost (0.0f);
        safe->revealedEmptyDecks[(size_t) deckIndex] = true;
        safe->setFocusedDeck (deckIndex);
        safe->processorRef.loadDeckFileAsync (deckIndex, file);
        if (auto* wave = safe->deckWaves[(size_t) deckIndex].get())
            wave->setFile (file);
        if (completion) completion (true);
    };

    if (! protectedDeck)
    {
        performLoad();
        return;
    }

    juce::PopupMenu confirm;
    confirm.addSectionHeader (processorRef.isMasterRecording()
        ? "This channel is part of the active take"
        : "This channel is currently playing");
    confirm.addItem (1, "Keep current channel");
    confirm.addItem (2, "Stop and load over it");
    confirm.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
        [performLoad, completion] (int result)
        {
            if (result == 2)
                performLoad();
            else if (completion)
                completion (false);
        });
}

void MainPluginEditor::requestDeckStemLoad (int deckIndex, int stemLaneIndex,
                                            const juce::File& file)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)
        || ! juce::isPositiveAndBelow (stemLaneIndex, DeckPlayer::numStemLanes)
        || ! file.existsAsFile())
        return;

    const bool replacing = processorRef.getDeckStemPath (deckIndex, stemLaneIndex).isNotEmpty()
                        || (stemLaneIndex == DeckPlayer::fullMixStem
                            && processorRef.getDeckPath (deckIndex).isNotEmpty());
    const bool playing = processorRef.parameters().getRawParameterValue (
        deckPrefix (deckIndex) + "Play")->load() > 0.5f;
    auto performLoad = [safe = juce::Component::SafePointer<MainPluginEditor> (this),
                        deckIndex, stemLaneIndex, file]
    {
        if (safe == nullptr) return;
        safe->processorRef.loadDeckStemFileAsync (deckIndex, stemLaneIndex, file);
        if (auto* wave = safe->deckWaves[(size_t) deckIndex].get())
        {
            if (stemLaneIndex == DeckPlayer::fullMixStem)
                wave->setFile (file);
            else
                wave->setStemFile (stemLaneIndex, file);
        }
    };

    if (! replacing || (! playing && ! processorRef.isMasterRecording()))
    {
        performLoad();
        return;
    }

    juce::PopupMenu confirm;
    confirm.addSectionHeader (processorRef.isMasterRecording()
        ? "Replacing this source changes the active take"
        : "This channel is currently playing");
    confirm.addItem (1, "Keep current source");
    confirm.addItem (2, "Replace source");
    confirm.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
        [performLoad] (int result) { if (result == 2) performLoad(); });
}

void MainPluginEditor::requestDeckClear (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks))
        return;

    const bool playing = processorRef.parameters().getRawParameterValue (
        deckPrefix (deckIndex) + "Play")->load() > 0.5f;
    auto clear = [safe = juce::Component::SafePointer<MainPluginEditor> (this), deckIndex]
    {
        if (safe == nullptr) return;
        safe->checkpointSessionUndo ("Clear " + stemdeck::channelLetterLabel (deckIndex));
        if (auto* play = safe->processorRef.parameters().getParameter (
                deckPrefix (deckIndex) + "Play"))
            play->setValueNotifyingHost (0.0f);
        safe->processorRef.clearDeck (deckIndex);
        safe->revealedEmptyDecks[(size_t) deckIndex] = false;
        if (auto* wave = safe->deckWaves[(size_t) deckIndex].get())
            wave->setFile (juce::File());
        safe->recordStatus.setText ("Cleared channel "
                                    + juce::String::charToString ((juce_wchar) ('A' + deckIndex)),
                                    juce::dontSendNotification);
    };

    if (! processorRef.isMasterRecording() && ! playing)
    {
        clear();
        return;
    }

    juce::PopupMenu confirm;
    confirm.addSectionHeader (processorRef.isMasterRecording()
        ? "Clearing now changes the active take"
        : "This channel is currently playing");
    confirm.addItem (1, "Keep channel");
    confirm.addItem (2, "Stop and clear channel");
    confirm.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
        [clear] (int result) { if (result == 2) clear(); });
}

void MainPluginEditor::requestChannelRemoval (int channelIndex)
{
    if (! juce::isPositiveAndBelow (channelIndex, processorRef.getNumChannels()))
        return;
    if (processorRef.isMasterRecording())
    {
        recordStatus.setText (processorRef.whyChannelCannotBeRemoved (channelIndex),
                              juce::dontSendNotification);
        return;
    }

    auto remove = [safe = juce::Component::SafePointer<MainPluginEditor> (this), channelIndex]
    {
        if (safe == nullptr)
            return;
        safe->checkpointSessionUndo ("Remove " + safe->processorRef.getChannelDisplayName (channelIndex));
        if (! safe->processorRef.removeChannel (channelIndex))
            return;
        safe->refreshChannelStrips();
        safe->refreshChannelButtons();
        safe->refreshFxScopes();
        safe->resized();
        safe->repaint();
    };

    bool playing = false;
    if (processorRef.getChannelType (channelIndex) == ChannelType::trackDeck
        && channelIndex < MainPluginProcessor::numDecks)
        playing = processorRef.parameters().getRawParameterValue (
            deckPrefix (channelIndex) + "Play")->load() > 0.5f;
    if (! playing)
    {
        remove();
        return;
    }

    juce::PopupMenu confirm;
    confirm.addSectionHeader ("This channel is currently playing");
    confirm.addItem (1, "Keep channel");
    confirm.addItem (2, "Stop and remove channel");
    confirm.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
        [remove] (int result) { if (result == 2) remove(); });
}

void MainPluginEditor::openPadChooser (int padIndex)
{
    padChooser.launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this),
         padIndex] (const juce::FileChooser& chooser)
        {
            if (safe == nullptr) return;
            const auto file = chooser.getResult();
            if (file.existsAsFile())
                safe->processorRef.loadPadFileAsync (padIndex, file);
        });
}

// ── The first song sets the project tempo ────────────────────────────────────
namespace
{
float rawParam (MainPluginProcessor& p, const juce::String& id, float fallback = 0.0f)
{
    const auto* v = p.parameters().getRawParameterValue (id);
    return v != nullptr ? v->load() : fallback;
}
constexpr float kDefaultProjectBpm = 120.0f;
}

void MainPluginEditor::noteSongLoadForTempo (int slot)
{
    auto& s = firstSongTempo;
    if (s.settled) return;
    bool another = s.slot >= 0 && s.slot != slot;          // a second song
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        another = another || (d != slot && processorRef.getDeckPath (d).isNotEmpty());
    const float now = rawParam (processorRef, "masterBpm", kDefaultProjectBpm);
    const bool untouched = std::abs (now - (s.wrote < 0.0f ? kDefaultProjectBpm : s.wrote)) < 0.0005f;
    const bool taken = processorRef.isMasterRecording() || processorRef.getLastArrangementFile() != juce::File();
    if (! untouched || taken) { s.settled = true; return; }
    // A second song dropped before the first one's tempo is known: the first still sets
    // it, once, and then it is left alone.
    if (another) { if (s.slot >= 0 && s.wrote < 0.0f) s.lastWrite = true; else s.settled = true; return; }
    s.slot = slot;
}

void MainPluginEditor::followFirstSongTempo()
{
    auto& s = firstSongTempo;
    if (s.settled || s.slot < 0) return;
    const float now = rawParam (processorRef, "masterBpm", kDefaultProjectBpm);
    bool settle = processorRef.isMasterRecording() || processorRef.getLastArrangementFile() != juce::File()
               || std::abs (now - (s.wrote < 0.0f ? kDefaultProjectBpm : s.wrote)) >= 0.0005f;   // the user set one
    for (int d = 0; d < MainPluginProcessor::numDecks && ! settle; ++d)
        settle = rawParam (processorRef, deckPrefix (d) + "Play") > 0.5f
              || (d != s.slot && processorRef.getDeckPath (d).isNotEmpty() && ! s.lastWrite);
    if (settle) { s.settled = true; return; }
    if (processorRef.getDeckPath (s.slot).isEmpty()) return;
    if (const auto stamp = processorRef.getDeckAnalysisStamp (s.slot); stamp != s.stamp)   // a new analysis: read it once
    {
        s.stamp = stamp;
        s.analysed = processorRef.getDeckAnalysis (s.slot).detectedBpm > 1.0;
    }
    if (! s.analysed) return;
    // The channel's own tempo, as sync reads it (the neural answer once it lands).
    const float song = std::round (rawParam (processorRef, deckPrefix (s.slot) + "Bpm") * 100.0f) / 100.0f;
    const float bpm = juce::jlimit (40.0f, 240.0f, song);
    if (std::abs (bpm - now) < 0.005f) return;
    if (auto* p = processorRef.parameters().getParameter ("masterBpm"))
    {
        p->setValueNotifyingHost (p->convertTo0to1 (bpm));
        s.wrote = rawParam (processorRef, "masterBpm", bpm);
    }
    if (s.lastWrite) s.settled = true;
}
