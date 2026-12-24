#pragma once

#include <JuceHeader.h>
#include <atomic>
#include <bit>
#include <map>
#include <mutex>
#include <tuple>
#include "ArrangementPlayer.h"
#include "MidiClipPlayer.h"
#include "Metronome.h"
#include "DeckPlayer.h"
#include "HostGraph.h"
#include "MasterRecorder.h"
#include "StemPrint.h"
#include "RollingAudio.h"
#include "MidiMappingManager.h"
#include "PadBank.h"
#include "PerformanceRecorder.h"
#include "TakeJournal.h"
#include "StemProvider.h"
#include "RealTimeStemSeparator.h"
#include "TransportSync.h"
#include "TempoLink.h"
#include "WarpEngine.h"
#include "DeckBarGrid.h"
#include "DeckFX.h"
#include "Channel.h"
#include "TrackDeckBody.h"
#include "InputBody.h"
#include "MidiInstrumentBody.h"
#include "MidiCapture.h"
#include "GraphSnapshot.h"
#include "MasterFx.h"
#include "MasterMonitor.h"
#include "MasterLimiter.h"
#include "CueDelay.h"
#include "SmartMaster.h"
#include "LiveLoudnessMeter.h"
#include "StemGain.h"
#include "AutomixEngine.h"
#include "LiveLooper.h"
#include "PerformanceFeatures.h"
#include "NeuralKeyEngine.h"
#include "NeuralBeatEngine.h"
#include "AnalysisCache.h"
#include "EventDispatcher.h"
#include "RetrospectiveRecorder.h"
#include "MusicalSceneEngine.h"
#include "SessionClipLauncher.h"
#include "KeyMatch.h"
#include "SamplerBody.h"

class MainPluginProcessor final : public juce::AudioProcessor,
                                  private juce::AsyncUpdater,
                                  private juce::Timer,
                                  private juce::AudioProcessorValueTreeState::Listener
{
public:
    // Number of deck UIs / per-deck banks the app provides. Channels are dynamic
    // (add/remove at runtime); this is the CEILING for TrackDeck strips and must stay
    // in sync with PerformanceRecorder::numDecks and ArrangementBuilder::numDecks —
    // the recorder passes a fixed-size deckFiles array between them.
    static constexpr int numDecks = 8;
    // How many channels a fresh session opens with (numDecks is the CEILING, not the
    // default — opening 8 empty decks would be worse than the familiar 4).
    static constexpr int kDefaultChannels = 4;
    // Plugin-state schema. v2 changed stem gain from dB to linear percent — see
    // StemGain.h. Bump this whenever a stored value's MEANING changes, and add a
    // migration in setStateInformation; never reinterpret old values in place.
    static constexpr int kStateVersion = 3;

    // Neural key must clear this to override the DSP result (§A3 confidence gating).
    // "valid" from the model only means it ran; below this floor the measured DSP
    // answer is kept and the readout is flagged low-confidence.
    static constexpr float kNeuralKeyConfidenceFloor = 0.45f;
    static constexpr float kNeuralBeatConfidenceFloor = 0.35f;

    MainPluginProcessor();
    ~MainPluginProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }   // motorized-fader feedback out
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState& parameters() { return apvts; }
    const juce::AudioProcessorValueTreeState& parameters() const { return apvts; }
    // Rewrites exact media-path values inside an opaque processor-state blob.
    // Used by portable session packages before setStateInformation().
    bool remapStateMediaPaths (
        juce::MemoryBlock& stateData,
        const juce::StringPairArray& replacements) const;

    // Four instant parameter Snapshots (legacy API names retained). These store control values,
    // not media paths or audio, so recalling one is fast and safely enters the
    // same deterministic intent stream as moving the controls by hand.
    static constexpr int numPerformanceScenes = 4;
    bool capturePerformanceScene (int sceneIndex);
    bool recallPerformanceScene (int sceneIndex);
    bool hasPerformanceScene (int sceneIndex) const;

    static constexpr int numMusicalScenes = stemdeck::MusicalSceneEngine::slots;
    using SceneLaunchState = stemdeck::MusicalSceneEngine::State;
    struct SceneClip
    {
        int channelSlot = 0;
        juce::File file;
        double sourceStartSeconds = 0, lengthSeconds = 0;
        bool loop = true;
        juce::String clipId, mediaId;
        float gain = 1;
    };
    struct MusicalSceneState
    {
        SceneLaunchState state = SceneLaunchState::empty;
        juce::String name, detail;
        juce::int64 launchSample = -1;
        int clipCount = 0;
    };
    // Message-thread commands. Scenes use immutable resident printed phrases;
    // tempo adaptation is rate playback, not pitch-preserving time stretch.
    bool storeMusicalScene(int slot,const juce::String& name,const std::vector<SceneClip>& clips,double bpm);
    void prepareMusicalSceneAsync(int slot);
    bool queueMusicalScene(int slot,int quantumBeats=4);
    void cancelMusicalScene(int slot);
    void stopMusicalScenes();
    MusicalSceneState getMusicalSceneState(int slot) const;
    juce::ValueTree getMusicalSceneDefinition(int slot) const;
    // ── Session clip grid (Ableton-style Session view) ───────────────────────
    // Channels are columns, scenes are rows. A session clip is a SECTION OF A
    // TRACK (start/length in the track's own bars-and-beats from its downbeat)
    // played by the channel's own deck, so a launched clip keeps live stems, key
    // lock, key match, project-grid warping and inserts. Launches are quantized
    // (default one bar) and captured as intent, so they replay sample-identically.
    // All of these are message-thread calls addressed by channel SLOT.
    static constexpr int numSessionScenes = stemdeck::SessionClipLauncher::numScenes;
    struct SessionClip
    {
        juce::String name, path;
        double startBeat = 0.0, lengthBeats = 16.0;   // track beats from its downbeat
        bool   loop = true;
        int    colour = 0;
        bool   isValid() const noexcept { return path.isNotEmpty() && lengthBeats > 0.0; }
        std::uint64_t contentHash() const noexcept
        {
            return (std::uint64_t) (path + "|" + juce::String (startBeat, 6) + "|"
                                    + juce::String (lengthBeats, 6) + "|" + (loop ? "L" : "1")).hashCode64();
        }
    };
    struct SessionChannelState
    {
        int playingScene = -1, queuedScene = -1;
        bool stopping = false, inSession = false, loadingForLaunch = false;
        float progress = 0.0f;
    };
    bool setSessionClip (int channelSlot, int scene, const SessionClip& clip);
    SessionClip getSessionClip (int channelSlot, int scene) const;
    void clearSessionClip (int channelSlot, int scene);
    // Grab the section under the channel's playhead (snapped to the bar) into a
    // cell. Uses the deck's active loop length when a loop is set, else lengthBeats.
    bool captureSessionClipFromDeck (int channelSlot, int scene, double lengthBeats = 16.0);
    bool launchSessionClip (int channelSlot, int scene);
    void launchSessionScene (int scene);
    void stopSessionChannel (int channelSlot);
    void stopAllSessionClips();
    // Hand a channel back from Session to its own transport (the Play button).
    void releaseSessionChannel (int channelSlot);
    void setSessionQuantumBeats (int beats);   // 0 = immediate, 1, 2, 4, 8, 16
    int  getSessionQuantumBeats() const;
    juce::String getSessionSceneName (int scene) const;
    void setSessionSceneName (int scene, const juce::String& name);
    SessionChannelState getSessionChannelState (int channelSlot) const;
    void setPerformanceTransportPlaying(bool playing);
    bool isPerformanceTransportPlaying() const;
    bool setChannelType(int channelIndex,ChannelType type);
    void setChannelCueEnabled(int channelIndex,bool enabled);
    bool isChannelCueEnabled(int channelIndex) const;
    bool hasDedicatedCueOutput() const noexcept;
    void setChannelSendLevel(int channelIndex,float level);
    float getChannelSendLevel(int channelIndex) const;
    void setSendReturnLevel(float level);
    float getSendReturnLevel() const noexcept { return sendReturnLevel.load(); }
    juce::File getLastSendReturnRecordingFile() const { return lastSendReturnFile; }
    void loadSamplerFileAsync(int channelIndex,const juce::File& file);
    juce::String getSamplerPath(int channelIndex) const;
    juce::String getSamplerLoadStatus(int channelIndex) const;
    void setSamplerRootNote(int channelIndex,int midiNote);
    void setSamplerMidiChannel(int channelIndex,int midiChannel);
    bool queueChannelMidi(int channelIndex,const juce::MidiMessage& message);

    void loadDeckFileAsync (int deckIndex, const juce::File& file,
                            bool allowNeuralRefinement = true);
    // The first song a user loads into an empty project sets the project tempo, rounded
    // to 0.01, and follows its neural refinement, until anything plays, a second song
    // loads, a take is recorded or the user sets a tempo. Written through the captured
    // masterBpm parameter. Called by the user's load paths (desktop and phone editors)
    // before loadDeckFileAsync; a load without it (replays, session restore, tests)
    // keeps the project's tempo. Message thread.
    void noteUserSongLoad (int deckIndex);
    void loadDeckStemFileAsync (int deckIndex, int stemLaneIndex, const juce::File& file,
                                bool allowNeuralRefinement = true);
    void requestDeckAiStemsAsync (int deckIndex);
    void cancelDeckAiStems (int deckIndex);
    void clearDeck (int deckIndex);
    void loadPadFileAsync (int padIndex, const juce::File& file);
    void triggerPad (int padIndex);
    void stopPad (int padIndex);
    void rewindDeck (int deckIndex);
    void seekDeckSeconds (int deckIndex, double seconds);
    // onlyFollower >= 0 moves just that channel and leaves the rest of the mix alone.
    bool matchDecksToLeader (int leaderIndex, int quantumBeats = 1, int onlyFollower = -1);
    void beatJumpDeck (int deckIndex, double bars);      // negative = back

    // Library audition is intentionally separate from every deck and from the
    // recorded master. A browser preview can therefore never replace a loaded
    // performance track or leak into a captured set.
    struct LibraryPreviewState
    {
        juce::File file;
        bool loading = false;
        bool playing = false;
        bool failed = false;
        bool routedToDedicatedCue = false;
        double positionSeconds = 0.0;
        double durationSeconds = 0.0;
    };
    void toggleLibraryPreview (const juce::File& file);
    void stopLibraryPreview() noexcept;
    void seekLibraryPreviewSeconds (double seconds) noexcept;
    LibraryPreviewState getLibraryPreviewState() const;

    // ── Automix ──────────────────────────────────────────────────────────────
    // Plan a phrase-aligned harmonic transition from outDeck to inDeck (pure).
    stemdeck::TransitionPlan planAutomixTransition (int outDeck, int inDeck) const;
    stemdeck::TransitionPlan planAutomixTransition (
        int outDeck, int inDeck, const stemdeck::AutomixEngine::Options&) const;
    // Execute the discrete setup: cue inDeck to the plan's in-point, assign
    // crossfader sides (out=A/left, in=B/right), enable beat sync, and start
    // inDeck. The crossfader RAMP itself is driven by the editor timer. Returns
    // the plan (invalid if decks aren't ready).
    stemdeck::TransitionPlan beginAutomix (int outDeck, int inDeck);
    stemdeck::TransitionPlan beginAutomix (
        int outDeck, int inDeck, const stemdeck::AutomixEngine::Options&);
    int getAutomixRecipeChoice() const;
    int getAutomixLengthChoice() const;
    int getMacroProfileChoice() const;
    bool isStemMorphEnabled() const;
    bool isAutomaticContinuityEnabled() const;
    void setPerformanceFlowSettings (int recipe, int length, bool stemMorph,
                                     int macroProfile, bool automaticContinuity);
    bool isAutomixRuntimeActive() const noexcept
    { return automixAudioActive.load (std::memory_order_acquire); }
    float getAutomixRuntimeProgress() const noexcept
    { return automixAudioProgress.load (std::memory_order_relaxed); }
    void cancelAutomixRuntime() noexcept
    { automixAudioActive.store (false, std::memory_order_release); }
    // The two crossfader endpoints (0=left/A .. 1=right/B) for a begun automix,
    // so the UI can ramp between them. from = out-deck side, to = in-deck side.
    static float automixCrossfaderFrom() noexcept { return 0.0f; }
    static float automixCrossfaderTo()   noexcept { return 1.0f; }

    // Hot cues — 8 per deck, seconds-domain; -1 = unset
    static constexpr int numHotCues = 8;
    void   setHotCue (int deckIndex, int cueIndex, double seconds);
    void   clearHotCue (int deckIndex, int cueIndex);
    double getHotCue (int deckIndex, int cueIndex) const;   // -1 = unset
    void   jumpToHotCue (int deckIndex, int cueIndex);

    // Loop
    void setDeckLoopSeconds (int deckIndex, double inSeconds, double outSeconds);
    void setDeckLoopActive (int deckIndex, bool active);
    void clearDeckLoop (int deckIndex);
    bool isDeckLoopActive (int deckIndex) const;
    double getDeckLoopInSeconds (int deckIndex) const;
    double getDeckLoopOutSeconds (int deckIndex) const;

    // Tap tempo
    void tapTempo();

    bool beginMasterRecording (const juce::File& destinationFile);
    // waitForMasterTail: when the audio callback is running on another thread, wait
    // (a few ms) for the master's delayed tail to come out live and record it. False
    // when callbacks are known to have stopped (prepareToPlay).
    juce::File stopMasterRecording (bool waitForMasterTail = true);
    // The last stop: samples of the master's tail still to come at the stop, and how
    // many of them no callback delivered, so they were written by the fallback (the
    // limiter's held samples exact, a master plug-in's held samples as silence).
    int getLastMasterTailToCome() const noexcept { return lastMasterTailToCome; }
    int getLastMasterTailFallback() const noexcept { return lastMasterTailFallback; }
    bool isMasterRecording() const noexcept { return recordingSessionActive.load (std::memory_order_acquire); }
    juce::File getMasterRecordingTarget() const { return keptMaster != juce::File() ? keptMaster : masterRecorder.getTargetFile(); }
    juce::File getMicRecordingTarget() const { return micRecorder.getTargetFile(); }
    juce::File getLastPerformanceEventLogFile() const { return lastPerformanceEventLogFile; }
    juce::File getLastArrangementFile() const { return lastArrangementFile; }
    juce::File getLastDeckRecordingFile (int deckIndex) const;
    juce::File getLastDeckPrintedRecordingFile (int deckIndex) const;
    int64_t getRecordedSamples() const noexcept { return recordingSampleCounter.load (std::memory_order_relaxed); }
    double getRecordingSampleRate() const noexcept { return currentSampleRate; }
    int getRecordingBlockSize() const noexcept { return preparedBlockSize; }
    int getCurrentTakeNumber() const noexcept { return currentTakeNumber.load (std::memory_order_relaxed); }
    bool isIntentCaptureActive() const noexcept
    { return eventDispatcher != nullptr && eventDispatcher->isCapturing(); }
    int getIntentCaptureEventCount() const
    { return eventDispatcher != nullptr ? (int) eventDispatcher->recordedEventCount() : 0; }
    std::vector<stemdeck::events::Event> getIntentCaptureSnapshot() const
    { return eventDispatcher != nullptr ? eventDispatcher->takeRecorded()
                                        : std::vector<stemdeck::events::Event> {}; }
    int getIntentCaptureCoverage() const noexcept
    { return stemdeck::events::Dispatcher::convertedParamCount(); }

    // ── Rolling capture: the moves made while no take runs (always-on capture) ──
    // Off by default until "keep the last two minutes" can rebuild a take from it.
    // When on, the processor keeps its own clock running between takes, the
    // dispatcher stores the moves (RollingIntentWindow.h), and every few seconds a
    // full copy of the state goes in as events, so a cut can start from a known state.
    // In the state copy: every parameter with an event mapping, each loaded track
    // (content hash, analysis version, stem tier), its playhead, channel and stem
    // mutes and solos. NOT in it yet: loops, hot cues, input and instrument settings,
    // hosted plug-in state, scenes and session clips.
    // Beside the moves run two more records of the same samples: the drive log (what
    // each channel's player was told, StemPrint.h) and the audio a take would have
    // recorded (RollingAudio.h). Together they are what a take leaves on disk.
    struct RollingTake
    {
        bool valid = false;
        double sampleRate = 0.0;
        std::int64_t lengthSamples = 0;                 // may be shorter than asked
        std::int64_t startSample = 0;                   // on the rolling clock
        std::size_t stateEvents = 0;                    // the first N events are the state, at sample 0
        std::vector<stemdeck::events::Event> events;    // state, then moves, as a take's stream
        stemdeck::stemprint::DriveLog::Take drive;
    };
    void setRollingCaptureEnabled (bool shouldRoll);
    bool isRollingCaptureEnabled() const noexcept { return rollingCaptureEnabled.load (std::memory_order_acquire); }
    double getRollingSecondsAvailable() const;
    RollingTake cutRollingCapture (double seconds);
    bool writeRollingIntentStream (const juce::File& file, double seconds);
    bool writeRollingIntentStream (const juce::File& file, const RollingTake&) const;
    // "Keep the last two minutes": writes the window as a take (its files, its log, its
    // stem prints) and makes it the last take, so Arrange opens it like one. The start
    // is a state copy, so it can be up to 5 s longer than asked. Message thread; the
    // async form writes the audio on a worker and calls back here.
    juce::File keepRollingTake (const juce::File& destination, double seconds, juce::String& error);
    void keepRollingTakeAsync (const juce::File& destination, double seconds, std::function<void (juce::File, juce::String)> done);
    // Tempo link (MainPluginProcessor_TempoLink.cpp). Off by default; message thread.
    void setTempoLinkEnabled (bool shouldBeOn);
    bool isTempoLinkEnabled() const noexcept { return tempoLink.isEnabled(); }
    int  getTempoLinkPeers() const noexcept { return tempoLink.peers(); }
    void serviceTempoLink();                     // the 30 Hz timer calls it; tests may too
    // How long the sound card takes to play what a block hands it (standalone app).
    void setDeviceDelaySamples (int samples) noexcept { deviceDelaySamples.store (juce::jmax (0, samples)); }
    double getProjectBeat() const { return sync.getSnapshot().ppqPosition; }

    void serviceRollingCapture();   // message thread: the 30 Hz timer calls it; tests may too
    int getIntentCaptureTargetCount() const noexcept
    { return (int) stemdeck::events::ParamId::count; }
    juce::File getLastIntentStreamFile() const { return lastIntentStreamFile; }

    // Clean per-stem prints of each take, made in the background after Stop
    // (StemPrint.h) and looked up by the take's master recording. Off until an
    // arranger that can use them asks for it. Message thread.
    enum class StemPrintState { printing, ready, failed };
    struct StemPrintStatus
    {
        StemPrintState state = StemPrintState::printing;
        float progress = 0.0f;
        bool waitingForSeparation = false;
        juce::String message;
    };
    void setStemPrintingEnabled (bool on) noexcept { stemPrintingEnabled = on; }
    const StemPrintStatus* getStemPrintStatus (const juce::File& master) const;
    const std::vector<stemdeck::stemprint::Channel>* getStemPrints (const juce::File& master) const;
    void cancelStemPrints();
    bool saveRetrospectiveAudio (const juce::File& file, double seconds,
                                 juce::String& error)
    { return retrospectiveRecorder.saveLastSeconds (file, seconds, error); }
    double getRetrospectiveSecondsAvailable() const noexcept
    { return retrospectiveRecorder.getAvailableSeconds(); }
    float getAudioCpuLoad() const noexcept { return audioCpuLoad.load (std::memory_order_relaxed); }
    juce::uint64 getProcessedAudioBlockCount() const noexcept
    {
        return processedAudioBlockCount.load (std::memory_order_relaxed);
    }
    // Reversible stage-emergency mode: keep transports and the dry mix alive,
    // but bypass hosted/built-in FX and release temporary loop/slip states.
    void setPerformanceSafeMode (bool enabled) noexcept;
    bool isPerformanceSafeMode() const noexcept
    {
        return performanceSafeMode.load (std::memory_order_acquire);
    }
    int getDroppedBufferCount() const noexcept;
    // Keep scheduling overruns distinct from audio actually rejected by a recorder.
    // The legacy aggregate above remains the conservative release/safety gate.
    int getAudioDeadlineMissCount() const noexcept
    { return audioDeadlineMisses.load (std::memory_order_relaxed); }
    int getRecorderDroppedBlockCount() const noexcept;
    int getFaultedPluginCount() const { return hostGraph.getFaultedChainCount(); }

    // Quantized performance-bus looper. Commands are lock-free and are applied at
    // the next callback; the loop itself is captured before master processing.
    void requestLiveLoopCapture (int bars);
    void toggleLiveLoopPlayback();
    void toggleLiveLoopOverdub();
    void clearLiveLoop();
    stemdeck::LiveLooper::State getLiveLooperState() const noexcept
    { return liveLooper.getState(); }
    bool hasLiveLoop() const noexcept { return liveLooper.hasLoop(); }
    float getLiveLoopProgress() const noexcept { return liveLooper.progress(); }
    int getLiveLoopBars() const noexcept { return liveLooper.bars(); }

    stemdeck::performance::RehearsalReport buildRehearsalReport (
        bool audioCallbackHealthy) const;
    stemdeck::performance::EmergencyContinuity::Decision evaluateEmergencyContinuity (
        bool audioCallbackHealthy);
    juce::String getContinuityStatus() const;
    int getDroppedCaptureEventCount() const noexcept
    {
        return performanceRecorder.getDroppedEventCount()
             + (eventDispatcher != nullptr ? eventDispatcher->getDroppedEventCount() : 0);
    }
    bool hasMidiBindings() const noexcept { return midiMapping.hasBindings(); }

    juce::String getDeckPath (int deckIndex) const;
    juce::String getDeckStemPath (int deckIndex, int stemLaneIndex) const;
    double getDeckPlayheadSeconds (int deckIndex) const;
    double getDeckTotalSeconds (int deckIndex) const;
    juce::StringArray getStemLaneLabels() const;
    juce::StringArray getKeyTargetChoices() const;
    juce::StringArray getTempoInterpretationChoices() const;
    juce::StringArray getSyncModeChoices() const;
    TrackAnalysis getDeckAnalysis (int deckIndex) const;
    TrackAnalysis getDeckLiveAnalysis (int deckIndex) const;
    TrackAnalysis getDeckActiveAnalysis (int deckIndex) const;
    // Changes whenever the loaded track or its analysis is replaced. Cheap.
    juce::String getDeckAnalysisStamp (int deckIndex) const;

    // ── Neural refinement that lands mid-take (MainPluginProcessor_Loading.cpp) ──
    // A finished neural pass is published at once only when it cannot move a grid
    // someone is using: not while any take or intent capture runs, and not while
    // this deck plays (its Play button or a Session clip). Otherwise it waits, and
    // the deferred-action timer publishes it at the next stop. A take therefore
    // runs on one analysis version from start to end.
    bool isDeckAnalysisRefining (int deckIndex) const;       // a neural pass is queued or running
    bool hasWaitingDeckAnalysis (int deckIndex) const;       // a finished pass is held back
    TrackAnalysis getWaitingDeckAnalysis (int deckIndex) const;
    bool isDeckAnalysisSwapHeld (int deckIndex) const;       // would a publish now be held?
    // The user accepts the waiting result now (deck playing, no capture). Refused,
    // returning false, while a take or intent capture runs: a mid-take swap could
    // not be replayed.
    bool applyWaitingDeckAnalysis (int deckIndex);
    // Replay: publish exactly this cached analysis version for the loaded track,
    // and drop any waiting result. False when the cache has no such version.
    bool pinDeckAnalysisVersion (int deckIndex, uint32_t analysisVersion);
    // Replay: call with the stream's header before its first event, so a take from
    // before 2026-12-17 starts its synced tracks the way it was heard. A take recorded
    // afterwards says which rule it used.
    void adoptStreamRules (const stemdeck::events::Header& header);
    BeatSyncEngine::Rules syncRules() const noexcept { return (BeatSyncEngine::Rules) syncRulesNow.load (std::memory_order_acquire); }
    bool landsOnGrid() const noexcept { return syncRules() != BeatSyncEngine::Rules::original; }
    // The song's beats wander too much for Strict and Groove to follow. Message thread.
    bool isDeckTempoUneven (int deckIndex) const;
    std::uint16_t syncRuleFlags() const noexcept;   // for the header of a stream recorded now
    // At take start: a trackLoad event per loaded channel (content hash + analysis
    // version) into the intent stream. Replaying it pins that version; live it is a
    // no-op. Called by beginMasterRecording; tests that capture directly call it too.
    void recordDeckAnalysisVersions (int onlyDeck = -1, std::uint64_t knownHash = 0);
    void applyTrackLoadEvent (const stemdeck::events::Event& e);
    void applyStemTierEvent (const stemdeck::events::Event& e);
    // Replays that could not reproduce a take's stem tier (e.g. fast tier off in this
    // build, or the event arrived on a realtime thread). They play what is available.
    int getStemTierReplayMisses() const noexcept { return stemTierReplayMisses.load(); }

    // The TrackDeck bound to permanent parameter slot `deckSlot`.
    // Legacy deckA..deckD APIs are slot-addressed; dynamic UI rows translate their
    // list position with getChannelSlot() exactly once at the boundary.
    DeckPlayer&       deckAt (int deckSlot) noexcept;
    const DeckPlayer& deckAt (int deckSlot) const noexcept;

    // ── Channel list (message thread) ────────────────────────────────────────
    // Add/remove is zero-dropout: a new immutable snapshot is published atomically
    // and a retired channel is reclaimed only after the audio thread has moved on
    // (see GraphSnapshot.h + the StemDeckChannelDropout gate).
    int  getNumChannels() const noexcept { return (int) channels.size(); }
    static constexpr int getMaxChannels() noexcept { return kMaxChannels; }
    int  addChannel (ChannelType type = ChannelType::trackDeck);   // -> new index, or -1 if full
    bool removeChannel (int index);
    // Why addChannel / removeChannel would refuse right now, in words for the status
    // line; empty when it would not. A take keeps one channel list from start to Stop
    // (its files and stream are laid out per channel), so both are refused mid-take.
    juce::String whyChannelCannotBeAdded (ChannelType type = ChannelType::trackDeck) const;
    juce::String whyChannelCannotBeRemoved (int index) const;
    // Half a second after a channel is cleared or a song replaced: frees retired audio
    // and hands the freed pages back to the OS. macOS malloc keeps large freed blocks
    // dirty for reuse, and they count in the process footprint (1.5 GB of a 2.0 GB
    // footprint with every channel cleared, StemDeckMemoryCycle, 2026-12-17).
    void releaseFreedMemorySoon();
    // ── Live MIDI capture (edit what you played, after you played it) ────────
    // Runs alongside master recording; notes are timestamped in samples and
    // converted to beats on read, so a later tempo change re-renders correctly.
    std::vector<MidiCapture::CapturedNote> getCapturedMidiNotes (double bpm) const;
    std::vector<MidiCapture::CapturedExpression> getCapturedMidiExpression(double bpm) const;
    int  getCapturedMidiEventCount() const noexcept { return midiCapture.getNumEvents(); }
    bool didMidiCaptureOverflow() const noexcept    { return midiCapture.overflowed(); }

    juce::String getChannelName (int index) const;
    // UI-facing name: a generated "Deck A" default reads "Channel A" (ChannelNaming.h).
    juce::String getChannelDisplayName (int index) const;
    void         setChannelName (int index, const juce::String& name);
    int          getChannelEditorPage (int index) const;
    void         setChannelEditorPage (int index, int page);
    ChannelType  getChannelType (int index) const;
    ChannelID    getChannelId (int index) const noexcept { return channelIdForIndex (index); }
    int          getChannelSlot (int index) const noexcept
    {
        const auto id = channelIdForIndex (index);
        return id >= 0 ? channelSlotForId (id) : -1;
    }
    ChannelID    getChannelIdForSlot (int slot) const noexcept
    {
        return channelIdForSlot (slot);
    }
    // The channel's body, for type-specific UI (Input gain/monitor, instrument
    // activity). Message thread only. Returns nullptr for an invalid index.
    ChannelBody* getChannelBody (int index) const;
    float getChannelActivity (int index) const noexcept;
    // Mute / solo live on the Channel frame, so they apply to every channel type and
    // solo can be arbitrated mix-wide (non-soloed channels drop out of the master).
    void toggleChannelMute (int index);
    void toggleChannelSolo (int index);

    // ── A1 phase 3: event dispatch ───────────────────────────────────────────
    // The single mutator for converted controls. applyEvent() is used by BOTH the
    // live path and replay, which is what makes a replay reproduce a performance.
    stemdeck::events::Dispatcher& dispatcher() noexcept { return *eventDispatcher; }
    void applyEvent (const stemdeck::events::Event& e);
    // The raw mutation behind ParamId::cfSide. Called only by applyEvent (live and
    // replay) and by state load; never directly by a control.
    void applyDeckCfSide (int deckIndex, int side);
    ChannelBody* bodyAt (int index) noexcept
    {
        return juce::isPositiveAndBelow (index, (int) channels.size()) && channels[(size_t) index]
             ? channels[(size_t) index]->getBody() : nullptr;
    }

    // Dispatch helpers for controls with no APVTS parameter behind them, so the
    // editor emits an event instead of poking a body setter directly.
    void setInputGainDispatched      (int channelIndex, float linear);
    void setInputMonitorDispatched   (int channelIndex, bool on);
    void setInputArmedDispatched     (int channelIndex, bool on);
    void setInputLowLatencyDispatched (int channelIndex, bool on);
    void setInputSourceDispatched    (int channelIndex, int deviceChannel);
    void setInputEqDispatched        (int channelIndex, int band, float decibels);
    void setInputFilterDispatched    (int channelIndex, float normalized);
    void setInputReverbDispatched    (int channelIndex, float wet);
    void setInputEchoDispatched      (int channelIndex, float wet);
    // control 0=threshold dB, 1=ratio, 2=attack ms, 3=release ms.
    void setInputCompressorDispatched(int channelIndex, int control, float value);
    void setInstGainDispatched       (int channelIndex, float linear);
    void setInstMidiChannelDispatched(int channelIndex, int midiChannel);
    void setStemMutedDispatched      (int deckIndex, int stemIndex, bool muted);
    void setStemSoloedDispatched     (int deckIndex, int stemIndex, bool soloed);
    bool isStemMuted                 (int deckIndex, int stemIndex) const;
    bool isStemSoloed                (int deckIndex, int stemIndex) const;
    void setInsertBypassDispatched   (int chainIndex, int insertPos, bool bypassed);
    void setChainMixDispatched (int chainIndex, float mix);
    void setChainBypassDispatched (int chainIndex, bool bypassed);
    void setInsertParameterDispatched (int chainIndex, int insertPos,
                                       int fallbackParameterIndex,
                                       std::uint64_t stableParameterId,
                                       float normalizedValue);
    void pollHostedPluginParameterChanges();

    // ── APVTS -> event bridge (A1 phase 3) ───────────────────────────────────
    // Most controls are APVTS-attached: the UI moves a slider and the attachment
    // writes the parameter. Converting those one call site at a time would mean
    // unpicking every attachment. Instead the processor listens, and turns a
    // parameter change into an event — one bridge converts them all.
    //
    // applyEvent writes the parameter back with `applyingEvent` set, so the
    // resulting notification is not re-dispatched into an infinite loop.
    void parameterChanged (const juce::String& parameterID, float newValue) override;
    void handleAsyncUpdate() override;

    struct ParamMapping
    {
        bool valid = false;
        stemdeck::events::ParamId id {};
        stemdeck::events::Scope   scope;
        std::uint32_t index = 0;
    };
    ParamMapping mapApvtsId (const juce::String& apvtsId) const;
    juce::String apvtsIdFor (const stemdeck::events::Event& e) const;

    // Per THREAD (2026-12-13). It was one flag for all threads, so while the UI applied
    // a move, host automation arriving on the audio thread at that moment was taken
    // for the echo of that apply and never captured: heard live, missing on replay.
    // The echo it guards against always comes back on the thread that wrote it.
    struct ThreadFlag
    {
        static bool& flag() noexcept { thread_local bool on = false; return on; }
        void store (bool v, std::memory_order = std::memory_order_seq_cst) noexcept { flag() = v; }
        bool load (std::memory_order = std::memory_order_seq_cst) const noexcept { return flag(); }
    };
    ThreadFlag applyingEvent;
    bool isChannelMuted (int index) const;
    bool isChannelSoloed (int index) const;
    int          getNumTrackDecks() const;   // leading TrackDeck channels (the deck row)
    // Loaded audio for a deck (for the arrangement view's waveforms). May be null.
    std::shared_ptr<const DeckPlayer::LoadedAudio> getDeckLoadedAudio (int deckIndex) const
    { return juce::isPositiveAndBelow (deckIndex, numDecks) ? deckAt (deckIndex).getLoadedAudio() : nullptr; }
    // Per-stem loaded audio (offline separation), for the two-zone waveform's stem
    // columns. Null when that lane has no separated file. lane = drums/bass/music/vocals.
    std::shared_ptr<const DeckPlayer::LoadedAudio> getDeckStemLoadedAudio (int deckIndex, int lane) const
    { return juce::isPositiveAndBelow (deckIndex, numDecks) ? deckAt (deckIndex).getStemAudio (lane) : nullptr; }
    void refreshLiveKeyAnalysis();
    juce::String getDeckKeyInfo (int deckIndex) const;

    // ── Key matching (KeyMatch.h) ──────────────────────────────────────────
    // The track's key as the renderer sees it (live estimate when Live Key is
    // on and confident, else the loaded analysis). Invalid = unknown.
    stemdeck::keymatch::Key getDeckTrackKey (int deckIndex) const;
    // Semitones the renderer is adding for key matching right now (excludes
    // the manual Pitch knob). Same function the audio thread calls.
    int  getDeckKeyMatchShift (int deckIndex) const;
    stemdeck::keymatch::Mode getDeckKeyMatchMode (int deckIndex) const;
    stemdeck::keymatch::Key  getProjectKey() const;
    // Parameter writes, so each is captured intent and replays.
    void setProjectKey (stemdeck::keymatch::Key key);
    void setDeckKeyMatchMode (int deckIndex, stemdeck::keymatch::Mode mode);
    // One-tap match. With no project key set, adopts the reference channel's
    // key (or, failing that, this channel's own) as the project key first, so
    // the first match always has something to match TO. Returns false only
    // when no key is known anywhere.
    bool engageDeckKeyMatch (int deckIndex, int referenceDeck,
                             stemdeck::keymatch::Mode mode = stemdeck::keymatch::Mode::harmonic);
    juce::String getDeckTimePitchStatus (int deckIndex) const;
    juce::String getDeckBeatSyncStatus (int deckIndex) const;

    // Measured beat-phase alignment for the deck's sync ring (message thread).
    //  offset: signed error to the nearest grid beat, normalised so +/-1.0 == +/-half beat.
    //  locked: true when a grid-locking mode holds phase; free-drift reports false.
    //  active: sync is engaged AND the host transport is running.
    struct DeckSyncPhase { float offset = 0.0f; bool locked = false; bool active = false; };
    DeckSyncPhase getDeckSyncPhase (int deckIndex) const;
    juce::String getWarpEngineStatus() const;
    juce::StringArray getSupportedPluginHostFormats() const;
    juce::String getPluginHostStatus() const;
    juce::String getStemProviderStatus() const;
    bool isNeuralStemAvailable() const;   // neural model present → AI split uses the net, not DSP
    juce::String getDeckStemProviderStatus (int deckIndex) const;
    // Message-thread snapshot. A finished job is not the same as playable stems.
    enum class StemReadinessState { empty, original, preparing, partial, buffering, ready, unavailable };
    struct StemReadiness
    {
        StemReadinessState state = StemReadinessState::empty;
        float progress = 0.0f;
        bool sourcePlayable = false;
        bool controlsReady = false;
        bool canPrepare = false;   // some separator exists on this Mac
        bool working = false;      // a separation job is queued or running now
        bool originalMixPlayback = false;
        bool hasStemAudio = false;
        double readyAheadSeconds = 0.0;
        juce::String detail;
    };
    StemReadiness getDeckStemReadiness (int deckIndex) const;
    void setDeckOriginalMixPlayback (int deckIndex, bool enabled);
    // 0..1 preparation progress. Only all four published full stems report 1;
    // use the typed readiness snapshot to decide whether controls are playable.
    float getDeckStemSeparationProgress (int deckIndex) const;
    juce::Array<juce::PluginDescription> getKnownHostPlugins() const;
    juce::File getPluginHostCacheFile() const;
    bool loadPluginHostCache();
    bool savePluginHostCache() const;
    // Safe compatibility API: arbitrary third-party discovery is disabled until
    // the plug-in engine has a real out-of-process sandbox.
    HostGraph::ScanResult scanPluginHostDefaultLocations (int maxPluginsPerFormat = 32, bool recursive = true);
    // Trusted Sattari-suite scan.
    HostGraph::ScanResult scanSattariPlugins() { return hostGraph.scanSattariOnly(); }
    juce::StringArray getPluginHostChainNames() const;
    void loadHostPluginToChainAsync (int chainIndex, int pluginIndex, HostGraph::LoadCallback callback);
    void clearHostPluginChain (int chainIndex);
    // Hosts a known plug-in, or a processor built in to the app, on a chain. Used by
    // tests that need a particular insert without a scanned plug-in list.
    void loadPluginDescriptionToChainAsync (int chainIndex, const juce::PluginDescription& description,
                                            HostGraph::LoadCallback callback)
    {
        hostGraph.loadPluginToChainAsync ((HostGraph::Chain) chainIndex, description,
            [this, cb = std::move (callback), alive = aliveFlag] (bool ok, juce::String message)
            {
                if (alive->load (std::memory_order_acquire)) refreshLatencyCompensation();
                if (cb) cb (ok, message);
            });
    }
    bool addBuiltInChainProcessor (int chainIndex, HostGraph::ProcessorFactory factory)
    {
        const bool ok = juce::isPositiveAndBelow (chainIndex, (int) HostGraph::Chain::count)
                     && hostGraph.addBuiltInProcessor ((HostGraph::Chain) chainIndex, std::move (factory));
        refreshLatencyCompensation();
        return ok;
    }
    // FX-rack introspection for the Sattari FX panel (chainIndex maps to HostGraph::Chain).
    int getChainPluginCount (int chainIndex) const { return hostGraph.getChainPluginCount ((HostGraph::Chain) chainIndex); }
    juce::String getChainPluginName (int chainIndex, int i) const { return hostGraph.getChainPluginName ((HostGraph::Chain) chainIndex, i); }
    juce::AudioProcessor* getChainPluginProcessor (int chainIndex, int i) const { return hostGraph.getChainPluginProcessor ((HostGraph::Chain) chainIndex, i); }
    int getChainLockMisses (int chainIndex) const noexcept { return hostGraph.getChainLockMisses ((HostGraph::Chain) chainIndex); }
    // Hosted-insert moves that did not sound in the block they are stamped at: dropped
    // (the inserts changed in between, or the chain's queue was full) or late (a missed
    // chain lock). Summed over every chain.
    int getInsertMovesNotExact() const noexcept
    {
        int n = 0;
        for (int c = 0; c < (int) HostGraph::Chain::count; ++c)
            n += hostGraph.getInsertMovesDropped ((HostGraph::Chain) c) + hostGraph.getInsertMovesLate ((HostGraph::Chain) c);
        return n;
    }
    void removeChainPlugin (int chainIndex, int i)
    {
        hostGraph.removeChainPlugin ((HostGraph::Chain) chainIndex, i);
        refreshLatencyCompensation();   // chain latency changed
    }
    void moveChainPlugin (int chainIndex, int from, int to)
    {
        hostGraph.moveChainPlugin ((HostGraph::Chain) chainIndex, from, to);
        refreshLatencyCompensation();   // order changed; PDC is unchanged in total but re-read
    }
    // Bypass keeps the node in the graph, so chain latency does NOT change — a bypassed
    // plugin still reports its delay. Deliberately no refreshLatencyCompensation() here.
    void setChainPluginBypassed (int chainIndex, int i, bool b)
    { hostGraph.setChainPluginBypassed ((HostGraph::Chain) chainIndex, i, b); }
    bool isChainPluginBypassed (int chainIndex, int i) const
    { return hostGraph.isChainPluginBypassed ((HostGraph::Chain) chainIndex, i); }
    void setChainBypassed (int chainIndex, bool b)
    { hostGraph.setChainBypassed ((HostGraph::Chain) chainIndex, b); }
    bool isChainBypassed (int chainIndex) const
    { return hostGraph.isChainBypassed ((HostGraph::Chain) chainIndex); }
    void setChainMix (int chainIndex, float mix)
    { hostGraph.setChainMix ((HostGraph::Chain) chainIndex, mix); }
    float getChainMix (int chainIndex) const
    { return hostGraph.getChainMix ((HostGraph::Chain) chainIndex); }
    juce::String getPadPath (int padIndex) const;
    juce::StringArray getSupportedAudioExtensions() const;
    TransportSync::Snapshot getTransportSnapshot() const { return sync.getSnapshot(); }

    // Master output peak (post-limiter) for the UI meters; ch 0=L, 1=R.
    float getMasterPeak (int ch) const noexcept { return masterPeak[(size_t) juce::jlimit (0, 1, ch)].load (std::memory_order_relaxed); }
    // Per-deck output peak (pre-crossfader) for the console channel meters.
    float getDeckPeak (int deckIndex, int ch) const noexcept
    { return deckPeak[(size_t) juce::jlimit (0, numDecks - 1, deckIndex)][(size_t) juce::jlimit (0, 1, ch)].load (std::memory_order_relaxed); }
    // The mixer's channel meters, for every channel type: after the level, before the
    // crossfader. Falls 24 dB a second whatever the block size (deckPeak falls per block,
    // so with small blocks a screen refresh missed most of it). Lock-free.
    float getChannelMeter (int slot, int ch) const noexcept
    { return juce::isPositiveAndBelow (slot, kMaxChannels) ? channelMeter[(size_t) slot][(size_t) juce::jlimit (0, 1, ch)].load (std::memory_order_relaxed) : 0.0f; }
    float getMasterStemPeak (int stemIndex) const noexcept
    { return masterStemPeak[(size_t) juce::jlimit (0, 3, stemIndex)].load (std::memory_order_relaxed); }
    struct DeckBeatGridLine
    {
        double sourceSeconds = 0.0;
        double projectBeat = 0.0;
        bool downbeat = false;
    };
    // Corrected beat-grid positions for drawing and direct manipulation. These
    // include user warp anchors and match the audio engine's Anchor Sync map.
    std::vector<DeckBeatGridLine> getDeckBeatGridLines (int deckIndex) const;
    std::vector<double> getDeckBeatGridSeconds (int deckIndex) const;
    // Where the channel's beats and bars fall as it is played. Line up moves by this, and
    // whatever tells the user how two channels sit against each other must read it too.
    stemdeck::DeckBarGrid getDeckBarGrid (int deckIndex) const;
    struct UserWarpMarker
    {
        int id = 0;
        double projectBeat = 0.0;
        double sourceSeconds = 0.0;
    };
    std::vector<UserWarpMarker> getDeckUserWarpMarkers (int deckIndex) const;
    int getDeckWarpMarkerRevision (int deckIndex) const noexcept
    {
        return juce::isPositiveAndBelow (deckIndex, kMaxChannels)
             ? warpMarkerRevision[(size_t) deckIndex].load (std::memory_order_relaxed)
             : 0;
    }
    int addDeckUserWarpMarker (int deckIndex, double sourceSeconds);
    bool moveDeckUserWarpMarker (int deckIndex, int markerId, double sourceSeconds);
    bool removeDeckUserWarpMarker (int deckIndex, int markerId);
    void clearDeckUserWarpMarkers (int deckIndex);
    void beginDeckBeatGridEdit (int deckIndex, const juce::String& description);
    bool undoDeckBeatGridEdit();
    bool redoDeckBeatGridEdit();
    // One channel's own beat-grid work (anchors and grid settings) as a value, for an
    // undo history that spans more than grid edits. Restoring goes through the
    // parameters, like any other grid edit. Message thread.
    juce::ValueTree captureDeckGridState (int deckIndex) const;
    void restoreDeckGridState (const juce::ValueTree&);
    bool canUndoDeckBeatGridEdit() const { return beatGridUndo.canUndo(); }
    bool canRedoDeckBeatGridEdit() const { return beatGridUndo.canRedo(); }

    // Smart mastering readouts for the MASTER OUTPUT panel.
    float getSmartMasterLufs() const noexcept { return smartMaster.getShortTermLufs(); }
    float getSmartMasterGr() const noexcept   { return smartMaster.getGainReductionDb(); }

    // Live BS.1770 loudness (worker thread) + safety-limiter gain reduction, for the
    // MASTER OUT panel. Integrated accumulates over the session; reset restarts it.
    double getLiveIntegratedLufs() const noexcept { return liveLoudness.getIntegratedLufs(); }
    double getLiveMomentaryLufs()  const noexcept { return liveLoudness.getMomentaryLufs(); }
    double getLivePeakDb()         const noexcept { return liveLoudness.getPeakDb(); }
    double getLiveShortTermLufs()  const noexcept { return liveLoudness.getShortTermLufs(); }
    double getLiveLoudnessRange()  const noexcept { return liveLoudness.getLoudnessRange(); }
    double getLiveTruePeakMaxDb()  const noexcept { return liveLoudness.getTruePeakMaxDb(); }
    float  getLiveTruePeakNow (int ch) const noexcept { return liveLoudness.getTruePeakNow (ch); }
    int    getMasterLimiterLatency() const noexcept { return outputLimiter.getLatencySamples(); }
    // How late the master leaves after the channel mix: master-chain plug-ins plus
    // the limiter. The recorded master is shifted back by this; the cue is held by it.
    int    getMasterOutputDelaySamples() const noexcept
    { return masterChainLatencyCached.load (std::memory_order_relaxed) + outputLimiter.getLatencySamples(); }
    juce::int64 getMasterLimiterGuardClips() const noexcept { return outputLimiter.clippedSamples(); }
    // Export loudness target (message thread). Choice 0 as performed, 1 -16, 2 -14,
    // 3 -9 LUFS; saved with the project on the state tree, not a host parameter.
    int    getExportLoudnessChoice() const;
    void   setExportLoudnessChoice (int choice);
    double getExportLoudnessTarget() const;   // LUFS, 0 = leave the level as it is
    void   resetLiveLoudness() noexcept           { liveLoudness.resetIntegration(); }
    float  getLimiterGrDb() const noexcept        { return limiterGrDb.load (std::memory_order_relaxed); }
    void setMasterMonitorMono (bool enabled) noexcept { masterMonitor.setMono (enabled); }
    void setMasterMonitorDim  (bool enabled) noexcept { masterMonitor.setDim (enabled); }
    void setMasterMonitorMute (bool enabled) noexcept { masterMonitor.setMute (enabled); }
    bool isMasterMonitorMono() const noexcept { return masterMonitor.isMono(); }
    bool isMasterMonitorDim()  const noexcept { return masterMonitor.isDim(); }
    bool isMasterMonitorMute() const noexcept { return masterMonitor.isMute(); }
    float getMasterCorrelation() const noexcept { return masterMonitor.getCorrelation(); }
    float getMasterRms() const noexcept { return masterMonitor.getRms(); }
    void resetMasterMetering() noexcept
    {
        liveLoudness.resetIntegration();
        masterMonitor.resetMeter();
    }

    // True when no offline stems are loaded and real-time separation is active.
    bool isDeckRtssActive (int deckIndex) const;
    // True when neural (demucs-cached) stem files are loaded on this deck.
    bool deckHasNeuralStems (int deckIndex) const;
    void setDeckRtssSensitivity (int deckIndex, float sensitivity);   // 0..1

    // Stem tier a channel plays: what a take must replay (2026-12-12). Recorded at
    // take start into the intent stream; a replay pins it, so a take that played the
    // fast DSP tier replays the fast tier even once the full set is cached.
    //   0 full set (cached or imported), 1 fast DSP tier only,
    //   2 neural windows partly ready (replays on the full set: not exact),
    //   3 no stems (the live splitter)
    enum StemTier { stemTierFull = 0, stemTierFast = 1, stemTierNeuralPartial = 2, stemTierNone = 3 };
    int  getDeckStemTier (int deckIndex) const;
    void pinDeckStemTier (int deckIndex, int tier);   // -1 releases the pin; a new load releases it too
    int  getPinnedDeckStemTier (int deckIndex) const noexcept
    { return juce::isPositiveAndBelow (deckIndex, kMaxChannels) ? pinnedStemTier[(size_t) deckIndex].load() - 1 : -1; }

    // Hardware MIDI controller mapping (learn + apply).
    MidiMappingManager& getMidiMapping() noexcept { return midiMapping; }

    // Arrangement playback — plays the edited multi-clip arrangement back through
    // the master out via a sample-accurate, RT-safe scheduler.
    struct ArrangementClipSpec
    {
        juce::File file;
        double timelineStartSeconds = 0.0;
        double sourceStartSeconds   = 0.0;
        double lengthSeconds        = 0.0;
        float  gain = 1.0f;
        double fadeInSeconds  = 0.0;
        double fadeOutSeconds = 0.0;
        int    lane = 0;   // internal arrangement mixer lane
        // Post-capture volume correction, in absolute timeline seconds.
        std::vector<std::pair<double, float>> gainAutomation;
        std::vector<std::pair<double, float>> lowAutomation;
        std::vector<std::pair<double, float>> midAutomation;
        std::vector<std::pair<double, float>> highAutomation;
        std::vector<std::pair<double, float>> filterAutomation;
        std::vector<std::pair<double, float>> reverbAutomation;
        std::vector<std::pair<double, float>> echoAutomation;
    };
    struct ArrangementMasterAutomationSpec
    {
        std::vector<std::pair<double, float>> gainDb, fxX, fxY;
        std::vector<std::pair<double, float>> smartAmount, smartMode, smartOn;
        std::vector<std::pair<double, float>> limiterCeilingDb;
    };
    void buildAndStartArrangement (
        std::vector<ArrangementClipSpec> clips,
        double minLengthSeconds = 0.0,
        double startSeconds = 0.0,
        ArrangementMasterAutomationSpec masterAutomation = {});
    void stopArrangement();
    void setMidiNotes (const std::vector<MidiClipPlayer::SourceNote>& notes, double bpm);
    void setMidiSequence(const std::vector<MidiClipPlayer::SourceNote>& notes,
                         const std::vector<MidiClipPlayer::SourceExpression>& expression,double bpm,
                         const std::vector<MidiClipPlayer::LaneInstrument>& instruments={},
                         const std::vector<MidiClipPlayer::LaneAutomation>& automation={});
    // Real-time per-lane volume for the internal arrangement scheduler.
    void setArrangementLaneGain (int lane, float gainLinear) noexcept
    { arrangementPlayer.setLaneGain (lane, gainLinear); }
    void setMidiLaneGain (int lane, float gainLinear) noexcept { midiClipPlayer.setLaneGain (lane, gainLinear); }
    void setMetronomeEnabled (bool e) noexcept { metronome.setEnabled (e); }
    bool isMetronomeEnabled() const noexcept   { return metronome.isEnabled(); }
    void setMetronomeBpm (double b) noexcept    { metronome.setBpm (b); }
    bool   isArrangementPlaying()         const noexcept { return arrangementPlayer.isPlaying(); }
    double getArrangementPositionSeconds() const noexcept { return arrangementPlayer.getPositionSeconds(); }
    double getArrangementLengthSeconds()   const noexcept { return arrangementPlayer.getLengthSeconds(); }
    void   setArrangementPositionSeconds (double s);
    void   setArrangementLoop (double startSec, double endSec, bool enabled);

    // Intro/Outro DJ markers — stored as APVTS state properties (like hot cues)
    void   setIntroEnd     (int deckIndex, double seconds);
    double getIntroEnd     (int deckIndex) const;
    void   clearIntroEnd   (int deckIndex);
    void   setOutroStart   (int deckIndex, double seconds);
    double getOutroStart   (int deckIndex) const;
    void   clearOutroStart (int deckIndex);

    // Talkover ducking: auto-attenuates deck output when mic exceeds threshold
    void setTalkoverEnabled (bool on) noexcept { talkoverEnabled.store (on, std::memory_order_relaxed); }
    bool isTalkoverEnabled() const noexcept    { return talkoverEnabled.load (std::memory_order_relaxed); }
    void setTalkoverThresholdDb (float db) noexcept { talkoverThresholdDb.store (juce::jlimit (-80.0f, 0.0f, db), std::memory_order_relaxed); }
    void setTalkoverDuckDb (float db) noexcept      { talkoverDuckDb.store (juce::jlimit (-60.0f, 0.0f, db), std::memory_order_relaxed); }

    // Crossfader side assignment per deck: 0=A (left), 1=Center, 2=B (right)
    void setDeckCfSide (int deckIndex, int side);
    int  getDeckCfSide (int deckIndex) const;   // RT-safe: reads an atomic, not the tree
    void refreshCfSideCache();

    // Deck slip mode + loop roll — thin pass-throughs to DeckPlayer
    void setDeckSlipEnabled (int deckIndex, bool on) noexcept;
    bool isDeckSlipEnabled  (int deckIndex) const noexcept;
    void beginDeckLoopRoll  (int deckIndex, double lengthSeconds) noexcept;
    void endDeckLoopRoll    (int deckIndex) noexcept;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    static juce::String deckPrefix (int deckIndex);
    static juce::String deckLabel (int deckIndex);
    static juce::String deckPathProperty (int deckIndex);
    static juce::String deckStemPathProperty (int deckIndex, int stemLaneIndex);
    static juce::String padPathProperty (int padIndex);
    static juce::StringArray keyTargetChoices();
    static int keyTargetChoiceToPitchClass (int choiceIndex);

    void loadAudioAsync (const juce::File& file, std::function<void(std::shared_ptr<const DeckPlayer::LoadedAudio>)> onLoaded);
    // runNeuralInline=false returns as soon as the fast DSP analysis is done, so the
    // deck is playable immediately (§A3); pair it with refineAnalysisAsync().
    // Decode with no analysis — the only work that must precede audible playback.
    std::shared_ptr<DeckPlayer::LoadedAudio> decodeAudioFile (const juce::File& file);
    // Fill a standalone analysis (cache lookup, DSP passes, optional neural key).
    void analyseInto (TrackAnalysis& out, const juce::AudioBuffer<float>& audio,
                      double sampleRate, const juce::File& file, bool runNeuralInline);
    std::shared_ptr<const DeckPlayer::LoadedAudio> loadAudioFile (const juce::File& file,
                                                                  bool runNeuralInline = true);
    // Run the neural beat/key models off-thread for an already-playing deck and
    // hot-swap the refined grid/key in. No audio interruption: the refined analysis
    // is published through an atomic shared_ptr the audio thread reads per block.
    void refineAnalysisAsync (int deckIndex, const juce::File& file);
    // Message thread: publish every waiting neural result whose deck is no longer held.
    void applyWaitingDeckAnalyses();
    // Build the grid off the audio thread, then swap the analysis in.
    void publishDeckAnalysis (int deckIndex, std::shared_ptr<const TrackAnalysis> analysis);
    void restoreFileAssignmentsFromState();
    void setStatePathProperty (const juce::Identifier& property, const juce::String& path);
    void applyPremiumStemMix (int deckIndex);
    // StringRef (not String) so literal-id reads on the audio thread don't heap-
    // allocate a juce::String on every call.
    float getFloatParam (juce::StringRef id) const;
    bool getBoolParam (juce::StringRef id) const;
    // Every parameter is copied once at the top of each block, and reads inside the
    // block come from that copy (2026-12-13). So a UI move landing while a block
    // renders first sounds in the next block, exactly where its event is stamped.
    void buildParamSnapshotIndex();
    void captureParamSnapshot (int numSamples) noexcept;
    bool prepareBlockEvent (const stemdeck::events::Event& e, stemdeck::events::Dispatcher::LatchContext& context);
    void applyBlockEvent (const stemdeck::events::Event& e, const stemdeck::events::Dispatcher::LatchContext& context) noexcept;
    void applyDeckTransport (int slot, const stemdeck::events::Event& e, double bpm, double sourceRate) noexcept;
    void writeParamFromEvent (juce::RangedAudioParameter& p, float normalised);
    static int gridParamSlot (const juce::String& id);   // the channel whose beat grid this parameter shapes, or -1
    // The five parameters that shape a channel's beat grid need a grid built on the
    // message thread. A DAW may move them on its audio thread, so such a move waits here:
    // during a take blocks keep the old value until handleAsyncUpdate has built the grid
    // and logged the move, and then play both in the block it is stamped with.
    static constexpr int kGridParams = 5;
    juce::StringRef gridParamId (int slot, int which) const;
    float gridParamValue (juce::StringRef id) const;     // message thread: what blocks play, or are about to
    void acceptGridValue (const juce::String& id, float value) noexcept;
    std::array<std::array<std::atomic<bool>, kGridParams>, kMaxChannels> gridMoveWaiting {};
    std::unique_ptr<std::atomic<float>[]> gridAccepted;  // by snapshot index; read for grid parameters only
    std::vector<std::uint8_t> snapshotIsGrid;
    std::vector<float> gridAcceptedCopy;                 // audio thread: copied with the rest, under the seqlock
    bool applyingHostGridMove = false;                   // message thread: the value is already in the parameter
    static constexpr int kMaxGridHold = 200;             // blocks; the message loop answers in milliseconds
    void publishDeckGrid (int deck);
    void announceParam (const juce::String& id) noexcept;
    bool applyChannelState (Channel* target, int slot, const stemdeck::events::Event& e) noexcept;
    std::atomic<int> latchedNotApplied { 0 };                // must stay 0: see applyBlockEvent
    float readParam (const std::atomic<float>* p) const noexcept;
    std::vector<std::atomic<float>*> snapshotSources;        // every parameter, sorted by address
    std::array<std::vector<float>, 2> snapshotValues;
    // A host, a JUCE attachment or mapped MIDI writes a parameter BEFORE the dispatcher
    // hears of it. During a take the copy keeps such a value back until it is announced
    // (microseconds later), so it too sounds where it is stamped. At most kMaxHold blocks.
    static constexpr int kMaxHold = 8;
    std::unique_ptr<std::atomic<std::uint32_t>[]> snapshotAnnounced;
    std::vector<std::uint32_t> snapshotAnnouncedCopy, snapshotAnnouncedSeen;
    std::vector<std::uint8_t> snapshotHeld;
    int snapshotFront = 0;
    bool snapshotReady = false;
    std::uint32_t snapshotHeard = 0;                          // newest UI write the copy holds
    int snapshotFallbacks = 0;                                // blocks that played the previous copy
    TrackAnalysis getDeckLiveAnalysisFromAtomics (int deckIndex) const;
    void applyLimiter (juce::AudioBuffer<float>& buffer, float ceilingDb);
    void initialisePerformanceCaptureState();
    void updatePerformanceCaptureState (int64_t blockStartSample, const TransportSync::Snapshot& snapshot);
    void logPerformanceEvent (int64_t sample, const juce::String& type, const juce::String& deck = {},
                              const juce::String& parameter = {}, const juce::String& value = {},
                              const juce::String& path = {}, const juce::String& details = {});

    static juce::String hotCueProperty (int deckIndex, int cueIndex);
    static void migrateStemGainsDbToPercent (juce::ValueTree& tree);   // v1 dB -> v2 percent

    // Per-deck built-in FX (reverb + echo) now lives in DeckFX.h so a Channel /
    // TrackDeckBody can own one without depending on the whole processor.

    // MIDI notes staged by setMidiNotes() for the internal piano-roll synth.
    std::vector<MidiClipPlayer::SourceNote> pendingMidiNotes;
    std::vector<MidiClipPlayer::SourceExpression> pendingMidiExpression;
    std::vector<MidiClipPlayer::LaneInstrument> pendingMidiInstruments;
    std::vector<MidiClipPlayer::LaneAutomation> pendingMidiAutomation;
    std::mutex midiBuildMutex; // worker threads only; audio never acquires this
    double pendingMidiBpm = 120.0;

    // audio→message: defer a MIDI-triggered Play toggle. processBlock() used to
    // call apvts.getParameter(deckPrefix(i) + "Play")->setValueNotifyingHost(...)
    // directly on a mapped-note trigger — a heap-allocating string concatenation
    // followed by a blocking CriticalSection (setValueNotifyingHost synchronously
    // runs every parameter listener) on the audio thread, at a track-start
    // transition — the worst possible moment for a dropped block. One flag per
    // deck, using the same audio-to-message-thread defer pattern.
    //
    // The processor-owned timer services these even when the editor is closed. That
    // matters in a DAW and for controller-only performance: mapped Play/Cue/Pad and
    // arrangement auto-stop must not depend on a visible window existing.
    std::array<std::atomic<bool>, numDecks> deckPlayToggleRequested {};
    std::array<std::atomic<bool>, numDecks> deckCueRequested {};
    std::array<std::atomic<bool>, numDecks> deckSyncToggleRequested {};
    std::array<std::atomic<bool>, numDecks> deckLoopToggleRequested {};
    std::array<std::atomic<int>, numDecks> deckHotCueRequested {};
    std::array<std::atomic<unsigned int>, numDecks> deckStemMuteRequested {};
    std::array<std::atomic<bool>, PadBank::numPads> padTriggerRequested {};
    std::atomic<bool> performanceSafeToggleRequested { false };

public:
    // Message thread: services deferred audio-thread controller requests.
    void serviceDeferredActions();
private:
    void timerCallback() override;
    struct FirstSongTempo { int slot = -1; float wrote = -1.0f; bool settled = false; juce::String stamp; bool analysed = false, lastWrite = false; } firstSongTempo;
    void followFirstSongTempo();   // message thread, from timerCallback

    juce::AudioProcessorValueTreeState apvts;
    RetrospectiveRecorder retrospectiveRecorder;
    juce::AudioFormatManager formatManager;
    stemdeck::MusicalSceneEngine musicalScenes;
    stemdeck::SessionClipLauncher sessionClips;
    static_assert (stemdeck::SessionClipLauncher::maxChannels >= kMaxChannels,
                   "every channel slot must be launchable");
    std::array<bool, kMaxChannels> lastDeckPlayParam {};          // audio thread only
    struct PendingSessionLoad { int scene = -1; double deadlineMs = 0.0; };
    std::array<PendingSessionLoad, kMaxChannels> pendingSessionLoads {};   // message thread
    juce::ValueTree sessionClipTree (bool create);
    bool makeSessionLaunch (int channelSlot, int scene, int quantum,
                            stemdeck::SessionClipLauncher::Launch& out) const;
    void dispatchSessionLaunch (int channelSlot, int scene);
    void serviceSessionLaunches();
    // Session -> Arrangement capture. The audio thread records each launch /
    // stop / release that fires while a take is being captured (POD, lock-free
    // SPSC); the message thread turns them into clip_launch / clip_stop /
    // clip_release performance events, which ArrangementBuilder cuts into
    // arranger regions. Without this a channel played from the Session grid
    // never moves its Play control, so the take came back with empty lanes.
    struct SessionCaptureRecord { std::int64_t sample = 0; int slot = -1, scene = -1, kind = 0; double loopPeriodSeconds = 0.0; };
    juce::String sessionCaptureValue (int scene, double loopPeriodSeconds) const;
    std::array<SessionCaptureRecord, 512> sessionCaptureLog {};
    std::atomic<size_t> sessionCaptureRead { 0 }, sessionCaptureWrite { 0 };
    std::atomic<int> sessionCaptureDropped { 0 };
    void drainSessionCaptureLog();
    // Where the master clock was during a take, so Arrange can draw the take's own bar
    // lines. One note when the clock first runs and one each time it stops following
    // from the last note. Same ring as above: audio thread in, message thread out.
    struct ClockNote { std::int64_t sample = 0; double beat = 0.0, bpm = 120.0; };
    std::array<ClockNote, 1024> clockNotes {};
    std::atomic<size_t> clockNotesRead { 0 }, clockNotesWrite { 0 };
    ClockNote lastClockNote;                   // audio thread; reset with the callback held
    bool clockNoted = false;
    void noteMasterClock (std::int64_t blockStart, const TransportSync::Snapshot&) noexcept;
    std::array<unsigned int,numMusicalScenes> musicalSceneGeneration{};
    std::array<juce::String,numMusicalScenes> musicalSceneDetails;
    std::vector<stemdeck::MusicalSceneEngine::Launch> capturedSceneLaunches;
    std::array<double,numMusicalScenes> capturedInitialScenePositions{};
    void serviceSceneLaunches();
    std::array<std::atomic<bool>,kMaxChannels> channelCue{};
    std::array<std::atomic<float>,kMaxChannels> channelSend{};
    std::array<float,kMaxChannels> currentSendGain{};
    std::array<std::atomic<bool>,kMaxChannels> sceneTouchedTake{};
    juce::AudioBuffer<float>* currentCueOutput=nullptr;
    juce::AudioBuffer<float> sendBus;
    juce::Reverb sendReverb;
    std::atomic<float> sendReturnLevel{.35f};
    std::atomic<bool> performanceTransportRunning{false};
    juce::AudioBuffer<float> printedRouteScratch;
    MasterRecorder sendReturnRecorder;
    juce::File lastSendReturnFile;
    struct QueuedMidi { ChannelID channel=-1; std::array<juce::uint8,3> bytes{}; int size=0; };
    std::array<QueuedMidi,256> queuedMidi{};
    std::atomic<unsigned int> queuedMidiRead{0},queuedMidiWrite{0};
    std::array<juce::MidiBuffer,kMaxChannels> channelMidi;
    std::array<juce::MidiBuffer,kMaxChannels> targetedMidi;
    std::array<unsigned int,kMaxChannels> samplerLoadGeneration{};
    std::array<juce::String,kMaxChannels> samplerLoadStatus;
    std::array<std::atomic<bool>,kMaxChannels> midiRoutingPrinted{};
    struct MidiInitialState { float gain=1,low=0,mid=0,high=0,filter=.5f; };
    std::array<MidiInitialState,kMaxChannels> capturedMidiInitial{};
    // Owned explicitly so the destructor can destroy the worker threads while the
    // neural engines they invoke are still alive.
    // Two workers are enough to keep decode + analysis responsive. Four per plugin
    // instance multiplied idle threads in large DAW sessions.
    std::unique_ptr<juce::ThreadPool> loadPool { std::make_unique<juce::ThreadPool> (2) };
    // The neural beat and key pass, one song at a time: ORT holds large temporary
    // buffers, and parallel passes multiplied that RAM and CPU. It has its own worker
    // because it used to share loadPool behind a mutex: one pass running and one waiting
    // on the lock took both workers, and a song load queued behind them for minutes on
    // a busy Mac (the 2026-12-19 soak).
    std::unique_ptr<juce::ThreadPool> refinePool { std::make_unique<juce::ThreadPool> (1) };

    // Lock-free browser audition. Decoding happens on loadPool; the audio thread
    // only reads an immutable LoadedAudio and advances an atomic source position.
    // Retired buffers are held on the message thread for a grace period so their
    // large allocations are never destroyed by the real-time thread.
    std::shared_ptr<const DeckPlayer::LoadedAudio> libraryPreviewAudio;
    std::shared_ptr<const juce::String> libraryPreviewRequestedPath;
    std::atomic<juce::uint32> libraryPreviewGeneration { 0 };
    // Preserve fractional source samples across callbacks at device/source rates
    // such as 48/44.1 kHz; rounding each block audibly changes audition speed.
    std::atomic<double> libraryPreviewPosition { 0.0 };
    std::atomic<juce::int64> libraryPreviewSeek { -1 };
    std::atomic<bool> libraryPreviewLoading { false };
    std::atomic<bool> libraryPreviewPlaying { false };
    std::atomic<bool> libraryPreviewFailed { false };
    struct RetiredPreview
    {
        std::shared_ptr<const DeckPlayer::LoadedAudio> audio;
        juce::int64 releaseAfterMs = 0;
    };
    std::vector<RetiredPreview> retiredLibraryPreviews; // message thread only
    void renderLibraryPreview (juce::AudioBuffer<float>&) noexcept;

    // Async load/stem completion callbacks capture `this` and fire via callAsync on the
    // message thread. A job can finish and post its closure just as the processor is torn
    // down; this flag (kept alive by each closure's shared_ptr copy) is cleared FIRST in
    // the destructor so a late closure skips instead of touching freed state.
    std::shared_ptr<std::atomic<bool>> aliveFlag { std::make_shared<std::atomic<bool>> (true) };
    std::atomic<bool> memoryReleaseQueued { false };
    int lastMasterTailToCome = 0, lastMasterTailFallback = 0;

    ArrangementPlayer arrangementPlayer;
    MidiClipPlayer    midiClipPlayer;
    Metronome         metronome;
    bool              arrWasPlaying = false;
    // Per-deck scratch buffers for RTSS output (allocated in prepareToPlay)

    std::vector<juce::int64> tapTimes;   // millisecond timestamps of recent taps
    MidiMappingManager midiMapping;
    void buildMidiTargets();

    // ── Channels (channel architecture) ──────────────────────────────────────
    // The per-deck machinery now lives inside Channel/TrackDeckBody. `channels` is
    // the message-thread authoritative list; `channelGraph` publishes an immutable
    // snapshot the audio thread iterates lock-free (zero-dropout add/remove).
    // Bootstrapped with numDecks TrackDeck channels so existing deck-indexed code
    // keeps working while add/remove is layered on.
    std::vector<std::shared_ptr<Channel>> channels;
    ChannelID nextChannelId = 0;   // monotonically increasing; never reused in a session
    // Automation can arrive on the audio thread while a new immutable channel
    // snapshot is published. Resolve APVTS slots without reading `channels`.
    std::array<std::atomic<ChannelID>, kMaxChannels> channelIdBySlot {};
    ChannelGraph channelGraph;
    DeckPlayer   nullDeck;   // out-of-range fallback for deckAt()
    juce::MidiBuffer* currentBlockMidi = nullptr;   // audio thread only: this block's MIDI, for channel FX chains
    bool captureCurrentBlock = false; // audio-thread snapshot shared by every capture tap
    std::atomic<bool> hasInputChannels { false };   // any Input channel present → capture device input
    MidiCapture       midiCapture;                  // live MIDI recorded during a take

    // Republish `channels` as a new immutable snapshot (message thread only).
    void publishChannels();
    // Build a fully-wired channel bound to an APVTS slot and a permanent identity.
    // A negative id allocates the next never-reused session id.
    std::shared_ptr<Channel> makeChannel (int slot, ChannelType type, ChannelID id = -1);
    int channelIndexForId (ChannelID id) const noexcept;
    ChannelID channelIdForIndex (int index) const noexcept;
    ChannelID channelIdForSlot (int slot) const noexcept;
    int channelSlotForId (ChannelID id) const noexcept;
    // Rebuild the channel list from the persisted <CHANNELS> state child.
    void restoreChannelsFromState();
    // Recompute plugin-delay compensation across channels and report total latency to
    // the host. Call whenever a channel's FX chain or the channel list changes.
    void refreshLatencyCompensation();

    PadBank padBank;
    MasterRecorder masterRecorder;
    MasterRecorder micRecorder;
    // Clean source lanes feed the editable arrangement. Printed lanes retain the
    // exact live deck sound as a safety/reference render.
    std::array<MasterRecorder, kMaxChannels> deckSourceRecorders;
    std::array<MasterRecorder, kMaxChannels> deckPrintedRecorders;
public:
    // Host tells us it is rendering offline: every capture tap waits for its
    // disk thread instead of dropping (MasterRecorder::setOfflineCapture).
    void setNonRealtime (bool isNonRealtime) noexcept override;
private:
    PerformanceRecorder performanceRecorder;
    stemdeck::LiveLooper liveLooper;
    TransportSync sync;
    stemdeck::TempoLink tempoLink;
    bool linkClockOn = false;                    // audio thread: tempo link ran the clock last block
    bool linkClockWanted = false;                // audio thread: the next captured block writes where the clock is
    bool linkCapturing = false;                  // audio thread: a take ran last block
    std::int64_t linkMarkSeen = -1;              // audio thread: the rolling window's last state copy
    std::atomic<int> deviceDelaySamples { 0 };
    double linkTempoSeen = 0.0;                  // message thread
    float linkParamSeen = -1.0f;                 // message thread
    struct LinkBlock { stemdeck::LinkFollower::Move move; double shiftBefore = 0.0; bool fastBefore = false, on = false, changed = false; };
    LinkBlock followTempoLink (double bpm, bool audible, int frames) noexcept;                                 // audio thread
    void writeTempoLink (const LinkBlock&, const TransportSync::Snapshot&, bool inTake, bool rolling) noexcept; // audio thread
    WarpEngine warpEngine;
    HostGraph hostGraph;
    std::map<std::tuple<int, int, std::uint64_t>, float> hostedParameterValues;
    MasterFx masterFx;
    stemdeck::MasterMonitor masterMonitor;
    SmartMaster smartMaster;
    stemdeck::LiveLoudnessMeter liveLoudness;
    std::atomic<float> limiterGrDb { 0.0f };   // safety-limiter peak GR (dB), UI-read
    // Per-stem FX (RTSS path): [deck][stemIndex 0..3 = drums/bass/music/vocals].
    // Post-limiter master peaks for UI metering (decayed on the audio thread).
    std::array<std::atomic<float>, 2> masterPeak { 0.0f, 0.0f };
    // Per-deck peaks (pre-crossfader) for the console channel meters.
    std::array<std::array<std::atomic<float>, 2>, kMaxChannels> deckPeak {};
    std::array<std::array<std::atomic<float>, 2>, kMaxChannels> channelMeter {};
    // Contribution of each pre-master stem bus (drums/bass/music/vocals). These
    // are telemetry only; the gains below are applied in the render path itself.
    std::array<std::atomic<float>, 4> masterStemPeak {};
    StemProvider stemProvider;
    friend struct StemDeckAutoStemTestAccess;
    void loadPreparedStemSetAsync (int deckIndex, std::uint64_t sourceGeneration,
                                   StemProvider::Result result, float fullMixGainOnPublish = 0.0f,
                                   unsigned int laneMask = 0x1e);

    double currentSampleRate = 44100.0;
    int preparedBlockSize = 0;
    MasterLimiter outputLimiter;     // lookahead true-peak limiter; its delay is reported to the host
    // The master file must line up with the channel files although the limiter
    // delays the master: skip its first `latency` samples, close it with the tail.
    int  masterCaptureSkip = 0;      // audio thread (or message thread under the callback lock)
    int  masterCaptureDelay = 0;     // the skip set at take start: master chain + limiter
    bool masterCaptureOpen = false;
    float lastLimiterCeilingDb = -1.0f;
    // Master-chain plug-in latency, cached on the message thread (asking the graph
    // takes a lock), read on the audio thread.
    std::atomic<int> masterChainLatencyCached { 0 };
    // After a take stops, the master's last `delay` samples are still inside the
    // master chain and limiter; the audio thread records them as they come out.
    std::atomic<int> masterTailRemaining { 0 };
    // Who ran the last callback, and when: stopMasterRecording waits for the tail
    // only when callbacks are running on another thread.
    std::atomic<juce::int64> lastCallbackTicks { 0 };
    std::atomic<juce::Thread::ThreadID> lastCallbackThread { nullptr };
    // Headphone cue, held back so it stays in time with the master (CueDelay.h).
    // Per-slot delays are set each block on the audio thread, before the taps run.
    stemdeck::CueDelay cueDelay;
    std::array<int, kMaxChannels> cuePreFaderDelay {};   // a track's pre-fader tap
    std::array<int, kMaxChannels> cuePostChainDelay {};  // a channel's post-chain tap

    // Talkover ducking state (audio-thread + message-thread atomics)
    std::atomic<bool>  talkoverEnabled      { false };
    std::atomic<float> talkoverThresholdDb  { -40.0f };
    std::atomic<float> talkoverDuckDb       { -12.0f };
    float talkoverDuckGain = 1.0f;   // audio-thread: current duck gain [0,1]
    std::array<std::atomic<int>, kMaxChannels> liveKeyPitchClass;
    std::array<std::atomic<int>, kMaxChannels> liveKeyIsMinor;
    std::array<std::atomic<float>, kMaxChannels> liveKeyConfidence;
    // Event-owned stem switch state. Gains remain the audio truth, while these fields
    // preserve the user's mute/solo intent and the pre-switch gain to restore.
    // Message thread only: live dispatch and replay both enter through applyEvent().
    std::array<std::array<float, HostGraph::kNumStemsPerDeck>, numDecks> stemRestoreGain {};
    std::array<std::array<bool, HostGraph::kNumStemsPerDeck>, numDecks> stemMuted {};
    std::array<int, numDecks> stemSoloLane {};
    std::array<int64_t, kMaxChannels> lastLiveKeyAnalysisMs {};
    // Guards against piling up live-key analysis jobs; the heavy FFT runs on loadPool
    // (drained in the dtor) instead of the UI timer, so it can't stall the UI.
    std::array<std::atomic<bool>, kMaxChannels> liveKeyAnalysisInFlight {};
    // Async file loads are allowed to finish out of order. Each new request (and
    // clear) advances its destination generation so an older completion can never
    // resurrect or overwrite a newer deck/pad choice.
    std::array<std::array<std::atomic<std::uint64_t>, DeckPlayer::numStemLanes>,
               kMaxChannels> deckLoadGeneration {};
    std::array<std::atomic<std::uint64_t>, kMaxChannels> publishedSourceGeneration {};
    std::array<std::atomic<std::uint64_t>, PadBank::numPads> padLoadGeneration {};
    // Arrangement schedule builds also run in the shared, destructor-drained pool.
    // Advancing this token cancels stale builds and makes Stop authoritative.
    std::atomic<std::uint64_t> arrangementBuildGeneration { 0 };
    std::atomic<int64_t> recordingSampleCounter { 0 };
    std::atomic<bool> recordingSessionActive { false };
    // Rolling capture. Its clock runs only while no take is being started, recorded or
    // finished (rollingClockHeld), so a take's own clock and stamps are exactly as before.
    static constexpr double kRollingHorizonSeconds = 180.0;
    static constexpr double kRollingKeyframeSeconds = 5.0;
    std::atomic<bool> rollingCaptureEnabled { false };
    std::atomic<bool> rollingClockHeld { false };
    std::atomic<std::int64_t> rollingSampleCounter { 0 };
    std::atomic<std::uint32_t> rollingBlocksSinceResume { 0 };
    std::int64_t lastRollingKeyframe = -1;                       // message thread
    struct RollingParam { juce::String id; std::atomic<float>* raw = nullptr; };
    std::vector<RollingParam> rollingParams;                     // message thread, filled once
    std::map<juce::String, std::uint64_t> rollingHashes;         // path -> content hash
    std::vector<stemdeck::events::Event> rollingStateNow();
    stemdeck::stemprint::DriveLog rollingDrive;
    stemdeck::capture::RollingAudio rollingAudio;
    std::array<std::int64_t, stemdeck::capture::RollingAudio::count> rollingLaneWantedAt {};   // message thread
    std::array<std::atomic<std::int64_t>, kMaxChannels> rollingSceneAt {};                     // last block a scene played there
    bool rollingBlockNow = false;                                // audio thread: this block goes to the window
    std::int64_t rollingBlockAt = 0;                             // audio thread
    bool rollingMarkPending = false, rollingRestart = true, rollingKeepRunning = false;        // message thread
    juce::File keptMaster;                                       // the last take came from the window
    struct RollingKeep;
    void restartRollingLog();
    void setRollingLane (int index, int numChannels);
    void serviceRollingLanes();
    std::shared_ptr<RollingKeep> prepareRollingKeep (const juce::File&, double seconds, juce::String& error);
    static void writeRollingKeepAudio (RollingKeep&);
    bool finishRollingKeep (RollingKeep&, juce::String& error);
    int slotForChannelId (ChannelID) const;
    std::atomic<int> currentTakeNumber { 0 };
    std::atomic<float> audioCpuLoad { 0.0f };
    // Monotonic, allocation-free callback heartbeat. The editor compares
    // snapshots on its timer thread instead of guessing from configuration.
    std::atomic<juce::uint64> processedAudioBlockCount { 0 };
    std::atomic<bool> performanceSafeMode { false };
    stemdeck::performance::EmergencyContinuity continuityEngine;
    mutable juce::CriticalSection continuityStatusLock;
    juce::String continuityStatus { "Watching. Nothing has gone wrong" };
    std::atomic<bool> automixAudioActive { false };
    std::atomic<bool> automixStemMorph { false };
    std::atomic<int> automixOutDeck { -1 }, automixInDeck { -1 };
    std::atomic<int> automixRecipe { (int) stemdeck::TransitionRecipe::smooth };
    std::atomic<juce::int64> automixStartSample { 0 }, automixDurationSamples { 1 };
    std::atomic<float> automixAudioProgress { 0.0f };
    std::atomic<int> audioDeadlineMisses { 0 };
    int64_t transportSampleCounter = 0;
    juce::File lastPerformanceEventLogFile;
    juce::File lastArrangementFile;
    juce::File lastIntentStreamFile;
    // The take's crash journal (TakeJournal.h): started with the take, written once a
    // second on the message thread, deleted by a clean Stop.
    std::unique_ptr<juce::Timer> takeJournalTimer;
    stemdeck::takejournal::Info takeJournal;
    std::size_t takeJournalStreamFrom = 0, takeJournalEventsFrom = 0;
    void startTakeJournal (const juce::File& take);
    void checkpointTakeJournal();
    void endTakeJournal();
public:
    // Tests: write the journal now instead of waiting for the next second.
    void checkpointTakeJournalForTesting() { checkpointTakeJournal(); }
private:

    struct StemPrintRun;
    stemdeck::stemprint::DriveLog driveLog;
    std::unique_ptr<juce::ThreadPool> stemPrintPool;
    std::vector<std::shared_ptr<StemPrintRun>> stemPrintRuns;
    bool stemPrintingEnabled = false;
    void startStemPrint (stemdeck::stemprint::DriveLog::Take, juce::int64 lengthSamples);
    void noteStemChainsAtTakeStart();
    void noteStemInsertMove (int chainIndex, const stemdeck::events::Event&);
    void resolveStemFiles (StemPrintRun&, const std::function<bool()>& cancelled);
    // Any thread: a take is running or a channel plays.
    bool isPerforming() const noexcept
    {
        if (isMasterRecording()) return true;
        for (int d = 0; d < numDecks; ++d) if (getBoolParam (deckIds[(size_t) d].play)) return true;
        return false;
    }
    void finishStemPrint (StemPrintRun&);
public:
    // Message thread: a re-drive of one stem (fresh copies of its plug-ins) or of the
    // whole channel (stemprint::kWholeChannel) at another tempo. `why` names what stops it.
    stemdeck::stemprint::RenderSpec makeRedriveSpec (const stemdeck::stemprint::Redrive& r, int stem,
                                                     const stemdeck::offline::TempoTimeMap& map, juce::String& why)
    { return stemdeck::stemprint::redriveSpec (hostGraph, r, stem, map, why); }
    int getChainLatencySamples (HostGraph::Chain chain) const { return hostGraph.getChainLatencySamples (chain); }   // message thread
private:
    std::array<juce::File, kMaxChannels> lastDeckSourceTargets;
    std::array<bool, kMaxChannels> deckEmptyAtTakeStart {};   // beginMasterRecording; see stopMasterRecording
    std::array<juce::File, kMaxChannels> lastDeckPrintedTargets;
    // Pre-allocated audio-thread scratch (sized in prepareToPlay) for mic capture.
    juce::AudioBuffer<float> micScratch;

    // Per-deck beat-grid cache. makeGrid copies two vectors + sorts, so rebuild it
    // only when its inputs change (audio reload or a grid-param edit) rather than
    // every audio block. Audio-thread only.
    struct GridCacheKey
    {
        const void* analysisId = nullptr;
        float bpm = -1.0f, beatOffset = -1.0f, downbeat = -1.0f;
        int   interp = -1, syncMode = -1;
        bool operator!= (const GridCacheKey& o) const noexcept
        {
            const auto bits = [] (float value)
            {
                return std::bit_cast<juce::uint32> (value);
            };
            return analysisId != o.analysisId
                || bits (bpm) != bits (o.bpm)
                || bits (beatOffset) != bits (o.beatOffset)
                || bits (downbeat) != bits (o.downbeat)
                || interp != o.interp || syncMode != o.syncMode;
        }
    };

    // Pre-concatenated APVTS parameter ids per deck. "deck + \"...\"" heap-allocates
    // a juce::String; caching keeps processBlock's per-deck reads allocation-free.
    struct DeckParamIds
    {
        juce::String bpm, beatOffset, downbeat, tempoInterp, syncMode, deckSync, keyTarget, keyMatch, pitch,
                     play, liveKey, keyLock, volume, fader, low, mid, high, filter, revMix, echoMix;
        juce::String displayName;   // "Deck A" — cached constant, so the audio-thread
                                    // capture path doesn't rebuild it every block.
        std::array<juce::String, DeckPlayer::numStemLanes> stemGain, stemPitch, stemFilt, stemSend;
    };
    // Trained neural key model (optional). Applied on top of TrackAnalyzer's
    // DSP key when the model is installed; inert otherwise.
    NeuralKeyEngine neuralKey;
    // Trained neural beat/downbeat tracker (optional). Overrides the DSP
    // beat grid when the model is installed; inert otherwise.
    NeuralBeatEngine neuralBeat;
    std::once_flag neuralAnalysisLoadOnce;
    mutable std::once_flag neuralStemAvailabilityOnce;
    mutable bool neuralStemModelAvailable = false;
    void ensureNeuralAnalysisModelsLoaded();
    // Persistent analysis cache — a re-load skips DSP + neural analysis.
    AnalysisCache analysisCache;

    std::array<DeckParamIds, kMaxChannels> deckIds;
    // Parameter listeners may run on the host's audio thread. They only set these
    // latches; the AsyncUpdater builds vector-owning beat grids on the message
    // thread and atomically publishes them to TrackDeckBody.
    std::array<std::atomic<bool>, kMaxChannels> gridPublishNeeded {};
    std::array<std::atomic<int>, kMaxChannels> warpMarkerRevision {};
    struct UnevenTempo { std::shared_ptr<const TrackAnalysis> analysis; float bpm = 0.0f; bool uneven = false; };
    mutable std::array<UnevenTempo, kMaxChannels> unevenTempo;   // see isDeckTempoUneven
    std::atomic<int> syncRulesNow { 0 };   // BeatSyncEngine::Rules; see adoptStreamRules
    std::atomic<bool> coherentStemPitchNow { true };   // kFlagCoherentStemPitch; see adoptStreamRules
    juce::UndoManager beatGridUndo;
    void cacheDeckParamIds();
    std::vector<BeatSyncEngine::WarpMarker> warpMarkersForGrid (int deckIndex) const;
    BeatSyncEngine::TrackBeatGrid deckGridWithUserMarkers (
        int deckIndex, const TrackAnalysis& analysis) const;
    void publishAllBeatGridEdits();

    // Pad gains were read as getFloatParam("pad" + String(i+1) + "Gain") inside
    // processBlock — that heap-allocates juce::String temporaries on the audio
    // thread every block. Cache the atomic pointers instead: no allocation AND
    // no per-block APVTS string lookup.
    std::array<std::atomic<float>*, PadBank::numPads> padGainParams {};
    std::array<std::atomic<float>*, 4> masterStemGainParams {};
    std::array<std::atomic<float>*, 4> masterStemMuteParams {};
    std::array<std::atomic<float>*, 4> masterStemSoloParams {};

    struct DeckPerformanceState
    {
        bool play = false;
        bool keyLock = false;
        bool liveKey = false;
        bool deckSync = true;
        float bpm = 120.0f;
        float volume = 0.0f;
        float fader = 1.0f;
        float pitch = 0.0f;
        float beatOffset = 0.0f;
        float downbeat = 0.0f;
        float low = 0.0f;
        float mid = 0.0f;
        float high = 0.0f;
        float filter = 0.0f;
        float revMix = 0.0f;
        float echoMix = 0.0f;
        // What the channel reached the mix at: mute x solo x crossfader. Negative
        // until the first block of a take logs it.
        float send = -1.0f;
        int tempoInterpretation = 0;
        int syncMode = 0;
    };

    std::array<DeckPerformanceState, kMaxChannels> lastDeckPerformanceState;
    bool lastMicMonitor = false;
    bool lastHostSync = true;
    bool lastBeatSync = false;
    float lastCrossfader = 0.5f;
    float lastMasterBpm = 120.0f;
    float lastMicGain = -12.0f;
    float lastMasterGain = 0.0f;
    float lastLimiterCeiling = -1.0f;
    float lastMasterFxX = 0.5f;
    float lastMasterFxY = 0.0f;
    float lastSmartMasterAmount = 0.8f;
    int lastSmartMasterMode = 0;
    bool lastSmartMasterOn = false;
    int lastTransitionFrom = 0, lastTransitionTo = 1, lastTransitionCurve = 0;
    std::array<float, 4> lastMasterStemGain { 100.0f, 100.0f, 100.0f, 100.0f };
    std::array<bool, 4> lastMasterStemMute { false, false, false, false };
    std::array<bool, 4> lastMasterStemSolo { false, false, false, false };

    // Audio-thread mirror of the persisted deck<N>CfSide properties.
    std::array<std::atomic<int>, numDecks> cfSideCache {};
    std::unique_ptr<stemdeck::events::Dispatcher> eventDispatcher;

    // Pinned stem tier per channel, stored as tier + 1 (0 = not pinned). Set by replay.
    std::array<std::atomic<int>, kMaxChannels> pinnedStemTier {};
    // Hot cues and loop start per channel, seconds, for the stem separators' order
    // (read on their workers). Refreshed on the message thread at 30 Hz; <= 0 unset.
    std::array<std::array<std::atomic<double>, numHotCues + 1>, kMaxChannels> stemFocusSeconds {};
    void refreshStemFocusPoints();
    std::atomic<int> stemTierReplayMisses { 0 };
    void installFastStemLanes (int deckIndex);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainPluginProcessor)
};
