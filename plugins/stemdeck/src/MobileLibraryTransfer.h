#pragma once
#include <JuceHeader.h>

namespace stemdeck::mobile
{
// Visits ordinary string values and strings containing serialized XML. This keeps
// arrangement clip/take XML and the plain edit-state mirror in sync on relocation.
void transformMediaStrings (juce::var&, const std::function<juce::String (const juce::String&)>&);
void transformMediaXml (juce::XmlElement&, const std::function<juce::String (const juce::String&)>&);
}
