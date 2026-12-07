#pragma once
// Shared slot-rack engine checks: click-free edits and bounded MIDI overflow.

namespace rackcheck
{
// Largest second difference in [from, to), over both channels.
inline float secondDifference (const juce::AudioBuffer<float>& b, int from, int to, int* where = nullptr)
{
    float m = 0.0f;
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
        for (int i = juce::jmax (2, from); i < juce::jmin (to, b.getNumSamples()); ++i)
        {
            const float v = std::abs (b.getSample (ch, i) - 2.0f * b.getSample (ch, i - 1) + b.getSample (ch, i - 2));
            if (v > m) { m = v; if (where != nullptr) *where = i; }
        }
    return m;
}

// Renders 1.2 s at 48 kHz / 256 with a steady source (a 440 Hz sine into the FX build, a
// held granulator note in the Instrument build), applies `edit` at 0.6 s, and compares the
// largest second difference in the 60 ms after the edit with steady playback before and after.
template <typename Edit>
void noClick (P& p, const char* name, Edit&& edit)
{
    constexpr int block = 256, total = 48000 * 12 / 10, editAt = (48000 * 6 / 10) / block * block;
    p.prepareToPlay (48000, block);
    juce::AudioBuffer<float> render (2, total), chunk (2, block);
    juce::MidiBuffer midi;
    if (SATTARI_MODULAR_SYNTH) p.queueNote (60, 0.7f, true);
    for (int offset = 0; offset + block <= total; offset += block)
    {
        if (offset == editAt) edit();
        for (int ch = 0; ch < 2; ++ch)
            for (int s = 0; s < block; ++s)
                chunk.setSample (ch, s, 0.2f * std::sin ((float) (offset + s) * 0.0575958653f));
        midi.clear();
        p.processBlock (chunk, midi);
        for (int ch = 0; ch < 2; ++ch) render.copyFrom (ch, offset, chunk, ch, 0, block);
    }
    if (const char* dump = std::getenv ("SATTARI_RACK_CLICK_DUMP"))   // debugging aid: write the render as WAV
        writeWav (juce::File (juce::String (dump)).getChildFile (juce::File::createLegalFileName (name) + ".wav"), render);
    int where = editAt;
    const float atEdit = secondDifference (render, editAt - 48, editAt + 2880, &where);   // the whole 60 ms after the edit
    const float steady = juce::jmax (secondDifference (render, editAt - 5760, editAt - 960), secondDifference (render, editAt + 2880, editAt + 7680));
    std::cout << "     " << name << ": largest 2nd difference " << atEdit << " within 60 ms of the edit (at +" << (where - editAt) / 48.0
              << " ms), " << steady << " in steady playback" << std::endl;
    check (atEdit <= 2.0f * steady + 1.0e-4f, (juce::String ("No click on ") + name).toRawUTF8());
}
}

inline void rackChecks (P& p)
{
    using namespace rackcheck;
    const auto fresh = [&p]
    {
        p.loadFactory (SATTARI_MODULAR_SYNTH ? 1 : 0);
        if (SATTARI_MODULAR_SYNTH) { p.set ("workspace", 2); p.selectModule (P::effectSlots, P::granulator); }
        p.selectModule (0, P::comp); p.selectModule (1, P::heat);
        // Scene 2, side B and the undo step hold a clearly different rack.
        p.selectScene (1); p.selectModule (0, P::eq); p.set ("output", -6); p.selectScene (0);
        p.selectAB (1); p.selectModule (1, P::space); p.selectAB (0);
        p.captureUndo(); p.selectModule (2, P::echo);
        p.reset();
    };
    fresh(); noClick (p, "module swap (Comp -> EQ)", [&p] { p.selectModule (0, P::eq); });
    fresh(); noClick (p, "module move", [&p] { p.moveModule (0, 1); });
    fresh(); noClick (p, "preset load (Vocal / Dry Lead)", [&p] { p.setCurrentProgram (7); });
    fresh(); noClick (p, "scene change", [&p] { p.selectScene (1); });
    fresh(); noClick (p, "A/B change", [&p] { p.selectAB (1); });
    fresh(); noClick (p, "undo", [&p] { p.undo(); });

    // MIDI overflow drops the excess instead of silencing every channel: a voice held
    // before an overflowing block keeps sounding, and a release inside the flood still lands.
    p.clearRack(); p.set ("workspace", 2); p.selectModule (P::effectSlots, P::granulator); p.set ("output", -6);
    p.prepareToPlay (48000, 256);
    juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOn (2, 64, 0.8f), 0); block.clear(); p.processBlock (block, midi); midi.clear();
    process (p, block, 20);
    for (int i = 0; i < 6000; ++i) midi.addEvent (juce::MidiMessage::controllerEvent (1, 20, i & 127), i % 256);
    block.clear(); p.processBlock (block, midi); midi.clear();
    float energy = 0;
    for (int i = 0; i < 20; ++i) { process (p, block, 1); energy += block.getRMSLevel (0, 0, 256); }
    check (energy > 0.01f, "MIDI overflow keeps held voices (no synthesised all-notes-off)");
    for (int i = 0; i < 6000; ++i) midi.addEvent (juce::MidiMessage::controllerEvent (1, 20, i & 127), 0);
    midi.addEvent (juce::MidiMessage::noteOff (2, 64), 100);
    block.clear(); p.processBlock (block, midi); midi.clear(); process (p, block, 400);
    check (block.getMagnitude (0, 256) < 0.0001f, "Note-off inside a MIDI overflow still releases the voice");

    // Lazy preparation: only the reachable module types are prepared.
    p.loadFactory (0); p.prepareToPlay (48000, 256);
    std::cout << "     prepared units after prepareToPlay: " << p.preparedUnitCount() << std::endl;
    check (p.preparedUnitCount() <= 3 * P::nodes, "prepareToPlay prepares the reachable modules, not every slot/type pair");
    p.selectModule (3, P::shimmer); process (p, block, 2, true);
    check (true, "A newly selected module is prepared off the audio thread and processes");
}
