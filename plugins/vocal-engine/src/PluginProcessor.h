// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <sattari_audio_core/rack/SattariRackHistory.h>
#include "Params.h"
#include "Presets.h"
#include "dsp/Analyzer.h"
#include "dsp/Dynamics.h"
#include "rack/VeRack.h"

class VocalEngineProcessor final : public juce::AudioProcessor, private juce::AsyncUpdater
{
public:
    // Control values update every 32 samples, counted from the start of playback,
    // so output is identical whatever block size the host uses.
    static constexpr int controlChunk = 32;
    // State schema: 1 = v0.1 XML of the fixed chain, 2 = binary rack state with scenes and A/B.
    static constexpr int stateVersion = 2;
    // Largest latency one slot may report (Face and Glass Choir are the long ones).
    static constexpr int maximumSlotLatency = 16384;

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
    double getTailLengthSeconds() const override { return 8.0; }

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
    void loadPreset (int index);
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

    juce::AudioProcessorValueTreeState apvts;

    // Read by the editor.
    std::atomic<float> dotX { 0.5f }, dotY { 0.5f }, activity { 0.0f }, inPeak { 0.0f }, outPeak { 0.0f };
    std::array<std::atomic<float>, ve::NumKnobs> effectiveKnobs;
    std::atomic<int> currentPreset { 0 };
    std::atomic<unsigned> uiRevision { 0 };
    sattari::rack::CallbackCpuMeter cpuMeter;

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

    juce::ValueTree snapshot();
    void restore (const juce::ValueTree& paramsTree, int preset);
    void prepareTypesIn (const juce::ValueTree& paramsTree);
    void prepareUnit (int slot, int type);
    void selectModuleInternal (int slot, int type);
    juce::Result validParams (const juce::ValueTree& tree, bool legacy) const;
    juce::ValueTree defaultsWith (const juce::ValueTree& legacy) const;

    std::atomic<float>* knobParams[ve::NumKnobs] {};
    std::atomic<float>* modeParams[ve::NumKnobs] {};
    std::atomic<float>* mapLockParams[ve::NumKnobs] {};
    std::atomic<float>* inGainParam = nullptr;
    std::atomic<float>* outGainParam = nullptr;
    std::atomic<float>* expressionParam = nullptr;
    std::atomic<float>* keyParam = nullptr;
    std::atomic<float>* scaleParam = nullptr;
    std::atomic<float>* qualityParam = nullptr;
    std::atomic<float>* bypassParam = nullptr;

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
