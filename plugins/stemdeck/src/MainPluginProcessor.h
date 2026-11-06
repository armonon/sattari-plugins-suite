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
#include "MidiMappingManager.h"
#include "PadBank.h"
#include "PerformanceRecorder.h"
#include "StemProvider.h"
#include "RealTimeStemSeparator.h"
#include "TransportSync.h"
#include "WarpEngine.h"
#include "DeckFX.h"
#include "Channel.h"
#include "TrackDeckBody.h"
#include "InputBody.h"
#include "MidiInstrumentBody.h"
#include "MidiCapture.h"
#include "GraphSnapshot.h"
#include "MasterFx.h"
#include "MasterMonitor.h"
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
    bool matchDecksToLeader (int leaderIndex, int quantumBeats = 1);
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
    juce::File stopMasterRecording();
    bool isMasterRecording() const noexcept { return recordingSessionActive.load (std::memory_order_acquire); }
    juce::File getMasterRecordingTarget() const { return masterRecorder.getTargetFile(); }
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
    int getIntentCaptureTargetCount() const noexcept
    { return (int) stemdeck::events::ParamId::count; }
    juce::File getLastIntentStreamFile() const { return lastIntentStreamFile; }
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
    // ── Live MIDI capture (edit what you played, after you played it) ────────
    // Runs alongside master recording; notes are timestamped in samples and
    // converted to beats on read, so a later tempo change re-renders correctly.
    std::vector<MidiCapture::CapturedNote> getCapturedMidiNotes (double bpm) const;
    std::vector<MidiCapture::CapturedExpression> getCapturedMidiExpression(double bpm) const;
    int  getCapturedMidiEventCount() const noexcept { return midiCapture.getNumEvents(); }
    bool didMidiCaptureOverflow() const noexcept    { return midiCapture.overflowed(); }

    juce::String getChannelName (int index) const;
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

    std::atomic<bool> applyingEvent { false };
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
        bool canPrepare = false;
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
    // FX-rack introspection for the Sattari FX panel (chainIndex maps to HostGraph::Chain).
    int getChainPluginCount (int chainIndex) const { return hostGraph.getChainPluginCount ((HostGraph::Chain) chainIndex); }
    juce::String getChainPluginName (int chainIndex, int i) const { return hostGraph.getChainPluginName ((HostGraph::Chain) chainIndex, i); }
    juce::AudioProcessor* getChainPluginProcessor (int chainIndex, int i) const { return hostGraph.getChainPluginProcessor ((HostGraph::Chain) chainIndex, i); }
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
    void restoreFileAssignmentsFromState();
    void setStatePathProperty (const juce::Identifier& property, const juce::String& path);
    void applyPremiumStemMix (int deckIndex);
    // StringRef (not String) so literal-id reads on the audio thread don't heap-
    // allocate a juce::String on every call.
    float getFloatParam (juce::StringRef id) const;
    bool getBoolParam (juce::StringRef id) const;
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

    juce::AudioProcessorValueTreeState apvts;
    RetrospectiveRecorder retrospectiveRecorder;
    juce::AudioFormatManager formatManager;
    stemdeck::MusicalSceneEngine musicalScenes;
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
    // instance multiplied idle threads in large DAW sessions, while neural refine is
    // intentionally serialised below and gained no throughput from the extra pair.
    std::unique_ptr<juce::ThreadPool> loadPool { std::make_unique<juce::ThreadPool> (2) };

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
    PerformanceRecorder performanceRecorder;
    stemdeck::LiveLooper liveLooper;
    TransportSync sync;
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
    float limiterEnvelope = 1.0f;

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
    std::atomic<int> currentTakeNumber { 0 };
    std::atomic<float> audioCpuLoad { 0.0f };
    // Monotonic, allocation-free callback heartbeat. The editor compares
    // snapshots on its timer thread instead of guessing from configuration.
    std::atomic<juce::uint64> processedAudioBlockCount { 0 };
    std::atomic<bool> performanceSafeMode { false };
    stemdeck::performance::EmergencyContinuity continuityEngine;
    mutable juce::CriticalSection continuityStatusLock;
    juce::String continuityStatus { "Continuity monitoring ready" };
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
    std::array<juce::File, kMaxChannels> lastDeckSourceTargets;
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
        juce::String bpm, beatOffset, downbeat, tempoInterp, syncMode, deckSync, keyTarget, pitch,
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
    // ORT inference owns large temporary activation buffers. Serialising optional
    // refinement stops a restored multi-deck set from multiplying that RAM/CPU
    // burst while the audio engine is trying to become performance-ready.
    std::mutex neuralRefineMutex;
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

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainPluginProcessor)
};
