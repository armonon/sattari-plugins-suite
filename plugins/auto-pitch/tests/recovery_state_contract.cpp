#include "PluginProcessor.h"
#include <cstdio>

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    SattariAutoPitchAudioProcessor processor;
    juce::MemoryBlock initial;
    processor.getStateInformation (initial);
    auto xml = juce::AudioProcessor::getXmlFromBinary (initial.getData(), (int) initial.getSize());
    auto state = juce::ValueTree::fromXml (*xml);
    state.removeChild (state.getChildWithName ("KeyMap"), nullptr);
    juce::ValueTree map ("KeyMap"), segment ("Seg");
    map.setProperty ("file", "PreviousSong.wav", nullptr);
    map.setProperty ("dur", 18.25, nullptr);
    const float peaks[] { 0.1f, 0.8f, 0.3f };
    map.setProperty ("wave", juce::Base64::toBase64 (peaks, sizeof (peaks)), nullptr);
    segment.setProperty ("t", 0.0, nullptr);
    segment.setProperty ("r", 7, nullptr);
    segment.setProperty ("s", 0, nullptr);
    segment.setProperty ("c", 0.95, nullptr);
    map.appendChild (segment, nullptr);
    state.appendChild (map, nullptr);
    auto load = [&] (const juce::ValueTree& tree)
    {
        juce::MemoryBlock data;
        juce::AudioProcessor::copyXmlToBinary (*tree.createXml(), data);
        processor.setStateInformation (data.getData(), (int) data.getSize());
    };
    bool pass = true;
    auto check = [&] (const char* name, bool ok)
    { std::printf ("%s %s\n", ok ? "PASS" : "FAIL", name); pass &= ok; };
    load (state);
    check ("map fixture restores", processor.getKeyMapSegments().size() == 1
        && processor.getKeyMapSegments()[0].rootIdx == 7
        && processor.getKeyMapDurationSec() == 18.25
        && processor.getKeyMapWaveform().size() == 3);
    juce::MemoryBlock saved;
    processor.getStateInformation (saved);
    SattariAutoPitchAudioProcessor fresh;
    fresh.setStateInformation (saved.getData(), (int) saved.getSize());
    check ("fresh-instance map round trip", fresh.getKeyMapSegments().size() == 1
        && fresh.getKeyMapSegments()[0].rootIdx == 7
        && fresh.getKeyMapDurationSec() == 18.25
        && fresh.getKeyMapWaveform() == processor.getKeyMapWaveform());
    state.removeChild (map, nullptr);
    load (state);
    check ("legacy map absence clears segments", processor.getKeyMapSegments().empty());
    check ("legacy map absence clears duration and waveform", processor.getKeyMapDurationSec() == 0.0
        && processor.getKeyMapWaveform().empty());
    juce::MemoryBlock after;
    processor.getStateInformation (after);
    auto afterXml = juce::AudioProcessor::getXmlFromBinary (after.getData(), (int) after.getSize());
    auto afterMap = juce::ValueTree::fromXml (*afterXml).getChildWithName ("KeyMap");
    check ("legacy map absence clears filename", afterMap.getProperty ("file").toString().isEmpty());
    return pass ? 0 : 1;
}
