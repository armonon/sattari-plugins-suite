#include "MainPluginEditor.h"
#include "Interpolation.h"
#include "ArrangementMixdownJob.h"
#include <algorithm>

namespace
{
int countMissingSessionMedia (const MainPluginProcessor& processor)
{
    int missing = 0;
    const auto& state = processor.parameters().state;
    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
    {
        const auto prefix = "deck" + juce::String::charToString (
            (juce_wchar) ('A' + deck));
        const auto full = state.getProperty (prefix + "File").toString();
        if (full.isNotEmpty() && ! juce::File (full).existsAsFile())
            ++missing;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto path = state.getProperty (
                prefix + "Stem" + DeckPlayer::stemLaneId (lane) + "File").toString();
            if (path.isNotEmpty() && ! juce::File (path).existsAsFile())
                ++missing;
        }
    }
    for (int pad = 0; pad < PadBank::numPads; ++pad)
    {
        const auto path = state.getProperty ("pad" + juce::String (pad + 1) + "File").toString();
        if (path.isNotEmpty() && ! juce::File (path).existsAsFile())
            ++missing;
    }
    return missing;
}

juce::Rectangle<int> centredAnchor (juce::Component& owner)
{
    return owner.getLocalBounds().withSizeKeepingCentre (120, 40);
}

struct PackageFile
{
    juce::File source;
    juce::String relativePath;
};

class SessionPackageJob final : public juce::ThreadPoolJob
{
public:
    SessionPackageJob (juce::File packageDirectory,
                       juce::String projectXml,
                       juce::String sourceManifest,
                       juce::String diagnostics,
                       std::vector<PackageFile> packageFiles,
                       std::function<void (bool, juce::File)> completionCallback)
        : ThreadPoolJob ("StemDeck session package"),
          directory (std::move (packageDirectory)),
          project (std::move (projectXml)),
          sources (std::move (sourceManifest)),
          report (std::move (diagnostics)),
          files (std::move (packageFiles)),
          completion (std::move (completionCallback))
    {
    }

    JobStatus runJob() override
    {
        bool ok = directory.createDirectory();
        if (shouldExit())
            return jobHasFinished;

        ok = directory.getChildFile ("Session.stemdeck").replaceWithText (project) && ok;
        ok = directory.getChildFile ("Sources.txt").replaceWithText (sources) && ok;
        ok = directory.getChildFile ("Diagnostics.txt").replaceWithText (report) && ok;

        for (const auto& item : files)
        {
            if (shouldExit()) return jobHasFinished;
            if (! item.source.existsAsFile()) continue;
            const auto target = directory.getChildFile (item.relativePath);
            target.getParentDirectory().createDirectory();
            ok = item.source.copyFileTo (target) && ok;
        }

        juce::MessageManager::callAsync ([callback = completion, folder = directory, ok]
        {
            if (callback)
                callback (ok, folder);
        });
        return jobHasFinished;
    }

private:
    juce::File directory;
    juce::String project, sources, report;
    std::vector<PackageFile> files;
    std::function<void (bool, juce::File)> completion;
};

using stemdeck::offline::MixdownClip;
using stemdeck::offline::MixdownMasterSettings;
using stemdeck::offline::ArrangementMixdownJob;

} // namespace

juce::File MainPluginEditor::onboardingMarkerFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("Sattari Audio")
        .getChildFile ("StemDeck")
        .getChildFile ("onboarding-v2.done");
}

juce::String MainPluginEditor::buildDiagnosticsReport() const
{
    juce::String report;
    report << "Sattari Songboard Diagnostics\n"
           << "====================\n"
           << "Version: " << JucePlugin_VersionString << "\n"
           << "Mode: " << (juce::JUCEApplicationBase::isStandaloneApp()
                              ? "Standalone" : "Plugin") << "\n"
           << "Operating system: " << juce::SystemStats::getOperatingSystemName() << "\n"
           << "CPU: " << juce::SystemStats::getCpuModel() << "\n"
           << "Audio sample rate: " << juce::String (processorRef.getRecordingSampleRate(), 1) << " Hz\n"
           << "Audio block size: " << processorRef.getRecordingBlockSize() << " samples\n"
           << "Audio CPU load: " << juce::String (processorRef.getAudioCpuLoad() * 100.0f, 1) << "%\n"
           << "Audio callback heartbeat: " << (audioCallbackHealthy ? "Running" : "Not observed") << "\n"
           << "Processed audio blocks: " << juce::String (processorRef.getProcessedAudioBlockCount()) << "\n"
           << "Recorder drops / write faults: " << processorRef.getRecorderDroppedBlockCount() << "\n"
           << "Audio callback deadline overruns: " << processorRef.getAudioDeadlineMissCount() << "\n"
           << "Dropped capture events: " << processorRef.getDroppedCaptureEventCount() << "\n"
           << "Intent coverage: " << processorRef.getIntentCaptureCoverage() << "/"
           << processorRef.getIntentCaptureTargetCount() << "\n"
           << "MIDI mappings: " << (processorRef.hasMidiBindings() ? "Configured" : "None") << "\n"
           << "Channels: " << processorRef.getNumChannels() << "\n";

    for (int i = 0; i < processorRef.getNumChannels(); ++i)
        report << "  " << (i + 1) << ". " << processorRef.getChannelDisplayName (i)
               << " [" << channelTypeId (processorRef.getChannelType (i)) << "]\n";

    const auto target = processorRef.getMasterRecordingTarget();
    const auto volume = target.getFullPathName().isNotEmpty()
                            ? target.getParentDirectory()
                            : juce::File::getSpecialLocation (juce::File::userMusicDirectory);
    const auto freeGb = (double) volume.getBytesFreeOnVolume()
                        / (1024.0 * 1024.0 * 1024.0);
    int missingMedia = countMissingSessionMedia (processorRef);
    for (const auto& lane : arrangementView.getClips())
        for (const auto& clip : lane)
            if (clip.file.getFullPathName().isNotEmpty()
                && ! clip.file.existsAsFile())
                ++missingMedia;
    report << "Recording storage free: "
           << (freeGb > 0.0 ? juce::String (freeGb, 1) + " GB" : "Unavailable") << "\n"
           << "Missing session media: " << missingMedia << "\n"
           << "Master recording active: " << (processorRef.isMasterRecording() ? "Yes" : "No") << "\n";
    return report;
}

void MainPluginEditor::checkpointSessionUndo (const juce::String& label)
{
    if (restoringSessionUndo)
        return;
    auto state = makeProjectState();
    state.setProperty ("undoLabel", label, nullptr);
    sessionUndoStack.push_back (std::move (state));
    if (sessionUndoStack.size() > 24)
        sessionUndoStack.erase (sessionUndoStack.begin());
    sessionRedoStack.clear();
}

void MainPluginEditor::undoSessionAction()
{
    if (sessionUndoStack.empty())
    {
        recordStatus.setText ("Nothing else to undo", juce::dontSendNotification);
        return;
    }
    auto current = makeProjectState();
    auto target = sessionUndoStack.back();
    sessionUndoStack.pop_back();
    sessionRedoStack.push_back (std::move (current));
    const auto label = target.getProperty ("undoLabel", "session change").toString();
    restoringSessionUndo = true;
    restoreProjectState (target, "undo: " + label);
    restoringSessionUndo = false;
}

void MainPluginEditor::redoSessionAction()
{
    if (sessionRedoStack.empty())
    {
        recordStatus.setText ("Nothing else to redo", juce::dontSendNotification);
        return;
    }
    auto current = makeProjectState();
    auto target = sessionRedoStack.back();
    sessionRedoStack.pop_back();
    sessionUndoStack.push_back (std::move (current));
    restoringSessionUndo = true;
    restoreProjectState (target, "redo session change");
    restoringSessionUndo = false;
}

void MainPluginEditor::showSessionHistory()
{
    auto panel = std::make_unique<stemdeck::SessionHistoryPanel> (
        sessionSnapshotsDirectory());
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    const juce::Component::SafePointer<stemdeck::SessionHistoryPanel> safePanel (panelPtr);

    panelPtr->onStatus = [safe] (juce::String status)
    {
        if (safe != nullptr)
            safe->recordStatus.setText (std::move (status), juce::dontSendNotification);
    };
    panelPtr->onCreate = [safe, safePanel]
    {
        if (safe == nullptr)
            return;
        safe->createSessionSnapshot();
        juce::Timer::callAfterDelay (350, [safePanel]
        {
            if (safePanel != nullptr)
                safePanel->refresh();
        });
    };
    panelPtr->onRestore = [safe, panelPtr] (juce::File file)
    {
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
        juce::MessageManager::callAsync ([safe, file]
        {
            if (safe == nullptr)
                return;
            safe->checkpointSessionUndo ("Restore session history");
            safe->createSessionSnapshot();
            if (auto xml = juce::XmlDocument::parse (file))
                safe->restoreProjectState (
                    juce::ValueTree::fromXml (*xml),
                    file.getFileNameWithoutExtension());
            else
                safe->recordStatus.setText ("Snapshot could not be read",
                                            juce::dontSendNotification);
        });
    };
    panelPtr->onDelete = [safe, safePanel] (juce::File file)
    {
        juce::AlertWindow::showOkCancelBox (
            juce::AlertWindow::WarningIcon,
            "Delete Restore Point?",
            "Delete " + file.getFileNameWithoutExtension()
                + "? This removes only the snapshot, not its source audio.",
            "Delete", "Cancel", nullptr,
            juce::ModalCallbackFunction::create ([safe, safePanel, file] (int result)
            {
                if (result == 0)
                    return;
                const auto note = file.getSiblingFile (
                    file.getFileNameWithoutExtension() + ".note.txt");
                const bool removed = file.deleteFile();
                note.deleteFile();
                if (safe != nullptr)
                    safe->recordStatus.setText (
                        removed ? "Deleted restore point" : "Could not delete restore point",
                        juce::dontSendNotification);
                if (safePanel != nullptr)
                    safePanel->refresh();
            }));
    };

    juce::CallOutBox::launchAsynchronously (
        std::move (panel), centredAnchor (*this), this);
}

void MainPluginEditor::showDiagnostics()
{
    auto panel = std::make_unique<stemdeck::DiagnosticsPanel> (
        buildDiagnosticsReport());
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    panelPtr->onSave = [safe] (juce::String report)
    {
        auto chooser = std::make_shared<juce::FileChooser> (
            "Save Songboard diagnostics",
            juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                .getChildFile ("Songboard-Diagnostics.txt"),
            "*.txt");
        chooser->launchAsync (
            juce::FileBrowserComponent::saveMode
                | juce::FileBrowserComponent::canSelectFiles
                | juce::FileBrowserComponent::warnAboutOverwriting,
            [safe, chooser, savedReport = std::move (report)] (const juce::FileChooser& fc)
            {
                auto file = fc.getResult();
                if (file == juce::File())
                    return;
                file = file.withFileExtension ("txt");
                const bool ok = file.replaceWithText (savedReport);
                if (safe != nullptr)
                    safe->recordStatus.setText (
                        ok ? "Saved diagnostics: " + file.getFileName()
                           : "Could not save diagnostics",
                        juce::dontSendNotification);
            });
    };
    juce::CallOutBox::launchAsynchronously (
        std::move (panel), centredAnchor (*this), this);
}

void MainPluginEditor::showPerformanceFlow()
{
    auto looperName = [] (stemdeck::LiveLooper::State state)
    {
        switch (state)
        {
            case stemdeck::LiveLooper::State::empty:       return juce::String ("Empty");
            case stemdeck::LiveLooper::State::armed:       return juce::String ("Armed - starts on the next bar");
            case stemdeck::LiveLooper::State::recording:   return juce::String ("Recording");
            case stemdeck::LiveLooper::State::playing:     return juce::String ("Playing");
            case stemdeck::LiveLooper::State::overdubbing: return juce::String ("Overdubbing");
            case stemdeck::LiveLooper::State::stopped:     return juce::String ("Stopped");
        }
        return juce::String ("Empty");
    };
    stemdeck::PerformanceFlowPanel::State initial;
    initial.recipe = processorRef.getAutomixRecipeChoice();
    initial.length = processorRef.getAutomixLengthChoice();
    initial.macro = processorRef.getMacroProfileChoice();
    initial.stemMorph = processorRef.isStemMorphEnabled();
    initial.automaticContinuity = processorRef.isAutomaticContinuityEnabled();
    initial.safeMode = processorRef.isPerformanceSafeMode();
    initial.looperStatus = looperName (processorRef.getLiveLooperState());
    initial.continuityStatus = processorRef.getContinuityStatus();
    initial.rehearsal = processorRef.buildRehearsalReport (audioCallbackHealthy);

    auto panel = std::make_unique<stemdeck::PerformanceFlowPanel> (initial);
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    const juce::Component::SafePointer<stemdeck::PerformanceFlowPanel> safePanel (panelPtr);
    auto refresh = [safe, safePanel, looperName]
    {
        if (safe == nullptr || safePanel == nullptr) return;
        stemdeck::PerformanceFlowPanel::State state;
        state.recipe = safe->processorRef.getAutomixRecipeChoice();
        state.length = safe->processorRef.getAutomixLengthChoice();
        state.macro = safe->processorRef.getMacroProfileChoice();
        state.stemMorph = safe->processorRef.isStemMorphEnabled();
        state.automaticContinuity = safe->processorRef.isAutomaticContinuityEnabled();
        state.safeMode = safe->processorRef.isPerformanceSafeMode();
        state.loopBars = safe->processorRef.getLiveLoopBars();
        state.looperStatus = looperName (safe->processorRef.getLiveLooperState());
        state.continuityStatus = safe->processorRef.getContinuityStatus();
        state.rehearsal = safe->processorRef.buildRehearsalReport (safe->audioCallbackHealthy);
        safePanel->updateState (std::move (state));
    };
    panelPtr->onSettings = [safe] (int recipe, int length, bool morph, int macro, bool continuity)
    {
        if (safe == nullptr) return;
        safe->processorRef.setPerformanceFlowSettings (
            recipe, length, morph, macro, continuity);
    };
    panelPtr->onRunTransition = [safe] { if (safe != nullptr) safe->startAutomix(); };
    panelPtr->onCaptureLoop = [safe, refresh] (int bars)
    { if (safe != nullptr) safe->processorRef.requestLiveLoopCapture (bars); juce::Timer::callAfterDelay (80, refresh); };
    panelPtr->onToggleLoop = [safe, refresh]
    { if (safe != nullptr) safe->processorRef.toggleLiveLoopPlayback(); juce::Timer::callAfterDelay (80, refresh); };
    panelPtr->onOverdub = [safe, refresh]
    { if (safe != nullptr) safe->processorRef.toggleLiveLoopOverdub(); juce::Timer::callAfterDelay (80, refresh); };
    panelPtr->onClearLoop = [safe, refresh]
    { if (safe != nullptr) safe->processorRef.clearLiveLoop(); juce::Timer::callAfterDelay (80, refresh); };
    panelPtr->onSafeMode = [safe, refresh]
    {
        if (safe != nullptr)
            safe->processorRef.setPerformanceSafeMode (! safe->processorRef.isPerformanceSafeMode());
        refresh();
    };
    panelPtr->onRefresh = refresh;
    const auto anchor = performanceFlowButton.isVisible() && ! performanceFlowButton.getBounds().isEmpty()
                      ? performanceFlowButton.getBounds() : centredAnchor (*this);
    juce::CallOutBox::launchAsynchronously (std::move (panel), anchor, this);
}

void MainPluginEditor::showOnboarding (bool force)
{
    const auto marker = onboardingMarkerFile();
    if (! force && marker.existsAsFile())
        return;

    auto panel = std::make_unique<stemdeck::OnboardingPanel>();
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    panelPtr->onFinish = [safe, panelPtr, marker]
    {
        marker.getParentDirectory().createDirectory();
        marker.replaceWithText ("Songboard onboarding completed\n");
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
        if (safe != nullptr)
            safe->recordStatus.setText (
                juce::String::fromUTF8 ("Welcome guide complete  \xe2\x80\xa2  press Command-K for any action"),
                juce::dontSendNotification);
    };
    juce::CallOutBox::launchAsynchronously (
        std::move (panel), centredAnchor (*this), this);
}

void MainPluginEditor::showExportCenter()
{
    stemdeck::ExportCenterPanel::State state;
    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
        state.hasProjectContent = state.hasProjectContent
                                  || processorRef.getDeckPath (deck).isNotEmpty();
    int missingMedia = countMissingSessionMedia (processorRef);
    for (int lane = 0;
         lane < ArrangementRecorderView::numEditableLanes; ++lane)
    {
        state.hasProjectContent = state.hasProjectContent
                               || ! arrangementView.getClips()[(size_t) lane].empty()
                               || arrangementView.numMidiClips (lane) > 0;
        for (const auto& clip : arrangementView.getClips()[(size_t) lane])
            if (clip.file.getFullPathName().isNotEmpty()
                && ! clip.file.existsAsFile())
                ++missingMedia;
    }
    const auto recording = processorRef.getMasterRecordingTarget();
    state.hasRecording = recording.existsAsFile();
    state.recordingName = state.hasRecording ? recording.getFileName() : juce::String();
    state.hasMissingMedia = missingMedia > 0;
    const auto volume = recording.getFullPathName().isNotEmpty()
                            ? recording.getParentDirectory()
                            : juce::File::getSpecialLocation (juce::File::userMusicDirectory);
    const auto freeGb = (double) volume.getBytesFreeOnVolume()
                        / (1024.0 * 1024.0 * 1024.0);
    state.freeSpace = freeGb > 0.0 ? juce::String (freeGb, 1) + " GB free"
                                   : "Storage unavailable";
    state.performedBpm = arrangementView.performedBpm();
    state.stretchAvailable = stemdeck::offline::available();

    auto panel = std::make_unique<stemdeck::ExportCenterPanel> (std::move (state));
    auto* panelPtr = panel.get();
    const juce::Component::SafePointer<MainPluginEditor> safe (this);
    auto dismiss = [panelPtr]
    {
        if (auto* box = panelPtr->findParentComponentOfClass<juce::CallOutBox>())
            box->dismiss();
    };
    panelPtr->onMixdown = [safe, dismiss]
    {
        dismiss();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->exportArrangementMixdown();
        });
    };
    panelPtr->onMixdownAtTempo = [safe, dismiss]
    {
        dismiss();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->exportArrangementMixdownAtTempo();
        });
    };
    panelPtr->onPackage = [safe, dismiss]
    {
        dismiss();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->exportSessionPackage();
        });
    };
    panelPtr->onSaveProject = [safe, dismiss]
    {
        dismiss();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->saveProject();
        });
    };
    panelPtr->onBounce = [safe, dismiss]
    {
        dismiss();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->bounceArrangementEdits();
        });
    };
    panelPtr->onReveal = [safe, dismiss]
    {
        dismiss();
        juce::MessageManager::callAsync ([safe]
        {
            if (safe != nullptr) safe->revealLastRecording();
        });
    };
    juce::CallOutBox::launchAsynchronously (
        std::move (panel), centredAnchor (*this), this);
}

double MainPluginEditor::arrangementPerformedBpm (bool& assumed) const
{
    const double recorded = arrangementView.performedBpm();
    assumed = ! (recorded > 0.0);
    if (! assumed) return recorded;
    return juce::jlimit (40.0, 240.0,
                         (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
}

void MainPluginEditor::exportArrangementMixdownAtTempo()
{
    if (! stemdeck::offline::available())
    {
        recordStatus.setText ("This build has no key-locked stretcher, so it cannot re-export at another tempo",
                              juce::dontSendNotification);
        return;
    }
    bool assumed = false;
    const double performed = arrangementPerformedBpm (assumed);
    auto* window = new juce::AlertWindow (
        "Export at another tempo",
        "Performed at " + juce::String (performed, 2) + " BPM"
            + (assumed ? " (not recorded with this take; using the current master tempo)" : "")
            + (arrangementView.performedTempoVaried()
                   ? " at the start; the tempo moved during the take.\nEach section is re-timed by its own tempo, so the whole export sits on one grid (synced channels)." : ".")
            + "\nEvery clip, fade and automation point re-times. Pitch is kept.",
        juce::MessageBoxIconType::NoIcon, this);
    window->addTextEditor ("bpm", juce::String (performed, 2), "Export tempo (BPM)");
    window->addButton ("Export...", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    window->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), window] (int result)
        {
            const double target = window->getTextEditorContents ("bpm").getDoubleValue();
            if (safe == nullptr || result != 1) return;
            if (! (target >= 40.0 && target <= 240.0))
            {
                safe->recordStatus.setText ("Export tempo must be between 40 and 240 BPM",
                                            juce::dontSendNotification);
                return;
            }
            safe->exportArrangementMixdown (target);
        }), true);
}

struct MainPluginEditor::ArrangementExportPlan
{
    std::vector<MixdownClip> clips;
    std::vector<MidiClipPlayer::SourceNote> midiNotes;
    std::vector<MidiClipPlayer::SourceExpression> midiExpression;
    std::vector<MidiClipPlayer::LaneInstrument> midiInstruments;
    std::vector<MidiClipPlayer::LaneAutomation> midiAutomation;
    std::array<float, MidiClipPlayer::numLanes> midiGains {};
    double midiBpm = 120.0;
    MixdownMasterSettings master;
    bool empty() const { return clips.empty() && midiNotes.empty(); }
};

// What the export would render now: every audible lane's clips with their fades,
// gains and automation, MIDI, and the master settings. laneFilter, when given,
// keeps only the lanes it accepts (a stem soloed for a check, for instance).
std::shared_ptr<MainPluginEditor::ArrangementExportPlan>
MainPluginEditor::buildArrangementExportPlan (const std::function<bool (int)>& laneFilter, double targetBpm)
{
    const auto& lanes = arrangementView.getClips();
    std::vector<MixdownClip> clips;
    lastRedrivenClips = lastStretchedPrintClips = 0;
    lastRedriveNotes = {};
    const auto redriveFor = makeRedriveFor (targetBpm);   // MainPluginEditor_Redrive.cpp
    std::vector<PrintedBlockRef> printed;   // stem blocks, for playing their channel as one below
    for (int lane = 0; lane < ArrangementRecorderView::numLanes;
         ++lane)
    {
        if (! arrangementView.laneAudible (lane) || (laneFilter && ! laneFilter (lane)))
            continue;
        const float laneGain =
            arrangementView.laneGainLinear (lane);
        for (const auto& clip : lanes[(size_t) lane])
        {
            if (! clip.active || ! clip.file.existsAsFile()
                || clip.durationSeconds <= 0.0)
                continue;
            const double start = juce::jlimit (
                0.0, clip.durationSeconds,
                clip.trimStartSeconds);
            const double end = juce::jlimit (
                start, clip.durationSeconds,
                clip.trimEndSeconds > 0.0
                    ? clip.trimEndSeconds : clip.durationSeconds);
            if (end - start <= 0.001)
                continue;
            MixdownClip mix;
            mix.file = clip.file;
            mix.timelineStart = clip.timelineStartSeconds;
            mix.sourceStart = start;
            mix.length = end - start;
            mix.fadeIn = clip.fadeInSeconds;
            mix.fadeOut = clip.fadeOutSeconds;
            mix.gain = laneGain * juce::Decibels::decibelsToGain (clip.gainDb);
            auto curves = arrangementView.automationForClip (lane, clip);
            mix.gainAutomation   = std::move (curves.gain);
            mix.lowAutomation    = std::move (curves.low);
            mix.midAutomation    = std::move (curves.mid);
            mix.highAutomation   = std::move (curves.high);
            mix.filterAutomation = std::move (curves.filter);
            mix.reverbAutomation = std::move (curves.reverb);
            mix.echoAutomation   = std::move (curves.echo);
            if (clip.performed != nullptr && clip.performed->channel != nullptr)
            {
                printed.push_back ({ clips.size(), lane, &clip });
                if (redriveFor)
                {
                    mix.redrive = redriveFor (*clip.performed->channel, clip.performed->stem);
                    ++(mix.redrive != nullptr ? lastRedrivenClips : lastStretchedPrintClips);
                }
            }
            else if (redriveFor && clip.performed != nullptr) ++lastStretchedPrintClips;
            clips.push_back (std::move (mix));
        }
    }
    addWholeChannels (clips, printed, laneFilter, targetBpm, redriveFor);   // MainPluginEditor_Redrive.cpp

    bool hasEditableMidi=false;for(int lane=0;lane<ArrangementRecorderView::numEditableLanes;++lane)hasEditableMidi|=arrangementView.laneAudible(lane)&&(!laneFilter||laneFilter(lane))&&arrangementView.numMidiClips(lane)>0;
    bool usingPrintedMaster = false;
    if (!hasEditableMidi && clips.empty()
        && arrangementView.laneAudible (
            ArrangementRecorderView::masterLane)
        && (! laneFilter || laneFilter (ArrangementRecorderView::masterLane)))
    {
        const int lane = ArrangementRecorderView::masterLane;
        const float laneGain = arrangementView.laneGainLinear (lane);
        for (const auto& clip : lanes[(size_t) lane])
        {
            if (! clip.active || ! clip.file.existsAsFile()
                || clip.durationSeconds <= 0.0)
                continue;
            const double start = juce::jlimit (
                0.0, clip.durationSeconds, clip.trimStartSeconds);
            const double end = juce::jlimit (
                start, clip.durationSeconds,
                clip.trimEndSeconds > 0.0
                    ? clip.trimEndSeconds : clip.durationSeconds);
            if (end - start <= 0.001)
                continue;
            MixdownClip mix;
            mix.file = clip.file;
            mix.timelineStart = clip.timelineStartSeconds;
            mix.sourceStart = start;
            mix.length = end - start;
            mix.fadeIn = clip.fadeInSeconds;
            mix.fadeOut = clip.fadeOutSeconds;
            mix.gain = laneGain * juce::Decibels::decibelsToGain (clip.gainDb);
            clips.push_back (std::move (mix));
        }
        usingPrintedMaster = ! clips.empty();
    }

    const double midiBpm = juce::jlimit (
        40.0, 240.0,
        (double) processorRef.parameters()
            .getRawParameterValue ("masterBpm")->load());
    const double secsPerBeat = 60.0 / midiBpm;
    std::vector<MidiClipPlayer::SourceNote> midiNotes;
    std::vector<MidiClipPlayer::SourceExpression> midiExpression;
    std::vector<MidiClipPlayer::LaneInstrument> midiInstruments;
    std::vector<MidiClipPlayer::LaneAutomation> midiAutomation;
    std::array<float, MidiClipPlayer::numLanes> midiGains {};
    midiGains.fill (1.0f);
    for (int lane = 0;
         lane < ArrangementRecorderView::numEditableLanes; ++lane)
    {
        if (! arrangementView.laneAudible (lane) || (laneFilter && ! laneFilter (lane)))
        {
            midiGains[(size_t) lane] = 0.0f;
            continue;
        }
        midiGains[(size_t) lane] =
            arrangementView.laneGainLinear (lane);
        midiAutomation.push_back(arrangementView.midiLaneAutomation(lane));
        for (int clip = 0;
             clip < arrangementView.numMidiClips (lane); ++clip)
        {
            const double startBeats =
                arrangementView.midiClipStart (lane, clip)
                / secsPerBeat;
            if(const auto* data=arrangementView.midiClipData(lane,clip);data&&!data->active)continue;
            if(const auto* data=arrangementView.midiClipData(lane,clip))
            {for(const auto& e:data->expression)midiExpression.push_back({lane,startBeats+e.timeBeats,e.status,e.data1,e.data2});if(data->samplerFile!=juce::File{})midiInstruments.push_back({lane,data->samplerFile,data->rootNote,data->oneShot});}
            for (const auto& note :
                 arrangementView.midiClipNotes (lane, clip))
                midiNotes.push_back ({
                    lane, note.pitch,
                    startBeats + note.startBeats,
                    note.lengthBeats, note.velocity, note.channel, note.releaseVelocity
                });
        }
    }

    MixdownMasterSettings mixdownMaster;
    auto value = [this] (const juce::String& id, float fallback)
    {
        if (auto* parameter =
                processorRef.parameters().getRawParameterValue (id))
            return parameter->load();
        return fallback;
    };
    if (! usingPrintedMaster)
    {
        mixdownMaster.gainDb = value ("master", 0.0f);
        mixdownMaster.fxX = value ("masterFxX", 0.5f);
        mixdownMaster.fxY = value ("masterFxY", 0.0f);
        mixdownMaster.smartOn = value ("smartMasterOn", 0.0f) > 0.5f;
        mixdownMaster.smartMode = (int) std::round (
            value ("smartMasterMode", 0.0f));
        mixdownMaster.smartAmount = value ("smartMasterAmount", 0.0f);
        mixdownMaster.limiterCeilingDb = value ("limiterCeiling", -1.0f);
        const auto& performedMaster =
            arrangementView.capturedMasterAutomation();
        mixdownMaster.gainAutomation = performedMaster.gainDb;
        mixdownMaster.fxXAutomation = performedMaster.fxX;
        mixdownMaster.fxYAutomation = performedMaster.fxY;
        mixdownMaster.smartAmountAutomation = performedMaster.smartAmount;
        mixdownMaster.smartModeAutomation = performedMaster.smartMode;
        mixdownMaster.smartOnAutomation = performedMaster.smartOn;
        mixdownMaster.limiterAutomation = performedMaster.limiterCeilingDb;
    }
    else
    {
        // The reference lane is already the finished live bus. Keep export neutral
        // so its performed gain, Smart Master, FX and limiter are not applied twice.
        mixdownMaster.gainDb = 0.0f;
        mixdownMaster.fxX = 0.5f;
        mixdownMaster.fxY = 0.0f;
        mixdownMaster.smartOn = false;
        mixdownMaster.smartAmount = 0.0f;
        mixdownMaster.limiterCeilingDb = 0.0f;
    }
    // Master page > Export loudness. Aiming needs the limiter, so a printed master
    // aimed at a loudness gets it too (it only acts on what would cross the ceiling).
    mixdownMaster.targetLufs = processorRef.getExportLoudnessTarget();
    if (mixdownMaster.targetLufs < 0.0 && mixdownMaster.limiterCeilingDb >= 0.0f)
        mixdownMaster.limiterCeilingDb = value ("limiterCeiling", -1.0f);

    auto plan = std::make_shared<ArrangementExportPlan>();
    plan->clips = std::move (clips);
    plan->midiNotes = std::move (midiNotes);
    plan->midiExpression = std::move (midiExpression);
    plan->midiInstruments = std::move (midiInstruments);
    plan->midiAutomation = std::move (midiAutomation);
    plan->midiGains = midiGains;
    plan->midiBpm = midiBpm;
    plan->master = mixdownMaster;
    return plan;
}

void MainPluginEditor::exportArrangementMixdown (double targetBpm)
{
    auto plan = buildArrangementExportPlan ({}, targetBpm);
    if (plan->empty())
    {
        recordStatus.setText (
            juce::String::fromUTF8 ("Nothing to export  \xe2\x80\xa2  record, import, or arrange audio first"),
            juce::dontSendNotification);
        return;
    }

    auto chooser = std::make_shared<juce::FileChooser> (
        "Export final Songboard mix",
        juce::File::getSpecialLocation (
            juce::File::userMusicDirectory)
            .getChildFile (targetBpm > 0.0
                               ? "Songboard Final Mix " + juce::String (targetBpm, 1) + " BPM.wav"
                               : juce::String ("Songboard Final Mix.wav")),
        "*.wav");
    chooser->launchAsync (
        juce::FileBrowserComponent::saveMode
            | juce::FileBrowserComponent::canSelectFiles
            | juce::FileBrowserComponent::warnAboutOverwriting,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), chooser, targetBpm, plan]
        (const juce::FileChooser& fc) mutable
        {
            if (safe == nullptr) return;
            auto destination = fc.getResult();
            if (destination == juce::File()) return;
            safe->startArrangementExport (std::move (plan), destination.withFileExtension ("wav"), targetBpm, {});
        });
}

bool MainPluginEditor::exportArrangementMixdownTo (const juce::File& destination, double targetBpm,
                                                   const std::function<bool (int)>& laneFilter,
                                                   std::function<void (const ArrangementExportResult&)> onDone)
{
    auto plan = buildArrangementExportPlan (laneFilter, targetBpm);
    if (plan->empty()) return false;
    startArrangementExport (std::move (plan), destination, targetBpm, std::move (onDone));
    return true;
}

void MainPluginEditor::startArrangementExport (std::shared_ptr<ArrangementExportPlan> plan, juce::File destination,
                                               double targetBpm, std::function<void (const ArrangementExportResult&)> onDone)
{
    auto safe = juce::Component::SafePointer<MainPluginEditor> (this);
    safe->recordStatus.setText (
        targetBpm > 0.0 ? juce::String ("Rendering final mix at ") + juce::String (targetBpm, 1) + " BPM (key-locked stretch)..." : juce::String ("Rendering final mix..."),
        juce::dontSendNotification);
    bool assumedTempo = false;
    const double performedBpm = safe->arrangementPerformedBpm (assumedTempo);
    const juce::String tempoNote =
        targetBpm > 0.0
            ? juce::String::fromUTF8 ("  \xe2\x80\xa2  ") + juce::String (performedBpm, 1)
                  + " -> " + juce::String (targetBpm, 1) + " BPM, key-locked"
                  + (assumedTempo ? " (performed tempo assumed)" : "")
            : juce::String();
    auto loudness = std::make_shared<ArrangementMixdownJob::LoudnessReport>();
    auto* job = new ArrangementMixdownJob (
            destination,
            safe->processorRef.getRecordingSampleRate(),
            std::move (plan->clips),
            std::move (plan->midiNotes),
            plan->midiBpm,
            plan->midiGains,
            plan->master,
            [safe, tempoNote, retimed = targetBpm > 0.0, loudness, onDone] (bool ok, juce::File file, float peak)
            {
                if (onDone) onDone ({ ok, file, peak, loudness->integratedLufs, loudness->truePeakDb });
                if (safe == nullptr) return;
                if (ok && loudness->integratedLufs > -70.0)
                {
                    safe->recordStatus.setText ("Exported final mix: " + file.getFileName()
                        + juce::String::fromUTF8 ("  \xe2\x80\xa2  ") + juce::String (loudness->integratedLufs, 1) + " LUFS, "
                        + juce::String (loudness->truePeakDb, 1) + " dBTP" + tempoNote, juce::dontSendNotification);
                    if (! onDone) file.revealToUser();
                    return;
                }
                safe->recordStatus.setText (
                    ok
                        ? "Exported final mix: "
                              + file.getFileName()
                              + juce::String::fromUTF8 ("  \xe2\x80\xa2  peak ")
                              + juce::String (
                                  juce::Decibels::gainToDecibels (
                                      juce::jmax (
                                          peak, 1.0e-9f)),
                                  1)
                              + " dBFS" + tempoNote
                        : retimed ? juce::String ("Tempo re-export failed: a clip could not be stretched or written")
                                  : juce::String ("Final mix export failed"),
                    juce::dontSendNotification);
                if (ok && ! onDone) file.revealToUser();
            },0,false,std::move(plan->midiExpression),0,0,std::move(plan->midiInstruments),std::move(plan->midiAutomation));
    job->onLoudness = [loudness] (const ArrangementMixdownJob::LoudnessReport& r) { *loudness = r; };
    if (targetBpm > 0.0)
    {
        double ignored = 0.0; bool alsoAssumed = false;
        job->setTempoRetime (safe->exportTempoCurve (ignored, alsoAssumed), targetBpm);
        job->onRedriveProgress = [safe, targetBpm] (float p)
        {
            if (safe != nullptr)
                safe->recordStatus.setText ("Rendering from the source at " + juce::String (targetBpm, 1) + " BPM: "
                                            + juce::String (juce::roundToInt (100.0f * p)) + "%", juce::dontSendNotification);
        };
    }
    safe->uiWorkPool.addJob (job, true);
}

void MainPluginEditor::exportSessionPackage()
{
    auto chooser = std::make_shared<juce::FileChooser> (
        "Choose a folder for the Songboard session package",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory));
    chooser->launchAsync (
        juce::FileBrowserComponent::openMode
            | juce::FileBrowserComponent::canSelectDirectories,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), chooser]
        (const juce::FileChooser& fc)
        {
            if (safe == nullptr)
                return;
            const auto parent = fc.getResult();
            if (! parent.isDirectory())
                return;
            const auto stamp = juce::Time::getCurrentTime().formatted (
                "%Y-%m-%d_%H-%M-%S");
            const auto destination = parent.getChildFile (
                "Songboard Session " + stamp);

            juce::String manifest (
                "Sattari Songboard Source Manifest\n"
                "========================\n"
                "Source audio is copied into Media and recordings into Recordings.\n"
                "Session.stemdeck contains an exact package media map, so the folder "
                "can be moved and reopened without repairing paths.\n\n");
            std::vector<juce::File> sourceMedia;
            auto addUniqueSource = [&sourceMedia] (
                const juce::File& file)
            {
                if (file.existsAsFile()
                    && std::find (
                           sourceMedia.begin(), sourceMedia.end(), file)
                           == sourceMedia.end())
                    sourceMedia.push_back (file);
            };
            for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
            {
                const auto path = safe->processorRef.getDeckPath (deck);
                manifest << "Deck " << juce::String::charToString (
                    (juce_wchar) ('A' + deck)) << ": "
                         << (path.isNotEmpty() ? path : "(empty)")
                         << (path.isNotEmpty() && ! juce::File (path).existsAsFile()
                                 ? " [MISSING]" : "")
                         << "\n";
                if (path.isNotEmpty())
                    addUniqueSource (juce::File (path));
                for (int stem = 1;
                     stem < DeckPlayer::numStemLanes; ++stem)
                {
                    const auto stemPath =
                        safe->processorRef.getDeckStemPath (
                            deck, stem);
                    if (stemPath.isNotEmpty())
                        addUniqueSource (juce::File (stemPath));
                }
            }
            const auto& processorState =
                safe->processorRef.parameters().state;
            for (int pad = 0; pad < PadBank::numPads; ++pad)
            {
                const auto path = processorState.getProperty (
                    "pad" + juce::String (pad + 1) + "File")
                                      .toString();
                if (path.isNotEmpty())
                    addUniqueSource (juce::File (path));
            }
            for (const auto& lane : safe->arrangementView.getClips())
                for (const auto& clip : lane)
                    addUniqueSource (clip.file);

            std::vector<juce::File> recordings;
            auto addUnique = [&recordings] (const juce::File& file)
            {
                if (file.existsAsFile()
                    && std::find (recordings.begin(), recordings.end(), file)
                           == recordings.end())
                    recordings.push_back (file);
            };
            addUnique (safe->processorRef.getMasterRecordingTarget());
            addUnique (safe->processorRef.getMicRecordingTarget());
            addUnique (safe->processorRef.getLastPerformanceEventLogFile());
            addUnique (safe->processorRef.getLastArrangementFile());
            for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
            {
                addUnique (safe->processorRef.getLastDeckRecordingFile (deck));
                addUnique (
                    safe->processorRef.getLastDeckPrintedRecordingFile (deck));
            }

            std::vector<PackageFile> packageFiles;
            juce::StringArray usedRelativePaths;
            auto plan = [&packageFiles, &usedRelativePaths] (
                const std::vector<juce::File>& sources,
                const juce::String& folder)
            {
                for (const auto& source : sources)
                {
                    juce::String name = source.getFileName();
                    juce::String relative = folder + "/" + name;
                    for (int copy = 2;
                         usedRelativePaths.contains (relative); ++copy)
                    {
                        name = source.getFileNameWithoutExtension()
                               + "-" + juce::String (copy)
                               + source.getFileExtension();
                        relative = folder + "/" + name;
                    }
                    usedRelativePaths.add (relative);
                    packageFiles.push_back ({ source, relative });
                }
            };
            plan (sourceMedia, "Media");
            plan (recordings, "Recordings");

            auto projectState = safe->makeProjectState();
            juce::ValueTree mediaMap ("PACKAGE_MEDIA");
            for (const auto& item : packageFiles)
            {
                juce::ValueTree entry ("FILE");
                entry.setProperty (
                    "original", item.source.getFullPathName(), nullptr);
                entry.setProperty (
                    "relative", item.relativePath, nullptr);
                mediaMap.appendChild (entry, nullptr);
            }
            projectState.appendChild (mediaMap, nullptr);
            auto xml = projectState.createXml();
            if (xml == nullptr)
            {
                safe->recordStatus.setText ("Could not serialize the session",
                                            juce::dontSendNotification);
                return;
            }

            safe->recordStatus.setText ("Packaging session...",
                                        juce::dontSendNotification);
            safe->uiWorkPool.addJob (
                new SessionPackageJob (
                    destination, xml->toString(), std::move (manifest),
                    safe->buildDiagnosticsReport(),
                    std::move (packageFiles),
                    [safe] (bool ok, juce::File folder)
                    {
                        if (safe == nullptr)
                            return;
                        safe->recordStatus.setText (
                            ok ? "Exported session package: " + folder.getFileName()
                               : "Session package finished with copy errors",
                            juce::dontSendNotification);
                        if (ok)
                            folder.revealToUser();
                    }),
                true);
        });
}
