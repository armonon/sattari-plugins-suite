#include "MobileLibrary.h"
#include "MainPluginProcessor.h"
#include "MobileDesignTokens.h"
#include "MobileLibraryTransfer.h"
#include <algorithm>
#include <cmath>
#include <mutex>

namespace
{
using namespace stemdeck::mobile;
constexpr juce::int64 maxEncodedBytes = 512LL * 1024 * 1024;
constexpr juce::int64 reserveBytes = 512LL * 1024 * 1024;
constexpr size_t maxLibraryEntries = 5000;
constexpr juce::int64 maxCatalogBytes = 8LL * 1024 * 1024;
const juce::String capacityMessage = "Library full. Open a track's More menu and remove an entry before adding audio. Audio files are kept.";

juce::String kindName (const juce::String& kind)
{
    if (kind == "take") return "Voice take";
    if (kind == "set") return "Recorded set";
    if (kind == "stem") return "Imported stem";
    return "Local track";
}

juce::Colour artworkColour (const juce::String& title)
{
    const juce::Colour colours[] { mint, blue, amber, lilac, coral };
    return colours[(unsigned) title.hashCode() % 5];
}

void artwork (juce::Graphics& g, juce::Rectangle<float> area, const juce::String& title,
              const juce::String& kind)
{
    juce::Graphics::ScopedSaveState saved (g);
    juce::Path clip; clip.addRoundedRectangle (area, juce::jmin (14.0f, area.getWidth() / 8));
    g.reduceClipRegion (clip);
    const auto colour = artworkColour (title);
    g.setGradientFill (juce::ColourGradient (colour.darker (1.4f), area.getTopLeft(),
                                            juce::Colour (0xff10191f), area.getBottomRight(), false));
    g.fillRect (area);
    if (kind == "take")
        drawIcon (g, Icon::waveform, area.withSizeKeepingCentre (24, 24), colour);
    else
    {
        auto orb = area.translated (area.getWidth() * .31f, -area.getHeight() * .24f)
                       .withSizeKeepingCentre (area.getWidth() * 1.13f, area.getHeight() * 1.4f);
        g.setGradientFill (juce::ColourGradient (colour.withAlpha (.9f), orb.getBottomLeft(),
                                                juce::Colour (0xff121b23), orb.getTopRight(), false));
        g.fillEllipse (orb);
        g.setColour (colour.withAlpha (.22f)); g.drawEllipse (orb.reduced (1), 1.5f);
    }
}

void drawWaveform (juce::Graphics& g, juce::Rectangle<float> area,
                   const std::array<float, 48>& peaks, float progress)
{
    const float step = area.getWidth() / (float) peaks.size();
    for (size_t i = 0; i < peaks.size(); ++i)
    {
        const float height = juce::jmax (2.0f, peaks[i] * area.getHeight());
        g.setColour ((float) i / (float) peaks.size() < progress ? mint : muted.withAlpha (.6f));
        g.fillRoundedRectangle (area.getX() + (float) i * step,
                                area.getCentreY() - height * .5f, juce::jmax (1.f, step - 2), height, 1);
    }
}

class HitButton final : public juce::Button
{
public:
    explicit HitButton (juce::String title) : juce::Button (std::move (title)) {}
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        if (down || over || hasKeyboardFocus (true))
        {
            g.setColour (mint.withAlpha (down ? .14f : .06f));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), 12);
        }
    }
};

class SeekSurface final : public juce::Component
{
public:
    SeekSurface() { setTitle ("Seek preview audio"); setMouseCursor (juce::MouseCursor::PointingHandCursor); }
    std::function<void (float)> onSeek;
    void mouseDown (const juce::MouseEvent& event) override { seek (event); }
    void mouseDrag (const juce::MouseEvent& event) override { seek (event); }
private:
    void seek (const juce::MouseEvent& event)
    {
        if (onSeek && getWidth() > 0) onSeek (juce::jlimit (0.f, 1.f, event.position.x / (float) getWidth()));
    }
};

class RoundedTextEditor final : public juce::TextEditor
{
public:
    RoundedTextEditor()
    {
        setColour (backgroundColourId, juce::Colours::transparentBlack);
        setColour (outlineColourId, juce::Colours::transparentBlack);
        setColour (focusedOutlineColourId, juce::Colours::transparentBlack);
    }
    void paint (juce::Graphics& g) override
    {
        card (g, getLocalBounds().toFloat().reduced (.5f), 12, raised);
        juce::TextEditor::paint (g);
        if (hasKeyboardFocus (true))
        {
            g.setColour (mint); g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (1), 12, 1);
        }
    }
};
}

struct MobileLibraryStore::State
{
    State (juce::File folder, FreeSpaceProvider provider)
        : root (std::move (folder)), freeSpace (provider ? std::move (provider)
            : FreeSpaceProvider ([] (const juce::File& file) { return file.getBytesFreeOnVolume(); })) {}
    juce::File root;
    const FreeSpaceProvider freeSpace;
    mutable std::mutex entriesMutex, saveMutex;
    std::vector<Entry> entries;
    std::vector<Collection> collections;
    std::vector<QueueItem> queue;
    juce::StringArray hiddenRecordings;
    juce::String lastError;
    bool writeBlocked = false;

    juce::String pathKey (const juce::File& file) const
    { return file.isAChildOf (root) ? file.getRelativePathFrom (root) : file.getFullPathName(); }
    void setError (const juce::String& error)
    { const std::lock_guard lock (entriesMutex); lastError = error; }
    juce::String error() const
    { const std::lock_guard lock (entriesMutex); return lastError; }
    juce::String admissionError (const juce::File& updating = {}) const
    {
        const std::lock_guard lock (entriesMutex);
        if (writeBlocked) return lastError;
        if (entries.size() >= maxLibraryEntries
            && std::none_of (entries.begin(), entries.end(), [&] (const Entry& e) { return e.file == updating; }))
            return capacityMessage;
        return {};
    }
    bool isHidden (const juce::File& file) const
    { const std::lock_guard lock (entriesMutex); return hiddenRecordings.contains (pathKey (file)); }

    std::vector<Entry> snapshot() const
    {
        const std::lock_guard lock (entriesMutex);
        return entries;
    }

    bool contains (const juce::File& file) const
    {
        const std::lock_guard lock (entriesMutex);
        return std::any_of (entries.begin(), entries.end(), [&] (const Entry& e) { return e.file == file; });
    }

    juce::String index (const juce::File& file, const juce::String& kind)
    {
        if (auto error = admissionError (file); error.isNotEmpty()) return error;
        if (! file.existsAsFile()) return "This audio file is no longer available.";
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        auto reader = std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (file));
        if (! reader || reader->lengthInSamples <= 0 || ! std::isfinite (reader->sampleRate)
            || reader->sampleRate < 8000.0 || reader->numChannels == 0)
            return "This file could not be opened as audio. Choose WAV, AIFF, FLAC, MP3 or M4A.";

        Entry entry;
        entry.id = juce::Uuid().toString(); entry.title = file.getFileNameWithoutExtension();
        entry.kind = kind; entry.file = file; entry.addedAt = juce::Time::currentTimeMillis();
        entry.durationSeconds = (double) reader->lengthInSamples / reader->sampleRate;
        juce::AudioBuffer<float> block (2, 512);
        for (size_t i = 0; i < entry.waveform.size(); ++i)
        {
            const auto position = (juce::int64) ((double) i / (double) entry.waveform.size()
                                               * (double) reader->lengthInSamples);
            block.clear();
            if (reader->read (&block, 0, block.getNumSamples(), position, true, true))
            {
                const float peak = block.getMagnitude (0, block.getNumSamples());
                entry.waveform[i] = std::isfinite (peak) ? juce::jlimit (0.f, 1.f, peak) : 0.f;
            }
        }
        {
            const std::lock_guard lock (entriesMutex);
            if (writeBlocked) return lastError;
            auto candidate = entries;
            auto hidden = hiddenRecordings;
            hidden.removeString (pathKey (file));
            auto found = std::find_if (candidate.begin(), candidate.end(), [&] (const Entry& e) { return e.file == file; });
            if (found == candidate.end())
            {
                if (candidate.size() >= maxLibraryEntries) return capacityMessage;
                candidate.insert (candidate.begin(), std::move (entry));
            }
            else
            {
                entry.id = found->id; entry.addedAt = found->addedAt;
                entry.title = found->title; entry.artist = found->artist; entry.album = found->album;
                entry.key = found->key; entry.bpm = found->bpm; entry.favorite = found->favorite; entry.kind = found->kind;
                *found = std::move (entry);
            }
            if (encode (candidate, hidden, collections, queue).getNumBytesAsUTF8() > (size_t) maxCatalogBytes) return capacityMessage;
            entries = std::move (candidate); hiddenRecordings = std::move (hidden);
        }
        return {};
    }

    juce::String encode (const std::vector<Entry>& values, const juce::StringArray& hidden,
                         const std::vector<Collection>& crates, const std::vector<QueueItem>& upcoming) const
    {
        juce::Array<juce::var> rows;
        for (const auto& e : values)
        {
            auto* row = new juce::DynamicObject();
            row->setProperty ("id", e.id); row->setProperty ("title", e.title);
            row->setProperty ("kind", e.kind);
            row->setProperty ("artist", e.artist); row->setProperty ("album", e.album);
            row->setProperty ("key", e.key); row->setProperty ("bpm", e.bpm); row->setProperty ("favorite", e.favorite);
            row->setProperty ("path", pathKey (e.file));
            row->setProperty ("owned", e.file.isAChildOf (root));
            row->setProperty ("duration", e.durationSeconds); row->setProperty ("addedAt", e.addedAt);
            juce::Array<juce::var> peaks; for (float v : e.waveform) peaks.add (v);
            row->setProperty ("waveform", peaks); rows.add (juce::var (row));
        }
        auto* doc = new juce::DynamicObject(); doc->setProperty ("version", 2); doc->setProperty ("entries", rows);
        juce::Array<juce::var> crateRows, queueRows;
        for (const auto& c : crates)
        {
            auto* row = new juce::DynamicObject(); row->setProperty ("id", c.id); row->setProperty ("name", c.name);
            juce::Array<juce::var> ids; for (const auto& id : c.entryIds) ids.add (id);
            row->setProperty ("entries", ids); crateRows.add (juce::var (row));
        }
        for (const auto& q : upcoming)
        {
            auto* row = new juce::DynamicObject(); row->setProperty ("id", q.id); row->setProperty ("entryId", q.entryId);
            queueRows.add (juce::var (row));
        }
        doc->setProperty ("collections", crateRows); doc->setProperty ("queue", queueRows);
        juce::Array<juce::var> ignored; for (const auto& path : hidden) ignored.add (path);
        doc->setProperty ("hiddenRecordings", ignored);
        return juce::JSON::toString (juce::var (doc), true);
    }

    bool write (const juce::String& json)
    {
        if (json.getNumBytesAsUTF8() > (size_t) maxCatalogBytes) return false;
        if (root.createDirectory().failed()) return false;
        juce::TemporaryFile temporary (root.getChildFile ("library.json"));
        return temporary.getFile().replaceWithText (json)
            && temporary.overwriteTargetFileWithTemporary();
    }

    bool save()
    {
        const std::lock_guard saveLock (saveMutex);
        juce::String json;
        {
            const std::lock_guard lock (entriesMutex);
            if (writeBlocked) return false;
            json = encode (entries, hiddenRecordings, collections, queue);
        }
        return write (json);
    }

    juce::String remove (const juce::File& file)
    {
        const std::lock_guard saveLock (saveMutex);
        const std::lock_guard lock (entriesMutex);
        if (writeBlocked) return lastError;
        auto candidate = entries;
        candidate.erase (std::remove_if (candidate.begin(), candidate.end(), [&] (const Entry& e) { return e.file == file; }), candidate.end());
        auto hidden = hiddenRecordings;
        if (file.isAChildOf (root.getChildFile ("Recordings"))) hidden.addIfNotAlreadyThere (pathKey (file));
        auto crates = collections; auto upcoming = queue;
        for (const auto& e : entries) if (e.file == file)
        {
            for (auto& c : crates) c.entryIds.removeString (e.id);
            upcoming.erase (std::remove_if (upcoming.begin(), upcoming.end(), [&] (const QueueItem& q) { return q.entryId == e.id; }), upcoming.end());
        }
        if (! write (encode (candidate, hidden, crates, upcoming))) return "Could not update Bounce. Check available storage and try again.";
        entries = std::move (candidate); hiddenRecordings = std::move (hidden);
        collections = std::move (crates); queue = std::move (upcoming); lastError.clear();
        return {};
    }

    juce::Result mutate (const std::function<juce::Result (std::vector<Entry>&, std::vector<Collection>&, std::vector<QueueItem>&)>& action)
    {
        const std::lock_guard saveLock (saveMutex);
        const std::lock_guard lock (entriesMutex);
        if (writeBlocked) return juce::Result::fail (lastError);
        auto candidate = entries; auto crates = collections; auto upcoming = queue;
        const auto result = action (candidate, crates, upcoming);
        if (result.failed()) return result;
        if (! write (encode (candidate, hiddenRecordings, crates, upcoming)))
            return juce::Result::fail ("Could not save this change. Check available storage and try again.");
        entries = std::move (candidate); collections = std::move (crates); queue = std::move (upcoming); lastError.clear();
        return juce::Result::ok();
    }

    void load()
    {
        const auto file = root.getChildFile ("library.json");
        if (! file.existsAsFile()) return;
        if (file.getSize() > maxCatalogBytes)
        {
            writeBlocked = true;
            lastError = "This saved library is too large to open. Its library file and audio are preserved in Files; move the library file aside to start a new catalog.";
            return;
        }
        const auto doc = juce::JSON::parse (file);
        if (((int) doc.getProperty ("version", 0) != 1 && (int) doc.getProperty ("version", 0) != 2)
            || ! doc.getProperty ("entries", {}).isArray())
        {
            writeBlocked = true;
            lastError = "This library could not be opened. Its saved files are unchanged. Restore your library file from a backup in Files.";
            return;
        }
        auto hidden = doc.getProperty ("hiddenRecordings", {});
        if (auto* array = hidden.getArray()) for (const auto& path : *array) hiddenRecordings.addIfNotAlreadyThere (path.toString());
        auto rows = doc.getProperty ("entries", juce::var());
        if (auto* array = rows.getArray())
            for (const auto& row : *array)
            {
                if (! row.isObject()) continue;
                Entry e;
                const auto path = row.getProperty ("path", {}).toString();
                if (path.isEmpty()) continue;
                if ((bool) row.getProperty ("owned", false))
                {
                    if (juce::File::isAbsolutePath (path)) continue;
                    e.file = root.getChildFile (path);
                    if (! e.file.isAChildOf (root)) continue;
                }
                else
                {
                    if (! juce::File::isAbsolutePath (path)) continue;
                    e.file = juce::File (path);
                }
                e.id = row.getProperty ("id", {}).toString();
                e.title = row.getProperty ("title", e.file.getFileNameWithoutExtension()).toString();
                e.kind = row.getProperty ("kind", "track").toString();
                e.artist = row.getProperty ("artist", {}).toString().substring (0, 200);
                e.album = row.getProperty ("album", {}).toString().substring (0, 200);
                e.key = row.getProperty ("key", {}).toString().substring (0, 24);
                e.bpm = (double) row.getProperty ("bpm", 0.0);
                if (! std::isfinite (e.bpm) || e.bpm < 0 || e.bpm > 400) e.bpm = 0;
                e.favorite = (bool) row.getProperty ("favorite", false);
                e.durationSeconds = (double) row.getProperty ("duration", 0.0);
                if (! std::isfinite (e.durationSeconds)) e.durationSeconds = 0;
                e.addedAt = (juce::int64) row.getProperty ("addedAt", 0);
                auto peaks = row.getProperty ("waveform", juce::var());
                if (const auto* a = peaks.getArray())
                    for (int i = 0; i < juce::jmin (a->size(), (int) e.waveform.size()); ++i)
                    {
                        const float v = (float) (*a)[i];
                        e.waveform[(size_t) i] = std::isfinite (v) ? juce::jlimit (0.f, 1.f, v) : 0.f;
                    }
                entries.push_back (std::move (e));
            }
        auto known = [this] (const juce::String& id) { return std::any_of (entries.begin(), entries.end(), [&] (const Entry& e) { return e.id == id; }); };
        auto savedCrates = doc.getProperty ("collections", {});
        if (auto* rows = savedCrates.getArray()) for (const auto& row : *rows)
        {
            if (collections.size() >= 128) break;
            Collection c; c.id = row.getProperty ("id", {}).toString(); c.name = row.getProperty ("name", {}).toString().trim().substring (0, 80);
            if (c.id.isEmpty() || c.name.isEmpty()) continue;
            auto ids = row.getProperty ("entries", {});
            if (auto* values = ids.getArray()) for (const auto& id : *values) if (known (id.toString())) c.entryIds.addIfNotAlreadyThere (id.toString());
            collections.push_back (std::move (c));
        }
        auto savedQueue = doc.getProperty ("queue", {});
        if (auto* rows = savedQueue.getArray()) for (const auto& row : *rows)
        {
            if (queue.size() >= 1000) break;
            QueueItem q { row.getProperty ("id", {}).toString(), row.getProperty ("entryId", {}).toString() };
            if (q.id.isNotEmpty() && known (q.entryId)) queue.push_back (std::move (q));
        }
        if (entries.size() >= maxLibraryEntries) lastError = capacityMessage;
    }
};

MobileLibraryStore::MobileLibraryStore (juce::File root, FreeSpaceProvider freeSpace)
    : alive (std::make_shared<std::atomic<bool>> (true))
{
    if (root == juce::File())
    {
       #if JUCE_IOS
        root = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("StemDeck");
       #else
        const auto previewRoot = juce::SystemStats::getEnvironmentVariable ("STEMDECK_MOBILE_DATA_DIR", {});
        root = juce::File::isAbsolutePath (previewRoot) ? juce::File (previewRoot)
            : juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                  .getChildFile ("Sattari").getChildFile ("StemDeck").getChildFile ("Mobile");
       #endif
    }
    state = std::make_shared<State> (std::move (root), std::move (freeSpace));
    state->load();
}
MobileLibraryStore::~MobileLibraryStore() { alive->store (false); }
juce::File MobileLibraryStore::mediaDirectory() const { return state->root.getChildFile ("Audio"); }
juce::File MobileLibraryStore::recordingsDirectory() const { return state->root.getChildFile ("Recordings"); }
juce::File MobileLibraryStore::projectsDirectory() const { return state->root.getChildFile ("Projects"); }
std::vector<MobileLibraryStore::Entry> MobileLibraryStore::getEntries() const { return state->snapshot(); }
juce::String MobileLibraryStore::getLastError() const { return state->error(); }
juce::int64 MobileLibraryStore::availableSpace(const juce::File& file) const
{ return juce::jmax ((juce::int64) 0, state->freeSpace(file)); }

std::vector<MobileLibraryStore::Collection> MobileLibraryStore::getCollections() const
{ const std::lock_guard lock (state->entriesMutex); return state->collections; }
std::vector<MobileLibraryStore::QueueItem> MobileLibraryStore::getQueue() const
{ const std::lock_guard lock (state->entriesMutex); return state->queue; }

std::vector<MobileLibraryStore::Entry> MobileLibraryStore::queryEntries (const Query& query) const
{
    auto values = getEntries();
    juce::StringArray ids;
    if (query.collectionId.isNotEmpty())
        for (const auto& c : getCollections()) if (c.id == query.collectionId) ids = c.entryIds;
    const auto words = juce::StringArray::fromTokens (query.text.trim().toLowerCase(), " \t", "\"");
    values.erase (std::remove_if (values.begin(), values.end(), [&] (const Entry& e)
    {
        if (query.kind.isNotEmpty() && e.kind != query.kind) return true;
        if (query.favoritesOnly && ! e.favorite) return true;
        if (query.collectionId.isNotEmpty() && ! ids.contains (e.id)) return true;
        const auto haystack = (e.title + " " + e.artist + " " + e.album + " " + e.key + " " + (e.bpm > 0 ? juce::String (e.bpm, 1) : juce::String())).toLowerCase();
        for (const auto& word : words) if (! haystack.contains (word)) return true;
        return false;
    }), values.end());
    std::stable_sort (values.begin(), values.end(), [&] (const Entry& a, const Entry& b)
    {
        if (query.sort == Sort::recent) return a.addedAt > b.addedAt;
        if (query.sort == Sort::bpm && a.bpm != b.bpm) return a.bpm > 0 && (b.bpm == 0 || a.bpm < b.bpm);
        const auto first = query.sort == Sort::artist ? a.artist : query.sort == Sort::album ? a.album : query.sort == Sort::key ? a.key : a.title;
        const auto second = query.sort == Sort::artist ? b.artist : query.sort == Sort::album ? b.album : query.sort == Sort::key ? b.key : b.title;
        const int order = first.compareIgnoreCase (second);
        return order != 0 ? order < 0 : a.title.compareIgnoreCase (b.title) < 0;
    });
    return values;
}

juce::Result MobileLibraryStore::updateMetadata (const juce::String& id, const Metadata& metadata)
{
    if (metadata.title.trim().isEmpty() || metadata.title.length() > 200 || metadata.artist.length() > 200
        || metadata.album.length() > 200 || metadata.key.length() > 24 || ! std::isfinite (metadata.bpm)
        || metadata.bpm < 0 || metadata.bpm > 400)
        return juce::Result::fail ("Enter a title and a tempo from 0 to 400 BPM. Use 0 for an unknown tempo.");
    auto result = state->mutate ([&] (auto& entries, auto&, auto&)
    {
        for (auto& e : entries) if (e.id == id)
        { e.title = metadata.title.trim(); e.artist = metadata.artist.trim(); e.album = metadata.album.trim(); e.key = metadata.key.trim(); e.bpm = metadata.bpm; return juce::Result::ok(); }
        return juce::Result::fail ("This audio is no longer in Bounce.");
    });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::setFavorite (const juce::String& id, bool value)
{
    auto result = state->mutate ([&] (auto& entries, auto&, auto&)
    { for (auto& e : entries) if (e.id == id) { e.favorite = value; return juce::Result::ok(); } return juce::Result::fail ("This audio is no longer in Bounce."); });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::createCollection (const juce::String& name)
{
    auto result = state->mutate ([&] (auto&, auto& crates, auto&)
    {
        const auto title = name.trim();
        if (title.isEmpty() || title.length() > 80) return juce::Result::fail ("Choose a crate name from 1 to 80 characters.");
        if (crates.size() >= 128) return juce::Result::fail ("You can keep up to 128 crates.");
        for (const auto& c : crates) if (c.name.equalsIgnoreCase (title)) return juce::Result::fail ("A crate with this name already exists.");
        crates.push_back ({ juce::Uuid().toString(), title, {} }); return juce::Result::ok();
    });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::renameCollection (const juce::String& id, const juce::String& name)
{
    auto result = state->mutate ([&] (auto&, auto& crates, auto&)
    {
        const auto title = name.trim();
        if (title.isEmpty() || title.length() > 80) return juce::Result::fail ("Choose a crate name from 1 to 80 characters.");
        for (const auto& c : crates) if (c.id != id && c.name.equalsIgnoreCase (title)) return juce::Result::fail ("A crate with this name already exists.");
        for (auto& c : crates) if (c.id == id) { c.name = title; return juce::Result::ok(); }
        return juce::Result::fail ("This crate is no longer available.");
    });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::deleteCollection (const juce::String& id)
{
    auto result = state->mutate ([&] (auto&, auto& crates, auto&)
    { crates.erase (std::remove_if (crates.begin(), crates.end(), [&] (const Collection& c) { return c.id == id; }), crates.end()); return juce::Result::ok(); });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::setCollectionMembership (const juce::String& crateId, const juce::String& entryId, bool value)
{
    auto result = state->mutate ([&] (auto& entries, auto& crates, auto&)
    {
        if (std::none_of (entries.begin(), entries.end(), [&] (const Entry& e) { return e.id == entryId; })) return juce::Result::fail ("This audio is no longer in Bounce.");
        for (auto& c : crates) if (c.id == crateId)
        { if (value) c.entryIds.addIfNotAlreadyThere (entryId); else c.entryIds.removeString (entryId); return juce::Result::ok(); }
        return juce::Result::fail ("This crate is no longer available.");
    });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::enqueue (const juce::String& id)
{
    auto result = state->mutate ([&] (auto& entries, auto&, auto& queue)
    {
        if (queue.size() >= 1000) return juce::Result::fail ("The queue holds up to 1,000 tracks.");
        if (std::none_of (entries.begin(), entries.end(), [&] (const Entry& e) { return e.id == id; })) return juce::Result::fail ("This audio is no longer in Bounce.");
        queue.push_back ({ juce::Uuid().toString(), id }); return juce::Result::ok();
    });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::moveQueueItem (const juce::String& id, int index)
{
    auto result = state->mutate ([&] (auto&, auto&, auto& queue)
    {
        auto found = std::find_if (queue.begin(), queue.end(), [&] (const QueueItem& q) { return q.id == id; });
        if (found == queue.end() || ! juce::isPositiveAndBelow (index, (int) queue.size())) return juce::Result::fail ("This queue position is unavailable.");
        auto item = *found; queue.erase (found); queue.insert (queue.begin() + index, std::move (item)); return juce::Result::ok();
    });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::removeQueueItem (const juce::String& id)
{
    auto result = state->mutate ([&] (auto&, auto&, auto& queue)
    { queue.erase (std::remove_if (queue.begin(), queue.end(), [&] (const QueueItem& q) { return q.id == id; }), queue.end()); return juce::Result::ok(); });
    if (result.wasOk()) notifyLater(); return result;
}
juce::Result MobileLibraryStore::clearQueue()
{
    auto result = state->mutate ([] (auto&, auto&, auto& queue) { queue.clear(); return juce::Result::ok(); });
    if (result.wasOk()) notifyLater(); return result;
}

void MobileLibraryStore::notifyLater()
{
    const auto token = alive;
    juce::MessageManager::callAsync ([this, token] { if (token->load()) sendChangeMessage(); });
}

void MobileLibraryStore::addFile (const juce::File& file, juce::String kind)
{
    auto shared = state; auto token = alive;
    juce::Thread::launch ([this, shared, token, file, kind = std::move (kind)]
    {
        auto error = shared->index (file, kind);
        if (error.isEmpty() && ! shared->save()) error = "Audio is safe, but Bounce could not save its catalog. Check available storage and try again.";
        shared->setError (error);
        juce::MessageManager::callAsync ([this, token] { if (token->load()) sendChangeMessage(); });
    });
}

void MobileLibraryStore::importAudio (juce::URL source,
                                     std::function<void (juce::File, juce::String)> completion,
                                     juce::String kind)
{
    auto shared = state; auto token = alive;
    if (kind != "stem" && kind != "take" && kind != "set") kind = "track";
    juce::Thread::launch ([this, shared, token, source = std::move (source), completion = std::move (completion), kind]
    {
        juce::File imported;
        juce::String error;
        auto directory = shared->root.getChildFile ("Audio").getChildFile (juce::Uuid().toString());
        if (auto admission = shared->admissionError(); admission.isNotEmpty()) error = admission;
        else if (! source.isLocalFile()) error = "Choose an audio document from Files.";
        else if (directory.createDirectory().failed()) error = "Could not create the audio folder.";
        else if (shared->freeSpace(directory) < maxEncodedBytes + reserveBytes)
            error = "Import needs 1 GB free so there is room for your recording.";
        else
        {
            // JUCE's URL carries the iOS security bookmark. Do not convert it to a
            // File before opening the stream, or access can expire after selection.
            auto input = source.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress));
            auto name = juce::File::createLegalFileName (source.getFileName());
            if (name.isEmpty() || name == "." || name == "..") name = "Imported audio.wav";
            auto target = directory.getChildFile (name);
            auto output = target.createOutputStream();
            if (! input || ! output) error = "Could not read this document. Download it in Files and try again.";
            else if (input->getTotalLength() > maxEncodedBytes) error = "Choose an audio file smaller than 512 MB.";
            else
            {
                std::array<char, 65536> bytes {};
                juce::int64 copied = 0;
                while (! input->isExhausted())
                {
                    if (! token->load()) { error = "Import cancelled."; break; }
                    const int count = input->read (bytes.data(), (int) bytes.size());
                    if (count <= 0) { error = "The document could not be copied completely."; break; }
                    copied += count;
                    if (copied > maxEncodedBytes) { error = "Choose an audio file smaller than 512 MB."; break; }
                    if (! output->write (bytes.data(), (size_t) count)) { error = "There is not enough storage to finish the import."; break; }
                }
                output->flush();
                if (output->getStatus().failed()) error = "Could not finish saving the audio.";
                if (copied == 0 && error.isEmpty()) error = "This audio document is empty.";
                if (input->getTotalLength() >= 0 && copied != input->getTotalLength() && error.isEmpty())
                    error = "The document could not be copied completely.";
            }
            output.reset(); input.reset();
            if (error.isEmpty()) error = shared->index (target, kind);
            if (error.isEmpty())
            {
                imported = target;
                if (! shared->save()) error = "Audio was imported, but the library could not be saved. Try again.";
            }
            else target.deleteFile(); // Only our partial/invalid copy, never the selected source.
        }
        shared->setError (error);
        juce::MessageManager::callAsync ([this, token, imported, error, completion]
        {
            if (! token->load()) return;
            sendChangeMessage();
            if (completion) completion (imported, error);
        });
    });
}

void MobileLibraryStore::removeFile (const juce::File& file, std::function<void (juce::String)> completion)
{
    auto shared = state; auto token = alive;
    juce::Thread::launch ([this, shared, token, file, completion = std::move (completion)]
    {
        const auto error = shared->remove (file); shared->setError (error);
        juce::MessageManager::callAsync ([this, token, error, completion]
        {
            if (! token->load()) return;
            sendChangeMessage(); if (completion) completion (error);
        });
    });
}

void MobileLibraryStore::refreshRecordings()
{
    auto shared = state; auto token = alive;
    const auto directory = recordingsDirectory();
    juce::Thread::launch ([this, shared, token, directory]
    {
        bool changed = false;
        for (const auto& file : directory.findChildFiles (juce::File::findFiles, true))
        {
            if (! token->load()) return;
            if (! file.hasFileExtension ("wav;aif;aiff;flac;m4a")) continue;
            if (shared->contains (file) || shared->isHidden (file)) continue;
            const auto name = file.getFileNameWithoutExtension();
            // The recorder also writes private per-deck sources/prints for
            // session restoration. Those are not additional finished mixes.
            if (name.containsIgnoreCase ("-deck-")) continue;
            const bool isMic = name.endsWithIgnoreCase ("-mic");
            if (isMic && name.startsWithIgnoreCase ("Live set ")) continue;
            const auto kind = isMic ? "take" : "set";
            if (shared->index (file, kind).isEmpty()) changed = true;
        }
        if (changed) shared->save();
        juce::MessageManager::callAsync ([this, token] { if (token->load()) sendChangeMessage(); });
    });
}

juce::Result MobileLibraryStore::checkPortableAdmission (size_t additionalFiles) const
{
    const std::lock_guard lock (state->entriesMutex);
    if (state->writeBlocked) return juce::Result::fail (state->lastError);
    if (state->entries.size() + additionalFiles > maxLibraryEntries) return juce::Result::fail (capacityMessage);
    return juce::Result::ok();
}

juce::Result MobileLibraryStore::registerPortableAudio (const juce::File& file, const juce::var& metadata)
{
    auto error = state->index (file, metadata.getProperty ("kind", "track").toString());
    if (error.isNotEmpty()) return juce::Result::fail (error);
    const auto entries = getEntries();
    for (const auto& e : entries) if (e.file == file)
    {
        Metadata m { metadata.getProperty ("title", e.title).toString(), metadata.getProperty ("artist", {}).toString(),
                     metadata.getProperty ("album", {}).toString(), metadata.getProperty ("key", {}).toString(), (double) metadata.getProperty ("bpm", 0.0) };
        auto result = updateMetadata (e.id, m);
        if (result.failed()) return result;
        return setFavorite (e.id, (bool) metadata.getProperty ("favorite", false));
    }
    return juce::Result::fail ("The imported audio could not be indexed.");
}

std::vector<MobileLibraryStore::Project> MobileLibraryStore::listProjects() const
{
    std::vector<Project> result;
    for (const auto& file : projectsDirectory().findChildFiles (juce::File::findFiles, false, "*.stemproject"))
    {
        auto name = file.getFileNameWithoutExtension();
        if (name.contains (" - ")) name = name.fromFirstOccurrenceOf (" - ", false, false);
        result.push_back ({ name, file, file.getLastModificationTime().toMilliseconds() });
    }
    std::sort (result.begin(), result.end(), [] (const Project& a, const Project& b) { return a.modifiedAt > b.modifiedAt; });
    return result;
}

juce::Result MobileLibraryStore::saveProject (const juce::String& name,
                                             const juce::MemoryBlock& processorState,
                                             const juce::var& editState)
{
    if (processorState.getSize() == 0 || processorState.getSize() > 12 * 1024 * 1024)
        return juce::Result::fail ("This project could not be saved: its session state is empty or too large.");
    auto title = name.trim().substring (0, 100);
    if (title.isEmpty()) title = "Untitled session";
    auto directory = projectsDirectory();
    if (directory.createDirectory().failed()) return juce::Result::fail ("Could not create the Projects folder.");
    auto* doc = new juce::DynamicObject();
    doc->setProperty ("format", "stemdeck-mobile-project"); doc->setProperty ("version", 1);
    doc->setProperty ("name", title); doc->setProperty ("savedAt", juce::Time::currentTimeMillis());
    doc->setProperty ("processorState", processorState.toBase64Encoding()); doc->setProperty ("editState", editState);
    doc->setProperty ("libraryRoot", state->root.getFullPathName());
    juce::Array<juce::var> mediaPaths;
    for (const auto& entry : state->snapshot())
        if (entry.file.isAChildOf (state->root)) mediaPaths.add (entry.file.getRelativePathFrom (state->root));
    doc->setProperty ("mediaPaths", mediaPaths);
    const auto filename = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S") + " - " + juce::File::createLegalFileName (title);
    auto target = directory.getNonexistentChildFile (filename, ".stemproject");
    juce::TemporaryFile temporary (target);
    const auto json = juce::JSON::toString (juce::var (doc));
    if (json.getNumBytesAsUTF8() > 20 * 1024 * 1024)
        return juce::Result::fail ("This project is too large to save on this device.");
    if (! temporary.getFile().replaceWithText (json) || ! temporary.overwriteTargetFileWithTemporary())
        return juce::Result::fail ("The project could not be written. Check available storage.");
    notifyLater();
    return juce::Result::ok();
}

juce::Result MobileLibraryStore::restoreProject (const juce::File& file,
                                                juce::MemoryBlock& processorState,
                                                juce::var& editState,
                                                juce::StringPairArray* mediaRelocations) const
{
    if (! file.existsAsFile() || file.getSize() <= 0 || file.getSize() > 20 * 1024 * 1024)
        return juce::Result::fail ("This project is missing or too large to open.");
    const auto doc = juce::JSON::parse (file);
    if (doc.getProperty ("format", {}).toString() != "stemdeck-mobile-project"
        || (int) doc.getProperty ("version", 0) != 1)
        return juce::Result::fail ("This is not a supported Songboard project.");
    juce::MemoryBlock decoded;
    if (! decoded.fromBase64Encoding (doc.getProperty ("processorState", {}).toString())
        || decoded.getSize() == 0 || decoded.getSize() > 12 * 1024 * 1024)
        return juce::Result::fail ("The session data in this project could not be read.");
    auto restoredEdits = doc.getProperty ("editState", {});
    juce::StringPairArray replacements;
    const auto root = state->root;
    auto explicitMappings = doc.getProperty ("mediaRelocations", {});
    if (auto* rows = explicitMappings.getArray()) for (const auto& row : *rows)
    {
        const auto old = row.getProperty ("source", {}).toString(), relative = row.getProperty ("relative", {}).toString();
        if (juce::File::isAbsolutePath (old) && relative.isNotEmpty() && ! juce::File::isAbsolutePath (relative))
        {
            const auto target = root.getChildFile (relative);
            if (target.isAChildOf (root)) replacements.set (old, target.getFullPathName());
        }
    }
    const auto oldRootPath = doc.getProperty ("libraryRoot", {}).toString();
    const auto relocate = [&] (const juce::String& path)
    {
        if (replacements.containsKey (path)) return replacements.getValue (path, path);
        if (juce::File::isAbsolutePath (oldRootPath) && juce::File::isAbsolutePath (path))
        {
            const juce::File oldRoot (oldRootPath), original (path);
            if (original.isAChildOf (oldRoot))
            {
                const auto target = root.getChildFile (original.getRelativePathFrom (oldRoot)).getFullPathName();
                replacements.set (path, target); return target;
            }
        }
        return path;
    };
    auto media = doc.getProperty ("mediaPaths", {});
    if (juce::File::isAbsolutePath (oldRootPath)) if (const auto* paths = media.getArray())
        for (const auto& p : *paths) if (p.toString().isNotEmpty() && ! juce::File::isAbsolutePath (p.toString()))
            relocate (juce::File (oldRootPath).getChildFile (p.toString()).getFullPathName());
    stemdeck::mobile::transformMediaStrings (restoredEdits, relocate);
    // Gather engine references too, including recordings not yet indexed in Bounce.
    if (auto xml = juce::AudioProcessor::getXmlFromBinary (decoded.getData(), (int) decoded.getSize()))
        stemdeck::mobile::transformMediaXml (*xml, relocate);
    processorState = std::move (decoded); editState = std::move (restoredEdits);
    if (mediaRelocations != nullptr) *mediaRelocations = replacements;
    return juce::Result::ok();
}

struct MobileLibraryView::Impl final : private juce::ListBoxModel,
                                       private juce::ChangeListener,
                                       private juce::Timer
{
    struct Row final : public juce::Component
    {
        explicit Row (Impl& p) : parent (p), open ("Open track"), play ({}, Icon::play), more ({}, Icon::more)
        {
            addAndMakeVisible (open); addAndMakeVisible (play); addAndMakeVisible (more);
            more.quiet = true; more.setTitle ("Track actions"); more.onClick = [this] { parent.trackMenu (entry, &more, queueId); };
            play.circular = true;
            open.onClick = [this] { parent.select (entry); };
            play.onClick = [this] { parent.queuePlayingId = queueId; parent.processor.toggleLibraryPreview (entry.file); };
        }
        void update (MobileLibraryStore::Entry value, juce::String qid = {})
        {
            entry = std::move (value); queueId = std::move (qid); open.setTitle ("Open " + entry.title);
            play.setTitle ("Preview " + entry.title); more.setTitle ("Actions for " + entry.title);
            open.setDescription (kindName (entry.kind) + ". " + entry.artist + ". " + (entry.bpm > 0 ? juce::String (entry.bpm,1) + " beats per minute. " : juce::String()) + entry.key + (entry.favorite ? ". Favorite." : juce::String()));
            const auto state = parent.processor.getLibraryPreviewState();
            play.icon = state.file == entry.file && state.playing ? Icon::pause : Icon::play;
            play.repaint(); repaint();
        }
        void resized() override
        {
            more.setBounds (getWidth() - 44, 15, 44, 44);
            play.setBounds (getWidth() - 88, 15, 44, 44);
            open.setBounds (0, 0, getWidth() - 92, getHeight());
        }
        void paint (juce::Graphics& g) override
        {
            const auto a = getLocalBounds().toFloat();
            artwork (g, { 0, 9, 56, 56 }, entry.title, entry.kind);
            label (g, entry.title, { 68, 9, a.getWidth() - 160, 23 }, 15, text, true);
            label (g, entry.artist.isNotEmpty() ? entry.artist : kindName (entry.kind), { 68, 33, a.getWidth() - 160, 18 }, 12, muted);
            label (g, (entry.favorite ? "Favorite / " : "") + (entry.bpm > 0 ? juce::String (entry.bpm, 0) + " BPM / " : juce::String()) + (entry.key.isNotEmpty() ? entry.key : stemdeck::mobile::time (entry.durationSeconds)),
                   { 68, 51, a.getWidth() - 160, 16 }, 11, muted);
            g.setColour (line.withAlpha (.7f)); g.drawHorizontalLine (getHeight()-1, 0.f, a.getWidth());
        }
        Impl& parent; MobileLibraryStore::Entry entry;
        HitButton open; TouchButton play, more; juce::String queueId;
    };

    Impl (MobileLibraryView& parent, MainPluginProcessor& engine, MobileLibraryStore& library)
        : owner (parent), processor (engine), store (library), list ("Your music", this)
    {
        owner.setTitle ("Bounce library"); search.setTitle ("Search your music");
        import.setTitle ("Import audio from Files"); back.setTitle ("Back to your library");
        preview.setTitle ("Play or pause track preview"); miniPlay.setTitle ("Play or pause library preview");
        for (auto* c : std::initializer_list<juce::Component*> { &search, &import, &tracks, &stems, &takes, &sets,
                                                                &list, &back, &more, &preview, &seek, &deckA, &deckB, &record, &edit,
                                                                &miniPlay, &miniOpen, &status, &scopeButton, &sortButton, &metadataViewport, &saveDetails }) owner.addAndMakeVisible (c);
        search.setTextToShowWhenEmpty ("Search your music", muted); search.setFont (font (15));
        search.setIndents (14, 13); search.onTextChange = [this] { rebuild(); };
        search.onReturnKey = [this] { search.giveAwayKeyboardFocus(); };
        import.filled = true; import.onClick = [this] { chooseImport(); };
        list.setRowHeight (78); list.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
        list.setOutlineThickness (0); list.setMultipleSelectionEnabled (false);
        auto configureFilter = [this] (TouchButton& b, juce::String kind)
        {
            b.circular = true;
            b.onClick = [this, kind] { filter = kind; rebuild(); };
        };
        configureFilter (tracks, "track"); configureFilter (stems, "stem");
        configureFilter (takes, "take"); configureFilter (sets, "set");
        back.quiet = true; back.onClick = [this] { for (auto& field : fields) field.giveAwayKeyboardFocus(); metadataEditing = false; detailed = false; layout(); owner.repaint(); };
        more.quiet = true; more.setTitle ("More track actions");
        more.onClick = [this] { trackMenu (selected, &more); };
        scopeButton.onClick = [this] { scopeMenu(); }; sortButton.onClick = [this] { sortMenu(); };
        metadataViewport.setTitle ("Edit track details"); saveDetails.setTitle ("Save track details");
        metadataViewport.setViewedComponent (&metadataBody, false); metadataViewport.setScrollBarsShown (true, false);
        metadataViewport.getVerticalScrollBar().setColour (juce::ScrollBar::thumbColourId, mint.withAlpha (.45f));
        metadataViewport.getVerticalScrollBar().setColour (juce::ScrollBar::backgroundColourId, juce::Colours::transparentBlack);
        const juce::StringArray names { "Title", "Artist", "Album", "BPM (blank if unknown)", "Musical key" };
        for (size_t i = 0; i < fields.size(); ++i)
        {
            metadataBody.addAndMakeVisible (fields[i]); metadataBody.addAndMakeVisible (fieldLabels[i]);
            fields[i].setFont (font (15)); fields[i].setIndents (12, 12); fields[i].setTitle (names[(int) i]);
            fields[i].setInputRestrictions (i == 4 ? 24 : i == 3 ? 7 : 200, i == 3 ? "0123456789." : "");
            if (i == 3) fields[i].setKeyboardType (juce::TextInputTarget::decimalKeyboard);
            fields[i].onReturnKey = [this, i] { if (i + 1 < fields.size()) fields[i+1].grabKeyboardFocus(); else saveMetadata(); };
            fieldLabels[i].setText (names[(int) i], juce::dontSendNotification); fieldLabels[i].setFont (font (12)); fieldLabels[i].setColour (juce::Label::textColourId, muted);
        }
        saveDetails.filled = true; saveDetails.onClick = [this] { saveMetadata(); };
        preview.circular = true; preview.onClick = [this] { queuePlayingId.clear(); if (selected.file != juce::File()) processor.toggleLibraryPreview (selected.file); };
        seek.onSeek = [this] (float position)
        {
            const auto current = processor.getLibraryPreviewState();
            const double seconds = selected.durationSeconds * position;
            if (current.file == selected.file && ! current.loading && ! current.failed)
                processor.seekLibraryPreviewSeconds (seconds);
            else
            {
                pendingSeekFile = selected.file; pendingSeekSeconds = seconds;
                if (current.file != selected.file || current.failed) processor.toggleLibraryPreview (selected.file);
            }
        };
        deckA.onClick = [this] { load (loadTarget); };
        deckB.setCaption("Load another source");
        deckB.onClick = [this]
        {
            juce::PopupMenu menu;for(int slot=0;slot<4;++slot)menu.addItem(slot+1,"Source "+juce::String::charToString((juce::juce_wchar)('A'+slot)));
            auto safe=juce::Component::SafePointer<MobileLibraryView>(&owner);
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&deckB),[safe](int result){if(safe&&result>=1&&result<=4)safe->impl->load(result-1);});
        };
        record.onClick = [this] { processor.stopLibraryPreview(); if (owner.onRecordOver) owner.onRecordOver (selected.file); };
        edit.onClick = [this] { processor.stopLibraryPreview(); if (owner.onEditFile) owner.onEditFile (selected.file); };
        miniPlay.circular = true; miniPlay.onClick = [this] { const auto s = processor.getLibraryPreviewState(); if (s.file != juce::File()) processor.toggleLibraryPreview (s.file); };
        miniOpen.onClick = [this] { const auto s = processor.getLibraryPreviewState(); owner.showEntry (s.file); };
        status.setFont (font (12)); status.setColour (juce::Label::textColourId, muted);
        status.setJustificationType (juce::Justification::centredLeft);
        for (size_t i = 0; i < recent.size(); ++i)
        {
            recent[i] = std::make_unique<HitButton> ("Open recent track");
            owner.addAndMakeVisible (*recent[i]);
            recent[i]->onClick = [this, i] { if (i < visible.size()) select (visible[i]); };
        }
        status.setText (store.getLastError(), juce::dontSendNotification);
        store.addChangeListener (this); rebuild(); startTimerHz (8);
    }
    ~Impl() override { stopTimer(); store.removeChangeListener (this); jobs.removeAllJobs (true, -1); }

    void task (std::function<juce::Result()> action, juce::String success, std::function<void(bool)> completion = {})
    {
        jobs.addJob ([this, safe = juce::Component::SafePointer<MobileLibraryView> (&owner), action = std::move (action), success, completion]
        {
            const auto result = action();
            juce::MessageManager::callAsync ([safe, result, success, completion]
            {
                if (! safe) return;
                auto& p = *safe->impl; p.status.setText (result.wasOk() ? success : result.getErrorMessage(), juce::dontSendNotification);
                if (result.failed()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Bounce", result.getErrorMessage(), "OK", safe.getComponent());
                if (completion) completion (result.wasOk());
                p.rebuild();
            });
        });
    }
    void askCrateName (juce::String crateId = {}, juce::String initial = {})
    {
        namePrompt = std::make_unique<juce::AlertWindow> (crateId.isEmpty() ? "New crate" : "Rename crate", "Keep a collection of tracks for your next session.", juce::MessageBoxIconType::NoIcon);
        namePrompt->addTextEditor ("name", initial, "Name"); namePrompt->addButton ("Save", 1); namePrompt->addButton ("Cancel", 0);
        namePrompt->enterModalState (true, juce::ModalCallbackFunction::create ([safe = juce::Component::SafePointer<MobileLibraryView> (&owner), crateId] (int choice)
        {
            if (! safe || choice != 1) return; auto& p = *safe->impl;
            const auto title = p.namePrompt->getTextEditorContents ("name");
            p.task ([&store = p.store, crateId, title] { return crateId.isEmpty() ? store.createCollection (title) : store.renameCollection (crateId, title); }, "Crate saved.");
        }), false);
    }
    void scopeMenu()
    {
        juce::PopupMenu menu;
        menu.addItem (1, "All music", true, scope == "all"); menu.addItem (2, "Favorites", true, scope == "favorites");
        menu.addItem (3, "Play queue", true, scope == "queue"); menu.addSeparator();
        auto crates = store.getCollections(); int number = 100;
        for (const auto& c : crates) menu.addItem (number++, c.name + " (" + juce::String (c.entryIds.size()) + ")", true, scope == c.id);
        menu.addSeparator(); menu.addItem (4, "New crate...");
        if (scope != "all" && scope != "favorites" && scope != "queue") { menu.addItem (5, "Rename this crate..."); menu.addItem (6, "Delete this crate (keep music)"); }
        if (scope == "queue") menu.addItem (7, "Clear queue", ! store.getQueue().empty());
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&scopeButton), [safe = juce::Component::SafePointer<MobileLibraryView> (&owner), crates] (int result)
        {
            if (! safe || result == 0) return; auto& p = *safe->impl;
            if (result == 1) p.scope = "all"; else if (result == 2) p.scope = "favorites"; else if (result == 3) p.scope = "queue";
            else if (result >= 100 && result - 100 < (int) crates.size()) p.scope = crates[(size_t) result - 100].id;
            else if (result == 4) p.askCrateName();
            else if (result == 5) { for (const auto& c : crates) if (c.id == p.scope) p.askCrateName (c.id, c.name); }
            else if (result == 6) { const auto id = p.scope; p.scope = "all"; p.task ([&store = p.store, id] { return store.deleteCollection (id); }, "Crate deleted. Music kept."); }
            else if (result == 7) p.task ([&store = p.store] { return store.clearQueue(); }, "Queue cleared.");
            p.rebuild();
        });
    }
    void sortMenu()
    {
        juce::PopupMenu menu; const juce::StringArray names { "Recently added", "Title", "Artist", "Album", "BPM", "Key" };
        for (int i = 0; i < names.size(); ++i) menu.addItem (i + 1, names[i], true, i == (int) sort);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&sortButton), [safe = juce::Component::SafePointer<MobileLibraryView> (&owner)] (int result)
        { if (safe && result > 0) { safe->impl->sort = (MobileLibraryStore::Sort) (result - 1); safe->impl->rebuild(); } });
    }
    void shareAudio (const juce::File& file)
    {
        if (owner.onExportAudio) { owner.onExportAudio (file); return; }
        if (! file.existsAsFile()) { status.setText ("This audio file is missing.", juce::dontSendNotification); return; }
        share = juce::ContentSharer::shareFilesScoped ({ juce::URL (file) }, [safe = juce::Component::SafePointer<MobileLibraryView> (&owner)] (bool ok, const juce::String& error)
        { if (safe) safe->impl->status.setText (ok ? "Audio shared." : error, juce::dontSendNotification); }, &owner);
    }
    void trackMenu (MobileLibraryStore::Entry entry, juce::Component* anchor, juce::String queueId = {})
    {
        juce::PopupMenu menu; menu.addItem (1, entry.favorite ? "Remove favorite" : "Add to favorites");
        menu.addItem (2, "Add to play queue"); menu.addItem (3, "Edit track details..."); menu.addItem (4, "Share audio...");
        const auto crates = store.getCollections(); juce::PopupMenu crateMenu; int number = 100;
        for (const auto& c : crates) crateMenu.addItem (number++, c.name, true, c.entryIds.contains (entry.id));
        crateMenu.addSeparator(); crateMenu.addItem (5, "Create a crate..."); menu.addSubMenu ("Crates", crateMenu);
        if (queueId.isNotEmpty())
        {
            auto q = store.getQueue(); auto found = std::find_if (q.begin(), q.end(), [&] (const auto& item) { return item.id == queueId; });
            const auto index = (int) std::distance (q.begin(), found);
            menu.addSeparator(); menu.addItem (10, "Move to top", index > 0); menu.addItem (11, "Move up", index > 0);
            menu.addItem (12, "Move down", index + 1 < (int) q.size()); menu.addItem (13, "Remove from queue");
        }
        menu.addSeparator(); menu.addItem (9, "Remove from Bounce (keep audio)");
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (anchor), [safe = juce::Component::SafePointer<MobileLibraryView> (&owner), entry, crates, queueId] (int choice)
        {
            if (! safe || choice == 0) return; auto& p = *safe->impl;
            if (choice == 1) p.task ([&s = p.store, entry] { return s.setFavorite (entry.id, ! entry.favorite); }, entry.favorite ? "Favorite removed." : "Added to favorites.");
            else if (choice == 2) p.task ([&s = p.store, entry] { return s.enqueue (entry.id); }, "Added to queue.");
            else if (choice == 3) p.beginMetadata (entry);
            else if (choice == 4) p.shareAudio (entry.file);
            else if (choice == 5) p.askCrateName();
            else if (choice >= 100 && choice - 100 < (int) crates.size())
            {
                const auto crate = crates[(size_t) choice - 100];
                p.task ([&s = p.store, crate, entry] { return s.setCollectionMembership (crate.id, entry.id, ! crate.entryIds.contains (entry.id)); }, "Crate updated.");
            }
            else if (choice >= 10 && choice <= 13)
            {
                auto queue = p.store.getQueue(); auto it = std::find_if (queue.begin(), queue.end(), [&] (const auto& q) { return q.id == queueId; });
                const int index = (int) std::distance (queue.begin(), it);
                p.task ([&s = p.store, queueId, choice, index] { return choice == 13 ? s.removeQueueItem (queueId) : s.moveQueueItem (queueId, choice == 10 ? 0 : index + (choice == 11 ? -1 : 1)); }, "Queue updated.");
            }
            else if (choice == 9)
            {
                if (p.processor.getLibraryPreviewState().file == entry.file) p.processor.stopLibraryPreview();
                p.store.removeFile (entry.file, [safe] (juce::String error)
                { if (safe) { auto& v = *safe->impl; v.status.setText (error.isEmpty() ? "Removed from Bounce. Audio kept." : error, juce::dontSendNotification); v.detailed = false; v.rebuild(); } });
            }
        });
    }
    void beginMetadata (const MobileLibraryStore::Entry& entry)
    {
        selected = entry; metadataEditing = true; detailed = false;
        const juce::StringArray values { entry.title, entry.artist, entry.album, entry.bpm > 0 ? juce::String (entry.bpm, 2) : juce::String(), entry.key };
        for (size_t i = 0; i < fields.size(); ++i) fields[i].setText (values[(int) i], false);
        layout(); owner.repaint();
    }
    void saveMetadata()
    {
        const auto bpmText = fields[3].getText().trim();
        if (bpmText.isNotEmpty() && (! bpmText.containsOnly ("0123456789.") || bpmText.length() - bpmText.removeCharacters (".").length() > 1))
        { status.setText ("Enter a numeric BPM from 0 to 400.", juce::dontSendNotification); return; }
        MobileLibraryStore::Metadata metadata { fields[0].getText(), fields[1].getText(), fields[2].getText(), fields[4].getText(), bpmText.getDoubleValue() };
        if (metadata.title.trim().isEmpty() || metadata.bpm > 400) { status.setText ("Enter a title and BPM from 0 to 400.", juce::dontSendNotification); return; }
        const auto id = selected.id;
        task ([&s = store, id, metadata] { return s.updateMetadata (id, metadata); }, "Track details saved.",
            [safe = juce::Component::SafePointer<MobileLibraryView> (&owner)] (bool ok)
            { if (safe && ok) { auto& p = *safe->impl; for (auto& field : p.fields) field.giveAwayKeyboardFocus(); p.metadataEditing = false; p.detailed = true; p.layout(); safe->repaint(); } });
    }

    void chooseImport()
    {
        chooser = std::make_unique<juce::FileChooser> ("Add music to Bounce", juce::File(),
                                                       "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.m4a;*.aac;*.ogg", true);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe = juce::Component::SafePointer<MobileLibraryView> (&owner)] (const juce::FileChooser& picker)
            {
                if (! safe) return;
                auto url = picker.getURLResult(); if (url.isEmpty()) return;
                auto& p = *safe->impl; p.import.setEnabled (false);
                p.status.setText ("Adding to your library...", juce::dontSendNotification);
                const auto importKind = p.filter == "stem" ? juce::String ("stem") : juce::String ("track");
                p.store.importAudio (std::move (url), [safe, importKind] (juce::File file, juce::String error)
                {
                    if (! safe) return;
                    auto& v = *safe->impl; v.import.setEnabled (true);
                    v.status.setText (error.isEmpty() ? "Added " + file.getFileNameWithoutExtension() : error,
                                      juce::dontSendNotification);
                    if (error.isNotEmpty()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                        "Could not add audio", error, "OK", safe.getComponent());
                    v.filter = importKind; v.rebuild();
                }, importKind);
            });
    }
    void load (int deck)
    {
        processor.stopLibraryPreview();
        if (owner.onLoadDeck) owner.onLoadDeck (selected.file, deck);
        else processor.loadDeckFileAsync (deck, selected.file, false);
    }
    void select (const MobileLibraryStore::Entry& entry)
    {
        selected = entry; metadataEditing = false; detailed = true; layout(); owner.repaint();
    }
    void rebuild()
    {
        visible.clear(); visibleQueueIds.clear();
        MobileLibraryStore::Query query; query.text = search.getText(); query.kind = filter; query.sort = sort;
        query.favoritesOnly = scope == "favorites";
        if (scope != "all" && scope != "favorites" && scope != "queue") query.collectionId = scope;
        if (scope == "queue")
        {
            query.kind.clear(); auto all = store.queryEntries (query);
            for (const auto& item : store.getQueue()) for (const auto& entry : all) if (entry.id == item.entryId)
            { visible.push_back (entry); visibleQueueIds.push_back (item.id); break; }
        }
        else visible = store.queryEntries (query);
        scopeLabel = scope == "all" ? "All music" : scope == "favorites" ? "Favorites" : scope == "queue" ? "Play queue" : "Crate";
        for (const auto& c : store.getCollections()) if (c.id == scope) scopeLabel = c.name;
        scopeButton.setCaption (scopeLabel); sortButton.setEnabled (scope != "queue");
        for (auto* button : { &tracks, &stems, &takes, &sets }) button->setEnabled (scope != "queue");
        for (const auto& entry : store.getEntries()) if (entry.id == selected.id) { selected = entry; break; }
        tracks.setToggleState (filter == "track", juce::dontSendNotification);
        stems.setToggleState (filter == "stem", juce::dontSendNotification);
        takes.setToggleState (filter == "take", juce::dontSendNotification);
        sets.setToggleState (filter == "set", juce::dontSendNotification);
        list.updateContent(); layout(); owner.repaint();
    }
    int getNumRows() override { return (int) visible.size(); }
    void paintListBoxItem (int, juce::Graphics&, int, int, bool) override {}
    juce::Component* refreshComponentForRow (int row, bool, juce::Component* existing) override
    {
        auto* component = dynamic_cast<Row*> (existing);
        if (! juce::isPositiveAndBelow (row, (int) visible.size())) { delete component; return nullptr; }
        if (! component) component = new Row (*this);
        component->update (visible[(size_t) row], scope == "queue" ? visibleQueueIds[(size_t) row] : juce::String()); return component;
    }
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override
    {
        if (juce::isPositiveAndBelow (row, (int) visible.size())) select (visible[(size_t) row]);
    }
    void returnKeyPressed (int row) override
    {
        if (juce::isPositiveAndBelow (row, (int) visible.size())) select (visible[(size_t) row]);
    }
    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        const auto error = store.getLastError();
        if (error.isNotEmpty()) { status.setText (error, juce::dontSendNotification); status.setTooltip (error); }
        rebuild();
    }
    int unobscuredHeight() const
    {
        if (owner.getHeight() < 120) return owner.getHeight();
       #if JUCE_IOS
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (owner.getScreenBounds()))
            if (display->keyboardInsets.getBottom() > 0)
                return juce::jlimit (120, owner.getHeight(), display->totalArea.getBottom() - display->keyboardInsets.getBottom() - owner.getScreenY());
       #endif
        return owner.getHeight();
    }
    void timerCallback() override
    {
        const int visibleHeight = unobscuredHeight();
        const bool keyboardChanged = visibleHeight != lastVisibleHeight;
        if (keyboardChanged) { lastVisibleHeight = visibleHeight; layout(); owner.repaint(); }
        if (metadataEditing)
        {
            int focus = -1; for (size_t i = 0; i < fields.size(); ++i) if (fields[i].hasKeyboardFocus (true)) focus = (int)i;
            if (focus >= 0 && (focus != lastFieldFocus || keyboardChanged))
            {
                const auto& field = fields[(size_t)focus]; const int top = metadataViewport.getViewPositionY();
                if (field.getBottom()+8 > top+metadataViewport.getViewHeight()) metadataViewport.setViewPosition (0, field.getBottom()+8-metadataViewport.getViewHeight());
                else if (field.getY()-25 < top) metadataViewport.setViewPosition (0, juce::jmax (0,field.getY()-25));
            }
            lastFieldFocus = focus;
        }
        const auto s = processor.getLibraryPreviewState();
        if (pendingSeekFile != juce::File() && s.file == pendingSeekFile && ! s.loading)
        {
            if (! s.failed) processor.seekLibraryPreviewSeconds (pendingSeekSeconds);
            pendingSeekFile = juce::File();
        }
        if (wasPlaying && ! s.playing && ! s.loading && ! s.failed && s.durationSeconds > 0
            && s.positionSeconds >= s.durationSeconds - .15 && queuePlayingId.isNotEmpty())
        {
            const auto queue = store.getQueue(); const auto entries = store.getEntries();
            for (size_t i = 0; i + 1 < queue.size(); ++i) if (queue[i].id == queuePlayingId)
            { for (const auto& e : entries) if (e.id == queue[i+1].entryId) { queuePlayingId = queue[i+1].id; processor.toggleLibraryPreview (e.file); break; } break; }
        }
        preview.icon = s.file == selected.file && s.playing ? Icon::pause : Icon::play;
        miniPlay.icon = s.playing ? Icon::pause : Icon::play;
        const bool now = s.file != juce::File();
        if (now != showMini) { showMini = now; layout(); }
        if (s.failed && ! previewFailed) status.setText ("This audio could not be previewed.", juce::dontSendNotification);
        previewFailed = s.failed;
        preview.repaint(); miniPlay.repaint();
        if ((s.playing || s.loading || wasPlaying) && ! metadataEditing)
        {
            if (detailed) owner.repaint (seek.getBounds());
            else if (miniPlay.isVisible()) owner.repaint (miniBounds.toNearestInt());
        }
        if (s.playing != wasPlaying || s.file != previousPreviewFile) list.updateContent();
        previousPreviewFile = s.file;
        wasPlaying = s.playing;
    }
    void layout()
    {
        auto a = owner.getLocalBounds().reduced (20, 0);
        const int w = a.getWidth(), h = unobscuredHeight();
        metadataViewport.setVisible (metadataEditing); saveDetails.setVisible (metadataEditing);
        if (metadataEditing)
        {
            for (auto* c : std::initializer_list<juce::Component*> { &search, &tracks, &stems, &takes, &sets, &list, &import, &more, &preview, &seek, &deckA, &deckB, &record, &edit, &miniPlay, &miniOpen, &scopeButton, &sortButton }) c->setVisible (false);
            for (auto& b : recent) b->setVisible (false);
            back.setVisible (true); back.setBounds (14, 6, 44, 44); saveDetails.setBounds (owner.getWidth()-106, 6, 86, 44);
            metadataViewport.setBounds (20, 68, w, juce::jmax (44, h-106));
            const int step = owner.getHeight() < 550 ? 72 : 80;
            metadataBody.setSize (w-10, step*5+10);
            for (size_t i=0; i<fields.size(); ++i) { fieldLabels[i].setBounds (0, (int)i*step, w-16, 24); fields[i].setBounds (0, (int)i*step+25, w-16, 46); }
            status.setBounds (20, h-32, w, 28); return;
        }
        scopeButton.setVisible (! detailed); sortButton.setVisible (! detailed);
        for (auto* c : std::initializer_list<juce::Component*> { &search, &tracks, &stems, &takes, &sets, &list }) c->setVisible (! detailed);
        import.setVisible (! detailed); back.setVisible (detailed); more.setVisible (detailed);
        for (auto* c : std::initializer_list<juce::Component*> { &preview, &seek, &deckA, &deckB, &record, &edit }) c->setVisible (detailed);
        miniPlay.setVisible (! detailed && showMini); miniOpen.setVisible (! detailed && showMini);
        for (auto& b : recent) b->setVisible (! detailed && ! visible.empty() && h >= 690);
        status.setBounds (20, h - 30, w, 26);
        if (detailed)
        {
            back.setBounds (14, 6, 44, 44);
            more.setBounds (owner.getWidth() - 58, 6, 44, 44);
            const int art = juce::jlimit (32, 196, h - 460);
            artBounds = { (owner.getWidth() - art) / 2.f, 12.f, (float) art, (float) art };
            const bool compact = h < 470;
            const int playY = compact ? 105 : art + 112;
            preview.setBounds (20, playY, 48, 48);
            seek.setBounds (82, playY, owner.getWidth() - 106, 56);
            const int actionY = compact ? 170 : playY + 100;
            const int gap = compact ? 4 : 5;
            const int rowH = juce::jlimit (44, 54, (h - actionY - 60) / 4);
            record.setBounds (20, actionY, w, rowH); deckA.setBounds (20, actionY + rowH + gap, w, rowH);
            deckB.setBounds (20, actionY + (rowH + gap) * 2, w, rowH); edit.setBounds (20, actionY + (rowH + gap) * 3, w, rowH);
        }
        else
        {
            if (h < owner.getHeight() && search.hasKeyboardFocus (true))
            {
                import.setVisible (false); scopeButton.setVisible (false); sortButton.setVisible (false);
                for (auto* b : { &tracks, &stems, &takes, &sets }) b->setVisible (false);
                for (auto& b : recent) b->setVisible (false);
                miniPlay.setVisible (false); miniOpen.setVisible (false); status.setBounds (0,0,0,0);
                search.setBounds (20,8,w,46); listTop=92; list.setBounds (20,listTop,w,juce::jmax (44,h-listTop-8)); return;
            }
            import.setBounds (owner.getWidth() - 66, 8, 46, 46);
            search.setBounds (20, 83, w, 46);
            const int chip = (w - 18) / 4;
            tracks.setBounds (20, 140, chip, 44); stems.setBounds (26 + chip, 140, chip, 44);
            takes.setBounds (32 + chip * 2, 140, chip, 44); sets.setBounds (38 + chip * 3, 140, chip, 44);
            const bool recentVisible = ! visible.empty() && h >= 690;
            scopeButton.setBounds (20, 189, w-80, 44); sortButton.setBounds (owner.getWidth()-94, 189, 74, 44);
            recentY = 272; const int cw = (w - 20) / 3;
            for (size_t i = 0; i < recent.size(); ++i)
            {
                recent[i]->setVisible (recentVisible && i < visible.size());
                recent[i]->setBounds (20 + (cw + 10) * (int) i, recentY, cw, cw + 36);
            }
            const int listY = recentVisible ? recentY + cw + 76 : 272;
            listTop = listY;
            const int bottom = showMini ? 104 : 32;
            list.setBounds (20, listY, w, juce::jmax (44, h - listY - bottom));
            miniBounds = { 10.f, (float) h - 101.f, (float) owner.getWidth() - 20.f, 68.f };
            miniPlay.setBounds (owner.getWidth() - 66, h - 89, 44, 44);
            miniOpen.setBounds (16, h - 101, owner.getWidth() - 90, 68);
        }
    }
    void paint (juce::Graphics& g)
    {
        const float w = (float) owner.getWidth(); g.fillAll (bg);
        const auto state = processor.getLibraryPreviewState();
        if (metadataEditing) { label (g, "Track details", { 66, 6, w-178, 44 }, 18, text, true); return; }
        if (detailed)
        {
            artwork (g, artBounds, selected.title, selected.kind);
            const auto bottom = artBounds.getBottom();
            const bool compact = owner.getHeight() < 470;
            label (g, selected.title, { 20, bottom + (compact ? 8.f : 12.f), w - 40, compact ? 30.f : 36.f }, compact ? 22 : 26, text, true, juce::Justification::centred);
            label (g, (selected.artist.isNotEmpty() ? selected.artist : kindName (selected.kind)) + " / " + stemdeck::mobile::time (selected.durationSeconds),
                   { 20, bottom + (compact ? 38.f : 48.f), w - 40, 23 }, 13, muted, false, juce::Justification::centred);
            if (! compact) label (g, (selected.bpm > 0 ? juce::String(selected.bpm, 0) + " BPM  " : juce::String()) + selected.key + (selected.favorite ? "  /  Favorite" : "  /  On device"), { 20, bottom+73, w-40, 20 }, 11, mint, false, juce::Justification::centred);
            const float y = (float) preview.getY();
            const float progress = state.file == selected.file && selected.durationSeconds > 0 ? (float) (state.positionSeconds / selected.durationSeconds) : 0;
            drawWaveform (g, { 82, y+4, w-106, 32 }, selected.waveform, progress);
            label (g, state.file == selected.file && state.loading ? "Loading preview..." : "Tap waveform to seek",
                   { 82, y+35, w-106, 20 }, 11, muted);
            if (! compact) label (g, "Create with this track", { 20, (float) record.getY()-31, w-40, 25 }, 18, text, true);
        }
        else
        {
            const bool searchKeyboard = search.hasKeyboardFocus (true) && unobscuredHeight() < owner.getHeight();
            if (! searchKeyboard)
            {
                label (g, "Bounce", { 20, 4, w-100, 47 }, 36, text, true);
                label (g, "Your music, ready to create.", { 20, 51, w-40, 25 }, 16, muted);
            }
            if (! visible.empty() && recent[0]->isVisible())
            {
                label (g, "Recently added", { 20, 240, w-40, 26 }, 18, text, true);
                for (size_t i = 0; i < recent.size() && i < visible.size(); ++i)
                {
                    const auto r = recent[i]->getBounds().toFloat();
                    artwork (g, r.withHeight (r.getWidth()), visible[i].title, visible[i].kind);
                    label (g, visible[i].title, { r.getX(), r.getY()+r.getWidth()+5, r.getWidth(), 18 }, 12, text, true);
                    label (g, kindName (visible[i].kind), { r.getX(), r.getY()+r.getWidth()+22, r.getWidth(), 16 }, 10, muted);
                }
            }
            const juce::String heading = scope == "queue" ? "Up next" : scope == "favorites" ? "Favorite music" : scope != "all" ? scopeLabel : filter == "track" ? "Your tracks" : filter == "stem" ? "Your stems" : filter == "take" ? "Your takes" : "Recorded sets";
            label (g, heading, { 20, (float) listTop-32, w-40, 27 }, 18, text, true);
            if (visible.empty())
            {
                auto area = list.getBounds().toFloat();
                drawIcon (g, filter == "take" ? Icon::mic : Icon::music, area.withSizeKeepingCentre (24,24).translated (0,-40), mint);
                label (g, scope == "queue" ? "Build your next listening session" : scope == "favorites" ? "Keep your favorites close" : scope != "all" ? "Make this crate your own" : filter == "take" ? "Your recordings will appear here" : filter == "set" ? "Your recorded mixes live here" : "Bring your music into Bounce",
                       area.withHeight (24).withY (area.getCentreY()-12), 16, text, true, juce::Justification::centred);
                label (g, scope != "all" ? "Use a track's More menu to add it here" : filter == "track" || filter == "stem" ? "Tap + to add audio from Files" : "Make something in Studio to get started",
                       area.withHeight (22).withY (area.getCentreY()+18), 12, muted, false, juce::Justification::centred);
            }
            if (miniPlay.isVisible())
            {
                card (g, miniBounds, 14);
                auto title = state.file.getFileNameWithoutExtension();
                artwork (g, { 20, miniBounds.getY()+10, 48,48 }, title, "track");
                label (g, title, { 80, miniBounds.getY()+10, w-157, 22 }, 14, text, true);
                label (g, state.loading ? "Loading preview..." : stemdeck::mobile::time (state.positionSeconds) + " / " + stemdeck::mobile::time (state.durationSeconds),
                       { 80, miniBounds.getY()+34, w-157, 20 }, 11, muted);
            }
        }
    }
    MobileLibraryView& owner; MainPluginProcessor& processor; MobileLibraryStore& store;
    juce::ThreadPool jobs { 1 };
    RoundedTextEditor search;
    TouchButton scopeButton { "All music", Icon::folder }, sortButton { "Sort" }, saveDetails { "Save" };
    juce::Viewport metadataViewport; juce::Component metadataBody;
    std::array<RoundedTextEditor,5> fields; std::array<juce::Label,5> fieldLabels;
    std::unique_ptr<juce::AlertWindow> namePrompt;
    juce::ScopedMessageBox share;
    bool metadataEditing = false;
    int lastVisibleHeight = -1, lastFieldFocus = -1;
    juce::String scope { "all" }, scopeLabel { "All music" }, queuePlayingId;
    MobileLibraryStore::Sort sort = MobileLibraryStore::Sort::recent;
    std::vector<juce::String> visibleQueueIds;
    juce::File previousPreviewFile;
    TouchButton import { {}, Icon::plus }, tracks { "Tracks" }, stems { "Stems" }, takes { "Takes" }, sets { "Sets" };
    juce::ListBox list;
    TouchButton back { {}, Icon::back }, more { {}, Icon::more }, preview { {}, Icon::play }, deckA { "Load Deck A", Icon::layers }, deckB { "Load Deck B", Icon::layers };
    int loadTarget=0;
    TouchButton record { "Record vocals", Icon::mic }, edit { "Open in editor", Icon::scissors }, miniPlay { {}, Icon::play };
    HitButton miniOpen { "Open previewing track" };
    SeekSurface seek;
    juce::Label status;
    std::array<std::unique_ptr<HitButton>, 3> recent;
    std::unique_ptr<juce::FileChooser> chooser;
    std::vector<MobileLibraryStore::Entry> visible;
    MobileLibraryStore::Entry selected;
    juce::String filter { "track" };
    bool detailed = false, showMini = false, previewFailed = false, wasPlaying = false;
    juce::File pendingSeekFile;
    double pendingSeekSeconds = 0;
    int recentY = 222, listTop = 224;
    juce::Rectangle<float> artBounds, miniBounds;
};

MobileLibraryView::MobileLibraryView (MainPluginProcessor& p, MobileLibraryStore& s)
    : impl (std::make_unique<Impl> (*this, p, s)) {}
MobileLibraryView::~MobileLibraryView() = default;
void MobileLibraryView::resized() { impl->layout(); }
void MobileLibraryView::paint (juce::Graphics& g) { impl->paint (g); }
void MobileLibraryView::refresh() { impl->store.refreshRecordings(); impl->rebuild(); }
void MobileLibraryView::importAudio() { impl->chooseImport(); }
void MobileLibraryView::showEntry (const juce::File& f)
{
    for (const auto& entry : impl->store.getEntries()) if (entry.file == f) { impl->select (entry); return; }
}
void MobileLibraryView::editMetadata (const juce::File& file)
{
    for (const auto& entry : impl->store.getEntries()) if (entry.file == file) { impl->beginMetadata (entry); return; }
}
void MobileLibraryView::showLibrary() { impl->metadataEditing = false; impl->detailed = false; impl->layout(); repaint(); }
void MobileLibraryView::setLoadTarget(int slot)
{
    impl->loadTarget=juce::jlimit(0,3,slot);
    impl->deckA.setCaption("Load source "+juce::String::charToString((juce::juce_wchar)('A'+impl->loadTarget)));
}

struct MobileProjectsView::Impl final : private juce::ListBoxModel, private juce::ChangeListener
{
    struct Row final : juce::Component
    {
        explicit Row (Impl& p) : parent (p), open ("Open project"), more ({}, Icon::share)
        {
            addAndMakeVisible (open); addAndMakeVisible (more); more.quiet = true; more.setTitle ("Export project with audio");
            open.onClick = [this] { if (parent.owner.onOpenRequested) parent.owner.onOpenRequested (project.file); };
            more.onClick = [this] { parent.exportProject (project.file); };
        }
        void resized() override { open.setBounds (0,0,getWidth()-48,getHeight()); more.setBounds (getWidth()-48,16,44,44); }
        void paint (juce::Graphics& g) override
        {
            card (g, getLocalBounds().toFloat().reduced (0,4), 14);
            drawIcon (g, Icon::folder, { 16,22,24,24 }, mint);
            label (g, project.name, { 54,12,(float)getWidth()-106,25 }, 16, text, true);
            label (g, juce::Time (project.modifiedAt).formatted ("%b %d, %Y  /  %H:%M"),
                   {54,39,(float)getWidth()-106,20}, 12, muted);

        }
        Impl& parent; MobileLibraryStore::Project project; HitButton open; TouchButton more;
    };
    Impl (MobileProjectsView& o, MobileLibraryStore& s) : owner (o), store (s), list ("Saved projects", this)
    {
        name.setTitle ("Session name");
        for (auto* c : std::initializer_list<juce::Component*> { &name, &save, &list, &status, &import }) owner.addAndMakeVisible (c);
        name.setTextToShowWhenEmpty ("Name this session", muted); name.setIndents (13,13); name.setFont (font (15));
        save.filled = true; save.onClick = [this] { if (owner.onSaveRequested) owner.onSaveRequested (name.getText()); };
        name.onReturnKey = [this] { save.triggerClick(); };
        import.setTitle ("Import portable project"); import.onClick = [this] { importProject(); };
        list.setRowHeight (76); list.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack); list.setOutlineThickness (0);
        status.setFont (font (12)); status.setColour (juce::Label::textColourId, muted);
        store.addChangeListener (this); refresh();
    }
    ~Impl() override { store.removeChangeListener (this); jobs.removeAllJobs (true, -1); }
    void exportProject (const juce::File& file)
    {
        status.setText ("Packaging project and audio...", juce::dontSendNotification);
        jobs.addJob ([this, safe = juce::Component::SafePointer<MobileProjectsView> (&owner), file]
        {
            juce::File archive; const auto result = store.exportPortableProject (file, archive);
            juce::MessageManager::callAsync ([safe, result, archive]
            {
                if (! safe) return; auto& p = *safe->impl;
                p.status.setText (result.wasOk() ? "Project is ready to share." : result.getErrorMessage(), juce::dontSendNotification);
                if (result.failed()) { juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Could not export project", result.getErrorMessage(), "OK", safe.getComponent()); return; }
                p.share = juce::ContentSharer::shareFilesScoped ({ juce::URL (archive) }, [safe] (bool ok, const juce::String& error)
                { if (safe) safe->impl->status.setText (ok ? "Project shared with its audio." : error, juce::dontSendNotification); }, safe.getComponent());
            });
        });
    }
    void importProject()
    {
        chooser = std::make_unique<juce::FileChooser> ("Import a Songboard project", juce::File(), "*.stemdeck", true);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe = juce::Component::SafePointer<MobileProjectsView> (&owner)] (const juce::FileChooser& picker)
            {
                if (! safe) return; const auto url = picker.getURLResult(); if (url.isEmpty()) return;
                auto& p = *safe->impl; p.import.setEnabled (false); p.status.setText ("Importing project and audio...", juce::dontSendNotification);
                p.jobs.addJob ([&p, safe, url]
                {
                    juce::File file; const auto result = p.store.importPortableProject (url, file);
                    juce::MessageManager::callAsync ([safe, result, file]
                    {
                        if (! safe) return; auto& v = *safe->impl; v.import.setEnabled (true); v.refresh();
                        v.status.setText (result.wasOk() ? "Project imported. Tap it to open." : result.getErrorMessage(), juce::dontSendNotification);
                        if (result.failed()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Could not import project", result.getErrorMessage(), "OK", safe.getComponent());
                    });
                });
            });
    }
    void refresh() { projects = store.listProjects(); list.updateContent(); owner.repaint(); }
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refresh(); }
    int getNumRows() override { return (int) projects.size(); }
    void paintListBoxItem (int, juce::Graphics&, int, int, bool) override {}
    juce::Component* refreshComponentForRow (int n, bool, juce::Component* old) override
    {
        auto* row = dynamic_cast<Row*> (old);
        if (! juce::isPositiveAndBelow (n, (int) projects.size())) { delete row; return nullptr; }
        if (! row) row = new Row (*this);
        row->project = projects[(size_t)n]; row->open.setTitle ("Open " + row->project.name); row->more.setTitle ("Share " + row->project.name + " with audio"); row->repaint(); return row;
    }
    void returnKeyPressed (int n) override
    { if (juce::isPositiveAndBelow (n, (int) projects.size()) && owner.onOpenRequested) owner.onOpenRequested (projects[(size_t)n].file); }
    MobileProjectsView& owner; MobileLibraryStore& store;
    juce::ThreadPool jobs { 1 };
    std::unique_ptr<juce::FileChooser> chooser; juce::ScopedMessageBox share;
    RoundedTextEditor name; TouchButton save { "Save session", Icon::plus }, import { {}, Icon::folder };
    juce::ListBox list; juce::Label status;
    std::vector<MobileLibraryStore::Project> projects;
};
MobileProjectsView::MobileProjectsView (MobileLibraryStore& s) : impl (std::make_unique<Impl> (*this, s)) {}
MobileProjectsView::~MobileProjectsView() = default;
void MobileProjectsView::refresh() { impl->refresh(); }
void MobileProjectsView::setStatus (const juce::String& value) { impl->status.setText (value, juce::dontSendNotification); }
void MobileProjectsView::resized()
{
    const int w = getWidth()-40;
    impl->import.setBounds (getWidth()-66,8,46,46);
    impl->name.setBounds (20,89,w,48); impl->save.setBounds (20,148,w,48);
    impl->list.setBounds (20,242,w,juce::jmax (44,getHeight()-284));
    impl->status.setBounds (20,getHeight()-35,w,28);
}
void MobileProjectsView::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    label (g,"Projects",{20,4,(float)getWidth()-100,47},36,text,true);
    label (g,"Your sessions, with every sound.",{20,51,(float)getWidth()-40,25},14,muted);
    label (g,"Saved sessions",{20,209,(float)getWidth()-40,27},18,text,true);
    if (impl->projects.empty())
        label (g,"Your saved sessions will appear here",impl->list.getBounds().toFloat(),14,muted,false,juce::Justification::centred);
}
