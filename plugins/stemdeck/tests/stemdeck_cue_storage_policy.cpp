#include "RekordboxIO.h"
#include <iostream>

int main (int argc, char** argv)
{
    // Compile-time overload resolution preserves the original production APIs;
    // these pointers are never called, so no default user path is inspected.
    [[maybe_unused]] void (*legacySave) (const RekordboxIO::CueMap&) = &RekordboxIO::saveCueStore;
    [[maybe_unused]] RekordboxIO::CueMap (*legacyLoad)() = &RekordboxIO::loadCueStore;
    // Caller supplies a fresh approved workspace directory; fixtures are kept.
    // Never invoke the no-argument production path in this regression.
    if (argc != 2)
        return 2;
    const juce::File base (juce::String::fromUTF8 (argv[1]));
    if (! base.isDirectory())
        return 2;
    const auto root = base.getChildFile ("cue-root");
    const auto outside = base.getChildFile ("cue-outside");
    const auto alias = base.getChildFile ("cue-root-alias");
    if (root.exists() || outside.exists() || alias.exists() || alias.isSymbolicLink())
        return 2;
    if (root.createDirectory().failed() || outside.createDirectory().failed())
        return 2;

    int failures = 0;
    auto check = [&] (bool condition, const char* name)
    {
        std::cout << (condition ? "PASS " : "FAIL ") << name << '\n';
        failures += ! condition;
    };
    const auto policy = ComponentStoragePolicy::restrictedFixture (root);
    const auto store = root.getChildFile ("nested/rekordbox-cues.json");
    const auto key = root.getChildFile ("metadata-only.wav").getFullPathName();
    RekordboxIO::CueMap cues { { key, { { 0, 1.25 }, { 7, 31.5 } } } };
    check (RekordboxIO::saveCueStore (cues, policy, store), "explicit fixture save");
    const auto originalBytes = store.loadFileAsString();
    const auto loaded = RekordboxIO::loadCueStore (policy, store);
    const auto it = loaded.find (key);
    check (loaded.size() == 1 && it != loaded.end() && it->second.size() == 2
           && it->second[0].num == 0 && it->second[0].seconds == 1.25
           && it->second[1].num == 7 && it->second[1].seconds == 31.5, "cue round trip preserves metadata");
    check (! root.getChildFile ("metadata-only.wav").exists(), "cue keys do not create media");

    const auto missing = root.getChildFile ("absent/store.json");
    check (RekordboxIO::loadCueStore (policy, missing).empty()
           && ! missing.getParentDirectory().exists(), "missing load creates no directories");
    check (! RekordboxIO::saveCueStore (cues, policy, juce::File()), "empty save path rejected");
    check (RekordboxIO::loadCueStore (policy, juce::File()).empty(), "empty load path rejected");
    check (! RekordboxIO::saveCueStore (cues, policy, root), "fixture root cannot be the cue file");

    const auto externalStore = outside.getChildFile ("cues.json");
    if (! RekordboxIO::saveCueStore (cues, ComponentStoragePolicy::production(), externalStore))
        return 2;
    const auto externalBefore = externalStore.loadFileAsString();
    check (! RekordboxIO::saveCueStore ({}, policy, externalStore)
           && externalStore.loadFileAsString() == externalBefore, "outside save rejected without overwrite");
    check (RekordboxIO::loadCueStore (policy, externalStore).empty(), "outside load rejected");
    const auto escape = root.getChildFile ("../cue-outside/new/store.json");
    check (! RekordboxIO::saveCueStore (cues, policy, escape)
           && ! outside.getChildFile ("new").exists(), "parent traversal rejected before create");

    const auto link = root.getChildFile ("linked-store.json");
    if (! externalStore.createSymbolicLink (link, false))
        return 2;
    check (! RekordboxIO::saveCueStore ({}, policy, link)
           && externalStore.loadFileAsString() == externalBefore, "symlink file save rejected");
    check (RekordboxIO::loadCueStore (policy, link).empty(), "symlink file load rejected");
    const auto directoryLink = root.getChildFile ("linked-directory");
    if (! outside.createSymbolicLink (directoryLink, false))
        return 2;
    check (! RekordboxIO::saveCueStore ({}, policy, directoryLink.getChildFile ("new.json"))
           && ! outside.getChildFile ("new.json").exists(), "symlink parent save rejected");
    check (RekordboxIO::loadCueStore (policy, directoryLink.getChildFile ("cues.json")).empty(), "symlink parent load rejected");

    const auto invalid = ComponentStoragePolicy::restrictedFixture ({});
    check (! RekordboxIO::saveCueStore ({}, invalid, store)
           && RekordboxIO::loadCueStore (invalid, store).empty(), "invalid root rejects save and load");
    if (! root.createSymbolicLink (alias, false))
        return 2;
    const auto aliased = ComponentStoragePolicy::restrictedFixture (alias);
    check (! RekordboxIO::saveCueStore ({}, aliased, alias.getChildFile ("new.json"))
           && RekordboxIO::loadCueStore (aliased, alias.getChildFile ("nested/rekordbox-cues.json")).empty()
           && ! root.getChildFile ("new.json").exists(), "aliased root rejects without fallback");
    check (store.loadFileAsString() == originalBytes, "accepted original fixture remains intact");
    return failures == 0 ? 0 : 1;
}
