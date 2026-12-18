// The song library: database, search, smart crates, copies, saved cues, background work.
//   StemDeckLibraryStore            every check, then 50,000 made-up songs timed
//   StemDeckLibraryStore --demo D   fills folder D with a small made-up library, for pictures
//     (StemDeckEditorRender with SONGBOARD_LIBRARY_DIR=D and a library-* scenario)
// Everything is made up and lives in a temporary folder. The user's library is never
// opened: the data folder is redirected before anything else happens.
#include "MusicLibraryView.h"
#include "MainPluginEditor.h"
#if STEMDECK_USE_WINSQLITE
 #include <winsqlite/winsqlite3.h>
#else
 #include <sqlite3.h>
#endif
#include <iostream>

namespace
{
using namespace stemdeck;
using library::LibraryStore;
int failures = 0;
void check (bool ok, const juce::String& what) { if (! ok) { ++failures; std::cerr << "FAIL: " << what << std::endl; } }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
template <typename F> bool waitFor (F&& done, int seconds = 60)
{
    for (int i = 0; i < seconds * 20; ++i) { if (done()) return true; pump (50); }
    return done();
}

// A short WAV: a click track at `bpm` with a tone. `seed` changes the samples.
void writeWav (const juce::File& f, double seconds, double bpm, double hz, int seed)
{
    f.getParentDirectory().createDirectory(); f.deleteFile();
    juce::WavAudioFormat wav;
    const double sr = 22050.0; const int n = (int) (seconds * sr);
    juce::AudioBuffer<float> b (1, n);
    juce::Random r (seed);
    for (int i = 0; i < n; ++i)
    {
        const double t = i / sr, beat = std::fmod (t, 60.0 / bpm);
        b.setSample (0, i, (float) (0.15 * std::sin (2.0 * juce::MathConstants<double>::pi * hz * t) + (beat < 0.01 ? 0.7 * (r.nextDouble() - 0.5) : 0.0)) + 0.0005f * r.nextFloat());
    }
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), sr, 1, 16, {}, 0));
    w->writeFromAudioSampleBuffer (b, 0, n);
}

library::Track song (const juce::File& f, const juce::String& title, const juce::String& artist, const juce::String& genre, float bpm, int pc, bool minor, double length)
{
    library::Track t; t.file = f; t.title = title; t.artist = artist; t.genre = genre; t.bpm = bpm; t.keyPitchClass = pc; t.keyMinor = minor;
    t.lengthSeconds = length; t.keyConfidence = 0.8f; t.analyzed = t.infoRead = true; t.addedMs = juce::Time::currentTimeMillis();
    t.modifiedMs = f.getLastModificationTime().toMilliseconds(); t.size = f.getSize();
    return t;
}

template <typename T> T* findChild (juce::Component& root, const juce::String& id)
{
    for (auto* c : root.getChildren())
    {
        if (c->getComponentID() == id) if (auto* t = dynamic_cast<T*> (c)) return t;
        if (auto* t = findChild<T> (*c, id)) return t;
    }
    return nullptr;
}
template <typename T> T& control (juce::Component& root, const juce::String& id)
{
    auto* c = findChild<T> (root, id);
    if (c == nullptr) { std::cerr << "FAIL: no control called " << id << std::endl; std::_Exit (2); }
    return *c;
}
void press (juce::Button& b) { if (b.isEnabled() && b.onClick) b.onClick(); else check (false, "button \"" + b.getButtonText() + "\" cannot be pressed"); }

juce::var object (std::initializer_list<std::pair<const char*, juce::var>> fields)
{
    auto* o = new juce::DynamicObject(); for (const auto& [k, v] : fields) o->setProperty (k, v); return juce::var (o);
}
void writeJson (const juce::File& f, const juce::var& v) { f.getParentDirectory().createDirectory(); f.replaceWithText (juce::JSON::toString (v)); }
juce::StringArray shownNames (const MusicLibraryView& v) { juce::StringArray n; for (int i = 0; i < v.getNumShown(); ++i) n.add (v.getShownFile (i).getFileNameWithoutExtension()); return n; }

// ── 1. The JSON files used until 2026-12-17 come over whole and stay as they are ──
void oldFiles (const juce::File& root)
{
    const auto data = root.getChildFile ("old data"), music = root.getChildFile ("Old Music");
    const auto a = music.getChildFile ("Alpha.wav"), b = music.getChildFile ("Beta.wav"), loose = root.getChildFile ("Elsewhere/Loose.wav"), crated = root.getChildFile ("Elsewhere/Crated.wav");
    for (const auto& f : { a, b, loose, crated }) writeWav (f, 2.0, 120.0, 220.0, f.getFileName().hashCode());
    auto* cache = new juce::DynamicObject(); const juce::var cacheVar (cache);
    cache->setProperty (a.getFullPathName(), object ({ { "bpm", 124.5 }, { "kpc", 9 }, { "min", true }, { "conf", 0.7 }, { "len", 201.5 },
        { "mod", (double) a.getLastModificationTime().toMilliseconds() }, { "last", 1.7e12 }, { "fav", true }, { "rating", 4 }, { "tags", "peak time" } }));
    cache->setProperty (b.getFullPathName(), object ({ { "fav", false }, { "rating", 2 }, { "tags", "warm up" } }));   // rated, never analysed
    cache->setProperty (loose.getFullPathName(), object ({ { "bpm", 90.0 }, { "kpc", 0 }, { "min", false }, { "conf", 0.5 }, { "len", 99.0 }, { "mod", 1.0 }, { "rating", 5 } }));
    cache->setProperty (crated.getFullPathName(), object ({ { "bpm", 100.0 }, { "kpc", 5 }, { "min", false }, { "conf", 0.5 }, { "len", 10.0 }, { "mod", (double) crated.getLastModificationTime().toMilliseconds() } }));
    writeJson (data.getChildFile ("library-cache.json"), cacheVar);
    writeJson (data.getChildFile ("library-crates.json"), juce::Array<juce::var> { music.getFullPathName() });
    writeJson (data.getChildFile ("library-imported-crates.json"), juce::Array<juce::var> { object ({ { "name", "Serato: Friday" },
        { "paths", juce::Array<juce::var> { crated.getFullPathName(), "/gone/away.mp3", a.getFullPathName() } } }) });
    writeJson (data.getChildFile ("library-queue.json"), juce::Array<juce::var> { b.getFullPathName(), a.getFullPathName(), b.getFullPathName() });
    djimport::Store brought; brought[a.getFullPathName()] = { "Traktor", { { 1, 10.0, "Hot", true, 0xff0000 } }, { { -1, 33.0, "Break", false, 0 } }, { { -1, 40.0, 48.0, "Roll", false, 0 } }, { { 0.5, 124.5, 1 } }, true };
    djimport::saveStore (brought, data.getChildFile ("dj-library-import.json"));
    std::map<juce::String, juce::String> before;
    for (const auto& f : data.findChildFiles (juce::File::findFiles, false)) before[f.getFileName()] = f.loadFileAsString() + juce::String (f.getLastModificationTime().toMilliseconds());
    check (before.size() == 5, "old files: five of them written");

    {
        LibraryStore store (data);
        check (store.isPersistent() && store.getProblem().isEmpty(), "old files: new database opened: " + store.getProblem());
        const auto m = store.getMoved();
        check (m.tracks == 4 && m.folders == 1 && m.crates == 1 && m.queued == 3 && m.imported == 1, "old files: counts");
        for (const auto& t : store.loadTracks())
        {
            if (t.file == a) check (t.bpm == 124.5f && t.keyPitchClass == 9 && t.keyMinor && t.lengthSeconds == 201.5 && t.favourite && t.rating == 4 && t.notes == "peak time" && t.analyzed
                                    && t.inLibrary && t.playedMs == 1700000000000LL, "old files: an analysed, rated song");
            if (t.file == b) check (! t.analyzed && t.rating == 2 && t.notes == "warm up" && t.inLibrary, "old files: a rated song that was never analysed");
            if (t.file == loose) check (! t.inLibrary && t.rating == 5, "old files: a song in no folder or crate stays out of the list, its rating kept");
            if (t.file == crated) check (t.inLibrary && t.bpm == 100.0f, "old files: a song only a crate holds");
        }
        const auto crates = store.loadCrates();
        check (crates.size() == 1 && crates[0].name == "Serato: Friday" && crates[0].paths.size() == 3 && crates[0].paths[1] == "/gone/away.mp3", "old files: the crate, in order, missing file included");
        check (store.loadFolders().size() == 1 && store.loadQueue() == juce::StringArray { b.getFullPathName(), a.getFullPathName(), b.getFullPathName() }, "old files: folders and Up Next");
        djimport::Stored s;
        check (store.loadImported (a.getFullPathName(), s) && s.source == "Traktor" && s.cues.size() == 1 && s.cues[0].colour == 0xff0000 && s.memoryCues.size() == 1 && s.loops.size() == 1
               && s.loops[0].end == 48.0 && s.grid.size() == 1 && s.useGrid, "old files: cues, loops and grid of an import");
    }
    for (const auto& f : data.findChildFiles (juce::File::findFiles, false, "*.json"))
        check (before[f.getFileName()] == f.loadFileAsString() + juce::String (f.getLastModificationTime().toMilliseconds()), "old files: " + f.getFileName() + " was not touched");

    // A second start brings nothing again. An older Songboard then changes a file: what
    // it added arrives, and nothing made since is lost.
    {
        LibraryStore store (data);
        check (! store.getMoved().any(), "old files: read once");
        for (auto t : store.loadTracks()) if (t.file == a) { t.rating = 1; store.save (t); }
    }
    pump (20);
    writeJson (data.getChildFile ("library-imported-crates.json"), juce::Array<juce::var> { object ({ { "name", "Serato: Friday" }, { "paths", juce::Array<juce::var> { "/new/one.mp3" } } }),
                                                                                           object ({ { "name", "Later" }, { "paths", juce::Array<juce::var> { a.getFullPathName() } } }) });
    cache->setProperty ("/new/song.mp3", object ({ { "rating", 3 } }));
    writeJson (data.getChildFile ("library-cache.json"), cacheVar);
    {
        LibraryStore store (data);
        const auto crates = store.loadCrates();
        check (crates.size() == 2 && crates[0].paths.size() == 4, "old files changed later: crates are added to, not replaced");
        bool kept = false, arrived = false;
        for (const auto& t : store.loadTracks()) { kept = kept || (t.file == a && t.rating == 1); arrived = arrived || t.file.getFileName() == "song.mp3"; }
        check (kept && arrived, "old files changed later: newer rating kept, new song added");
    }
    // A damaged old file is reported and the rest still comes.
    const auto hurt = root.getChildFile ("hurt data");
    writeJson (hurt.getChildFile ("library-crates.json"), juce::Array<juce::var> { "/some/folder" });
    hurt.getChildFile ("library-cache.json").replaceWithText ("{ \"x\": ");
    { LibraryStore store (hurt); check (store.isPersistent() && store.loadFolders().size() == 1 && store.getProblem().contains ("library-cache.json"), "old files: a damaged one is named, the others come over"); }
    check (hurt.getChildFile ("library-cache.json").loadFileAsString() == "{ \"x\": ", "old files: the damaged one is left alone");
}

// ── 2. The database file itself ─────────────────────────────────────────────
void databaseFile (const juce::File& root)
{
    const auto data = root.getChildFile ("db data");
    { LibraryStore s (data); auto t = song (juce::File ("/m/One.mp3"), "One", "X", "House", 120, 0, false, 100); check (s.save (t) && t.id > 0 && s.isHealthy(), "database: saved and healthy"); }
    const auto file = data.getChildFile (LibraryStore::kFileName);
    {
        // Two Songboards at once (the app and the plug-in in a DAW).
        LibraryStore one (data), two (data);
        auto t1 = song (juce::File ("/m/Both.mp3"), "Both", "X", "House", 120, 0, false, 100), t2 = t1;
        check (one.save (t1) && two.save (t2) && t1.id == t2.id && one.countTracks() == 2, "database: two processes adding the same song share one row");
    }
    // Made by a newer Songboard: left exactly as it is.
    sqlite3* db = nullptr; sqlite3_open (file.getFullPathName().toRawUTF8(), &db); sqlite3_exec (db, "PRAGMA user_version=99; PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, nullptr); sqlite3_close (db);
    juce::MemoryBlock before, after; file.loadFileAsData (before);
    { LibraryStore s (data); check (s.isOpen() && ! s.isPersistent() && s.getProblem().contains ("newer") && s.countTracks() == 0, "database: a newer version is refused, in plain words"); auto t = song (juce::File ("/m/Two.mp3"), "Two", "", "", 0, -1, false, 1); check (s.save (t), "database: ...and the session still works"); }
    file.loadFileAsData (after);
    check (before == after, "database: a newer version's file was not changed");
    // Damaged: set aside, not deleted.
    file.replaceWithText ("this is not a database, it only has the name of one. " + juce::String::repeatedString ("x", 5000));
    { LibraryStore s (data); check (s.isPersistent() && s.getProblem().contains ("set aside"), "database: a damaged file is replaced: " + s.getProblem()); }
    check (data.findChildFiles (juce::File::findFiles, false, "library-damaged-*.db").size() == 1, "database: the damaged file is kept");
}

// ── 3. Search, smart crates, copies, saved cues: through the library screen ─────
void screen (const juce::File& root)
{
    const auto data = root.getChildFile ("screen data"), music = root.getChildFile ("Screen Music");
    auto file = [&] (const char* n) { return music.getChildFile (juce::String (n) + ".wav"); };
    const char* names[] { "S1", "S2", "S3", "S4", "S5", "S6", "S7" };
    for (int i = 0; i < 7; ++i) writeWav (file (names[i]), 2.0, 120.0, 200.0 + 20 * i, i);
    file ("S1").copyFileTo (file ("S1 copy"));
    {   // The same size and the same samples where the quick hash looks, one sample different between: not the same file.
        auto blockA = juce::MemoryBlock (3 * 1024 * 1024, true); file ("Near 1").replaceWithData (blockA.getData(), blockA.getSize());
        blockA[(size_t) 700000] = 1; file ("Near 2").replaceWithData (blockA.getData(), blockA.getSize());
    }
    {
        LibraryStore s (data); s.saveFolders ({ music.getFullPathName() });
        auto add = [&] (const char* n, const char* title, const char* artist, const char* genre, float bpm, int pc, bool minor, double length, int daysAgo, bool played)
        {
            auto t = song (file (n), juce::String::fromUTF8 (title), juce::String::fromUTF8 (artist), genre, bpm, pc, minor, length);
            t.addedMs -= daysAgo * 86400000LL; t.playedMs = played ? 1 : 0;
            if (juce::String (n) == "S3") { t.album = "Blue Album"; t.comment = "bought at the market"; }
            check (s.save (t), "screen: saved");
        };
        add ("S1", "Track 10", "Anna", "Deep House", 122, 9, true, 300, 1, false);                 // 8A
        add ("S1 copy", "track ten rip", "", "", 122, 9, true, 300, 1, false);
        add ("S2", "Track 9", "B\xc3\xa9" "a", "Techno", 130, 4, true, 320, 40, false);             // 9A
        add ("S3", "Placid", "Zoe", "House", 124, 0, false, 310, 400, true);                        // 8B
        add ("S4", "Afterglow", "Kit", "House", 126, 6, false, 250, 2, false);                      // 2B
        add ("S5", "Afterglow", "Kit", "House", 126, 6, false, 250.4, 3, false);                    // same title, artist, length: a copy by name
        add ("S6", "Afterglow", "Kit", "House", 126, 6, false, 400, 3, false);                      // a longer mix: not a copy
        add ("S7", "Midnight", "Kit", "Disco", 0, -1, false, 200, 5, false);                        // no tempo or key
        add ("Near 1", "Near", "One", "", 100, 1, true, 10, 5, true);
        add ("Near 2", "Nearly", "Two", "", 100, 1, true, 10, 5, true);
        djimport::Stored st; st.source = "rekordbox";
        st.cues = { { 2, 12.0, "Vocal", true, 0x00ff00 } };
        st.memoryCues = { { -1, 30.0, "Mix in", true, 0xff8800 } };
        st.loops = { { -1, 8.0, 12.0, "Intro loop", false, 0 } };
        s.saveImported (file ("S1").getFullPathName(), st);
    }
    LibraryStore::setDataDir (data);
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    MusicLibraryView v (formats, true);
    v.setSize (1232, 700); v.setVisible (true);
    std::vector<MusicLibraryView::PlayingSong> playing;
    v.getPlayingSongs = [&] { return playing; };
    v.isBusy = [&] { return false; };
    v.restorePersistedCrates();
    check (v.getNumSongs() == 10 && v.getNumShown() == 10, "screen: ten songs (" + juce::String (v.getNumSongs()) + ", " + juce::String (v.getNumShown()) + " shown)");
    const auto inOrder = shownNames (v);
    check (inOrder.indexOf ("S2") < inOrder.indexOf ("S1"), "screen: Track 9 comes before Track 10");

    auto search = [&] (const char* text) { v.setSearchText (juce::String::fromUTF8 (text)); auto n = shownNames (v); n.sort (false); return n.joinIntoString (","); };
    auto expect = [&] (const char* text, const char* want) { const auto got = search (text); check (got == want, juce::String ("search \"") + juce::String::fromUTF8 (text) + "\": wanted " + want + ", got " + got); };
    expect ("anna", "S1");                         // artist
    expect ("bea", "S2");                          // accents do not matter
    expect ("blue alb", "S3");                     // album, start of a word
    expect ("market", "S3");                       // comment
    expect ("techno", "S2");                       // genre
    expect ("kit house afterglow", "S4,S5,S6");    // words in different fields
    expect ("acid", "S3");                         // inside a word, when nothing starts with it
    expect ("130", "S2");                          // a tempo
    expect ("8a", "S1,S1 copy");                   // a key
    expect ("kit 126", "S4,S5,S6");
    expect ("\"*( AND NEAR :", "");                // search syntax is only text
    expect ("", "Near 1,Near 2,S1,S1 copy,S2,S3,S4,S5,S6,S7");

    // Smart crates, through the real controls. The list follows every change.
    press (control<juce::TextButton> (v, "smart-crate"));
    auto type = [&] (const char* id, const char* text) { control<juce::TextEditor> (v, id).setText (text, false); control<juce::TextEditor> (v, id).onTextChange(); };
    auto shown = [&] { auto n = shownNames (v); n.sort (false); return n.joinIntoString (","); };
    check (! control<juce::TextButton> (v, "rule-save").isEnabled(), "smart crate: with no rule there is nothing to save");
    type ("rule-from", "122"); type ("rule-to", "126");
    check (shown() == "S1,S1 copy,S3,S4,S5,S6", "smart crate: tempo 122 to 126: " + shown());
    type ("rule-genre", "house");
    check (shown() == "S1,S3,S4,S5,S6", "smart crate: and genre: " + shown());
    control<juce::ComboBox> (v, "rule-added").setSelectedId (31, juce::sendNotificationSync);
    check (shown() == "S1,S4,S5,S6", "smart crate: and added in 30 days: " + shown());
    auto tick = [&] (const char* id) { auto& b = control<juce::ToggleButton> (v, id); b.setToggleState (! b.getToggleState(), juce::dontSendNotification); b.onClick(); };
    tick ("rule-unplayed"); tick ("rule-mixes");
    check (shown() == "S1,S4,S5,S6", "smart crate: with nothing playing the key rule waits: " + shown());
    type ("rule-name", "Warm up");
    press (control<juce::TextButton> (v, "rule-save"));
    check (shown() == "S1,S4,S5,S6" && control<juce::TextButton> (v, "smart-crate").getButtonText() == "Edit rules", "smart crate: saved and shown");
    auto refresh = [&] { pump (700); v.showFilter (MusicLibraryView::allTracks); };   // the timer sees the change; the window is not on screen here
    playing = { { file ("S3"), { 9, true } } };   // something in 8A starts
    refresh();
    if (shown() != "S1")
    {
        LibraryStore dbg (data);
        for (const auto& t : dbg.loadTracks())
            std::cout << "  " << t.file.getFileName() << " bpm " << t.bpm << " key " << t.keyPitchClass << (t.keyMinor ? "m" : "") << " len " << t.lengthSeconds
                      << " analysed " << t.analyzed << " played " << t.playedMs << " in " << t.inLibrary << " title " << t.title << "\n";
    }
    check (shown() == "S1", "smart crate: only keys that mix with 8A while it plays: " + shown());
    playing = { { file ("S3"), { 6, false } } };  // pitched to 2B
    refresh(); check (shown() == "S4,S5,S6", "smart crate: follows the key as it changes: " + shown());
    playing = { { file ("S4"), { 6, false } } };  // S4 is played
    refresh(); check (shown() == "S5,S6", "smart crate: a song leaves \"not played yet\" when it plays: " + shown());
    playing.clear(); refresh();
    {
        LibraryStore other (data); const auto crates = other.loadCrates();
        check (crates.size() == 1 && crates[0].smart && crates[0].name == "Warm up" && crates[0].rules.bpmFrom == 122.0f && crates[0].rules.genre == "house"
               && crates[0].rules.addedWithinDays == 30 && crates[0].rules.mixesWithPlaying && crates[0].rules.notPlayedYet, "smart crate: the rules are on disk");
    }
    press (control<juce::TextButton> (v, "smart-crate"));
    type ("rule-genre", "disco");
    press (control<juce::TextButton> (v, "rule-cancel"));
    check (shown() == "S1,S5,S6", "smart crate: Cancel puts the rules back: " + shown());
    v.showCrate ("Warm up"); check (shown() == "S1,S5,S6", "smart crate: chosen by name");

    // Copies. Equal files first (every byte), then title, artist and length.
    control<juce::TextButton> (v, "smart-crate");
    v.saveSmartCrate (0, "All of it", { 0.0f, 0.0f, {}, 36500, false, false });
    check (waitFor ([&] { return v.isWorkIdle(); }), "copies: background work finishes");
    v.showFilter (MusicLibraryView::duplicates);
    check (shown() == "S1,S1 copy,S4,S5", "copies: the same file under another name, and the same song twice; not the longer mix, not the near miss: " + shown());
    const int rows = v.getNumShown();
    v.selectShownRow (0);
    const auto hidden = v.getShownFile (0);
    press (control<juce::TextButton> (v, "hide-copy"));
    check (v.getNumShown() == rows - 2 && hidden.existsAsFile(), "copies: hiding one settles the pair, and its file is still on disk");
    v.showFilter (MusicLibraryView::hiddenCopies);
    check (v.getNumShown() == 1 && v.getShownFile (0) == hidden, "copies: a hidden one can be found");
    v.selectShownRow (0); press (control<juce::TextButton> (v, "hide-copy"));
    v.showFilter (MusicLibraryView::duplicates); check (v.getNumShown() == rows, "copies: and put back");
    v.showFilter (MusicLibraryView::allTracks);

    // Song details: what an import saved.
    v.setSearchText ("anna"); v.selectShownRow (0);
    check (v.getNumSavedPoints() == 2, "details: a memory cue and a loop are listed");
    juce::String pad, loop;
    v.onPutCueOnPad = [&] (const juce::File& f, const djimport::Cue& c) { pad = f.getFileName() + " " + c.name + " " + juce::String (c.seconds, 1); };
    v.onUseLoop = [&] (const juce::File&, const djimport::Loop& l) { loop = l.name + " " + juce::String (l.start, 1) + "-" + juce::String (l.end, 1); };
    press (control<juce::TextButton> (v, "saved-loop"));   // the loop is first in the song, so it is selected
    press (control<juce::TextButton> (v, "saved-to-pad"));
    check (loop == "Intro loop 8.0-12.0" && pad == "S1.wav Intro loop 8.0", "details: loop and pad buttons act on the chosen row: " + loop + " / " + pad);
    auto label = v.getPadLabel (file ("S1"), 2, 12.0);
    check (label.name == "Vocal" && label.hasColour && label.colour == 0x00ff00, "pads: name and colour of an imported hot cue");
    check (v.getPadLabel (file ("S1"), 2, 14.0).name.isEmpty() && v.getPadLabel (file ("S2"), 2, 12.0).name.isEmpty(), "pads: no label once the pad has moved, or on another song");
    v.setSearchText ({});

    // Removing the folder takes the songs off the list, keeps what was said about them.
    check (v.getStore().isHealthy(), "screen: the database and its text index agree");
    LibraryStore::setDataDir ({});
}

// ── 4. The real editor: pads, loops and an import ──────────────────────────────
void editor (const juce::File& root)
{
    const auto data = root.getChildFile ("editor data");
    const auto f = root.getChildFile ("Editor Music/Loaded.wav");
    writeWav (f, 60.0, 120.0, 220.0, 5);
    {
        LibraryStore s (data); s.saveFolders ({ f.getParentDirectory().getFullPathName() });
        auto t = song (f, "Loaded", "Someone", "House", 120, 9, true, 60); s.save (t);
        djimport::Stored st; st.source = "rekordbox"; st.memoryCues = { { -1, 30.0, "Mix in", true, 0xff8800 } }; st.loops = { { -1, 8.0, 12.0, "Intro loop", false, 0 } };
        s.saveImported (f.getFullPathName(), st);
    }
    LibraryStore::setDataDir (data);
    MainPluginProcessor p; p.setPlayConfigDetails (2, 2, 44100, 512); p.prepareToPlay (44100, 512);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    MusicLibraryView* v = nullptr;
    for (auto* c : ed->getChildren()) if (auto* l = dynamic_cast<MusicLibraryView*> (c)) v = l;
    check (v != nullptr && v->getNumSongs() == 1, "editor: the library is there");
    if (v == nullptr) return;
    v->setSize (1232, 700); v->setVisible (true);
    v->selectShownRow (0);
    check (v->getNumSavedPoints() == 2, "editor: saved cue and loop listed");
    press (control<juce::TextButton> (*v, "saved-to-pad"));
    check (p.getHotCue (0, 0) < 0.0, "editor: nothing happens to a channel that does not have the song");
    p.loadDeckFileAsync (0, f);
    check (waitFor ([&] { return p.getDeckPath (0) == f.getFullPathName() && p.getDeckTotalSeconds (0) > 1.0; }), "editor: song loaded on channel A");
    pump (500);
    press (control<juce::TextButton> (*v, "saved-loop"));
    juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer midi;
    b.clear(); p.processBlock (b, midi);
    check (p.isDeckLoopActive (0), "editor: the saved loop is on");
    auto* list = findChild<juce::ListBox> (*v, "saved-points");
    if (list == nullptr) for (auto* c : v->getChildren()) if (auto* l = dynamic_cast<juce::ListBox*> (c); l != nullptr && l->getTitle() == "Saved cues and loops") list = l;
    check (list != nullptr, "editor: the list of saved points");
    if (list != nullptr) list->selectRow (1);
    press (control<juce::TextButton> (*v, "saved-to-pad"));
    b.clear(); p.processBlock (b, midi);
    int pad = -1; for (int i = 0; i < MainPluginProcessor::numHotCues; ++i) if (std::abs (p.getHotCue (0, i) - 30.0) < 0.01) pad = i;
    check (pad >= 0, "editor: the memory cue is on a pad");
    const auto label = v->getPadLabel (f, pad, 30.0);
    check (label.name == "Mix in" && label.colour == 0xff8800, "editor: the pad's name and colour can be read for drawing");
    if (auto* play = p.parameters().getParameter ("deckAPlay")) play->setValueNotifyingHost (1.0f);
    check (waitFor ([&] { for (const auto& t : v->getStore().loadTracks()) if (t.file == f && t.playedMs > 0 && t.playCount == 1) return true; return false; }, 10), "editor: playing it on a channel marks it played");
    check (v->isBusy && v->isBusy(), "editor: the library knows something is playing");
    ed.reset(); p.releaseResources();
    LibraryStore::setDataDir ({});
}

// ── 5. What is analysed first, and waiting for the music ───────────────────────
void background (const juce::File& root)
{
    const auto data = root.getChildFile ("work data"), here = root.getChildFile ("Work/Here"), there = root.getChildFile ("Work/There");
    const auto seed = root.getChildFile ("Work/seed.wav"); writeWav (seed, 4.0, 120.0, 220.0, 1);
    here.createDirectory(); there.createDirectory();
    for (int i = 0; i < 30; ++i) { seed.copyFileTo (here.getChildFile ("H" + juce::String (i).paddedLeft ('0', 2) + ".wav")); if (i < 10) seed.copyFileTo (there.getChildFile ("A" + juce::String (i) + ".wav")); }
    { LibraryStore s (data); s.saveFolders ({ there.getFullPathName(), here.getFullPathName() }); }
    LibraryStore::setDataDir (data);
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    MusicLibraryView v (formats, true);
    v.setSize (1232, 560); v.setVisible (true);
    bool busy = true; juce::StringArray order; int startedWhileBusy = 0;
    v.isBusy = [&] { return busy; };
    v.onAnalysisStarted = [&] (const juce::File& f) { order.add (f.getFileName()); startedWhileBusy += busy ? 1 : 0; };
    v.restorePersistedCrates();
    waitFor ([&] { return v.getNumSongs() == 40; });
    pump (600);
    check (v.getNumSongs() == 40 && order.isEmpty(), "work: 40 new songs, and nothing analysed while something plays");
    v.setSearchText ("H");                               // the "crate" on show: 30 songs, about ten rows of them on screen
    check (v.getNumShown() == 30, "work: 30 shown");
    busy = false;
    waitFor ([&] { return order.size() >= 12; });
    busy = true; const int at = order.size(); pump (1500);
    check (order.size() <= at + 1 && startedWhileBusy == 0, "work: stops taking songs as soon as something plays");
    busy = false;
    check (waitFor ([&] { return v.isWorkIdle(); }, 120), "work: everything is done in the end");
    int lastHere = 0, firstThere = 99;
    for (int i = 0; i < order.size(); ++i) { if (order[i].startsWith ("H")) lastHere = i; else firstThere = juce::jmin (firstThere, i); }
    check (order[0] == "H00.wav" && lastHere < firstThere + 1, "work: the songs on show first, the rest after: " + order.joinIntoString (" "));
    LibraryStore::setDataDir ({});
}

// ── 6. 50,000 made-up songs ─────────────────────────────────────────────────
void fiftyThousand (const juce::File& root)
{
    const auto data = root.getChildFile ("big data");
    const char* firsts[] { "Midnight", "Golden", "Silent", "Electric", "Broken", "Velvet", "Crystal", "Burning", "Distant", "Hollow", "Neon", "Paper", "Solar", "Winter", "Liquid", "Sacred" };
    const char* seconds[] { "River", "Machine", "Heart", "Signal", "Garden", "Motion", "Shadow", "Island", "Letter", "Horizon", "Engine", "Mirror", "Temple", "Voltage", "Harbour", "Planet" };
    const char* genres[] { "House", "Deep House", "Techno", "Drum & Bass", "Disco", "Trance", "Garage", "Ambient" };
    constexpr int n = 50000;
    auto ms = [] { return juce::Time::getMillisecondCounterHiRes(); };
    juce::Random r (42);
    double t0 = ms();
    {
        LibraryStore s (data); const LibraryStore::Batch batch (s);
        for (int i = 0; i < n; ++i)
        {
            auto t = song (juce::File ("/Volumes/Made Up/" + juce::String (i / 100) + "/song " + juce::String (i) + ".mp3"),
                           juce::String (firsts[r.nextInt (16)]) + " " + seconds[r.nextInt (16)] + " " + juce::String (r.nextInt (2000)),
                           juce::String (seconds[r.nextInt (16)]) + " " + firsts[r.nextInt (16)], genres[r.nextInt (8)], 80.0f + 0.1f * (float) r.nextInt (1000), r.nextInt (12), r.nextBool(), 120.0 + r.nextInt (300));
            t.album = juce::String (firsts[r.nextInt (16)]) + " Sessions " + juce::String (r.nextInt (90)); t.comment = i % 1000 == 0 ? "signed vinyl" : "";
            t.size = 1000000 + i; t.modifiedMs = 1; s.save (t);
        }
    }
    std::cout << "50,000 made-up songs: written in " << juce::String (ms() - t0, 0) << " ms, file " << data.getChildFile (LibraryStore::kFileName).getSize() / 1048576 << " MB\n";
    LibraryStore::setDataDir (data);
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    t0 = ms();
    MusicLibraryView v (formats, true); v.setSize (1232, 700); v.setVisible (true);
    v.isBusy = [] { return true; };
    const double opened = ms() - t0;
    std::cout << "  opened in " << juce::String (opened, 0) << " ms\n";
    check (v.getNumShown() == n, "50,000: all listed");
    auto worst = [&] (const char* what, const std::vector<double>& times, double limit)
    {
        auto s = times; std::sort (s.begin(), s.end());
        std::cout << "  " << what << ": typical " << juce::String (s[s.size() / 2], 1) << " ms, worst " << juce::String (s.back(), 1) << " ms (" << s.size() << " tries)\n";
        check (s[s.size() / 2] < limit, juce::String ("50,000: ") + what + " takes under " + juce::String (limit, 0) + " ms");
    };
    std::vector<double> t;
    for (int round = 0; round < 3; ++round)
        for (const char* whole : { "golden machine", "house", "128 disco", "signed vinyl", "8a", "zzzz", "eamle" })
            for (int len = 1; len <= (int) strlen (whole); ++len) { t0 = ms(); v.setSearchText (juce::String (whole).substring (0, len)); t.push_back (ms() - t0); }
    worst ("search, one key press", t, 60.0);
    v.setSearchText ("signed vinyl"); check (v.getNumShown() == 50, "50,000: the right 50 found");
    v.setSearchText ({});
    auto* table = findChild<juce::TableListBox> (v, "");
    check (table != nullptr, "50,000: table found"); if (table == nullptr) return;
    t.clear();
    for (int col : { 3, 4, 5, 7, 2 }) for (bool up : { true, false }) { table->getHeader().setSortColumnId (col, up); t0 = ms(); table->getHeader().reSortTable(); pump (1); t.push_back (ms() - t0); }
    worst ("sort by another column", t, 150.0);
    t.clear();
    juce::Image frame (juce::Image::ARGB, table->getWidth(), table->getHeight(), true);
    for (int i = 0; i < 300; ++i)
    {
        t0 = ms();
        table->setVerticalPosition (i / 299.0);                     // a fling from top to bottom: every frame is all new rows
        { juce::Graphics g (frame); table->paintEntireComponent (g, true); }
        t.push_back (ms() - t0);
    }
    worst ("scroll, one frame drawn in software", t, 16.0);
    t.clear();
    for (int i = 0; i < 10; ++i) { t0 = ms(); v.saveSmartCrate (0, "Fast", { 120.0f, 130.0f, "house", 0, false, true }); t.push_back (ms() - t0); }
    worst ("save and show a smart crate", t, 150.0);
    t0 = ms(); v.showFilter (MusicLibraryView::duplicates); std::cout << "  find copies by name: " << juce::String (ms() - t0, 0) << " ms\n";
    LibraryStore::setDataDir ({});
}

void demo (const juce::File& dir)
{
    dir.createDirectory();
    const auto music = dir.getChildFile ("Music");
    struct Song { const char* title; const char* artist; const char* genre; float bpm; int pc; bool minor; int length; };
    const Song songs[] { { "Golden Hour", "Mira Vale", "Deep House", 122, 9, true, 372 }, { "Silver Line", "Kite Theory", "House", 124, 4, true, 341 }, { "Night Bus", "Mira Vale", "Deep House", 121, 2, true, 398 },
        { "Warehouse 9", "Oto", "Techno", 132, 7, true, 412 }, { "Warehouse 10", "Oto", "Techno", 133, 0, true, 405 }, { "Slow Tide", "Harbour", "Ambient", 84, 5, false, 298 }, { "Paper Planes Edit", "Dela", "Disco", 118, 0, false, 344 },
        { "Afterglow", "Kite Theory", "House", 125, 9, true, 366 }, { "Afterglow", "Kite Theory", "House", 125, 9, true, 366 }, { "Bassline Tax", "Rook", "Garage", 130, 10, true, 287 }, { "Cold Water", "Harbour", "Ambient", 90, 7, false, 331 },
        { "Runner", "Rook", "Drum & Bass", 174, 5, true, 305 }, { "Sunday Service", "Dela", "Disco", 116, 3, false, 420 }, { "Velvet Room", "Mira Vale", "Deep House", 120, 4, true, 388 }, { "Two Suns", "Oto", "Techno", 129, 9, false, 377 } };
    LibraryStore s (dir); s.saveFolders ({ music.getFullPathName() });
    int i = 0;
    for (const auto& d : songs)
    {
        const auto f = music.getChildFile (juce::String (d.title) + (i == 8 ? " (1)" : "") + ".wav"); writeWav (f, 1.0, 120, 220, i == 8 ? 7 : i);
        auto t = song (f, d.title, d.artist, d.genre, d.bpm, d.pc, d.minor, d.length); t.rating = i % 6; t.favourite = i % 5 == 0; t.playedMs = i % 3 == 0 ? t.addedMs : 0; s.save (t); ++i;
    }
    djimport::Stored st; st.source = "rekordbox";
    st.cues = { { 0, 0.5, "Start", true, 0x28e214 } };
    st.memoryCues = { { -1, 32.0, "Mix in", true, 0xff8800 }, { -1, 186.0, "Breakdown", true, 0x305aff }, { -1, 310.0, "", false, 0 } };
    st.loops = { { -1, 64.0, 72.0, "Vocal loop", true, 0xe62828 }, { -1, 340.0, 347.5, "Outro", false, 0 } };
    s.saveImported (music.getChildFile ("Afterglow.wav").getFullPathName(), st);
    library::Crate c; c.name = "Serato: Friday"; c.paths = { music.getChildFile ("Night Bus.wav").getFullPathName(), music.getChildFile ("Runner.wav").getFullPathName() }; s.saveCrate (c);
    library::Crate w; w.name = "Warm up"; w.smart = true; w.rules = { 115.0f, 126.0f, "house", 0, true, true }; s.saveCrate (w);
}
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc > 2 && juce::String (argv[1]) == "--demo") { demo (juce::File (argv[2])); return 0; }
    const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-library-test", "", false);
    root.createDirectory();
    LibraryStore::setDataDir (root.getChildFile ("unused"));   // before anything could open the real one
    LibraryStore::setDataDir ({});
    oldFiles (root); databaseFile (root); screen (root); background (root); editor (root); fiftyThousand (root);
    root.deleteRecursively();
    std::cout << (failures == 0 ? "all library checks passed\n" : juce::String (failures) + " library checks FAILED\n") << std::flush;
    return failures == 0 ? 0 : 1;
}
