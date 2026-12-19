#include "MusicLibraryView.h"
#include "LayoutStack.h"
#include <sattari_audio_core/SattariBranding.h>

namespace
{
inline juce::String u8 (const char* s) { return juce::String (juce::CharPointer_UTF8 (s)); }

juce::String formatLength (double seconds)
{
    if (seconds <= 0.0) return "--:--";
    const int total = (int) std::round (seconds);
    return juce::String (total / 60) + ":" + juce::String (total % 60).paddedLeft ('0', 2);
}

// Camelot numbers indexed by pitch class (0=C .. 11=B)
const int kMajorCamelot[12] = { 8, 3, 10, 5, 12, 7, 2, 9, 4, 11, 6, 1 };
const int kMinorCamelot[12] = { 5, 12, 7, 2, 9, 4, 11, 6, 1, 8, 3, 10 };
}

MusicLibraryView::MusicLibraryView (juce::AudioFormatManager&, bool keepOnDiskIn) : keepOnDisk (keepOnDiskIn)
{
    using namespace stemdeck;
    table.setColour (juce::TableListBox::backgroundColourId, tokens::c (tokens::bgWell));
    table.setColour (juce::TableListBox::outlineColourId, juce::Colours::transparentBlack);
    table.setMultipleSelectionEnabled (true);
    table.setRowHeight (38);
    table.setHeaderHeight (34);
    auto& header = table.getHeader();
    header.addColumn ("#",      colIndex,  34,  28,  48,  juce::TableHeaderComponent::notResizableOrSortable);
    header.addColumn ("Title",  colTitle,  150, 100, 600, juce::TableHeaderComponent::defaultFlags);
    header.addColumn ("Artist", colArtist, 130,  80, 400, juce::TableHeaderComponent::defaultFlags);
    header.addColumn ("BPM",    colBpm,     52,  44,  80, juce::TableHeaderComponent::defaultFlags);
    header.addColumn ("Key",    colKey,     65,  54, 100, juce::TableHeaderComponent::defaultFlags);
    header.addColumn ("Length", colLength,  58,  50,  90, juce::TableHeaderComponent::defaultFlags);
    header.addColumn ("Status", colStatus,  72,  64, 120, juce::TableHeaderComponent::defaultFlags);
    header.setSortColumnId (colTitle, true);
    header.setStretchToFitActive (true);
    addAndMakeVisible (table);

    searchBox.setTextToShowWhenEmpty (u8 ("Search title, artist, album, genre, comment\xe2\x80\xa6"), tokens::c (tokens::fgMuted));
    searchBox.setColour (juce::TextEditor::backgroundColourId, tokens::c (tokens::bgControl));
    searchBox.setColour (juce::TextEditor::textColourId, tokens::c (tokens::fgPrimary));
    searchBox.setTooltip ("Every word has to match. A tempo such as 128 or a key such as 8A works too");
    searchBox.onTextChange = [this]
    {
        filterText = searchBox.getText().trim().toLowerCase();
        rebuildView();
    };
    addAndMakeVisible (searchBox);

    smartFilter.addItem ("No filter", 1);
    smartFilter.addItem ("Ready", 2);
    smartFilter.addItem ("Still being read", 3);
    smartFilter.addItem ("Missing", 4);
    smartFilter.addItem ("Played lately", 5);
    smartFilter.addItem ("Minor keys", 6);
    smartFilter.addItem ("Major keys", 7);
    smartFilter.addItem ("60-100 BPM", 8);
    smartFilter.addItem ("100-130 BPM", 9);
    smartFilter.addItem ("130+ BPM", 10);
    smartFilter.addItem ("Favourites", 11);
    smartFilter.addItem ("4 or 5 stars", 12);
    smartFilter.addItem ("Duplicates", 13);
    smartFilter.addItem ("Not ready yet", 14);
    smartFilter.addItem ("Hidden copies", 15);
    smartFilter.setTooltip ("Show only some of the songs: by state, key, tempo, rating, or copies of the same song");
    smartFilter.setSelectedId (1, juce::dontSendNotification);
    smartFilter.onChange = [this]
    {
        smartFilterId = smartFilter.getSelectedId();
        rebuildView();
    };
    addAndMakeVisible (smartFilter);

    crateSelector.addItem ("All songs", 1);
    crateSelector.setSelectedId (1, juce::dontSendNotification);
    crateSelector.setTooltip ("Show every song, one folder, a crate or a smart crate");
    crateSelector.onChange = [this]
    {
        if (editingRules) closeRules (false);
        removeFolderButton.setEnabled (crateSelector.getSelectedId() > 1);
        refreshSmartCrateButton();
        rebuildView();
    };
    addAndMakeVisible (crateSelector);

    promptBox.setTextToShowWhenEmpty (u8 ("Describe a set: \"dark, 124 BPM, A minor\"\xe2\x80\xa6"),
                                      tokens::c (tokens::fgMuted));
    promptBox.setColour (juce::TextEditor::backgroundColourId, tokens::c (tokens::bgControl));
    promptBox.setColour (juce::TextEditor::textColourId, tokens::c (tokens::fgPrimary));
    promptBox.onReturnKey = [this] { buildSetFromPrompt (promptBox.getText()); };
    addAndMakeVisible (promptBox);

    buildSetButton.onClick = [this] { buildSetFromPrompt (promptBox.getText()); };
    addAndMakeVisible (buildSetButton);

    bpmKeyArrangeButton.setTooltip (
        "Suggest four tracks, one per channel, ordered by tempo and compatible Camelot keys");
    bpmKeyArrangeButton.onClick = [this] { arrangeByBpmAndKey(); };
    addAndMakeVisible (bpmKeyArrangeButton);

    loadSetButton.setEnabled (false);
    loadSetButton.setTooltip ("Load the suggestion onto channels A to D. Asks before replacing anything playing.");
    loadSetButton.onClick = [this] { loadProposedSet(); };
    addAndMakeVisible (loadSetButton);

    addFolderButton.setButtonText ("+ Add music");
    addFolderButton.setTooltip ("Add a folder of WAV, AIFF, FLAC, or MP3 files");
    addFolderButton.onClick = [this] { addFolderInteractive(); };
    addAndMakeVisible (addFolderButton);

    removeFolderButton.setEnabled (false);
    removeFolderButton.setTooltip ("Remove the folder or crate shown from the library. No audio file is deleted");
    removeFolderButton.onClick = [this] { removeSelectedCrate(); };
    addAndMakeVisible (removeFolderButton);

    smartCrateButton.setTooltip ("Make a crate that fills itself: by tempo, genre, date added, key, or not played yet");
    smartCrateButton.onClick = [this] { editSmartCrate(); };
    addAndMakeVisible (smartCrateButton);

    clearButton.setTooltip ("Take songs whose file is gone off the list. Ratings and notes are kept in case it comes back");
    clearButton.onClick = [this]
    {
        int gone = 0;
        {
            const stemdeck::library::LibraryStore::Batch batch (*store);
            for (auto& entry : entries)
                if (entry.inLibrary && ! entry.file.existsAsFile()) { entry.inLibrary = entry.present = false; save (entry); ++gone; }
        }
        copiesDirty = true;
        rebuildView();
        showStatus (gone == 0 ? juce::String ("No missing songs") : "Took " + juce::String (gone) + (gone == 1 ? " missing song" : " missing songs") + " off the list");
    };
    addAndMakeVisible (clearButton);

    loadButton.setEnabled (false);
    loadButton.setTooltip ("Load the selected song onto the selected channel");
    loadButton.onClick = [this]
    {
        const auto file = selectedFile();
        if (file.existsAsFile() && onLoadFile)
        {
            markFileLoaded (file);
            if (onStopPreview) onStopPreview();
            onLoadFile (file);
            dequeueLoadedFile (file);
        }
    };
    addAndMakeVisible (loadButton);

    queueButton.setEnabled (false);
    queueButton.setTooltip ("Put the selected song in Up next, without changing a channel");
    queueButton.onClick = [this] { enqueueSelected(); };
    addAndMakeVisible (queueButton);

    previewButton.setEnabled (false);
    previewButton.setTooltip ("Audition the selected track without loading it onto a channel");
    previewButton.onClick = [this] { toggleSelectedPreview(); };
    addAndMakeVisible (previewButton);

    stopPreviewButton.setEnabled (false);
    stopPreviewButton.setTooltip ("Stop the library audition and return to its start");
    stopPreviewButton.onClick = [this]
    {
        if (onStopPreview) onStopPreview();
    };
    addAndMakeVisible (stopPreviewButton);

    previewPosition.setSliderStyle (juce::Slider::LinearHorizontal);
    previewPosition.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    previewPosition.setRange (0.0, 1.0, 0.001);
    previewPosition.setColour (juce::Slider::trackColourId, tokens::c (tokens::blockInk));   // not a channel/stem colour
    previewPosition.setColour (juce::Slider::backgroundColourId, tokens::c (tokens::bgControl));
    previewPosition.setColour (juce::Slider::thumbColourId, tokens::c (tokens::fgPrimary));
    previewPosition.onDragEnd = [this]
    {
        if (! updatingPreviewUi && onSeekPreviewSeconds)
            onSeekPreviewSeconds (previewPosition.getValue());
    };
    addChildComponent (previewPosition);   // shown once there is something to preview

    previewTitle.setText ("Pick a song to hear it. Double-click plays it here, not on a channel.",
                          juce::dontSendNotification);
    previewTitle.setFont (tokens::ui (tokens::tSmall));
    previewTitle.setColour (juce::Label::textColourId, tokens::c (tokens::fgTertiary));
    previewTitle.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (previewTitle);

    previewTime.setText ("--:-- / --:--", juce::dontSendNotification);
    previewTime.setFont (tokens::numeric (tokens::tSmall));
    previewTime.setColour (juce::Label::textColourId, tokens::c (tokens::fgMuted));
    previewTime.setJustificationType (juce::Justification::centredRight);
    addChildComponent (previewTime);

    countLabel.setFont (tokens::ui (tokens::tBody));
    countLabel.setColour (juce::Label::textColourId, tokens::c (tokens::barTextDim));   // on the black bar
    addAndMakeVisible (countLabel);
    // The actions on the selected track live in the black bar, as on every Blocks page.
    for (auto* b : { &previewButton, &stopPreviewButton, &queueButton })
        b->getProperties().set ("buttonRole", "bar");
    loadButton.getProperties().set ("buttonRole", "barPrimary");

    favouriteButton.setTooltip ("Mark the selected track as a favourite");
    favouriteButton.onClick = [this] { saveSelectedPreparationMetadata(); };
    addAndMakeVisible (favouriteButton);

    ratingBox.addItem ("Unrated", 1);
    for (int stars = 1; stars <= 5; ++stars)
        ratingBox.addItem (juce::String::repeatedString (u8 ("\xe2\x98\x85"), stars), stars + 1);
    ratingBox.setTooltip ("Preparation rating for the selected track");
    ratingBox.onChange = [this] { saveSelectedPreparationMetadata(); };
    addAndMakeVisible (ratingBox);

    tagsBox.setTextToShowWhenEmpty ("Tags / notes", tokens::c (tokens::fgMuted));
    for (auto* box : { &searchBox, &promptBox, &tagsBox })
    {
        box->setJustification (juce::Justification::centredLeft);
        box->setIndents (tokens::gap7, 0);
    }
    tagsBox.setTooltip ("Searchable preparation tags, energy notes, or transition ideas");
    tagsBox.onReturnKey = [this] { saveSelectedPreparationMetadata(); };
    tagsBox.onFocusLost = [this] { saveSelectedPreparationMetadata(); };
    addAndMakeVisible (tagsBox);

    // ── Smart crate rules ───────────────────────────────────────────────────
    const std::array<std::tuple<juce::TextEditor*, const char*, const char*, const char*>, 4> ruleBoxes { {
        { &ruleName,    "rule-name",  "Crate name", "What to call this smart crate" },
        { &ruleBpmFrom, "rule-from",  "BPM from",   "The slowest tempo to include. Leave empty for no limit" },
        { &ruleBpmTo,   "rule-to",    "BPM to",     "The fastest tempo to include. Leave empty for no limit" },
        { &ruleGenre,   "rule-genre", "Genre",      "Songs whose genre has these words in it" } } };
    for (const auto& [box, id, empty, tip] : ruleBoxes)
    {
        box->setComponentID (id); box->setTitle (empty); box->setTooltip (tip);
        box->setTextToShowWhenEmpty (empty, tokens::c (tokens::fgMuted));
        box->setColour (juce::TextEditor::backgroundColourId, tokens::c (tokens::bgControl));
        box->setColour (juce::TextEditor::textColourId, tokens::c (tokens::fgPrimary));
        box->setJustification (juce::Justification::centredLeft);
        box->setIndents (tokens::gap7, 0);
        box->onTextChange = [this] { readRules(); };
        box->onReturnKey = [this] { if (ruleSave.isEnabled()) closeRules (true); };
        box->onEscapeKey = [this] { closeRules (false); };
        addChildComponent (*box);
    }
    for (auto* box : { &ruleBpmFrom, &ruleBpmTo }) box->setInputRestrictions (6, "0123456789.");
    for (auto* label : { &ruleBpmLabel, &ruleToLabel })
    {
        label->setFont (juce::FontOptions (12.0f, juce::Font::bold));
        label->setColour (juce::Label::textColourId, tokens::c (tokens::fgMuted));
        label->setJustificationType (juce::Justification::centred);
        label->setInterceptsMouseClicks (false, false);
        addChildComponent (*label);
    }
    ruleAdded.addItem ("Added any time", 1);
    ruleAdded.addItem ("Added in 7 days", 8);
    ruleAdded.addItem ("Added in 30 days", 31);
    ruleAdded.addItem ("Added in 90 days", 91);
    ruleAdded.addItem ("Added in a year", 366);   // id = days + 1
    ruleAdded.setTooltip ("How recently the song came into the library");
    ruleMixes.setTooltip ("Only songs whose key fits the songs being heard. Follows along as they change");
    ruleUnplayed.setTooltip ("Only songs that have not been played on a channel yet");
    ruleSave.setTooltip ("Keep this smart crate. It goes on filling itself");
    ruleCancel.setTooltip ("Close the rules without keeping the changes");
    ruleAdded.setComponentID ("rule-added"); ruleMixes.setComponentID ("rule-mixes"); ruleUnplayed.setComponentID ("rule-unplayed");
    ruleSave.setComponentID ("rule-save"); ruleCancel.setComponentID ("rule-cancel"); smartCrateButton.setComponentID ("smart-crate");
    ruleAdded.onChange = ruleMixes.onClick = ruleUnplayed.onClick = [this] { readRules(); };
    ruleSave.onClick = [this] { closeRules (true); };
    ruleCancel.onClick = [this] { closeRules (false); };
    for (juce::Component* c : { (juce::Component*) &ruleAdded, (juce::Component*) &ruleMixes, (juce::Component*) &ruleUnplayed,
                                (juce::Component*) &ruleSave, (juce::Component*) &ruleCancel }) addChildComponent (*c);

    // ── Song details ────────────────────────────────────────────────────────
    savedPointList.setRowHeight (tokens::hitMin);
    savedPointList.setTitle ("Saved cues and loops");
    savedPointList.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    savedPointList.setColour (juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
    addChildComponent (savedPointList);
    putOnPadButton.setComponentID ("saved-to-pad"); useLoopButton.setComponentID ("saved-loop"); copyButton.setComponentID ("hide-copy");
    putOnPadButton.setTooltip ("Put this cue, or the start of this loop, on a free pad of the channel this song is on");
    useLoopButton.setTooltip ("Set this loop on the channel this song is on");
    putOnPadButton.onClick = [this] { putSelectedPointOnPad(); };
    useLoopButton.onClick = [this] { useSelectedLoop(); };
    copyButton.onClick = [this] { hideOrShowSelectedCopy(); };
    for (auto* b : { &putOnPadButton, &useLoopButton, &copyButton }) addChildComponent (*b);

    queueTitle.setText ("Up next", juce::dontSendNotification);
    queueTitle.setFont (tokens::display (15.0f));
    queueTitle.setColour (juce::Label::textColourId, tokens::c (tokens::fgPrimary));
    queueTitle.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (queueTitle);

    queueCount.setFont (tokens::ui (tokens::tSmall));
    queueCount.setColour (juce::Label::textColourId, tokens::c (tokens::fgMuted));
    queueCount.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (queueCount);

    queueDisclosureButton.setTooltip ("Show or hide the Up Next song queue");
    queueDisclosureButton.onClick = [this]
    {
        compactQueueExpanded = ! compactQueueExpanded;
        resized();
        repaint();
    };
    addAndMakeVisible (queueDisclosureButton);

    queueList.setRowHeight (38);
    queueList.setColour (juce::ListBox::backgroundColourId, tokens::c (tokens::bgWell));
    queueList.setColour (juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
    queueList.setOutlineThickness (1);
    queueList.setMultipleSelectionEnabled (false);
    addAndMakeVisible (queueList);

    queueEmptyLabel.setText ("Drop tracks here to line up what comes next",
                             juce::dontSendNotification);
    queueEmptyLabel.setFont (tokens::ui (tokens::tBody));
    queueEmptyLabel.setColour (juce::Label::textColourId, tokens::c (tokens::fgMuted));
    queueEmptyLabel.setJustificationType (juce::Justification::centred);
    queueEmptyLabel.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (queueEmptyLabel);

    loadNextButton.setTooltip ("Load the first Up Next track and ask before replacing anything playing");
    loadNextButton.onClick = [this] { loadNextQueued(); };
    addAndMakeVisible (loadNextButton);
    queuePreviewButton.setTooltip ("Audition the selected queued track");
    queuePreviewButton.onClick = [this] { previewQueuedSelection(); };
    addAndMakeVisible (queuePreviewButton);
    queueUpButton.setTooltip ("Move this song earlier in Up Next");
    queueDownButton.setTooltip ("Move this song later in Up Next");
    queueRemoveButton.setTooltip ("Take this song out of Up Next");
    queueClearButton.setTooltip ("Empty Up Next");
    queueUpButton.onClick = [this]
    {
        const int row = queueList.getSelectedRow();
        if (moveQueuedTrack (row, row - 1)) queueList.selectRow (row - 1);
    };
    queueDownButton.onClick = [this]
    {
        const int row = queueList.getSelectedRow();
        if (moveQueuedTrack (row, row + 1)) queueList.selectRow (row + 1);
    };
    queueRemoveButton.onClick = [this]
    {
        const int row = queueList.getSelectedRow();
        if (removeQueuedTrack (row) && ! playQueue.empty())
            queueList.selectRow (juce::jmin (row, (int) playQueue.size() - 1));
    };
    queueClearButton.onClick = [this] { clearQueue(); };

    for (int deck = 0; deck < 4; ++deck)
    {
        auto& button = deckLoadButtons[(size_t) deck];
        button.setButtonText (juce::String::charToString ((juce_wchar) ('A' + deck)));
        button.setTooltip ("Load the selected track into Channel "
                           + juce::String::charToString ((juce_wchar) ('A' + deck)));
        button.setColour (juce::TextButton::buttonOnColourId,
                          tokens::c (tokens::blockInk));
        button.setEnabled (false);
        button.onClick = [this, deck]
        {
            const auto file = selectedFile();
            if (file.existsAsFile() && onLoadDeck) { markFileLoaded (file); onLoadDeck (file, deck); dequeueLoadedFile (file); }
        };
        addAndMakeVisible (button);
    }
    addAndMakeVisible (queueUpButton);
    addAndMakeVisible (queueDownButton);
    addAndMakeVisible (queueRemoveButton);
    addAndMakeVisible (queueClearButton);

    refreshPreparationControls();

    loadLibrary();
    queueList.updateContent();
    selectQueueRowFor (selectedFile());
    refreshCrateSelector();
    rebuildView();
    startTimerHz (20);
}

MusicLibraryView::~MusicLibraryView()
{
    stopTimer();
    work->stopping.store (true);
    // Jobs look at `stopping` between files and between 30 s windows.
    analysisPool.removeAllJobs (true, 10000);
    filePool.removeAllJobs (true, 10000);
}

int MusicLibraryView::QueueListModel::getNumRows()
{
    return (int) owner.playQueue.size();
}

void MusicLibraryView::QueueListModel::paintListBoxItem (int row, juce::Graphics& g,
                                                          int width, int height,
                                                          bool selected)
{
    using namespace stemdeck;
    if (! juce::isPositiveAndBelow (row, (int) owner.playQueue.size())) return;
    const auto& file = owner.playQueue[(size_t) row];

    if (selected)
    {
        g.setColour (tokens::c (tokens::blockOff));
        g.fillRect (0, 0, width, height);
    }
    else if (row % 2 != 0)
    {
        g.setColour (tokens::c (tokens::bgPanel2).withAlpha (0.35f));
        g.fillRect (0, 0, width, height);
    }

    auto area = juce::Rectangle<int> (0, 0, width, height).reduced (7, 3);
    auto number = area.removeFromLeft (26);
    g.setColour (tokens::c (row == 0 ? tokens::fgPrimary : tokens::fgMuted));
    g.setFont (tokens::display (13.0f));
    g.drawText (juce::String (row + 1), number, juce::Justification::centredLeft);

    juce::String detail;
    const auto* entry = owner.findEntry (file);
    const bool present = entry != nullptr ? entry->present : file.existsAsFile();
    if (entry != nullptr)
    {
        detail = entry->artist;
        if (entry->bpm > 0.0f) detail << (detail.isEmpty() ? "" : "  ") << juce::String (entry->bpm, 1) << " BPM";
        const auto key = owner.camelotCode (entry->keyPitchClass, entry->keyMinor);
        if (key.isNotEmpty()) detail << (detail.isEmpty() ? "" : "  ") << key;
    }

    g.setColour (present ? tokens::c (tokens::fgPrimary)
                                     : tokens::c (tokens::meterHot));
    g.setFont (tokens::ui (tokens::tBody, true));
    g.drawFittedText (entry != nullptr ? entry->title : file.getFileNameWithoutExtension(), area.removeFromTop (18),
                      juce::Justification::centredLeft, 1);
    g.setColour (tokens::c (tokens::fgMuted));
    g.setFont (tokens::ui (tokens::tSmall));
    g.drawText (present ? (detail.isNotEmpty() ? detail : "Ready to load") : "Missing file",
                area, juce::Justification::centredLeft);
}

void MusicLibraryView::QueueListModel::selectedRowsChanged (int)
{
    owner.refreshQueueControls();
}

void MusicLibraryView::QueueListModel::listBoxItemDoubleClicked (int row,
                                                                 const juce::MouseEvent&)
{
    if (juce::isPositiveAndBelow (row, (int) owner.playQueue.size()))
    {
        owner.queueList.selectRow (row);
        owner.previewQueuedSelection();
    }
}

juce::var MusicLibraryView::QueueListModel::getDragSourceDescription (
    const juce::SparseSet<int>& rows)
{
    juce::Array<juce::File> files;
    for (int i = 0; i < rows.size(); ++i)
        if (juce::isPositiveAndBelow (rows[i], (int) owner.playQueue.size()))
            files.add (owner.playQueue[(size_t) rows[i]]);
    return files.isEmpty() ? juce::var() : stemdeck::drag::makeAudioFiles (files);
}

bool MusicLibraryView::enqueueFile (const juce::File& file)
{
    if (! stemdeck::drag::isSupportedAudioFile (file)) return false;
    playQueue.push_back (file);
    queueList.updateContent();
    // The new row is not selected by itself: a song added last used to become the one
    // Remove took out, whatever was picked in the table (2026-12-19). Up next follows the
    // table's pick (selectedRowsChanged).
    selectQueueRowFor (selectedFile());
    saveQueue();
    refreshQueueControls();
    repaint (queueBounds);
    return true;
}

juce::File MusicLibraryView::getQueuedFile (int index) const
{
    return juce::isPositiveAndBelow (index, (int) playQueue.size())
        ? playQueue[(size_t) index] : juce::File();
}

bool MusicLibraryView::loadNextQueued()
{
    if (queueLoadPending) return false;
    while (! playQueue.empty() && ! playQueue.front().existsAsFile())
        playQueue.erase (playQueue.begin());
    if (playQueue.empty())
    {
        saveQueue();
        queueList.updateContent();
        refreshQueueControls();
        return false;
    }

    const auto file = playQueue.front();
    auto completion = [safe = juce::Component::SafePointer<MusicLibraryView> (this), file]
                      (bool loaded)
    {
        if (safe == nullptr) return;
        safe->queueLoadPending = false;
        if (loaded && ! safe->playQueue.empty() && safe->playQueue.front() == file)
        {
            safe->markFileLoaded (file);
            safe->playQueue.erase (safe->playQueue.begin());
            safe->saveQueue();
            safe->queueList.updateContent();
            safe->selectQueueRowFor (safe->selectedFile());
        }
        safe->refreshQueueControls();
        safe->repaint (safe->queueBounds);
    };

    queueLoadPending = true;
    refreshQueueControls();
    if (onStopPreview) onStopPreview();
    if (onLoadQueuedFile)
        onLoadQueuedFile (file, std::move (completion));
    else if (onLoadFile)
    {
        onLoadFile (file);
        completion (true);
    }
    else
        completion (false);
    return true;
}

bool MusicLibraryView::dequeueLoadedFile (const juce::File& file)
{
    if (queueLoadPending) return false;
    const auto at = std::find (playQueue.begin(), playQueue.end(), file);
    if (at == playQueue.end()) return false;
    playQueue.erase (at);
    saveQueue();
    queueList.updateContent();
    selectQueueRowFor (selectedFile());
    refreshQueueControls();
    repaint (queueBounds);
    return true;
}

// The table and Up next show one selection: the song picked in the table, where it is
// queued, or nothing.
void MusicLibraryView::selectQueueRowFor (const juce::File& file)
{
    const auto at = std::find (playQueue.begin(), playQueue.end(), file);
    if (file != juce::File() && at != playQueue.end()) queueList.selectRow ((int) (at - playQueue.begin()));
    else queueList.deselectAllRows();
    refreshQueueControls();
}

bool MusicLibraryView::removeQueuedTrack (int index)
{
    if (queueLoadPending || ! juce::isPositiveAndBelow (index, (int) playQueue.size())) return false;
    playQueue.erase (playQueue.begin() + index);
    saveQueue();
    queueList.updateContent();
    refreshQueueControls();
    repaint (queueBounds);
    return true;
}

bool MusicLibraryView::moveQueuedTrack (int fromIndex, int toIndex)
{
    if (queueLoadPending || ! juce::isPositiveAndBelow (fromIndex, (int) playQueue.size())
        || ! juce::isPositiveAndBelow (toIndex, (int) playQueue.size()) || fromIndex == toIndex)
        return false;
    auto file = playQueue[(size_t) fromIndex];
    playQueue.erase (playQueue.begin() + fromIndex);
    playQueue.insert (playQueue.begin() + toIndex, std::move (file));
    saveQueue();
    queueList.updateContent();
    refreshQueueControls();
    return true;
}

void MusicLibraryView::clearQueue()
{
    if (queueLoadPending) return;
    playQueue.clear();
    queueList.deselectAllRows();
    queueList.updateContent();
    saveQueue();
    refreshQueueControls();
    repaint (queueBounds);
}

void MusicLibraryView::enqueueSelected()
{
    enqueueFile (selectedFile());
}

void MusicLibraryView::previewQueuedSelection()
{
    const auto file = getQueuedFile (queueList.getSelectedRow());
    if (file.existsAsFile() && onTogglePreview) onTogglePreview (file);
}

void MusicLibraryView::refreshQueueControls()
{
    const int selected = queueList.getSelectedRow();
    const bool valid = juce::isPositiveAndBelow (selected, (int) playQueue.size());
    const bool canEdit = valid && ! queueLoadPending;
    queueCount.setText (playQueue.empty() ? "Empty"
                                         : juce::String ((int) playQueue.size()) + " song"
                                           + (playQueue.size() == 1 ? "" : "s"),
                        juce::dontSendNotification);
    loadNextButton.setButtonText (queueLoadPending ? "Loading..." : "Load next");
    loadNextButton.setEnabled (! playQueue.empty() && ! queueLoadPending);
    queuePreviewButton.setEnabled (valid && getQueuedFile (selected).existsAsFile());
    queueUpButton.setEnabled (canEdit && selected > 0);
    queueDownButton.setEnabled (canEdit && selected + 1 < (int) playQueue.size());
    queueRemoveButton.setEnabled (canEdit);
    queueClearButton.setEnabled (! playQueue.empty() && ! queueLoadPending);
    queueEmptyLabel.setVisible (playQueue.empty() && queueList.isVisible());
}

// ── Crates / scanning ─────────────────────────────────────────────────────────

void MusicLibraryView::addFolderInteractive()
{
    folderChooser = std::make_unique<juce::FileChooser> ("Add a music folder to the library",
                                                         juce::File::getSpecialLocation (juce::File::userMusicDirectory));
    folderChooser->launchAsync (juce::FileBrowserComponent::openMode
                              | juce::FileBrowserComponent::canSelectDirectories
                              | juce::FileBrowserComponent::canSelectMultipleItems,
        [this] (const juce::FileChooser& fc)
        {
            for (const auto& folder : fc.getResults())
                if (folder.isDirectory())
                    addFolder (folder, true);
        });
}

void MusicLibraryView::addFolder (const juce::File& folder, bool persist)
{
    if (! folder.isDirectory()) return;
    if (persist && ! crateFolders.contains (folder.getFullPathName()))
    {
        crateFolders.add (folder.getFullPathName());
        store->saveFolders (crateFolders);
    }
    refreshCrateSelector();
    scanFolder (folder);
}

void MusicLibraryView::addFiles (const juce::Array<juce::File>& files)
{
    int added = 0;
    for (const auto& file : files)
    {
        if (file.isDirectory())
        {
            addFolder (file, true);
            continue;
        }
        added += addAudioFile (file) ? 1 : 0;
    }

    if (added > 0)
    {
        rebuildView();
        showStatus ("Added " + juce::String (added) + (added == 1 ? " song" : " songs")
                    + u8 ("  \xe2\x80\xa2  drag a row to a channel or pad"));
    }
}

void MusicLibraryView::arrangeByBpmAndKey()
{
    // Capture the anchor before rebuildView potentially changes table selection.
    const auto anchor = selectedFile();
    rebuildView();

    std::vector<int> remaining;
    std::vector<int> unresolved;
    remaining.reserve (view.size());
    unresolved.reserve (view.size());
    for (const int index : view)
    {
        const auto& entry = entries[(size_t) index];
        if (entry.present && entry.analyzed && entry.bpm > 0.0f
            && juce::isPositiveAndBelow (entry.keyPitchClass, 12))
            remaining.push_back (index);
        else
            unresolved.push_back (index);
    }

    if (remaining.empty())
    {
        showStatus (toAnalyse > 0 ? "Nothing here has been analysed yet. Try again in a moment"
                                  : "No songs here with a tempo and key to order by");
        return;
    }

    auto normalizedTempo = [] (float bpm)
    {
        while (bpm > 0.0f && bpm < 80.0f) bpm *= 2.0f;
        while (bpm > 160.0f)              bpm *= 0.5f;
        return bpm;
    };

    auto keyCost = [] (const Entry& from, const Entry& to)
    {
        if (! juce::isPositiveAndBelow (from.keyPitchClass, 12)
            || ! juce::isPositiveAndBelow (to.keyPitchClass, 12))
            return 0.85f;

        const int fromNumber = from.keyMinor ? kMinorCamelot[from.keyPitchClass]
                                             : kMajorCamelot[from.keyPitchClass];
        const int toNumber = to.keyMinor ? kMinorCamelot[to.keyPitchClass]
                                         : kMajorCamelot[to.keyPitchClass];
        const int rawDistance = std::abs (fromNumber - toNumber);
        const int wheelDistance = juce::jmin (rawDistance, 12 - rawDistance);

        if (wheelDistance == 0 && from.keyMinor == to.keyMinor) return 0.0f;
        if (wheelDistance == 0)                                 return 0.12f;
        if (wheelDistance == 1 && from.keyMinor == to.keyMinor) return 0.20f;
        if (wheelDistance == 2 && from.keyMinor == to.keyMinor) return 0.48f;
        return 0.95f + 0.08f * (float) wheelDistance;
    };

    // Start from the selected song when it is eligible. Otherwise begin at the
    // lowest half/double-time-normalized BPM so the set naturally builds energy.
    int firstPosition = -1;
    if (anchor.existsAsFile())
        for (int i = 0; i < (int) remaining.size(); ++i)
            if (entries[(size_t) remaining[(size_t) i]].file == anchor)
            {
                firstPosition = i;
                break;
            }
    if (firstPosition < 0)
        firstPosition = (int) std::distance (
            remaining.begin(),
            std::min_element (remaining.begin(), remaining.end(),
                [&] (int a, int b)
                {
                    const auto ta = normalizedTempo (entries[(size_t) a].bpm);
                    const auto tb = normalizedTempo (entries[(size_t) b].bpm);
                    if (std::abs (ta - tb) > 0.001f) return ta < tb;
                    return entries[(size_t) a].title.compareNatural (
                               entries[(size_t) b].title) < 0;
                }));

    std::vector<int> sequence;
    sequence.reserve (view.size());
    sequence.push_back (remaining[(size_t) firstPosition]);
    remaining.erase (remaining.begin() + firstPosition);

    // Greedy route: tempo distance is measured after half/double-time folding;
    // Camelot-compatible moves receive a strong advantage. A small downward-tempo
    // penalty keeps the energy arc rising without blocking a great key mix.
    // The first 200 steps are routed; a longer list goes on in tempo order (the route
    // costs a look at every song per step, and nobody plays past the first few hours).
    while (! remaining.empty() && sequence.size() < 200)
    {
        const auto& current = entries[(size_t) sequence.back()];
        const float currentTempo = normalizedTempo (current.bpm);
        int bestPosition = 0;
        float bestScore = std::numeric_limits<float>::max();

        for (int i = 0; i < (int) remaining.size(); ++i)
        {
            const auto& candidate = entries[(size_t) remaining[(size_t) i]];
            const float candidateTempo = normalizedTempo (candidate.bpm);
            const float tempoDistance = std::abs (candidateTempo - currentTempo);
            const float downwardPenalty = candidateTempo + 0.5f < currentTempo
                                            ? (tempoDistance > 6.0f ? 0.38f : 0.16f)
                                            : 0.0f;
            const float confidencePenalty = candidate.keyConfidence < 0.25f ? 0.18f : 0.0f;
            const float score = tempoDistance / 6.0f + keyCost (current, candidate)
                              + downwardPenalty + confidencePenalty;
            if (score < bestScore - 0.0001f
                || (std::abs (score - bestScore) <= 0.0001f
                    && candidate.title.compareNatural (
                           entries[(size_t) remaining[(size_t) bestPosition]].title) < 0))
            {
                bestScore = score;
                bestPosition = i;
            }
        }

        sequence.push_back (remaining[(size_t) bestPosition]);
        remaining.erase (remaining.begin() + bestPosition);
    }

    std::stable_sort (remaining.begin(), remaining.end(), [&] (int a, int b)
    { return normalizedTempo (entries[(size_t) a].bpm) < normalizedTempo (entries[(size_t) b].bpm); });
    sequence.insert (sequence.end(), remaining.begin(), remaining.end());
    sequence.insert (sequence.end(), unresolved.begin(), unresolved.end());
    view = std::move (sequence);
    const int readyCount = (int) (view.size() - unresolved.size());
    setProposalActive = true;
    proposedSetSize = juce::jmin (4, readyCount);
    loadSetButton.setEnabled (proposedSetSize > 0);
    table.updateContent();
    table.repaint();
    if (! view.empty()) table.selectRow (0);

    showStatus (u8 ("BPM / Key sequence  \xe2\x80\xa2  ") + juce::String (readyCount)
                        + u8 (" harmonic tracks  \xe2\x80\xa2  A\xe2\x80\x93" "D proposal ready"));
}

// ── Generative set builder ────────────────────────────────────────────────────
// Deterministic "AI" — parses BPM / key / mood from the prompt and ranks the
// analyzed library by tempo proximity (incl. half/double time), Camelot-wheel
// harmonic compatibility, and a minor/major mood bias. No external service.

void MusicLibraryView::buildSetFromPrompt (const juce::String& promptRaw)
{
    setProposalActive = false;
    proposedSetSize = 0;
    loadSetButton.setEnabled (false);
    const auto prompt = promptRaw.trim().toLowerCase();
    if (prompt.isEmpty())
        return;

    // ── Parse target BPM: first standalone number in 60..200 ────────────────
    float targetBpm = 0.0f;
    auto tokens = juce::StringArray::fromTokens (prompt, " ,;-/", "");
    for (const auto& t : tokens)
    {
        const float v = t.removeCharacters ("bpm").getFloatValue();
        if (v >= 60.0f && v <= 200.0f) { targetBpm = v; break; }
    }

    // ── Parse target key: Camelot code ("8a") or note name + quality ────────
    int targetPc = -1;
    bool targetMinor = false, haveKey = false;
    static const std::pair<const char*, int> noteNames[] = {
        { "c#", 1 }, { "db", 1 }, { "d#", 3 }, { "eb", 3 }, { "f#", 6 }, { "gb", 6 },
        { "g#", 8 }, { "ab", 8 }, { "a#", 10 }, { "bb", 10 },
        { "c", 0 }, { "d", 2 }, { "e", 4 }, { "f", 5 }, { "g", 7 }, { "a", 9 }, { "b", 11 } };
    for (int ti = 0; ti < tokens.size() && ! haveKey; ++ti)
    {
        const auto& tok = tokens[ti];
        // Camelot form: 1..12 followed by a/b
        if (tok.length() >= 2 && tok.length() <= 3
            && (tok.endsWithChar ('a') || tok.endsWithChar ('b')))
        {
            const int num = tok.dropLastCharacters (1).getIntValue();
            if (num >= 1 && num <= 12 && tok.dropLastCharacters (1).containsOnly ("0123456789"))
            {
                const bool minor = tok.endsWithChar ('a');
                for (int pc = 0; pc < 12; ++pc)
                    if ((minor ? kMinorCamelot[pc] : kMajorCamelot[pc]) == num)
                    { targetPc = pc; targetMinor = minor; haveKey = true; break; }
            }
        }
        // Note-name form: "a minor", "f# maj", "c min"
        if (! haveKey && ti + 1 < tokens.size())
        {
            for (const auto& [name, pc] : noteNames)
            {
                if (tok != name) continue;
                const auto& q = tokens[ti + 1];
                if (q.startsWith ("min") || q == "m") { targetPc = pc; targetMinor = true;  haveKey = true; }
                else if (q.startsWith ("maj"))        { targetPc = pc; targetMinor = false; haveKey = true; }
                break;
            }
        }
    }

    // ── Mood bias: dark/heavy → prefer minor; chill/warm → prefer major ─────
    int moodBias = 0;
    for (const char* w : { "dark", "heavy", "hard", "aggressive", "banger", "peak" })
        if (prompt.contains (w)) { moodBias = 1; break; }
    if (moodBias == 0)
        for (const char* w : { "chill", "mellow", "deep", "soft", "ambient", "warm", "sunset" })
            if (prompt.contains (w)) { moodBias = -1; break; }

    // ── Score every analyzed track ───────────────────────────────────────────
    struct Scored { int idx; float score; };
    std::vector<Scored> scored;
    for (int i = 0; i < (int) entries.size(); ++i)
    {
        const auto& e = entries[(size_t) i];
        if (! e.inLibrary || ! e.present || e.hiddenCopy || ! e.analyzed || e.bpm <= 0.0f)
            continue;

        float bpmScore = 0.5f;
        if (targetBpm > 0.0f)
        {
            float best = 1.0e9f;   // half/double-time counts as compatible
            for (const float b : { e.bpm, e.bpm * 2.0f, e.bpm * 0.5f })
                best = juce::jmin (best, std::abs (b - targetBpm) / targetBpm);
            bpmScore = juce::jmax (0.0f, 1.0f - best / 0.08f);   // 8% window
        }

        float keyScore = 0.5f;
        if (haveKey && e.keyPitchClass >= 0)
        {
            const int tn = targetMinor ? kMinorCamelot[targetPc] : kMajorCamelot[targetPc];
            const int en = e.keyMinor  ? kMinorCamelot[e.keyPitchClass] : kMajorCamelot[e.keyPitchClass];
            const int dist = juce::jmin (std::abs (tn - en), 12 - std::abs (tn - en));
            const bool sameWheel = e.keyMinor == targetMinor;
            keyScore = (dist == 0 && sameWheel) ? 1.0f
                     : (dist == 0)              ? 0.85f    // relative major/minor
                     : (dist == 1 && sameWheel) ? 0.75f    // adjacent on the wheel
                     : (dist == 2 && sameWheel) ? 0.35f
                                                : 0.10f;
        }

        float moodScore = 0.8f;
        if (moodBias > 0) moodScore = e.keyMinor ? 1.0f : 0.55f;
        if (moodBias < 0) moodScore = e.keyMinor ? 0.60f : 1.0f;

        const float total = 0.5f * bpmScore + 0.35f * keyScore + 0.15f * moodScore;
        if (total > 0.15f)
            scored.push_back ({ i, total });
    }
    std::stable_sort (scored.begin(), scored.end(),
                      [] (const Scored& a, const Scored& b) { return a.score > b.score; });

    // ── Show the ranked set in the table + hand the top 4 to the decks ──────
    view.clear();
    for (size_t k = 0; k < scored.size() && k < 24; ++k)
        view.push_back (scored[k].idx);
    setProposalActive = ! view.empty();
    proposedSetSize = juce::jmin (4, (int) view.size());
    loadSetButton.setEnabled (proposedSetSize > 0);
    table.updateContent();
    table.repaint();
    showStatus (view.empty()
                          ? juce::String ("AI Set: no analyzed tracks matched \"" + promptRaw.trim() + "\"")
                          : u8 ("AI Set: ") + juce::String ((int) view.size())
                                + u8 (" picks  \xe2\x80\xa2  A\xe2\x80\x93" "D proposal ready for \"")
                                + promptRaw.trim() + "\"");
}

void MusicLibraryView::loadProposedSet()
{
    if (! setProposalActive || proposedSetSize <= 0 || onLoadSet == nullptr)
        return;

    std::array<juce::File, 4> set {};
    for (int deck = 0; deck < proposedSetSize && deck < (int) view.size(); ++deck)
        set[(size_t) deck] = entries[(size_t) view[(size_t) deck]].file;
    if (onStopPreview) onStopPreview();
    onLoadSet (set);
}

std::vector<MusicLibraryView::ExportEntry> MusicLibraryView::getAnalyzedEntries() const
{
    std::vector<ExportEntry> out;
    out.reserve (entries.size());
    for (const auto& e : entries)
        if (e.analyzed && e.inLibrary)
            out.push_back ({ e.file, e.bpm, e.keyPitchClass, e.keyMinor });
    return out;
}

int MusicLibraryView::getNumRows() { return (int) view.size(); }

void MusicLibraryView::paintRowBackground (juce::Graphics& g, int row, int, int, bool selected)
{
    if (selected)
        g.fillAll (stemdeck::tokens::c (stemdeck::tokens::bgControlHover));   // never a stem colour
    else if (row % 2)
        g.fillAll (stemdeck::tokens::c (stemdeck::tokens::bgPanel2).withAlpha (0.35f));
}

void MusicLibraryView::paintCell (juce::Graphics& g, int row, int columnId, int width, int height, bool)
{
    if (! juce::isPositiveAndBelow (row, (int) view.size())) return;
    const auto& e = entries[(size_t) view[(size_t) row]];

    g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
    g.setFont (stemdeck::tokens::ui (stemdeck::tokens::tBody, columnId == colTitle));
    const auto area = juce::Rectangle<int> (4, 0, width - 8, height);

    switch (columnId)
    {
        case colIndex:
        {
            if (setProposalActive && row < proposedSetSize)
            {
                g.setFont (stemdeck::tokens::display (15.0f));
                g.drawText (juce::String::charToString ((juce_wchar) ('A' + row)), area,
                            juce::Justification::centredLeft);
            }
            else
            {
                g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgMuted));
                g.drawText (juce::String (row + 1), area, juce::Justification::centredLeft);
            }
            break;
        }
        case colTitle:
            g.drawText ((e.favourite ? u8 ("\xe2\x98\x85 ") : juce::String()) + e.title
                        + (e.rating > 0 ? "  " + juce::String (e.rating) + u8 ("\xe2\x98\x85") : juce::String()),
                        area, juce::Justification::centredLeft, true);
            break;
        case colArtist:
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgTertiary));
            g.setFont (stemdeck::tokens::ui (stemdeck::tokens::tBody));
            g.drawText (e.artist, area, juce::Justification::centredLeft, true);
            break;
        case colBpm:
            g.setColour (e.analyzed ? stemdeck::tokens::c (stemdeck::tokens::fgPrimary)
                                    : stemdeck::tokens::c (stemdeck::tokens::fgMuted));
            g.drawText (e.bpm > 0.0f ? juce::String (e.bpm, 1) : (e.analyzed ? u8 ("\xe2\x80\x94") : u8 ("\xe2\x80\xa6")),
                        area, juce::Justification::centredLeft);
            break;
        case colKey:
        {
            const auto code = camelotCode (e.keyPitchClass, e.keyMinor);
            if (code.isNotEmpty())
            {
                const auto chip = juce::Rectangle<int> (4, height / 2 - 10, 36, 20);
                g.setColour (camelotColour (e.keyPitchClass, e.keyMinor).withAlpha (0.85f));
                g.fillRoundedRectangle (chip.toFloat(), 3.0f);
                g.setColour (juce::Colours::black.withAlpha (0.85f));
                g.setFont (stemdeck::tokens::ui (stemdeck::tokens::tBody, true));
                g.drawText (code, chip, juce::Justification::centred);
                g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgMuted));
                g.setFont (stemdeck::tokens::ui (stemdeck::tokens::tBody));
                g.drawText (e.keyPitchClass >= 0 ? TrackAnalyzer::pitchClassName (e.keyPitchClass) + (e.keyMinor ? "m" : "")
                                                 : juce::String(),
                            juce::Rectangle<int> (46, 0, width - 50, height), juce::Justification::centredLeft);
            }
            else
            {
                g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgMuted));
                g.drawText (e.analyzed ? u8 ("\xe2\x80\x94") : u8 ("\xe2\x80\xa6"), area, juce::Justification::centredLeft);
            }
            break;
        }
        case colLength:
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgMuted));
            g.drawText (formatLength (e.lengthSeconds), area, juce::Justification::centredLeft);
            break;
        case colStatus:
        {
            const bool exists = e.present;
            const auto status = ! exists ? "Missing"
                              : smartFilterId == duplicates ? (e.sameFile ? "Same file" : "Same song")
                              : e.analyzed ? "Ready" : e.working ? "Analysing" : "Waiting";
            g.setColour (stemdeck::tokens::c (exists ? stemdeck::tokens::fgMuted : stemdeck::tokens::meterHot));
            g.drawText (status, area, juce::Justification::centredLeft);
            break;
        }
        default: break;
    }
}

void MusicLibraryView::cellDoubleClicked (int row, int, const juce::MouseEvent&)
{
    if (! juce::isPositiveAndBelow (row, (int) view.size())) return;
    table.selectRow (row);
    toggleSelectedPreview();
}

void MusicLibraryView::selectedRowsChanged (int)
{
    const auto* entry = selectedEntry();
    const bool valid = entry != nullptr && entry->present;
    loadButton.setEnabled (valid);
    queueButton.setEnabled (valid);
    previewButton.setEnabled (valid);
    for (auto& target : deckLoadButtons) target.setEnabled (valid);
    selectQueueRowFor (selectedFile());
    refreshPreparationControls();
    refreshSavedPoints();
    resized();
    repaint();
}

int MusicLibraryView::deckTargetAt (juce::Point<int> point) const
{
    for (int deck = 0; deck < (int) deckTargetBounds.size(); ++deck)
        if (deckTargetBounds[(size_t) deck].contains (point)) return deck;
    return -1;
}

juce::var MusicLibraryView::getDragSourceDescription (const juce::SparseSet<int>& rows)
{
    if (rows.size() <= 0)
        return {};
    juce::Array<juce::File> files;
    for (int i = 0; i < rows.size(); ++i)
    {
        const int row = rows[i];
        if (! juce::isPositiveAndBelow (row, (int) view.size()))
            continue;
        const auto& file = entries[(size_t) view[(size_t) row]].file;
        if (stemdeck::drag::isSupportedAudioFile (file))
            files.add (file);
    }
    return files.isEmpty() ? juce::var() : stemdeck::drag::makeAudioFiles (files);
}

void MusicLibraryView::refreshPreparationControls()
{
    const auto row = table.getSelectedRow();
    const bool valid = juce::isPositiveAndBelow (row, (int) view.size());
    updatingPreparationUi = true;
    // With no song picked there is nothing to rate or tag: the row is hidden, not drawn
    // as three dead controls.
    for (auto* c : { (juce::Component*) &favouriteButton, (juce::Component*) &ratingBox, (juce::Component*) &tagsBox })
    {
        c->setEnabled (valid);
        c->setVisible (valid);
    }
    if (valid)
    {
        const auto& entry = entries[(size_t) view[(size_t) row]];
        favouriteButton.setToggleState (entry.favourite, juce::dontSendNotification);
        ratingBox.setSelectedId (entry.rating + 1, juce::dontSendNotification);
        tagsBox.setText (entry.notes, false);
    }
    else
    {
        favouriteButton.setToggleState (false, juce::dontSendNotification);
        ratingBox.setSelectedId (1, juce::dontSendNotification);
        tagsBox.clear();
    }
    updatingPreparationUi = false;
}

void MusicLibraryView::saveSelectedPreparationMetadata()
{
    if (updatingPreparationUi) return;
    const auto row = table.getSelectedRow();
    if (! juce::isPositiveAndBelow (row, (int) view.size())) return;
    auto& entry = entries[(size_t) view[(size_t) row]];
    const auto notes = tagsBox.getText().trim();
    const int rating = juce::jlimit (0, 5, ratingBox.getSelectedId() - 1);
    if (entry.favourite == favouriteButton.getToggleState() && entry.rating == rating && entry.notes == notes) return;
    entry.favourite = favouriteButton.getToggleState();
    entry.rating = rating;
    entry.notes = notes;
    save (entry);
    table.repaintRow (row);
}

juce::File MusicLibraryView::selectedFile() const
{
    const auto row = table.getSelectedRow();
    if (juce::isPositiveAndBelow (row, (int) view.size()))
        return entries[(size_t) view[(size_t) row]].file;
    return {};
}

void MusicLibraryView::toggleSelectedPreview()
{
    const auto file = selectedFile();
    if (! file.existsAsFile() || ! onTogglePreview)
        return;

    markFileLoaded (file);
    onTogglePreview (file);
}

void MusicLibraryView::timerCallback()
{
    // Work and the playing songs are followed on every surface (a song played from the
    // board counts as played); the rest only while the library is on screen.
    pumpWork();
    const auto now = juce::Time::getMillisecondCounter();
    if (++ticks % 4 == 0) followPlayingSongs();
    if (statusUntilMs != 0 && now > statusUntilMs) { statusUntilMs = 0; refreshCount(); }
    if (copiesDirty && ! fileJobRunning && namesToRead.empty() && folderScans == 0 && now - lastCopiesMs > 3000)
    { refreshDuplicates(); if (isShowing()) { resized(); repaint (preparationBounds); } }
    // A busy library refreshes often enough to follow, never so often that it is all
    // the message thread does: at most a tenth of its time.
    if (viewDirty && isShowing() && ! setProposalActive && now - lastRebuildMs > juce::jmax ((juce::uint32) 250, lastRebuildTook * 10))
        rebuildView();

    // The library lives for the lifetime of the editor, but most performance time
    // is spent on another surface. Avoid 20 Hz file/string/UI churn while hidden;
    // the first tick after it is shown catches the preview state up immediately.
    if (! isShowing() || ! getPreviewState)
        return;

    const auto state = getPreviewState();
    const auto selection = selectedFile();
    const bool selectedIsPreview = selection.existsAsFile() && selection == state.file;

    previewButton.setButtonText (selectedIsPreview && state.playing ? "Pause" : "Preview");
    stopPreviewButton.setEnabled (state.loading || state.file.existsAsFile());

    // The scrubber and clock appear once there is something to preview.
    const bool hasPreview = state.loading || state.file.existsAsFile();
    previewPosition.setVisible (hasPreview);
    previewTime.setVisible (hasPreview);

    updatingPreviewUi = true;
    const double duration = juce::jmax (0.0, state.durationSeconds);
    if (! previewPosition.isMouseButtonDown())
    {
        if (std::abs (previewPosition.getMaximum() - juce::jmax (1.0, duration)) > 0.01)
            previewPosition.setRange (0.0, juce::jmax (1.0, duration), 0.01);
        previewPosition.setValue (juce::jlimit (0.0, juce::jmax (1.0, duration),
                                                state.positionSeconds),
                                  juce::dontSendNotification);
    }
    updatingPreviewUi = false;

    if (state.loading)
        previewTitle.setText (u8 ("Loading preview  \xe2\x80\xa2  ") + state.file.getFileNameWithoutExtension(),
                              juce::dontSendNotification);
    else if (state.failed)
        previewTitle.setText (u8 ("Could not preview  \xe2\x80\xa2  unsupported or unreadable audio"),
                              juce::dontSendNotification);
    else if (state.file.existsAsFile())
        previewTitle.setText ((state.playing ? "Now playing" : "Preview paused")
                              + juce::String (state.routedToDedicatedCue
                                                ? u8 (" in Headphones  \xe2\x80\xa2  ")
                                                : u8 (" on Master  \xe2\x80\xa2  "))
                              + state.file.getFileNameWithoutExtension(),
                              juce::dontSendNotification);
    else
        previewTitle.setText ("Pick a song to hear it. Double-click plays it here, not on a channel.",
                              juce::dontSendNotification);

    previewTime.setText (formatLength (state.positionSeconds) + " / "
                         + formatLength (state.durationSeconds),
                         juce::dontSendNotification);
}

void MusicLibraryView::sortOrderChanged (int newSortColumnId, bool isForwards)
{
    sortColumnId = newSortColumnId;
    sortForwards = isForwards;
    rebuildView();
}

// ── Camelot helpers ───────────────────────────────────────────────────────────

juce::String MusicLibraryView::camelotCode (int pitchClass, bool minor)
{
    if (! juce::isPositiveAndBelow (pitchClass, 12)) return {};
    const int n = minor ? kMinorCamelot[pitchClass] : kMajorCamelot[pitchClass];
    return juce::String (n) + (minor ? "A" : "B");
}

juce::Colour MusicLibraryView::camelotColour (int pitchClass, bool minor)
{
    if (! juce::isPositiveAndBelow (pitchClass, 12)) return juce::Colours::grey;
    const int n = minor ? kMinorCamelot[pitchClass] : kMajorCamelot[pitchClass];
    const float hue = (float) ((n - 1) % 12) / 12.0f;
    return juce::Colour::fromHSV (hue, 0.55f, minor ? 0.78f : 0.92f, 1.0f);
}

// ── Persistence ───────────────────────────────────────────────────────────────

// ── Layout ────────────────────────────────────────────────────────────────────

void MusicLibraryView::resized()
{
    using namespace stemdeck;
    namespace L = stemdeck::layout;
    auto area = getLocalBounds();
    actionBarBounds = area.removeFromBottom (tokens::actionBarHeight);
    {
        // Count on the left, then the actions on the selected track; Load is the
        // primary one, last, like Export mix on Arrange and the master page.
        const auto bar = L::columns (actionBarBounds.reduced (tokens::pageMargin, tokens::gap8),
            { L::Item::flexible (120, 400, 1.0f, 5, tokens::gap6), L::Item::fixed (96, 8, tokens::gap5),
              L::Item::fixed (72, 7, tokens::gap6), L::Item::fixed (132, 9, tokens::gap5), L::Item::fixed (140, 10, 0) });
        countLabel.setBounds (bar[0]);
        previewButton.setBounds (bar[1]); stopPreviewButton.setBounds (bar[2]);
        queueButton.setBounds (bar[3]); loadButton.setBounds (bar[4]);
    }
    area = area.reduced (tokens::pageMargin, 0).withTrimmedTop (tokens::gap9).withTrimmedBottom (tokens::gap10);

    headerBounds = area.removeFromTop (58);
    area.removeFromTop (tokens::gap5);

    auto tools = area.removeFromTop (34);
    {
        const auto t = L::columns (tools, { L::Item::flexible (100, 108, 0.0f, 8, tokens::gap3), L::Item::flexible (70, 76, 0.0f, 6, tokens::gap5),
            L::Item::flexible (120, 200, 0.0f, 9, tokens::gap3), L::Item::flexible (112, 118, 0.0f, 7, tokens::gap5),
            L::Item::flexible (140, 320, 1.0f, 10, tokens::gap3), L::Item::flexible (110, 150, 0.0f, 8, tokens::gap3), L::Item::flexible (68, 76, 0.0f, 5, 0) });
        addFolderButton.setBounds (t[0]); removeFolderButton.setBounds (t[1]); crateSelector.setBounds (t[2]); smartCrateButton.setBounds (t[3]);
        searchBox.setBounds (t[4]); smartFilter.setBounds (t[5]); clearButton.setBounds (t[6]);
    }

    area.removeFromTop (tokens::gap6);
    for (juce::Component* c : std::initializer_list<juce::Component*> { &promptBox, &buildSetButton, &loadSetButton, &bpmKeyArrangeButton }) c->setVisible (! editingRules);
    for (juce::Component* c : std::initializer_list<juce::Component*> { &ruleName, &ruleBpmLabel, &ruleBpmFrom, &ruleToLabel, &ruleBpmTo, &ruleGenre, &ruleAdded, &ruleMixes, &ruleUnplayed, &ruleSave, &ruleCancel })
        c->setVisible (editingRules);
    auto promptRow = area.removeFromTop (38);
    if (editingRules)
    {
        // One row when it fits, two when it does not: a rule must never be shed.
        const bool two = area.getWidth() < 1130;
        auto second = two ? (area.removeFromTop (tokens::gap4), area.removeFromTop (38)) : juce::Rectangle<int>();
        const std::vector<L::Item> words { L::Item::flexible (110, 170, 1.0f, 9, tokens::gap5), L::Item::fixed (34, 9, 0), L::Item::fixed (66, 9, 0),
                                           L::Item::fixed (24, 9, 0), L::Item::fixed (66, 9, tokens::gap5),
                                           L::Item::flexible (80, 130, 0.6f, 9, tokens::gap5), L::Item::fixed (148, 9, tokens::gap6) };
        const std::vector<L::Item> rest { L::Item::fixed (200, 9, tokens::gap5), L::Item::fixed (126, 9, tokens::gap5), L::Item::flexible (0, 0, two ? 1.0f : 0.0f, 1, 0),
                                          L::Item::fixed (72, 9, tokens::gap3), L::Item::fixed (92, 9, 0) };
        int restWidth = 200 + 126 + 72 + 92 + tokens::gap5 * 2 + tokens::gap3;
        if (! two) second = promptRow.removeFromRight (restWidth);
        const auto a = L::columns (promptRow, words), b = L::columns (second, rest);
        ruleName.setBounds (a[0]); ruleBpmLabel.setBounds (a[1]); ruleBpmFrom.setBounds (a[2]); ruleToLabel.setBounds (a[3]); ruleBpmTo.setBounds (a[4]);
        ruleGenre.setBounds (a[5]); ruleAdded.setBounds (a[6]);
        ruleMixes.setBounds (b[0]); ruleUnplayed.setBounds (b[1]); ruleCancel.setBounds (b[3]); ruleSave.setBounds (b[4]);
    }
    else
    {
        buildSetButton.setBounds (promptRow.removeFromRight (120));
        promptRow.removeFromRight (tokens::gap5);
        loadSetButton.setBounds (promptRow.removeFromRight (112));
        promptRow.removeFromRight (tokens::gap5);
        bpmKeyArrangeButton.setBounds (promptRow.removeFromRight (104));
        promptRow.removeFromRight (tokens::gap5);
        promptBox.setBounds (promptRow);
    }

    area.removeFromTop (tokens::gap6);

    // Keep Up Next continuously visible. Wide layouts use a proper right rail;
    // compact layouts use a shallow bottom drawer so the track table remains usable.
    // Folding applies to the bottom drawer only. On the right rail Up Next has the
    // column to itself, and a folded rail was an empty grey column with a "Show" button.
    compactQueueLayout = area.getHeight() < 500 && area.getWidth() < 820;
    const bool showQueueContents = ! compactQueueLayout || compactQueueExpanded;
    if (area.getWidth() >= 820)
    {
        queueBounds = area.removeFromRight (juce::jlimit (240, 292, area.getWidth() / 3));
        area.removeFromRight (tokens::gap6);

        // Selection intelligence earns space only when it has content. With no
        // selected track the queue expands to use the rail, keeping an empty
        // Preparation card from becoming decorative chrome.
        preparationBounds = {};
        if (const auto* chosen = selectedEntry(); chosen != nullptr)
        {
            auto rail = queueBounds;
            const bool copies = chosen->copyGroup >= 0 || chosen->hiddenCopy;
            const int points = juce::jmin (6, (int) savedPoints.size());
            const int wanted = 150 + (points > 0 ? 24 + points * tokens::hitMin + tokens::gap3 + tokens::hitMin : 54) + (copies ? tokens::hitMin + tokens::gap5 : 0);
            // Up Next keeps its channel buttons and heading whatever the song brings.
            // Folded away, it needs only its heading.
            const int queueKeeps = showQueueContents ? 206 : 24 + 18 + tokens::gap6;   // heading row plus its margins
            const int prepHeight = juce::jlimit (150, juce::jmax (184, rail.getHeight() - queueKeeps), wanted);
            preparationBounds = rail.removeFromTop (prepHeight);
            rail.removeFromTop (tokens::gap6);
            queueBounds = rail;
        }
    }
    else
    {
        preparationBounds = {};
        const int queueHeight = showQueueContents
            ? juce::jlimit (112, 168, area.getHeight() / 3) : 34;
        queueBounds = area.removeFromBottom (queueHeight);
        area.removeFromBottom (tokens::gap6);
    }

    // Details below the tempo, key and length: saved cues and loops, then copies.
    {
        const auto* chosen = selectedEntry();
        auto card = preparationBounds.isEmpty() || chosen == nullptr ? juce::Rectangle<int>() : preparationBounds.reduced (10).withTrimmedTop (130);
        const bool copies = ! card.isEmpty() && (chosen->copyGroup >= 0 || chosen->hiddenCopy);
        copyBounds = copies ? card.removeFromBottom (tokens::hitMin) : juce::Rectangle<int>();
        if (copies) card.removeFromBottom (tokens::gap5);
        copyButton.setVisible (copies);
        if (copies)
        {
            copyButton.setButtonText (chosen->hiddenCopy ? "Put back" : "Hide this copy");
            copyButton.setTooltip (chosen->hiddenCopy ? "Show this copy in the library again"
                                                      : "Take this copy off the list. The file stays on your disk");
            copyButton.setBounds (copyBounds.removeFromRight (112));
        }
        const bool points = ! card.isEmpty() && ! savedPoints.empty() && card.getHeight() >= 24 + tokens::hitMin * 2 + tokens::gap3;
        savedPointsBounds = points ? card : juce::Rectangle<int>();
        for (juce::Component* c : std::initializer_list<juce::Component*> { &savedPointList, &putOnPadButton, &useLoopButton }) c->setVisible (points);
        if (points)
        {
            auto buttons = card.removeFromBottom (tokens::hitMin);
            card.removeFromBottom (tokens::gap3);
            putOnPadButton.setBounds (buttons.removeFromLeft ((buttons.getWidth() - tokens::gap3) / 2));
            buttons.removeFromLeft (tokens::gap3);
            useLoopButton.setBounds (buttons);
            savedPointList.setBounds (card.withTrimmedTop (20));
        }
    }

    auto queueArea = queueBounds.reduced (9);
    auto queueHeader = queueArea.removeFromTop (24);
    queueDisclosureButton.setVisible (compactQueueLayout);
    if (compactQueueLayout)
    {
        queueDisclosureButton.setButtonText (compactQueueExpanded ? "Hide" : "Show");
        queueDisclosureButton.setBounds (queueHeader.removeFromRight (46));
        queueHeader.removeFromRight (tokens::gap3);
    }
    queueCount.setBounds (queueHeader.removeFromRight (88));
    queueTitle.setBounds (queueHeader);
    queueArea.removeFromTop (tokens::gap4);
    deckTargetsBounds = {};
    deckTargetBounds.fill ({});
    if (showQueueContents)
    {
        deckTargetsBounds = queueArea.removeFromTop (72);
        auto targets = deckTargetsBounds.withTrimmedTop (24);
        const int gap = tokens::gap3;
        const int width = (targets.getWidth() - gap * 3) / 4;
        for (int deck = 0; deck < 4; ++deck)
        {
            auto cell = targets.removeFromLeft (deck == 3 ? targets.getWidth() : width);
            deckTargetBounds[(size_t) deck] = cell;
            deckLoadButtons[(size_t) deck].setVisible (true);
            deckLoadButtons[(size_t) deck].setBounds (cell.reduced (1, 1));
            if (deck < 3) targets.removeFromLeft (gap);
        }
        queueArea.removeFromTop (tokens::gap5);
    }
    else
        for (auto& button : deckLoadButtons) { button.setVisible (false); button.setBounds ({}); }
    queueList.setVisible (showQueueContents);
    loadNextButton.setVisible (showQueueContents);
    queuePreviewButton.setVisible (showQueueContents);
    queueUpButton.setVisible (showQueueContents);
    queueDownButton.setVisible (showQueueContents);
    queueRemoveButton.setVisible (showQueueContents);
    queueClearButton.setVisible (showQueueContents);
    if (! showQueueContents)
    {
        queueList.setBounds ({});
        loadNextButton.setBounds ({});
        queuePreviewButton.setBounds ({});
        queueUpButton.setBounds ({});
        queueDownButton.setBounds ({});
        queueRemoveButton.setBounds ({});
        queueClearButton.setBounds ({});
        queueEmptyLabel.setVisible (false);
        queueEmptyLabel.setBounds ({});
    }
    else
    {
    auto queueActions = queueArea.removeFromBottom (60);
    auto primaryQueueActions = queueActions.removeFromTop (28);
    const int primaryWidth = (primaryQueueActions.getWidth() - tokens::gap3) / 2;
    loadNextButton.setBounds (primaryQueueActions.removeFromLeft (primaryWidth));
    primaryQueueActions.removeFromLeft (tokens::gap3);
    queuePreviewButton.setBounds (primaryQueueActions);
    queueActions.removeFromTop (tokens::gap3);
    const int compactButton = juce::jmax (1, queueActions.getWidth() / 4);
    queueUpButton.setBounds (queueActions.removeFromLeft (compactButton));
    queueDownButton.setBounds (queueActions.removeFromLeft (compactButton));
    queueRemoveButton.setBounds (queueActions.removeFromLeft (compactButton));
    queueClearButton.setBounds (queueActions);
    queueArea.removeFromBottom (tokens::gap4);
    queueList.setBounds (queueArea);
    queueEmptyLabel.setBounds (queueArea.reduced (14));
    queueEmptyLabel.setVisible (playQueue.empty());
    }

    auto prep = area.removeFromBottom (30);
    favouriteButton.setBounds (prep.removeFromLeft (120));
    prep.removeFromLeft (tokens::gap4);
    ratingBox.setBounds (prep.removeFromLeft (92));
    prep.removeFromLeft (tokens::gap4);
    tagsBox.setBounds (prep);
    area.removeFromBottom (tokens::gap5);

    // What is being heard, and where in it. Preview and Stop are in the bar.
    auto previewArea = area.removeFromBottom (48);
    auto previewHeading = previewArea.removeFromTop (19);
    previewTime.setBounds (previewHeading.removeFromRight (100));
    previewHeading.removeFromRight (tokens::gap4);
    previewTitle.setBounds (previewHeading);
    previewArea.removeFromTop (3);
    previewPosition.setBounds (previewArea);
    area.removeFromBottom (tokens::gap6);
    tableBounds = area;
    table.setBounds (tableBounds);
}

bool MusicLibraryView::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& path : files)
    {
        const juce::File file (path);
        if (file.isDirectory() || stemdeck::drag::isSupportedAudioFile (file))
            return true;
    }
    return false;
}

void MusicLibraryView::fileDragEnter (const juce::StringArray&, int, int)
{
    fileDragOver = true;
    repaint();
}

void MusicLibraryView::fileDragMove (const juce::StringArray&, int x, int y)
{
    const int deck = deckTargetAt ({ x, y });
    if (deckDragOver != deck)
    {
        deckDragOver = deck;
        repaint (queueBounds);
    }
}

void MusicLibraryView::fileDragExit (const juce::StringArray&)
{
    fileDragOver = false;
    deckDragOver = -1;
    repaint();
}

void MusicLibraryView::filesDropped (const juce::StringArray& files, int x, int y)
{
    fileDragOver = false;
    juce::Array<juce::File> imported;
    for (const auto& path : files)
        imported.add (juce::File (path));
    addFiles (imported);
    const int deck = deckTargetAt ({ x, y });
    if (deck >= 0 && ! imported.isEmpty() && onLoadDeck)
    {
        onLoadDeck (imported.getFirst(), deck);
        dequeueLoadedFile (imported.getFirst());
    }
    else if (queueBounds.contains (x, y))
        for (const auto& file : imported)
            enqueueFile (file);
    deckDragOver = -1;
    repaint();
}

bool MusicLibraryView::isInterestedInDragSource (const SourceDetails& details)
{
    return ! stemdeck::drag::audioFiles (details.description).isEmpty();
}

void MusicLibraryView::itemDragEnter (const SourceDetails& details)
{
    deckDragOver = deckTargetAt (details.localPosition);
    queueDragOver = deckDragOver < 0 && queueBounds.contains (details.localPosition);
    repaint (queueBounds);
}

void MusicLibraryView::itemDragMove (const SourceDetails& details)
{
    const int deck = deckTargetAt (details.localPosition);
    const bool over = deck < 0 && queueBounds.contains (details.localPosition);
    if (queueDragOver != over || deckDragOver != deck)
    {
        queueDragOver = over;
        deckDragOver = deck;
        repaint (queueBounds);
    }
}

void MusicLibraryView::itemDragExit (const SourceDetails&)
{
    queueDragOver = false;
    deckDragOver = -1;
    repaint (queueBounds);
}

void MusicLibraryView::itemDropped (const SourceDetails& details)
{
    queueDragOver = false;
    const int deck = deckTargetAt (details.localPosition);
    const auto files = stemdeck::drag::audioFiles (details.description);
    if (deck >= 0 && ! files.isEmpty() && onLoadDeck)
    {
        onLoadDeck (files.getFirst(), deck);
        dequeueLoadedFile (files.getFirst());
    }
    else if (queueBounds.contains (details.localPosition))
    {
        addFiles (files);
        for (const auto& file : files)
            enqueueFile (file);
    }
    deckDragOver = -1;
    repaint (queueBounds);
}

void MusicLibraryView::paint (juce::Graphics& g)
{
    using namespace stemdeck;
    g.fillAll (tokens::c (tokens::bgApp));            // the Blocks white ground
    g.setColour (tokens::c (tokens::barFace));
    g.fillRect (actionBarBounds);

    if (! preparationBounds.isEmpty())
    {
        const int row = table.getSelectedRow();
        const Entry* selected = juce::isPositiveAndBelow (row, (int) view.size())
                              ? &entries[(size_t) view[(size_t) row]] : nullptr;
        if (selected != nullptr)
        {
            auto prep = preparationBounds.reduced (10);
            g.setColour (tokens::c (tokens::bgPanel2));
            g.fillRoundedRectangle (preparationBounds.toFloat(), tokens::radiusWell);

            auto heading = prep.removeFromTop (18);
            g.setColour (tokens::c (tokens::fgTertiary));
            g.setFont (tokens::ui (tokens::tSmall));
            g.drawText ("Selected track", heading, juce::Justification::centredLeft);
            g.drawText (! selected->present ? "Missing" : selected->analyzed ? "Ready" : "Not analysed yet",
                        heading, juce::Justification::centredRight);

            prep.removeFromTop (6);
            g.setColour (tokens::c (tokens::fgPrimary));
            g.setFont (tokens::display (17.0f));
            g.drawFittedText (selected->title, prep.removeFromTop (24),
                              juce::Justification::centredLeft, 1);
            g.setColour (tokens::c (tokens::fgMuted));
            g.setFont (tokens::ui (tokens::tSmall));
            g.drawFittedText (selected->artist.isNotEmpty() ? selected->artist + (selected->album.isNotEmpty() ? u8 ("  \xe2\x80\xa2  ") + selected->album : juce::String())
                                                         : selected->file.getParentDirectory().getFileName(),
                              prep.removeFromTop (15), juce::Justification::centredLeft, 1);

            prep.removeFromTop (9);
            auto metrics = prep.removeFromTop (48);
            const int gap = tokens::gap3;
            const int metricWidth = (metrics.getWidth() - gap * 2) / 3;
            const std::array<juce::String, 3> labels { "BPM", "Key", "Length" };
            const std::array<juce::String, 3> values {
                selected->bpm > 1.0f ? juce::String (selected->bpm, 1) : juce::String ("--"),
                selected->keyPitchClass >= 0
                    ? camelotCode (selected->keyPitchClass, selected->keyMinor)
                    : juce::String ("--"),
                formatLength (selected->lengthSeconds)
            };
            for (int metric = 0; metric < 3; ++metric)
            {
                auto cell = metrics.removeFromLeft (metric == 2 ? metrics.getWidth() : metricWidth);
                if (metric < 2) metrics.removeFromLeft (gap);
                g.setColour (tokens::c (tokens::blockOff));
                g.fillRoundedRectangle (cell.toFloat(), tokens::radiusControl);
                g.setColour (tokens::c (tokens::fgMuted));
                g.setFont (tokens::ui (tokens::tSmall));
                g.drawText (labels[(size_t) metric], cell.removeFromTop (16),
                            juce::Justification::centred);
                g.setColour (tokens::c (tokens::fgPrimary));
                g.setFont (tokens::display (16.0f));
                g.drawText (values[(size_t) metric], cell, juce::Justification::centred);
            }

            if (! copyBounds.isEmpty())
            {
                const int others = (int) std::count_if (entries.begin(), entries.end(), [selected] (const Entry& e) { return e.copyGroup >= 0 && e.copyGroup == selected->copyGroup; }) - 1;
                g.setColour (tokens::c (tokens::fgSecondary));
                g.setFont (tokens::ui (tokens::tSmall));
                g.drawFittedText (selected->hiddenCopy ? "A copy you hid"
                                      : juce::String (others) + (others == 1 ? " other copy: " : " other copies: ") + (selected->sameFile ? "the same file" : "same title and length"),
                                  copyBounds.withTrimmedRight (tokens::gap5), juce::Justification::centredLeft, 2);
            }
            prep.removeFromTop (6);
            if (! savedPointsBounds.isEmpty())
            {
                const auto* imported = findImported (selected->file.getFullPathName());
                g.setColour (tokens::c (tokens::fgTertiary));
                g.setFont (tokens::ui (tokens::tSmall, true));
                g.drawText ("Saved cues and loops" + (imported != nullptr && imported->source.isNotEmpty() ? " from " + imported->source : juce::String()),
                            savedPointsBounds.withHeight (18), juce::Justification::centredLeft);
            }
            else if (copyBounds.isEmpty() || prep.getHeight() > 70)
            {
                g.setColour (tokens::c (tokens::fgTertiary));
                g.setFont (tokens::ui (tokens::tSmall, true));
                g.drawText ("Notes", prep.removeFromTop (16), juce::Justification::centredLeft);
                g.setColour (tokens::c (tokens::fgMuted));
                g.setFont (tokens::ui (tokens::tSmall));
                g.drawFittedText (selected->notes.isNotEmpty() ? selected->notes : juce::String ("Add tags or notes below the list."),
                                  prep.withHeight (juce::jmin (30, prep.getHeight())), juce::Justification::topLeft, 2);
            }
        }
    }

    if (! queueBounds.isEmpty())
    {
        g.setColour (tokens::c (tokens::bgPanel2));
        g.fillRoundedRectangle (queueBounds.toFloat(), tokens::radiusWell);
        if (queueDragOver)
        {
            g.setColour (tokens::c (tokens::blockInk).withAlpha (0.08f));
            g.fillRoundedRectangle (queueBounds.toFloat(), tokens::radiusWell);
        }
        if (playQueue.empty())
        {
            g.setColour (tokens::c (tokens::fgMuted));
            g.setFont (tokens::ui (tokens::tBody));
            g.drawFittedText (queueDragOver ? "Drop to add it to Up next"
                                           : "Queue tracks here for your next move",
                              queueList.getBounds().reduced (14), juce::Justification::centred, 2);
        }
    }

    if (! deckTargetsBounds.isEmpty())
    {
        g.setColour (tokens::c (tokens::fgTertiary));
        g.setFont (tokens::ui (tokens::tSmall));
        g.drawText ("Load onto a channel, or drop here",
                    deckTargetsBounds.withHeight (18), juce::Justification::centredLeft);
        if (juce::isPositiveAndBelow (deckDragOver, 4))
        {
            const auto target = deckTargetBounds[(size_t) deckDragOver].toFloat().expanded (2.0f);
            g.setColour (tokens::c (tokens::blockInk).withAlpha (0.12f));
            g.fillRoundedRectangle (target, tokens::radiusControl);
        }
    }

    auto header = headerBounds;
    g.setColour (tokens::c (tokens::fgPrimary));
    g.setFont (tokens::display (22.0f));
    g.drawText ("Library", header.removeFromTop (29), juce::Justification::centredLeft);
    g.setColour (tokens::c (tokens::fgTertiary));
    g.setFont (tokens::ui (tokens::tBody));
    g.drawFittedText ("Find a track, hear it, and send it to a channel",
                      header, juce::Justification::centredLeft, 1);

    if (! table.isVisible() && ! tableBounds.isEmpty())
    {
        auto empty = tableBounds.reduced (8).withSizeKeepingCentre (
            juce::jmin (440, tableBounds.getWidth() - 16),
            juce::jmin (190, tableBounds.getHeight() - 16));
        g.setColour (tokens::c (tokens::bgWell));
        g.fillRoundedRectangle (empty.toFloat(), tokens::radiusWell);

        auto content = empty.reduced (24, 20);
        auto icon = content.removeFromTop (42).withSizeKeepingCentre (42, 42).toFloat();
        g.setColour (tokens::c (tokens::blockInk));
        g.fillEllipse (icon);
        g.setColour (tokens::c (tokens::barText));
        g.drawHorizontalLine ((int) icon.getCentreY(), icon.getX() + 12.0f, icon.getRight() - 12.0f);
        g.drawVerticalLine ((int) icon.getCentreX(), icon.getY() + 12.0f, icon.getBottom() - 12.0f);
        content.removeFromTop (12);
        g.setColour (tokens::c (tokens::fgPrimary));
        g.setFont (tokens::display (20.0f));
        g.drawText ("Add your music", content.removeFromTop (25),
                    juce::Justification::centred);
        g.setColour (tokens::c (tokens::fgTertiary));
        g.setFont (tokens::ui (tokens::tBody));
        g.drawFittedText ("Choose a folder. Songboard finds each track's tempo and key while you work.",
                          content, juce::Justification::centred, 2, 1.0f);
    }

    if (fileDragOver)
    {
        auto target = getLocalBounds().reduced (8).toFloat();
        g.setColour (tokens::c (tokens::blockInk).withAlpha (0.06f));
        g.fillRoundedRectangle (target, tokens::radiusPanel);
        g.setColour (tokens::c (tokens::fgPrimary));
        g.setFont (tokens::display (20.0f));
        g.drawText ("Add to the library", target.toNearestInt(), juce::Justification::centred);
    }
}

// ── Smart crate rules, saved points, and the actions tests and tools use ─────
void MusicLibraryView::editSmartCrate()
{
    if (editingRules) return;
    const int i = selectedCrateIndex();
    const bool change = i >= 0 && crates[(size_t) i].smart;
    editingCrate = change ? crates[(size_t) i].id : 0;
    draftRules = change ? crates[(size_t) i].rules : stemdeck::library::SmartRules();
    ruleName.setText (change ? crates[(size_t) i].name : juce::String(), false);
    writeRules (draftRules);
    editingRules = true;
    ruleSave.setEnabled (! (draftRules == stemdeck::library::SmartRules()));
    refreshSmartCrateButton();
    resized(); repaint();
    rebuildView();
    if (isShowing()) (change ? ruleBpmFrom : ruleName).grabKeyboardFocus();
}

void MusicLibraryView::writeRules (const stemdeck::library::SmartRules& r)
{
    auto number = [] (float v) { return v > 0.0f ? juce::String (v, std::abs (v - std::round (v)) < 0.005f ? 0 : 1) : juce::String(); };
    ruleBpmFrom.setText (number (r.bpmFrom), false);
    ruleBpmTo.setText (number (r.bpmTo), false);
    ruleGenre.setText (r.genre, false);
    ruleAdded.setSelectedId (r.addedWithinDays + 1, juce::dontSendNotification);
    if (ruleAdded.getSelectedId() == 0) ruleAdded.setText ("Added in " + juce::String (r.addedWithinDays) + " days", juce::dontSendNotification);
    ruleMixes.setToggleState (r.mixesWithPlaying, juce::dontSendNotification);
    ruleUnplayed.setToggleState (r.notPlayedYet, juce::dontSendNotification);
}

void MusicLibraryView::readRules()
{
    if (! editingRules) return;
    auto& r = draftRules;
    r.bpmFrom = juce::jlimit (0.0f, 999.0f, ruleBpmFrom.getText().getFloatValue());
    r.bpmTo = juce::jlimit (0.0f, 999.0f, ruleBpmTo.getText().getFloatValue());
    r.genre = ruleGenre.getText().trim();
    if (ruleAdded.getSelectedId() > 0) r.addedWithinDays = ruleAdded.getSelectedId() - 1;
    r.mixesWithPlaying = ruleMixes.getToggleState();
    r.notPlayedYet = ruleUnplayed.getToggleState();
    ruleSave.setEnabled (! (r == stemdeck::library::SmartRules()));   // no rule would be every song
    rebuildView();
}

void MusicLibraryView::closeRules (bool keep)
{
    if (! editingRules) return;
    const auto rules = draftRules; const auto id = editingCrate;
    editingRules = false; editingCrate = 0;
    if (keep) saveSmartCrate (id, ruleName.getText(), rules);
    refreshSmartCrateButton();
    resized(); repaint();
    rebuildView();
}

void MusicLibraryView::refreshSmartCrateButton()
{
    const int i = selectedCrateIndex();
    smartCrateButton.setButtonText (i >= 0 && crates[(size_t) i].smart ? "Edit rules" : "+ Smart crate");
    smartCrateButton.setEnabled (! editingRules);
}

void MusicLibraryView::refreshSavedPoints()
{
    const auto* entry = selectedEntry();
    const auto file = entry != nullptr ? entry->file : juce::File();
    savedPoints.clear();
    if (const auto* s = entry != nullptr ? findImported (file.getFullPathName()) : nullptr)
    {
        for (const auto& c : s->memoryCues) { SavedPoint p; p.cue = c; savedPoints.push_back (p); }
        for (const auto& l : s->loops)
        {
            SavedPoint p; p.isLoop = true; p.loop = l;
            p.cue = { -1, l.start, l.name, l.hasColour, l.colour };
            savedPoints.push_back (p);
        }
        std::stable_sort (savedPoints.begin(), savedPoints.end(), [] (const auto& a, const auto& b) { return a.cue.seconds < b.cue.seconds; });
    }
    savedPointList.updateContent();
    if (file != savedPointsFor) { savedPointList.deselectAllRows(); if (! savedPoints.empty()) savedPointList.selectRow (0); }
    savedPointsFor = file;
    savedPointList.repaint();
    refreshSavedPointButtons();
}

void MusicLibraryView::refreshSavedPointButtons()
{
    const int row = savedPointList.getSelectedRow();
    const bool valid = juce::isPositiveAndBelow (row, (int) savedPoints.size());
    putOnPadButton.setEnabled (valid);
    useLoopButton.setEnabled (valid && savedPoints[(size_t) row].isLoop);
}

juce::String MusicLibraryView::SavedPointModel::getNameForRow (int row)
{
    if (! juce::isPositiveAndBelow (row, (int) owner.savedPoints.size())) return {};
    const auto& p = owner.savedPoints[(size_t) row];
    return (p.isLoop ? "Loop " : "Cue ") + p.cue.name + (p.cue.name.isEmpty() ? "at " : " at ") + formatLength (p.cue.seconds)
         + (p.isLoop ? " to " + formatLength (p.loop.end) : juce::String());
}

void MusicLibraryView::SavedPointModel::paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected)
{
    using namespace stemdeck;
    if (! juce::isPositiveAndBelow (row, (int) owner.savedPoints.size())) return;
    const auto& p = owner.savedPoints[(size_t) row];
    auto r = juce::Rectangle<int> (0, 0, width, height).reduced (0, 1);
    if (selected) { g.setColour (tokens::c (tokens::bgControlHover)); g.fillRoundedRectangle (r.toFloat(), tokens::radiusInner); }
    r.reduce (tokens::gap4, 0);
    // The colour the other app gave it. A small mark only, so it cannot be read as a stem.
    const auto dot = r.removeFromLeft (10).withSizeKeepingCentre (8, 8).toFloat();
    if (p.cue.hasColour) { g.setColour (juce::Colour (0xff000000 | p.cue.colour)); g.fillEllipse (dot); }
    else                 { g.setColour (tokens::c (tokens::fgMuted)); g.drawEllipse (dot.reduced (0.5f), 1.0f); }
    r.removeFromLeft (tokens::gap5);
    g.setColour (tokens::c (tokens::fgSecondary));
    g.setFont (tokens::ui (tokens::tSmall));
    const auto when = formatLength (p.cue.seconds) + (p.isLoop ? u8 ("\xe2\x80\x93") + formatLength (p.loop.end) : juce::String());
    g.drawText (when, r.removeFromRight (84), juce::Justification::centredRight);
    g.setColour (tokens::c (tokens::fgPrimary));
    g.setFont (tokens::ui (tokens::tBody));
    g.drawText (p.cue.name.isNotEmpty() ? p.cue.name : juce::String (p.isLoop ? "Loop" : "Cue"), r, juce::Justification::centredLeft, true);
}

void MusicLibraryView::SavedPointModel::listBoxItemDoubleClicked (int row, const juce::MouseEvent&)
{
    if (! juce::isPositiveAndBelow (row, (int) owner.savedPoints.size())) return;
    if (owner.savedPoints[(size_t) row].isLoop) owner.useSelectedLoop(); else owner.putSelectedPointOnPad();
}

void MusicLibraryView::putSelectedPointOnPad()
{
    const int row = savedPointList.getSelectedRow();
    if (juce::isPositiveAndBelow (row, (int) savedPoints.size()) && onPutCueOnPad) onPutCueOnPad (savedPointsFor, savedPoints[(size_t) row].cue);
}

void MusicLibraryView::useSelectedLoop()
{
    const int row = savedPointList.getSelectedRow();
    if (juce::isPositiveAndBelow (row, (int) savedPoints.size()) && savedPoints[(size_t) row].isLoop && onUseLoop) onUseLoop (savedPointsFor, savedPoints[(size_t) row].loop);
}

void MusicLibraryView::setSearchText (const juce::String& text)
{
    searchBox.setText (text, false);
    filterText = text.trim().toLowerCase();
    rebuildView();
}

void MusicLibraryView::showFilter (int filterId)
{
    smartFilter.setSelectedId (filterId, juce::dontSendNotification);
    smartFilterId = filterId;
    rebuildView();
}

juce::File MusicLibraryView::getShownFile (int row) const
{
    return juce::isPositiveAndBelow (row, (int) view.size()) ? entries[(size_t) view[(size_t) row]].file : juce::File();
}
