#include "MobileLibrary.h"
#include <cmath>
#include <iostream>

namespace
{
int failures = 0;
// Admission budget for tiny fixtures, independent of host recording capacity. Real writes
// and ZIP byte/flush checks still use the filesystem and can fail normally.
juce::int64 fixtureSpace(const juce::File&) { return 4LL * 1024 * 1024 * 1024; }
struct ChangeProbe final : juce::ChangeListener
{
    bool changed = false;
    void changeListenerCallback (juce::ChangeBroadcaster*) override { changed = true; }
};
void expect (bool condition, const char* description)
{
    std::cout << (condition ? "PASS " : "FAIL ") << description << '\n';
    if (! condition) ++failures;
}

bool waitUntil (const std::function<bool()>& predicate)
{
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 10000;
    while (! predicate() && juce::Time::getMillisecondCounterHiRes() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
    return predicate();
}

bool writeFixture (const juce::File& file)
{
    file.getParentDirectory().createDirectory();
    juce::AudioBuffer<float> audio (2, 44100);
    for (int i = 0; i < audio.getNumSamples(); ++i)
        for (int c = 0; c < audio.getNumChannels(); ++c)
            audio.setSample (c, i, .25f * std::sin ((float) i * .0627f));
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    juce::WavAudioFormat wav;
    auto options = juce::AudioFormatWriterOptions().withSampleRate (44100).withNumChannels (2).withBitsPerSample (16);
    auto writer = wav.createWriterFor (stream, options);
    return writer && writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    const auto sandbox = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("stemdeck-library-contract-" + juce::Uuid().toString());
    const auto root = sandbox.getChildFile ("Library");
    const auto source = sandbox.getChildFile ("picker-source.wav");
    expect (writeFixture (source), "create readable source fixture");
    {
        MobileLibraryStore lowSpace (sandbox.getChildFile("LowSpace"),
            [] (const juce::File&) -> juce::int64 { return 512LL * 1024 * 1024 - 1; });
        bool completed = false;juce::String error;juce::File rejected;
        lowSpace.importAudio(juce::URL(source),[&](juce::File file,juce::String failure)
        {rejected=file;error=failure;completed=true;});
        expect(waitUntil([&]{return completed;}),"low-storage admission completes asynchronously");
        expect(rejected==juce::File()&&error.containsIgnoreCase("free")&&lowSpace.getEntries().empty(),
               "injected low storage rejects audio import without publishing a library entry");
        expect(source.existsAsFile()&&lowSpace.mediaDirectory().findChildFiles(juce::File::findFiles,true,"*.wav").isEmpty(),
               "low-storage rejection preserves the selected source and creates no audio copy");
    }
    juce::File imported;
    {
        MobileLibraryStore store (root, fixtureSpace);
        bool completed = false;
        juce::String error;
        store.importAudio (juce::URL (source), [&] (juce::File file, juce::String failure)
        { imported = file; error = failure; completed = true; }, "stem");
        expect (waitUntil ([&] { return completed; }), "import completes asynchronously");
        expect (error.isEmpty(), "valid local audio imports successfully");
        expect (source.existsAsFile() && imported != source && imported.isAChildOf (store.mediaDirectory()),
                "picker source survives and import owns a durable local copy");
        expect (source.getSize() == imported.getSize(), "durable copy preserves encoded audio bytes");
        const auto entries = store.getEntries();
        expect (entries.size() == 1 && entries.front().kind == "stem", "imported stem is discoverable in its real category");
        if (! entries.empty())
        {
            expect (std::abs (entries.front().durationSeconds - 1.0) < .001, "duration comes from decoded audio");
            expect (entries.front().waveform[0] > .2f, "waveform reflects actual audio amplitude");
        }
        const auto invalid = sandbox.getChildFile ("not-audio.wav"); invalid.replaceWithText ("This is not encoded audio.");
        completed = false;
        store.importAudio (juce::URL (invalid), [&] (juce::File file, juce::String failure)
        { expect (file == juce::File() && failure.isNotEmpty(), "invalid audio reports a failed import"); completed = true; });
        expect (waitUntil ([&] { return completed; }), "invalid import completes");
        expect (invalid.existsAsFile() && store.getEntries().size() == 1,
                "invalid import preserves its source and never enters the catalog");

        const juce::MemoryBlock bytes ("session-state", 13);
        auto* edit = new juce::DynamicObject(); edit->setProperty ("title", "Evening idea");
        edit->setProperty ("source", imported.getFullPathName());
        expect (store.saveProject ("Evening idea", bytes, juce::var (edit)).wasOk(), "project saves atomically");
        expect (store.saveProject ("Empty", {}, {}).failed(), "empty processor state is rejected");
        const auto projects = store.listProjects();
        expect (projects.size() == 1 && projects.front().name == "Evening idea", "saved project appears in Projects");
        if (! projects.empty())
        {
            juce::MemoryBlock restored; juce::var edits;
            expect (store.restoreProject (projects.front().file, restored, edits).wasOk(), "saved project reopens");
            expect (restored == bytes && edits.getProperty ("title", {}).toString() == "Evening idea",
                    "project restores exact engine state and edit metadata");
            const auto corrupt = sandbox.getChildFile ("bad.stemproject"); corrupt.replaceWithText ("{\"format\":\"unexpected\"}");
            expect (store.restoreProject (corrupt, restored, edits).failed() && restored == bytes,
                    "invalid project cannot overwrite a caller's current state");
        }
    }
    {
        MobileLibraryStore reopened (root, fixtureSpace);
        const auto entries = reopened.getEntries();
        expect (entries.size() == 1 && entries.front().file == imported && entries.front().kind == "stem",
                "library survives a fresh store instance");
    }
    const auto movedRoot = sandbox.getChildFile ("RelocatedLibrary");
    expect (root.moveFileTo (movedRoot), "move simulated app container");
    {
        MobileLibraryStore relocated (movedRoot, fixtureSpace);
        const auto entries = relocated.getEntries();
        expect (entries.size() == 1 && entries.front().file.existsAsFile()
                && entries.front().file.isAChildOf (movedRoot),
                "owned library paths remain valid when app container moves");
        const auto projects = relocated.listProjects();
        if (! projects.empty() && ! entries.empty())
        {
            juce::MemoryBlock restored; juce::var edit; juce::StringPairArray relocations;
            expect (relocated.restoreProject (projects.front().file, restored, edit, &relocations).wasOk()
                    && edit.getProperty ("source", {}).toString() == entries.front().file.getFullPathName(),
                    "project edit clips follow a moved app container");
            expect (relocations.getValue (imported.getFullPathName(), {}) == entries.front().file.getFullPathName(),
                    "project exposes exact replacements for engine state paths");
        }
    }
    {
        const auto fullRoot = sandbox.getChildFile ("FullLibrary"); fullRoot.createDirectory();
        auto* doc = new juce::DynamicObject(); doc->setProperty ("version", 1);
        juce::Array<juce::var> rows;
        for (int i = 0; i < 5000; ++i)
        {
            auto* row = new juce::DynamicObject(); row->setProperty ("id", juce::String (i));
            row->setProperty ("path", "Audio/track-" + juce::String (i) + ".wav");
            row->setProperty ("owned", true); row->setProperty ("kind", "track"); rows.add (juce::var (row));
        }
        doc->setProperty ("entries", rows);
        const auto catalog = fullRoot.getChildFile ("library.json");
        const auto original = juce::JSON::toString (juce::var (doc), true); catalog.replaceWithText (original);
        MobileLibraryStore full (fullRoot, fixtureSpace);
        expect (full.getEntries().size() == 5000, "capacity boundary loads every existing entry");
        bool completed = false;
        full.importAudio (juce::URL (source), [&] (juce::File file, juce::String error)
        { expect (file == juce::File() && error.containsIgnoreCase ("full"), "full library rejects imports with actionable status"); completed = true; });
        expect (waitUntil ([&] { return completed; }), "capacity rejection completes without copying audio");
        expect (catalog.loadFileAsString() == original && source.existsAsFile(), "capacity rejection preserves existing catalog and source");
        ChangeProbe probe; full.addChangeListener (&probe); full.addFile (source);
        expect (waitUntil ([&] { return probe.changed; }) && full.getEntries().size() == 5000,
                "registering an existing recording also respects capacity");
        full.removeChangeListener (&probe);
        completed = false;
        full.removeFile (full.getEntries().front().file, [&] (juce::String error)
        { expect (error.isEmpty(), "removing an entry frees catalog capacity"); completed = true; });
        expect (waitUntil ([&] { return completed; }), "catalog removal completes");
        completed = false;
        full.importAudio (juce::URL (source), [&] (juce::File file, juce::String error)
        { expect (file.existsAsFile() && error.isEmpty(), "import succeeds after freeing an entry"); completed = true; });
        expect (waitUntil ([&] { return completed; }), "replacement import completes");
        expect (catalog.getSize() <= 8 * 1024 * 1024 && full.getEntries().size() == 5000,
                "serialized catalog respects the same read-size and entry bounds");
        MobileLibraryStore reopened (fullRoot, fixtureSpace);
        expect (reopened.getEntries().size() == 5000, "full persisted catalog reopens without dropping entries");
    }
    {
        const auto damagedRoot = sandbox.getChildFile ("OversizeLibrary"); damagedRoot.createDirectory();
        const auto catalog = damagedRoot.getChildFile ("library.json");
        const auto original = juce::String::repeatedString ("x", 8 * 1024 * 1024 + 1); catalog.replaceWithText (original);
        MobileLibraryStore protectedStore (damagedRoot, fixtureSpace);
        ChangeProbe probe; protectedStore.addChangeListener (&probe); protectedStore.addFile (source);
        expect (waitUntil ([&] { return probe.changed; }) && protectedStore.getLastError().isNotEmpty(),
                "oversized existing catalog enters explicit recovery state");
        protectedStore.removeChangeListener (&probe);
        expect (catalog.loadFileAsString() == original && protectedStore.getEntries().empty(),
                "recovery state never overwrites an oversized existing catalog");
    }
    {
        const auto recordingRoot = sandbox.getChildFile ("RecordingLibrary");
        juce::File take;
        {
            MobileLibraryStore store (recordingRoot, fixtureSpace);
            take = store.recordingsDirectory().getChildFile ("Voice session-mic.wav"); writeFixture (take);
            ChangeProbe probe; store.addChangeListener (&probe); store.addFile (take, "take");
            expect (waitUntil ([&] { return probe.changed; }), "recording enters Bounce"); store.removeChangeListener (&probe);
            bool completed = false;
            store.removeFile (take, [&] (juce::String error)
            { expect (error.isEmpty(), "recording can be removed from Bounce"); completed = true; });
            expect (waitUntil ([&] { return completed; }) && take.existsAsFile() && store.getEntries().empty(),
                    "removal keeps the recorded audio file intact");
        }
        MobileLibraryStore reopened (recordingRoot, fixtureSpace);
        ChangeProbe probe; reopened.addChangeListener (&probe); reopened.refreshRecordings();
        expect (waitUntil ([&] { return probe.changed; }) && reopened.getEntries().empty() && take.existsAsFile(),
                "recording exclusions survive restart and recovery scanning");
        reopened.removeChangeListener (&probe);
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil (30);
    sandbox.deleteRecursively();
    std::cout << failures << " failure(s)\n";
    return failures == 0 ? 0 : 1;
}
