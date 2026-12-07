#include "PadBank.h"

void PadBank::prepare (double sampleRate)
{
    currentSampleRate = sampleRate;
    for (auto& pad : pads)
        pad.prepare (sampleRate);
    for (auto& lane : loopers)
        lane.lastStepIndex = std::numeric_limits<int64_t>::min();
}

void PadBank::setPadAudio (int index, std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
{
    if (juce::isPositiveAndBelow (index, numPads))
        pads[(size_t) index].setLoadedAudio (std::move (audio));
}

juce::String PadBank::getPadPath (int index) const
{
    if (juce::isPositiveAndBelow (index, numPads))
        return pads[(size_t) index].getPath();
    return {};
}

void PadBank::triggerPad (int index)
{
    if (juce::isPositiveAndBelow (index, numPads))
        pads[(size_t) index].trigger();
}

void PadBank::stopPad (int index)
{
    if (juce::isPositiveAndBelow (index, numPads))
        pads[(size_t) index].stop();
}

void PadBank::setLooperEnabled (int index, bool enabled) noexcept
{
    if (! juce::isPositiveAndBelow (index, numPads))
        return;

    auto& lane = loopers[(size_t) index];
    lane.enabled.store (enabled, std::memory_order_relaxed);
    lane.lastStepIndex = std::numeric_limits<int64_t>::min();
}

bool PadBank::isLooperEnabled (int index) const noexcept
{
    return juce::isPositiveAndBelow (index, numPads)
        && loopers[(size_t) index].enabled.load (std::memory_order_relaxed);
}

void PadBank::setLooperStep (int index, int step, bool enabled) noexcept
{
    if (juce::isPositiveAndBelow (index, numPads) && juce::isPositiveAndBelow (step, numLooperSteps))
        loopers[(size_t) index].steps[(size_t) step].store (enabled, std::memory_order_relaxed);
}

bool PadBank::isLooperStepEnabled (int index, int step) const noexcept
{
    return juce::isPositiveAndBelow (index, numPads)
        && juce::isPositiveAndBelow (step, numLooperSteps)
        && loopers[(size_t) index].steps[(size_t) step].load (std::memory_order_relaxed);
}

void PadBank::clearLooperPattern (int index) noexcept
{
    if (! juce::isPositiveAndBelow (index, numPads))
        return;

    auto& lane = loopers[(size_t) index];
    for (auto& step : lane.steps)
        step.store (false, std::memory_order_relaxed);
    lane.lastStepIndex = std::numeric_limits<int64_t>::min();
}

void PadBank::setLooperPatternLength (int index, int steps) noexcept
{
    if (juce::isPositiveAndBelow (index, numPads))
        loopers[(size_t) index].patternLength.store (juce::jlimit (1, numLooperSteps, steps), std::memory_order_relaxed);
}

int PadBank::getLooperPatternLength (int index) const noexcept
{
    if (juce::isPositiveAndBelow (index, numPads))
        return juce::jlimit (1, numLooperSteps, loopers[(size_t) index].patternLength.load (std::memory_order_relaxed));
    return numLooperSteps;
}

void PadBank::processLooperTriggers (int numSamples, const TransportSync::Snapshot& sync)
{
    const double bpm = juce::jlimit (20.0, 300.0, sync.bpm);
    if (! sync.hostPlaying || bpm <= 1.0 || currentSampleRate <= 0.0 || numSamples <= 0)
    {
        for (auto& lane : loopers)
            lane.lastStepIndex = std::numeric_limits<int64_t>::min();
        return;
    }

    constexpr double stepsPerBeat = 4.0; // sixteenth-note grid
    const double beatsPerSample = bpm / (60.0 * currentSampleRate);

    for (int sample = 0; sample < numSamples; ++sample)
    {
        const double ppq = sync.ppqPosition + (double) sample * beatsPerSample;
        const auto absoluteStep = (int64_t) std::floor (ppq * stepsPerBeat);

        for (int padIndex = 0; padIndex < numPads; ++padIndex)
        {
            auto& lane = loopers[(size_t) padIndex];
            if (! lane.enabled.load (std::memory_order_relaxed)
                || absoluteStep == lane.lastStepIndex)
                continue;

            lane.lastStepIndex = absoluteStep;
            const int length = juce::jlimit (1, numLooperSteps, lane.patternLength.load (std::memory_order_relaxed));
            int step = (int) (absoluteStep % (int64_t) length);
            if (step < 0)
                step += length;
            if (lane.steps[(size_t) step].load (std::memory_order_relaxed))
                pads[(size_t) padIndex].trigger();
        }
    }
}

void PadBank::process (juce::AudioBuffer<float>& destination, int startSample, int numSamples,
                       const std::array<float, numPads>& gainsDb,
                       const TransportSync::Snapshot& sync)
{
    processLooperTriggers (numSamples, sync);

    for (int i = 0; i < numPads; ++i)
        pads[(size_t) i].process (destination, startSample, numSamples, gainsDb[(size_t) i]);
}
