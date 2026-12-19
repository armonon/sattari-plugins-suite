// Loads the built VST3 from its file, the way a host does, and checks it behaves:
// every usual sample rate and block size, saved state, its window, and several copies
// at once. Not a replacement for pluginval or for trying it in a real DAW.
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <iostream>

namespace
{
int failures = 0;
void expect (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok    " : "  FAIL  ") << what << std::endl;
    if (! ok) ++failures;
}
bool runBlocks (juce::AudioPluginInstance& p, int blockSize, int blocks, bool bypassed = false)
{
    const int channels = juce::jmax (2, p.getTotalNumInputChannels(), p.getTotalNumOutputChannels());
    juce::AudioBuffer<float> audio (channels, blockSize);
    juce::Random random (7);
    for (int b = 0; b < blocks; ++b)
    {
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < blockSize; ++i) audio.setSample (c, i, random.nextFloat() * 0.5f - 0.25f);
        juce::MidiBuffer midi;
        if (b == 1) midi.addEvent (juce::MidiMessage::noteOn (1, 60, 0.8f), 0);
        if (b == 3) midi.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
        bypassed ? p.processBlockBypassed (audio, midi) : p.processBlock (audio, midi);
        for (int c = 0; c < p.getTotalNumOutputChannels(); ++c)
            for (int i = 0; i < blockSize; ++i)
                if (! std::isfinite (audio.getSample (c, i)) || std::abs (audio.getSample (c, i)) > 8.0f) return false;
    }
    return true;
}
}

int main (int argc, char** argv)
{
    if (argc < 2) { std::cerr << "usage: StemDeckPluginCheck <plugin.vst3>\n"; return 2; }
    juce::ScopedJuceInitialiser_GUI gui;
    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> found;
    format.findAllTypesForFile (found, juce::String::fromUTF8 (argv[1]));
    expect (found.size() == 1, "one plug-in in the file");
    if (found.isEmpty()) return 1;
    std::cout << found[0]->name << " " << found[0]->version << ", " << found[0]->manufacturerName << std::endl;

    auto make = [&] { juce::String error; auto p = format.createInstanceFromDescription (*found[0], 48000.0, 512, error);
                      if (p == nullptr) std::cout << error << std::endl; return p; };
    auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
    auto plugin = make();
    expect (plugin != nullptr, "loads");
    if (plugin == nullptr) return 1;
    expect (plugin->getTotalNumOutputChannels() >= 2, "has a stereo output");

    for (double rate : { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 })
        for (int size : { 32, 64, 441, 512, 1024, 4096 })
        {
            plugin->setRateAndBufferSizeDetails (rate, size);
            plugin->prepareToPlay (rate, size);
            const bool ok = runBlocks (*plugin, size, 12) && runBlocks (*plugin, juce::jmax (1, size / 3), 4) && runBlocks (*plugin, size, 2, true);
            plugin->releaseResources();
            if (! ok || size == 512) expect (ok, "plays at " + juce::String (rate, 0) + " Hz, " + (ok ? juce::String ("6 block sizes") : "blocks of " + juce::String (size)));
        }

    // Every parameter takes its extremes while audio runs, then state comes back.
    plugin->prepareToPlay (48000.0, 512);
    const auto& params = plugin->getParameters();
    bool sane = true;
    for (auto* p : params) for (float v : { 0.0f, 1.0f, p->getDefaultValue() }) { p->setValue (v); sane = sane && std::isfinite (p->getValue()); }
    sane = runBlocks (*plugin, 512, 8) && sane;
    expect (sane, juce::String (params.size()) + " parameters take both ends of their range");
    juce::Random random (11);
    std::vector<float> want;
    for (auto* p : params) p->setValue (random.nextFloat());
    runBlocks (*plugin, 512, 4); pump (300);
    for (auto* p : params) want.push_back (p->getValue());
    juce::MemoryBlock state; plugin->getStateInformation (state);
    expect (state.getSize() > 0, "saves its state (" + juce::String ((int) state.getSize()) + " bytes)");
    {
        auto other = make();
        other->prepareToPlay (48000.0, 512);
        other->setStateInformation (state.getData(), (int) state.getSize());
        runBlocks (*other, 512, 4); pump (300);
        int wrong = 0;
        const auto& now = other->getParameters();
        for (int i = 0; i < now.size() && i < (int) want.size(); ++i)
        {
            const auto name = now[i]->getName (60);
            if (name.startsWith ("MIDI CC")) continue;                  // the format adds these, they are not settings
            // Opening a project never starts a channel or opens a microphone by itself.
            if (name.endsWith (" Play") || name == "Mic/Input Monitor")
            {
                if (now[i]->getValue() > 0.5f) { ++wrong; std::cout << "        " << name << " came back ON" << std::endl; }
                continue;
            }
            const int steps = now[i]->getNumSteps();                    // switches and lists settle on their nearest step
            const float slack = steps > 1 && steps < 1000 ? 0.51f / (float) (steps - 1) : 0.02f;
            if (std::abs (now[i]->getValue() - want[(size_t) i]) > slack)
                if (wrong++ < 20) std::cout << "        " << name << ": " << want[(size_t) i] << " came back as " << now[i]->getValue() << std::endl;
        }
        expect (now.size() == params.size() && wrong == 0, "a second copy restores every parameter (" + juce::String (wrong) + " wrong)");
        other->releaseResources();
    }
    // The channel EQ bands show dB to the host and read their own text back. The text is
    // display only: the value under it is the one that was there before.
    {
        int bands = 0, wrongText = 0;
        for (auto* p : plugin->getParameters())
        {
            const auto name = p->getName (60);
            if (! (name.endsWith (" Low") || name.endsWith (" Mid") || name.endsWith (" High")) || p->getLabel() != "dB") continue;
            ++bands;
            if (p->getText (p->getDefaultValue(), 64) != "0 dB")
                if (wrongText++ < 10) std::cout << "        " << name << " at its default reads " << p->getText (p->getDefaultValue(), 64) << std::endl;
            for (float v : { 0.0f, 0.25f, p->getDefaultValue(), 0.8f, 1.0f })
            {
                const auto text = p->getText (v, 64);
                const float back = p->getValueForText (text);
                if (! text.endsWith ("dB") || std::abs (back - v) > 0.01f)
                    if (wrongText++ < 10) std::cout << "        " << name << ": " << v << " reads \"" << text << "\" and comes back as " << back << std::endl;
            }
        }
        expect (bands >= 3 && wrongText == 0, juce::String (bands) + " EQ bands read in dB and read their text back (" + juce::String (wrongText) + " wrong)");
    }

    const char junk[] = "not a saved project";
    plugin->setStateInformation (junk, sizeof (junk));
    expect (runBlocks (*plugin, 512, 4), "survives a damaged saved state");

    for (int round = 0; round < 3; ++round)
    {
        std::unique_ptr<juce::AudioProcessorEditor> editor (plugin->createEditorIfNeeded());
        if (editor == nullptr) { expect (false, "opens its window"); break; }
        pump (300); runBlocks (*plugin, 512, 8);
        if (round == 2) expect (editor->getWidth() >= 600 && editor->getHeight() >= 400, "opens and closes its window three times (" + juce::String (editor->getWidth()) + " x " + juce::String (editor->getHeight()) + ")");
    }
    {
        std::vector<std::unique_ptr<juce::AudioPluginInstance>> many;
        bool ok = true;
        for (int i = 0; i < 4; ++i) { many.push_back (make()); ok = ok && many.back() != nullptr; if (ok) { many.back()->prepareToPlay (48000.0, 512); ok = runBlocks (*many.back(), 512, 8); } }
        expect (ok, "four copies at once");
    }
    plugin->releaseResources();
    plugin.reset();
    pump (200);
    std::cout << (failures == 0 ? "PLUGIN_CHECK_OK" : "PLUGIN_CHECK_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
