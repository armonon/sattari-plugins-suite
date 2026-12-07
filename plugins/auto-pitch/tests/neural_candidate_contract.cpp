#include "PluginProcessor.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using Processor = SattariAutoPitchAudioProcessor;

struct NeuralCandidatePlayHead : juce::AudioPlayHead
{
    juce::int64 sample = 0;
    bool playing = true;
    double sampleRate = 48000.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setTimeInSamples (sample);
        p.setTimeInSeconds ((double) sample / sampleRate);
        p.setIsPlaying (playing);
        return p;
    }
};

static void parameter (Processor& p, const char* name, float value)
{
    auto* control = p.parameters().getParameter (name);
    control->setValueNotifyingHost (control->convertTo0to1 (value));
}

static bool dormantResources()
{
    Processor p;
    bool pass = true;
    // Exercise repeated host reconfiguration and restored Neural Pitch requests.
    // Unavailable consumers must not retain large histories or poll in a worker,
    // including when POLY/AutoKey (which have independent analysis) are active.
    for (const double rate : { 48000.0, 96000.0, 44100.0 })
    for (const bool poly : { false, true })
    {
        parameter (p, "neuralPitch", 1.0f);
        parameter (p, "polyphonic", poly ? 1.0f : 0.0f);
        parameter (p, "autoKey", 1.0f);
        juce::MemoryBlock state;
        p.getStateInformation (state);
        parameter (p, "neuralPitch", 0.0f);
        p.setStateInformation (state.getData(), (int) state.getSize());
        p.prepareToPlay (rate, 64);
        const bool inactive = ! p.isNeuralWorkerRunningForTesting()
                           && p.getNeuralSpectrogramStorageBytesForTesting() == 0;
        pass &= inactive;
        std::printf ("%s: unavailable neural consumers use no polling worker or spectrogram storage; rate=%.0f poly=%d\n",
                     inactive ? "PASS" : "FAIL", rate, poly);
        p.releaseResources();
        pass &= ! p.isNeuralWorkerRunningForTesting();
    }
    return pass;
}

// -1 = Studio, 0 = Extreme, 1 = Ultra, 2 = Extended Range.
static std::vector<float> render (bool requested, bool offline, int profile, double sampleRate,
                                  bool restore, bool restart, const std::vector<int>& blocks,
                                  bool& valid)
{
    Processor p;
    bool restored = true;
    for (const char* id : { "autoKey", "followSongKey", "polyphonic", "xposeMode", "humanize",
                           "harmonyEnabled", "doNoHarm" })
        if (p.parameters().getParameter (id)) parameter (p, id, 0.0f);
    parameter (p, "neuralPitch", requested ? 1.0f : 0.0f);
    parameter (p, "liveMode", profile >= 0 ? 1.0f : 0.0f);
    parameter (p, "liveProfile", profile == 2 ? 1.0f : 0.0f);
    parameter (p, "extremeLive", profile == 0 ? 1.0f : 0.0f);
    parameter (p, "keyRoot", 0.0f);
    parameter (p, "scale", 2.0f);
    parameter (p, "scaleMode", 2.0f);
    parameter (p, "speed", 0.85f);
    parameter (p, "amount", 1.0f);
    if (restore)
    {
        juce::MemoryBlock state;
        p.getStateInformation (state);
        parameter (p, "neuralPitch", 0.0f);
        p.setStateInformation (state.getData(), (int) state.getSize());
        restored = p.parameters().getRawParameterValue ("neuralPitch")->load() == (requested ? 1.0f : 0.0f);
    }
    NeuralCandidatePlayHead head;
    head.sampleRate = sampleRate;
    p.setPlayHead (&head);
    p.setNonRealtime (offline);
    p.prepareToPlay (sampleRate, *std::max_element (blocks.begin(), blocks.end()));
    if (restart)
    {
        head.playing = false;
        for (int pos = 0; pos < 48017;)
        {
            const int count = std::min (127, 48017 - pos);
            juce::AudioBuffer<float> input (2, count);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < count; ++i)
                    input.setSample (ch, i, (float) (0.2 * std::sin ((pos + i) * 0.031)));
            head.sample = offline ? pos : 0;
            juce::MidiBuffer midi;
            p.processBlock (input, midi);
            pos += count;
        }
        p.reset();
    }
    head.playing = true;
    constexpr int length = 98304;
    std::vector<float> result (length);
    int iteration = 0;
    double energy = 0;
    bool finite = true;
    int unequalSamples = 0;
    int firstUnequalSample = -1;
    double stereoErrorEnergy = 0.0;
    double peakStereoError = 0.0;
    for (int pos = 0; pos < length;)
    {
        const int count = std::min (blocks[(std::size_t) iteration++ % blocks.size()], length - pos);
        juce::AudioBuffer<float> input (2, count);
        for (int i = 0; i < count; ++i)
        {
            const double t = (pos + i) / sampleRate;
            const double phase = juce::MathConstants<double>::twoPi * (219.0 * t + 0.2 * std::sin (31 * t));
            const float value = (float) (0.2 * std::sin (phase) + 0.05 * std::sin (2 * phase));
            input.setSample (0, i, value);
            input.setSample (1, i, value);
        }
        head.sample = pos;
        juce::MidiBuffer midi;
        p.processBlock (input, midi);
        for (int i = 0; i < count; ++i)
        {
            const float value = input.getSample (0, i);
            const float right = input.getSample (1, i);
            finite &= std::isfinite (value) && std::isfinite (right);
            if (value != right)
            {
                ++unequalSamples;
                if (firstUnequalSample < 0) firstUnequalSample = pos + i;
            }
            const double difference = (double) value - right;
            stereoErrorEnergy += difference * difference;
            peakStereoError = std::max (peakStereoError, std::abs (difference));
            result[(std::size_t) pos + i] = value;
            energy += value * value;
        }
        pos += count;
    }
    const auto status = p.getLiveStatusSummary();
    const bool yinStatus = status.contains ("YIN") && ! status.contains ("Neural");
    const bool renderValid = restored && finite && unequalSamples == 0 && energy > 1.0 && yinStatus;
    valid &= renderValid;
    std::printf ("%s: render validity requested=%d profile=%d rate=%.0f offline=%d restart=%d restored=%d finite=%d "
                 "energy=%.9g yinStatus=%d unequalSamples=%d firstUnequalSample=%d "
                 "peakStereoError=%.9g relativeStereoRms=%.9g status=%s\n",
                 renderValid ? "PASS" : "FAIL", requested, profile, sampleRate, offline, restart, restored, finite,
                 energy, yinStatus, unequalSamples, firstUnequalSample, peakStereoError,
                 energy > 0.0 ? std::sqrt (stereoErrorEnergy / energy) : 0.0, status.toRawUTF8());
    p.setPlayHead (nullptr);
    return result;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    static_assert (! Processor::neuralPitchCorrectionQualified,
                   "Replace this candidate exclusion contract with neural qualification before enabling.");
    bool pass = dormantResources();
    for (const double sampleRate : { 48000.0, 44100.0 })
    for (int profile : { -1, 0, 1, 2 })
    {
        // 44.1 kHz gives Extreme a 29-sample control interval, which crosses the
        // processor's 128-sample quantum and exercises follower grid carry.
        if (sampleRate != 48000.0 && profile != 0) continue;
        const auto baseline = render (false, false, profile, sampleRate, false, false, { 512 }, pass);
        for (bool offline : { false, true })
            for (bool restart : { false, true })
            {
                const auto candidate = render (true, offline, profile, sampleRate, true, restart,
                                               { 7, 257, 31, 1024 }, pass);
                const bool equal = baseline == candidate;
                pass &= equal;
                std::printf ("%s: neural-requested restore uses YIN; profile=%d rate=%.0f offline=%d restart=%d exact parity\n",
                             equal ? "PASS" : "FAIL", profile, sampleRate, offline, restart);
            }
    }
    return pass ? 0 : 1;
}
