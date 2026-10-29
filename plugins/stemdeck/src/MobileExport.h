#pragma once
#include <JuceHeader.h>
#include <vector>

namespace stemdeck::mobile
{
struct AbletonLane
{
    juce::String name;
    juce::File audio; // Rendered WAV, aligned at timeline zero; edits/fades already baked.
    juce::Colour colour { 0xff5cffe8 };
    bool muted = false;
};
// Worker-only. Copies rendered lane WAVs without changing timing or samples,
// writes a gzip-compressed Live 12 Set and a ZIP containing relative audio paths.
// No JUCE effects or plug-ins are represented as Ableton devices.
juce::Result createAbletonArchive (const std::vector<AbletonLane>& lanes, double bpm,
                                   const juce::String& title, const juce::File& directory,
                                   juce::File& archive);
}
