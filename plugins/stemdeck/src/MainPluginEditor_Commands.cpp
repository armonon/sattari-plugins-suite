// MainPluginEditor — settings, command palette, keyboard shortcuts, quick inspector, mouse handling.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "MainPluginEditorInternal.h"
#include "ModelAvailability.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

void MainPluginEditor::showSettingsMenu()
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Settings");
    const bool standalone = processorRef.wrapperType == juce::AudioProcessor::wrapperType_Standalone
                         || processorRef.wrapperType == juce::AudioProcessor::wrapperType_Undefined;
    menu.addItem (12, standalone ? "Audio/MIDI setup..."
                                 : "Audio/MIDI setup is controlled by the host",
                  standalone, false);
    menu.addSeparator();
    menu.addItem (1, "Tools (project, timing, microphone, plug-ins)", true, advancedVisible);
    menu.addItem (2, "Showcase demo content (fake titles / waveforms / clips)", true, showcaseMode);
    menu.addSeparator();
    menu.addItem (3, "Re-sync motorized controllers", true, false);
    menu.addItem (4, "Create session snapshot", true, false);
    menu.addItem (5, "Restore latest snapshot", true, false);
    menu.addItem (6, "Repair missing media...", true, false);
    menu.addSeparator();
    menu.addItem (7, "Session History...", true, false);
    menu.addItem (8, "Export Center...", true, false);
    menu.addItem (9, "Diagnostics...", true, false);
    menu.addItem (10, "Welcome guide...", true, false);
    menu.addSeparator();
    menu.addItem (11, "Keyboard Shortcuts...", true, false);
    juce::Component::SafePointer<MainPluginEditor> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&settingsButton),
        [safe] (int choice)
        {
            if (safe == nullptr) return;
            if (choice == 12) safe->showAudioSettings();
            else if (choice == 1) { safe->advancedVisible = ! safe->advancedVisible; safe->advancedToggle.setToggleState (safe->advancedVisible, juce::dontSendNotification); safe->resized(); safe->repaint(); }
            else if (choice == 2) safe->setShowcaseMode (! safe->showcaseMode);
            else if (choice == 3) safe->processorRef.getMidiMapping().resyncFeedback();
            else if (choice == 4) safe->createSessionSnapshot();
            else if (choice == 5) safe->restoreLatestSnapshot();
            else if (choice == 6) safe->repairMissingMedia();
            else if (choice == 7) safe->showSessionHistory();
            else if (choice == 8) safe->showExportCenter();
            else if (choice == 9) safe->showDiagnostics();
            else if (choice == 10) safe->showOnboarding (true);
            else if (choice == 11) safe->showKeyboardShortcutMenu();
        });
}

void MainPluginEditor::showAudioSettings()
{
#if JucePlugin_Build_Standalone
    if (auto* holder = juce::StandalonePluginHolder::getInstance())
    {
        // JUCE's default standalone dialog caps input selection at the default
        // stereo layout. Expose the full interface while the processor accepts
        // up to 32 input channels and retains its stereo program output.
        auto selector = std::make_unique<juce::AudioDeviceSelectorComponent> (
            holder->deviceManager, 0, 32, 0, 4, true, true, false, false);
        selector->setSize (560, 520);
        juce::DialogWindow::LaunchOptions options;
        options.content.setOwned (selector.release());
        options.dialogTitle = "Audio / MIDI Setup — arm or monitor an input to enable capture";
        options.dialogBackgroundColour = stemdeck::tokens::c (stemdeck::tokens::bgPanel);
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = true;
        options.resizable = true;
        options.launchAsync();
        return;
    }
#endif
    juce::AlertWindow::showMessageBoxAsync (
        juce::AlertWindow::InfoIcon, "Audio/MIDI Setup",
        "This plug-in receives audio and MIDI configuration from its host. "
        "Open the host application's audio settings to change the output device or buffer size.");
}

std::vector<stemdeck::CommandPalette::Command> MainPluginEditor::buildCommandList() const
{
    using Command = stemdeck::CommandPalette::Command;
    std::vector<Command> commands {
        { 1,  "Open Sets",          "Search, prepare, and load your music",           "" },
        { 2,  "Open Perform",       "Channels, stems, cues and pads",       "" },
        { 4,  "Open Replay",        "Captured takes, clips, and export",              "" },
        { 3,  "Open Mixer",         "Detailed channel routing and metering",          "" },
        { 6,  "Open Session",       "Launch track sections on the bar, scene by scene", "" },
        { 68, "Stop All Clips",     "Stop every Session clip on the next quantum",    "" },
        { 5,  "Browse Audio Files", "Open the local audio-file browser",              "" },
        { 10, "Choose Track",       "Load audio onto the selected channel",               "" },
        { 11, "Create Stems",       "Split the selected channel into stems",    "" },
        { 12, focusMode ? "Exit Focus Mode" : "Enter Focus Mode",
                                      "Show only the selected channel",               "" },
        { 13, "Sync All Tempos",    "Match every channel to the master channel",             "" },
        { 14, "Sync All Keys",      "Harmonically match every channel",                   "" },
        { 15, processorRef.isMasterRecording() ? "Finish Recording" : "Start Recording",
                                      "Capture the master, channels, MIDI and your moves",         "" },
        { 16, "Save Project",       "Save the complete Songboard session",              "" },
        { 17, "Open Project",       "Restore a Songboard session",                      "" },
        { 18, "Inspect Focused Channel", "Details, preflight, and quick actions",          "" },
        { 19, "MIDI Learn",         "Map a controller to a Songboard action",            "" },
        { 20, "Scan Sattari FX",    "Refresh the safe curated plugin list",             "" },
        { 21, "Create Snapshot",    "Keep a timestamped restore point for this session", "" },
        { 22, "Restore Latest Snapshot", "Return to the newest named restore point",     "" },
        { 23, "Repair Missing Files", "Find and relink moved session audio by filename",  "" }
        ,{ 24, "Session History",     "Browse, annotate, restore, and remove restore points", "" }
        ,{ 25, "Export Center",       "Preflight and package the current session",       "" }
        ,{ 26, "Diagnostics",         "Copy a privacy-safe troubleshooting report",      "" }
        ,{ 27, "Welcome Guide",       "Review the four-step getting-started guide",      "" }
        ,{ 28, "Undo Session Change", "Undo a channel add, remove, or destructive clear", "" }
        ,{ 29, "Redo Session Change", "Redo the last session-level change",               "" }
        ,{ 30, "Keep Last 60 Seconds", "Recover master audio captured before Record was armed", "" }
        ,{ 31, "Previous Performance Take", "Open the previous captured take in Replay", "" }
        ,{ 32, "Next Performance Take", "Open the next captured take in Replay", "" }
        ,{ 33, "Next Live Source", "Move performance focus to the next source", "" }
        ,{ 34, "Play Focused Source", "Start or stop the selected channel", "" }
        ,{ 35, "Play All Sources", "Start or stop every loaded channel", "" }
        ,{ 36, masterFocused ? "Close Master Detail" : "Open Master Detail",
               "Show output routing, stems, effects and safety", "" }
        ,{ 37, "Add Live Source", "Add a track, microphone, guitar/line input, or instrument", "" }
        ,{ 38, "Set 8-Bar Loop", "Create and engage an eight-bar loop on the selected channel", "" }
        ,{ 39, "Load Track into Channel A", "Choose audio for Channel A", "" }
        ,{ 40, "Load Track into Channel B", "Choose audio for Channel B", "" }
        ,{ 41, "Load Track into Channel C", "Choose audio for Channel C", "" }
        ,{ 42, "Load Track into Channel D", "Choose audio for Channel D", "" }
        ,{ 43, "Match Focused Channel Tempo", "Synchronize the selected channel to the project tempo", "" }
        ,{ 44, "Match Focused Channel Key", "Harmonically match the selected channel to the tempo leader", "" }
        ,{ 45, "Open Master Limiter", "Open master output, effects, and limiter controls", "" }
        ,{ 46, "Export Set", "Open export preflight and packaging", "" }
        ,{ 47, processorRef.isPerformanceSafeMode() ? "Disable Performance Safe Mode" : "Enable Performance Safe Mode",
               "Emergency dry path without stopping transports", "" }
        ,{ 48, "Keyboard Shortcuts", "Review or remap every computer-key action", "" }
        ,{ 49, "Duplicate Selected Clip", "Duplicate the selected Replay clip", "" }
        ,{ 50, "Enable or Disable Clip", "Toggle the selected Replay clip", "" }
        ,{ 51, "Play Replay", "Start or stop arrangement playback", "" }
        ,{ 52, "Toggle Automation Lanes", "Show or hide Replay automation", "" }
        ,{ 53, "Toggle Razor Tool", "Enable or disable split-on-click editing", "" }
        ,{ 54, "Toggle Replay Follow", "Keep the playhead in view during playback", "" }
        ,{ 55, "Fit Replay to Window", "Zoom to the complete arrangement", "" }
        ,{ 56, "Command Search", "Search and run every Songboard action", "" }
        ,{ 57, "Restore Sound", "Reset gains, EQ, routing and inserts to a safe audible path", "" }
        ,{ 58, "Audio/MIDI Setup", "Choose the standalone output device and buffer size", "" }
        ,{ 59, processorRef.isMasterMonitorMono() ? "Disable Monitor Mono" : "Enable Monitor Mono",
               "Audition stereo compatibility without changing capture or export", "" }
        ,{ 60, processorRef.isMasterMonitorDim() ? "Disable Monitor Dim" : "Enable Monitor Dim",
               "Lower the control-room output by 12 dB without changing the master", "" }
        ,{ 61, processorRef.isMasterMonitorMute() ? "Unmute Monitor" : "Mute Monitor",
               "Silence monitoring while recording and retrospective capture continue", "" }
        ,{ 62, "Reset Master Metering", "Restart integrated loudness and stereo-image analysis", "" }
        ,{ 63, "Open Performance Flow", "Transitions, adaptive FX, looper, rehearsal and continuity", "" }
        ,{ 64, "Capture 4-Bar Live Loop", "Capture the complete performance bus on the next bar", "" }
        ,{ 65, "Play or Stop Live Loop", "Toggle the captured performance loop", "" }
        ,{ 66, "Toggle Live Loop Overdub", "Layer the current performance into the live loop", "" }
        ,{ 67, "Clear Live Loop", "Release the current performance loop", "" }
    };

    for (int pad = 0; pad < PadBank::numPads; ++pad)
        commands.push_back ({ 101 + pad, "Trigger Pad " + juce::String (pad + 1),
                              "Play performance pad " + juce::String (pad + 1), "" });
    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
    {
        const auto deckName = deckLabel (deck);
        commands.push_back ({ 200 + deck * 16, deckName + " Play",
                              "Start or stop this channel", "" });
        commands.push_back ({ 201 + deck * 16, deckName + " Cue",
                              "Jump to this channel's main cue", "" });
        commands.push_back ({ 202 + deck * 16, deckName + " Loop",
                              "Turn this channel's loop on or off", "" });
        for (int cue = 0; cue < MainPluginProcessor::numHotCues; ++cue)
            commands.push_back ({ 203 + deck * 16 + cue,
                                  deckName + " Hot Cue " + juce::String (cue + 1),
                                  "Set or jump to this cue", "" });
    }

    for (auto& command : commands)
        command.shortcut = keyboardShortcuts.descriptionFor (command.id);
    return commands;
}

juce::String MainPluginEditor::commandTitle (int commandId) const
{
    for (const auto& command : buildCommandList())
        if (command.id == commandId)
            return command.title;
    return "Command " + juce::String (commandId);
}

void MainPluginEditor::showCommandPalette()
{
    auto commands = buildCommandList();

    auto panel = std::make_unique<stemdeck::CommandPalette> (std::move (commands));
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    panelPtr->onDismiss = [panelPtr]
    {
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
    };
    panelPtr->onInvoke = [safe, panelPtr] (int id)
    {
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
        juce::MessageManager::callAsync ([safe, id]
        {
            if (safe != nullptr)
                safe->performCommand (id);
        });
    };
    panelPtr->onAssignShortcut = [safe, panelPtr] (int id)
    {
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
        juce::MessageManager::callAsync ([safe, id]
        {
            if (safe != nullptr) safe->beginShortcutCapture (id);
        });
    };

    const auto anchor = commandButton.isVisible() && ! commandButton.getBounds().isEmpty()
                      ? commandButton.getBounds()
                      : getLocalBounds().withSizeKeepingCentre (80, 30);
    juce::CallOutBox::launchAsynchronously (std::move (panel), anchor, this);
}

void MainPluginEditor::showKeyboardShortcutMenu()
{
    juce::PopupMenu menu, global, perform, replay, padCommands;
    for (const auto& command : buildCommandList())
    {
        if (command.id == 48) continue;
        auto label = command.title;
        if (command.shortcut.isNotEmpty()) label += "    " + command.shortcut;
        auto* group = &global;
        const auto scope = keyboardShortcuts.scopeFor (command.id);
        if (command.id >= 101 && command.id < 200) group = &padCommands;
        else if (scope == stemdeck::KeyboardShortcutManager::Scope::perform) group = &perform;
        else if (scope == stemdeck::KeyboardShortcutManager::Scope::replay) group = &replay;
        group->addItem (command.id, label);
    }
    menu.addSectionHeader ("Keyboard Shortcuts");
    menu.addSubMenu ("Global", global);
    menu.addSubMenu ("Perform", perform);
    menu.addSubMenu ("Replay", replay);
    menu.addSubMenu ("Performance Pads", padCommands);
    menu.addSeparator();
    menu.addItem (9001, "Restore All Defaults");

    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&settingsButton),
        [safe] (int result)
        {
            if (safe == nullptr || result == 0) return;
            if (result == 9001)
            {
                safe->keyboardShortcuts.resetAll();
                safe->recordStatus.setText ("Keyboard shortcuts restored to defaults",
                                            juce::dontSendNotification);
                return;
            }
            safe->beginShortcutCapture (result);
        });
}

void MainPluginEditor::beginShortcutCapture (int commandId, juce::Component* anchor)
{
    auto panel = std::make_unique<stemdeck::ShortcutCapturePanel> (commandTitle (commandId));
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    const auto dismiss = [panelPtr]
    {
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
    };
    panelPtr->onCancel = dismiss;
    panelPtr->onClear = [safe, commandId, dismiss]
    {
        dismiss();
        if (safe == nullptr) return;
        safe->keyboardShortcuts.clear (commandId);
        safe->recordStatus.setText (safe->commandTitle (commandId) + " shortcut removed",
                                    juce::dontSendNotification);
    };
    panelPtr->onCapture = [safe, commandId, dismiss] (juce::KeyPress key)
    {
        dismiss();
        if (safe == nullptr) return;
        if (stemdeck::KeyboardShortcutManager::isReservedBySystem (key))
        {
            safe->recordStatus.setText ("That shortcut is reserved by macOS",
                                        juce::dontSendNotification);
            return;
        }
        const int conflict = safe->keyboardShortcuts.conflictFor (commandId, key);
        if (conflict == 0)
        {
            safe->keyboardShortcuts.assign (commandId, key, false);
            safe->recordStatus.setText (safe->commandTitle (commandId) + "  ·  "
                                         + key.getTextDescriptionWithIcons(),
                                        juce::dontSendNotification);
            return;
        }

        const auto incoming = safe->commandTitle (commandId);
        const auto existing = safe->commandTitle (conflict);
        juce::AlertWindow::showOkCancelBox (
            juce::MessageBoxIconType::QuestionIcon,
            "Replace shortcut?",
            key.getTextDescriptionWithIcons() + " is assigned to “" + existing
                + "”. Replace it with “" + incoming + "”?",
            "Replace", "Cancel", nullptr,
            juce::ModalCallbackFunction::create ([safe, commandId, key] (int result)
            {
                if (safe == nullptr || result == 0) return;
                safe->keyboardShortcuts.assign (commandId, key, true);
                safe->recordStatus.setText (safe->commandTitle (commandId) + "  ·  "
                                             + key.getTextDescriptionWithIcons(),
                                            juce::dontSendNotification);
            }));
    };

    auto target = anchor != nullptr ? getLocalArea (anchor, anchor->getLocalBounds())
                                    : settingsButton.getBounds();
    if (target.isEmpty()) target = getLocalBounds().withSizeKeepingCentre (80, 30);
    juce::CallOutBox::launchAsynchronously (std::move (panel), target, this);
}

void MainPluginEditor::showQuickInspector()
{
    auto panel = std::make_unique<stemdeck::QuickInspector>();
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);

    const auto path = processorRef.getDeckPath (focusedDeck);
    const auto analysis = processorRef.getDeckActiveAnalysis (focusedDeck);
    stemdeck::QuickInspector::State state;
    state.deckName = stemdeck::channelLetterLabel (focusedDeck);
    state.trackName = path.isNotEmpty() ? juce::File (path).getFileNameWithoutExtension()
                                        : juce::String();
    state.source = path.isNotEmpty() ? juce::File (path).getParentDirectory().getFileName()
                                     : "Drop audio or choose a track";
    state.tempo = analysis.detectedBpm > 1.0f ? juce::String (analysis.detectedBpm, 1) + " BPM"
                                              : u8 ("\xe2\x80\x94");
    state.musicalKey = analysis.hasKey() ? analysis.keyName() : u8 ("\xe2\x80\x94");
    state.analysis = path.isEmpty() ? "Waiting for audio"
                   : juce::String (analysis.keySource == TrackAnalysis::Source::neural
                                      ? "Neural" : "DSP")
                         + u8 (" \xe2\x80\xa2 version ") + juce::String ((int) analysis.analysisVersion);
    state.loaded = path.isNotEmpty();
    state.playing = processorRef.parameters().getRawParameterValue (
                        deckPrefix (focusedDeck) + "Play")->load() > 0.5f;
    if (state.playing)
        state.analysis = u8 ("Playing \xe2\x80\xa2 ") + state.analysis;
    state.focusMode = focusMode;
    state.audioStatus = juce::String (processorRef.getRecordingSampleRate() / 1000.0, 1)
                      + u8 (" kHz \xe2\x80\xa2 ") + juce::String (processorRef.getRecordingBlockSize())
                      + " samples";
    const auto music = juce::File::getSpecialLocation (juce::File::userMusicDirectory);
    const auto freeGb = (double) music.getBytesFreeOnVolume() / (1024.0 * 1024.0 * 1024.0);
    state.storageStatus = freeGb > 0.0 ? juce::String (freeGb, 1) + " GB recording space"
                                      : "Storage status unavailable";
    state.midiStatus = processorRef.hasMidiBindings() ? "MIDI controller linked"
                                                       : u8 ("MIDI ready \xe2\x80\xa2 no mappings");
    state.captureStatus = "Intent capture "
                        + juce::String (processorRef.getIntentCaptureCoverage()) + "/"
                        + juce::String (processorRef.getIntentCaptureTargetCount());
    panelPtr->setState (std::move (state));

    const auto dismissInspector = [panelPtr]
    {
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
    };
    panelPtr->onToggleFocus = [safe, dismissInspector]
    {
        dismissInspector();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->setFocusMode (! safe->focusMode);
        });
    };
    panelPtr->onLoad  = [safe, dismissInspector]
    {
        dismissInspector();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->openDeckChooser (safe->focusedDeck);
        });
    };
    panelPtr->onSplit = [safe, dismissInspector]
    {
        dismissInspector();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr)
                safe->requestStems (safe->focusedDeck);
        });
    };
    panelPtr->onSync = [safe, dismissInspector]
    {
        dismissInspector();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) { safe->syncBpmAll(); safe->syncKeyAll(); }
        });
    };
    panelPtr->onClear = [safe, dismissInspector]
    {
        dismissInspector();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->requestDeckClear (safe->focusedDeck);
        });
    };

    const auto anchor = inspectorButton.isVisible() && ! inspectorButton.getBounds().isEmpty()
                      ? inspectorButton.getBounds()
                      : getLocalBounds().withSizeKeepingCentre (80, 30);
    juce::CallOutBox::launchAsynchronously (std::move (panel), anchor, this);
}

// Ask for AI stems, or say why there are none to get.
void MainPluginEditor::requestStems (int deckIndex)
{
    const auto stems = processorRef.getDeckStemReadiness (deckIndex);
    if (stems.sourcePlayable && ! stems.canPrepare)
        recordStatus.setText (stemdeck::noAiStemsWords() + " Using the quick stems.", juce::dontSendNotification);
    else
        processorRef.requestDeckAiStemsAsync (deckIndex);
}

void MainPluginEditor::performCommand (int commandId)
{
    switch (commandId)
    {
        case 1:  selectPrimarySurface (PrimarySurface::library); break;
        case 2:  selectPrimarySurface (PrimarySurface::perform); break;
        case 3:  selectPrimarySurface (PrimarySurface::mixer); break;
        case 4:  selectPrimarySurface (PrimarySurface::arranger); break;
        case 5:  selectPrimarySurface (PrimarySurface::files); break;
        case 6:  selectPrimarySurface (PrimarySurface::session); break;
        case 10: openDeckChooser (focusedDeck); break;
        case 11: requestStems (focusedDeck); break;
        case 12: setFocusMode (! focusMode); break;
        case 13: syncBpmAll(); break;
        case 14: syncKeyAll(); break;
        case 15: toggleRecording(); break;
        case 16: saveProject(); break;
        case 17: loadProject(); break;
        case 18: showQuickInspector(); break;
        case 19: updateMidiLearnUI(); break;
        case 20: runPluginHostScan(); break;
        case 21: createSessionSnapshot(); break;
        case 22: restoreLatestSnapshot(); break;
        case 23: repairMissingMedia(); break;
        case 24: showSessionHistory(); break;
        case 25: showExportCenter(); break;
        case 26: showDiagnostics(); break;
        case 27: showOnboarding (true); break;
        case 28:
            if (pianoRollButton.getToggleState() && arrangementView.canUndo()) arrangementView.undo();
            else undoSessionAction();
            break;
        case 29:
            if (pianoRollButton.getToggleState() && arrangementView.canRedo()) arrangementView.redo();
            else redoSessionAction();
            break;
        case 30: keepRetrospectiveAudio(); break;
        case 31: selectPerformanceTake (-1); break;
        case 32: selectPerformanceTake (1); break;
        case 33: cycleFocusedSource (1); break;
        case 34: toggleFocusedSourcePlayback(); break;
        case 35: masterPlayButton.triggerClick(); break;
        case 36:
            selectPrimarySurface (PrimarySurface::perform);
            masterFocused = ! masterFocused;
            if (masterFocused) focusMode = false;
            resized();
            repaint();
            break;
        case 37: showAddChannelMenu (nullptr); break;
        case 38:
        {
            const int deck = juce::jlimit (0, MainPluginProcessor::numDecks - 1, focusedDeck);
            const double bpm = juce::jmax (1.0, deckControls[(size_t) deck].bpm.getValue());
            const double start = processorRef.getDeckPlayheadSeconds (deck);
            stripLoopBeats[(size_t) deck] = 32.0; // eight 4/4 bars
            processorRef.setDeckLoopSeconds (deck, start, start + 32.0 * 60.0 / bpm);
            processorRef.setDeckLoopActive (deck, true);
            setDeckToolTab (deck, DeckControls::TabLoop);
            break;
        }
        case 39: openDeckChooser (0); break;
        case 40: openDeckChooser (1); break;
        case 41: openDeckChooser (2); break;
        case 42: openDeckChooser (3); break;
        case 43:
        {
            if (auto* p = processorRef.parameters().getParameter (
                    deckPrefix (focusedDeck) + "Sync"))
                p->setValueNotifyingHost (1.0f);
            break;
        }
        case 44:
        {
            // Mode-aware (KeyMatch.h): relative major/minor need no shift, and
            // Harmonic picks the cheapest compatible key (never > 2 st).
            if (! processorRef.engageDeckKeyMatch (focusedDeck, masterDeckIndex))
            {
                recordStatus.setText ("No key detected yet - analyze a track before matching key",
                                      juce::dontSendNotification);
                break;
            }
            const int shift = processorRef.getDeckKeyMatchShift (focusedDeck);
            recordStatus.setText (stemdeck::channelLetterLabel (focusedDeck) + " key-matched to the project key "
                                    + stemdeck::keymatch::keyName (processorRef.getProjectKey())
                                    + " (" + (shift >= 0 ? "+" : "") + juce::String (shift) + " st)",
                                  juce::dontSendNotification);
            break;
        }
        case 45:
            selectPrimarySurface (PrimarySurface::perform);
            advancedVisible = true;
            advancedToggle.setToggleState (true, juce::dontSendNotification);
            resized(); repaint();
            break;
        case 46: showExportCenter(); break;
        case 47:
            processorRef.setPerformanceSafeMode (! processorRef.isPerformanceSafeMode());
            break;
        case 48: showKeyboardShortcutMenu(); break;
        case 49: arrangementView.duplicateSelectedClip(); break;
        case 50: arrangementView.toggleSelectedClipActive(); break;
        case 51: toggleArrangementPlayback(); break;
        case 52:
        {
            const bool shouldShow = ! arrangementView.hasVisibleAutomation();
            arrangementView.setAllAutomationVisible (shouldShow);
            arrAutomationButton.setToggleState (shouldShow, juce::dontSendNotification);
            break;
        }
        case 53:
        {
            const bool shouldSplit = ! arrangementView.isRazorMode();
            arrangementView.setRazorMode (shouldSplit);
            razorButton.setToggleState (shouldSplit, juce::dontSendNotification);
            break;
        }
        case 54: arrFollowButton.triggerClick(); break;
        case 55: arrangementView.zoomToFit(); break;
        case 56: showCommandPalette(); break;
        case 57: resetOutputButton.triggerClick(); break;
        case 58: showAudioSettings(); break;
        case 59: monitorMonoButton.triggerClick(); break;
        case 60: monitorDimButton.triggerClick(); break;
        case 61: monitorMuteButton.triggerClick(); break;
        case 62: resetMetersButton.triggerClick(); break;
        case 63: showPerformanceFlow(); break;
        case 64: processorRef.requestLiveLoopCapture (4); break;
        case 65: processorRef.toggleLiveLoopPlayback(); break;
        case 66: processorRef.toggleLiveLoopOverdub(); break;
        case 67: processorRef.clearLiveLoop(); break;
        case 68: processorRef.stopAllSessionClips(); break;
        default: break;
    }

    if (commandId >= 101 && commandId < 101 + PadBank::numPads)
        processorRef.triggerPad (commandId - 101);
    if (commandId >= 200 && commandId < 200 + MainPluginProcessor::numDecks * 16)
    {
        const int deck = (commandId - 200) / 16;
        const int action = (commandId - 200) % 16;
        if (! juce::isPositiveAndBelow (deck, MainPluginProcessor::numDecks)) return;
        const auto prefix = deckPrefix (deck);
        if (action == 0)
        {
            if (auto* play = processorRef.parameters().getParameter (prefix + "Play"))
                play->setValueNotifyingHost (play->getValue() > 0.5f ? 0.0f : 1.0f);
        }
        else if (action == 1)
        {
            double cue = processorRef.getHotCue (deck, 0);
            if (cue < 0.0)
            {
                cue = processorRef.getDeckPlayheadSeconds (deck);
                processorRef.setHotCue (deck, 0, cue);
            }
            processorRef.seekDeckSeconds (deck, cue);
        }
        else if (action == 2)
        {
            const bool active = processorRef.isDeckLoopActive (deck);
            if (active)
                processorRef.setDeckLoopActive (deck, false);
            else
            {
                const double bpm = juce::jmax (1.0, deckControls[(size_t) deck].bpm.getValue());
                const double start = processorRef.getDeckPlayheadSeconds (deck);
                processorRef.setDeckLoopSeconds (deck, start, start + 4.0 * 60.0 / bpm);
                processorRef.setDeckLoopActive (deck, true);
            }
        }
        else if (action >= 3 && action < 3 + MainPluginProcessor::numHotCues)
        {
            const int cueIndex = action - 3;
            const double cue = processorRef.getHotCue (deck, cueIndex);
            if (cue >= 0.0) processorRef.seekDeckSeconds (deck, cue);
            else processorRef.setHotCue (deck, cueIndex,
                                         processorRef.getDeckPlayheadSeconds (deck));
        }
    }
}

void MainPluginEditor::setFocusMode (bool enabled)
{
    if (enabled)
        focusedDeck = juce::jlimit (0, juce::jmax (0, processorRef.getNumTrackDecks() - 1),
                                    focusedDeck);
    focusMode = enabled;
    focusModeButton.setToggleState (enabled, juce::dontSendNotification);
    focusModeButton.setButtonText (enabled ? "Exit Focus" : "Focus");
    recordStatus.setText (
        enabled ? stemdeck::channelLetterLabel (focusedDeck) + u8 (" focus \xe2\x80\xa2 other channels remain audible")
                : u8 ("Focus mode off \xe2\x80\xa2 all channels visible"),
        juce::dontSendNotification);
    resized();
    repaint();
}

void MainPluginEditor::setMasterDeck (int deckIndex)
{
    if (juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks) && deckIndex != masterDeckIndex)
    {
        masterDeckIndex = deckIndex;
        masterDeckButton.setButtonText (
            "Tempo Lead " + juce::String::charToString ((juce_wchar) ('A' + deckIndex)));
        recordStatus.setText ("Channel " + juce::String::charToString ((juce_wchar) ('A' + deckIndex))
                              + " now leads tempo/key sync (audio routing is unchanged)",
                              juce::dontSendNotification);
        repaint();
    }
}

void MainPluginEditor::mouseDown (const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu() && e.eventComponent != nullptr)
    {
        const auto type = e.eventComponent->getProperties()["stemdeckMidiTargetType"].toString();
        const auto target = e.eventComponent->getProperties()["stemdeckMidiTarget"].toString();
        if (type.isNotEmpty() && target.isNotEmpty())
        {
            showMidiTargetContextMenu (type, target, e.eventComponent);
            return;
        }
    }
    // Child controls register this editor only for the contextual learn gesture.
    // Their ordinary clicks remain owned by the child and must not be interpreted
    // as coordinates in the editor's painted deck regions.
    if (e.eventComponent != this)
        return;

    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
        if (deckCollapsedBounds[(size_t) i].contains (e.getPosition()))
        {
            setFocusedDeck (i);
            return;
        }

    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
        if (deckBadgeBounds[(size_t) i].contains (e.getPosition()))
        {
            setMasterDeck (i);
            return;
        }

    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        if (deckSyncChipBounds[(size_t) i].contains (e.getPosition()))
        {
            auto& params = processorRef.parameters();
            if (auto* sync = params.getParameter (deckPrefix (i) + "Sync"))
            {
                const bool next = sync->getValue() < 0.5f;
                sync->setValueNotifyingHost (next ? 1.0f : 0.0f);
                if (next)
                    if (auto* global = params.getParameter ("beatSync"))
                        global->setValueNotifyingHost (1.0f);
            }
            repaint (deckSyncChipBounds[(size_t) i]);
            return;
        }
        if (deckBpmChipBounds[(size_t) i].contains (e.getPosition()))
        {
            bpmDragDeck    = i;
            bpmDragStartY  = e.getPosition().y;
            bpmDragStartVal = (double) deckControls[(size_t) i].bpm.getValue();
            return;
        }
        if (deckKeyChipBounds[(size_t) i].contains (e.getPosition()))
        {
            showKeyMenuForDeck (i);
            return;
        }
        if (deckMatchChipBounds[(size_t) i].contains (e.getPosition()))
        {
            // Tap toggles Harmonic match; right-click offers the full choice.
            if (e.mods.isPopupMenu())
                showKeyMenuForDeck (i);
            else if (processorRef.getDeckKeyMatchMode (i) != stemdeck::keymatch::Mode::off)
                processorRef.setDeckKeyMatchMode (i, stemdeck::keymatch::Mode::off);
            else if (! processorRef.engageDeckKeyMatch (i, masterDeckIndex))
                recordStatus.setText ("No key detected yet - nothing to match", juce::dontSendNotification);
            repaint (deckHeaderBounds[(size_t) i]);
            return;
        }
    }

    // Console deck meters: click to cycle this deck's crossfader assignment
    // (A/C side -> Center -> B/D side), mirrored to the deck's Ctr/A/B buttons.
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        if (deckMeterBounds[(size_t) d].contains (e.getPosition()))
        {
            const int next = (processorRef.getDeckCfSide (d) + 1) % 3;
            processorRef.setDeckCfSide (d, next);
            for (int ss = 0; ss < 3; ++ss)
                deckControls[(size_t) d].cfSideBtns[(size_t) ss].setToggleState (ss == next, juce::dontSendNotification);
            repaint();
            return;
        }

    if (! addChannelTileBounds.isEmpty() && addChannelTileBounds.contains (e.getPosition()))
    {
        showAddChannelMenu (nullptr);
        return;
    }

    // Focus follows the user's hands: clicking a deck panel focuses that deck.
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
        if (deckPanelBounds[(size_t) i].contains (e.getPosition()))
        {
            setFocusedDeck (i);
            return;
        }
}

void MainPluginEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (bpmDragDeck >= 0)   // vertical drag on a BPM chip = nudge tempo
        setDeckBpm (bpmDragDeck, bpmDragStartVal + (double) (bpmDragStartY - e.getPosition().y) * 0.25);
}

void MainPluginEditor::mouseUp (const juce::MouseEvent&)
{
    bpmDragDeck = -1;   // disarm so later, unrelated drags don't keep nudging tempo
}

void MainPluginEditor::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
        if (deckBpmChipBounds[(size_t) i].contains (e.getPosition()))
        {
            setDeckBpm (i, (double) deckControls[(size_t) i].bpm.getValue() + wheel.deltaY * 20.0);
            return;
        }

}
