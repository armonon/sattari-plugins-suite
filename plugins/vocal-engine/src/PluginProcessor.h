// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <sattari_audio_core/rack/SattariRackHistory.h>
#include <sattari_audio_core/SattariRealtime.h>
#include "Params.h"
#include "Scope.h"
#include "Presets.h"
#include "dsp/Analyzer.h"
#include "dsp/Dynamics.h"
#include "rack/VeRack.h"

namespace ve
{
// One editable change the Assistant (or a Quick Action) proposes. Every change is a real
// control: a host parameter, or a setting pinned in the working architecture. Nothing is
// hidden; each change is listed, applied in one undo step and can be compared or undone.
struct Edit
{
    enum Kind { Param, Pin, Unpin } kind = Param;
    juce::String id;       // Param: parameter ID; Pin/Unpin: EP id (epInfo().id)
    float value = 0.0f;    // Param: actual (not normalised) value
    juce::String label;    // what the user sees
};
using Plan = std::vector<Edit>;

// What the editor reads every frame (published by the audio thread).
struct LiveView
{
    EngineSettings settings {};
    float activity = 0.0f, energy = 0.0f, delivery = 0.0f, onset = 0.0f, sustain = 0.0f, whisper = 0.0f;
    float loudA = -100.0f, loudB = -100.0f, matchTrimDb = 0.0f;
    int leadNote = -1, throws = 0;
    int harmonyNotes[4] { -1, -1, -1, -1 };
    int choirNotes[4] { -1, -1, -1, -1 };
};
} // namespace ve

class VocalEngineProcessor final : public juce::AudioProcessor,
                                   private juce::AsyncUpdater,
                                   private juce::Timer,
                                   private juce::AudioProcessorParameter::Listener
{
public:
    // Control values update every 32 samples, counted from the start of playback,
    // so output is identical whatever block size the host uses.
    static constexpr int controlChunk = 32;
    // State schema: 1 = v0.1 XML of the fixed chain, 2 = binary rack state with scenes and A/B,
    // 3 = v0.3: adds the working architecture (Studio / Assistant edits) to every snapshot,
    // 4 = v0.4: the second knob is Motion; every older session is from the Lock era.
    static constexpr int stateVersion = 4;
    // Largest latency one slot may report (Face and Glass Choir are the long ones).
    static constexpr int maximumSlotLatency = 16384;
    static constexpr double voiceCaptureSeconds = 10.0;

    VocalEngineProcessor();
    ~VocalEngineProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void reset() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Vocal Engine"; }
    bool acceptsMidi() const override { return true; }   // kept so hosts see the same plugin as v0.3; MIDI is ignored
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    // At least 10 s; longer when the current Space settings ring longer (Echo feedback).
    double getTailLengthSeconds() const override { return juce::jmax (10.0, (double) tailSeconds.load (std::memory_order_relaxed)); }

    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;
    // Like setStateInformation, but returns the outcome. Everything that can be understood is
    // loaded (unknown parameters ignored, missing ones at their defaults, out-of-range values
    // clamped to their legal grid, an unknown preset index kept as a custom preset, a newer
    // version loaded as far as this build understands it); the repairs are listed in the
    // load report. Only unreadable data is refused, and a refused state changes nothing.
    juce::Result restoreState (const void* data, int sizeInBytes);

    // The outcome of the most recent session load (setStateInformation / restoreState).
    // Any thread may read it; the editor shows it when revision moves.
    struct StateLoadReport
    {
        enum class Outcome { none, loaded, repaired, refused };
        Outcome outcome = Outcome::none;
        juce::String summary;          // one line for the user; empty when nothing to say
        juce::StringArray details;     // one line per repair, or the reason for refusal
        unsigned revision = 0;         // increments on every load attempt
    };
    StateLoadReport getLastStateLoadReport() const;
    unsigned stateLoadReportRevision() const noexcept { return loadReportRevision.load(); }
    juce::AudioProcessorParameter* getBypassParameter() const override;

    // ---- Presets, history, scenes and A/B (message thread) ----
    void loadPreset (int index);                 // factory; honours Smart Lock
    // Records one undo step (the rack, the working architecture, the selected scene and A/B
    // side and every stored scene and A/B slot). A capture identical to the newest step is
    // dropped, so calling this before an edit that also begins a parameter gesture (which
    // records a step by itself) gives one step, not two.
    void captureUndo();
private:
    struct InternalEdit;
public:
    // Everything done while one of these lives is a single undo step: menus and Assistant flows
    // that change several controls, A/B sides or the comparison slot at once. Message thread.
    class OneUndoStep
    {
    public:
        explicit OneUndoStep (VocalEngineProcessor&);
        ~OneUndoStep();
    private:
        VocalEngineProcessor& owner;
        const juce::ScopedLock lock;
        std::unique_ptr<InternalEdit> internal;
    };
    // Gestures that arrive off the message thread are recorded here (called by the async
    // updater; tests may call it to flush).
    void flushPendingGestureUndo();
    bool canUndo() const;
    bool canRedo() const;
    void undo();
    void redo();
    void selectScene (int index);
    int selectedScene() const;
    void selectAB (int index);
    int selectedAB() const;
    void copyAB();
    void setComparison (int side, const juce::ValueTree& snapshotTree);
    juce::ValueTree currentSnapshot() { return snapshot(); }
    juce::ValueTree comparisonSnapshot (int side);   // the live state for the selected side

    // ---- User presets (message thread) ----
    static juce::File userPresetFolder();
    static juce::File userDataFolder();
    juce::Result saveUserPreset (const juce::String& name);
    juce::Result loadUserPreset (const juce::File& file);   // honours Smart Lock
    juce::String presetDisplayName() const;

    // ---- Working architecture: Studio Mode and the Assistant (message thread) ----
    ve::Preset workingArch() const;
    void setWorkingArch (const ve::Preset& p, bool undoable = true);
    // NaN unpins. Repeated edits of the same pin within pinCoalesceMs of each other (mouse
    // wheel, arrow keys, typed values) form one undo step. For a drag, wrap the edits in
    // beginPinEdit / endPinEdit: one step for the whole drag, whatever its length.
    void setPinned (int ep, float value);
    void beginPinEdit (int ep);
    void endPinEdit();
    static constexpr double pinCoalesceMs = 500.0;
    // Applies a plan in one undo step. Returns the labels of what changed.
    juce::StringArray applyPlan (const ve::Plan& plan);

    // ---- Learn My Voice capture (message thread starts and reads; the audio thread writes) ----
    void startVoiceCapture();
    bool isCapturingVoice() const { return captureRequested.load() != captureCompleted.load(); }
    float voiceCaptureProgress() const;
    bool takeVoiceCapture (juce::AudioBuffer<float>& out, double& sampleRateOut);   // false until finished

    // ---- Rack (message thread) ----
    int slotType (int slot) const;
    bool slotBypassed (int slot) const;
    void selectModule (int slot, int type);
    void setSlotBypass (int slot, bool bypassed);
    void moveModule (int slot, int direction);
    void resetChain();
    const ve::rack::ControlInfo& controlInfo (int type, int control) const;
    float effectiveValue (int slot, int control) const;
    int mappingTarget (int macro, int mapping) const;
    void setMappingTarget (int macro, int mapping, int target);
    // Sets one parameter by ID to an actual (not normalised) value, as a single host gesture.
    void set (const juce::String& id, float actual);
    float value (const juce::String& id) const;

    int getLatencyForQuality (int quality) const;
    int rackLatency() const { return currentRackLatency.load(); }
    int preparedUnitCount() const { return units.preparedCount(); }
    int installedUnitCount() const { return units.installedCount(); }
    double getSampleRateForAnalysis() const { return sr; }

    juce::AudioProcessorValueTreeState apvts;

    // Read by the editor.
    std::atomic<float> dotX { 0.5f }, dotY { 0.5f }, activity { 0.0f }, inPeak { 0.0f }, outPeak { 0.0f };
    std::array<std::atomic<float>, ve::NumKnobs> effectiveKnobs;
    std::atomic<int> currentPreset { 0 };   // factory index; -1 = a user preset or a session's own (custom)
    std::atomic<unsigned> uiRevision { 0 };
    std::atomic<int> editorDetails { 0 };   // 1: the main screen shows Sound Shaping (saved with the session)
    std::atomic<int> editorMore { 0 };      // 1: the main screen shows More (Quality, Key, Scale, Expression, Morph, Smart Lock, Copy, Match)
    std::atomic<int> editorWidth { 0 };   // last editor width the user chose (saved with the session; 0 = default)
    sattari::rack::CallbackCpuMeter cpuMeter;
    sattari::rt::AtomicSnapshot<ve::LiveView> liveView;
    ve::scope::Tap scopeTap;   // dry (latency-aligned) and output, for the Scope panel

private:
    struct Frame
    {
        std::array<int, ve::rack::slots> types {};
        std::array<bool, ve::rack::slots> bypass {};
        std::array<std::array<float, ve::rack::controls>, ve::rack::slots> values {};
    };
    struct SlotParams
    {
        std::atomic<float>* type = nullptr;
        std::atomic<float>* bypass = nullptr;
        std::array<std::atomic<float>*, ve::rack::controls> values {};
    };

    void updateControl();
    // Returns false when a slot produced a non-finite sample (the run is then silenced).
    bool processRun (const float* inL, const float* inR, float* outL, float* outR, int n, bool chunkStart);
    void recoverPoisonedSlots();
    void applyQuality (int quality);
    bool readFrame();
    void updateRackLatency (int chunk);
    void handleAsyncUpdate() override;
    void readMixer (ve::MixerSettings& m) const;

    // One undo step: everything a recall can change, so undo and redo put back the selected
    // scene and A/B side together with the stored slots (the trees are shared, never edited
    // in place, so a step costs a few handles plus the live tree).
    struct HistoryState
    {
        juce::ValueTree live;
        std::array<juce::ValueTree, 3> scenes;
        std::array<juce::ValueTree, 2> comparisons;
        int scene = 0, ab = 0;
    };
    HistoryState historyState();
    void restoreHistory (const HistoryState& h);
    bool recordStep (HistoryState h);

    juce::ValueTree snapshot();
    // Applies a canonical snapshot (see repairSnapshot): only parameters whose value differs
    // change, each inside a host gesture.
    void restore (const juce::ValueTree& paramsTree, int preset);
    void prepareTypesIn (const juce::ValueTree& paramsTree);
    void prepareUnit (int slot, int type);
    void selectModuleInternal (int slot, int type);

    // State loading. A canonical snapshot holds every parameter of this build exactly once
    // (unknown dropped, missing at default, values clamped to their grid), a "preset"
    // property in -1 (custom) .. getNumPrograms()-1, and exactly one well-formed ARCH child,
    // last. Every snapshot the processor stores or writes is canonical, so it always reloads.
    enum class Schema { v1, v2, v3, v4 };   // v4: current (Motion); v1-v3: Lock era
    struct LoadLog
    {
        int unknown = 0, missing = 0, adjusted = 0, duplicates = 0;
        juce::StringArray notes;
        void note (const juce::String& s) { notes.addIfNotAlreadyThere (s); }
        bool repaired() const { return unknown + missing + adjusted + duplicates > 0 || ! notes.isEmpty(); }
    };
    juce::ValueTree repairSnapshot (const juce::ValueTree& tree, Schema schema, int preset, LoadLog& log) const;
    bool isCanonical (const juce::ValueTree& tree) const;
    int validPreset (const juce::var& v, Schema schema) const;   // -2 if not a valid index
    juce::Result restoreStateInternal (const void* data, int sizeInBytes, LoadLog& log);
    void publishLoadReport (const juce::Result& r, const LoadLog& log);
    void notifyProgramChanged();

    // Undo from parameter gestures (AudioProcessorParameter::Listener).
    void parameterValueChanged (int, float) override {}
    void parameterGestureChanged (int index, bool starting) override;
    bool internalEditOnThisThread() const noexcept;
    struct InternalEdit   // marks the processor's own parameter changes (held under storageLock)
    {
        explicit InternalEdit (VocalEngineProcessor& o);
        ~InternalEdit();
        VocalEngineProcessor& owner;
        juce::Thread::ThreadID previous;
    };
    void publishArch();
    void applyPresetWithSmartLock (const ve::Preset& incoming, const juce::NamedValueSet* extraParams, int factoryIndex);

    std::atomic<float>* knobParams[ve::NumKnobs] {};
    std::atomic<float>* modeParams[ve::NumKnobs] {};
    std::atomic<float>* mapLockParams[ve::NumKnobs] {};
    std::array<std::atomic<float>*, ve::NumKnobs * ve::detailsPerKnob> detailParams {};
    std::array<std::array<std::atomic<float>*, ve::NumBusProps>, ve::NumBuses> busParams {};
    std::atomic<float>* inGainParam = nullptr;
    std::atomic<float>* outGainParam = nullptr;
    std::atomic<float>* expressionParam = nullptr;
    std::atomic<float>* keyParam = nullptr;
    std::atomic<float>* scaleParam = nullptr;
    std::atomic<float>* qualityParam = nullptr;
    std::atomic<float>* bypassParam = nullptr;
    std::atomic<float>* morphAmountParam = nullptr;
    std::atomic<float>* morphTargetParam = nullptr;
    std::atomic<float>* abMatchParam = nullptr;
    std::atomic<bool> snapControlsPending { false };   // a host state load: controls jump, no glide

    double sr = 48000.0;
    int unitBlock = controlChunk;
    double bpm = 120.0;
    juce::int64 sampleCounter = 0;
    bool firstControl = true;
    bool enginePrepared = false;
    int activeQuality = -1;
    int wantedQuality = 0;                  // read on the control grid; applied under the realign duck
    unsigned poisonedSlots = 0;             // slots that produced NaN/Inf: reset at the next chunk start
    std::atomic<float> tailSeconds { 10.0f };
    int mixLookahead = 72;

    std::array<float, ve::NumKnobs> knobSmoothed {};
    float expression = 0.5f;
    float inGainTarget = 1.0f, inGain = 1.0f;
    float outGainTarget = 1.0f, outGain = 1.0f;
    float bypassTarget = 0.0f, bypassMix = 0.0f;
    float gainCoef = 0.0f;

    ve::Gate gate;
    ve::Limiter limiter;
    ve::PerformanceAnalyzer analyzer;
    ve::DelayLine bypassL, bypassR;

    // ---- Working architecture ----
    // The message thread owns `working` and publishes a compiled copy; the audio thread
    // takes it with a try-lock when the revision moves (keeping its previous copy otherwise).
    ve::Preset working;                                  // under storageLock
    ve::CompiledArch archShared;                         // under archLock
    ve::CompiledArch archLocal;                          // audio thread
    std::vector<ve::CompiledArch> factoryCompiled;       // read-only after construction
    juce::SpinLock archLock;
    std::atomic<unsigned> archRevision { 1 };
    unsigned archSeen = 0;

    // ---- Loudness matching (A/B and bypass) ----
    struct KMeter
    {
        ve::Biquad shelfL, shelfR, hpL, hpR;
        double power = 0.0, coef = 0.0;
        double seconds = 0.0;
        void prepare (double rate)
        {
            shelfL.highShelf (rate, 1681.0, 4.0); shelfR.highShelf (rate, 1681.0, 4.0);
            hpL.highpass (rate, 38.0, 0.5); hpR.highpass (rate, 38.0, 0.5);
            coef = std::exp (-1.0 / (rate * 3.0));
            power = 0.0; seconds = 0.0;
        }
        void push (float l, float r, double dt)
        {
            const float a = hpL.process (shelfL.process (l)), b = hpR.process (shelfR.process (r));
            const double p = 0.5 * ((double) a * a + (double) b * b);
            if (p > 1.0e-8) { power = p + coef * (power - p); seconds += dt; }
        }
        float lufs() const { return seconds < 0.75 ? -100.0f : (float) (-0.691 + 10.0 * std::log10 (std::max (power, 1.0e-12))); }
    };
    std::array<KMeter, 2> abMeters;
    KMeter dryMeter, wetMeter;
    std::atomic<int> activeABSide { 0 };
    float matchTrim = 1.0f, bypassTrim = 1.0f, matchTarget = 1.0f, bypassTrimTarget = 1.0f;

    // ---- Learn My Voice capture ----
    // Generations instead of flags: the message thread only bumps captureRequested; the audio
    // thread alone resets its write position when it sees a new request, and publishes which
    // request it is writing (captureActive) and which one finished (captureCompleted). The
    // buffer is reallocated only in prepareToPlay, and the message thread reads it under
    // prepareLock, so a re-arm or a re-prepare can never interleave with a write or a copy.
    std::vector<float> captureBuffer;
    std::atomic<int> captureRequested { 0 }, captureActive { 0 }, captureCompleted { 0 };
    std::atomic<int> captureWritten { 0 }, captureSize { 0 };
    int captureSeen = 0, captureDone = 0, captureWrite = 0;   // audio thread (and prepareToPlay)
    int captureTaken = 0;                                     // message thread, under prepareLock

    // ---- Rack engine (shared with Sattari Modular) ----
    ve::rack::StageContext context;
    std::array<sattari::rack::SlotState<ve::rack::controls>, ve::rack::slots> slotStates;
    // The sends a Layers slot writes go through the same latency budgets as the signal, slot by
    // slot, so a module with latency between Layers and Space does not make the returns early.
    // Six sends plus their weight; a slot with no budget passes them through untouched.
    std::array<sattari::rack::LatencyDelay, ve::rack::slots> sendDelays;
    std::array<int, ve::rack::slots> sendDelayBudget {};
    sattari::rack::UnitTable<ve::rack::Unit, ve::rack::slots, ve::rack::typeCount> units;
    std::array<SlotParams, ve::rack::slots> slotParams;
    std::array<std::atomic<float>*, ve::rack::macros> macroValues {};
    std::array<std::array<sattari::rack::MacroMapping, ve::rack::mappings>, ve::rack::macros> macroMaps;
    sattari::rack::EditRevision editRevision;
    Frame frame;
    juce::AudioBuffer<float> rackBuffer, dryScratch;
    juce::MidiBuffer noMidi;
    sattari::rack::OutputGuard outputGuard;
    std::atomic<bool> transitionPending { false };   // set by recalls and presets: blend the next block in
    // Moves are carried out on the audio thread: the message thread swaps the slot
    // parameters and queues the move, tagged with its edit revision; the audio thread, on
    // the first frame that includes the move, swaps the two slots' units and slot states
    // (pointer and buffer swaps, no allocation), so a moved module keeps running.
    struct PendingMove { unsigned tag = 0; int a = 0, b = 0; };
    static constexpr int moveQueueSize = 64;
    juce::AbstractFifo moveFifo { moveQueueSize };
    std::array<PendingMove, moveQueueSize> moveQueue {};
    mutable juce::SpinLock unitsLock;     // message-thread unit lookups vs. the audio thread's row swaps
    mutable juce::CriticalSection infoLock;
    mutable std::array<std::unique_ptr<ve::rack::Unit>, ve::rack::typeCount> infoUnits;   // control metadata only, never prepared
    bool applyMoves (unsigned revision, bool force);
    bool movesDue (unsigned revision);
    std::atomic<int> currentRackLatency { 0 };
    enum class Realign { idle, ducking, moveDucking, refilling };
    Realign realign = Realign::idle;
    int realignRemaining = 0;
    std::atomic<int> publishedLatency { -1 };
    // ---- Lock order (B3) ----
    // storageLock -> prepareLock -> unitsLock. A thread may take a later lock while holding
    // an earlier one, never the other way round: prepareToPlay, restore, undo/redo, scene and
    // A/B selection, selectModule, moveModule and setComparison all take storageLock first.
    // infoLock, archLock and reportLock are leaves (nothing is taken while holding them).
    // The audio thread only ever try-locks (archLock, unitsLock).
    juce::CriticalSection prepareLock;

    // ---- History (message thread, under storageLock) ----
    mutable juce::CriticalSection storageLock;
    sattari::rack::UndoStack<HistoryState> history;
    sattari::rack::SnapshotBank<juce::ValueTree, 3> scenes;
    sattari::rack::SnapshotBank<juce::ValueTree, 2> comparisons;

    // Internal edits: gestures from the processor's own parameter changes are not user edits.
    int internalDepth = 0;                                        // under storageLock
    std::atomic<juce::Thread::ThreadID> internalThread { nullptr };
    // Gesture coalescing: one step when the first of overlapping gestures begins.
    std::unique_ptr<std::atomic<float>[]> gestureStartValue;      // normalised, any thread
    std::unique_ptr<std::atomic<bool>[]> gestureStartPending, gestureEndPending;
    std::atomic<bool> gesturesPending { false };
    // Ended gestures, in order, from any thread (see pushGestureEnd); the fallback arrays catch
    // what does not fit. gestureEpoch counts begins: ends with the same epoch form one step.
    struct GestureEnd { std::atomic<uint32_t> seq { 0 }; int index = 0; float start = 0.0f, end = 0.0f; uint32_t epoch = 0; };
    std::array<GestureEnd, 256> gestureRing;
    std::atomic<uint32_t> gestureWrite { 0 }, gestureReadPublished { 0 }, gestureEpoch { 0 }, gestureDiscardBelow { 0 };
    std::unique_ptr<std::atomic<float>[]> gestureFallbackStart;
    bool pushGestureEnd (int index, float start, float end, uint32_t epoch) noexcept;
    // The audio thread never calls triggerAsyncUpdate() (it can take a lock on Linux): it sets
    // this flag, and a message-thread timer turns it into the async update.
    std::atomic<bool> audioWantsUpdate { false };
    void timerCallback() override;
    std::atomic<bool> programChangePending { false };            // a recall changed the program: tell the host (async)
    int numParams = 0;
    // Pin coalescing (under storageLock).
    int pinCoalesceEp = -1;
    double pinCoalesceUntil = 0.0;
    bool pinEditOpen = false;
    int undoBatchDepth = 0;   // OneUndoStep nesting (under storageLock)
    double pinEditStartedAt = 0.0;
    bool pinWindowFromPin = false;   // the coalescing window was opened by pinning, not by an edit
    static constexpr double pinDragLimitMs = 30000.0;

    mutable juce::CriticalSection reportLock;
    StateLoadReport lastLoadReport;                               // under reportLock
    std::atomic<unsigned> loadReportRevision { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalEngineProcessor)
};
