// MainPluginEditor — capture: record/stop, count-in, retrospective audio, takes, arrangement playback.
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

void MainPluginEditor::toggleRecording()
{
    if (processorRef.isMasterRecording())
    {
        const auto file = processorRef.stopMasterRecording();
        const auto arrangement = processorRef.getLastArrangementFile();
        auto savedMsg = file.existsAsFile()
                            ? "Saved: " + file.getFileName() + " + arrangement " + arrangement.getFileName()
                            : juce::String ("Recording stopped");

        // ── Live MIDI you played during the take -> piano roll, ready to edit ──
        // Captured in samples and converted to beats here, so the notes stay correct
        // if the tempo changes later (capture intent, not a baked rendering).
        std::vector<ArrangementRecorderView::MidiNote> capturedMidi;
        {
            const double bpm = (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load();
            const auto captured = processorRef.getCapturedMidiNotes (bpm);
            if (! captured.empty())
            {
                std::vector<PianoRollView::Note> notes;
                notes.reserve (captured.size());
                for (const auto& c : captured)
                {
                    notes.push_back ({ c.pitch, c.startBeats, c.lengthBeats, c.velocity, c.channel, c.releaseVelocity });
                    capturedMidi.push_back ({ c.pitch, c.startBeats,
                                              c.lengthBeats, c.velocity, c.channel, c.releaseVelocity });
                }

                pianoRoll.setBpm (bpm > 1.0 ? bpm : 120.0);
                pianoRoll.setNotes (std::move (notes));
                savedMsg += " - captured " + juce::String ((int) captured.size()) + " MIDI notes";
                if (processorRef.didMidiCaptureOverflow())
                    savedMsg += " (capture buffer full - some events dropped)";
            }
        }

        recordStatus.setText (savedMsg, juce::dontSendNotification);
        landTake ([&]
        {
        loadLastArrangementIntoView (savedMsg);

        // Armed arranger tracks turn Record into a non-destructive overdub. Keep
        // the freshly captured take in take history, then place its input/MIDI
        // material over the existing edit at the arranger cursor.
        if (pendingOverdubBase.isValid())
        {
            const auto capturedLanes = arrangementView.getClips();
            std::array<std::vector<ArrangementRecorderView::MidiClipData>,ArrangementRecorderView::numEditableLanes> capturedMidiClips;
            for(int lane=0;lane<ArrangementRecorderView::numEditableLanes;++lane)for(int index=0;index<arrangementView.numMidiClips(lane);++index)if(const auto* data=arrangementView.midiClipData(lane,index))capturedMidiClips[(size_t)lane].push_back(*data);
            arrangementView.fromState (pendingOverdubBase);
            int addedLayers = 0;
            for (int lane = 0; lane < arrangementView.getVisibleLanes(); ++lane)
            {
                const auto track = arrangementView.getTrackState (lane);
                if (! track.recordArmed) continue;
                if (track.type == ArrangementRecorderView::TrackType::Midi
                    && ! capturedMidi.empty())
                {
                    int sourceLane=lane;
                    if(track.inputRoute.startsWith("Channel "))sourceLane=track.inputRoute.fromFirstOccurrenceOf("Channel ",false,false).getIntValue()-1;
                    if(juce::isPositiveAndBelow(sourceLane,ArrangementRecorderView::numEditableLanes))for(auto data:capturedMidiClips[(size_t)sourceLane])
                    {if(data.usePrintedAudio&&data.printedFile.existsAsFile()){juce::StringArray source;source.add(data.printedFile.getFullPathName());arrangementView.importAudioFiles(lane,source,pendingOverdubStartSeconds);}const int clip=arrangementView.addMidiClip(lane,pendingOverdubStartSeconds);data.timelineStartSeconds+=pendingOverdubStartSeconds;arrangementView.setMidiClipData(lane,clip,std::move(data));++addedLayers;}
                }
                else if (track.type
                            == ArrangementRecorderView::TrackType::LiveInput
                         && track.inputRoute.startsWith ("Channel "))
                {
                    const int sourceLane = track.inputRoute
                        .fromFirstOccurrenceOf ("Channel ", false, false)
                        .getIntValue() - 1;
                    if (! juce::isPositiveAndBelow (
                            sourceLane, ArrangementRecorderView::numLanes))
                        continue;
                    juce::StringArray files;
                    for (const auto& clip : capturedLanes[(size_t) sourceLane])
                        if (clip.file.existsAsFile())
                            files.addIfNotAlreadyThere (
                                clip.file.getFullPathName());
                    if (! files.isEmpty()
                        && arrangementView.importAudioFiles (
                            lane, files, pendingOverdubStartSeconds))
                        ++addedLayers;
                }
            }
            pendingOverdubBase = {};
            pendingOverdubStartSeconds = 0.0;
            savedMsg += " - overdubbed " + juce::String (addedLayers)
                      + (addedLayers == 1 ? " armed track" : " armed tracks");
            recordStatus.setText (savedMsg, juce::dontSendNotification);
        }
        });
        // Recording is the handoff boundary: put the completed take directly in
        // front of the artist, ready to trim, arrange, mix, and export.
        selectPrimarySurface (PrimarySurface::arranger);
        return;
    }

    requestRecording (2);
}

void MainPluginEditor::requestRecording (int countInBars)
{
    if (processorRef.isMasterRecording())
        return;
    if (pendingRecordingStartMs > 0.0)
    {
        // A second press during the count-in calls it off.
        pendingRecordingStartMs = 0.0;
        pendingRecordingFile = juce::File();
        if (! restoreMetronomeAfterCountIn)
            processorRef.setMetronomeEnabled (false);
        recordStatus.setText ("Count-in cancelled", juce::dontSendNotification);
        return;
    }

    // No save sheet before a take (2026-12-19): asking where to save broke the
    // performance before anything was recorded. A take goes in Music/Songboard/Takes
    // under its date and time; export asks where the mix goes.
    const auto folder = juce::File::getSpecialLocation (juce::File::userMusicDirectory)
                            .getChildFile ("Songboard").getChildFile ("Takes");
    if (! folder.createDirectory())
    {
        recordStatus.setText ("Cannot record: could not make " + folder.getFullPathName(), juce::dontSendNotification);
        return;
    }
    // ASCII only in the pattern: Time::formatted never returns on some non-ASCII ones.
    const auto file = folder.getNonexistentChildFile (
        "Take " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S"), ".wav", false);

    if (! recordingPreflight (file))
        return;

    const int bars = juce::jlimit (0, 2, countInBars);
    if (bars > 0)
    {
        const double bpm = juce::jlimit (40.0, 240.0,
            (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
        const double countInMs = (double) bars * 4.0 * 60000.0 / bpm;
        pendingRecordingFile = file;
        pendingRecordingStartMs = juce::Time::getMillisecondCounterHiRes() + countInMs;
        restoreMetronomeAfterCountIn = processorRef.isMetronomeEnabled();
        processorRef.setMetronomeEnabled (true);
        recordStatus.setText (
            juce::String (bars) + "-bar count-in - take "
                + juce::String (processorRef.getCurrentTakeNumber() + 1)
                + " starts next. Press again to call it off.",
            juce::dontSendNotification);
        return;
    }
    startRecordingNow (file);
}

void MainPluginEditor::keepLastTwoMinutes()
{
    if (! processorRef.isRollingCaptureEnabled()) { keepRetrospectiveAudio(); return; }
    auto say = [this] (const juce::String& words) { recordStatus.setText (words, juce::dontSendNotification); };
    if (processorRef.isMasterRecording()) { say ("This take is being recorded already. Press Stop Rec to keep it."); return; }
    const auto folder = keepFolder != juce::File() ? keepFolder
        : juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("Songboard").getChildFile ("Takes");
    if (! folder.createDirectory()) { say ("Cannot keep it: could not make " + folder.getFullPathName()); return; }
    // ASCII only in the pattern: Time::formatted never returns on some non-ASCII ones.
    const auto file = folder.getNonexistentChildFile (
        "Kept " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H-%M-%S"), ".wav", false);
    if (! recordingPreflight (file)) return;
    say ("Keeping the last two minutes...");
    juce::Component::SafePointer<MainPluginEditor> safe (this);
    processorRef.keepRollingTakeAsync (file, 120.0, [safe] (juce::File kept, juce::String why)
    {
        if (safe == nullptr) return;
        if (kept == juce::File()) { safe->recordStatus.setText ("Not kept. " + why, juce::dontSendNotification); return; }
        // It replaces what is in Arrange as a new take does: the edit there stays in the
        // take list, and Undo brings it back. The screen does not change: the set is
        // probably still playing.
        if (safe->keepFolder == juce::File()) safe->createSessionSnapshot();
        safe->syncCurrentTakeToHistory();
        safe->beforeTake = safe->captureTakeState();
        const auto words = "Kept as " + kept.getFileNameWithoutExtension() + ". It is in Arrange, ready to edit.";
        safe->loadLastArrangementIntoView (words);
        safe->recordStatus.setText (words, juce::dontSendNotification);
    });
}

void MainPluginEditor::keepRetrospectiveAudio()
{
    const auto available = processorRef.getRetrospectiveSecondsAvailable();
    if (available < 0.25)
    {
        recordStatus.setText ("Keep Last is warming up - play audio, then try again",
                              juce::dontSendNotification);
        return;
    }

    const int seconds = juce::jlimit (1, 60, (int) std::floor (available));
    auto chooser = std::make_shared<juce::FileChooser> (
        "Keep the last " + juce::String (seconds) + " seconds",
        juce::File::getSpecialLocation (juce::File::userMusicDirectory)
            .getChildFile ("StemDeck-last-" + juce::String (seconds) + "s.wav"),
        "*.wav");
    chooser->launchAsync (juce::FileBrowserComponent::saveMode
                          | juce::FileBrowserComponent::canSelectFiles,
        [safe = juce::Component::SafePointer<MainPluginEditor> (this),
         chooser, seconds] (const juce::FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto file = fc.getResult();
            if (file.getFullPathName().isEmpty()) return;
            if (! file.hasFileExtension ("wav"))
                file = file.withFileExtension ("wav");

            safe->recordStatus.setText ("Saving the last " + juce::String (seconds)
                                            + " seconds...",
                                        juce::dontSendNotification);
            safe->uiWorkPool.addJob (
                std::function<juce::ThreadPoolJob::JobStatus()> (
                    [safe, file, seconds]() -> juce::ThreadPoolJob::JobStatus
                    {
                        if (safe == nullptr)
                            return juce::ThreadPoolJob::jobHasFinished;
                        juce::String error;
                        const bool ok = safe->processorRef.saveRetrospectiveAudio (
                            file, (double) seconds, error);
                        juce::MessageManager::callAsync ([safe, file, seconds, ok, error]
                        {
                            if (safe == nullptr) return;
                            safe->recordStatus.setText (
                                ok ? "Kept the last " + juce::String (seconds)
                                         + " seconds - " + file.getFileName()
                                   : "Keep Last failed - " + error,
                                juce::dontSendNotification);
                            if (! ok)
                                juce::AlertWindow::showMessageBoxAsync (
                                    juce::AlertWindow::WarningIcon,
                                    "Could Not Keep Audio", error);
                        });
                        return juce::ThreadPoolJob::jobHasFinished;
                    }));
        });
}

void MainPluginEditor::syncCurrentTakeToHistory()
{
    if (! arrangementView.hasArrangement()) return;
    const auto state = arrangementView.toState();
    if (juce::isPositiveAndBelow (selectedPerformanceTake,
                                  (int) performanceTakeHistory.size()))
        performanceTakeHistory[(size_t) selectedPerformanceTake] = state;
    else
    {
        performanceTakeHistory.push_back (state);
        selectedPerformanceTake = (int) performanceTakeHistory.size() - 1;
    }
}

void MainPluginEditor::appendCurrentTakeToHistory()
{
    if (! arrangementView.hasArrangement()) return;
    performanceTakeHistory.push_back (arrangementView.toState());
    selectedPerformanceTake = (int) performanceTakeHistory.size() - 1;
}

void MainPluginEditor::selectPerformanceTake (int delta)
{
    if (performanceTakeHistory.empty())
    {
        recordStatus.setText ("No alternate takes yet", juce::dontSendNotification);
        return;
    }
    const int wanted = juce::jlimit (
        0, (int) performanceTakeHistory.size() - 1,
        juce::jmax (0, selectedPerformanceTake) + delta);
    if (takeIsRunning()) { recordStatus.setText ("Takes can be switched once this one has stopped", juce::dontSendNotification); return; }
    syncCurrentTakeToHistory();
    if (wanted != selectedPerformanceTake) pushTakeStep ("Switch to take " + juce::String (wanted + 1), captureTakeState());
    selectedPerformanceTake = wanted;
    // Edits to the take being left stay in the history, behind the switch.
    replaceArrangement ([this] { arrangementView.fromState (performanceTakeHistory[(size_t) selectedPerformanceTake]); });
    recordStatus.setText ("Take " + juce::String (selectedPerformanceTake + 1)
                          + " of " + juce::String ((int) performanceTakeHistory.size()),
                          juce::dontSendNotification);
    refreshMixArrangement();
}

bool MainPluginEditor::recordingPreflight (const juce::File& destination)
{
    if (destination.existsAsFile() && destination.getSize() > 0)
    {
        recordStatus.setText ("Choose a new filename — the existing take is preserved.",
                              juce::dontSendNotification);
        return false;
    }
    const auto sampleRate = processorRef.getRecordingSampleRate();
    const auto blockSize = processorRef.getRecordingBlockSize();
    if (sampleRate <= 0.0 || blockSize <= 0)
    {
        recordStatus.setText (
            "Recording unavailable - check the audio device and try again",
            juce::dontSendNotification);
        juce::AlertWindow::showMessageBoxAsync (
            juce::AlertWindow::WarningIcon, "Audio Device Not Ready",
            "Songboard does not have a valid sample rate and buffer size. "
            "Reconnect or configure the audio device before recording.");
        return false;
    }

    auto volume = destination.getParentDirectory();
    if (! volume.isDirectory())
        volume = volume.getParentDirectory();
    // A normal four-deck take writes master + raw input + clean and printed deck
    // lanes (roughly 170 MB/min at 48 kHz/24-bit stereo). Require enough headroom
    // for a useful set rather than allowing a take that will fail after two minutes.
    constexpr juce::int64 minimumFreeBytes = 3LL * 1024LL * 1024LL * 1024LL;
    const auto freeBytes = volume.getBytesFreeOnVolume();
    if (freeBytes >= 0 && freeBytes < minimumFreeBytes)
    {
        recordStatus.setText (
            "Recording blocked - less than 3 GB free at the destination",
            juce::dontSendNotification);
        juce::AlertWindow::showMessageBoxAsync (
            juce::AlertWindow::WarningIcon, "Not Enough Recording Space",
            "Choose a destination with at least 3 GB free. Songboard preserves a "
            "master, raw input, clean editable channel sources, printed safety lanes, "
            "MIDI, and intent data during a take.");
        return false;
    }

    if (processorRef.getAudioCpuLoad() > 0.90f)
        recordStatus.setText (
            "High CPU before take - consider increasing the audio buffer",
            juce::dontSendNotification);
    return true;
}

void MainPluginEditor::startRecordingNow (const juce::File& file)
{
    // Recording replaces the editable arrangement view. Capture a recoverable
    // restore point before the destructive transition.
    createSessionSnapshot();
    syncCurrentTakeToHistory();
    const bool overdubbing = arrangementView.hasArrangement()
                          && arrangementView.hasArmedTracks();
    pendingOverdubBase = overdubbing ? arrangementView.toState()
                                     : juce::ValueTree();
    pendingOverdubStartSeconds = overdubbing ? arrangementCursorSeconds : 0.0;
    const bool started = processorRef.beginMasterRecording (file);
    recordStatus.setText (started ? "Recording: " + file.getFileName()
                                  : "Could not start recording", juce::dontSendNotification);
    if (! started)
    {
        pendingOverdubBase = {};
        return;
    }

    beforeTake = captureTakeState();
    if (! overdubbing)
        replaceArrangement ([this] { arrangementView.clearArrangement(); });
    revealRecordingButton.setEnabled (false);
    reloadIntoDecksButton.setEnabled (false);
    bounceEditsButton.setEnabled (false);
    arrangementView.setRecordingProgress (0.0, file.getFullPathName());
}

void MainPluginEditor::revealLastRecording()
{
    const auto masterRec = processorRef.getMasterRecordingTarget();
    const auto target = masterRec.existsAsFile() ? masterRec : processorRef.getLastArrangementFile();
    if (target.existsAsFile())
        target.revealToUser();
}

void MainPluginEditor::reloadLastRecordingIntoDecks()
{
    int loaded = 0;
    const auto& clips = arrangementView.getClips();
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        auto file = clips[(size_t) i].empty() ? juce::File() : clips[(size_t) i].front().file;
        if (! file.existsAsFile() || file.getSize() < 1024)
            file = processorRef.getLastDeckRecordingFile (i);
        if (! file.existsAsFile() || file.getSize() < 1024)
            continue;
        processorRef.loadDeckFileAsync (i, file);
        if (auto* wave = deckWaves[(size_t) i].get())
            wave->setFile (file);
        ++loaded;
    }
    recordStatus.setText (loaded > 0
                              ? "Reloaded " + juce::String (loaded) + " channel capture" + (loaded == 1 ? "" : "s") + " onto channels A to D"
                              : u8 ("No channel captures to reload \xe2\x80\x94 record a set first"),
                          juce::dontSendNotification);
}

void MainPluginEditor::toggleArrangementPlayback()
{
    if (processorRef.isArrangementPlaying())
    {
        processorRef.stopArrangement();
        recordStatus.setText ("Arrangement stopped", juce::dontSendNotification);
        return;
    }
    startArrangementPlayback();
}

void MainPluginEditor::startArrangementPlayback()
{
    // Clip gain remains a non-destructive region property; lane gain/mute/solo is
    // a separate live mixer layer so it can change during playback without rebuilding
    // the disk-backed schedule.
    for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
    {
        const float laneGain = arrangementView.laneAudible (lane)
                                 ? arrangementView.laneGainLinear (lane) : 0.0f;
        processorRef.setArrangementLaneGain (lane, laneGain);
        processorRef.setMidiLaneGain (lane, laneGain);
    }

    // Build clip specs from the editable source lanes. The printed master is normally
    // skipped because it is their sum, but it becomes the authoritative fallback when
    // no audible source clip survives (older captures and interrupted recordings can
    // legitimately contain only the safety master). This prevents a valid-looking
    // master-only take from playing silence.
    const auto& clips = arrangementView.getClips();
    std::vector<MainPluginProcessor::ArrangementClipSpec> specs;
    for (int lane = 0; lane < ArrangementRecorderView::numLanes; ++lane)
    {
        if (! arrangementView.laneAudible (lane)) continue;   // honour per-lane mute/solo
        for (const auto& clip : clips[(size_t) lane])
        {
            if (! clip.active || ! clip.file.existsAsFile() || clip.durationSeconds <= 0.0) continue;
            const double start = juce::jlimit (0.0, clip.durationSeconds, clip.trimStartSeconds);
            const double end   = juce::jlimit (start, clip.durationSeconds,
                                               clip.trimEndSeconds > 0.0 ? clip.trimEndSeconds : clip.durationSeconds);
            if (end - start < 0.02) continue;

            MainPluginProcessor::ArrangementClipSpec spec;
            spec.file                 = arrangementView.playedFile (lane, clip);   // a pitched row plays its re-render
            spec.timelineStartSeconds = clip.timelineStartSeconds;   // free-positioned
            spec.sourceStartSeconds   = start;
            spec.lengthSeconds        = end - start;
            spec.gain                 = juce::Decibels::decibelsToGain (clip.gainDb);
            spec.fadeInSeconds        = clip.fadeInSeconds;
            spec.fadeOutSeconds       = clip.fadeOutSeconds;
            spec.lane                 = lane;
            auto curves = arrangementView.automationForClip (lane, clip);
            spec.gainAutomation   = std::move (curves.gain);
            spec.lowAutomation    = std::move (curves.low);
            spec.midAutomation    = std::move (curves.mid);
            spec.highAutomation   = std::move (curves.high);
            spec.filterAutomation = std::move (curves.filter);
            spec.reverbAutomation = std::move (curves.reverb);
            spec.echoAutomation   = std::move (curves.echo);
            specs.push_back (spec);
        }
    }

    bool hasEditableMidi=false;for(int lane=0;lane<ArrangementRecorderView::numEditableLanes;++lane)hasEditableMidi|=arrangementView.laneAudible(lane)&&arrangementView.numMidiClips(lane)>0;
    bool usingPrintedMaster = false;
    if (!hasEditableMidi && specs.empty()
        && arrangementView.laneAudible (ArrangementRecorderView::masterLane))
    {
        for (const auto& clip : clips[(size_t) ArrangementRecorderView::masterLane])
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
            if (end - start < 0.02)
                continue;
            MainPluginProcessor::ArrangementClipSpec spec;
            spec.file = clip.file;
            spec.timelineStartSeconds = clip.timelineStartSeconds;
            spec.sourceStartSeconds = start;
            spec.lengthSeconds = end - start;
            spec.gain = juce::Decibels::decibelsToGain (clip.gainDb);
            spec.fadeInSeconds = clip.fadeInSeconds;
            spec.fadeOutSeconds = clip.fadeOutSeconds;
            spec.lane = ArrangementRecorderView::masterLane;
            specs.push_back (std::move (spec));
        }
        usingPrintedMaster = ! specs.empty();
    }

    // Piano-roll MIDI notes play through the built-in synth on the same transport.
    const double midiBpm = juce::jlimit (40.0, 240.0,
        (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());   // project tempo
    const double secsPerBeat = 60.0 / midiBpm;
    std::vector<MidiClipPlayer::SourceNote> midiNotes;
    std::vector<MidiClipPlayer::SourceExpression> midiExpression;
    std::vector<MidiClipPlayer::LaneInstrument> midiInstruments;
    std::vector<MidiClipPlayer::LaneAutomation> midiAutomation;
    double midiLenSec = 0.0;
    for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
    {
        if (! arrangementView.laneAudible (lane)) continue;   // mute/solo
        midiAutomation.push_back(arrangementView.midiLaneAutomation(lane));
        for (int ci = 0; ci < arrangementView.numMidiClips (lane); ++ci)
        {
            const double clipStartBeats = arrangementView.midiClipStart (lane, ci) / secsPerBeat;
            if(const auto* clip=arrangementView.midiClipData(lane,ci);clip&&!clip->active)continue;
            if(const auto* clip=arrangementView.midiClipData(lane,ci))
            {for(const auto& e:clip->expression)midiExpression.push_back({lane,clipStartBeats+e.timeBeats,e.status,e.data1,e.data2});if(clip->samplerFile!=juce::File{})midiInstruments.push_back({lane,clip->samplerFile,clip->rootNote,clip->oneShot});}
            for (const auto& n : arrangementView.midiClipNotes (lane, ci))
            {
                const double absStartBeats = clipStartBeats + n.startBeats;
                midiNotes.push_back ({ lane, n.pitch, absStartBeats, n.lengthBeats, n.velocity, n.channel, n.releaseVelocity });
                midiLenSec = juce::jmax (midiLenSec, (absStartBeats + n.lengthBeats) * secsPerBeat);
            }
        }
    }
    // Per-lane MIDI gain (true gain stage on each lane's synth, independent of velocity).
    for (int lane = 0; lane < ArrangementRecorderView::numEditableLanes; ++lane)
        processorRef.setMidiLaneGain (lane, arrangementView.laneGainLinear (lane));

    double audioLenSec = 0.0;
    for (const auto& s : specs)
        audioLenSec = juce::jmax (audioLenSec, s.timelineStartSeconds + s.lengthSeconds);

    if (specs.empty() && midiNotes.empty())
    {
        recordStatus.setText (u8 ("Nothing to play \xe2\x80\x94 record, drop a file, or draw notes first"), juce::dontSendNotification);
        return;
    }

    processorRef.setMidiSequence (midiNotes, midiExpression, midiBpm, midiInstruments, midiAutomation);
    processorRef.setMetronomeBpm (midiBpm);

    MainPluginProcessor::ArrangementMasterAutomationSpec masterAutomation;
    // The printed lane already contains the performed master processing. Reapplying
    // those curves would colour it twice and can clip an otherwise safe recording.
    if (! usingPrintedMaster)
    {
        const auto& capturedMaster = arrangementView.capturedMasterAutomation();
        masterAutomation.gainDb = capturedMaster.gainDb;
        masterAutomation.fxX = capturedMaster.fxX;
        masterAutomation.fxY = capturedMaster.fxY;
        masterAutomation.smartAmount = capturedMaster.smartAmount;
        masterAutomation.smartMode = capturedMaster.smartMode;
        masterAutomation.smartOn = capturedMaster.smartOn;
        masterAutomation.limiterCeilingDb = capturedMaster.limiterCeilingDb;
    }
    processorRef.buildAndStartArrangement (std::move (specs),
                                           juce::jmax (audioLenSec, midiLenSec),
                                           arrangementCursorSeconds,
                                           std::move (masterAutomation));
    processorRef.setArrangementLoop (arrangementLoopStart, arrangementLoopEnd, arrangementLoopEnabled);
    recordStatus.setText (u8 ("Playing arrangement\xe2\x80\xa6"), juce::dontSendNotification);
}

void MainPluginEditor::openPianoRollForClip (int lane, int clip)
{
    if (! juce::isPositiveAndBelow (lane, ArrangementRecorderView::numEditableLanes)) lane = 0;
    if (! juce::isPositiveAndBelow (clip, arrangementView.numMidiClips (lane)))
        clip = arrangementView.numMidiClips (lane) > 0 ? 0 : arrangementView.addMidiClip (lane, arrangementCursorSeconds);
    pianoRollLane = lane;
    pianoRollClip = clip;

    std::vector<PianoRollView::Note> notes;
    for (const auto& n : arrangementView.midiClipNotes (lane, clip))
        notes.push_back ({ n.pitch, n.startBeats, n.lengthBeats, n.velocity, n.channel, n.releaseVelocity });
    pianoRoll.setNotes (std::move (notes));

    mixerButton.setToggleState (false, juce::dontSendNotification);
    fadeOverlay (mixerView, false);
    setSessionVisible (false);
    pianoRollButton.setToggleState (true, juce::dontSendNotification);
    fadeOverlay (pianoRoll, true);
    pianoRoll.toFront (true);
}
