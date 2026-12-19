// MusicLibraryView: what it knows and the work it does in the background. The
// controls, drawing and layout are in MusicLibraryView.cpp.
//
// Everything here runs on the message thread except the bodies of the pool jobs,
// which only touch their own copies and the shared Work object.

#include "MusicLibraryView.h"
#include "AnalysisCache.h"
#include <algorithm>
#include <map>
#include <numeric>
#include <unordered_set>

namespace
{
using Entries = std::vector<int>;
inline juce::String u8 (const char* s) { return juce::String (juce::CharPointer_UTF8 (s)); }
juce::int64 nowMs() { return juce::Time::currentTimeMillis(); }

// "Track 9" before "Track 10": lower case, and every run of digits padded so plain
// byte order is the order a person expects. Built once per song, not per comparison.
std::string naturalKey (const juce::String& text)
{
    std::string out, digits;
    const auto lower = text.toLowerCase();
    out.reserve (lower.getNumBytesAsUTF8() + 8);
    auto flush = [&]
    {
        const auto from = digits.find_first_not_of ('0');
        const auto value = from == std::string::npos ? std::string (digits.empty() ? "" : "0") : digits.substr (from);
        if (! value.empty()) { if (value.size() < 10) out.append (10 - value.size(), '0'); out += value; }
        digits.clear();
    };
    for (const char* p = lower.toRawUTF8(); *p != 0; ++p)
        if (*p >= '0' && *p <= '9') digits += *p;
        else { flush(); out += *p; }
    flush();
    return out;
}

juce::String folderPrefix (const juce::String& folder) { return juce::File::addTrailingSeparator (folder); }

// Every byte, two 64-bit FNV-1a sums. Only for files whose sampled hash already
// matches another's, to be able to say "the same file" and mean it.
juce::String hashWholeFile (const juce::File& file, const std::function<bool()>& stop)
{
    juce::FileInputStream in (file);
    if (! in.openedOk()) return {};
    std::vector<uint8_t> block (1 << 20);
    uint64_t a = 1469598103934665603ULL, b = 7809847782465536322ULL;
    for (;;)
    {
        if (stop()) return {};
        const int n = in.read (block.data(), (int) block.size());
        if (n <= 0) break;
        for (int i = 0; i < n; ++i) { a = (a ^ block[(size_t) i]) * 1099511628211ULL; b = (b ^ block[(size_t) i]) * 14029467366897019727ULL; }
    }
    return juce::String::toHexString ((juce::int64) a) + juce::String::toHexString ((juce::int64) b) + "-" + juce::String (file.getSize());
}
}

// ── Loading, adding, saving ─────────────────────────────────────────────────
void MusicLibraryView::loadLibrary()
{
    using stemdeck::library::LibraryStore;
    store = std::make_unique<LibraryStore> (keepOnDisk ? LibraryStore::defaultDataDir() : juce::File());
    auto tracks = store->loadTracks();
    entries.clear(); entries.reserve (tracks.size());
    for (auto& t : tracks)
    {
        Entry e; static_cast<stemdeck::library::Track&> (e) = std::move (t);
        const int i = (int) entries.size();
        byPath[e.file.getFullPathName()] = i; byId[e.id] = i;
        e.sortKey = naturalKey (e.title);
        if (e.inLibrary && ! e.infoRead) namesToRead.push_back (i);
        entries.push_back (std::move (e));
        changedTitles.push_back (i);
    }
    crateFolders = store->loadFolders();
    crates = store->loadCrates();
    playQueue.clear();
    for (const auto& path : store->loadQueue())
        if (juce::File::isAbsolutePath (path)) playQueue.push_back (juce::File (path));
}

void MusicLibraryView::restorePersistedCrates()
{
    refreshCrateSelector();
    rebuildView();
    checkFilesArePresent();
    for (const auto& path : crateFolders)
        if (const juce::File folder (path); folder.isDirectory())
            scanFolder (folder);
    const auto moved = store->getMoved();
    if (store->getProblem().isNotEmpty()) showStatus (store->getProblem());
    else if (moved.any())
        showStatus ("Your library moved to a new file: " + juce::String (moved.tracks) + (moved.tracks == 1 ? " song, " : " songs, ")
                    + juce::String (moved.crates) + (moved.crates == 1 ? " crate" : " crates") + ". The old files are still there.");
}

// A folder scan reads file times in whole seconds and a single file in milliseconds,
// so times are compared in whole seconds. Comparing milliseconds made every rescan
// see every song as changed and analyse the whole library again.
bool MusicLibraryView::sameFileTime (juce::int64 a, juce::int64 b) noexcept
{
    return a / 1000 == b / 1000;
}

MusicLibraryView::FileFacts MusicLibraryView::factsOf (const juce::File& file)
{
    FileFacts f { file, 0, 0, file.existsAsFile() };
    if (f.present) { f.modifiedMs = file.getLastModificationTime().toMilliseconds(); f.size = file.getSize(); }
    return f;
}

bool MusicLibraryView::addAudioFile (const juce::File& file)
{
    return stemdeck::drag::isSupportedAudioFile (file) && addFacts (factsOf (file));
}

// True if the song was not in the library before.
bool MusicLibraryView::addFacts (const FileFacts& f)
{
    const auto path = f.file.getFullPathName();
    if (const auto found = byPath.find (path); found != byPath.end())
    {
        auto& e = entries[(size_t) found->second];
        const bool cameBack = ! e.inLibrary;
        bool changed = false;
        e.present = f.present;
        if (f.present && (! sameFileTime (e.modifiedMs, f.modifiedMs) || (e.size != 0 && e.size != f.size)))
        {
            // A different file under the same name: look at it again. Rating and notes stay.
            e.analyzed = e.infoRead = false;
            e.contentHash = {}; e.fullHash = {};
            namesToRead.push_back (found->second);
            changed = true;
        }
        if (f.present && e.size == 0) changed = true;   // brought over from the old files, which had no size
        if (changed) { e.modifiedMs = f.modifiedMs; e.size = f.size; restCursor = crateCursor = 0; copiesDirty = true; }
        if (cameBack) { e.inLibrary = true; e.addedMs = nowMs(); restCursor = crateCursor = 0; copiesDirty = true; if (! e.infoRead) namesToRead.push_back (found->second); }
        if (cameBack || changed) save (e);
        viewNeedsRebuild();
        return cameBack;
    }
    Entry e;
    e.file = f.file; e.title = f.file.getFileNameWithoutExtension();
    e.addedMs = nowMs(); e.modifiedMs = f.modifiedMs; e.size = f.size; e.present = f.present;
    const int index = (int) entries.size();
    save (e);
    byPath[path] = index; byId[e.id] = index;
    entries.push_back (std::move (e));
    titleChanged (index);
    namesToRead.push_back (index);
    restCursor = 0; copiesDirty = true;
    viewNeedsRebuild();
    return true;
}

MusicLibraryView::Entry* MusicLibraryView::findEntry (const juce::File& file)
{
    const auto found = byPath.find (file.getFullPathName());
    return found == byPath.end() ? nullptr : &entries[(size_t) found->second];
}

juce::String MusicLibraryView::titleFor (const juce::File& file) const
{
    const auto found = byPath.find (file.getFullPathName());
    return found == byPath.end() ? juce::String() : entries[(size_t) found->second].title.trim();
}

juce::String MusicLibraryView::titleForName (const juce::String& fileStem) const
{
    if (titleByStemFor != entries.size())
    {
        titleByStem.clear();
        for (const auto& e : entries)
            if (const auto t = e.title.trim(); t.isNotEmpty())
            {
                const auto stem = e.file.getFileNameWithoutExtension();
                // Two songs with one file name and different titles: neither is used.
                if (const auto it = titleByStem.find (stem); it == titleByStem.end()) titleByStem[stem] = t;
                else if (it->second != t) it->second = {};
            }
        titleByStemFor = entries.size();
    }
    const auto it = titleByStem.find (fileStem);
    return it == titleByStem.end() ? juce::String() : it->second;
}

const MusicLibraryView::Entry* MusicLibraryView::selectedEntry() const
{
    const int row = table.getSelectedRow();
    return juce::isPositiveAndBelow (row, (int) view.size()) ? &entries[(size_t) view[(size_t) row]] : nullptr;
}

void MusicLibraryView::save (Entry& e) { store->save (e); }

void MusicLibraryView::titleChanged (int index)
{
    auto& e = entries[(size_t) index];
    e.sortKey = naturalKey (e.title);
    changedTitles.push_back (index);
    viewNeedsRebuild();
}

void MusicLibraryView::saveQueue()
{
    juce::StringArray paths;
    for (const auto& file : playQueue) paths.add (file.getFullPathName());
    store->saveQueue (paths);
}

// Is every known file still where it was? Off the message thread: 50,000 of them on
// a sleeping drive take a while. Only the answers that change something come back.
void MusicLibraryView::checkFilesArePresent()
{
    auto known = std::make_shared<std::vector<FileFacts>>();
    for (const auto& e : entries) if (e.inLibrary) known->push_back ({ e.file, e.modifiedMs, e.size, true });
    if (known->empty()) return;
    ++folderScans;
    filePool.addJob ([known, w = work, safe = juce::Component::SafePointer<MusicLibraryView> (this)]
    {
        auto news = std::make_shared<std::vector<FileFacts>>();
        for (const auto& was : *known)
        {
            if (w->stopping.load()) return;
            const auto is = factsOf (was.file);
            if (! is.present || ! sameFileTime (is.modifiedMs, was.modifiedMs) || is.size != was.size) news->push_back (is);
        }
        juce::MessageManager::callAsync ([safe, news]
        {
            auto* self = safe.getComponent();
            if (self == nullptr) return;
            const stemdeck::library::LibraryStore::Batch batch (*self->store);
            for (const auto& f : *news) self->addFacts (f);
            --self->folderScans;
            self->viewNeedsRebuild();
        });
    });
}

void MusicLibraryView::scanFolder (const juce::File& folder)
{
    ++folderScans;
    showStatus ("Looking through " + folder.getFileName() + u8 ("\xe2\x80\xa6"));
    filePool.addJob ([folder, w = work, safe = juce::Component::SafePointer<MusicLibraryView> (this)]
    {
        auto found = std::make_shared<std::vector<FileFacts>>();
        for (const auto& item : juce::RangedDirectoryIterator (folder, true, "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.m4a;*.ogg", juce::File::findFiles))
        {
            if (w->stopping.load()) return;
            if (item.getFile().getFileName().startsWith ("._")) continue;   // macOS leftovers on shared drives, not music
            found->push_back ({ item.getFile(), item.getModificationTime().toMilliseconds(), item.getFileSize(), true });
        }
        juce::MessageManager::callAsync ([safe, found] { if (auto* self = safe.getComponent()) self->importDiscoveredFiles (found, 0); });
    });
}

void MusicLibraryView::importDiscoveredFiles (std::shared_ptr<std::vector<FileFacts>> files, size_t startIndex)
{
    // In pieces, so a 50,000-song drive never holds the message thread. The table is
    // rebuilt by the timer, not once per piece.
    const size_t end = juce::jmin (files->size(), startIndex + 400);
    {
        const stemdeck::library::LibraryStore::Batch batch (*store);
        for (size_t i = startIndex; i < end; ++i) addFacts ((*files)[i]);
    }
    if (end < files->size())
    {
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MusicLibraryView> (this), files, end]
        { if (auto* self = safe.getComponent()) self->importDiscoveredFiles (files, end); });
        return;
    }
    --folderScans;
    viewNeedsRebuild();
}

// ── Imports ─────────────────────────────────────────────────────────────────
int MusicLibraryView::getImportedCrateCount() const noexcept
{
    return (int) std::count_if (crates.begin(), crates.end(), [] (const auto& c) { return ! c.smart; });
}

int MusicLibraryView::addImportedCrates (const std::vector<ImportedCrate>& imported)
{
    int found = 0;
    {
        const stemdeck::library::LibraryStore::Batch batch (*store);
        for (const auto& crate : imported)
        {
            if (crate.name.isEmpty()) continue;
            stemdeck::library::Crate c; c.name = crate.name; c.paths = crate.paths;
            store->saveCrate (c);   // one of the same name is replaced
            for (const auto& path : crate.paths)
                if (juce::File::isAbsolutePath (path) && juce::File (path).existsAsFile()) { addAudioFile (juce::File (path)); ++found; }
        }
    }
    crates = store->loadCrates();
    refreshCrateSelector();
    rebuildView();
    return found;
}

void MusicLibraryView::addImportedLibrary (const stemdeck::djimport::Library& lib)
{
    const stemdeck::library::LibraryStore::Batch batch (*store);
    stemdeck::djimport::Store brought;
    stemdeck::djimport::addToStore (brought, lib);
    for (const auto& t : lib.tracks)
    {
        const auto it = brought.find (t.path);
        store->saveImported (t.path, it != brought.end() ? it->second : stemdeck::djimport::Stored());
        const auto found = byPath.find (t.path);
        if (found == byPath.end() || t.names.isEmpty()) continue;
        auto& e = entries[(size_t) found->second];
        auto fill = [] (juce::String& field, const juce::String& value) { if (field.isEmpty()) field = value; };
        if (t.names.title.isNotEmpty() && e.title == e.file.getFileNameWithoutExtension()) { e.title = t.names.title; titleChanged (found->second); }
        fill (e.artist, t.names.artist); fill (e.album, t.names.album); fill (e.genre, t.names.genre); fill (e.comment, t.names.comment);
        save (e);
    }
    importedCache.clear();
    copiesDirty = true;
    refreshSavedPoints(); resized(); repaint();
    viewNeedsRebuild();
}

int MusicLibraryView::setUseImportedGrids (const stemdeck::djimport::Library& lib, bool use)
{
    stemdeck::djimport::Store kept;
    for (const auto& t : lib.tracks) { stemdeck::djimport::Stored s; if (store->loadImported (t.path, s)) kept[t.path] = std::move (s); }
    const int usable = stemdeck::djimport::setUseLibraryGrids (kept, lib, use);
    const stemdeck::library::LibraryStore::Batch batch (*store);
    for (const auto& [path, s] : kept) store->saveImported (path, s);
    importedCache.clear();
    return usable;
}

const stemdeck::djimport::Stored* MusicLibraryView::findImported (const juce::String& path)
{
    auto found = importedCache.find (path);
    if (found == importedCache.end())
    {
        if (importedCache.size() >= 64) importedCache.clear();
        stemdeck::djimport::Stored s; store->loadImported (path, s);
        found = importedCache.emplace (path, std::move (s)).first;   // an empty answer is remembered too
    }
    return found->second.isEmpty() ? nullptr : &found->second;
}

MusicLibraryView::PadLabel MusicLibraryView::getPadLabel (const juce::File& song, int pad, double padSeconds)
{
    if (const auto* s = findImported (song.getFullPathName()))
        for (const auto& c : s->cues)
            if (c.num == pad && std::abs (c.seconds - padSeconds) < 0.02) return { c.name, c.hasColour, c.colour };
    return {};
}

void MusicLibraryView::rememberPad (const juce::File& song, int pad, const stemdeck::djimport::Cue& cue)
{
    const auto path = song.getFullPathName();
    stemdeck::djimport::Stored s; store->loadImported (path, s);
    std::erase_if (s.cues, [pad] (const auto& c) { return c.num == pad; });
    auto c = cue; c.num = pad;
    s.cues.push_back (c);
    store->saveImported (path, s);
    importedCache.clear();
}

// ── Crates and smart crates ─────────────────────────────────────────────────
int MusicLibraryView::selectedCrateIndex() const
{
    const int i = crateSelector.getSelectedId() - kCrateIdBase;
    return juce::isPositiveAndBelow (i, (int) crates.size()) ? i : -1;
}

void MusicLibraryView::refreshCrateSelector()
{
    // Keep what is selected by what it is, not by its place in the list.
    const int id = crateSelector.getSelectedId();
    const auto folder = juce::isPositiveAndBelow (id - 2, crateFolders.size()) && id < kCrateIdBase ? crateSelector.getText() : juce::String();
    const auto crate = id >= kCrateIdBase ? crateSelector.getText() : juce::String();
    crateSelector.clear (juce::dontSendNotification);
    crateSelector.addItem ("All songs", 1);
    int select = 1;
    if (! crateFolders.isEmpty()) crateSelector.addSectionHeading ("Folders");
    for (int i = 0; i < crateFolders.size(); ++i)
    {
        auto name = juce::File (crateFolders[i]).getFileName();
        if (name.isEmpty()) name = crateFolders[i];
        crateSelector.addItem (name, i + 2);
        if (name == folder) select = i + 2;
    }
    for (const bool smart : { true, false })
    {
        bool heading = false;
        for (int i = 0; i < (int) crates.size(); ++i)
        {
            if (crates[(size_t) i].smart != smart) continue;
            if (! heading) { crateSelector.addSectionHeading (smart ? "Smart crates" : "Crates"); heading = true; }
            crateSelector.addItem (crates[(size_t) i].name, kCrateIdBase + i);
            if (crates[(size_t) i].name == crate) select = kCrateIdBase + i;
        }
    }
    crateSelector.setSelectedId (select, juce::dontSendNotification);
    removeFolderButton.setEnabled (select > 1);
    refreshSmartCrateButton();
}

bool MusicLibraryView::showCrate (const juce::String& name)
{
    for (int i = 0; i < (int) crates.size(); ++i)
        if (crates[(size_t) i].name == name)
        {
            crateSelector.setSelectedId (kCrateIdBase + i, juce::dontSendNotification);
            crateSelector.onChange();
            return true;
        }
    return false;
}

juce::int64 MusicLibraryView::saveSmartCrate (juce::int64 id, const juce::String& name, const stemdeck::library::SmartRules& rules)
{
    stemdeck::library::Crate c; c.id = id; c.smart = true; c.rules = rules;
    const auto wanted = name.trim().isNotEmpty() ? name.trim() : juce::String ("Smart crate");
    c.name = wanted;
    for (int n = 2; std::any_of (crates.begin(), crates.end(), [&] (const auto& other) { return other.name == c.name && other.id != id; }); ++n)
        c.name = wanted + " " + juce::String (n);
    if (! store->saveCrate (c)) return 0;
    const auto shown = c.name;
    crates = store->loadCrates();
    refreshCrateSelector();
    showCrate (shown);
    return c.id;
}

void MusicLibraryView::removeSelectedCrate()
{
    if (const int i = selectedCrateIndex(); i >= 0)
    {
        // Only the crate goes. Its songs stay in the library, and no file is touched.
        store->removeCrate (crates[(size_t) i].id);
        crates = store->loadCrates();
        refreshCrateSelector();
        rebuildView();
        showStatus (u8 ("Crate removed  \xe2\x80\xa2  its songs stay in the library"));
        return;
    }
    const int index = crateSelector.getSelectedId() - 2;
    if (! juce::isPositiveAndBelow (index, crateFolders.size())) return;
    const auto gone = folderPrefix (crateFolders[index]);
    crateFolders.remove (index);
    store->saveFolders (crateFolders);

    // Songs leave the list unless another folder or a crate still holds them. Their
    // ratings and notes are kept for if the folder comes back. No file is touched.
    std::unordered_set<juce::String> crated;
    for (const auto& c : crates) for (const auto& p : c.paths) crated.insert (p);
    {
        const stemdeck::library::LibraryStore::Batch batch (*store);
        for (auto& e : entries)
        {
            const auto path = e.file.getFullPathName();
            if (! e.inLibrary || ! path.startsWith (gone) || crated.count (path) != 0) continue;
            bool covered = false;
            for (const auto& f : crateFolders) covered = covered || path.startsWith (folderPrefix (f));
            if (! covered) { e.inLibrary = false; save (e); }
        }
    }
    copiesDirty = true;
    refreshCrateSelector();
    rebuildView();
    showStatus (u8 ("Folder removed  \xe2\x80\xa2  audio files were not deleted"));
}

const stemdeck::library::SmartRules* MusicLibraryView::activeRules() const
{
    if (editingRules) return &draftRules;
    const int i = selectedCrateIndex();
    return i >= 0 && crates[(size_t) i].smart ? &crates[(size_t) i].rules : nullptr;
}

bool MusicLibraryView::matches (const Entry& e, const stemdeck::library::SmartRules& r, juce::int64 now) const
{
    if ((r.bpmFrom > 0.0f || r.bpmTo > 0.0f) && e.bpm <= 0.0f) return false;
    if (r.bpmFrom > 0.0f && e.bpm < r.bpmFrom - 0.05f) return false;
    if (r.bpmTo > 0.0f && e.bpm > r.bpmTo + 0.05f) return false;
    if (r.genre.isNotEmpty() && ! e.genre.containsIgnoreCase (r.genre)) return false;
    if (r.addedWithinDays > 0 && e.addedMs < now - (juce::int64) r.addedWithinDays * 86400000LL) return false;
    if (r.notPlayedYet && e.playedMs > 0) return false;
    if (r.mixesWithPlaying)   // with every song being heard; with nothing playing the rule waits
        for (const auto& song : playingSongs)
            if (song.key.valid() && ! stemdeck::keymatch::compatible ({ e.keyPitchClass, e.keyMinor }, song.key)) return false;
    return true;
}

void MusicLibraryView::followPlayingSongs()
{
    if (! getPlayingSongs) return;
    auto now = getPlayingSongs();
    const bool same = now.size() == playingSongs.size()
        && std::equal (now.begin(), now.end(), playingSongs.begin(), [] (const auto& a, const auto& b) { return a.file == b.file && a.key == b.key; });
    if (same) return;
    for (const auto& song : now)
    {
        const bool started = std::none_of (playingSongs.begin(), playingSongs.end(), [&] (const auto& p) { return p.file == song.file; });
        if (auto* e = started ? findEntry (song.file) : nullptr)
        {
            e->playedMs = e->heardMs = nowMs(); ++e->playCount;
            save (*e);
            if (const auto* r = activeRules(); smartFilterId == playedRecently || (r != nullptr && r->notPlayedYet)) viewNeedsRebuild();
        }
    }
    playingSongs = std::move (now);
    if (const auto* r = activeRules(); r != nullptr && r->mixesWithPlaying) viewNeedsRebuild();
}

void MusicLibraryView::markFileLoaded (const juce::File& file)
{
    if (auto* e = findEntry (file)) { e->heardMs = nowMs(); save (*e); }
}

// ── Copies of the same song ─────────────────────────────────────────────────
// Same content first (every byte, checked only for files that already match in size
// and in samples), then same title, artist and length. Found and offered, never
// acted on: hiding a copy is the user's button, and no file is ever deleted.
void MusicLibraryView::refreshDuplicates()
{
    copiesDirty = false; lastCopiesMs = juce::Time::getMillisecondCounter();
    toHash.clear(); toHashFully.clear();
    Entries list;
    for (int i = 0; i < (int) entries.size(); ++i)
    {
        auto& e = entries[(size_t) i];
        e.copyGroup = -1; e.sameFile = false;
        if (e.inLibrary && e.present && ! e.hiddenCopy) list.push_back (i);
    }
    std::vector<int> parent (entries.size());
    std::iota (parent.begin(), parent.end(), 0);
    auto root = [&] (int i) { while (parent[(size_t) i] != i) i = parent[(size_t) i] = parent[(size_t) parent[(size_t) i]]; return i; };
    auto join = [&] (int a, int b) { parent[(size_t) root (b)] = root (a); };

    std::unordered_map<juce::int64, Entries> bySize;
    for (const int i : list) if (entries[(size_t) i].size > 0) bySize[entries[(size_t) i].size].push_back (i);
    for (const auto& [size, same] : bySize)
    {
        if (same.size() < 2) continue;
        std::map<juce::String, Entries> bySample, byAll;
        for (const int i : same)
            if (const auto& h = entries[(size_t) i].contentHash; h.isEmpty()) toHash.push_back (i); else bySample[h].push_back (i);
        for (const auto& [h, alike] : bySample)
            if (alike.size() > 1)
                for (const int i : alike)
                {
                    if (const auto& full = entries[(size_t) i].fullHash; full.isEmpty()) toHashFully.push_back (i); else byAll[full].push_back (i);
                }
        for (const auto& [h, equal] : byAll)
            if (equal.size() > 1)
                for (const int i : equal) { entries[(size_t) i].sameFile = true; join (equal.front(), i); }
    }
    Entries named;
    for (const int i : list) if (entries[(size_t) i].lengthSeconds > 1.0 && entries[(size_t) i].title.isNotEmpty()) named.push_back (i);
    std::vector<std::string> artist (entries.size());
    for (const int i : named) artist[(size_t) i] = entries[(size_t) i].artist.toLowerCase().toStdString();
    std::sort (named.begin(), named.end(), [&] (int a, int b)
    {
        const auto &x = entries[(size_t) a], &y = entries[(size_t) b];
        if (const int c = x.sortKey.compare (y.sortKey); c != 0) return c < 0;
        if (const int c = artist[(size_t) a].compare (artist[(size_t) b]); c != 0) return c < 0;
        return x.lengthSeconds < y.lengthSeconds;
    });
    for (size_t k = 1; k < named.size(); ++k)
    {
        const auto &x = entries[(size_t) named[k - 1]], &y = entries[(size_t) named[k]];
        if (x.sortKey == y.sortKey && artist[(size_t) named[k - 1]] == artist[(size_t) named[k]] && y.lengthSeconds - x.lengthSeconds <= 1.0)
            join (named[k - 1], named[k]);
    }
    std::vector<int> members (entries.size(), 0);
    for (const int i : list) ++members[(size_t) root (i)];
    for (const int i : list) if (members[(size_t) root (i)] > 1) entries[(size_t) i].copyGroup = root (i);
    if (smartFilterId == duplicates) viewNeedsRebuild();
}

void MusicLibraryView::hideOrShowSelectedCopy()
{
    const auto* chosen = selectedEntry();
    if (chosen == nullptr) return;
    auto& e = *findEntry (chosen->file);
    e.hiddenCopy = ! e.hiddenCopy;
    save (e);
    refreshDuplicates();
    rebuildView();
    showStatus (e.hiddenCopy ? u8 ("Copy hidden  \xe2\x80\xa2  the file is still on your disk. Find it under Hidden copies.") : juce::String ("Back in the list"));
}

// ── What the table shows ────────────────────────────────────────────────────
void MusicLibraryView::refreshTitleOrder()
{
    if (changedTitles.empty()) return;
    auto before = [this] (int a, int b)
    {
        const int c = entries[(size_t) a].sortKey.compare (entries[(size_t) b].sortKey);
        return c != 0 ? c < 0 : a < b;
    };
    std::sort (changedTitles.begin(), changedTitles.end());
    changedTitles.erase (std::unique (changedTitles.begin(), changedTitles.end()), changedTitles.end());
    std::vector<char> moved (entries.size(), 0);
    for (const int i : changedTitles) moved[(size_t) i] = 1;
    std::erase_if (titleOrder, [&] (int i) { return moved[(size_t) i] != 0; });
    std::sort (changedTitles.begin(), changedTitles.end(), before);
    const auto middle = (std::ptrdiff_t) titleOrder.size();
    titleOrder.insert (titleOrder.end(), changedTitles.begin(), changedTitles.end());
    std::inplace_merge (titleOrder.begin(), titleOrder.begin() + middle, titleOrder.end(), before);
    for (int rank = 0; rank < (int) titleOrder.size(); ++rank) entries[(size_t) titleOrder[(size_t) rank]].titleRank = rank;
    changedTitles.clear();
}

void MusicLibraryView::rebuildView()
{
    const auto started = juce::Time::getMillisecondCounterHiRes();
    viewDirty = false;
    setProposalActive = false;
    proposedSetSize = 0;
    loadSetButton.setEnabled (false);
    refreshTitleOrder();
    if (smartFilterId == duplicates && copiesDirty) refreshDuplicates();
    viewDirty = false;

    // The selection follows its songs, not its row numbers.
    std::vector<char> wasSelected (entries.size(), 0);
    const auto rows = table.getSelectedRows();
    for (int i = 0; i < rows.size(); ++i)
        if (juce::isPositiveAndBelow (rows[i], (int) view.size())) wasSelected[(size_t) view[(size_t) rows[i]]] = 1;

    // Search: the words go to the database's text index. A word that also reads as a
    // tempo or a key ("128", "8a") may match that instead.
    std::vector<char> found;
    if (filterText.isNotEmpty())
    {
        found.assign (entries.size(), 1);
        juce::StringArray plain;
        std::vector<juce::int64> ids;
        auto keep = [&] (const juce::String& text, const std::function<bool (const Entry&)>& or_)
        {
            if (! store->search (text, ids) && or_ == nullptr) return;
            std::vector<char> hit (entries.size(), 0);
            for (const auto id : ids) if (const auto it = byId.find (id); it != byId.end()) hit[(size_t) it->second] = 1;
            for (size_t i = 0; i < entries.size(); ++i) found[i] = found[i] && (hit[i] || (or_ != nullptr && or_ (entries[i])));
        };
        for (const auto& word : stemdeck::library::LibraryStore::searchWords (filterText))
        {
            const int number = word.getIntValue();
            const auto last = word.getLastCharacter();
            if (number >= 40 && number <= 240 && word.containsOnly ("0123456789"))
                keep (word, [number] (const Entry& e) { return e.bpm > 0.0f && juce::roundToInt (e.bpm) == number; });
            else if (number >= 1 && number <= 12 && word.length() <= 3 && (last == 'a' || last == 'b'))
                keep (word, [word] (const Entry& e) { return camelotCode (e.keyPitchClass, e.keyMinor).equalsIgnoreCase (word); });
            else plain.add (word);
        }
        if (! plain.isEmpty()) keep (plain.joinIntoString (" "), nullptr);
    }

    juce::String folder;
    std::unordered_set<juce::String> inCrate;
    bool plainCrate = false;
    const auto* rules = activeRules();
    if (! editingRules)
    {
        const int id = crateSelector.getSelectedId();
        if (id > 1 && id < kCrateIdBase && juce::isPositiveAndBelow (id - 2, crateFolders.size())) folder = folderPrefix (crateFolders[id - 2]);
        if (const int c = selectedCrateIndex(); c >= 0 && ! crates[(size_t) c].smart)
        {
            plainCrate = true;
            for (const auto& p : crates[(size_t) c].paths) inCrate.insert (p);
        }
    }

    const auto now = nowMs();
    view.clear(); view.reserve (entries.size());
    for (const int i : titleOrder)
    {
        const auto& e = entries[(size_t) i];
        if (! e.inLibrary || (! found.empty() && ! found[(size_t) i])) continue;
        // A hidden copy stays in a crate that names it: hiding tidies the list, not the crates.
        if (smartFilterId == hiddenCopies ? ! e.hiddenCopy : e.hiddenCopy && ! plainCrate) continue;
        if (folder.isNotEmpty() && ! e.file.getFullPathName().startsWith (folder)) continue;
        if (plainCrate && inCrate.count (e.file.getFullPathName()) == 0) continue;
        if (rules != nullptr && ! matches (e, *rules, now)) continue;
        bool ok = true;
        switch (smartFilterId)
        {
            case ready:          ok = e.analyzed && e.present; break;
            case analyzing:      ok = ! e.analyzed && e.present; break;
            case missing:        ok = ! e.present; break;
            case playedRecently: ok = e.playedMs > 0 && now - e.playedMs < 30LL * 86400000LL; break;
            case minorKeys:      ok = e.analyzed && e.keyMinor; break;
            case majorKeys:      ok = e.analyzed && ! e.keyMinor && e.keyPitchClass >= 0; break;
            case slow:           ok = e.bpm >= 60.0f && e.bpm < 100.0f; break;
            case medium:         ok = e.bpm >= 100.0f && e.bpm < 130.0f; break;
            case fast:           ok = e.bpm >= 130.0f; break;
            case favourites:     ok = e.favourite; break;
            case topRated:       ok = e.rating >= 4; break;
            case duplicates:     ok = e.copyGroup >= 0; break;
            case needsPrep:      ok = e.analyzed && e.rating == 0 && e.notes.trim().isEmpty(); break;
            default: break;
        }
        if (ok) view.push_back (i);
    }

    // Already in title order; other columns keep it within equal values.
    auto order = [this] (auto&& value)
    {
        std::stable_sort (view.begin(), view.end(), [&] (int a, int b)
        {
            const auto x = value (entries[(size_t) a]), y = value (entries[(size_t) b]);
            return sortForwards ? x < y : y < x;
        });
    };
    if (smartFilterId == duplicates)
        std::stable_sort (view.begin(), view.end(), [this] (int a, int b)   // copies together, same files first
        {
            const auto &x = entries[(size_t) a], &y = entries[(size_t) b];
            if (x.copyGroup != y.copyGroup)
                return entries[(size_t) x.copyGroup].titleRank < entries[(size_t) y.copyGroup].titleRank;
            return x.sameFile && ! y.sameFile;
        });
    else if (sortColumnId == colBpm)    order ([] (const Entry& e) { return e.bpm; });
    else if (sortColumnId == colLength) order ([] (const Entry& e) { return e.lengthSeconds; });
    else if (sortColumnId == colKey)
        order ([] (const Entry& e)
        {
            const stemdeck::keymatch::Key k { e.keyPitchClass, e.keyMinor };
            return k.valid() ? stemdeck::keymatch::camelotNumber (k) * 2 - (k.minor ? 1 : 0) : 0;
        });
    else if (sortColumnId == colStatus) order ([] (const Entry& e) { return ! e.present ? 0 : e.analyzed ? 2 : 1; });
    else if (sortColumnId == colArtist)
    {
        std::vector<std::string> key (entries.size());
        for (const int i : view) key[(size_t) i] = naturalKey (entries[(size_t) i].artist);
        std::stable_sort (view.begin(), view.end(), [&] (int a, int b)
        { const int c = key[(size_t) a].compare (key[(size_t) b]); return sortForwards ? c < 0 : c > 0; });
    }
    else if (! sortForwards) std::reverse (view.begin(), view.end());

    juce::SparseSet<int> selectRows;
    bool hadSelection = false;
    if (rows.size() > 0)
    {
        hadSelection = true;
        for (int r = 0; r < (int) view.size(); ++r) if (wasSelected[(size_t) view[(size_t) r]]) selectRows.addRange ({ r, r + 1 });
    }
    crateCursor = 0;
    table.updateContent();
    table.setSelectedRows (selectRows, juce::dontSendNotification);
    table.setVisible (getNumSongs() > 0);
    table.repaint();
    if (hadSelection && selectRows.isEmpty()) selectedRowsChanged (-1);
    refreshCount();
    lastRebuildMs = juce::Time::getMillisecondCounter();
    lastRebuildTook = (juce::uint32) (juce::Time::getMillisecondCounterHiRes() - started);
}

int MusicLibraryView::getNumSongs() const
{
    return (int) std::count_if (entries.begin(), entries.end(), [] (const Entry& e) { return e.inLibrary; });
}

void MusicLibraryView::showStatus (const juce::String& text)
{
    statusUntilMs = juce::Time::getMillisecondCounter() + 7000;
    countLabel.setText (text, juce::dontSendNotification);
    countLabel.setTooltip (text);   // the whole of it, when the bar is narrow
}

void MusicLibraryView::refreshCount()
{
    int songs = 0; toAnalyse = 0;
    for (const auto& e : entries)
        if (e.inLibrary) { ++songs; toAnalyse += ! e.analyzed && e.present && ! e.hiddenCopy ? 1 : 0; }
    if (statusUntilMs != 0 || setProposalActive) return;   // a message is showing
    const auto dot = u8 ("  \xe2\x80\xa2  ");
    auto text = juce::String ((int) view.size()) + ((int) view.size() == songs ? (songs == 1 ? " song" : " songs") : " of " + juce::String (songs) + " songs");
    if (toAnalyse > 0)
        text << dot << juce::String (toAnalyse) << (work->paused.load() ? " to analyse when the music stops" : " to analyse");
    if (const auto* r = activeRules(); r != nullptr && r->mixesWithPlaying
        && std::none_of (playingSongs.begin(), playingSongs.end(), [] (const auto& s) { return s.key.valid(); }))
        text << dot << "nothing is playing, so every key is shown";
    if (smartFilterId == duplicates && (! toHash.empty() || ! toHashFully.empty())) text << dot << "still comparing files";
    countLabel.setText (text, juce::dontSendNotification);
    countLabel.setTooltip (text);
}

// ── Background work ─────────────────────────────────────────────────────────
// Order: the rows on screen, then the rest of the crate or search being shown, then
// everything else. Nothing new starts while something plays or records, and a job
// that is running stops at its next window or file.
int MusicLibraryView::nextToAnalyse()
{
    auto wanted = [this] (int i)
    { const auto& e = entries[(size_t) i]; return ! e.analyzed && ! e.working && e.present && e.inLibrary && ! e.hiddenCopy; };
    if (isShowing() || isVisible())
        if (auto* port = table.getViewport())
        {
            const int top = port->getViewPositionY() / juce::jmax (1, table.getRowHeight());
            const int bottom = juce::jmin ((int) view.size(), top + port->getViewHeight() / juce::jmax (1, table.getRowHeight()) + 1);
            for (int r = top; r < bottom; ++r) if (wanted (view[(size_t) r])) return view[(size_t) r];
        }
    for (; crateCursor < view.size(); ++crateCursor) if (wanted (view[crateCursor])) return view[crateCursor];
    for (; restCursor < entries.size(); ++restCursor) if (wanted ((int) restCursor)) return (int) restCursor;
    return -1;
}

void MusicLibraryView::pumpWork()
{
    const bool busy = isBusy && isBusy();
    if (busy != work->paused.load()) { work->paused.store (busy); refreshCount(); }
    if (busy || work->stopping.load()) return;
    while (analysesRunning < analysisPool.getNumThreads())
    {
        const int i = nextToAnalyse();
        if (i < 0) break;
        startAnalysis (i);
    }
    if (fileJobRunning) return;
    // Names first (search needs them), then the two steps of finding equal files.
    if (! namesToRead.empty())      startFileJob (FileJob::names, namesToRead, 48);
    else if (! toHash.empty())      startFileJob (FileJob::sampledHash, toHash, 32);
    else if (! toHashFully.empty()) startFileJob (FileJob::fullHash, toHashFully, 4);
}

bool MusicLibraryView::isWorkIdle() const
{
    return analysesRunning == 0 && ! fileJobRunning && folderScans == 0 && namesToRead.empty() && toHash.empty() && toHashFully.empty()
        && ! copiesDirty && std::none_of (entries.begin(), entries.end(), [] (const Entry& e)
                                          { return e.inLibrary && e.present && ! e.hiddenCopy && ! e.analyzed; });
}

void MusicLibraryView::startAnalysis (int index)
{
    auto& e = entries[(size_t) index];
    e.working = true;
    ++analysesRunning;
    if (onAnalysisStarted) onAnalysisStarted (e.file);
    analysisPool.addJob ([file = e.file, w = work, safe = juce::Component::SafePointer<MusicLibraryView> (this)]
    {
        auto result = std::make_shared<AnalysisResult> (analyseFile (*w, file));
        juce::MessageManager::callAsync ([safe, file, result] { if (auto* self = safe.getComponent()) self->finishAnalysis (file, *result); });
    });
}

MusicLibraryView::AnalysisResult MusicLibraryView::analyseFile (Work& work, const juce::File& file)
{
    AnalysisResult result;
    result.facts = factsOf (file);
    if (work.shouldStop()) { result.givenUp = true; return result; }
    std::unique_ptr<juce::AudioFormatReader> reader (work.formats.createReaderFor (file));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0) return result;
    const double sr = reader->sampleRate;
    result.lengthSeconds = (double) reader->lengthInSamples / sr;
    const int channels = juce::jlimit (1, 2, (int) reader->numChannels);
    const int windowSamples = (int) std::round (sr * 30.0);
    if (reader->lengthInSamples <= (juce::int64) (sr * 90.0))
    {
        const int n = (int) reader->lengthInSamples;
        juce::AudioBuffer<float> buf (channels, juce::jmax (1, n));
        reader->read (&buf, 0, n, 0, true, true);
        if (work.shouldStop()) { result.givenUp = true; return result; }
        result.analysis = TrackAnalyzer::analyze (buf, sr);
        return result;
    }
    // Long songs are sampled across their structure rather than only from the intro.
    // Independent windows avoid inventing transients where pieces would be joined;
    // the median tempo rejects one ambient window and the strongest key wins.
    constexpr std::array<double, 3> centres { 0.18, 0.50, 0.82 };
    std::array<TrackAnalysis, centres.size()> windows;
    std::vector<float> bpms;
    float bestKeyConfidence = -1.0f;
    for (size_t index = 0; index < centres.size(); ++index)
    {
        if (work.shouldStop()) { result.givenUp = true; return result; }
        const auto centre = (juce::int64) std::llround (centres[index] * (double) reader->lengthInSamples);
        const auto start = juce::jlimit<juce::int64> (0, reader->lengthInSamples - windowSamples, centre - windowSamples / 2);
        juce::AudioBuffer<float> buf (channels, windowSamples);
        reader->read (&buf, 0, windowSamples, start, true, true);
        if (work.shouldStop()) { result.givenUp = true; return result; }
        windows[index] = TrackAnalyzer::analyze (buf, sr);
        if (windows[index].detectedBpm > 0.0f) bpms.push_back (windows[index].detectedBpm);
        if (windows[index].hasKey() && windows[index].keyConfidence > bestKeyConfidence)
        {
            result.analysis = windows[index];
            bestKeyConfidence = windows[index].keyConfidence;
        }
    }
    if (bestKeyConfidence < 0.0f) result.analysis = windows[1];
    if (! bpms.empty()) { std::sort (bpms.begin(), bpms.end()); result.analysis.detectedBpm = bpms[bpms.size() / 2]; }
    result.analysis.durationSeconds = result.lengthSeconds;
    return result;
}

void MusicLibraryView::finishAnalysis (const juce::File& file, const AnalysisResult& r)
{
    --analysesRunning;
    auto* e = findEntry (file);
    if (e == nullptr) return;
    e->working = false;
    if (r.givenUp) { crateCursor = restCursor = 0; return; }   // taken again when things are quiet
    if (! r.facts.present) { e->present = false; viewNeedsRebuild(); return; }
    auto sane = [] (float v, float lo, float hi) { return std::isfinite (v) && v >= lo && v <= hi ? v : 0.0f; };
    e->bpm = sane (r.analysis.detectedBpm, 20.0f, 999.0f);
    e->keyPitchClass = juce::isPositiveAndBelow (r.analysis.keyPitchClass, 12) ? r.analysis.keyPitchClass : -1;
    e->keyMinor = r.analysis.keyIsMinor;
    e->keyConfidence = sane (r.analysis.keyConfidence, 0.0f, 1.0f);
    e->lengthSeconds = r.lengthSeconds;
    e->modifiedMs = r.facts.modifiedMs; e->size = r.facts.size;
    e->analyzed = true;
    save (*e);
    copiesDirty = true;   // its length is known now
    if (setProposalActive) table.repaint(); else viewNeedsRebuild();
    pumpWork();
}

void MusicLibraryView::startFileJob (FileJob kind, std::vector<int>& from, size_t howMany)
{
    auto files = std::make_shared<std::vector<juce::File>>();
    while (! from.empty() && files->size() < howMany)
    {
        const auto& e = entries[(size_t) from.back()];
        if (e.present && e.inLibrary) files->push_back (e.file);
        from.pop_back();
    }
    if (files->empty()) return;
    fileJobRunning = true;
    filePool.addJob ([kind, files, w = work, safe = juce::Component::SafePointer<MusicLibraryView> (this)]
    {
        auto results = std::make_shared<std::vector<FileResult>>();
        for (const auto& file : *files)
        {
            FileResult r; r.path = file.getFullPathName();
            if (! w->shouldStop())
            {
                if (kind == FileJob::names) r.names = stemdeck::djimport::readFileNames (file);
                else if (kind == FileJob::sampledHash) r.value = AnalysisCache::hashFile (file);
                else r.value = hashWholeFile (file, [&w] { return w->shouldStop(); });
                r.done = kind != FileJob::fullHash || r.value.isNotEmpty() || ! w->shouldStop();
            }
            results->push_back (std::move (r));
        }
        juce::MessageManager::callAsync ([safe, kind, results] { if (auto* self = safe.getComponent()) self->finishFileJob (kind, *results); });
    });
}

void MusicLibraryView::finishFileJob (FileJob kind, const std::vector<FileResult>& results)
{
    fileJobRunning = false;
    {
        const stemdeck::library::LibraryStore::Batch batch (*store);
        for (const auto& r : results)
        {
            const auto found = byPath.find (r.path);
            if (found == byPath.end()) continue;
            const int index = found->second;
            auto& e = entries[(size_t) index];
            if (! r.done)   // the music started: later
            {
                (kind == FileJob::names ? namesToRead : kind == FileJob::sampledHash ? toHash : toHashFully).push_back (index);
                continue;
            }
            if (kind == FileJob::names)
            {
                auto take = [] (juce::String& field, const juce::String& value) { if (value.isNotEmpty()) field = value; };
                take (e.artist, r.names.artist); take (e.album, r.names.album); take (e.genre, r.names.genre); take (e.comment, r.names.comment);
                if (r.names.title.isNotEmpty() && r.names.title != e.title) { e.title = r.names.title; titleChanged (index); }
                e.infoRead = true;
                viewNeedsRebuild();
            }
            else if (r.value.isNotEmpty()) (kind == FileJob::sampledHash ? e.contentHash : e.fullHash) = r.value;
            else continue;   // unreadable: not a copy of anything
            copiesDirty = true;
            save (e);
        }
    }
    pumpWork();
}
