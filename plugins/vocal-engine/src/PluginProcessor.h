// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <sattari_audio_core/rack/SattariRackHistory.h>
#include <sattari_audio_core/SattariRealtime.h>
#include "Params.h"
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

class VocalEngineProcessor final : public juce::AudioProcessor, private juce::AsyncUpdater
{
public:
    // Control values update every 32 samples, counted from the start of playback,
    // so output is identical whatever block size the host uses.
    static constexpr int controlChunk = 32;
    // State schema: 1 = v0.1 XML of the fixed chain, 2 = binary rack state with scenes and A/B,
    // 3 = v0.3: adds the working architecture (Studio / Assistant edits) to every snapshot.
    static constexpr int stateVersion = 3;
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
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 10.0; }

    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;
    // Like setStateInformation, but says why a state was refused. A refused state changes nothing.
    juce::Result restoreState (const void* data, int sizeInBytes);
    juce::AudioProcessorParameter* getBypassParameter() const override;

    // ---- Presets, history, scenes and A/B (message thread) ----
    void loadPreset (int index);                 // factory; honours Smart Lock
    void captureUndo();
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
    void setPinned (int ep, float value);        // NaN unpins
    // Applies a plan in one undo step. Returns the labels of what changed.
    juce::StringArray applyPlan (const ve::Plan& plan);

    // ---- Learn My Voice capture (message thread starts and reads; the audio thread writes) ----
    void startVoiceCapture();
    bool isCapturingVoice() const { return captureArmed.load(); }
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
    std::atomic<int> currentPreset { 0 };
    std::atomic<unsigned> uiRevision { 0 };
    sattari::rack::CallbackCpuMeter cpuMeter;
    sattari::rt::AtomicSnapshot<ve::LiveView> liveView;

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
    void processRun (const float* inL, const float* inR, float* outL, float* outR, int n);
    void applyQuality (int quality);
    bool readFrame();
    void updateRackLatency (int chunk);
    void handleAsyncUpdate() override;
    void readMixer (ve::MixerSettings& m) const;

    juce::ValueTree snapshot();
    void restore (const juce::ValueTree& paramsTree, int preset);
    void prepareTypesIn (const juce::ValueTree& paramsTree);
    void prepareUnit (int slot, int type);
    void selectModuleInternal (int slot, int type);
    juce::Result validParams (const juce::ValueTree& tree, bool legacy) const;
    juce::ValueTree defaultsWith (const juce::ValueTree& legacy) const;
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

    double sr = 48000.0;
    int unitBlock = controlChunk;
    double bpm = 120.0;
    juce::int64 sampleCounter = 0;
    bool firstControl = true;
    bool enginePrepared = false;
    int activeQuality = -1;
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
    std::vector<float> captureBuffer;
    std::atomic<bool> captureArmed { false }, captureReady { false };
    std::atomic<int> captureWritten { 0 };

    // ---- Rack engine (shared with Sattari Modular) ----
    ve::rack::StageContext context;
    std::array<sattari::rack::SlotState<ve::rack::controls>, ve::rack::slots> slotStates;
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
    juce::CriticalSection prepareLock;

    // ---- History (message thread, under storageLock) ----
    mutable juce::CriticalSection storageLock;
    sattari::rack::UndoStack<juce::ValueTree> history;
    sattari::rack::SnapshotBank<juce::ValueTree, 3> scenes;
    sattari::rack::SnapshotBank<juce::ValueTree, 2> comparisons;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalEngineProcessor)
};
