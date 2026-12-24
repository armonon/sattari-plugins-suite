// MainPluginEditor — automix and the UI timer.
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

void MainPluginEditor::startAutomix()
{
    auto isPlaying = [this] (int d) {
        auto* p = processorRef.parameters().getRawParameterValue (deckPrefix (d) + "Play");
        return p != nullptr && p->load() > 0.5f;
    };
    auto hasAudio = [this] (int d) { return processorRef.getDeckPath (d).isNotEmpty(); };

    // Outgoing = the first playing deck with a track; incoming = the next loaded,
    // not-yet-playing deck.
    int outDeck = -1, inDeck = -1;
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        if (isPlaying (d) && hasAudio (d)) { outDeck = d; break; }
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        if (d != outDeck && hasAudio (d) && ! isPlaying (d)) { inDeck = d; break; }

    if (outDeck < 0 || inDeck < 0)
    {
        automixStatusLabel.setText ("AUTO needs one channel playing and a second one loaded",
                                    juce::dontSendNotification);
        return;
    }

    const auto plan = processorRef.beginAutomix (outDeck, inDeck);
    if (! plan.valid)
    {
        automixStatusLabel.setText ("AUTO: not enough phrase structure to mix", juce::dontSendNotification);
        return;
    }

    const double bpm = juce::jmax (60.0, (double) processorRef.getDeckActiveAnalysis (outDeck).detectedBpm);
    automixDurationMs = (double) plan.lengthBeats * 60000.0 / bpm;
    automixOutDeck    = outDeck;
    automixCfFrom     = processorRef.parameters().getRawParameterValue ("crossfader")->load();
    automixCfTo       = MainPluginProcessor::automixCrossfaderTo();   // ramp toward the incoming (B/right) bus
    automixStartMs    = juce::Time::getMillisecondCounter();
    automixRamping    = true;
    automixStatusLabel.setText (plan.description, juce::dontSendNotification);
}

void MainPluginEditor::updateAutomixRamp()
{
    if (! automixRamping)
        return;

    // Mirror the processor's sample-clocked transition into the visible/recorded
    // parameter. Wall-clock timing drifted under UI load and could snap backward.
    const double t = processorRef.isAutomixRuntimeActive()
                   ? processorRef.getAutomixRuntimeProgress() : 1.0;
    const float cf = automixCfFrom + (automixCfTo - automixCfFrom) * (float) t;
    if (auto* p = processorRef.parameters().getParameter ("crossfader"))
        p->setValueNotifyingHost (cf);

    if (t >= 1.0)
    {
        automixRamping = false;
        // Stop the outgoing deck once fully faded out.
        if (automixOutDeck >= 0)
            if (auto* p = processorRef.parameters().getParameter (deckPrefix (automixOutDeck) + "Play"))
                p->setValueNotifyingHost (0.0f);
        processorRef.cancelAutomixRuntime();
        automixOutDeck = -1;
        automixStatusLabel.setText ("AUTO: mix complete", juce::dontSendNotification);
    }
}

void MainPluginEditor::timerCallback()
{
    ++uiTimerTick;
    holdRestoredGrids();
    const double heartbeatNowMs = juce::Time::getMillisecondCounterHiRes();
    const auto audioBlocks = processorRef.getProcessedAudioBlockCount();
    if (audioBlocks != lastAudioBlockCount)
    {
        lastAudioBlockCount = audioBlocks;
        lastAudioHeartbeatMs = heartbeatNowMs;
        audioHeartbeatSeen = true;
    }
    const bool callbackNowHealthy = audioHeartbeatSeen
                                 && heartbeatNowMs - lastAudioHeartbeatMs < 1500.0;
    if (callbackNowHealthy != audioCallbackHealthy)
    {
        audioCallbackHealthy = callbackNowHealthy;
    }
    if (uiTimerTick % 3 == 0)
    {
        // A plug-in editor may open while its host transport is idle and before
        // the first callback. Do not mistake "not started yet" for a device loss;
        // once a heartbeat has been observed, disappearance is actionable.
        const auto decision = processorRef.evaluateEmergencyContinuity (
            ! audioHeartbeatSeen || callbackNowHealthy);
        if (decision.engageSafeMode || decision.pluginDryFallback)
            recordStatus.setText (decision.reason, juce::dontSendNotification);
    }
    {
        const auto state = processorRef.getLiveLooperState();
        const bool active = state == stemdeck::LiveLooper::State::armed
                         || state == stemdeck::LiveLooper::State::recording
                         || state == stemdeck::LiveLooper::State::playing
                         || state == stemdeck::LiveLooper::State::overdubbing;
        const auto text = active ? juce::String::fromUTF8 ("Flow \xe2\x80\xa2 Loop") : "Flow";
        if (performanceFlowButton.getButtonText() != text)
            performanceFlowButton.setButtonText (text);
        performanceFlowButton.setToggleState (active, juce::dontSendNotification);
    }
    if (onboardingPending && recoveryDecisionMade && uiTimerTick >= 18)
    {
        onboardingPending = false;
        showOnboarding (false);
    }
    const bool underPressure = processorRef.getAudioCpuLoad() > 0.85f;
    monitorMonoButton.setToggleState (processorRef.isMasterMonitorMono(),
                                      juce::dontSendNotification);
    monitorDimButton.setToggleState (processorRef.isMasterMonitorDim(),
                                     juce::dontSendNotification);
    monitorMuteButton.setToggleState (processorRef.isMasterMonitorMute(),
                                      juce::dontSendNotification);
    if (underPressure != cpuPressureMode)
    {
        cpuPressureMode = underPressure;
        recordStatus.setText (
            underPressure
                ? "Performance protection - reducing visual refresh while CPU is high"
                : "Performance protection cleared - full visual refresh restored",
            juce::dontSendNotification);
    }
    // An empty, stopped set has no meters or playheads to animate. Running this
    // large software-rendered surface at live cadence in that state wasted a
    // sizeable fraction of a core. Wake back to performance cadence immediately
    // when audio, transport, recording, count-in, or Automix becomes active.
    bool visualActivity = processorRef.isMasterRecording()
                       || processorRef.isArrangementPlaying()
                       || pendingRecordingStartMs > 0.0
                       || automixRamping
                       || juce::jmax (processorRef.getMasterPeak (0),
                                      processorRef.getMasterPeak (1)) > 0.0015f;
    for (int i = 0; ! visualActivity && i < MainPluginProcessor::numDecks; ++i)
        visualActivity = processorRef.parameters()
            .getRawParameterValue (deckPrefix (i) + "Play")->load() > 0.5f;
    const int wantedTimerHz = underPressure ? 5 : (visualActivity ? 10 : 2);
    if (wantedTimerHz != currentUiTimerHz)
    {
        currentUiTimerHz = wantedTimerHz;
        startTimerHz (currentUiTimerHz);
    }
    // By the clock, not by ticks: the timer slows to 2 Hz when idle, which made this 75 s.
    if (const auto now = juce::Time::getMillisecondCounter(); now - lastAutosaveMs >= 15000)
    {
        lastAutosaveMs = now;
        scheduleRecoveryAutosave();
    }
    if (processorRef.isIntentCaptureActive())
        processorRef.pollHostedPluginParameterChanges();
    if (sessionView.isVisible() && (! cpuPressureMode || uiTimerTick % 3 == 0))
        sessionView.tick();
    if (mixerView.isVisible() && (! cpuPressureMode || uiTimerTick % 3 == 0))
        refreshMixer();
    refreshMasterPages();
    if (uiTimerTick % 30 == 0 && processorRef.isTempoLinkEnabled()) shareDeviceDelay();   // the device may have changed
    refreshTrackTools();
    refreshSourcePage();
    refreshExportPage();

    if (pendingRecordingStartMs > 0.0)
    {
        const double now = juce::Time::getMillisecondCounterHiRes();
        if (now >= pendingRecordingStartMs)
        {
            const auto file = pendingRecordingFile;
            pendingRecordingFile = juce::File();
            pendingRecordingStartMs = 0.0;
            startRecordingNow (file);
            if (! restoreMetronomeAfterCountIn)
                processorRef.setMetronomeEnabled (false);
        }
        else
        {
            const double bpm = juce::jlimit (40.0, 240.0,
                (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
            const double beatsLeft = (pendingRecordingStartMs - now) * bpm / 60000.0;
            recordStatus.setText ("Count-in: " + juce::String ((int) std::ceil (beatsLeft))
                                  + " beats", juce::dontSendNotification);
        }
    }

    updateAutomixRamp();
    safeModeButton.setToggleState (processorRef.isPerformanceSafeMode(),
                                   juce::dontSendNotification);
    if (mixArrangeView.isVisible()) refreshMixArrangement();   // live mix-timeline
    const bool performSurfaceActive = ! pianoRollButton.getToggleState()
                                   && ! mixerButton.getToggleState()
                                   && ! sessionButton.getToggleState()
                                   && ! pianoRoll.isVisible()
                                   && ! libraryVisible && ! browserVisible;
    const bool deckUiVisible = performSurfaceActive && (std::any_of (
        deckPanelBounds.begin(), deckPanelBounds.end(), [] (const auto& bounds) { return ! bounds.isEmpty(); })
        || std::any_of (deckCollapsedBounds.begin(), deckCollapsedBounds.end(),
                        [] (const auto& bounds) { return ! bounds.isEmpty(); }));
    if (deckUiVisible)
        refreshDeckStrips();                                    // per-deck control strips
    bool relayout = false;
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        const int loaded = deckHasContent (i) ? 1 : 0;
        if (deckDimState[(size_t) i] != loaded)
        {
            deckDimState[(size_t) i] = loaded;
            // Loaded<->empty flips the waveform region, the docked knobs AND the
            // column width (an idle channel is a narrow drop target), so this needs
            // a full relayout — which re-applies the control weights on its way out.
            relayout = true;
        }
    }
    // Pads strip collapses/expands when the first pad is loaded or the last cleared.
    bool anyPad = false;
    for (int i = 0; i < PadBank::numPads; ++i)
        if (processorRef.getPadPath (i).isNotEmpty()) { anyPad = true; break; }
    if (padsCollapsed == anyPad) relayout = true;   // state disagrees with last layout

    bool widthGeometryChanged = false;
    for (int i = 0; i < processorRef.getNumChannels(); ++i)
    {
        const int beforePixels = (int) std::round (deckWidthCurrent[(size_t) i]);
        const float delta = deckWidthTarget[(size_t) i] - deckWidthCurrent[(size_t) i];
        if (std::abs (delta) <= 0.5f)
        {
            deckWidthCurrent[(size_t) i] = deckWidthTarget[(size_t) i];
        }
        else
        {
            // ~220 ms interruptible expansion at the editor's UI timer cadence.
            deckWidthCurrent[(size_t) i] += delta * 0.28f;
        }
        widthGeometryChanged = widthGeometryChanged
                            || beforePixels != (int) std::round (deckWidthCurrent[(size_t) i]);
    }
    if (relayout || widthGeometryChanged)
    {
        resized();
        // Deck frames, headers, tab wells and separators are parent-painted from
        // the geometry updated by resized(). Moving only the child controls leaves
        // those old pixels behind, producing repeated cards/faders during focus
        // animation. Repaint the complete surface for the few transition frames.
        repaint();
    }
    refreshChannelBoard();
    serviceStemPrints();
    refreshBlocksArrange();
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)    // two-zone waveform (§2)
    {
        auto* region = deckWaveRegions[(size_t) i].get();
        // The board draws from the same peaks while the region itself is hidden.
        const bool onBoard = (blocksView.isVisible() || channelPage.isVisible()) && deckHasContent (i);
        if (region == nullptr || (! region->isVisible() && ! onBoard)) continue;
        // Reload peaks when the deck's content changes (also picks up stems that
        // finish separating a moment after the full mix loads).
        const juce::String sig = processorRef.getDeckPath (i) + "|" + juce::String (deckHasWholeStems (i) ? 1 : 0);
        const int h = sig.hashCode();
        if (waveDataState[(size_t) i] != h
            && (! cpuPressureMode || uiTimerTick % 3 == 0))
        {
            waveDataState[(size_t) i] = h;
            refreshDeckWaveData (i);
        }
        // Live playhead.
        const double total = processorRef.getDeckTotalSeconds (i);
        region->setPlayheadNorm (total > 0 ? (float) (processorRef.getDeckPlayheadSeconds (i) / total) : 0.0f);

        // Stem switch state (event-owned; the region only mirrors it) and which
        // separator the knobs are driving. Column order VOX/DRM/BAS/OTH maps to
        // processor stems 3/0/1/2.
        constexpr std::array<int, 4> colToStem {{ 3, 0, 1, 2 }};
        for (int col = 0; col < 4; ++col)
        {
            region->setStemMuted  (col, processorRef.isStemMuted  (i, colToStem[(size_t) col]));
            region->setStemSoloed (col, processorRef.isStemSoloed (i, colToStem[(size_t) col]));
        }
        if (uiTimerTick % 6 == 0)
        {
            using RS = MainPluginProcessor::StemReadinessState;
            using Src = stemdeck::WaveformRegion::StemSource;
            const auto readiness = processorRef.getDeckStemReadiness (i);
            if (readiness.hasStemAudio && ! readiness.canPrepare && readiness.progress < 0.999f)
                region->setStemSource (Src::live);   // quick stems only: nothing is being prepared
            else switch (readiness.state)
            {
                case RS::ready:     region->setStemSource (Src::neural); break;
                case RS::preparing:
                case RS::partial:
                case RS::buffering: region->setStemSource (Src::preparing, readiness.progress); break;
                case RS::empty:     region->setStemSource (Src::none); break;
                case RS::original:
                case RS::unavailable:
                    region->setStemSource (readiness.sourcePlayable ? Src::live : Src::none); break;
            }
        }
    }
    {   // 3.1 Master button names the outcome (target LUFS from the adjacent selector).
        const int mode = aiMasterMode.getSelectedId();
        const char* tgt = mode == 2 ? "-9" : (mode == 3 ? "-16" : "-14");
        const juce::String want = juce::String ("Master ") + tgt;
        if (aiMasterButton.getButtonText() != want) aiMasterButton.setButtonText (want);
    }
    {   // 2.1 SCOPE recedes when there's no signal instead of shouting "-inf dB".
        const bool sig = juce::jmax (processorRef.getMasterPeak (0), processorRef.getMasterPeak (1)) > 0.0015f;
        const float a = sig ? 1.0f : 0.45f;
        if (std::abs (mixerPanel.getAlpha() - a) > 0.01f) mixerPanel.setAlpha (a);
    }
    {   // Keep the BEAT SYNC pill reflecting the real beatSync state.
        const bool bs = processorRef.parameters().getRawParameterValue ("beatSync")->load() > 0.5f;
        if (syncBpmButton.getToggleState() != bs) syncBpmButton.setToggleState (bs, juce::dontSendNotification);
    }
    {   // Scene occupancy may change through project restore or another editor.
        for (int scene = 0; scene < MainPluginProcessor::numPerformanceScenes; ++scene)
        {
            const bool stored = processorRef.hasPerformanceScene (scene);
            auto& button = sceneButtons[(size_t) scene];
            if (button.getToggleState() != stored)
                button.setToggleState (stored, juce::dontSendNotification);
        }
    }

    // ── Motion: repaint decaying pad flashes ────────────────────────────────
    {
        const double nowMs = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < PadBank::numPads; ++i)
            if (padFlashMs[(size_t) i] > 0.0 && nowMs - padFlashMs[(size_t) i] < 360.0)
                repaint (pads[(size_t) i].trigger.getBounds().expanded (8));
    }

    // MIDI learn feedback — reflect bindings as they happen.
    {
        auto& midi = processorRef.getMidiMapping();
        if (auto res = midi.pollLearnResult(); res.valid)
        {
            const auto name = res.isCc ? midi.ccName (res.targetIdx) : midi.noteName (res.targetIdx);
            libraryMetaLabel.setText ((res.isCc ? "Mapped CC " : "Mapped Note ")
                                      + juce::String (res.controller)
                                      + (res.midiChannel > 0
                                            ? " / Ch " + juce::String (res.midiChannel)
                                            : juce::String())
                                      + u8 ("  \xe2\x86\x92  ") + name,
                                      juce::dontSendNotification);
        }
        const auto midiLabel = midi.isLearning() ? u8 ("Learn\xe2\x80\xa6") : juce::String ("MIDI");
        const auto midiColour = midi.isLearning()
                                  ? stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.55f)
                                  : stemdeck::tokens::c (stemdeck::tokens::bgControl);
        if (midiLearnButton.getButtonText() != midiLabel)
            midiLearnButton.setButtonText (midiLabel);
        if (midiLearnButton.findColour (juce::TextButton::buttonColourId) != midiColour)
            midiLearnButton.setColour (juce::TextButton::buttonColourId, midiColour);
    }

    // Live input meters / instrument activity on the per-type strips.
    if (deckUiVisible && (! cpuPressureMode || uiTimerTick % 3 == 0))
        refreshChannelStrips();

    // The processor already limits the heavy FFT to roughly once per second.
    // Polling that scheduler at 4 Hz is ample and avoids repeated parameter/tree
    // walks on every 20 Hz visual frame while Live Key is disabled or idle.
    if ((uiTimerTick % 3) == 0)
        processorRef.refreshLiveKeyAnalysis();
    auto snapshot = processorRef.getTransportSnapshot();
    tempoLabel.setText (juce::String (snapshot.bpm, 1) + (snapshot.hostPlaying ? u8 ("  \xe2\x96\xb6") : u8 ("  \xe2\x97\xbc")),
                        juce::dontSendNotification);
    const auto masterDeckLabel =
        "Tempo Lead " + juce::String::charToString ((juce_wchar) ('A' + masterDeckIndex));
    if (masterDeckButton.getButtonText() != masterDeckLabel)
        masterDeckButton.setButtonText (masterDeckLabel);
    const bool inHost = processorRef.wrapperType != juce::AudioProcessor::wrapperType_Standalone
                     && processorRef.wrapperType != juce::AudioProcessor::wrapperType_Undefined;
    const juce::String hostSyncLabel = inHost ? "Host" : "Internal";
    if (hostSync.getButtonText() != hostSyncLabel)
        hostSync.setButtonText (hostSyncLabel);
    bool everyKeyLocked = true;
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        everyKeyLocked = everyKeyLocked
                      && processorRef.parameters().getRawParameterValue (deckPrefix (d) + "KeyLock")->load() > 0.5f;
    keyLockAllButton.setToggleState (everyKeyLocked, juce::dontSendNotification);
    masterKeyLockButton.setToggleState (everyKeyLocked, juce::dontSendNotification);
    pluginHostStatus.setText (processorRef.getPluginHostStatus(), juce::dontSendNotification);
    const bool recording = processorRef.isMasterRecording();
    arrRecordButton.setToggleState (recording, juce::dontSendNotification);
    const juce::String recordLabel = recording ? juce::String ("Stop recording") : juce::String ("Record");
    if (arrRecordButton.getButtonText() != recordLabel)
        arrRecordButton.setButtonText (recordLabel);
    // State is red, action is explicit, and accessible name matches the action.
    topKeepButton.setEnabled (! recording && processorRef.getRollingSecondsAvailable() >= 1.0);
    topRecordButton.setLabel (recording ? "Stop Rec" : "Record");
    topRecordButton.setName (recording ? "Stop recording" : "Record performance");
    arrRecordButton.setTitle (recording ? "Stop recording and keep the take" : "Record performance");
    arrRecordButton.setTooltip (recording ? "Stop recording and keep the take" : "Record your performance into the arrangement");

    // Persistent recording/system-health model. Every field is sourced from the
    // corresponding engine or recorder; no badge is driven by showcase/demo state.
    {
        stemdeck::RecordingHealthBar::State hs;
        hs.recording = recording;
        const auto samples = processorRef.getRecordedSamples();
        const auto sr = processorRef.getRecordingSampleRate();
        hs.elapsedSeconds = sr > 0.0 ? (double) samples / sr : 0.0;
        hs.bpm = juce::jlimit (40.0, 240.0,
            (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
        hs.takeNumber = juce::jmax (1, processorRef.getCurrentTakeNumber()
                                           + (recording ? 0 : 1));
        hs.barNumber = (int) std::floor (hs.elapsedSeconds * hs.bpm / 240.0) + 1;
        hs.captureCoverage = processorRef.getIntentCaptureCoverage();
        hs.captureTarget = processorRef.getIntentCaptureTargetCount();
        hs.captureEvents = processorRef.getIntentCaptureEventCount();
        hs.channelCount = juce::jmin (stemdeck::RecordingHealthBar::kMaxChannels,
                                     processorRef.getNumChannels());
        const bool captureWriting = recording && processorRef.isIntentCaptureActive();
        for (int i = 0; i < hs.channelCount; ++i)
        {
            auto& ch = hs.channels[(size_t) i];
            const auto type = processorRef.getChannelType (i);
            ch.label = type == ChannelType::input ? "IN"
                     : type == ChannelType::midiInstrument ? "M"
                     : juce::String::charToString ((juce_wchar) ('A' + i));
            ch.accent = deckAccent (i);
            ch.armed = true;
            ch.writing = captureWriting;
        }
        hs.integratedLufs = processorRef.getLiveIntegratedLufs();
        hs.limiterGrDb = processorRef.getLimiterGrDb();
        hs.peakDb = processorRef.getLivePeakDb();
        hs.bufferMs = sr > 0.0 ? 1000.0 * processorRef.getRecordingBlockSize() / sr : 0.0;
        hs.droppedBuffers = processorRef.getDroppedBufferCount();
        hs.droppedEvents = processorRef.getDroppedCaptureEventCount();
        hs.cpuLoad = processorRef.getAudioCpuLoad();
        hs.midiLinked = processorRef.hasMidiBindings();
        hs.countInBars = recordingHealthBar.getState().countInBars;

        if ((healthRefreshTick++ % 30) == 0)
        {
            auto volume = processorRef.getMasterRecordingTarget().getParentDirectory();
            if (volume == juce::File())
                volume = juce::File::getSpecialLocation (juce::File::userMusicDirectory);
            const auto freeBytes = volume.getBytesFreeOnVolume();
            // Master + mic, one printed file per channel, and a clean source per
            // track deck. The previous fixed deck-count estimate omitted prints.
            const int recordingFiles = 2 + processorRef.getNumChannels()
                                         + processorRef.getNumTrackDecks();
            const double bytesPerSecond = juce::jmax (1.0, sr) * 2.0 * 3.0
                                        * (double) recordingFiles;
            cachedDiskMinutes = freeBytes > 0
                              ? (int) ((double) freeBytes / bytesPerSecond / 60.0) : -1;
        }
        hs.diskMinutes = cachedDiskMinutes;
        recordingHealthBar.setState (std::move (hs));
    }

    // Feed the live master-output scope + refresh the console channel meters.
    mixerPanel.pushLevel (processorRef.getMasterPeak (0), processorRef.getMasterPeak (1));
    if (deckUiVisible && visualActivity)
        for (const auto& mb : deckMeterBounds)
            if (! mb.isEmpty())
                repaint (mb);

    // DECKS nav chip reads active when no overlay view is open.
    navDecksButton.setToggleState (! pianoRollButton.getToggleState()
                                     && ! sessionButton.getToggleState()
                                     && ! pianoRoll.isVisible()
                                     && ! libraryVisible && ! browserVisible,
                                   juce::dontSendNotification);

    // Newly-loaded deck files pick up imported Rekordbox cues automatically.
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        const auto path = processorRef.getDeckPath (d);
        if (path != lastCuePaths[(size_t) d])
        {
            lastCuePaths[(size_t) d] = path;
            applyImportedCues (d);
        }
    }

    {
        // Project tempo (MASTER BPM) drives the arrangement grid + the piano roll.
        const auto bpm = juce::jlimit (40.0, 240.0, (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
        // Keep the arranger's lane count tied to the real channel count, so adding
        // or removing a channel is reflected on both surfaces.
        static constexpr std::array<double, 6> grids { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };
        const int gridIndex = juce::jlimit (0, (int) grids.size() - 1, arrGrid.getSelectedItemIndex());
        if (arrangementView.isVisible())
        {
            arrangementView.ensureVisibleLanes (processorRef.getNumChannels());
            arrangementView.setSnap (snapToggleButton.getToggleState(), grids[(size_t) gridIndex], bpm);
        }
        if (pianoRoll.isVisible())
            pianoRoll.setBpm (bpm);
    }

    // Push live playback state into each deck's waveform display so the playhead
    // line + play/pause glyph track the actual deck transport in real time.
    bool deckPlayChanged = false;
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        const bool playing = processorRef.parameters().getRawParameterValue (deckPrefix (i) + "Play")->load() > 0.5f;
        if (auto* wave = deckWaves[(size_t) i].get(); wave != nullptr && wave->isVisible())
            wave->setPlaybackState (processorRef.getDeckPlayheadSeconds (i),
                                    processorRef.getDeckTotalSeconds (i),
                                    playing);
        if (auto* region = deckWaveRegions[(size_t) i].get(); region != nullptr && region->isVisible())
        {
            const int revision = processorRef.getDeckWarpMarkerRevision (i);
            if (revision != lastWarpMarkerRevision[(size_t) i])
            {
                lastWarpMarkerRevision[(size_t) i] = revision;
                std::vector<stemdeck::WaveformRegion::WarpMarkerView> markers;
                const double total = processorRef.getDeckTotalSeconds (i);
                if (total > 0.0)
                    for (const auto& marker : processorRef.getDeckUserWarpMarkers (i))
                        markers.push_back ({ marker.id,
                            (float) juce::jlimit (0.0, 1.0,
                                                 marker.sourceSeconds / total),
                            marker.projectBeat });
                region->setWarpMarkers (std::move (markers));
            }
        }
        if (playing != lastDeckPlayingUI[(size_t) i])
        {
            // Play/stop icon follows the toggle state (PlayIconLookAndFeel), no text.
            deckControls[(size_t) i].play.repaint();
            // Auto-follow: the last deck to START playing becomes the sync master.
            if (playing)
                setMasterDeck (i);
            lastDeckPlayingUI[(size_t) i] = playing;
            deckPlayChanged = true;
        }
    }
    if (deckPlayChanged)
    {
        // Universal transport follows the fleet: STOP ALL (square) if anything plays,
        // else PLAY ALL (triangle). ToolButton self-paints the active/red-cyan state.
        bool anyPlaying = false;
        for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
            anyPlaying = anyPlaying || lastDeckPlayingUI[(size_t) i];
        masterPlayButton.setIcon (anyPlaying ? stemdeck::ToolIcon::stop : stemdeck::ToolIcon::play);
        masterPlayButton.setLabel (anyPlaying ? "Stop All" : "Play All");
        repaint();   // refresh the deck-card active glow
    }

    if (arrangementView.isVisible())
    {
        refreshUndoControls();

        // Arrangement transport feedback: moving playhead + button state.
        const bool arrPlaying = processorRef.isArrangementPlaying();
        arrangementView.setPlaybackPosition (processorRef.getArrangementPositionSeconds(), arrPlaying);
        playArrButton.setToggleState (arrPlaying, juce::dontSendNotification);
        playArrButton.setButtonText (arrPlaying ? u8 ("\xe2\x96\xa0") : u8 ("\xe2\x96\xb6"));   // ■ / ▶
        if (recording)
        {
            const auto samples = processorRef.getRecordedSamples();
            const auto sr = processorRef.getRecordingSampleRate();
            const double seconds = sr > 0.0 ? (double) samples / sr : 0.0;
            arrangementView.setRecordingProgress (seconds, processorRef.getMasterRecordingTarget().getFullPathName());
        }
        else if (! arrangementView.hasArrangement())
        {
            arrangementView.setIdle ("Hit Record to capture your set across every channel lane.");
        }
    }

    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        if (! deckUiVisible)
            continue;
        // Update slip button visual state
        updateSlipButtonState (i);

        // Beat roll: auto-release after one loop cycle if loopRollActive
        auto& dc = deckControls[(size_t) i];
        if (dc.loopRollActive && ! processorRef.isDeckLoopActive (i))
        {
            dc.loopRollActive = false;
            for (auto& b : dc.beatRollBtns)
                b.setToggleState (false, juce::dontSendNotification);
        }

        deckControls[(size_t) i].keyInfo.setText (processorRef.getDeckKeyInfo (i) + u8 (" \xe2\x80\xa2 ") + processorRef.getDeckTimePitchStatus (i) + u8 (" \xe2\x80\xa2 ") + processorRef.getDeckBeatSyncStatus (i),
                                                   juce::dontSendNotification);
        deckControls[(size_t) i].stemStatus.setText (processorRef.getDeckStemProviderStatus (i), juce::dontSendNotification);
        const float splitProgress = processorRef.getDeckStemSeparationProgress (i);
        const bool splitting = processorRef.getDeckStemReadiness (i).working;
        const auto previewStem = processorRef.deckAt (i).getStemAudio (DeckPlayer::drumsStem);
        const bool livePreview = previewStem && previewStem->progressive;
        deckControls[(size_t) i].aiStems.setButtonText (
            splitting ? juce::String (livePreview ? "LIVE " : "CANCEL ") + juce::String ((int) std::round (splitProgress * 100.0f)) + "%"
                      : livePreview ? "STEM PREVIEW"
                      : processorRef.deckHasNeuralStems (i) ? "STEMS READY" : "RETRY STEMS");
        deckControls[(size_t) i].aiStems.setTooltip (
            splitting ? "Stems respond in prepared regions; unprepared positions play the original. Click to cancel all pending preparation."
                      : "Songs separate automatically on load. Retry preparation if it failed or was cancelled.");

        const auto path = processorRef.getDeckPath (i);
        if (path != deckPaths[(size_t) i])
        {
            deckPaths[(size_t) i] = path;
            if (path.isNotEmpty())
                if (auto* wave = deckWaves[(size_t) i].get())
                    wave->setFile (juce::File (path));
        }

        // Keep stem thumbnails in sync when AI stem separation completes or on reload.
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto stemPath = processorRef.getDeckStemPath (i, lane);
            if (stemPath != deckStemPaths[(size_t) i][(size_t) lane])
            {
                deckStemPaths[(size_t) i][(size_t) lane] = stemPath;
                if (auto* wave = deckWaves[(size_t) i].get())
                    wave->setStemFile (lane, stemPath.isNotEmpty() ? juce::File (stemPath) : juce::File());
            }
        }

        // RTSS badge — illuminates when real-time separation is running
        if (auto* wave = deckWaves[(size_t) i].get())
        {
            wave->setRtssActive (processorRef.isDeckRtssActive (i));
            wave->setIntroEnd   (processorRef.getIntroEnd   (i));
            wave->setOutroStart (processorRef.getOutroStart (i));

            // Beat-match grid: recompute the grid only when a grid-defining
            // parameter (file / BPM / offset / downbeat) actually changes.
            const auto pfx = deckPrefix (i);
            auto pval = [&] (const char* id) { return processorRef.parameters().getRawParameterValue (pfx + id)->load(); };
            const juce::String gridKey = deckPaths[(size_t) i]
                + "|" + juce::String (pval ("Bpm"), 2)
                + "|" + juce::String (pval ("BeatOffset"), 3)
                + "|" + juce::String (pval ("Downbeat"), 3)
                + "|" + juce::String (pval ("TempoInterpretation"), 0)
                + "|" + juce::String (pval ("SyncMode"), 0)
                + "|" + processorRef.getDeckAnalysisStamp (i)   // refinement swaps the grid in place
                + "|" + juce::String (processorRef.getDeckWarpMarkerRevision (i));
            if (gridKey != lastBeatGridKey[(size_t) i])
            {
                lastBeatGridKey[(size_t) i] = gridKey;
                const auto lines = processorRef.getDeckBeatGridLines (i);
                std::vector<double> seconds;
                seconds.reserve (lines.size());
                std::vector<stemdeck::WaveformRegion::BeatLineView> regionLines;
                regionLines.reserve (lines.size());
                const double total = processorRef.getDeckTotalSeconds (i);
                for (const auto& line : lines)
                {
                    seconds.push_back (line.sourceSeconds);
                    if (total > 0.0)
                        regionLines.push_back ({
                            (float) juce::jlimit (0.0, 1.0,
                                                 line.sourceSeconds / total),
                            line.projectBeat, line.downbeat });
                }
                // Bar lines from the count Line up and the board use (DeckBarGrid), drawn
                // on its own beats; the analysed lines only where it has none.
                if (auto bars = processorRef.getDeckBarGrid (i); ! lines.empty() && bars.valid())
                    wave->setBeatGrid (std::move (bars.seconds), std::move (bars.count), bars.meter);
                else
                    wave->setBeatGridSeconds (std::move (seconds));
                if (auto* region = deckWaveRegions[(size_t) i].get())
                    region->setBeatGridLines (std::move (regionLines));
            }

            // Locked (green grid) when this deck's tempo matches the sync master's
            // — i.e. it is beat-matched. The master deck is always its own reference.
            const double myBpm      = (double) pval ("Bpm");
            const double masterDeckBpm = juce::isPositiveAndBelow (masterDeckIndex, MainPluginProcessor::numDecks)
                ? (double) processorRef.parameters().getRawParameterValue (deckPrefix (masterDeckIndex) + "Bpm")->load()
                : 0.0;
            const bool matched = myBpm > 1.0 && masterDeckBpm > 1.0
                && (i == masterDeckIndex || std::abs (myBpm - masterDeckBpm) < 0.15);
            wave->setBeatSyncState (matched, 0);
        }

        // Intro/Outro button toggle states
        deckControls[(size_t) i].introEndBtn  .setToggleState (processorRef.getIntroEnd   (i) >= 0.0, juce::dontSendNotification);
        deckControls[(size_t) i].outroStartBtn.setToggleState (processorRef.getOutroStart (i) >= 0.0, juce::dontSendNotification);
    }

    // ── Beat-quantized clip launcher ──────────────────────────────────────────
    {
        const double bpm = juce::jlimit (40.0, 240.0,
            (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
        const double beatLenMs = (60.0 / bpm) * 1000.0;
        const double nowMs = juce::Time::getMillisecondCounterHiRes();

        if (launcherBeatOriginMs < 0.0) launcherBeatOriginMs = nowMs;
        const double elapsedMs  = nowMs - launcherBeatOriginMs;
        const double beatPhase  = std::fmod (elapsedMs, beatLenMs) / beatLenMs;   // 0..1
        const bool newBeat = (beatPhase < 0.15 && launcherBeatPhase > 0.75);
        launcherBeatPhase = beatPhase;

        if (newBeat)
        {
            // Fire all lanes waiting for the next beat
            for (int lane = 0;
                 lane < ArrangementRecorderView::numPerformanceLanes; ++lane)
            {
                if (arrangementView.getSlotState (lane) != ArrangementRecorderView::SlotState::WaitingToStart)
                    continue;

                const int clipIdx = arrangementView.getLauncherClip (lane);
                const auto& allClips = arrangementView.getClips();

                if (juce::isPositiveAndBelow (lane, (int) allClips.size())
                    && juce::isPositiveAndBelow (clipIdx, (int) allClips[(size_t) lane].size()))
                {
                    const auto& clip = allClips[(size_t) lane][(size_t) clipIdx];
                    if (clip.file.existsAsFile())
                    {
                        processorRef.loadDeckFileAsync (lane, clip.file);
                        pendingSlotSeekSec[(size_t) lane] = clip.trimStartSeconds;
                    }
                }
                arrangementView.setSlotState (lane, ArrangementRecorderView::SlotState::Running);
            }
        }

        // Complete pending seek+play once the deck has finished loading
        for (int lane = 0; lane < MainPluginProcessor::numDecks; ++lane)
        {
            if (pendingSlotSeekSec[(size_t) lane] >= 0.0
                && processorRef.getDeckTotalSeconds (lane) > 0.0)
            {
                processorRef.seekDeckSeconds (lane, pendingSlotSeekSec[(size_t) lane]);
                if (auto* param = dynamic_cast<juce::AudioParameterBool*> (
                        processorRef.parameters().getParameter (deckPrefix (lane) + "Play")))
                    param->setValueNotifyingHost (1.0f);
                pendingSlotSeekSec[(size_t) lane] = -1.0;
            }
        }

        // Clear Running state when the deck stops; fire follow action if set
        for (int lane = 0; lane < MainPluginProcessor::numDecks; ++lane)
        {
            if (arrangementView.getSlotState (lane) == ArrangementRecorderView::SlotState::Running)
            {
                const bool playing = processorRef.parameters()
                    .getRawParameterValue (deckPrefix (lane) + "Play")->load() > 0.5f;
                if (! playing)
                {
                    const int clipIdx = arrangementView.getLauncherClip (lane);
                    applyFollowAction (lane, clipIdx);
                }
            }
        }
    }

    // Async deck loads, focus changes and width easing can request relayouts from
    // the timer. Reassert the primary-surface invariant after all of them so no
    // late callback can make a Perform child visible over Replay or Mixer.
    if (! performSurfaceActive)
        hidePerformSurface();
}

// ── Toolbox tabs (declutter) ──────────────────────────────────────────────────
