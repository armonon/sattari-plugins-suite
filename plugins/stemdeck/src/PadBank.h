#pragma once

#include <JuceHeader.h>
#include "SamplePad.h"
#include "TransportSync.h"

class PadBank
{
public:
    static constexpr int numPads = 8;

    void prepare (double sampleRate);
    void setPadAudio (int index, std::shared_ptr<const DeckPlayer::LoadedAudio> audio);
    juce::String getPadPath (int index) const;
    void triggerPad (int index);
    void stopPad (int index);
    void setLooperEnabled (int index, bool enabled) noexcept;
    bool isLooperEnabled (int index) const noexcept;
    void setLooperStep (int index, int step, bool enabled) noexcept;
    bool isLooperStepEnabled (int index, int step) const noexcept;
    void clearLooperPattern (int index) noexcept;
    void setLooperPatternLength (int index, int steps) noexcept;
    int getLooperPatternLength (int index) const noexcept;
    void process (juce::AudioBuffer<float>& destination, int startSample, int numSamples,
                  const std::array<float, numPads>& gainsDb,
                  const TransportSync::Snapshot& sync);

private:
    static constexpr int numLooperSteps = 16;

    struct LooperLane
    {
        std::array<std::atomic<bool>, numLooperSteps> steps {};
        std::atomic<bool> enabled { false };
        std::atomic<int> patternLength { numLooperSteps };
        int64_t lastStepIndex = std::numeric_limits<int64_t>::min(); // audio thread only
    };

    void processLooperTriggers (int numSamples, const TransportSync::Snapshot& sync);

    std::array<SamplePad, numPads> pads;
    std::array<LooperLane, numPads> loopers;
    double currentSampleRate = 44100.0;
};
