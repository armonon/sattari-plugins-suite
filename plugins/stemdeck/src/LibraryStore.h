#pragma once

// =============================================================================
//  LibraryStore — the music library on disk: one SQLite file, library.db.
// -----------------------------------------------------------------------------
//  Holds every song the library has seen (names, tempo, key, rating, notes, when
//  it was added and last played), the added folders, crates, smart crates, Up Next
//  and what a rekordbox / Traktor / Serato import brought (memory cues, loops, cue
//  names and colours, beat grids). Search runs over title, artist, album, genre,
//  comment and notes with SQLite's full-text index.
//
//  ONE-WAY DOOR. Until 2026-12-17 this was five JSON files. They are read once and
//  LEFT WHERE THEY ARE, unchanged. From then on only library.db is written, so an
//  older Songboard still opens its JSON files but does not see anything changed
//  since. If an older Songboard changes them again, what it added is merged in at
//  the next start (it fills gaps and adds, it never removes or overwrites).
//
//  Schema version: PRAGMA user_version, kSchemaVersion. A file written by a NEWER
//  Songboard is not touched: the library runs from memory and says so. A damaged
//  file is moved aside (library-damaged-<time>.db), never deleted.
//
//  Message thread only, except where noted. Never the audio thread.
// =============================================================================

#include <JuceHeader.h>
#include <memory>
#include <vector>
#include "DjLibraryImport.h"

namespace stemdeck::library
{
struct Track
{
    juce::int64  id = 0;                 // row id; 0 = not stored yet
    juce::File   file;
    juce::String title, artist, album, genre, comment;
    juce::String notes;                  // the user's own tags / notes
    double       lengthSeconds = 0.0;
    float        bpm = 0.0f;
    int          keyPitchClass = -1;
    bool         keyMinor = false;
    float        keyConfidence = 0.0f;
    bool         analyzed = false;
    bool         favourite = false;
    int          rating = 0;
    juce::int64  addedMs = 0;            // 0 = not known (brought over from the old files)
    juce::int64  heardMs = 0;            // last previewed or loaded
    juce::int64  playedMs = 0;           // last played on a channel; 0 = not played yet
    int          playCount = 0;
    juce::int64  modifiedMs = 0;         // the file's own times, to notice a changed file
    juce::int64  size = 0;
    juce::String contentHash;            // sampled hash (AnalysisCache::hashFile); only same-size files
    juce::String fullHash;               // whole file; only files whose sampled hash matches another's
    bool         infoRead = false;       // names read from the file's tags
    bool         inLibrary = true;       // false: forgotten, but ratings and notes are kept
    bool         hiddenCopy = false;     // the user took this copy off the list
};

// Rules of a smart crate. Unset rules match everything; set rules must all match.
struct SmartRules
{
    float bpmFrom = 0.0f, bpmTo = 0.0f;  // 0 = open end
    juce::String genre;                  // part of the genre, any case
    int  addedWithinDays = 0;            // 0 = any time
    bool mixesWithPlaying = false;       // key fits the song that is playing
    bool notPlayedYet = false;

    juce::String toJson() const;
    static SmartRules fromJson (const juce::String&);
    bool operator== (const SmartRules& o) const
    {
        return juce::exactlyEqual (bpmFrom, o.bpmFrom) && juce::exactlyEqual (bpmTo, o.bpmTo) && genre == o.genre
            && addedWithinDays == o.addedWithinDays && mixesWithPlaying == o.mixesWithPlaying && notPlayedYet == o.notPlayedYet;
    }
};

struct Crate
{
    juce::int64 id = 0;
    juce::String name;
    bool smart = false;
    juce::StringArray paths;             // a plain crate, in order
    SmartRules rules;                    // a smart crate
};

class LibraryStore
{
public:
    // dataDir is where library.db (and the old JSON files) live. An empty File keeps
    // everything in memory and reads nothing from disk.
    explicit LibraryStore (const juce::File& dataDir);
    ~LibraryStore();

    // ~/Library/Sattari/StemDeck, or the folder a test or tool chose instead
    // (setDataDir, or SONGBOARD_LIBRARY_DIR in the environment). The editor keeps the
    // library in memory when it runs in neither the app nor a plug-in, so no test or
    // render tool can touch or convert a musician's library by accident.
    static juce::File defaultDataDir();
    static void setDataDir (const juce::File&);
    static bool isRedirected();
    static constexpr int kSchemaVersion = 1;
    static constexpr const char* kFileName = "library.db";

    bool isOpen() const noexcept;
    bool isPersistent() const noexcept;
    bool hasFullTextSearch() const noexcept;
    juce::String getProblem() const;     // plain words; empty when all is well

    struct Moved { int tracks = 0, folders = 0, crates = 0, queued = 0, imported = 0; bool any() const { return tracks + folders + crates + queued + imported > 0; } };
    Moved getMoved() const noexcept;     // what this start brought over from the JSON files

    // Groups many writes into one. Nested use is fine.
    class Batch
    {
    public:
        explicit Batch (LibraryStore&);
        ~Batch();
    private:
        LibraryStore& store;
    };

    std::vector<Track> loadTracks();             // every row, forgotten ones included
    bool save (Track&);                          // inserts (and sets id) or updates
    // Row ids whose words start with every word of `text`; if none do, rows that
    // contain every word anywhere. False if there is nothing to search for.
    bool search (const juce::String& text, std::vector<juce::int64>& ids);
    static juce::StringArray searchWords (const juce::String& text);

    juce::StringArray loadFolders();
    bool saveFolders (const juce::StringArray&);
    std::vector<Crate> loadCrates();
    bool saveCrate (Crate&);                     // by id; a new plain crate replaces one of the same name
    bool removeCrate (juce::int64 id);
    juce::StringArray loadQueue();
    bool saveQueue (const juce::StringArray&);

    // What an import kept for one song. False if there is nothing.
    bool loadImported (const juce::String& path, djimport::Stored&);
    bool saveImported (const juce::String& path, const djimport::Stored&);   // an empty one removes the row
    int  countImported();

    // For tests: how many rows the index and the table hold, and SQLite's own check.
    int  countTracks();
    bool isHealthy();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LibraryStore)
};
}
