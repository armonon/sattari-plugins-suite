// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Params.h"
#include "Presets.h"
#include "dsp/Analyzer.h"
#include "dsp/Doubler.h"
#include "dsp/Dynamics.h"
#include "dsp/Lock.h"
#include "dsp/Presence.h"
#include "dsp/Space.h"
#include "dsp/Texture.h"

class VocalEngineProcessor final : public juce::AudioProcessor
{
public:
    // Control values update every 32 samples, counted from the start of playback,
    // so output is identical whatever block size the host uses.
    static constexpr int controlChunk = 32;

    VocalEngineProcessor();
    ~VocalEngineProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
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
    juce::AudioProcessorParameter* getBypassParameter() const override;

    void loadPreset (int index);
    void storeSnapshot (int slot);
    void recallSnapshot (int slot);
    bool hasSnapshot (int slot) const;
    int getLatencyForQuality (int quality) const;

    juce::UndoManager undoManager;
    juce::AudioProcessorValueTreeState apvts;

    // Read by the editor.
    std::atomic<float> dotX { 0.5f }, dotY { 0.5f }, activity { 0.0f }, inPeak { 0.0f }, outPeak { 0.0f };
    std::array<std::atomic<float>, ve::NumKnobs> effectiveKnobs;
    std::atomic<int> currentPreset { 0 };

private:
    void updateControl();
    void processRun (const float* inL, const float* inR, float* outL, float* outR, int n);
    void applyQuality (int quality);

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
    double bpm = 120.0;
    juce::int64 sampleCounter = 0;
    bool firstControl = true;
    int activeQuality = -1;
    int mixLookahead = 72;

    std::array<float, ve::NumKnobs> knobSmoothed {};
    float expression = 0.5f;
    float inGainTarget = 1.0f, inGain = 1.0f;
    float outGainTarget = 1.0f, outGain = 1.0f;
    float bypassTarget = 0.0f, bypassMix = 0.0f;
    float gainCoef = 0.0f;

    ve::Gate gate;
    ve::LockStage pitch;
    ve::PresenceProcessor presence;
    ve::ImpactProcessor impact;
    ve::TextureProcessor texture;
    ve::Doubler doubler;
    ve::SpaceProcessor space;
    ve::Limiter limiter;
    ve::PerformanceAnalyzer analyzer;
    ve::DelayLine bypassL, bypassR;

    std::array<juce::ValueTree, 4> snapshots;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalEngineProcessor)
};
