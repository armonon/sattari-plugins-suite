#include "LibraryStore.h"
#if STEMDECK_USE_WINSQLITE
 #include <winsqlite/winsqlite3.h>   // SQLite as Windows 10 and later ship it; without FTS5, search looks inside words (slower, and accents must match)
#else
 #include <sqlite3.h>
#endif
#include <map>
#include <set>

namespace stemdeck::library
{
namespace
{
juce::File& dataDirOverride() { static juce::File f; return f; }

// One prepared statement, bound and read in order.
struct Statement
{
    Statement (sqlite3* db, const char* sql)
    { if (db != nullptr) sqlite3_prepare_v2 (db, sql, -1, &s, nullptr); }
    ~Statement() { sqlite3_finalize (s); }
    Statement (const Statement&) = delete;
    Statement& operator= (const Statement&) = delete;

    Statement& bind (const juce::String& v) { if (s) sqlite3_bind_text (s, ++at, v.toRawUTF8(), -1, SQLITE_TRANSIENT); return *this; }
    Statement& bind (juce::int64 v)  { if (s) sqlite3_bind_int64 (s, ++at, (sqlite3_int64) v); return *this; }
    Statement& bind (int v)          { return bind ((juce::int64) v); }
    Statement& bind (bool v)         { return bind ((juce::int64) (v ? 1 : 0)); }
    Statement& bind (double v)       { if (s) sqlite3_bind_double (s, ++at, v); return *this; }
    bool row()                       { return s != nullptr && sqlite3_step (s) == SQLITE_ROW; }
    bool run()
    {
        if (s == nullptr) return false;
        const bool ok = sqlite3_step (s) == SQLITE_DONE;
        sqlite3_reset (s); sqlite3_clear_bindings (s); at = 0;
        return ok;
    }
    juce::String text (int c) const  { const auto* t = sqlite3_column_text (s, c); return t != nullptr ? juce::String::fromUTF8 (reinterpret_cast<const char*> (t), sqlite3_column_bytes (s, c)) : juce::String(); }
    juce::int64 integer (int c) const { return (juce::int64) sqlite3_column_int64 (s, c); }
    double real (int c) const        { return sqlite3_column_double (s, c); }
    sqlite3_stmt* s = nullptr;
    int at = 0;
};

constexpr const char* kTrackColumns =
    "path,title,artist,album,genre,comment,notes,length,bpm,key_pc,key_minor,key_conf,analyzed,"
    "favourite,rating,added_ms,heard_ms,played_ms,play_count,modified_ms,size,hash,full_hash,"
    "info_read,in_library,hidden_copy";

double finite (double v, double lo, double hi) { return std::isfinite (v) ? juce::jlimit (lo, hi, v) : 0.0; }
}

// ── Smart crate rules ───────────────────────────────────────────────────────
juce::String SmartRules::toJson() const
{
    auto* o = new juce::DynamicObject();
    const juce::var v (o);
    if (bpmFrom > 0.0f) o->setProperty ("bpmFrom", (double) bpmFrom);
    if (bpmTo > 0.0f)   o->setProperty ("bpmTo", (double) bpmTo);
    if (genre.isNotEmpty())  o->setProperty ("genre", genre);
    if (addedWithinDays > 0) o->setProperty ("addedWithinDays", addedWithinDays);
    if (mixesWithPlaying)    o->setProperty ("mixesWithPlaying", true);
    if (notPlayedYet)        o->setProperty ("notPlayedYet", true);
    return juce::JSON::toString (v, true);
}

SmartRules SmartRules::fromJson (const juce::String& text)
{
    const auto v = juce::JSON::parse (text);
    SmartRules r;
    r.bpmFrom = (float) finite ((double) v.getProperty ("bpmFrom", 0.0), 0.0, 999.0);
    r.bpmTo   = (float) finite ((double) v.getProperty ("bpmTo", 0.0), 0.0, 999.0);
    r.genre   = v.getProperty ("genre", {}).toString();
    r.addedWithinDays  = juce::jlimit (0, 36500, (int) v.getProperty ("addedWithinDays", 0));
    r.mixesWithPlaying = (bool) v.getProperty ("mixesWithPlaying", false);
    r.notPlayedYet     = (bool) v.getProperty ("notPlayedYet", false);
    return r;
}

// ── The database ────────────────────────────────────────────────────────────
struct LibraryStore::Impl
{
    sqlite3* db = nullptr;
    juce::File dir;
    juce::String problem;
    bool persistent = false, fts = false;
    int batchDepth = 0;
    Moved moved;
    std::unique_ptr<Statement> insertTrack, updateTrack;

    ~Impl() { close(); }

    void close()
    {
        insertTrack.reset(); updateTrack.reset();
        if (db != nullptr) sqlite3_close (db);
        db = nullptr;
    }
    bool exec (const char* sql) { return db != nullptr && sqlite3_exec (db, sql, nullptr, nullptr, nullptr) == SQLITE_OK; }

    bool openFile (const juce::String& path)
    {
        close();
        if (sqlite3_open_v2 (path.toRawUTF8(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK)
        { close(); return false; }
        sqlite3_busy_timeout (db, 1000);   // the app and a DAW can share this file
        return true;
    }
    int userVersion()
    {
        Statement s (db, "PRAGMA user_version;");
        return s.row() ? (int) s.integer (0) : -1;   // -1: not a database
    }

    bool createSchema()
    {
        const bool ok = exec (
            "CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT);"
            "CREATE TABLE IF NOT EXISTS tracks ("
            " id INTEGER PRIMARY KEY, path TEXT NOT NULL UNIQUE,"
            " title TEXT, artist TEXT, album TEXT, genre TEXT, comment TEXT, notes TEXT,"
            " length REAL, bpm REAL, key_pc INTEGER, key_minor INTEGER, key_conf REAL, analyzed INTEGER,"
            " favourite INTEGER, rating INTEGER, added_ms INTEGER, heard_ms INTEGER, played_ms INTEGER, play_count INTEGER,"
            " modified_ms INTEGER, size INTEGER, hash TEXT, full_hash TEXT,"
            " info_read INTEGER, in_library INTEGER, hidden_copy INTEGER);"
            "CREATE TABLE IF NOT EXISTS folders (path TEXT PRIMARY KEY, pos INTEGER);"
            "CREATE TABLE IF NOT EXISTS crates (id INTEGER PRIMARY KEY, name TEXT NOT NULL, smart INTEGER, rules TEXT, pos INTEGER);"
            "CREATE TABLE IF NOT EXISTS crate_items (crate INTEGER, pos INTEGER, path TEXT, PRIMARY KEY (crate, pos)) WITHOUT ROWID;"
            "CREATE TABLE IF NOT EXISTS queue (pos INTEGER PRIMARY KEY, path TEXT);"
            "CREATE TABLE IF NOT EXISTS imported (path TEXT PRIMARY KEY, source TEXT, data TEXT);");
        // Full-text index over the tracks table (it stores no second copy of the text).
        // Accents do not matter: "beyonce" finds "Beyoncé".
        fts = ok && exec (
            "CREATE VIRTUAL TABLE IF NOT EXISTS tracks_fts USING fts5 (title, artist, album, genre, comment, notes,"
            " content='tracks', content_rowid='id', tokenize='unicode61 remove_diacritics 2', prefix='1 2 3');"
            "CREATE TRIGGER IF NOT EXISTS tracks_added AFTER INSERT ON tracks BEGIN"
            " INSERT INTO tracks_fts(rowid,title,artist,album,genre,comment,notes) VALUES (new.id,new.title,new.artist,new.album,new.genre,new.comment,new.notes); END;"
            "CREATE TRIGGER IF NOT EXISTS tracks_removed AFTER DELETE ON tracks BEGIN"
            " INSERT INTO tracks_fts(tracks_fts,rowid,title,artist,album,genre,comment,notes) VALUES ('delete',old.id,old.title,old.artist,old.album,old.genre,old.comment,old.notes); END;"
            "CREATE TRIGGER IF NOT EXISTS tracks_renamed AFTER UPDATE ON tracks"
            " WHEN old.title IS NOT new.title OR old.artist IS NOT new.artist OR old.album IS NOT new.album"
            "   OR old.genre IS NOT new.genre OR old.comment IS NOT new.comment OR old.notes IS NOT new.notes BEGIN"
            " INSERT INTO tracks_fts(tracks_fts,rowid,title,artist,album,genre,comment,notes) VALUES ('delete',old.id,old.title,old.artist,old.album,old.genre,old.comment,old.notes);"
            " INSERT INTO tracks_fts(rowid,title,artist,album,genre,comment,notes) VALUES (new.id,new.title,new.artist,new.album,new.genre,new.comment,new.notes); END;");
        return ok;
    }

    void prepare()
    {
        juce::String marks, sets;
        const auto names = juce::StringArray::fromTokens (kTrackColumns, ",", {});
        for (const auto& n : names) { marks << (marks.isEmpty() ? "?" : ",?"); sets << (sets.isEmpty() ? "" : ",") << n << "=?"; }
        insertTrack = std::make_unique<Statement> (db, ("INSERT INTO tracks (" + juce::String (kTrackColumns) + ") VALUES (" + marks + ");").toRawUTF8());
        updateTrack = std::make_unique<Statement> (db, ("UPDATE tracks SET " + sets + " WHERE id=?;").toRawUTF8());
    }

    void openInMemory() { if (openFile (":memory:")) { createSchema(); prepare(); } persistent = false; }

    void open()
    {
        if (dir == juce::File()) { openInMemory(); return; }
        dir.createDirectory();
        const auto file = dir.getChildFile (kFileName);
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (! openFile (file.getFullPathName()))
            { problem = "The library file could not be opened. Changes are kept until you quit."; openInMemory(); return; }
            const int version = userVersion();
            if (version > kSchemaVersion)
            {
                problem = "This library was made by a newer Songboard. It was left alone; changes here are not saved.";
                openInMemory(); return;
            }
            exec ("PRAGMA journal_mode=WAL;");
            exec ("PRAGMA synchronous=NORMAL;");
            // One writer sets the file up; a second process waits here and then finds it done.
            if (version >= 0 && exec ("BEGIN IMMEDIATE;"))
            {
                if (createSchema() && (version == kSchemaVersion || exec (("PRAGMA user_version=" + juce::String (kSchemaVersion) + ";").toRawUTF8())))
                {
                    persistent = true;
                    prepare();
                    bringOverOldFiles();
                    if (exec ("COMMIT;")) return;
                }
                insertTrack.reset(); updateTrack.reset();
                exec ("ROLLBACK;");
                persistent = false;
            }
            const int error = db != nullptr ? (sqlite3_errcode (db) & 0xff) : SQLITE_ERROR;
            close();
            if (attempt == 1 || (error != SQLITE_NOTADB && error != SQLITE_CORRUPT))
            { problem = "The library file is busy or not writable. Changes are kept until you quit."; openInMemory(); return; }
            // Damaged: set it aside for rescue, never delete it, and start again (the
            // old JSON files, if any, are still there to read from).
            const auto aside = dir.getNonexistentChildFile ("library-damaged-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S"), ".db", false);
            if (! file.moveFileTo (aside)) { problem = "The library file is damaged and could not be set aside."; openInMemory(); return; }
            for (const char* side : { "-wal", "-shm" })
                juce::File (file.getFullPathName() + side).moveFileTo (juce::File (aside.getFullPathName() + side));
            problem = "The library file was damaged. It was set aside as " + aside.getFileName() + " and a new one started.";
        }
    }

    // ── Rows ────────────────────────────────────────────────────────────────
    static void bindTrack (Statement& s, const Track& t)
    {
        s.bind (t.file.getFullPathName()).bind (t.title).bind (t.artist).bind (t.album).bind (t.genre).bind (t.comment).bind (t.notes)
         .bind (t.lengthSeconds).bind ((double) t.bpm).bind (t.keyPitchClass).bind (t.keyMinor).bind ((double) t.keyConfidence).bind (t.analyzed)
         .bind (t.favourite).bind (t.rating).bind (t.addedMs).bind (t.heardMs).bind (t.playedMs).bind (t.playCount)
         .bind (t.modifiedMs).bind (t.size).bind (t.contentHash).bind (t.fullHash).bind (t.infoRead).bind (t.inLibrary).bind (t.hiddenCopy);
    }
    static Track readTrack (const Statement& s)   // id first, then kTrackColumns
    {
        Track t; int c = 0;
        t.id = s.integer (c++);
        t.file = juce::File (s.text (c++));
        t.title = s.text (c++); t.artist = s.text (c++); t.album = s.text (c++); t.genre = s.text (c++); t.comment = s.text (c++); t.notes = s.text (c++);
        t.lengthSeconds = s.real (c++); t.bpm = (float) s.real (c++); t.keyPitchClass = (int) s.integer (c++); t.keyMinor = s.integer (c++) != 0;
        t.keyConfidence = (float) s.real (c++); t.analyzed = s.integer (c++) != 0; t.favourite = s.integer (c++) != 0; t.rating = (int) s.integer (c++);
        t.addedMs = s.integer (c++); t.heardMs = s.integer (c++); t.playedMs = s.integer (c++); t.playCount = (int) s.integer (c++);
        t.modifiedMs = s.integer (c++); t.size = s.integer (c++); t.contentHash = s.text (c++); t.fullHash = s.text (c++);
        t.infoRead = s.integer (c++) != 0; t.inLibrary = s.integer (c++) != 0; t.hiddenCopy = s.integer (c++) != 0;
        return t;
    }
    std::vector<Track> tracksWhere (const juce::String& where, const juce::String& value = {})
    {
        std::vector<Track> out;
        Statement s (db, ("SELECT id," + juce::String (kTrackColumns) + " FROM tracks" + where + ";").toRawUTF8());
        if (value.isNotEmpty()) s.bind (value);
        while (s.row()) out.push_back (readTrack (s));
        return out;
    }
    bool save (Track& t)
    {
        if (db == nullptr || insertTrack == nullptr) return false;
        if (t.id > 0)
        {
            bindTrack (*updateTrack, t); updateTrack->bind (t.id);
            return updateTrack->run();
        }
        bindTrack (*insertTrack, t);
        if (insertTrack->run()) { t.id = (juce::int64) sqlite3_last_insert_rowid (db); return true; }
        // Another Songboard added this file first: take its row over.
        auto there = tracksWhere (" WHERE path=?", t.file.getFullPathName());
        if (there.empty()) return false;
        t.id = there.front().id;
        return true;
    }

    juce::StringArray column (const char* sql)
    {
        juce::StringArray out; Statement s (db, sql);
        while (s.row()) out.add (s.text (0));
        return out;
    }
    bool writeList (const char* clear, const char* insert, const juce::StringArray& items)
    {
        if (! exec (clear)) return false;
        Statement s (db, insert);
        bool ok = true;
        for (int i = 0; i < items.size(); ++i) ok = s.bind (i).bind (items[i]).run() && ok;
        return ok;
    }
    bool writeItems (const Crate& c)
    {
        Statement clear (db, "DELETE FROM crate_items WHERE crate=?;");
        bool ok = clear.bind (c.id).run();
        Statement s (db, "INSERT INTO crate_items (crate,pos,path) VALUES (?,?,?);");
        for (int i = 0; i < c.paths.size(); ++i) ok = s.bind (c.id).bind (i).bind (c.paths[i]).run() && ok;
        return ok;
    }
    std::vector<Crate> crates()
    {
        std::vector<Crate> out;
        Statement s (db, "SELECT id,name,smart,rules FROM crates ORDER BY pos,id;");
        while (s.row())
        {
            Crate c; c.id = s.integer (0); c.name = s.text (1); c.smart = s.integer (2) != 0;
            if (c.smart) c.rules = SmartRules::fromJson (s.text (3));
            out.push_back (std::move (c));
        }
        Statement items (db, "SELECT path FROM crate_items WHERE crate=? ORDER BY pos;");
        for (auto& c : out)
        {
            if (items.s == nullptr) break;
            items.bind (c.id);
            while (items.row()) c.paths.add (items.text (0));
            sqlite3_reset (items.s); sqlite3_clear_bindings (items.s); items.at = 0;
        }
        return out;
    }
    bool saveCrate (Crate& c)
    {
        if (c.id <= 0)
        {
            if (! c.smart)
            {
                Statement same (db, "SELECT id FROM crates WHERE smart=0 AND name=?;");
                same.bind (c.name);
                if (same.row()) c.id = same.integer (0);
            }
            if (c.id <= 0)
            {
                Statement s (db, "INSERT INTO crates (name,smart,rules,pos) VALUES (?,?,?,(SELECT COALESCE(MAX(pos),0)+1 FROM crates));");
                if (! s.bind (c.name).bind (c.smart).bind (c.smart ? c.rules.toJson() : juce::String()).run()) return false;
                c.id = (juce::int64) sqlite3_last_insert_rowid (db);
            }
        }
        Statement s (db, "UPDATE crates SET name=?,rules=? WHERE id=?;");
        return s.bind (c.name).bind (c.smart ? c.rules.toJson() : juce::String()).bind (c.id).run() && (c.smart || writeItems (c));
    }

    juce::String meta (const juce::String& key) { Statement s (db, "SELECT value FROM meta WHERE key=?;"); s.bind (key); return s.row() ? s.text (0) : juce::String(); }
    void setMeta (const juce::String& key, const juce::String& value) { Statement s (db, "INSERT OR REPLACE INTO meta (key,value) VALUES (?,?);"); s.bind (key).bind (value).run(); }

    bool saveImported (const juce::String& path, const djimport::Stored& stored)
    {
        if (stored.isEmpty()) { Statement s (db, "DELETE FROM imported WHERE path=?;"); return s.bind (path).run(); }
        Statement s (db, "INSERT OR REPLACE INTO imported (path,source,data) VALUES (?,?,?);");
        return s.bind (path).bind (stored.source).bind (juce::JSON::toString (djimport::storedToVar (stored), true)).run();
    }

    // ── The JSON files used until 2026-12-17 ────────────────────────────────
    // Each is read when it is new or has changed since it was last read (an older
    // Songboard wrote it). Reading only adds and fills gaps. The files themselves are
    // opened for reading and nothing else.
    void readOld (const char* name, const std::function<bool (const juce::var&)>& take)
    {
        const auto file = dir.getChildFile (name);
        if (! file.existsAsFile()) return;
        const auto stamp = juce::String (file.getLastModificationTime().toMilliseconds()) + ":" + juce::String (file.getSize());
        const auto key = "old:" + juce::String (name);
        if (meta (key) == stamp) return;
        juce::var parsed;
        if (juce::JSON::parse (file.loadFileAsString(), parsed).failed() || ! take (parsed))
        {
            problem = juce::String (name) + " could not be read. It was left where it is.";
            return;   // not stamped: tried again at the next start
        }
        setMeta (key, stamp);
    }

    void bringOverOldFiles()
    {
        auto folders = column ("SELECT path FROM folders ORDER BY pos;");
        readOld ("library-crates.json", [&] (const juce::var& v)
        {
            const auto* a = v.getArray(); if (a == nullptr) return false;
            for (const auto& p : *a) if (p.toString().isNotEmpty() && folders.addIfNotAlreadyThere (p.toString())) ++moved.folders;
            return writeList ("DELETE FROM folders;", "INSERT INTO folders (pos,path) VALUES (?,?);", folders);
        });
        readOld ("library-imported-crates.json", [&] (const juce::var& v)
        {
            const auto* a = v.getArray(); if (a == nullptr) return false;
            auto have = crates();
            for (const auto& item : *a)
            {
                Crate c; c.name = item.getProperty ("name", {}).toString();
                if (c.name.isEmpty()) continue;
                for (const auto& h : have) if (! h.smart && h.name == c.name) c = h;
                const bool isNew = c.id == 0;
                std::set<juce::String> already (c.paths.begin(), c.paths.end());
                if (const auto* paths = item.getProperty ("paths", {}).getArray())
                    for (const auto& p : *paths) if (isNew || already.insert (p.toString()).second) c.paths.add (p.toString());
                if (! saveCrate (c)) return false;
                if (isNew) { ++moved.crates; have.push_back (c); }
            }
            return true;
        });
        readOld ("library-queue.json", [&] (const juce::var& v)
        {
            const auto* a = v.getArray(); if (a == nullptr) return false;
            if (column ("SELECT path FROM queue ORDER BY pos;").size() > 0) return true;
            juce::StringArray q; for (const auto& p : *a) q.add (p.toString());
            moved.queued = q.size();
            return writeList ("DELETE FROM queue;", "INSERT INTO queue (pos,path) VALUES (?,?);", q);
        });
        readOld ("dj-library-import.json", [&] (const juce::var& v)
        {
            const auto* root = v.getDynamicObject(); if (root == nullptr) return false;
            std::set<juce::String> have; for (const auto& p : column ("SELECT path FROM imported;")) have.insert (p);
            for (const auto& prop : root->getProperties())
            {
                const auto path = prop.name.toString();
                const auto stored = djimport::storedFromVar (prop.value);
                if (have.count (path) != 0 || stored.isEmpty()) continue;
                if (! saveImported (path, stored)) return false;
                ++moved.imported;
            }
            return true;
        });
        // Last: which songs are in the library depends on the folders and crates.
        readOld ("library-cache.json", [&] (const juce::var& v)
        {
            const auto* root = v.getDynamicObject(); if (root == nullptr) return false;
            std::map<juce::String, Track> have;
            for (auto& t : tracksWhere ({})) have[t.file.getFullPathName()] = std::move (t);
            std::set<juce::String> crated;
            for (const auto& c : crates()) for (const auto& p : c.paths) crated.insert (p);
            for (const auto& prop : root->getProperties())
            {
                const auto path = prop.name.toString();
                if (! juce::File::isAbsolutePath (path)) continue;
                auto found = have.find (path);
                const bool isNew = found == have.end();
                Track t; if (! isNew) t = found->second;
                const auto& o = prop.value;
                if (isNew)
                {
                    t.file = juce::File (path); t.title = t.file.getFileNameWithoutExtension();
                    const auto created = t.file.existsAsFile() ? t.file.getCreationTime().toMilliseconds() : 0;
                    t.addedMs = created > 0 ? created : 0;   // the old files did not keep when a song was added
                    t.inLibrary = crated.count (path) != 0;
                    for (const auto& f : folders) t.inLibrary = t.inLibrary || path.startsWith (juce::File::addTrailingSeparator (f));
                }
                if (! t.analyzed && o.hasProperty ("mod"))
                {
                    t.bpm = (float) finite ((double) o.getProperty ("bpm", 0.0), 0.0, 999.0);
                    t.keyPitchClass = juce::jlimit (-1, 11, (int) o.getProperty ("kpc", -1));
                    t.keyMinor = (bool) o.getProperty ("min", false);
                    t.keyConfidence = (float) finite ((double) o.getProperty ("conf", 0.0), 0.0, 1.0);
                    t.lengthSeconds = finite ((double) o.getProperty ("len", 0.0), 0.0, 1.0e7);
                    t.modifiedMs = (juce::int64) (double) o.getProperty ("mod", 0.0);
                    t.analyzed = true;
                }
                t.favourite = t.favourite || (bool) o.getProperty ("fav", false);
                if (t.rating == 0) t.rating = juce::jlimit (0, 5, (int) o.getProperty ("rating", 0));
                if (t.notes.isEmpty()) t.notes = o.getProperty ("tags", {}).toString();
                // "last" was set by a preview as well as a load, so it cannot say which.
                // Counted as played: "not played yet" should not list a song you used.
                const auto last = (juce::int64) (double) o.getProperty ("last", 0.0);
                t.heardMs = juce::jmax (t.heardMs, last); t.playedMs = juce::jmax (t.playedMs, last);
                if (t.playedMs > 0 && t.playCount == 0) t.playCount = 1;
                if (! save (t)) return false;
                if (isNew) ++moved.tracks;
            }
            return true;
        });
    }
};

// ── Public face ─────────────────────────────────────────────────────────────
juce::File LibraryStore::defaultDataDir()
{
    if (isRedirected()) return dataDirOverride();
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("Sattari").getChildFile ("StemDeck");
}
void LibraryStore::setDataDir (const juce::File& f) { dataDirOverride() = f; }
bool LibraryStore::isRedirected()
{
    if (dataDirOverride() == juce::File())
        if (const auto path = juce::SystemStats::getEnvironmentVariable ("SONGBOARD_LIBRARY_DIR", {}); juce::File::isAbsolutePath (path))
            dataDirOverride() = juce::File (path);
    return dataDirOverride() != juce::File();
}

LibraryStore::LibraryStore (const juce::File& dataDir) : impl (std::make_unique<Impl>()) { impl->dir = dataDir; impl->open(); }
LibraryStore::~LibraryStore() = default;
bool LibraryStore::isOpen() const noexcept { return impl->db != nullptr; }
bool LibraryStore::isPersistent() const noexcept { return impl->persistent; }
bool LibraryStore::hasFullTextSearch() const noexcept { return impl->fts; }
juce::String LibraryStore::getProblem() const { return impl->problem; }
LibraryStore::Moved LibraryStore::getMoved() const noexcept { return impl->moved; }

LibraryStore::Batch::Batch (LibraryStore& s) : store (s) { if (store.impl->batchDepth++ == 0) store.impl->exec ("BEGIN IMMEDIATE;"); }
LibraryStore::Batch::~Batch()
{
    if (--store.impl->batchDepth == 0 && ! store.impl->exec ("COMMIT;") && store.impl->db != nullptr
        && sqlite3_get_autocommit (store.impl->db) == 0)
        store.impl->exec ("ROLLBACK;");
}

std::vector<Track> LibraryStore::loadTracks() { return impl->tracksWhere ({}); }
bool LibraryStore::save (Track& t) { return impl->save (t); }

juce::StringArray LibraryStore::searchWords (const juce::String& text)
{
    juce::StringArray words; juce::String word;
    for (const auto c : text.substring (0, 200))
    {
        if (c > 127 ? ! (c < 0xC0 || (c >= 0x2000 && c < 0x2070)) : juce::CharacterFunctions::isLetterOrDigit (c)) word << juce::String::charToString (c);
        else if (word.isNotEmpty()) { words.add (word.toLowerCase()); word.clear(); }
    }
    if (word.isNotEmpty()) words.add (word.toLowerCase());
    return words;
}

bool LibraryStore::search (const juce::String& text, std::vector<juce::int64>& ids)
{
    ids.clear();
    const auto words = searchWords (text);
    if (words.isEmpty() || impl->db == nullptr) return false;
    if (impl->fts)
    {
        juce::String query;
        for (const auto& w : words) query << (query.isEmpty() ? "" : " ") << "\"" << w << "\"*";
        Statement s (impl->db, "SELECT rowid FROM tracks_fts WHERE tracks_fts MATCH ?;");
        s.bind (query);
        while (s.row()) ids.push_back (s.integer (0));
        if (! ids.empty()) return true;
    }
    // Nothing starts with it: look inside words ("acid" in "Placid").
    juce::String sql ("SELECT id FROM tracks WHERE 1");
    for (int i = 0; i < words.size(); ++i)
        sql << " AND instr(lower(coalesce(title,'')||' '||coalesce(artist,'')||' '||coalesce(album,'')||' '||coalesce(genre,'')||' '||coalesce(comment,'')||' '||coalesce(notes,'')),?)>0";
    Statement s (impl->db, (sql + ";").toRawUTF8());
    for (const auto& w : words) s.bind (w);
    while (s.row()) ids.push_back (s.integer (0));
    return true;
}

juce::StringArray LibraryStore::loadFolders() { return impl->column ("SELECT path FROM folders ORDER BY pos;"); }
bool LibraryStore::saveFolders (const juce::StringArray& f)
{ const Batch b (*this); return impl->writeList ("DELETE FROM folders;", "INSERT INTO folders (pos,path) VALUES (?,?);", f); }
std::vector<Crate> LibraryStore::loadCrates() { return impl->crates(); }
bool LibraryStore::saveCrate (Crate& c) { const Batch b (*this); return impl->saveCrate (c); }
bool LibraryStore::removeCrate (juce::int64 id)
{
    const Batch b (*this);
    Statement items (impl->db, "DELETE FROM crate_items WHERE crate=?;"), crate (impl->db, "DELETE FROM crates WHERE id=?;");
    return items.bind (id).run() && crate.bind (id).run();
}
juce::StringArray LibraryStore::loadQueue() { return impl->column ("SELECT path FROM queue ORDER BY pos;"); }
bool LibraryStore::saveQueue (const juce::StringArray& q)
{ const Batch b (*this); return impl->writeList ("DELETE FROM queue;", "INSERT INTO queue (pos,path) VALUES (?,?);", q); }

bool LibraryStore::loadImported (const juce::String& path, djimport::Stored& out)
{
    Statement s (impl->db, "SELECT data FROM imported WHERE path=?;");
    s.bind (path);
    if (! s.row()) return false;
    out = djimport::storedFromVar (juce::JSON::parse (s.text (0)));
    return ! out.isEmpty();
}
bool LibraryStore::saveImported (const juce::String& path, const djimport::Stored& stored) { return impl->db != nullptr && impl->saveImported (path, stored); }
int LibraryStore::countImported() { Statement s (impl->db, "SELECT COUNT(*) FROM imported;"); return s.row() ? (int) s.integer (0) : 0; }
int LibraryStore::countTracks()   { Statement s (impl->db, "SELECT COUNT(*) FROM tracks;"); return s.row() ? (int) s.integer (0) : 0; }
bool LibraryStore::isHealthy()
{
    Statement s (impl->db, "PRAGMA integrity_check;");
    return s.row() && s.text (0) == "ok" && (! impl->fts || impl->exec ("INSERT INTO tracks_fts(tracks_fts,rank) VALUES ('integrity-check',1);"));
}
}
