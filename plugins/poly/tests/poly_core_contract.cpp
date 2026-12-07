#include "PluginProcessor.h"
#include "PolyphonicContract.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace
{
void setParameter (SattariAutoPitchAudioProcessor& processor, const char* id, float value)
{
    auto* parameter = processor.parameters().getParameter (id);
    if (parameter == nullptr)
        throw std::runtime_error (std::string ("missing parameter: ") + id);
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}

double midiToHz (double midi)
{
    return 440.0 * std::pow (2.0, (midi - 69.0) / 12.0);
}

double hzToMidi (double hz)
{
    return 69.0 + 12.0 * std::log2 (hz / 440.0);
}

double estimateFrequencyFromPositiveCrossings (const std::vector<float>& samples,
                                               double sampleRate)
{
    std::vector<double> crossings;
    crossings.reserve (samples.size() / 80);
    for (size_t i = 1; i < samples.size(); ++i)
    {
        const double previous = samples[i - 1];
        const double current = samples[i];
        if (previous < 0.0 && current >= 0.0)
        {
            const double denominator = current - previous;
            crossings.push_back ((double) (i - 1)
                                 + (std::abs (denominator) > 1.0e-12
                                        ? -previous / denominator : 0.0));
        }
    }
    if (crossings.size() < 2)
        return 0.0;
    double periodSum = 0.0;
    for (size_t i = 1; i < crossings.size(); ++i)
        periodSum += crossings[i] - crossings[i - 1];
    const double period = periodSum / (double) (crossings.size() - 1);
    return period > 0.0 ? sampleRate / period : 0.0;
}

struct AutoKeyRetuneResult
{
    double errorCents = 999.0;
    SattariAutoPitchAudioProcessor::KeyOrigin melodyOrigin;
    SattariAutoPitchAudioProcessor::KeyOrigin finalOrigin;
};

AutoKeyRetuneResult renderAutoKeyRetune (bool autoKey, int manualRoot, int manualScale)
{
    constexpr int blockSize = 512;
    constexpr double sampleRate = 48000.0;
    constexpr int targetMidi = 59;
    constexpr int melodySeconds = 6;
    constexpr int toneBlocks = 235;
    const int melodySamples = (int) sampleRate * melodySeconds;
    const int melodyBlocks = (melodySamples + blockSize - 1) / blockSize;
    const int totalBlocks = melodyBlocks + toneBlocks;
    const double toneFrequency = midiToHz (targetMidi + 0.45);

    SattariAutoPitchAudioProcessor processor;
    setParameter (processor, "keyRoot", (float) manualRoot);
    setParameter (processor, "scale", (float) manualScale);
    setParameter (processor, "scaleMode", (float) manualScale);
    setParameter (processor, "autoKey", autoKey ? 1.0f : 0.0f);
    setParameter (processor, "followSongKey", 0.0f);
    setParameter (processor, "style", 1.0f);
    setParameter (processor, "amount", 1.0f);
    setParameter (processor, "speed", 1.0f);
    setParameter (processor, "enableCorrection", 1.0f);
    setParameter (processor, "doNoHarm", 0.0f);
    setParameter (processor, "formantPreserve", 1.0f);
    setParameter (processor, "classicMode", 0.0f);
    setParameter (processor, "polyphonic", 0.0f);
    processor.setNonRealtime (true);
    processor.prepareToPlay (sampleRate, blockSize);

    static constexpr int degrees[] = { 0, 2, 4, 5, 7, 9, 11 };
    static constexpr int sequence[] = { 0, 2, 4, 2, 0, 4, 5, 4, 2, 0,
                                        0, 2, 4, 4, 2, 0, 4, 2, 0, 0 };
    const int noteLength = (int) (sampleRate * 0.26);
    std::vector<float> tail;
    tail.reserve (16 * blockSize);
    SattariAutoPitchAudioProcessor::KeyOrigin melodyOrigin;
    double phase = 0.0;
    juce::int64 sampleIndex = 0;

    for (int blockIndex = 0; blockIndex < totalBlocks; ++blockIndex)
    {
        juce::AudioBuffer<float> buffer (2, blockSize);
        for (int i = 0; i < blockSize; ++i, ++sampleIndex)
        {
            const double frequency = sampleIndex < melodySamples
                ? midiToHz (60 + degrees[(size_t) sequence[(sampleIndex / noteLength) % 20]])
                : toneFrequency;
            const float sample = 0.18f * (float) std::sin (phase);
            phase += juce::MathConstants<double>::twoPi * frequency / sampleRate;
            buffer.setSample (0, i, sample);
            buffer.setSample (1, i, sample);
        }
        juce::MidiBuffer midi;
        processor.processBlock (buffer, midi);
        if (blockIndex == melodyBlocks - 1)
            melodyOrigin = processor.currentKeyOrigin();
        if (blockIndex >= totalBlocks - 16)
            for (int i = 0; i < blockSize; ++i)
                tail.push_back (buffer.getSample (0, i));
    }

    const auto finalOrigin = processor.currentKeyOrigin();
    const double outputFrequency = estimateFrequencyFromPositiveCrossings (tail, sampleRate);
    processor.releaseResources();
    return { outputFrequency > 0.0
                 ? std::abs ((hzToMidi (outputFrequency) - targetMidi) * 100.0)
                 : 999.0,
             melodyOrigin,
             finalOrigin };
}

// This intentionally exercises the shared monophonic path. The separate
// AutoPitchAutoKeyRenderContract covers Poly's main/chroma routing and bounce.
int runSharedMonoAutoKeyRetuneContract()
{
    const auto detected = renderAutoKeyRetune (true, 0, 0);
    const auto manual = renderAutoKeyRetune (
        false, detected.finalOrigin.root, detected.finalOrigin.scale);
    const float confidenceGate = SattariAutoPitchAudioProcessor::kMinBusKeyConfidence;
    int failures = 0;
    const auto check = [&] (bool condition, const char* message)
    {
        if (! condition)
        {
            ++failures;
            std::cerr << "FAIL: " << message << '\n';
        }
    };

    check (detected.melodyOrigin.confidence >= confidenceGate,
           "Auto Key must confidently classify the C-major melody");
    check (detected.melodyOrigin.root == 0 && detected.melodyOrigin.scale == 0,
           "Auto Key must classify the fixture as C major");
    check (detected.finalOrigin.confidence >= confidenceGate
               && (detected.finalOrigin.scale == 0 || detected.finalOrigin.scale == 1),
           "Auto Key must retain a confident tonal key while the correction probe plays");
    check (detected.errorCents <= 25.0,
           "Auto Pitch must pull B3 +45 cents to within 25 cents of B3");
    check (std::abs (detected.errorCents - manual.errorCents) <= 1.0,
           "Auto Key must drive the same correction strength as its manual-key twin");

    std::cout << "POLY shared mono AutoKey fixture: melody root="
              << detected.melodyOrigin.root << " scale=" << detected.melodyOrigin.scale
              << " confidence=" << detected.melodyOrigin.confidence
              << "; probe root=" << detected.finalOrigin.root
              << " scale=" << detected.finalOrigin.scale
              << " confidence=" << detected.finalOrigin.confidence
              << " correctedError=" << detected.errorCents << "c"
              << " manualTwinError=" << manual.errorCents << "c\n";
    std::cout << "POLY shared mono AutoKey contract: "
              << (failures == 0 ? "PASS" : "FAIL") << '\n';
    return failures;
}

juce::ComboBox* findFactoryMenu (juce::Component& component)
{
    if (auto* combo = dynamic_cast<juce::ComboBox*> (&component))
        if (combo->getTextWhenNothingSelected() == "Factory") return combo;
    for (auto* child : component.getChildren())
        if (auto* result = findFactoryMenu (*child)) return result;
    return nullptr;
}

int runPolyFactoryPresetContract()
{
    SattariAutoPitchAudioProcessor processor;
    processor.prepareToPlay (48000, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    auto* menu = editor != nullptr ? findFactoryMenu (*editor) : nullptr;
    if (menu == nullptr || menu->getNumItems() != 4)
    {
        std::cerr << "FAIL: POLY must expose its four instrument factory workflows\n";
        return 1;
    }
    int failures = 0;
    int chromaticId = 0, autoKeyId = 0, sustainedId = 0;
    for (int index = 0; index < menu->getNumItems(); ++index)
    {
        const auto name = menu->getItemText (index);
        const int id = menu->getItemId (index);
        if (name == "Chromatic Center") chromaticId = id;
        if (name == "AutoKey Chords") autoKeyId = id;
        if (name == "Sustained Chords") sustainedId = id;
        // Loading a workflow must establish Poly even from an explicit mono
        // setting. Merely constructing/opening the editor must not do this.
        setParameter (processor, "polyphonic", 0);
        menu->setSelectedId (id, juce::sendNotificationSync);
        const bool poly = processor.parameters().getRawParameterValue ("polyphonic")->load() > 0.5f;
        const bool expectedAutoKey = name == "AutoKey Chords";
        const bool autoKey = processor.parameters().getRawParameterValue ("autoKey")->load() > 0.5f;
        if (! poly || autoKey != expectedAutoKey)
        {
            ++failures;
            std::cerr << "FAIL: POLY workflow '" << name << "' has incorrect mode\n";
        }
    }
    processor.confirmManualKeyChoice();
    menu->setSelectedId (chromaticId, juce::sendNotificationSync);
    menu->setSelectedId (autoKeyId, juce::sendNotificationSync);
    const auto scale = processor.parameters().getRawParameterValue ("scaleMode")->load();
    if (chromaticId == 0 || autoKeyId == 0 || (scale != 0 && scale != 1))
    {
        ++failures;
        std::cerr << "FAIL: AutoKey Chords must restore detected major/minor after Chromatic Center\n";
    }
    const auto automatic = processor.currentKeyOrigin();
    if (processor.manualKeyIsExplicit() || automatic.scale != 2
        || automatic.confidence >= SattariAutoPitchAudioProcessor::kMinBusKeyConfidence)
    {
        ++failures;
        std::cerr << "FAIL: AutoKey Chords must use chromatic No Result until detection is trusted\n";
    }
    setParameter (processor, "keyRoot", 3);
    setParameter (processor, "scale", 1);
    setParameter (processor, "scaleMode", 1);
    processor.confirmManualKeyChoice();
    menu->setSelectedId (sustainedId, juce::sendNotificationSync);
    juce::MemoryBlock manualState;
    processor.getStateInformation (manualState);
    SattariAutoPitchAudioProcessor manualRecall;
    manualRecall.setStateInformation (manualState.getData(), (int) manualState.getSize());
    const auto manual = manualRecall.currentKeyOrigin();
    if (sustainedId == 0 || ! processor.manualKeyIsExplicit()
        || ! manualRecall.manualKeyIsExplicit() || manual.root != 3 || manual.scale != 1)
    {
        ++failures;
        std::cerr << "FAIL: manual POLY workflow and state recall must retain explicit key intent\n";
    }
    editor.reset();
    processor.releaseResources();
    std::cout << "POLY four factory workflows and Chromatic-to-AutoKey transition: "
              << (failures == 0 ? "PASS" : "FAIL") << '\n';
    return failures;
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    const auto session = "poly-core-contract-" + juce::String (
        sattari::xplugin::currentTimeMs());
   #if JUCE_WINDOWS
    _putenv_s ("SATTARI_SESSION_ID", session.toRawUTF8());
   #else
    setenv ("SATTARI_SESSION_ID", session.toRawUTF8(), 1);
   #endif

    SattariAutoPitchAudioProcessor processor;
    if (processor.getName() != "POLY")
    {
        std::cerr << "FAIL: native processor identity is '" << processor.getName()
                  << "', expected 'POLY'\n";
        return 2;
    }

    std::cout << "POLY native processor identity: PASS\n";
    if (processor.parameters().getRawParameterValue ("polyphonic")->load() < 0.5f)
    {
        std::cerr << "FAIL: POLY must start with polyphonic correction enabled\n";
        return 2;
    }
    // An explicit saved mono setting still wins over the new product default.
    setParameter (processor, "polyphonic", 0.0f);
    juce::MemoryBlock saved;
    processor.getStateInformation (saved);
    SattariAutoPitchAudioProcessor recalled;
    recalled.setStateInformation (saved.getData(), (int) saved.getSize());
    if (recalled.parameters().getRawParameterValue ("polyphonic")->load() > 0.5f)
    {
        std::cerr << "FAIL: POLY default must not overwrite a saved mono mode\n";
        return 2;
    }
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor (recalled.createEditor());
        if (recalled.parameters().getRawParameterValue ("polyphonic")->load() > 0.5f)
        {
            std::cerr << "FAIL: opening POLY editor must preserve a saved mono mode\n";
            return 2;
        }
    }
    std::cout << "POLY default and explicit session mode recall: PASS\n";
    const int presetFailures = runPolyFactoryPresetContract();
    const int polyFailures = polytest::run();
    const int autoKeyFailures = runSharedMonoAutoKeyRetuneContract();
    return presetFailures == 0 && polyFailures == 0 && autoKeyFailures == 0 ? 0 : 1;
}
