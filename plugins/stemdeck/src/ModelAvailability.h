#pragma once

#include "AppleStemSupport.h"
#include "ModelLocator.h"
#include "NeuralBeatEngine.h"
#include "NeuralKeyEngine.h"
#include "PlatformSupport.h"

// Which AI models this copy can use, in words for the user. A release can leave any of
// them out (scripts/release_stemdeck.sh --models), and then the app must say so instead
// of offering something that will never arrive. Message thread; looks at files, so
// callers keep the answer instead of asking on every refresh.
namespace stemdeck
{
inline bool beatModelHere() { return NeuralBeatEngine::isCompiledIn() && NeuralBeatEngine::defaultModelFile().existsAsFile(); }
inline bool keyModelHere()  { return NeuralBeatEngine::isCompiledIn() && NeuralKeyEngine::defaultModelFile().existsAsFile(); }

// Why there are no AI stems. Only for when StemReadiness::canPrepare is false.
inline juce::String noAiStemsWords()
{
    // The Core ML model ships in every copy that has it, but runs only on newer Macs.
    const auto named = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_COREML_MODEL", {}).trim();
    const auto model = named.isNotEmpty() ? juce::File (named)
        : juce::File::getSpecialLocation (juce::File::currentApplicationFile).getChildFile ("Contents/Resources/scnet_coreml.mlmodelc");
    return ! nativeStemsSupportedHere() && model.isDirectory()
        ? "AI stems need an Apple silicon Mac with macOS 14 or later."
        : "AI stems are not available on this " + juce::String (platform::computerName) + ".";
}

// Empty when the beat and key models are both there.
inline juce::String missingAnalysisWords()
{
    const bool beat = beatModelHere(), key = keyModelHere();
    if (beat && key) return {};
    return juce::String (beat ? "Key" : key ? "Tempo and beats" : "Tempo, beats and key")
         + (beat ? " comes" : " come") + " from the basic analysis: the AI "
         + (beat || key ? "model is" : "models are") + " not in this copy.";
}
}
