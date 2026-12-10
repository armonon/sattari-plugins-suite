// Lock v0.4: MIDI Note and Chord modes, Transpose and concert pitch. Included inside main().
std::printf ("== Lock: MIDI, transpose and concert pitch\n");
{
    struct NoteEvent { int at; int note; bool on; };
    // Renders `input` with MIDI note events (sample positions from the start) in the blocks
    // `nextBlock` returns.
    auto renderMidi = [] (VocalEngineProcessor& p, const std::vector<float>& signal, const std::vector<NoteEvent>& events,
                          const std::function<int()>& nextBlock)
    {
        p.prepareToPlay (sr, 1024);
        juce::AudioBuffer<float> buffer (2, 1024);
        juce::MidiBuffer midi;
        Render r;
        r.left.resize (signal.size());
        r.right.resize (signal.size());
        size_t pos = 0;
        while (pos < signal.size())
        {
            const int n = (int) std::min ((size_t) nextBlock(), signal.size() - pos);
            buffer.setSize (2, n, false, false, true);
            for (int ch = 0; ch < 2; ++ch)
                std::copy (signal.begin() + (long) pos, signal.begin() + (long) pos + n, buffer.getWritePointer (ch));
            midi.clear();
            for (const auto& e : events)
                if (e.at >= (int) pos && e.at < (int) pos + n)
                    midi.addEvent (e.on ? juce::MidiMessage::noteOn (1, e.note, (juce::uint8) 100) : juce::MidiMessage::noteOff (1, e.note), e.at - (int) pos);
            p.processBlock (buffer, midi);
            std::copy (buffer.getReadPointer (0), buffer.getReadPointer (0) + n, r.left.begin() + (long) pos);
            std::copy (buffer.getReadPointer (1), buffer.getReadPointer (1) + n, r.right.begin() + (long) pos);
            pos += (size_t) n;
        }
        return r;
    };
    // Lock at full strength and nothing else that could blur the pitch measurement.
    auto setup = [] (VocalEngineProcessor& p, int midiMode)
    {
        p.loadPreset (2);
        setParam (p, knobIds[Lock], 1.0f);
        setParam (p, modeIds[Lock], (float) LockRobotic);
        setParam (p, pid::key, 0.0f);
        setParam (p, pid::scale, 0.0f);   // chromatic
        setParam (p, modeIds[Layers], (float) LayersOff);
        setParam (p, knobIds[Space], 0.0f);
        setParam (p, knobIds[Texture], 0.0f);
        setParam (p, pid::expression, 0.0f);
        setParam (p, pid::lockMidi, (float) midiMode);
    };
    auto hz = [] (int midiNote) { return 440.0 * std::exp2 ((midiNote - 69) / 12.0); };
    auto block512 = [] { return 512; };

    // ---- L1: the held-note state ----
    {
        LockMidi m;
        m.add (100, 60, true);
        m.add (200, 64, true);
        m.consume (99);
        const bool before = ! m.anyHeld();
        m.consume (100);
        const bool first = m.newestNote() == 60;
        m.consume (250);
        const bool newest = m.newestNote() == 64;
        m.add (300, 64, false);
        m.consume (300);
        const bool fallsBack = m.newestNote() == 60;
        m.add (301, 67, true);
        m.consume (400);
        const auto pcs = m.heldClasses();
        const bool chord = pcs[0] && pcs[7] && ! pcs[4] && std::count (pcs.begin(), pcs.end(), true) == 2;
        m.addAllOff (500);
        m.consume (500);
        check (before && first && newest && fallsBack && chord && ! m.anyHeld() && m.pending() == 0,
               "L1: notes take effect at their time; the newest held note wins, releasing it falls back to the one before; held pitch classes; all notes off");
        LockMidi full;
        full.add (0, 62, true);
        full.consume (0);
        for (int i = 0; i < LockMidi::queueCapacity; ++i) full.add (1000 + i, 70, true);
        full.add (5000, 62, false);   // queue full: applied at once, never lost
        check (full.newestNote() != 62 && full.pending() == LockMidi::queueCapacity, "L1: a note-off arriving when the queue is full is applied, so no note sticks");
    }

    // ---- L2: Note mode locks the voice to the held note ----
    {
        const auto a3 = tone (4.0, 220.0, 0.4f);
        VocalEngineProcessor p;
        setup (p, LockMidiNote);
        // C4 held from 0.5 s to 2.5 s, then E4 pressed while C4 is still held, then everything released.
        const std::vector<NoteEvent> ev { { 24000, 60, true }, { 120000, 64, true }, { 150000, 64, false }, { 150000, 60, false } };
        const auto r = renderMidi (p, a3, ev, block512);
        const double held = measurePitch (r.left, r.right, (size_t) (1.2 * sr), (size_t) (2.4 * sr));
        const double newest = measurePitch (r.left, r.right, (size_t) (2.6 * sr), (size_t) (3.1 * sr));
        const double released = measurePitch (r.left, r.right, (size_t) (3.4 * sr), a3.size());
        check (std::abs (cents (held, hz (60))) < 8.0, juce::String::formatted ("L2: A3 sung, C4 held: output %.2f Hz, %+.1f cents from C4", held, cents (held, hz (60))));
        check (std::abs (cents (newest, hz (64))) < 8.0, juce::String::formatted ("L2: E4 pressed over C4: output %.2f Hz, %+.1f cents from E4 (newest note wins)", newest, cents (newest, hz (64))));
        check (std::abs (cents (released, 220.0)) < 8.0, juce::String::formatted ("L2: all released: back to the key and scale, %.2f Hz (%+.1f cents from A3)", released, cents (released, 220.0)));

        // The same performance in uneven blocks gives the same output, sample for sample.
        VocalEngineProcessor q;
        setup (q, LockMidiNote);
        juce::Random rng (77);
        const auto rq = renderMidi (q, a3, ev, [&rng] { return 1 + rng.nextInt (700); });
        float diff = 0.0f;
        for (size_t i = 0; i < a3.size(); ++i) diff = std::max (diff, std::abs (rq.left[i] - r.left[i]));
        check (! (diff > 0.0f), juce::String::formatted ("L2: MIDI lands on the control grid: blocks of 1-700 samples match blocks of 512 exactly (max difference %g)", (double) diff));
    }

    // ---- L3: Chord mode makes the held notes the scale ----
    {
        const double sung = 320.0;   // between D#4 (311.1) and E4 (329.6), nearer D#4
        const auto x = tone (3.0, sung, 0.4f);
        VocalEngineProcessor chromatic, chord;
        setup (chromatic, LockMidiChord);   // no notes held: the key and scale (chromatic)
        setup (chord, LockMidiChord);
        const auto rc = renderMidi (chromatic, x, {}, block512);
        const auto rh = renderMidi (chord, x, { { 0, 48, true }, { 0, 52, true }, { 0, 55, true } }, block512);   // C3 E3 G3
        const double free = measurePitch (rc.left, rc.right, (size_t) (1.5 * sr), x.size());
        const double locked = measurePitch (rh.left, rh.right, (size_t) (1.5 * sr), x.size());
        check (std::abs (cents (free, hz (63))) < 8.0 && std::abs (cents (locked, hz (64))) < 8.0,
               juce::String::formatted ("L3: 320 Hz sung: chromatic snaps to D#4 (%.2f Hz); with C-E-G held (any octave) it snaps to E4 (%.2f Hz, %+.1f cents)",
                                        free, locked, cents (locked, hz (64))));
    }

    // ---- L4: Transpose ----
    {
        const auto a3 = tone (3.0, 220.0, 0.4f);
        for (int st : { 12, -5, 7 })
        {
            VocalEngineProcessor p;
            setup (p, LockMidiOff);
            setParam (p, pid::lockTranspose, (float) st);
            const auto r = render512 (p, a3);
            const double out = measurePitch (r.left, r.right, (size_t) (1.5 * sr), a3.size());
            const double expect = 220.0 * std::exp2 (st / 12.0);
            check (std::abs (cents (out, expect)) < 8.0,
                   juce::String::formatted ("L4: transpose %+d st: A3 comes out at %.2f Hz (%+.1f cents from %.2f)", st, out, cents (out, expect), expect));
        }
    }

    // ---- L5: concert pitch ----
    {
        const auto x = tone (3.0, 432.0, 0.4f);
        VocalEngineProcessor at440, at432;
        setup (at440, LockMidiOff);
        setup (at432, LockMidiOff);
        setParam (at432, pid::lockReference, 432.0f);
        const auto r440 = render512 (at440, x), r432 = render512 (at432, x);
        const double o440 = measurePitch (r440.left, r440.right, (size_t) (1.5 * sr), x.size());
        const double o432 = measurePitch (r432.left, r432.right, (size_t) (1.5 * sr), x.size());
        check (std::abs (cents (o440, 440.0)) < 8.0 && std::abs (cents (o432, 432.0)) < 8.0,
               juce::String::formatted ("L5: a 432 Hz voice: at A4 = 440 it is pulled to %.2f Hz; at A4 = 432 it stays at %.2f Hz (%+.1f cents)",
                                        o440, o432, cents (o432, 432.0)));
    }

    // ---- L6: the parameters, as a host sees them ----
    {
        VocalEngineProcessor p;
        auto* t = p.apvts.getParameter (pid::lockTranspose);
        auto* ref = p.apvts.getParameter (pid::lockReference);
        auto* mode = p.apvts.getParameter (pid::lockMidi);
        check (p.acceptsMidi() && t != nullptr && ref != nullptr && mode != nullptr
                   && t->getText (t->convertTo0to1 (7.0f), 32) == "+7 st" && ref->getText (ref->convertTo0to1 (432.0f), 32) == "A4 = 432.0 Hz"
                   && mode->getText (mode->getDefaultValue(), 32) == "Off" && std::abs (ref->convertFrom0to1 (ref->getDefaultValue()) - 440.0f) < 0.01f,
               "L6: the plugin takes MIDI; Lock MIDI (Off by default), Transpose (+7 st) and Reference (A4 = 432.0 Hz, 440 by default) read clearly in a host");
    }

    // ---- L7: the Performance view's lead note, whether or not Layers is tracking ----
    {
        auto leadFor = [] (int layersMode)
        {
            VocalEngineProcessor p;
            p.loadPreset (0);
            setParam (p, modeIds[Layers], (float) layersMode);
            render512 (p, tone (1.5, 220.0, 0.4f));
            return p.liveView.load().leadNote;
        };
        const int dbl = leadFor (LayersDouble), har = leadFor (LayersHarmony), off = leadFor (LayersOff);
        check (dbl == 57 && har == 57 && off == 57,
               juce::String::formatted ("L7: a sung A3 shows as lead note 57 with Layers on Double (%d, from Lock: Layers skips its tracker), Harmony (%d, Layers' tracker) and Off (%d)", dbl, har, off));
    }
}
