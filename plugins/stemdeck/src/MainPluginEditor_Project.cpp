// MainPluginEditor — project state save/restore, autosave and recovery, snapshots, media repair, bounce.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "MainPluginEditorInternal.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

juce::ValueTree MainPluginEditor::makeProjectState() const
{
    juce::ValueTree root ("STEMDECK_PROJECT");
    root.setProperty ("projectVersion", kProjectVersion, nullptr);
    root.setProperty ("autosavedUtc", juce::Time::currentTimeMillis(), nullptr);
    const bool activeTake = processorRef.isMasterRecording();
    root.setProperty ("activeTake", activeTake, nullptr);
    root.setProperty ("takeNumber", processorRef.getCurrentTakeNumber(), nullptr);
    if (activeTake)
    {
        root.setProperty ("recordedSamples",
                          (double) processorRef.getRecordedSamples(), nullptr);
        root.setProperty ("recordingSampleRate",
                          processorRef.getRecordingSampleRate(), nullptr);
        juce::ValueTree media ("ACTIVE_TAKE_MEDIA");
        media.setProperty (
            "master",
            processorRef.getMasterRecordingTarget().getFullPathName(), nullptr);
        media.setProperty (
            "mic",
            processorRef.getMicRecordingTarget().getFullPathName(), nullptr);
        for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
        {
            juce::ValueTree lane ("LANE");
            lane.setProperty ("slot", deck, nullptr);
            lane.setProperty (
                "source",
                processorRef.getLastDeckRecordingFile (deck)
                    .getFullPathName(), nullptr);
            lane.setProperty (
                "printed",
                processorRef.getLastDeckPrintedRecordingFile (deck)
                    .getFullPathName(), nullptr);
            media.appendChild (lane, nullptr);
        }
        root.appendChild (media, nullptr);
    }

    juce::MemoryBlock processorState;
    processorRef.getStateInformation (processorState);
    root.setProperty ("processorState", processorState.toBase64Encoding(), nullptr);
    root.appendChild (arrangementView.toState(), nullptr);
    juce::ValueTree takes ("TAKE_HISTORY");
    takes.setProperty ("selected", selectedPerformanceTake, nullptr);
    for (int i = 0; i < (int) performanceTakeHistory.size(); ++i)
    {
        auto take = performanceTakeHistory[(size_t) i].createCopy();
        take.setProperty ("takeIndex", i, nullptr);
        takes.appendChild (take, nullptr);
    }
    root.appendChild (takes, nullptr);
    root.appendChild (pianoRoll.toState(), nullptr);
    return root;
}

void MainPluginEditor::restoreProjectState (const juce::ValueTree& root,
                                            const juce::String& sourceLabel,
                                            const juce::File& projectFile)
{
    // A parseable XML document is not necessarily a StemDeck project. Reject
    // unrelated/corrupted roots before clearing any of the open session.
    if (! root.hasType ("STEMDECK_PROJECT"))
    {
        recordStatus.setText ("Invalid Songboard project - not loaded",
                              juce::dontSendNotification);
        return;
    }
    auto resolvedRoot = root.createCopy();
    const int fileVersion =
        (int) resolvedRoot.getProperty ("projectVersion", 1);
    if (fileVersion > kProjectVersion)
    {
        recordStatus.setText ("Project was saved by a newer Songboard (v"
                              + juce::String (fileVersion) + ") - not loaded",
                              juce::dontSendNotification);
        return;
    }

    // Portable package projects retain the original paths for diagnostics and map
    // them to files relative to Session.stemdeck at open time.
    juce::StringPairArray packagePaths;
    if (projectFile.existsAsFile())
    {
        const auto mediaMap =
            resolvedRoot.getChildWithName ("PACKAGE_MEDIA");
        for (int i = 0; i < mediaMap.getNumChildren(); ++i)
        {
            const auto entry = mediaMap.getChild (i);
            const auto original =
                entry.getProperty ("original").toString();
            const auto relative =
                entry.getProperty ("relative").toString();
            if (original.isNotEmpty() && relative.isNotEmpty())
                packagePaths.set (
                    original,
                    projectFile.getParentDirectory()
                        .getChildFile (relative).getFullPathName());
        }
    }

    auto rewriteProjectPaths = [&packagePaths] (
        auto&& self, juce::ValueTree node) -> void
    {
        for (int property = 0;
             property < node.getNumProperties(); ++property)
        {
            const auto name = node.getPropertyName (property);
            const auto current = node.getProperty (name).toString();
            if (packagePaths.containsKey (current))
                node.setProperty (
                    name, packagePaths.getValue (current, current), nullptr);
        }
        for (int child = 0; child < node.getNumChildren(); ++child)
            self (self, node.getChild (child));
    };
    rewriteProjectPaths (rewriteProjectPaths, resolvedRoot);

    const auto encoded =
        resolvedRoot.getProperty ("processorState").toString();
    if (encoded.isNotEmpty())
    {
        juce::MemoryBlock processorState;
        if (processorState.fromBase64Encoding (encoded) && processorState.getSize() > 0)
        {
            // Restoring the rack destroys/recreates plugin processors. Close native
            // editor windows first so none retain a reference to an old instance.
            closeAllPluginWindows();
            if (packagePaths.size() > 0)
                processorRef.remapStateMediaPaths (
                    processorState, packagePaths);
            processorRef.setStateInformation (processorState.getData(),
                                              (int) processorState.getSize());
        }
    }

    // Loading empties the arranger's stacks. The edits before this are still steps in
    // the app's history (undoing this one leads back to them), so keep their snapshots.
    replaceArrangement ([&]
    {
        arrangementView.fromState (
            resolvedRoot.getChildWithName ("ARRANGEMENT"));
    });
    performanceTakeHistory.clear();
    selectedPerformanceTake = -1;
    if (const auto takes = resolvedRoot.getChildWithName ("TAKE_HISTORY");
        takes.isValid())
    {
        for (int i = 0; i < takes.getNumChildren(); ++i)
            if (takes.getChild (i).hasType ("ARRANGEMENT"))
                performanceTakeHistory.push_back (takes.getChild (i).createCopy());
        if (! performanceTakeHistory.empty())
            selectedPerformanceTake = juce::jlimit (
                0, (int) performanceTakeHistory.size() - 1,
                (int) takes.getProperty ("selected", 0));
    }
    pianoRoll.fromState (
        resolvedRoot.getChildWithName ("PIANOROLL"));
    refreshChannelStrips();
    refreshChannelButtons();
    refreshFxScopes();
    resized();
    repaint();
    recordStatus.setText ("Recovered " + sourceLabel
                          + (encoded.isNotEmpty() ? "" : " (arrangement only - pre-v2 file)"),
                          juce::dontSendNotification);
}

juce::File MainPluginEditor::recoveryAutosaveFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Sattari Audio")
        .getChildFile ("StemDeck")
        .getChildFile ("Recovery")
        // The plug-in keeps its own: a DAW's project must not become the app's last set.
        .getChildFile (juce::JUCEApplicationBase::isStandaloneApp() ? "last-session.stemdeck" : "last-session-plugin.stemdeck");
}

juce::File MainPluginEditor::recoveryIntentFile()
{
    return recoveryAutosaveFile().getSiblingFile (recoveryAutosaveFile().getFileNameWithoutExtension() + "-intent.sdev");
}

juce::File MainPluginEditor::sessionSnapshotsDirectory()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Sattari Audio")
        .getChildFile ("StemDeck")
        .getChildFile ("Snapshots");
}

void MainPluginEditor::createSessionSnapshot()
{
    auto xml = makeProjectState().createXml();
    if (xml == nullptr)
    {
        recordStatus.setText ("Could not keep a version of the project",
                              juce::dontSendNotification);
        return;
    }

    const auto text = xml->toString();
    const auto stamp = juce::Time::getCurrentTime().formatted (
        "%Y-%m-%d_%H-%M-%S");
    const auto directory = sessionSnapshotsDirectory();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    autosavePool.addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [text, directory, stamp, safe]() -> juce::ThreadPoolJob::JobStatus
        {
            directory.createDirectory();
            auto file = directory.getChildFile ("Snapshot_" + stamp + ".stemdeck");
            for (int copy = 2; file.existsAsFile(); ++copy)
                file = directory.getChildFile (
                    "Snapshot_" + stamp + "_" + juce::String (copy) + ".stemdeck");
            const bool ok = file.replaceWithText (text, false, false, "\n");

            // Keep a useful, bounded history rather than silently growing forever.
            juce::Array<juce::File> snapshots;
            directory.findChildFiles (
                snapshots, juce::File::findFiles, false, "Snapshot_*.stemdeck");
            std::sort (snapshots.begin(), snapshots.end(),
                       [] (const juce::File& a, const juce::File& b)
                       {
                           return a.getLastModificationTime() > b.getLastModificationTime();
                       });
            for (int i = 20; i < snapshots.size(); ++i)
                snapshots.getReference (i).deleteFile();

            juce::MessageManager::callAsync ([safe, ok]
            {
                if (safe != nullptr)
                    safe->recordStatus.setText (
                        ok ? juce::String ("Kept a version. Earlier versions lists it") : juce::String ("Could not keep a version of the project"),
                        juce::dontSendNotification);
            });
            return juce::ThreadPoolJob::jobHasFinished;
        }));
}

void MainPluginEditor::restoreLatestSnapshot()
{
    juce::Array<juce::File> snapshots;
    sessionSnapshotsDirectory().findChildFiles (
        snapshots, juce::File::findFiles, false, "Snapshot_*.stemdeck");
    std::sort (snapshots.begin(), snapshots.end(),
               [] (const juce::File& a, const juce::File& b)
               {
                   return a.getLastModificationTime() > b.getLastModificationTime();
               });
    if (snapshots.isEmpty())
    {
        recordStatus.setText ("No versions kept yet", juce::dontSendNotification);
        return;
    }

    if (auto xml = juce::XmlDocument::parse (snapshots.getFirst()))
    {
        checkpointSessionUndo ("Go back to the last version");
        restoreProjectState (juce::ValueTree::fromXml (*xml),
                             snapshots.getFirst().getFileNameWithoutExtension());
    }
    else
        recordStatus.setText ("The last version could not be read",
                              juce::dontSendNotification);
}

void MainPluginEditor::repairMissingMedia()
{
    struct Target
    {
        enum class Kind { deck, stem, pad, arrangementClip } kind = Kind::deck;
        int index = 0, lane = 0;
        juce::String missingPath;
    };

    std::vector<Target> missingTargets;
    const auto& state = processorRef.parameters().state;
    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
    {
        const auto prefix = deckPrefix (deck);
        const auto full = state.getProperty (prefix + "File").toString();
        if (full.isNotEmpty() && ! juce::File (full).existsAsFile())
            missingTargets.push_back ({ Target::Kind::deck, deck, 0, full });
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto path = state.getProperty (
                prefix + "Stem" + DeckPlayer::stemLaneId (lane) + "File").toString();
            if (path.isNotEmpty() && ! juce::File (path).existsAsFile())
                missingTargets.push_back ({ Target::Kind::stem, deck, lane, path });
        }
    }
    for (int pad = 0; pad < PadBank::numPads; ++pad)
    {
        const auto path = state.getProperty ("pad" + juce::String (pad + 1) + "File").toString();
        if (path.isNotEmpty() && ! juce::File (path).existsAsFile())
            missingTargets.push_back ({ Target::Kind::pad, pad, 0, path });
    }
    const auto& arrangementClips = arrangementView.getClips();
    for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
        for (int clip = 0;
             clip < (int) arrangementClips[(size_t) lane].size(); ++clip)
        {
            const auto path = arrangementClips[(size_t) lane][(size_t) clip]
                                  .file.getFullPathName();
            if (path.isNotEmpty() && ! juce::File (path).existsAsFile())
                missingTargets.push_back (
                    { Target::Kind::arrangementClip, clip, lane, path });
        }

    if (missingTargets.empty())
    {
        recordStatus.setText ("All session media is linked", juce::dontSendNotification);
        return;
    }

    auto chooser = std::make_shared<juce::FileChooser> (
        "Choose a folder containing the missing audio",
        juce::File::getSpecialLocation (juce::File::userMusicDirectory));
    chooser->launchAsync (juce::FileBrowserComponent::openMode
                              | juce::FileBrowserComponent::canSelectDirectories,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this),
         chooser, targetsToSearch = std::move (missingTargets)] (const juce::FileChooser& fc) mutable
        {
            if (safe == nullptr) return;
            const auto root = fc.getResult();
            if (! root.isDirectory()) return;
            safe->recordStatus.setText (
                "Searching for " + juce::String ((int) targetsToSearch.size()) + " missing files...",
                juce::dontSendNotification);

            safe->uiWorkPool.addJob (
                std::function<juce::ThreadPoolJob::JobStatus()> (
                [safe, root, searchTargets = std::move (targetsToSearch)]() mutable
                -> juce::ThreadPoolJob::JobStatus
                {
                    struct Match { Target target; juce::File file; };
                    std::vector<Match> resolved;
                    for (const auto& target : searchTargets)
                    {
                        juce::Array<juce::File> found;
                        root.findChildFiles (found, juce::File::findFiles, true,
                                             juce::File (target.missingPath).getFileName());
                        if (! found.isEmpty())
                            resolved.push_back ({ target, found.getFirst() });
                    }

                    juce::MessageManager::callAsync (
                        [safe, resolvedMatches = std::move (resolved),
                         wanted = (int) searchTargets.size()]() mutable
                        {
                            if (safe == nullptr) return;
                            if (! resolvedMatches.empty())
                                safe->checkpointSessionUndo ("Relink missing media");
                            for (const auto& match : resolvedMatches)
                            {
                                switch (match.target.kind)
                                {
                                    case Target::Kind::deck:
                                        safe->processorRef.loadDeckFileAsync (
                                            match.target.index, match.file);
                                        break;
                                    case Target::Kind::stem:
                                        safe->processorRef.loadDeckStemFileAsync (
                                            match.target.index, match.target.lane, match.file);
                                        break;
                                    case Target::Kind::pad:
                                        safe->processorRef.loadPadFileAsync (
                                            match.target.index, match.file);
                                        break;
                                    case Target::Kind::arrangementClip:
                                        safe->arrangementView.relinkClip (
                                            match.target.lane,
                                            match.target.index,
                                            match.file);
                                        break;
                                }
                            }
                            safe->recordStatus.setText (
                                "Relinked " + juce::String ((int) resolvedMatches.size()) + " of "
                                    + juce::String (wanted) + " missing files",
                                juce::dontSendNotification);
                        });
                    return juce::ThreadPoolJob::jobHasFinished;
                }));
        });
}

void MainPluginEditor::scheduleRecoveryAutosave()
{
    // A test's editor has no wrapper: it must never write the user's own last session.
    if (! recoveryDecisionMade || processorRef.wrapperType == juce::AudioProcessor::wrapperType_Undefined
        || autosaveInFlight->exchange (true))
        return;

    auto xml = makeProjectState().createXml();
    if (xml == nullptr)
    {
        autosaveInFlight->store (false);
        return;
    }

    const auto text = xml->toString();
    const auto file = recoveryAutosaveFile();
    const auto intentFile = recoveryIntentFile();
    const bool hasActiveTake = processorRef.isIntentCaptureActive();
    auto intentEvents = hasActiveTake ? processorRef.getIntentCaptureSnapshot()
                                      : std::vector<stemdeck::events::Event> {};
    stemdeck::events::Header intentHeader;
    intentHeader.sampleRate = processorRef.getRecordingSampleRate();
    intentHeader.createdUtc = juce::Time::currentTimeMillis();
    intentHeader.blockSize = (std::uint32_t) juce::jmax (1, processorRef.getRecordingBlockSize());
    intentHeader.reserved |= stemdeck::events::kFlagSoundingClock;
    intentHeader.reserved |= processorRef.syncRuleFlags();
    const auto flag = autosaveInFlight;
    autosavePool.addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [file, intentFile, text, flag, hasActiveTake,
         intentHeader, capturedIntentEvents = std::move (intentEvents)]() -> juce::ThreadPoolJob::JobStatus
        {
            auto parent = file.getParentDirectory();
            if (! parent.exists())
                parent.createDirectory();
            file.replaceWithText (text, false, false, "\n");
            // A project snapshot alone is not enough during a live take: it knows
            // the current mixer state, but not the sequence of performed actions.
            // Checkpoint the deterministic stream beside it every five seconds so
            // a crash loses at most one autosave interval of intent.
            if (hasActiveTake)
                stemdeck::events::Writer::write (intentFile, intentHeader, capturedIntentEvents);
            else
                intentFile.deleteFile();   // never pair a newer idle snapshot with an old take
            flag->store (false);
            return juce::ThreadPoolJob::jobHasFinished;
        }));
}

void MainPluginEditor::offerRecoveryAutosave()
{
    const auto file = recoveryAutosaveFile();
    if (! file.existsAsFile())
    {
        recoveryDecisionMade = true;
        return;
    }

    const auto xml = juce::XmlDocument::parse (file);
    if (xml == nullptr)
    {
        recoveryDecisionMade = true;
        return;
    }
    const auto snapshot = juce::ValueTree::fromXml (*xml);
    const bool interruptedTake =
        (bool) snapshot.getProperty ("activeTake", false);
    const auto activeMedia =
        snapshot.getChildWithName ("ACTIVE_TAKE_MEDIA");
    int recoverableMediaFiles = 0;
    if (activeMedia.isValid())
    {
        auto countFile = [&recoverableMediaFiles] (const juce::var& path)
        {
            if (juce::File (path.toString()).existsAsFile())
                ++recoverableMediaFiles;
        };
        countFile (activeMedia.getProperty ("master"));
        countFile (activeMedia.getProperty ("mic"));
        for (int lane = 0; lane < activeMedia.getNumChildren(); ++lane)
        {
            countFile (activeMedia.getChild (lane).getProperty ("source"));
            countFile (activeMedia.getChild (lane).getProperty ("printed"));
        }
    }
    const auto intentFile = recoveryIntentFile();
    int checkpointEvents = 0;
    if (intentFile.existsAsFile())
    {
        stemdeck::events::Header checkpointHeader;
        std::vector<stemdeck::events::Event> checkpoint;
        if (stemdeck::events::Reader::read (intentFile, checkpointHeader, checkpoint)
            == stemdeck::events::LoadResult::ok)
            checkpointEvents = (int) checkpoint.size();
    }

    // The take's crash journal (TakeJournal.h): with it the take comes back as a take
    // that opens in Arrange and replays, not just as partial audio files.
    juce::File takeJournal;
    if (activeMedia.isValid())
    {
        const auto master = juce::File (activeMedia.getProperty ("master").toString());
        if (master.getFullPathName().isNotEmpty()
            && stemdeck::takejournal::infoFile (master).existsAsFile())
            takeJournal = stemdeck::takejournal::infoFile (master);
    }

    // The app opens where it was left, without asking (2026-12-23). It used to offer the
    // set in a menu, and any click beside that menu dismissed it: the next autosave then
    // wrote an empty Arrange over the set. If the last attempt never finished, ask instead,
    // so a set that crashes the app cannot do so on every launch. A plug-in always asks:
    // its host's project owns the state.
    const auto recover = [snapshot, intentFile, checkpointEvents, interruptedTake, recoverableMediaFiles, takeJournal] (MainPluginEditor& e)
    {
        e.reopenLastSession (snapshot);
        if (takeJournal.existsAsFile())
        {
            const auto recovered = stemdeck::takejournal::recover (takeJournal);
            if (recovered.ok)
                e.arrangementView.setArrangementFromCapture (recovered.arrangement, recovered.message);
            e.recordStatus.setText (recovered.ok ? recovered.message
                                                 : "The interrupted take could not be rebuilt: " + recovered.message
                                                       + ". Its audio files are kept.",
                                    juce::dontSendNotification);
        }
        else if (checkpointEvents > 0)
            e.recordStatus.setText ("Recovered session; preserved " + juce::String (checkpointEvents)
                                        + " deterministic actions in " + intentFile.getFileName(),
                                    juce::dontSendNotification);
        else if (interruptedTake)
            e.recordStatus.setText ("Recovered interrupted take with " + juce::String (recoverableMediaFiles)
                                        + " partial audio files preserved",
                                    juce::dontSendNotification);
    };
    const auto attempt = file.getSiblingFile ("reopening");
    if (processorRef.wrapperType == juce::AudioProcessor::wrapperType_Standalone && ! attempt.existsAsFile())
    {
        attempt.create();
        recover (*this);
        recoveryDecisionMade = true;
        // Still running a few seconds later: the set opened safely.
        juce::Timer::callAfterDelay (8000, [attempt] { attempt.deleteFile(); });
        return;
    }

    juce::PopupMenu recovery;
    recovery.addSectionHeader ("A recoverable Songboard session was found");
    if (interruptedTake)
        recovery.addSectionHeader (
            "Interrupted take: " + juce::String (recoverableMediaFiles)
            + " partial audio file"
            + (recoverableMediaFiles == 1 ? juce::String()
                                          : juce::String ("s")));
    recovery.addItem (1, takeJournal.existsAsFile()
                           ? juce::String ("Recover session and the interrupted take")
                           : checkpointEvents > 0
                           ? "Recover session + " + juce::String (checkpointEvents) + " captured actions"
                           : juce::String ("Recover autosaved session"));
    recovery.addItem (2, "Start fresh");
    stemdeck::inBlocksLook (recovery).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), recover, file, intentFile, attempt] (int result)
        {
            if (safe == nullptr) return;
            if (result == 1)
                recover (*safe);
            else
            {
                // Not opened, whether by choice or by a click beside the menu: Earlier
                // versions keeps it, so the next autosave cannot take the only copy.
                keepAsEarlierVersion (file);
                if (result == 2) { file.deleteFile(); intentFile.deleteFile(); }
            }
            attempt.deleteFile();
            safe->recoveryDecisionMade = true;
        });
}

bool MainPluginEditor::keepAsEarlierVersion (const juce::File& file)
{
    const auto directory = sessionSnapshotsDirectory();
    directory.createDirectory();
    return file.copyFileTo (directory.getNonexistentChildFile (
        "Snapshot_" + juce::Time::getCurrentTime().formatted ("%Y-%m-%d_%H-%M-%S"), ".stemdeck"));
}

void MainPluginEditor::reopenLastSession (const juce::ValueTree& snapshot)
{
    auto session = snapshot.createCopy();
    // After a normal quit the app has already restored the channels itself; loading them
    // a second time would only restart the songs' loading.
    if ((bool) session.getProperty ("closedNormally", false))
        session.removeProperty ("processorState", nullptr);
    restoreProjectState (session, "autosaved session");
    history.clear();                          // nothing before it belongs to this session
    arrangementView.setUndoStacks ({});
    recordStatus.setText ("Opened where you left off", juce::dontSendNotification);
}

juce::ValueTree MainPluginEditor::makeClosingState() const
{
    auto state = makeProjectState();
    if (! processorRef.isMasterRecording()) state.setProperty ("closedNormally", true, nullptr);
    return state;
}

// On quit: the autosave can be over ten seconds old, and those edits would be lost.
void MainPluginEditor::saveSessionOnQuit()
{
    if (! recoveryDecisionMade || processorRef.wrapperType != juce::AudioProcessor::wrapperType_Standalone)
        return;
    autosavePool.removeAllJobs (true, 5000);  // an older autosave must not land after this
    if (const auto xml = makeClosingState().createXml())
        recoveryAutosaveFile().replaceWithText (xml->toString(), false, false, "\n");
    recoveryAutosaveFile().getSiblingFile ("reopening").deleteFile();
}

void MainPluginEditor::saveProject()
{
    auto chooser = std::make_shared<juce::FileChooser> (
        "Save Songboard project",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory), "*.stemdeck");
    chooser->launchAsync (juce::FileBrowserComponent::saveMode
                              | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::warnAboutOverwriting,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), chooser]
        (const juce::FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto f = fc.getResult();
            if (f == juce::File()) return;
            f = f.withFileExtension ("stemdeck");
            const auto root = safe->makeProjectState();
            const auto xml = root.createXml();
            const bool saved = xml != nullptr && xml->writeTo (f, {});
            safe->recordStatus.setText (
                saved ? "Saved project: " + f.getFileName()
                      : "Could not save project: " + f.getFileName(),
                juce::dontSendNotification);
        });
}

void MainPluginEditor::loadProject()
{
    auto chooser = std::make_shared<juce::FileChooser> (
        "Open Songboard project",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory), "*.stemdeck");
    chooser->launchAsync (juce::FileBrowserComponent::openMode
                              | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), chooser]
        (const juce::FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto f = fc.getResult();
            if (! f.existsAsFile()) return;
            if (auto xml = juce::XmlDocument::parse (f))
            {
                const auto state = juce::ValueTree::fromXml (*xml);
                if (state.isValid())
                {
                    safe->checkpointSessionUndo ("Open project");
                    safe->restoreProjectState (
                        state, "project: " + f.getFileName(), f);
                    return;
                }
            }
            safe->recordStatus.setText (
                "Could not open project: invalid or damaged file",
                juce::dontSendNotification);
        });
}

void MainPluginEditor::bounceArrangementEdits()
{
    const auto& clips = arrangementView.getClips();
    int rendered = 0;
    juce::String errors;
    auto laneName = [] (int i) -> juce::String
    {
        return i == ArrangementRecorderView::masterLane
                   ? juce::String ("Master")
                   : "Deck " + juce::String::charToString ((juce_wchar) ('A' + i));
    };
    for (int i = 0; i < ArrangementRecorderView::numEditableLanes; ++i)
    {
        const auto& laneClips = clips[(size_t) i];
        if (laneClips.empty() || ! laneClips.front().file.existsAsFile() || laneClips.front().durationSeconds <= 0.0)
            continue;

        const juce::File sourceFile = laneClips.front().file;

        // Decide whether this lane needs flattening: more than one clip (splits /
        // deletes), or a single clip that has been trimmed / faded.
        bool needsBounce = laneClips.size() > 1;
        double laneTimelineEnd = 0.0;
        for (const auto& clip : laneClips)
        {
            const double endSec = clip.trimEndSeconds > 0.0 ? clip.trimEndSeconds : clip.durationSeconds;
            laneTimelineEnd = juce::jmax (laneTimelineEnd, clip.timelineEndSeconds());
            const double fadeIn  = juce::jlimit (0.0, endSec - clip.trimStartSeconds, clip.fadeInSeconds);
            const double fadeOut = juce::jlimit (0.0, endSec - clip.trimStartSeconds - fadeIn, clip.fadeOutSeconds);
            if (clip.trimStartSeconds > 0.001 || endSec < clip.durationSeconds - 0.001
                || std::abs (clip.timelineStartSeconds - clip.trimStartSeconds) > 0.001
                || fadeIn > 0.001 || fadeOut > 0.001)
                needsBounce = true;
        }
        if (! needsBounce || laneTimelineEnd < 0.05)
            continue;

        // A lane may contain clips from unrelated files and sample rates. Pick one
        // output format, then open and render EACH clip's own source below.
        double sr = 0.0;
        int channels = 0;
        for (const auto& clip : laneClips)
            if (std::unique_ptr<juce::AudioFormatReader> probe {
                    thumbnailFormatManager.createReaderFor (clip.file) })
            {
                if (sr <= 0.0 && probe->sampleRate > 0.0)
                    sr = probe->sampleRate;
                channels = juce::jmax (
                    channels, (int) juce::jmax (1u, probe->numChannels));
            }
        if (sr <= 0.0 || channels <= 0)
        {
            errors << laneName (i) << ": read failed. ";
            continue;
        }
        channels = juce::jlimit (1, 8, channels);
        const int totalSamples = juce::jmax (1, (int) std::round (laneTimelineEnd * sr));

        // Flattened lane timeline: gaps are silence, each clip placed at its
        // source/timeline position with its fades applied.
        juce::AudioBuffer<float> out (channels, totalSamples);
        out.clear();

        bool ok = true;
        for (const auto& clip : laneClips)
        {
            std::unique_ptr<juce::AudioFormatReader> reader (
                thumbnailFormatManager.createReaderFor (clip.file));
            if (reader == nullptr || reader->sampleRate <= 0.0)
            {
                ok = false;
                break;
            }

            const double sourceSr = reader->sampleRate;
            const double sourceDuration =
                (double) reader->lengthInSamples / sourceSr;
            const double startSec = juce::jlimit (
                0.0, sourceDuration, clip.trimStartSeconds);
            const double endSec = juce::jlimit (
                startSec, sourceDuration,
                clip.trimEndSeconds > 0.0
                    ? clip.trimEndSeconds : sourceDuration);
            const int sourceSamples = (int) std::round (
                (endSec - startSec) * sourceSr);
            const int renderedSamples = (int) std::round (
                (endSec - startSec) * sr);
            if (sourceSamples < 1 || renderedSamples < 1) continue;

            const int sourceChannels =
                (int) juce::jmax (1u, reader->numChannels);
            juce::AudioBuffer<float> region (
                sourceChannels, sourceSamples + 2);
            region.clear();
            if (! reader->read (
                    &region, 0, sourceSamples,
                    (juce::int64) std::round (startSec * sourceSr),
                    true, true))
            {
                ok = false;
                break;
            }

            const double regionLen = endSec - startSec;
            const double fadeIn  = juce::jlimit (0.0, regionLen, clip.fadeInSeconds);
            const double fadeOut = juce::jlimit (0.0, regionLen - fadeIn, clip.fadeOutSeconds);
            const int destOffset = juce::jlimit (0, totalSamples, (int) std::round (clip.timelineStartSeconds * sr));
            const int copyLen = juce::jmin (
                renderedSamples, totalSamples - destOffset);
            const double sourcePerOutput = sourceSr / sr;
            for (int sample = 0; sample < copyLen; ++sample)
            {
                const double sourcePosition =
                    juce::jmin ((double) sourceSamples - 1.0,
                                (double) sample * sourcePerOutput);
                const int s0 = (int) sourcePosition;
                const int s1 = juce::jmin (sourceSamples - 1, s0 + 1);
                const float frac =
                    (float) (sourcePosition - (double) s0);
                const double time = (double) sample / sr;
                float fade = 1.0f;
                if (fadeIn > 0.0 && time < fadeIn)
                    fade *= (float) (time / fadeIn);
                if (fadeOut > 0.0 && time > regionLen - fadeOut)
                    fade *= (float) juce::jlimit (
                        0.0, 1.0, (regionLen - time) / fadeOut);

                for (int ch = 0; ch < channels; ++ch)
                {
                    const int sourceCh =
                        juce::jmin (ch, sourceChannels - 1);
                    const float* data = region.getReadPointer (sourceCh);
                    const float value =
                        data[s0] + frac * (data[s1] - data[s0]);
                    out.addSample (ch, destOffset + sample,
                                   value * fade);
                }
            }
        }
        if (! ok)
        {
            errors << laneName (i) << ": region read failed. ";
            continue;
        }

        auto destFile = sourceFile.getParentDirectory()
                           .getChildFile (sourceFile.getFileNameWithoutExtension() + "-edited")
                           .withFileExtension ("wav");
        destFile.deleteFile();

        if (std::unique_ptr<juce::OutputStream> outStream = destFile.createOutputStream())
        {
            juce::WavAudioFormat wav;
            const auto options = juce::AudioFormatWriterOptions{}
                                     .withSampleRate (sr)
                                     .withNumChannels (channels)
                                     .withBitsPerSample (24);
            auto writer = wav.createWriterFor (outStream, options);
            if (writer != nullptr)
            {
                if (writer->writeFromAudioSampleBuffer (out, 0, out.getNumSamples()))
                {
                    writer.reset();
                    arrangementView.updateClipAfterBounce (i, destFile, laneTimelineEnd);
                    ++rendered;
                    continue;
                }
            }
        }
        errors << laneName (i) << ": write failed. ";
    }

    if (rendered > 0)
        recordStatus.setText ("Bounced " + juce::String (rendered) + " edited lane" + (rendered == 1 ? "" : "s") + u8 (" \xe2\x80\x94 Reload to Channels uses the new versions"),
                              juce::dontSendNotification);
    else
        recordStatus.setText (errors.isNotEmpty() ? errors : u8 ("No edits to bounce \xe2\x80\x94 drag a clip edge or fade handle first"),
                              juce::dontSendNotification);
}

int MainPluginEditor::parseDeckIndexFromParamID (const juce::String& id)
{
    if (! id.startsWith ("deck") || id.length() < 5) return -1;
    const auto ch = id[4];
    if (ch >= 'A' && ch < 'A' + MainPluginProcessor::numDecks)
        return ch - 'A';
    return -1;
}

int MainPluginEditor::parseStemLaneFromParamID (const juce::String& id)
{
    const auto stemPos = id.indexOf ("Stem");
    if (stemPos < 0) return -1;
    const auto rest = id.substring (stemPos + 4);
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        if (rest.startsWith (DeckPlayer::stemLaneId (lane)))
            return lane;
    return -1;
}
