#pragma once

#include <JuceHeader.h>
#include "TrackAnalysis.h"
#include "DesignTokens.h"
#include "StemDeckDragPayload.h"
#include "LibraryStore.h"
#include "KeyMatch.h"
#include <unordered_map>

/**
 * Music library panel — a sortable, searchable track table with BPM / key
 * columns and harmonic (Camelot) codes, plus folder "crates".
 *
 * Heavy lifting reuses the suite's TrackAnalyzer (BPM + key detection), run on
 * a background pool so the UI never blocks: first the rows on screen, then the
 * crate being shown, then everything else, and not at all while something plays or
 * records. Everything it knows is kept in the library database (LibraryStore).
 *
 * Double-clicking auditions a row. Explicit Load / set-builder actions route into
 * the editor's deck-loading path so browsing never changes the live set by accident.
 */
class MusicLibraryView final : public juce::Component,
                               public juce::FileDragAndDropTarget,
                               public juce::DragAndDropTarget,
                               private juce::TableListBoxModel,
                               private juce::Timer
{
public:
    struct PreviewState
    {
        juce::File file;
        bool loading = false;
        bool playing = false;
        bool failed = false;
        bool routedToDedicatedCue = false;
        double positionSeconds = 0.0;
        double durationSeconds = 0.0;
    };

    // keepOnDisk: use the library database; false keeps everything in memory.
    MusicLibraryView (juce::AudioFormatManager& formatManager, bool keepOnDisk);
    ~MusicLibraryView() override;

    std::function<void(const juce::File&)> onLoadFile;
    std::function<void(const juce::File&, int)> onLoadDeck;
    std::function<void(const juce::File&, std::function<void(bool)>)> onLoadQueuedFile;
    std::function<void(const std::array<juce::File, 4>&)> onLoadSet;   // confirmed set proposal → decks A-D
    std::function<void(const juce::File&)> onTogglePreview;
    std::function<void()> onStopPreview;
    std::function<void(double)> onSeekPreviewSeconds;
    std::function<PreviewState()> getPreviewState;
    // True while anything plays or records: analysis and file reading wait.
    std::function<bool()> isBusy;
    // The songs sounding now and the key each one sounds in (after any pitch change).
    struct PlayingSong { juce::File file; stemdeck::keymatch::Key key; };
    std::function<std::vector<PlayingSong>()> getPlayingSongs;
    // An imported cue or loop start, for a pad of the channel that has this song.
    std::function<void(const juce::File&, const stemdeck::djimport::Cue&)> onPutCueOnPad;
    std::function<void(const juce::File&, const stemdeck::djimport::Loop&)> onUseLoop;
    std::function<void(const juce::File&)> onAnalysisStarted;   // tests: the order work is taken in

    void addFolderInteractive();             // opens a chooser, then scans
    void addFolder (const juce::File& folder, bool persist = true);
    void addFiles (const juce::Array<juce::File>& files);
    void restorePersistedCrates();           // reload saved crates on launch

    // Crates and playlists brought over from rekordbox, Traktor or Serato. Each is an
    // ordered list of files, kept and restored like a folder crate. A crate with the
    // same name is replaced, so importing again updates it. Returns how many of the
    // files exist on this computer and were added to the library.
    struct ImportedCrate { juce::String name; juce::StringArray paths; };
    int addImportedCrates (const std::vector<ImportedCrate>& crates);
    int getImportedCrateCount() const noexcept;

    // What an import brought for each song: names (they fill blanks, never replace
    // what the file's own tags said), memory cues, loops, cue names and colours, grid.
    void addImportedLibrary (const stemdeck::djimport::Library& lib);
    int  setUseImportedGrids (const stemdeck::djimport::Library& lib, bool use);   // returns how many can be used
    // Null if nothing was imported for this path. Valid until the next import or save.
    const stemdeck::djimport::Stored* findImported (const juce::String& path);
    // THE HOOK FOR DRAWING PADS: the name and colour the user's other app (or a saved
    // cue put on a pad here) gave this pad. Empty once the pad has been moved, as the
    // name belonged to the old spot. Cheap enough to call from a 30 Hz refresh.
    struct PadLabel { juce::String name; bool hasColour = false; juce::uint32 colour = 0; };
    PadLabel getPadLabel (const juce::File& song, int pad, double padSeconds);
    void rememberPad (const juce::File& song, int pad, const stemdeck::djimport::Cue&);

    // Smart crates: rules, not a list. An id of 0 makes a new one.
    juce::int64 saveSmartCrate (juce::int64 id, const juce::String& name, const stemdeck::library::SmartRules&);
    bool showCrate (const juce::String& name);       // selects it; false if there is none
    void editSmartCrate();                           // opens the rules of the crate shown, or of a new one

    // What the table shows, and the same actions its controls do.
    stemdeck::library::LibraryStore& getStore() noexcept { return *store; }
    void setSearchText (const juce::String&);
    void showFilter (int filterId);
    int  getNumShown() const noexcept { return (int) view.size(); }
    juce::File getShownFile (int row) const;
    int  getNumSongs() const;                        // in the library, hidden copies included
    void selectShownRow (int row) { table.selectRow (row); }
    int  getNumSavedPoints() const noexcept { return (int) savedPoints.size(); }
    bool isWorkIdle() const;                         // nothing running and nothing left to do
    enum Filter { allTracks = 1, ready, analyzing, missing, playedRecently, minorKeys, majorKeys, slow, medium, fast,
                  favourites, topRated, duplicates, needsPrep, hiddenCopies };
    // Says something in the bar for a few seconds; the song count comes back after.
    void showStatus (const juce::String&);

    // The performance queue is intentionally owned by the library: it remains
    // available while moving between surfaces and feeds the normal guarded deck
    // loader instead of creating a second playback path.
    bool enqueueFile (const juce::File& file);
    bool loadNextQueued();
    bool removeQueuedTrack (int index);
    // A song loaded onto a channel leaves Up next (its first place there).
    bool dequeueLoadedFile (const juce::File& file);
    bool moveQueuedTrack (int fromIndex, int toIndex);
    void clearQueue();
    int getQueueSize() const noexcept { return (int) playQueue.size(); }
    int getSelectedQueueRow() const { return queueList.getSelectedRow(); }   // -1: none
    // The library's title for a song, or {} when it has none. Channels, Arrange blocks and
    // the export's track list show it rather than the file name (2026-12-19).
    juce::String titleFor (const juce::File& file) const;
    juce::String titleForName (const juce::String& fileStem) const;   // by file name, no extension
    juce::File getQueuedFile (int index) const;

    // Generative set builder: parse BPM / key / mood from a free-text prompt and
    // rank the analyzed library by BPM proximity + Camelot harmony + mood bias.
    void buildSetFromPrompt (const juce::String& prompt);
    // Build a playable sequence from the current filtered library. The selected
    // track is used as the anchor when possible; otherwise the lowest normalized
    // tempo starts the route. The first four picks become a protected A-D proposal.
    void arrangeByBpmAndKey();

    // Read access for Rekordbox export (analyzed tracks only).
    struct ExportEntry { juce::File file; float bpm = 0.0f; int keyPitchClass = -1; bool keyMinor = false; };
    std::vector<ExportEntry> getAnalyzedEntries() const;

    void resized() override;
    void paint (juce::Graphics&) override;
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray&, int, int) override;
    void fileDragMove (const juce::StringArray&, int, int) override;
    void fileDragExit (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray& files, int, int) override;
    bool isInterestedInDragSource (const SourceDetails&) override;
    void itemDragEnter (const SourceDetails&) override;
    void itemDragMove (const SourceDetails&) override;
    void itemDragExit (const SourceDetails&) override;
    void itemDropped (const SourceDetails&) override;

private:
    enum ColumnId { colIndex = 1, colTitle, colBpm, colKey, colLength, colStatus, colArtist };

    struct Entry : stemdeck::library::Track
    {
        bool present = true;         // the file was there when last looked (never asked while drawing)
        bool working = false;        // being analysed now
        std::string sortKey;         // title, for natural order without re-reading it
        int  titleRank = 0;
        int  copyGroup = -1;         // songs with the same number are copies of each other
        bool sameFile = false;       // ...and at least one has exactly the same content
    };
    struct FileFacts { juce::File file; juce::int64 modifiedMs = 0, size = 0; bool present = true; };
    static bool sameFileTime (juce::int64 a, juce::int64 b) noexcept;
    struct SavedPoint { bool isLoop = false; stemdeck::djimport::Cue cue; stemdeck::djimport::Loop loop; };

    struct SavedPointModel final : public juce::ListBoxModel
    {
        explicit SavedPointModel (MusicLibraryView& ownerIn) : owner (ownerIn) {}
        int getNumRows() override { return (int) owner.savedPoints.size(); }
        void paintListBoxItem (int, juce::Graphics&, int, int, bool) override;
        void selectedRowsChanged (int) override { owner.refreshSavedPointButtons(); }
        void listBoxItemDoubleClicked (int, const juce::MouseEvent&) override;
        juce::String getNameForRow (int) override;
        MusicLibraryView& owner;
    };

    struct QueueListModel final : public juce::ListBoxModel
    {
        explicit QueueListModel (MusicLibraryView& ownerIn) : owner (ownerIn) {}
        int getNumRows() override;
        void paintListBoxItem (int row, juce::Graphics&, int width, int height,
                               bool selected) override;
        void selectedRowsChanged (int lastRowSelected) override;
        void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override;
        juce::var getDragSourceDescription (const juce::SparseSet<int>& rows) override;
        MusicLibraryView& owner;
    };

    // TableListBoxModel
    int  getNumRows() override;
    void paintRowBackground (juce::Graphics&, int row, int width, int height, bool selected) override;
    void paintCell (juce::Graphics&, int row, int col, int width, int height, bool selected) override;
    void cellDoubleClicked (int row, int col, const juce::MouseEvent&) override;
    void selectedRowsChanged (int lastRowSelected) override;
    void sortOrderChanged (int newSortColumnId, bool isForwards) override;
    juce::var getDragSourceDescription (const juce::SparseSet<int>& rows) override;
    void timerCallback() override;

    void rebuildView();
    void scanFolder (const juce::File& folder);
    void importDiscoveredFiles (std::shared_ptr<std::vector<FileFacts>> files, size_t startIndex);
    bool addAudioFile (const juce::File& file);
    bool addFacts (const FileFacts&);
    static FileFacts factsOf (const juce::File&);
    void loadLibrary();
    void checkFilesArePresent();
    Entry* findEntry (const juce::File&);
    const Entry* selectedEntry() const;
    void save (Entry&);
    void titleChanged (int index);
    void refreshTitleOrder();
    void viewNeedsRebuild() { viewDirty = true; }
    void refreshCount();

    // Background work. Taken from the message thread, run on the pools below.
    struct Work
    {
        Work() { formats.registerBasicFormats(); }
        bool shouldStop() const { return paused.load() || stopping.load(); }
        juce::AudioFormatManager formats;
        std::atomic<bool> paused { false }, stopping { false };
    };
    struct AnalysisResult { TrackAnalysis analysis; double lengthSeconds = 0.0; FileFacts facts; bool givenUp = false; };
    static AnalysisResult analyseFile (Work&, const juce::File&);
    struct FileResult { juce::String path, value; stemdeck::djimport::Names names; bool done = false; };
    enum class FileJob { names, sampledHash, fullHash };
    void pumpWork();
    int  nextToAnalyse();
    void startAnalysis (int index);
    void finishAnalysis (const juce::File&, const AnalysisResult&);
    void startFileJob (FileJob, std::vector<int>& from, size_t howMany);
    void finishFileJob (FileJob, const std::vector<FileResult>&);
    void refreshDuplicates();
    void followPlayingSongs();

    const stemdeck::library::SmartRules* activeRules() const;
    bool matches (const Entry&, const stemdeck::library::SmartRules&, juce::int64 now) const;
    void closeRules (bool keep);
    void readRules();
    void writeRules (const stemdeck::library::SmartRules&);
    void refreshSmartCrateButton();
    int  selectedCrateIndex() const;
    void refreshSavedPoints();
    void refreshSavedPointButtons();
    void putSelectedPointOnPad();
    void useSelectedLoop();
    void hideOrShowSelectedCopy();

    static juce::String camelotCode (int pitchClass, bool minor);
    static juce::Colour camelotColour (int pitchClass, bool minor);

    void refreshCrateSelector();
    void removeSelectedCrate();
    juce::File selectedFile() const;
    void toggleSelectedPreview();
    void enqueueSelected();
    void selectQueueRowFor (const juce::File& file);
    void previewQueuedSelection();
    void refreshQueueControls();
    int deckTargetAt (juce::Point<int>) const;
    void markFileLoaded (const juce::File& file);
    void saveQueue();
    void loadProposedSet();
    void refreshPreparationControls();
    void saveSelectedPreparationMetadata();

    const bool keepOnDisk;

    juce::TableListBox table { "library", this };
    juce::TextEditor    searchBox;
    juce::TextEditor    promptBox;                       // AI set builder prompt
    juce::TextButton    buildSetButton { "Suggest a set" };
    juce::TextButton    bpmKeyArrangeButton { "Tempo order" };
    juce::TextButton    loadSetButton { "Load the set" };
    juce::TextButton    addFolderButton { "+ Folder" };
    juce::TextButton    removeFolderButton { "Remove" };
    juce::TextButton    smartCrateButton { "+ Smart crate" };
    juce::TextButton    clearButton     { "Tidy up" };
    juce::TextButton    loadButton      { "Load" };
    juce::TextButton    queueButton     { "Add to Up next" };
    juce::TextButton    previewButton   { "Preview" };
    juce::TextButton    stopPreviewButton { "Stop" };
    juce::Slider        previewPosition;
    juce::Label         previewTitle;
    juce::Label         previewTime;
    juce::ComboBox      crateSelector;
    juce::ComboBox      smartFilter;
    juce::Label         countLabel;
    juce::ToggleButton  favouriteButton { "Favourite" };
    juce::ComboBox      ratingBox;
    juce::TextEditor    tagsBox;

    // The rules of the smart crate being made or changed; the table follows as they change.
    juce::TextEditor    ruleName, ruleBpmFrom, ruleBpmTo, ruleGenre;
    juce::Label         ruleBpmLabel { {}, "BPM" }, ruleToLabel { {}, "to" };   // what the two numbers are once they are filled in
    juce::ComboBox      ruleAdded;
    juce::ToggleButton  ruleMixes { "Mixes with what's playing" };
    juce::ToggleButton  ruleUnplayed { "Not played yet" };
    juce::TextButton    ruleSave { "Save crate" }, ruleCancel { "Cancel" };

    // Song details: what the other app saved on this song, and copies of it.
    SavedPointModel     savedPointModel { *this };
    juce::ListBox       savedPointList { "saved-points", &savedPointModel };
    juce::TextButton    putOnPadButton { "Put on a pad" }, useLoopButton { "Use this loop" };
    juce::TextButton    copyButton { "Hide this copy" };

    QueueListModel      queueListModel { *this };
    juce::ListBox       queueList { "up-next", &queueListModel };
    juce::Label         queueEmptyLabel;
    juce::Label         queueTitle;
    juce::Label         queueCount;
    juce::TextButton    queueDisclosureButton { "Show" };
    juce::TextButton    loadNextButton { "Load next" };
    juce::TextButton    queuePreviewButton { "Preview" };
    juce::TextButton    queueUpButton { "Up" };
    juce::TextButton    queueDownButton { "Down" };
    juce::TextButton    queueRemoveButton { "Remove" };
    juce::TextButton    queueClearButton { "Clear" };
    std::array<juce::TextButton, 4> deckLoadButtons;

    juce::Rectangle<int> headerBounds;
    juce::Rectangle<int> actionBarBounds;   // the black bar: count, preview, queue, load
    juce::Rectangle<int> tableBounds;
    juce::Rectangle<int> preparationBounds;
    juce::Rectangle<int> queueBounds;
    juce::Rectangle<int> deckTargetsBounds;
    std::array<juce::Rectangle<int>, 4> deckTargetBounds {};

    std::unique_ptr<stemdeck::library::LibraryStore> store;
    std::vector<Entry> entries;         // everything ever seen; inLibrary says what is listed
    std::unordered_map<juce::String, int> byPath;
    mutable std::unordered_map<juce::String, juce::String> titleByStem;   // titleForName's cache
    mutable size_t titleByStemFor = 0;                                     // entries.size() it was built for
    std::unordered_map<juce::int64, int> byId;
    std::vector<int>   view;            // filtered + sorted indices into entries
    std::vector<int>   titleOrder;      // every entry, by title
    std::vector<int>   changedTitles;   // entries to (re)place in titleOrder
    std::vector<juce::File> playQueue;
    juce::StringArray  crateFolders;
    std::vector<stemdeck::library::Crate> crates;   // selector ids from kCrateIdBase
    static constexpr int kCrateIdBase = 1000;
    std::unordered_map<juce::String, stemdeck::djimport::Stored> importedCache;
    std::vector<SavedPoint> savedPoints;
    juce::File savedPointsFor;
    juce::Rectangle<int> savedPointsBounds, copyBounds;
    bool editingRules = false;
    juce::int64 editingCrate = 0;
    stemdeck::library::SmartRules draftRules;
    std::vector<PlayingSong> playingSongs;

    juce::String filterText;
    int smartFilterId = 1;
    int  sortColumnId = colTitle;
    bool sortForwards = true;
    bool setProposalActive = false;
    int proposedSetSize = 0;
    bool updatingPreparationUi = false;

    std::shared_ptr<Work> work = std::make_shared<Work>();
    int analysesRunning = 0, toAnalyse = 0;
    size_t crateCursor = 0, restCursor = 0;
    bool fileJobRunning = false;
    std::vector<int> namesToRead, toHash, toHashFully;
    bool copiesDirty = true, viewDirty = false;
    juce::uint32 lastRebuildMs = 0, lastRebuildTook = 0, lastCopiesMs = 0, statusUntilMs = 0;
    int folderScans = 0, ticks = 0;
    juce::ThreadPool filePool { 1 }, analysisPool { 2 };   // last: their jobs end before the rest goes

    std::unique_ptr<juce::FileChooser> folderChooser;
    bool updatingPreviewUi = false;
    bool fileDragOver = false;
    bool queueDragOver = false;
    int deckDragOver = -1;
    bool queueLoadPending = false;
    bool compactQueueLayout = false;
    bool compactQueueExpanded = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MusicLibraryView)
};
