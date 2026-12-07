// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Params.h"
#include "rack/VeRack.h"

namespace ve
{
juce::StringArray modeChoices (int knob)
{
    switch (knob)
    {
        case Impact:   return { "Smooth", "Punch", "Aggressive" };
        case Lock:     return { "Natural", "Tight", "Melodic", "Robotic" };
        case Texture:  return { "Clean", "Analog", "Grit", "Digital" };
        case Presence: return { "Natural", "Forward", "Radio", "Dark" };
        case Layers:   return { "Off", "Double" }; // Wide, Harmony and Choir arrive in phase 2
        default:       return { "Room", "Hall", "Echo", "Atmosphere" };
    }
}

juce::StringArray keyNames()   { return { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }; }
juce::StringArray scaleNames() { return { "Chromatic", "Major", "Minor", "Harmonic Minor", "Major Pentatonic", "Minor Pentatonic", "Dorian" }; }

std::array<bool, 12> scaleMask (int scaleIndex)
{
    static const std::vector<std::vector<int>> intervals {
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 },
        { 0, 2, 4, 5, 7, 9, 11 },
        { 0, 2, 3, 5, 7, 8, 10 },
        { 0, 2, 3, 5, 7, 8, 11 },
        { 0, 2, 4, 7, 9 },
        { 0, 3, 5, 7, 10 },
        { 0, 2, 3, 5, 7, 9, 10 },
    };

    std::array<bool, 12> mask {};
    const auto& set = intervals[(size_t) juce::jlimit (0, (int) intervals.size() - 1, scaleIndex)];
    for (auto i : set)
        mask[(size_t) i] = true;
    return mask;
}

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;

    auto percent = [] (float v, int) { return String (roundToInt (v * 100.0f)) + "%"; };
    auto dB = AudioParameterFloatAttributes().withLabel ("dB");

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { pid::inGain, 1 }, "Input", NormalisableRange<float> (-24.0f, 24.0f, 0.1f), 0.0f, dB));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { pid::outGain, 1 }, "Output", NormalisableRange<float> (-24.0f, 24.0f, 0.1f), 0.0f, dB));

    for (int k = 0; k < NumKnobs; ++k)
        layout.add (std::make_unique<AudioParameterFloat> (ParameterID { knobIds[k], 1 }, knobNames[k],
                                                           NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.5f,
                                                           AudioParameterFloatAttributes().withStringFromValueFunction (percent)));

    for (int k = 0; k < NumKnobs; ++k)
        layout.add (std::make_unique<AudioParameterChoice> (ParameterID { modeIds[k], 1 }, String (knobNames[k]) + " Mode", modeChoices (k), 0));

    for (int k = 0; k < NumKnobs; ++k)
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { mapLockIds[k], 1 }, String (knobNames[k]) + " Map Lock", false));

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { pid::expression, 1 }, "Expression",
                                                       NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.5f,
                                                       AudioParameterFloatAttributes().withStringFromValueFunction (percent)));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { pid::key, 1 }, "Key", keyNames(), 9));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { pid::scale, 1 }, "Scale", scaleNames(), 0));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { pid::quality, 1 }, "Quality", StringArray { "Tracking", "Mix" }, QualityMix));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { pid::bypass, 1 }, "Bypass", false));

    // v0.2: the rack's slots and macros append after every v0.1 parameter.
    std::vector<std::unique_ptr<RangedAudioParameter>> rackParameters;
    rack::addParameters (rackParameters);
    for (auto& p : rackParameters) layout.add (std::move (p));

    return layout;
}
} // namespace ve
