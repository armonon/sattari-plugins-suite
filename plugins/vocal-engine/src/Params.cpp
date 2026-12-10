// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Params.h"
#include "Presets.h"
#include "rack/VeRack.h"

namespace ve
{
juce::String detailId (int knob, int detail)
{
    return juce::String (knobIds[juce::jlimit (0, NumKnobs - 1, knob)]) + "_d" + juce::String (detail + 1);
}

juce::String smartLockId (int category)
{
    return "smartlock_" + juce::String (smartLockNames[juce::jlimit (0, NumSmartLocks - 1, category)]).toLowerCase();
}

juce::String busId (int bus, int prop)
{
    return "bus_" + juce::String (busIds[juce::jlimit (0, NumBuses - 1, bus)]) + "_" + busPropIds[juce::jlimit (0, NumBusProps - 1, prop)];
}

juce::StringArray modeChoices (int knob)
{
    switch (knob)
    {
        case Impact:   return { "Smooth", "Punch", "Aggressive" };
        case Lock:     return { "Natural", "Tight", "Melodic", "Robotic", "Vox" };
        case Texture:  return { "Clean", "Analog", "Grit", "Digital" };
        case Presence: return { "Natural", "Forward", "Radio", "Dark" };
        case Layers:   return { "Off", "Double", "Wide", "Harmony", "Choir" };
        default:       return { "Room", "Hall", "Echo", "Atmosphere" };
    }
}

juce::StringArray keyNames()   { return { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }; }
juce::StringArray scaleNames() { return { "Chromatic", "Major", "Minor", "Harmonic Minor", "Major Pentatonic", "Minor Pentatonic", "Dorian" }; }

juce::StringArray factoryPresetNames()
{
    juce::StringArray names;
    for (const auto& p : factoryPresets()) names.add (p.name);
    return names;
}

juce::StringArray morphTargetChoices()
{
    auto names = factoryPresetNames();
    jassert (names.size() <= morphTargetSlots);
    names.removeRange (morphTargetSlots, names.size());
    for (int i = names.size(); i < morphTargetSlots; ++i) names.add ("Preset " + juce::String (i + 1) + " (not installed)");
    return names;
}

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

    // v0.3: Level 2 detail controls, the effects mixer, morphing, A/B matching and Smart Lock.
    auto offset = [] (float v, int) { const int o = roundToInt ((v - 0.5f) * 200.0f); return o == 0 ? String ("0") : (o > 0 ? "+" : "") + String (o); };
    for (int k = 0; k < NumKnobs; ++k)
        for (int d = 0; d < detailsPerKnob; ++d)
            layout.add (std::make_unique<AudioParameterFloat> (ParameterID { detailId (k, d), 1 },
                                                               String (knobNames[k]) + " " + detailNames[k][d],
                                                               NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.5f,
                                                               AudioParameterFloatAttributes().withStringFromValueFunction (offset)));

    for (int b = 0; b < NumBuses; ++b)
    {
        const String n = busNames[b];
        auto addF = [&] (int prop, const String& name, NormalisableRange<float> r, float def, const char* label = "")
        {
            layout.add (std::make_unique<AudioParameterFloat> (ParameterID { busId (b, prop), 1 }, n + " " + name, r, def,
                                                               AudioParameterFloatAttributes().withLabel (label)));
        };
        NormalisableRange<float> level (-60.0f, 12.0f, 0.1f); level.setSkewForCentre (-12.0f);
        addF (BusLevel, "Level", level, 0.0f, "dB");
        addF (BusPan, "Pan", { -1.0f, 1.0f, 0.01f }, 0.0f);
        addF (BusWidth, "Width", { 0.0f, 2.0f, 0.01f }, 1.0f);
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { busId (b, BusMute), 1 }, n + " Mute", false));
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { busId (b, BusSolo), 1 }, n + " Solo", false));
        NormalisableRange<float> lowCut (20.0f, 1000.0f, 1.0f); lowCut.setSkewForCentre (120.0f);
        NormalisableRange<float> highCut (1000.0f, 20000.0f, 1.0f); highCut.setSkewForCentre (6000.0f);
        addF (BusLowCut, "Low Cut", lowCut, 20.0f, "Hz");
        addF (BusHighCut, "High Cut", highCut, 20000.0f, "Hz");
        addF (BusDrive, "Drive", { 0.0f, 1.0f, 0.001f }, 0.0f);
        addF (BusComp, "Comp", { 0.0f, 1.0f, 0.001f }, 0.0f);
        if (isSourceBus (b))
        {
            addF (BusReverbSend, "Reverb Send", { 0.0f, 1.0f, 0.001f }, 1.0f);
            addF (BusDelaySend, "Delay Send", { 0.0f, 1.0f, 0.001f }, 1.0f);
            addF (BusAtmosSend, "Atmosphere Send", { 0.0f, 1.0f, 0.001f }, 1.0f);
        }
    }

    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { pid::morphAmount, 1 }, "Morph",
                                                       NormalisableRange<float> (0.0f, 1.0f, 0.001f), 0.0f,
                                                       AudioParameterFloatAttributes().withStringFromValueFunction (percent)));
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { pid::morphTarget, 1 }, "Morph Target", morphTargetChoices(), 1));
    layout.add (std::make_unique<AudioParameterBool> (ParameterID { pid::abMatch, 1 }, "A/B Loudness Match", true,
                                                      AudioParameterBoolAttributes().withAutomatable (false)));
    for (int c = 0; c < NumSmartLocks; ++c)
        layout.add (std::make_unique<AudioParameterBool> (ParameterID { smartLockId (c), 1 }, String ("Smart Lock ") + smartLockNames[c], false,
                                                          AudioParameterBoolAttributes().withAutomatable (false)));

    // v0.4: Lock's MIDI control, transpose and concert pitch.
    layout.add (std::make_unique<AudioParameterChoice> (ParameterID { pid::lockMidi, 1 }, "Lock MIDI", StringArray { "Off", "Note", "Chord" }, LockMidiOff));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { pid::lockTranspose, 1 }, "Lock Transpose",
                                                       NormalisableRange<float> (-12.0f, 12.0f, 1.0f), 0.0f,
                                                       AudioParameterFloatAttributes().withLabel ("st")
                                                           .withStringFromValueFunction ([] (float v, int) { const int st = roundToInt (v); return st == 0 ? String ("0 st") : (st > 0 ? "+" : "") + String (st) + " st"; })));
    layout.add (std::make_unique<AudioParameterFloat> (ParameterID { pid::lockReference, 1 }, "Lock Reference",
                                                       NormalisableRange<float> (415.0f, 466.0f, 0.1f), 440.0f,
                                                       AudioParameterFloatAttributes().withLabel ("Hz")
                                                           .withStringFromValueFunction ([] (float v, int) { return "A4 = " + String (v, 1) + " Hz"; })));
    return layout;
}
} // namespace ve
