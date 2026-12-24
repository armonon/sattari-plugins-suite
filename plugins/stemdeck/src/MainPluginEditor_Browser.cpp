// MainPluginEditor — file browser and music library panel.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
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

void MainPluginEditor::setupFileBrowser()
{
    setupButton (toggleBrowserButton);
    toggleBrowserButton.setClickingTogglesState (true);
    toggleBrowserButton.onClick = [this] { toggleFileBrowser(); };
    addAndMakeVisible (toggleBrowserButton);

    setupButton (browserUpButton);
    browserUpButton.onClick = [this] { browserNavigateUp(); };
    addChildComponent (browserUpButton);

    setupButton (browserHomeButton);
    browserHomeButton.onClick = [this] { browserNavigateTo (juce::File::getSpecialLocation (juce::File::userMusicDirectory)); };
    addChildComponent (browserHomeButton);

    browserPathLabel.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.78f));
    browserPathLabel.setFont (juce::FontOptions (11.5f));
    browserPathLabel.setJustificationType (juce::Justification::centredLeft);
    addChildComponent (browserPathLabel);

    fileBrowser = std::make_unique<juce::FileTreeComponent> (browserContents);
    fileBrowser->addListener (this);
    fileBrowser->setDragAndDropDescription (stemdeck::drag::fileBrowserKind);
    fileBrowser->setColour (juce::TreeView::backgroundColourId, stemdeck::tokens::c (stemdeck::tokens::bgWell));
    fileBrowser->setColour (juce::TreeView::linesColourId, stemdeck::tokens::c (stemdeck::tokens::borderSubtle));
    fileBrowser->setColour (juce::DirectoryContentsDisplayComponent::highlightColourId,
                            stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.30f));
    fileBrowser->setColour (juce::DirectoryContentsDisplayComponent::textColourId,
                            stemdeck::tokens::c (stemdeck::tokens::fgPrimary).withAlpha (0.92f));
    addChildComponent (*fileBrowser);

    auto setupExploreLabel = [this] (juce::Label& label, const juce::String& text)
    {
        label.setText (text, juce::dontSendNotification);
        label.setFont (stemdeck::tokens::technical (9.0f, true));
        label.setColour (juce::Label::textColourId,
                         stemdeck::tokens::c (stemdeck::tokens::fgTertiary));
        label.setJustificationType (juce::Justification::centredLeft);
        addChildComponent (label);
    };
    setupExploreLabel (browserFilesLabel, u8 ("FILES \xc2\xb7 DRAG TO A CHANNEL, PAD, OR FINDER"));
    setupExploreLabel (browserPluginsLabel, u8 ("PLUGINS \xc2\xb7 DRAG TO A CHANNEL, STEM, OR FX RACK"));

    explorePluginSearch.setTextToShowWhenEmpty ("Search plugins", stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    explorePluginSearch.setColour (juce::TextEditor::backgroundColourId,
                                   stemdeck::tokens::c (stemdeck::tokens::bgControl));
    explorePluginSearch.setColour (juce::TextEditor::textColourId,
                                   stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
    explorePluginSearch.onTextChange = [this] { rebuildExplorePluginList(); };
    addChildComponent (explorePluginSearch);

    setupButton (explorePluginScanButton);
    explorePluginScanButton.getProperties().set ("buttonRole", "primary");
    explorePluginScanButton.setTooltip ("Scan the trusted Sattari plugin locations");
    explorePluginScanButton.onClick = [this] { runPluginHostScan(); };
    addChildComponent (explorePluginScanButton);

    explorePluginList.setModel (this);
    explorePluginList.setRowHeight (42);
    explorePluginList.setMultipleSelectionEnabled (false);
    explorePluginList.setColour (juce::ListBox::backgroundColourId,
                                 stemdeck::tokens::c (stemdeck::tokens::bgWell));
    explorePluginList.setColour (juce::ListBox::outlineColourId,
                                 stemdeck::tokens::c (stemdeck::tokens::borderSubtle));
    explorePluginList.setOutlineThickness (1);
    addChildComponent (explorePluginList);
    rebuildExplorePluginList();

    browserPathLabel.setText ("Open Files to browse audio", juce::dontSendNotification);
}

void MainPluginEditor::setupLibrary()
{
    setupButton (toggleLibraryButton);
    toggleLibraryButton.setClickingTogglesState (true);
    toggleLibraryButton.onClick = [this] { toggleLibrary(); };
    addAndMakeVisible (toggleLibraryButton);

    libraryView = std::make_unique<MusicLibraryView> (thumbnailFormatManager,
        processorRef.wrapperType != juce::AudioProcessor::wrapperType_Undefined || stemdeck::library::LibraryStore::isRedirected());
    libraryView->isBusy = [this]
    {
        // Playing or recording, anywhere: channels, session clips, Arrange, a preview.
        if (processorRef.isArrangementPlaying() || processorRef.getLibraryPreviewState().playing) return true;
        for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
            if (processorRef.isDeckAnalysisSwapHeld (d)) return true;
        return false;
    };
    libraryView->getPlayingSongs = [this]
    {
        std::vector<MusicLibraryView::PlayingSong> songs;
        const auto& params = processorRef.parameters();
        for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        {
            const auto path = processorRef.getDeckPath (d);
            const auto prefix = deckPrefix (d);
            if (path.isEmpty() || params.getRawParameterValue (prefix + "Play")->load() <= 0.5f) continue;
            songs.push_back ({ juce::File (path),
                stemdeck::keymatch::transposed (processorRef.getDeckTrackKey (d), processorRef.getDeckKeyMatchShift (d)
                    + juce::roundToInt (params.getRawParameterValue (prefix + "Pitch")->load())) });
        }
        return songs;
    };
    libraryView->onPutCueOnPad = [this] (const juce::File& song, const stemdeck::djimport::Cue& cue) { putSavedCueOnPad (song, cue); };
    libraryView->onUseLoop = [this] (const juce::File& song, const stemdeck::djimport::Loop& loop) { useSavedLoop (song, loop); };
    libraryView->onLoadFile = [this] (const juce::File& f) { fileDoubleClicked (f); };
    libraryView->onLoadDeck = [this] (const juce::File& file, int deck)
    {
        processorRef.stopLibraryPreview();
        requestDeckLoad (deck, file);
    };
    libraryView->onLoadQueuedFile = [this] (const juce::File& file,
                                            std::function<void(bool)> completion)
    {
        int target = -1;
        for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
            if (processorRef.getDeckPath (i).isEmpty()) { target = i; break; }

        if (target >= 0)
        {
            requestDeckLoad (target, file, std::move (completion));
            return;
        }

        juce::PopupMenu menu;
        menu.addSectionHeader ("Load Up Next into");
        for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
            menu.addItem (i + 1, "Channel " + juce::String::charToString ((juce_wchar) ('A' + i))
                                + "  " + juce::File (processorRef.getDeckPath (i)).getFileNameWithoutExtension());
        menu.addSeparator();
        menu.addItem (99, "Keep queue unchanged");
        stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (libraryView.get()),
            [safe = juce::Component::SafePointer<MainPluginEditor> (this), file,
             done = std::move (completion)] (int choice) mutable
            {
                if (safe == nullptr || choice <= 0 || choice >= 99)
                {
                    if (done) done (false);
                    return;
                }
                safe->requestDeckLoad (choice - 1, file, std::move (done));
            });
    };
    libraryView->onTogglePreview = [this] (const juce::File& f)
    {
        processorRef.toggleLibraryPreview (f);
    };
    libraryView->onStopPreview = [this]
    {
        processorRef.stopLibraryPreview();
    };
    libraryView->onSeekPreviewSeconds = [this] (double seconds)
    {
        processorRef.seekLibraryPreviewSeconds (seconds);
    };
    libraryView->getPreviewState = [this]
    {
        const auto state = processorRef.getLibraryPreviewState();
        MusicLibraryView::PreviewState viewState;
        viewState.file = state.file;
        viewState.loading = state.loading;
        viewState.playing = state.playing;
        viewState.failed = state.failed;
        viewState.routedToDedicatedCue = state.routedToDedicatedCue;
        viewState.positionSeconds = state.positionSeconds;
        viewState.durationSeconds = state.durationSeconds;
        return viewState;
    };
    // Set proposals are staged in the library. Loading is one transaction: inspect
    // every destination first, then show one safety decision instead of stacking up
    // to four independent popup menus over a live performance.
    libraryView->onLoadSet = [this] (const std::array<juce::File, 4>& set)
    {
        processorRef.stopLibraryPreview();

        juce::StringArray protectedDecks;
        for (int d = 0; d < (int) set.size(); ++d)
        {
            if (! set[(size_t) d].existsAsFile())
                continue;
            const bool occupied = processorRef.getDeckPath (d).isNotEmpty();
            const bool playing = processorRef.parameters().getRawParameterValue (
                deckPrefix (d) + "Play")->load() > 0.5f;
            if (occupied && (playing || processorRef.isMasterRecording()))
                protectedDecks.add ("Channel " + juce::String::charToString ((juce_wchar) ('A' + d)));
        }

        auto performSetLoad = [safe = juce::Component::SafePointer<MainPluginEditor> (this), set]
        {
            if (safe == nullptr) return;
            safe->checkpointSessionUndo ("Load prepared A-D set");
            for (int d = 0; d < (int) set.size(); ++d)
            {
                const auto& file = set[(size_t) d];
                if (! file.existsAsFile()) continue;
                if (auto* play = safe->processorRef.parameters().getParameter (
                        deckPrefix (d) + "Play"))
                    play->setValueNotifyingHost (0.0f);
                safe->processorRef.loadDeckFileAsync (d, file);
                if (auto* wave = safe->deckWaves[(size_t) d].get())
                    wave->setFile (file);
            }
            safe->setFocusedDeck (0);
            safe->recordStatus.setText ("Prepared set loaded onto channels A to D",
                                        juce::dontSendNotification);
        };

        if (protectedDecks.isEmpty())
        {
            performSetLoad();
            return;
        }

        juce::PopupMenu confirm;
        confirm.addSectionHeader (processorRef.isMasterRecording()
            ? "Loading this set changes the active take"
            : "These playing channels will be replaced");
        confirm.addItem (3, protectedDecks.joinIntoString (", "), false);
        confirm.addSeparator();
        confirm.addItem (1, "Keep the current live set");
        confirm.addItem (2, "Stop those channels and load A to D");
        stemdeck::inBlocksLook (confirm).showMenuAsync (
            juce::PopupMenu::Options().withTargetComponent (libraryView.get()),
            [performSetLoad] (int result) { if (result == 2) performSetLoad(); });
    };
    addChildComponent (*libraryView);
    libraryView->restorePersistedCrates();
}

void MainPluginEditor::toggleLibrary()
{
    libraryVisible = toggleLibraryButton.getToggleState();
    if (libraryVisible)
    {
        pianoRollButton.setToggleState (false, juce::dontSendNotification);
        fadeOverlay (pianoRoll, false);
        fadeOverlay (arrangementView, false);
        mixerButton.setToggleState (false, juce::dontSendNotification);
        fadeOverlay (mixerView, false);
        setSessionVisible (false);
    }
    if (! libraryVisible)
        processorRef.stopLibraryPreview();
    if (libraryView != nullptr)
    {
        libraryView->setVisible (libraryVisible);
        if (libraryVisible) libraryView->toFront (false);
    }

    // Library and the basic file browser share the left column — keep one open.
    if (libraryVisible && browserVisible)
    {
        browserVisible = false;
        toggleBrowserButton.setToggleState (false, juce::dontSendNotification);
        if (fileBrowser != nullptr)        fileBrowser->setVisible (false);
        browserUpButton.setVisible (false);
        browserHomeButton.setVisible (false);
        browserPathLabel.setVisible (false);
        browserFilesLabel.setVisible (false);
        browserPluginsLabel.setVisible (false);
        explorePluginSearch.setVisible (false);
        explorePluginScanButton.setVisible (false);
        explorePluginList.setVisible (false);
    }
    resized();
}

void MainPluginEditor::toggleFileBrowser()
{
    browserVisible = toggleBrowserButton.getToggleState();
    if (browserVisible && ! browserThread.isThreadRunning())
    {
        browserThread.startThread (juce::Thread::Priority::background);
        browserNavigateTo (juce::File::getSpecialLocation (juce::File::userMusicDirectory));
    }
    if (fileBrowser != nullptr)
        fileBrowser->setVisible (browserVisible);
    browserUpButton.setVisible (browserVisible);
    browserHomeButton.setVisible (browserVisible);
    browserPathLabel.setVisible (browserVisible);
    browserFilesLabel.setVisible (browserVisible);
    browserPluginsLabel.setVisible (browserVisible);
    explorePluginSearch.setVisible (browserVisible);
    explorePluginScanButton.setVisible (browserVisible);
    explorePluginList.setVisible (browserVisible);

    // Mutually exclusive with the library panel — they share the left column.
    if (browserVisible && libraryVisible)
    {
        libraryVisible = false;
        toggleLibraryButton.setToggleState (false, juce::dontSendNotification);
        if (libraryView != nullptr)
            libraryView->setVisible (false);
    }
    resized();
}

void MainPluginEditor::browserNavigateTo (const juce::File& folder)
{
    if (! folder.isDirectory())
        return;
    browserContents.setDirectory (folder, true, true);
    browserPathLabel.setText (folder.getFullPathName(), juce::dontSendNotification);
}

void MainPluginEditor::browserNavigateUp()
{
    const auto current = browserContents.getDirectory();
    auto parent = current.getParentDirectory();
    if (parent == current)
        return;
    browserNavigateTo (parent);
}

void MainPluginEditor::fileDoubleClicked (const juce::File& file)
{
    if (file.isDirectory())
    {
        browserNavigateTo (file);
        return;
    }
    if (! file.existsAsFile())
        return;

    int target = -1;
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
        if (processorRef.getDeckPath (i).isEmpty()) { target = i; break; }

    if (target >= 0)
    {
        requestDeckLoad (target, file);
        return;
    }

    juce::PopupMenu menu;
    menu.addSectionHeader (u8 ("Every channel is loaded \xe2\x80\x94 pick one to replace"));
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        const auto name = "Replace Channel " + juce::String::charToString ((juce_wchar) ('A' + i))
                        + " (" + juce::File (processorRef.getDeckPath (i)).getFileName() + ")";
        menu.addItem (i + 1, name);
    }
    menu.addSeparator();
    menu.addItem (99, "Cancel");
    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options(),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), file]
        (int choice)
        {
            if (safe == nullptr || choice <= 0 || choice >= 99) return;
            const int idx = choice - 1;
            safe->requestDeckLoad (idx, file);
        });
}

void MainPluginEditor::refreshUserPresets()
{
    userPresets.clear (juce::dontSendNotification);
    int id = 1;
    for (const auto& name : presetManager.userPresetNames())
        userPresets.addItem (name, id++);
}

void MainPluginEditor::saveCurrentAsUserPreset()
{
    const auto name = "User " + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    if (presetManager.saveUserPreset (name))
    {
        refreshUserPresets();
        userPresets.setText (name, juce::dontSendNotification);
    }
}
