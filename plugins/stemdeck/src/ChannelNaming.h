#pragma once

// ChannelNaming — the UI's one noun is "channel" (see repo CLAUDE.md §5).
//
// Internally, and in every saved session and capture stream, a track channel's
// default name is "Deck A".."Deck H": those strings are lane identifiers in
// the arrangement JSON and keys in saved projects, so renaming them would be a
// file-format change. Instead the UI maps a DEFAULT name to "Channel A" at
// display time. A name the user typed is shown exactly as typed.

#include <juce_core/juce_core.h>

namespace stemdeck
{

inline juce::String displayChannelName (const juce::String& name)
{
    // Exactly "Deck X" / "DECK X" (one letter A-Z) — the generated default.
    if (name.length() == 6 && name.startsWithIgnoreCase ("deck ")
        && juce::CharacterFunctions::isLetter (name[5]))
    {
        const bool upper = name.startsWith ("DECK");
        return (upper ? juce::String ("CHANNEL ") : juce::String ("Channel "))
             + juce::String::charToString (juce::CharacterFunctions::toUpperCase (name[5]));
    }
    return name;
}

inline juce::String channelLetterLabel (int index)
{
    return "Channel " + juce::String::charToString ((juce::juce_wchar) ('A' + juce::jlimit (0, 25, index)));
}

} // namespace stemdeck
