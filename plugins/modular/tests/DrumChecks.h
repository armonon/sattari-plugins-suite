#pragma once

static void drumChecks (P& p, const juce::File& output)
{
    p.setPlayHead (nullptr); p.startDrumWorkspace(); p.prepareToPlay (48000, 256);
    juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
    check (p.nodeType (8) == P::rhythm && p.nodeType (0) == P::transient && p.nodeType (1) == P::bass808, "Drum workspace combines source and finishing engines");
    p.loadDrumGroove (0, 4);
    near (p.value (P::controlId (8, 6)), .4f, "Trap groove recalls the original Rhythm Genie style");
    p.undo(); near (p.value (P::controlId (8, 6)), 0, "Groove preset is one undo action");
    p.generateDrums (0, true); p.setDrumCell (0, 0, 0, { true, .73f, .61f });
    p.set (P::controlId (8, 0), .9f); p.set (P::controlId (8, 6), .8f); process (p, block, 8);
    auto cell = p.drumCell (0, 0, 0);
    check (cell.on && std::abs (cell.velocity - .73f) < .001f && ! p.drumCell (0, 0, 4).on, "Hand-edited grid survives style/density automation");
    p.setDrumCell (0, 0, 0, { false, .2f, 1 }); p.undo();
    check (p.drumCell (0, 0, 0).on, "Grid edits undo"); p.redo(); check (! p.drumCell (0, 0, 0).on, "Grid edits redo"); p.undo();
    p.learnDrum (0, 0); check (p.drumKey (0, 'Z'), "Pad learns computer key");
    check (p.drumBinding (0, 0, true) == 'Z', "Learned key belongs to selected pad");
    p.learnDrum (0, 1); midi.addEvent (juce::MidiMessage::noteOn (1, 60, .8f), 0); block.clear(); p.processBlock (block, midi);
    check (p.drumBinding (0, 1, false) == 60 && p.drumLearning (0) == -1, "Pad learns incoming MIDI without UI/audio races");
    juce::AudioBuffer<float> sound (1, 4096);
    for (int s = 0; s < sound.getNumSamples(); ++s) sound.setSample (0, s, .4f * std::sin ((float) s * .08f));
    const auto sample = output.getChildFile ("drum-test-sound.wav"); writeWav (sample, sound);
    check (p.loadDrumSample (0, 0, sample).wasOk(), "Custom pad sample loads");
    p.selectScene (1); p.selectScene (0);
    check (p.drumCell (0, 0, 0).on && p.drumSampleName (0, 0) == sample.getFileName(), "Scenes restore grid and pad sample together");
    p.selectAB (1); p.selectAB (0);
    check (p.drumBinding (0, 0, true) == 'Z' && p.drumSampleName (0, 0) == sample.getFileName(), "A/B restores bindings and pad audio");
    juce::MemoryBlock saved; p.getStateInformation (saved); sample.deleteFile();
    p.startDrumWorkspace(); p.setStateInformation (saved.getData(), (int) saved.getSize());
    check (p.lastError().isEmpty() && p.drumSampleName (0, 0) == "drum-test-sound.wav", "Embedded drums recall after original sample is deleted");
    check (p.duplicateModule (8), "Drum layer duplicates");
    check (p.drumSampleName (1, 0) == "drum-test-sound.wav" && p.drumCell (1, 0, 0).on, "Duplicate owns matching kit and grid");
    p.setDrumCell (1, 0, 0, { false, .2f, 1 }); check (p.drumCell (0, 0, 0).on, "Duplicate grid edits remain independent");
    p.moveModule (8, 1); check (! p.drumCell (0, 0, 0).on && p.drumCell (1, 0, 0).on, "Drum state follows layer reorder"); p.undo();
    auto bad = juce::ValueTree::readFromData (saved.getData(), saved.getSize());
    auto drum = bad.getChildWithName ("RACK").getChildWithName ("DRUMS").getChild (0);
    drum.setProperty ("grid", "invalid", nullptr); juce::MemoryOutputStream malformed; bad.writeToStream (malformed);
    p.setStateInformation (malformed.getData(), (int) malformed.getDataSize());
    check (p.lastError().isNotEmpty() && p.drumCell (0, 0, 0).on, "Malformed drum state is rejected before rack mutation");
    auto legacy = juce::ValueTree::readFromData (saved.getData(), saved.getSize()); legacy.setProperty ("version", 4, nullptr);
    const auto strip = [] (juce::ValueTree rack) { rack.removeChild (rack.getChildWithName ("DRUMS"), nullptr); };
    strip (legacy.getChildWithName ("RACK")); for (const auto* group : { "SCENES", "COMPARISONS" }) for (auto rack : legacy.getChildWithName (group)) strip (rack);
    juce::MemoryOutputStream old; legacy.writeToStream (old); p.setStateInformation (old.getData(), (int) old.getDataSize());
    check (p.lastError().isEmpty() && p.drumSampleName (0, 0).isEmpty(), "v4 presets migrate without stale custom drum sounds");
    p.startDrumWorkspace(); p.generateDrums (0, true); p.setDrumPatternOn (0, false); process (p, block, 16);
    p.hitDrum (0, 0); float livePeak = 0;
    for (int i = 0; i < 40; ++i) { process (p, block, 1); livePeak = juce::jmax (livePeak, block.getMagnitude (0, 256)); }
    check (livePeak > .001f, "Live drum pads produce audio with pattern stopped");
    p.startDrumWorkspace(); p.generateDrums (0); process (p, block, 16);
    juce::AudioBuffer<float> render (2, 48000 * 4); render.clear();
    for (int offset = 0; offset < render.getNumSamples(); offset += 256)
    { const int count = juce::jmin (256, render.getNumSamples() - offset); juce::AudioBuffer<float> chunk (render.getArrayOfWritePointers(), 2, offset, count); midi.clear(); p.processBlock (chunk, midi); }
    check (render.getRMSLevel (0, 0, render.getNumSamples()) > .001f && render.getMagnitude (0, render.getNumSamples()) < 1, "Finished drum workspace renders real unclipped audio");
    writeWav (output.getChildFile ("Modular-drums-demo.wav"), render);
    p.setDrumCell (0, 0, 0, { true, 1, 1 }); p.setDrumCell (0, 0, 1, { false, .8f, 1 });
    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    for (auto size : { juce::Point<int> (1120, 820), juce::Point<int> (1440, 1000) })
    {
        editor->setSize (size.x, size.y); inspectLayout (*editor);
        auto* on = findControl<juce::TextButton> (*editor, "Kick step 1"); auto* off = findControl<juce::TextButton> (*editor, "Kick step 2");
        check (on && off, "Native grid exposes accessible step controls");
        const auto snapshot = editor->createComponentSnapshot (editor->getLocalBounds());
        const auto onPoint = editor->getLocalPoint (on, on->getLocalBounds().getCentre()), offPoint = editor->getLocalPoint (off, off->getLocalBounds().getCentre());
        check (snapshot.getPixelAt (onPoint.x, onPoint.y).getBrightness() > snapshot.getPixelAt (offPoint.x, offPoint.y).getBrightness() + .2f, "Active steps are visibly distinct from empty steps");
        check (sattari::test::renderComponentToPng (*editor, output.getChildFile ("modular-drums-" + juce::String (size.x) + ".png")), "Drum workspace renders at supported sizes");
    }
}
