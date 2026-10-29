#include "MobileLibrary.h"
#include "MainPluginProcessor.h"
#include "MobileDesignTokens.h"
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
    explicit State (juce::File folder) : root (std::move (folder)) {}
    juce::File root;
    mutable std::mutex entriesMutex, saveMutex;
    std::vector<Entry> entries;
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
                *found = std::move (entry);
            }
            if (encode (candidate, hidden).getNumBytesAsUTF8() > (size_t) maxCatalogBytes) return capacityMessage;
            entries = std::move (candidate); hiddenRecordings = std::move (hidden);
        }
        return {};
    }

    juce::String encode (const std::vector<Entry>& values, const juce::StringArray& hidden) const
    {
        juce::Array<juce::var> rows;
        for (const auto& e : values)
        {
            auto* row = new juce::DynamicObject();
            row->setProperty ("id", e.id); row->setProperty ("title", e.title);
            row->setProperty ("kind", e.kind);
            row->setProperty ("path", pathKey (e.file));
            row->setProperty ("owned", e.file.isAChildOf (root));
            row->setProperty ("duration", e.durationSeconds); row->setProperty ("addedAt", e.addedAt);
            juce::Array<juce::var> peaks; for (float v : e.waveform) peaks.add (v);
            row->setProperty ("waveform", peaks); rows.add (juce::var (row));
        }
        auto* doc = new juce::DynamicObject(); doc->setProperty ("version", 1); doc->setProperty ("entries", rows);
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
            json = encode (entries, hiddenRecordings);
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
        if (! write (encode (candidate, hidden))) return "Could not update Bounce. Check available storage and try again.";
        entries = std::move (candidate); hiddenRecordings = std::move (hidden); lastError.clear();
        return {};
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
        if ((int) doc.getProperty ("version", 0) != 1 || ! doc.getProperty ("entries", {}).isArray())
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
        if (entries.size() >= maxLibraryEntries) lastError = capacityMessage;
    }
};

MobileLibraryStore::MobileLibraryStore (juce::File root)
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
    state = std::make_shared<State> (std::move (root));
    state->load();
}
MobileLibraryStore::~MobileLibraryStore() { alive->store (false); }
juce::File MobileLibraryStore::mediaDirectory() const { return state->root.getChildFile ("Audio"); }
juce::File MobileLibraryStore::recordingsDirectory() const { return state->root.getChildFile ("Recordings"); }
juce::File MobileLibraryStore::projectsDirectory() const { return state->root.getChildFile ("Projects"); }
std::vector<MobileLibraryStore::Entry> MobileLibraryStore::getEntries() const { return state->snapshot(); }
juce::String MobileLibraryStore::getLastError() const { return state->error(); }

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
        else if (directory.getBytesFreeOnVolume() < maxEncodedBytes + reserveBytes)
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
        return juce::Result::fail ("This is not a supported StemDeck project.");
    juce::MemoryBlock decoded;
    if (! decoded.fromBase64Encoding (doc.getProperty ("processorState", {}).toString())
        || decoded.getSize() == 0 || decoded.getSize() > 12 * 1024 * 1024)
        return juce::Result::fail ("The session data in this project could not be read.");
    auto restoredEdits = doc.getProperty ("editState", {});
    juce::StringPairArray replacements;
    const auto oldRootPath = doc.getProperty ("libraryRoot", {}).toString();
    if (juce::File::isAbsolutePath (oldRootPath) && oldRootPath != state->root.getFullPathName())
    {
        const juce::File oldRoot (oldRootPath);
        auto media = doc.getProperty ("mediaPaths", {});
        if (const auto* paths = media.getArray())
            for (const auto& pathValue : *paths)
            {
                const auto relative = pathValue.toString();
                if (relative.isEmpty() || juce::File::isAbsolutePath (relative)) continue;
                const auto relocated = state->root.getChildFile (relative);
                if (relocated.isAChildOf (state->root))
                    replacements.set (oldRoot.getChildFile (relative).getFullPathName(), relocated.getFullPathName());
            }
        // Edit clips may have been saved before their waveform indexing finished.
        // Remap owned path strings recursively, leaving external media untouched.
        auto remapEdits = [&] (auto&& self, juce::var& value) -> void
        {
            if (value.isString())
            {
                const auto path = value.toString();
                if (juce::File::isAbsolutePath (path))
                {
                    const juce::File original (path);
                    if (original.isAChildOf (oldRoot))
                    {
                        const auto relocated = state->root.getChildFile (original.getRelativePathFrom (oldRoot));
                        replacements.set (path, relocated.getFullPathName()); value = relocated.getFullPathName();
                    }
                }
            }
            else if (auto* array = value.getArray()) for (auto& child : *array) self (self, child);
            else if (auto* object = value.getDynamicObject())
            {
                auto& properties = object->getProperties();
                for (int i = 0; i < properties.size(); ++i)
                {
                    auto child = properties.getValueAt (i); self (self, child);
                    properties.set (properties.getName (i), child);
                }
            }
        };
        remapEdits (remapEdits, restoredEdits);
    }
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
        explicit Row (Impl& p) : parent (p), open ("Open track"), play ({}, Icon::play)
        {
            addAndMakeVisible (open); addAndMakeVisible (play);
            play.circular = true;
            open.onClick = [this] { parent.select (entry); };
            play.onClick = [this] { parent.processor.toggleLibraryPreview (entry.file); };
        }
        void update (MobileLibraryStore::Entry value)
        {
            entry = std::move (value); open.setTitle ("Open " + entry.title);
            play.setTitle ("Preview " + entry.title);
            const auto state = parent.processor.getLibraryPreviewState();
            play.icon = state.file == entry.file && state.playing ? Icon::pause : Icon::play;
            play.repaint(); repaint();
        }
        void resized() override
        {
            play.setBounds (getWidth() - 48, 15, 44, 44);
            open.setBounds (0, 0, getWidth() - 54, getHeight());
        }
        void paint (juce::Graphics& g) override
        {
            const auto a = getLocalBounds().toFloat();
            artwork (g, { 0, 9, 56, 56 }, entry.title, entry.kind);
            label (g, entry.title, { 68, 9, a.getWidth() - 126, 23 }, 15, text, true);
            label (g, kindName (entry.kind), { 68, 33, a.getWidth() - 126, 18 }, 12, muted);
            label (g, stemdeck::mobile::time (entry.durationSeconds) + "  /  On device",
                   { 68, 51, a.getWidth() - 126, 16 }, 11, muted);
            g.setColour (line.withAlpha (.7f)); g.drawHorizontalLine (getHeight()-1, 0.f, a.getWidth());
        }
        Impl& parent; MobileLibraryStore::Entry entry;
        HitButton open; TouchButton play;
    };

    Impl (MobileLibraryView& parent, MainPluginProcessor& engine, MobileLibraryStore& library)
        : owner (parent), processor (engine), store (library), list ("Your music", this)
    {
        owner.setTitle ("Bounce library"); search.setTitle ("Search your music");
        import.setTitle ("Import audio from Files"); back.setTitle ("Back to your library");
        preview.setTitle ("Play or pause track preview"); miniPlay.setTitle ("Play or pause library preview");
        for (auto* c : std::initializer_list<juce::Component*> { &search, &import, &tracks, &stems, &takes, &sets,
                                                                &list, &back, &more, &preview, &seek, &deckA, &deckB, &record, &edit,
                                                                &miniPlay, &miniOpen, &status }) owner.addAndMakeVisible (c);
        search.setTextToShowWhenEmpty ("Search your music", muted); search.setFont (font (15));
        search.setIndents (14, 13); search.onTextChange = [this] { rebuild(); };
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
        back.quiet = true; back.onClick = [this] { detailed = false; layout(); owner.repaint(); };
        more.quiet = true; more.setTitle ("More track actions");
        more.onClick = [this]
        {
            juce::PopupMenu menu; menu.addItem (1, "Remove from Bounce (keep audio file)");
            const auto file = selected.file;
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&more),
                [safe = juce::Component::SafePointer<MobileLibraryView> (&owner), file] (int result)
                {
                    if (result != 1 || ! safe) return;
                    auto& p = *safe->impl;
                    if (p.processor.getLibraryPreviewState().file == file) p.processor.stopLibraryPreview();
                    p.store.removeFile (file, [safe] (juce::String error)
                    {
                        if (! safe) return;
                        auto& p = *safe->impl;
                        p.status.setText (error.isEmpty() ? "Removed from Bounce. Audio file kept." : error, juce::dontSendNotification);
                        if (error.isEmpty()) { p.detailed = false; p.rebuild(); }
                    });
                });
        };
        preview.circular = true; preview.onClick = [this] { if (selected.file != juce::File()) processor.toggleLibraryPreview (selected.file); };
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
        deckA.onClick = [this] { load (0); }; deckB.onClick = [this] { load (1); };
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
    ~Impl() override { stopTimer(); store.removeChangeListener (this); }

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
        selected = entry; detailed = true; layout(); owner.repaint();
    }
    void rebuild()
    {
        const auto term = search.getText().trim(); visible.clear();
        for (const auto& entry : store.getEntries())
            if (entry.kind == filter && (term.isEmpty() || entry.title.containsIgnoreCase (term))) visible.push_back (entry);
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
        component->update (visible[(size_t) row]); return component;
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
    void timerCallback() override
    {
        const auto s = processor.getLibraryPreviewState();
        if (pendingSeekFile != juce::File() && s.file == pendingSeekFile && ! s.loading)
        {
            if (! s.failed) processor.seekLibraryPreviewSeconds (pendingSeekSeconds);
            pendingSeekFile = juce::File();
        }
        preview.icon = s.file == selected.file && s.playing ? Icon::pause : Icon::play;
        miniPlay.icon = s.playing ? Icon::pause : Icon::play;
        const bool now = s.file != juce::File();
        if (now != showMini) { showMini = now; layout(); }
        if (s.failed && ! previewFailed) status.setText ("This audio could not be previewed.", juce::dontSendNotification);
        previewFailed = s.failed;
        preview.repaint(); miniPlay.repaint();
        if (s.playing || s.loading || wasPlaying) { owner.repaint(); list.updateContent(); }
        wasPlaying = s.playing;
    }
    void layout()
    {
        auto a = owner.getLocalBounds().reduced (20, 0);
        const int w = a.getWidth(), h = owner.getHeight();
        for (auto* c : std::initializer_list<juce::Component*> { &search, &tracks, &stems, &takes, &sets, &list }) c->setVisible (! detailed);
        import.setVisible (! detailed); back.setVisible (detailed); more.setVisible (detailed);
        for (auto* c : std::initializer_list<juce::Component*> { &preview, &seek, &deckA, &deckB, &record, &edit }) c->setVisible (detailed);
        miniPlay.setVisible (! detailed && showMini); miniOpen.setVisible (! detailed && showMini);
        for (auto& b : recent) b->setVisible (! detailed && ! visible.empty() && h >= 580);
        status.setBounds (20, h - 30, w, 26);
        if (detailed)
        {
            back.setBounds (14, 6, 44, 44);
            more.setBounds (owner.getWidth() - 58, 6, 44, 44);
            const int art = juce::jlimit (32, 196, h - 460);
            artBounds = { (owner.getWidth() - art) / 2.f, 12.f, (float) art, (float) art };
            const int playY = art + 112;
            preview.setBounds (20, playY, 48, 48);
            seek.setBounds (82, playY, owner.getWidth() - 106, 56);
            const int actionY = playY + 100;
            const int rowH = juce::jlimit (44, 54, (h - actionY - 60) / 4);
            record.setBounds (20, actionY, w, rowH); deckA.setBounds (20, actionY + rowH + 5, w, rowH);
            deckB.setBounds (20, actionY + (rowH + 5) * 2, w, rowH); edit.setBounds (20, actionY + (rowH + 5) * 3, w, rowH);
        }
        else
        {
            import.setBounds (owner.getWidth() - 66, 8, 46, 46);
            search.setBounds (20, 83, w, 46);
            const int chip = (w - 18) / 4;
            tracks.setBounds (20, 140, chip, 44); stems.setBounds (26 + chip, 140, chip, 44);
            takes.setBounds (32 + chip * 2, 140, chip, 44); sets.setBounds (38 + chip * 3, 140, chip, 44);
            const bool recentVisible = ! visible.empty() && h >= 580;
            recentY = 222; const int cw = (w - 20) / 3;
            for (size_t i = 0; i < recent.size(); ++i)
            {
                recent[i]->setVisible (recentVisible && i < visible.size());
                recent[i]->setBounds (20 + (cw + 10) * (int) i, recentY, cw, cw + 36);
            }
            const int listY = recentVisible ? recentY + cw + 76 : 224;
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
        if (detailed)
        {
            artwork (g, artBounds, selected.title, selected.kind);
            const auto bottom = artBounds.getBottom();
            label (g, selected.title, { 20, bottom + 12, w - 40, 36 }, 26, text, true, juce::Justification::centred);
            label (g, kindName (selected.kind) + "  /  " + stemdeck::mobile::time (selected.durationSeconds),
                   { 20, bottom + 48, w - 40, 23 }, 13, muted, false, juce::Justification::centred);
            label (g, "On device", { w/2-50, bottom+73, 100, 20 }, 11, mint, false, juce::Justification::centred);
            const float y = (float) preview.getY();
            const float progress = state.file == selected.file && selected.durationSeconds > 0 ? (float) (state.positionSeconds / selected.durationSeconds) : 0;
            drawWaveform (g, { 82, y+4, w-106, 32 }, selected.waveform, progress);
            label (g, state.file == selected.file && state.loading ? "Loading preview..." : "Tap waveform to seek",
                   { 82, y+35, w-106, 20 }, 11, muted);
            label (g, "Create with this track", { 20, (float) record.getY()-31, w-40, 25 }, 18, text, true);
        }
        else
        {
            label (g, "Bounce", { 20, 4, w-100, 47 }, 36, text, true);
            label (g, "Your music, ready to create.", { 20, 51, w-40, 25 }, 16, muted);
            if (! visible.empty() && owner.getHeight() >= 580)
            {
                label (g, "Recently added", { 20, 192, w-40, 26 }, 18, text, true);
                for (size_t i = 0; i < recent.size() && i < visible.size(); ++i)
                {
                    const auto r = recent[i]->getBounds().toFloat();
                    artwork (g, r.withHeight (r.getWidth()), visible[i].title, visible[i].kind);
                    label (g, visible[i].title, { r.getX(), r.getY()+r.getWidth()+5, r.getWidth(), 18 }, 12, text, true);
                    label (g, kindName (visible[i].kind), { r.getX(), r.getY()+r.getWidth()+22, r.getWidth(), 16 }, 10, muted);
                }
            }
            const juce::String heading = filter == "track" ? "Your tracks" : filter == "stem" ? "Your stems" : filter == "take" ? "Your takes" : "Recorded sets";
            label (g, heading, { 20, (float) listTop-32, w-40, 27 }, 18, text, true);
            if (visible.empty())
            {
                auto area = list.getBounds().toFloat();
                drawIcon (g, filter == "take" ? Icon::mic : Icon::music, area.withSizeKeepingCentre (24,24).translated (0,-40), mint);
                label (g, filter == "take" ? "Your recordings will appear here" : filter == "set" ? "Your recorded mixes live here" : "Bring your music into Bounce",
                       area.withHeight (24).withY (area.getCentreY()-12), 16, text, true, juce::Justification::centred);
                label (g, filter == "track" || filter == "stem" ? "Tap + to add audio from Files" : "Make something in Studio to get started",
                       area.withHeight (22).withY (area.getCentreY()+18), 12, muted, false, juce::Justification::centred);
            }
            if (showMini)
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
    RoundedTextEditor search;
    TouchButton import { {}, Icon::plus }, tracks { "Tracks" }, stems { "Stems" }, takes { "Takes" }, sets { "Sets" };
    juce::ListBox list;
    TouchButton back { {}, Icon::back }, more { {}, Icon::more }, preview { {}, Icon::play }, deckA { "Load Deck A", Icon::layers }, deckB { "Load Deck B", Icon::layers };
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
void MobileLibraryView::showLibrary() { impl->detailed = false; impl->layout(); repaint(); }

struct MobileProjectsView::Impl final : private juce::ListBoxModel, private juce::ChangeListener
{
    struct Row final : juce::Component
    {
        explicit Row (Impl& p) : parent (p), open ("Open project")
        { addAndMakeVisible (open); open.onClick = [this] { if (parent.owner.onOpenRequested) parent.owner.onOpenRequested (project.file); }; }
        void resized() override { open.setBounds (getLocalBounds()); }
        void paint (juce::Graphics& g) override
        {
            card (g, getLocalBounds().toFloat().reduced (0,4), 14);
            drawIcon (g, Icon::folder, { 16,22,24,24 }, mint);
            label (g, project.name, { 54,12,(float)getWidth()-95,25 }, 16, text, true);
            label (g, juce::Time (project.modifiedAt).formatted ("%b %d, %Y  /  %H:%M"),
                   {54,39,(float)getWidth()-95,20}, 12, muted);
            drawIcon (g, Icon::chevronRight, {(float)getWidth()-34,22,24,24}, muted);
        }
        Impl& parent; MobileLibraryStore::Project project; HitButton open;
    };
    Impl (MobileProjectsView& o, MobileLibraryStore& s) : owner (o), store (s), list ("Saved projects", this)
    {
        name.setTitle ("Session name");
        for (auto* c : std::initializer_list<juce::Component*> { &name, &save, &list, &status }) owner.addAndMakeVisible (c);
        name.setTextToShowWhenEmpty ("Name this session", muted); name.setIndents (13,13); name.setFont (font (15));
        save.filled = true; save.onClick = [this] { if (owner.onSaveRequested) owner.onSaveRequested (name.getText()); };
        name.onReturnKey = [this] { save.triggerClick(); };
        list.setRowHeight (76); list.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack); list.setOutlineThickness (0);
        status.setFont (font (12)); status.setColour (juce::Label::textColourId, muted);
        store.addChangeListener (this); refresh();
    }
    ~Impl() override { store.removeChangeListener (this); }
    void refresh() { projects = store.listProjects(); list.updateContent(); owner.repaint(); }
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refresh(); }
    int getNumRows() override { return (int) projects.size(); }
    void paintListBoxItem (int, juce::Graphics&, int, int, bool) override {}
    juce::Component* refreshComponentForRow (int n, bool, juce::Component* old) override
    {
        auto* row = dynamic_cast<Row*> (old);
        if (! juce::isPositiveAndBelow (n, (int) projects.size())) { delete row; return nullptr; }
        if (! row) row = new Row (*this);
        row->project = projects[(size_t)n]; row->open.setTitle ("Open " + row->project.name); row->repaint(); return row;
    }
    void returnKeyPressed (int n) override
    { if (juce::isPositiveAndBelow (n, (int) projects.size()) && owner.onOpenRequested) owner.onOpenRequested (projects[(size_t)n].file); }
    MobileProjectsView& owner; MobileLibraryStore& store;
    RoundedTextEditor name; TouchButton save { "Save session", Icon::plus };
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
    impl->name.setBounds (20,89,w,48); impl->save.setBounds (20,148,w,48);
    impl->list.setBounds (20,242,w,juce::jmax (44,getHeight()-284));
    impl->status.setBounds (20,getHeight()-35,w,28);
}
void MobileProjectsView::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    label (g,"Projects",{20,4,(float)getWidth()-40,47},36,text,true);
    label (g,"Keep every idea. Pick up where you left off.",{20,51,(float)getWidth()-40,25},14,muted);
    label (g,"Saved sessions",{20,209,(float)getWidth()-40,27},18,text,true);
    if (impl->projects.empty())
        label (g,"Your saved sessions will appear here",impl->list.getBounds().toFloat(),14,muted,false,juce::Justification::centred);
}
