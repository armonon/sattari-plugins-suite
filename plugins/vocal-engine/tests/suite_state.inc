// Regression checks for the state fixes from REVIEW-v0.3.md. Included inside main().
// B1 v0.2 migration round trip, B3 lock order, B4 nesting guards, S1 load-what-you-can,
// S2-S4 undo semantics, S5 host programs, and the minor state items. The deep-nesting
// checks (B4) come last: before the fix they crash the process.
{
    // Values that went through a parameter's 0..1 range and back: arm64 fuses multiply-adds, so the
    // last bit can differ from x86. Anything beyond rounding still fails.
    auto sameValue = [] (float a, float b) { return std::abs (a - b) <= 2.0e-6f * std::max (1.0f, std::abs (b)); };
    std::printf ("== State suite (REVIEW-v0.3 state fixes)\n");
    using Report = VocalEngineProcessor::StateLoadReport;

    const auto stPreset = [] (const char* name)
    {
        const auto& presets = factoryPresets();
        for (size_t i = 0; i < presets.size(); ++i) if (presets[i].name == name) return (int) i;
        return 0;
    };
    const auto paramsOf = [] (VocalEngineProcessor& p)
    {
        std::vector<float> v;
        for (auto* prm : p.getParameters())
            if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm)) v.push_back (r->convertFrom0to1 (r->getValue()));
        return v;
    };
    // Every parameter finite, inside its range and on its grid.
    const auto paramsLegal = [] (VocalEngineProcessor& p)
    {
        for (auto* prm : p.getParameters())
            if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
            {
                const float v = r->convertFrom0to1 (r->getValue());
                const auto& range = r->getNormalisableRange();
                if (! std::isfinite (v) || v < range.start || v > range.end || std::abs (range.snapToLegalValue (v) - v) > 1.0e-4f) return false;
            }
        return true;
    };
    const auto sameOverrides = [] (const Preset& a, const Preset& b)
    {
        for (int i = 0; i < numEP; ++i)
        {
            const float x = a.overrides[(size_t) i], y = b.overrides[(size_t) i];
            if (std::isfinite (x) != std::isfinite (y) || (std::isfinite (x) && ! juce::exactlyEqual (x, y))) return false;
        }
        return true;
    };
    const auto save = [] (VocalEngineProcessor& p) { juce::MemoryBlock b; p.getStateInformation (b); return b; };
    const auto load = [] (VocalEngineProcessor& p, const juce::MemoryBlock& b) { return p.restoreState (b.getData(), (int) b.getSize()); };
    const auto treeOf = [] (const juce::MemoryBlock& b) { return juce::ValueTree::readFromData (b.getData(), b.getSize()); };
    const auto blobOf = [] (const juce::ValueTree& t) { juce::MemoryOutputStream out; t.writeToStream (out); return out.getMemoryBlock(); };
    // Renders without calling prepareToPlay (the caller decides when the host prepares).
    const auto play = [] (VocalEngineProcessor& p, const std::vector<float>& in, int block)
    {
        juce::AudioBuffer<float> buffer (2, block);
        juce::MidiBuffer midi;
        Render r;
        r.left.resize (in.size()); r.right.resize (in.size());
        for (size_t pos = 0; pos < in.size(); pos += (size_t) block)
        {
            const int n = (int) std::min ((size_t) block, in.size() - pos);
            buffer.setSize (2, n, false, false, true);
            for (int ch = 0; ch < 2; ++ch) std::copy (in.begin() + (long) pos, in.begin() + (long) pos + n, buffer.getWritePointer (ch));
            p.processBlock (buffer, midi);
            std::copy (buffer.getReadPointer (0), buffer.getReadPointer (0) + n, r.left.begin() + (long) pos);
            std::copy (buffer.getReadPointer (1), buffer.getReadPointer (1) + n, r.right.begin() + (long) pos);
        }
        return r;
    };
    // A session with something different everywhere: preset, details, mixer, a pin, a shared
    // module, three distinct scenes, a distinct B side, scene 2 and side B selected.
    const auto richSession = [&] (VocalEngineProcessor& p)
    {
        p.loadPreset (stPreset ("Drill"));
        setParam (p, detailId (Presence, 3).toRawUTF8(), 0.77f);
        setParam (p, busId (BusChoir, BusPan).toRawUTF8(), -0.4f);
        p.setPinned ((int) EP::Warmth, 2.5f);
        p.selectModule (6, ve::rack::deess);
        p.selectScene (1);
        setParam (p, knobIds[Space], 0.05f);
        setParam (p, modeIds[Texture], (float) TextureGrit);
        p.selectScene (2);
        setParam (p, knobIds[Impact], 0.66f);
        p.selectModule (7, ve::rack::comp);
        p.selectScene (1);
        p.selectAB (1);
        setParam (p, pid::outGain, -6.0f);
        p.setPinned ((int) EP::ReverbSend, 0.1f);
    };
    // Everything the editor shows: parameters, scene and side, pins, preset name, program.
    const auto sameUi = [&] (VocalEngineProcessor& a, VocalEngineProcessor& b)
    {
        return paramsOf (a) == paramsOf (b) && a.selectedScene() == b.selectedScene() && a.selectedAB() == b.selectedAB()
            && sameOverrides (a.workingArch(), b.workingArch()) && a.presetDisplayName() == b.presetDisplayName()
            && a.getCurrentProgram() == b.getCurrentProgram();
    };
    // Visits every stored scene and side on both and compares what each shows.
    const auto sameStoredSlots = [&] (VocalEngineProcessor& a, VocalEngineProcessor& b)
    {
        bool same = true;
        const int scene = a.selectedScene(), side = a.selectedAB();
        for (int i = 0; i < 3; ++i) { a.selectScene (i); b.selectScene (i); same = same && sameUi (a, b); }
        for (int i = 0; i < 2; ++i) { a.selectAB (i); b.selectAB (i); same = same && sameUi (a, b); }
        a.selectScene (scene); b.selectScene (scene); a.selectAB (side); b.selectAB (side);
        return same;
    };
    struct HostSpy final : juce::AudioProcessorListener
    {
        std::vector<int> changed, begun, ended;
        int programChanges = 0;
        void audioProcessorParameterChanged (juce::AudioProcessor*, int i, float) override { changed.push_back (i); }
        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& d) override { if (d.programChanged) ++programChanges; }
        void audioProcessorParameterChangeGestureBegin (juce::AudioProcessor*, int i) override { begun.push_back (i); }
        void audioProcessorParameterChangeGestureEnd (juce::AudioProcessor*, int i) override { ended.push_back (i); }
        void clear() { changed.clear(); begun.clear(); ended.clear(); programChanges = 0; }
    };
    const auto gesture = [] (VocalEngineProcessor& p, const juce::String& id, std::initializer_list<float> values)
    {
        auto* prm = p.apvts.getParameter (id);
        prm->beginChangeGesture();
        for (float v : values) prm->setValueNotifyingHost (prm->convertTo0to1 (v));
        prm->endChangeGesture();
    };
    const auto undoDepth = [] (VocalEngineProcessor& p)
    {
        int n = 0;
        while (p.canUndo() && n < 100) { p.undo(); ++n; }
        return n;
    };
    // Builds a v0.2 session (version 2, no ARCH, only v0.2 parameters, presets 0-5) from a v3 blob.
    const auto toV2 = [&] (const juce::MemoryBlock& v3, int preset)
    {
        VocalEngineProcessor probe;
        juce::StringArray v3Only;
        for (int k = 0; k < NumKnobs; ++k) for (int d = 0; d < detailsPerKnob; ++d) v3Only.add (detailId (k, d));
        for (int b = 0; b < NumBuses; ++b) for (int prop = 0; prop < NumBusProps; ++prop) if (busHasProp (b, prop)) v3Only.add (busId (b, prop));
        for (int c = 0; c < NumSmartLocks; ++c) v3Only.add (smartLockId (c));
        v3Only.addArray ({ pid::morphAmount, pid::morphTarget, pid::abMatch });
        auto tree = treeOf (v3);
        tree.setProperty ("version", 2, nullptr);
        tree.setProperty ("preset", preset, nullptr);
        std::function<void (juce::ValueTree)> strip = [&] (juce::ValueTree t)
        {
            for (int i = t.getNumChildren(); --i >= 0;)
            {
                auto c = t.getChild (i);
                if (c.hasType ("ARCH") || (c.hasType ("PARAM") && v3Only.contains (c.getProperty ("id").toString()))) t.removeChild (i, nullptr);
                else strip (c);
            }
            if (t.hasProperty ("preset")) t.setProperty ("preset", preset, nullptr);
        };
        strip (tree);
        return blobOf (tree);
    };
    const auto phrase = phrases (1.5);

    // ---------------------------------------------------------------------------------
    std::printf ("-- B1: v0.2 sessions survive a save\n");
    {
        juce::MemoryBlock v3;
        {
            VocalEngineProcessor p;
            p.loadPreset (2);
            setParam (p, knobIds[Impact], 0.37f);
            p.selectModule (6, ve::rack::eq);
            p.selectScene (1);
            setParam (p, knobIds[Space], 0.05f);
            p.selectScene (2);
            setParam (p, knobIds[Texture], 0.81f);
            p.selectScene (1);
            p.selectAB (1);
            setParam (p, pid::outGain, -6.0f);
            setParam (p, knobIds[Impact], 0.37f);   // the live settings
            v3 = save (p);
        }
        const auto v2 = toV2 (v3, 2);
        VocalEngineProcessor m;
        const auto r1 = load (m, v2);
        const auto report1 = m.getLastStateLoadReport();
        const auto resaved = save (m);
        VocalEngineProcessor n;
        const auto r2 = load (n, resaved);
        const auto report2 = n.getLastStateLoadReport();
        const bool sameSave = save (n) == resaved;
        const bool ui = sameUi (m, n) && std::abs (n.value (knobIds[Impact]) - 0.37f) < 1.0e-4f && n.selectedScene() == 1 && n.selectedAB() == 1
                     && n.presetDisplayName() == factoryPresets()[2].name;
        float diff = -1.0f;
        {
            m.prepareToPlay (sr, 256); n.prepareToPlay (sr, 256);
            diff = maxDifference (play (m, phrase, 256), play (n, phrase, 256));
        }
        const bool slots = sameStoredSlots (m, n);
        n.selectScene (2);
        const bool scene3 = std::abs (n.value (knobIds[Texture]) - 0.81f) < 1.0e-4f;
        check (r1.wasOk() && r2.wasOk() && report1.outcome == Report::Outcome::loaded && report2.outcome == Report::Outcome::loaded
                   && sameSave && ui && slots && scene3 && juce::exactlyEqual (diff, 0.0f),
               juce::String::formatted ("v0.2 session -> load -> save -> load: second load %s, same params/scenes/A-B/pins/name %s, stored scenes %s, render difference %g",
                                        r2.wasOk() ? "ok" : r2.getErrorMessage().toRawUTF8(), ui ? "yes" : "no", slots ? "same" : "differ", diff));

        // Whatever loads must save into something that loads again (the invariant B1 broke):
        // bit-flipped sessions that are accepted (with repairs) are saved and reloaded.
        VocalEngineProcessor f;
        juce::Random rng (77);
        int accepted = 0, reloaded = 0, legal = 0;
        for (int i = 0; i < 300; ++i)
        {
            auto bent = v3;
            static_cast<unsigned char*> (bent.getData())[(size_t) rng.nextInt ((int) bent.getSize())] ^= (unsigned char) (1 + rng.nextInt (255));
            if (load (f, bent).failed()) continue;
            ++accepted;
            legal += paramsLegal (f) ? 1 : 0;
            VocalEngineProcessor g;
            reloaded += load (g, save (f)).wasOk() && paramsOf (g) == paramsOf (f) ? 1 : 0;
        }
        check (accepted > 0 && reloaded == accepted && legal == accepted,
               juce::String::formatted ("Every accepted bit-flipped session has legal values and saves into a session that reloads identically (%d/%d reloaded, %d legal)",
                                        reloaded, accepted, legal));
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- Round trip: save -> load at 44.1k, 48k, 96k\n");
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    {
        VocalEngineProcessor p;
        richSession (p);
        const auto blob = save (p);
        VocalEngineProcessor q;
        const auto r = load (q, blob);
        const bool ui = sameUi (p, q) && save (q) == blob;
        const auto in = phrasesAt (1.5, rate);
        p.prepareToPlay (rate, 512); q.prepareToPlay (rate, 512);
        const auto rp = play (p, in, 512), rq = play (q, in, 512);
        const float diff = maxDifference (rp, rq);
        const bool slots = sameStoredSlots (p, q);
        check (r.wasOk() && ui && slots && juce::exactlyEqual (diff, 0.0f) && allFinite (rq),
               juce::String::formatted ("%d Hz: reloaded session renders bit-identically (difference %g); params, scene %d, side %d, pins, \"%s\" and stored slots %s",
                                        (int) rate, diff, q.selectedScene(), q.selectedAB(), q.presetDisplayName().toRawUTF8(), ui && slots ? "identical" : "DIFFER"));
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- Host lifecycle around a state load\n");
    {
        juce::MemoryBlock blob;
        { VocalEngineProcessor p; richSession (p); blob = save (p); }
        // Re-prepare at a new rate and block size after a restore: same as a fresh instance.
        bool ok = true;
        juce::String detail;
        for (auto [rate, block] : { std::pair<double, int> { 96000.0, 64 }, { 44100.0, 1024 }, { 48000.0, 31 } })
        {
            VocalEngineProcessor p, fresh;
            p.prepareToPlay (48000.0, 512);
            play (p, phrasesAt (0.5, 48000.0), 512);
            load (p, blob);
            p.prepareToPlay (rate, block);
            load (fresh, blob);
            fresh.prepareToPlay (rate, block);
            const auto in = phrasesAt (1.0, rate);
            const auto a = play (p, in, block), b = play (fresh, in, block);
            const float d = maxDifference (a, b);
            ok = ok && juce::exactlyEqual (d, 0.0f) && allFinite (a) && p.getLatencySamples() == fresh.getLatencySamples();
            detail << juce::String::formatted ("%d/%d: %g ", (int) rate, block, d);
        }
        check (ok, "prepareToPlay at a new rate and block size after a restore matches a fresh instance (" + detail.trim() + ")");

        // A state load before playback starts renders sample-identically to a fresh instance.
        bool same = true;
        detail.clear();
        for (double rate : { 44100.0, 48000.0, 96000.0 })
        {
            VocalEngineProcessor p, fresh;
            p.loadPreset (5);
            p.prepareToPlay (rate, 256);   // the host prepares, then loads the session
            load (p, blob);
            load (fresh, blob);
            fresh.prepareToPlay (rate, 256);
            const auto in = phrasesAt (1.0, rate);
            const float d = maxDifference (play (p, in, 256), play (fresh, in, 256));
            same = same && juce::exactlyEqual (d, 0.0f);
            detail << juce::String::formatted ("%d: %g ", (int) rate, d);
        }
        check (same, "State loaded after prepare, before playback: identical to a fresh instance (" + detail.trim() + ")");

        // A state load while the host idles (processing silence): the knobs jump to the
        // loaded values instead of gliding for ~40 ms.
        VocalEngineProcessor src;
        src.loadPreset (1);
        setParam (src, pid::expression, 0.0f);
        setParam (src, knobIds[Impact], 0.9f);
        const auto loaded = save (src);
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::expression, 0.0f);
        setParam (p, knobIds[Impact], 0.1f);
        p.prepareToPlay (sr, 256);
        play (p, std::vector<float> ((size_t) sr / 2, 0.0f), 256);
        load (p, loaded);
        play (p, std::vector<float> (64, 0.0f), 64);
        const float eff = p.effectiveKnobs[Impact].load();
        check (std::abs (eff - 0.9f) < 1.0e-6f, juce::String::formatted ("Host state load while idle: Impact at %.4f after one block (loaded 0.9, no glide)", eff));
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- B3: one lock order (prepareToPlay vs. restore, undo, A/B)\n");
    {
        juce::MemoryBlock blobA, blobB;
        { VocalEngineProcessor p; richSession (p); blobA = save (p); }
        { VocalEngineProcessor p; p.loadPreset (3); p.selectModule (7, ve::rack::eq); blobB = save (p); }
        // Shared ownership: if the threads deadlock they are abandoned (and the process exits
        // after reporting), so nothing they touch may be destroyed under them.
        auto proc = std::make_shared<VocalEngineProcessor>();
        auto finished = std::make_shared<std::atomic<int>>(0);
        constexpr int rounds = 400;
        std::thread ([proc, finished]
        {
            const double rates[] { 44100.0, 48000.0, 96000.0 };
            const int blocks[] { 64, 512, 31 };
            for (int i = 0; i < rounds; ++i) proc->prepareToPlay (rates[i % 3], blocks[i % 3]);
            ++*finished;
        }).detach();
        std::thread ([proc, finished, blobA, blobB]
        {
            for (int i = 0; i < rounds; ++i)
            {
                const auto& b = (i % 2) == 0 ? blobA : blobB;
                proc->restoreState (b.getData(), (int) b.getSize());
                proc->selectAB (1 - proc->selectedAB());
                proc->selectScene ((proc->selectedScene() + 1) % 3);
                proc->selectModule (6, (i % 3) == 0 ? ve::rack::eq : ve::rack::comp);
                proc->undo();
                proc->redo();
                proc->resetChain();
            }
            ++*finished;
        }).detach();
        const auto start = std::chrono::steady_clock::now();
        while (finished->load() < 2 && std::chrono::steady_clock::now() - start < std::chrono::seconds (120))
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
        const bool done = finished->load() == 2;
        const double secs = std::chrono::duration<double> (std::chrono::steady_clock::now() - start).count();
        check (done, juce::String::formatted ("prepareToPlay x%d on one thread while another restores, switches A/B and scenes, swaps modules, undoes: %s after %.1f s",
                                              rounds, done ? "both finished" : "DEADLOCK (timed out)", secs));
        if (! done)
        {
            std::printf ("\nFAILED: deadlock, abandoning the remaining checks (%d failure(s))\n", failures);
            std::fflush (stdout);
            std::_Exit (1);
        }
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- restoreState while the audio thread runs\n");
    {
        juce::MemoryBlock blobA, blobB;
        { VocalEngineProcessor p; richSession (p); blobA = save (p); }
        { VocalEngineProcessor p; p.loadPreset (stPreset ("Atmospheric")); p.selectModule (6, ve::rack::heat); setParam (p, knobIds[Space], 0.9f); blobB = save (p); }
        auto proc = std::make_shared<VocalEngineProcessor>();
        proc->prepareToPlay (sr, 256);
        auto finished = std::make_shared<std::atomic<bool>> (false);
        auto stop = std::make_shared<std::atomic<bool>> (false);
        auto bad = std::make_shared<std::atomic<int>> (0);
        auto blocks = std::make_shared<std::atomic<int>> (0);
        std::thread ([proc, finished, stop, bad, blocks]
        {
            juce::AudioBuffer<float> b (2, 256);
            juce::MidiBuffer midi;
            for (int i = 0; ! stop->load() && i < 20000; ++i)
            {
                for (int ch = 0; ch < 2; ++ch)
                    for (int s = 0; s < 256; ++s) b.setSample (ch, s, 0.3f * std::sin ((float) (i * 256 + s) * 0.031f));
                proc->processBlock (b, midi);
                for (int ch = 0; ch < 2; ++ch)
                    for (int s = 0; s < 256; ++s) if (! std::isfinite (b.getSample (ch, s)) || std::abs (b.getSample (ch, s)) > 4.0f) ++*bad;
                ++*blocks;
            }
            finished->store (true);
        }).detach();
        int loads = 0, okLoads = 0;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 60; ++i)
        {
            const auto& b = (i % 2) == 0 ? blobA : blobB;
            okLoads += proc->restoreState (b.getData(), (int) b.getSize()).wasOk() ? 1 : 0;
            ++loads;
            proc->selectScene (i % 3);
            proc->undo();
        }
        stop->store (true);
        while (! finished->load() && std::chrono::steady_clock::now() - start < std::chrono::seconds (120))
            std::this_thread::sleep_for (std::chrono::milliseconds (2));
        check (finished->load() && okLoads == loads && bad->load() == 0 && blocks->load() > 0,
               juce::String::formatted ("%d restores (+ scene switches and undo) while another thread ran %d audio blocks: %d loaded, %d non-finite or wild samples",
                                        loads, blocks->load(), okLoads, bad->load()));
        if (! finished->load()) { std::printf ("\nFAILED: audio thread stuck\n"); std::fflush (stdout); std::_Exit (1); }
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- S1: load what can be understood, report the rest\n");
    {
        VocalEngineProcessor p;
        richSession (p);
        const auto good = save (p);
        const auto values = paramsOf (p);
        const auto edited = [&] (const std::function<void (juce::ValueTree&)>& edit)
        {
            auto t = treeOf (good);
            edit (t);
            return blobOf (t);
        };
        const auto liveParams = [] (juce::ValueTree& t) { return t.getChildWithName ("VocalEngine"); };

        {   // An extra parameter from a newer build: ignored, everything else loads.
            const auto blob = edited ([&] (juce::ValueTree& t)
            {
                for (auto tree : { liveParams (t), t.getChildWithName ("SCENES").getChild (0) })
                {
                    juce::ValueTree extra ("PARAM");
                    extra.setProperty ("id", "future_param", nullptr);
                    extra.setProperty ("value", 0.5, nullptr);
                    tree.addChild (extra, 3, nullptr);
                }
            });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const auto rep = q.getLastStateLoadReport();
            check (r.wasOk() && paramsOf (q) == values && q.selectedScene() == 1 && rep.outcome == Report::Outcome::repaired
                       && rep.summary.contains ("unknown setting") && q.apvts.getParameter ("future_param") == nullptr,
                   "v3 state with an extra unknown parameter loads with it ignored; report: \"" + rep.summary + "\"");
        }
        {   // Lock era (v0.3, architecture version 1): the second knob was Lock, pitch correction.
            // Its values load as Motion off, and the retired Lock-only settings (MIDI,
            // Transpose, Reference) are dropped without being reported as unknown.
            const auto blob = edited ([&] (juce::ValueTree& t)
            {
                auto live = liveParams (t);
                auto arch = live.getChildWithName ("ARCH");
                auto json = juce::JSON::parse (arch.getProperty ("json").toString());
                json.getDynamicObject()->setProperty ("version", 1);
                if (auto* knobs = json["knobs"].getArray()) knobs->getReference (Motion) = 0.7;
                if (auto* modes = json["modes"].getArray()) modes->getReference (Motion) = 3;
                arch.setProperty ("json", juce::JSON::toString (json, true), nullptr);
                for (auto param : live)
                {
                    const auto id = param.getProperty ("id").toString();
                    if (id == knobIds[Motion]) param.setProperty ("value", 0.8, nullptr);
                    if (id == modeIds[Motion]) param.setProperty ("value", 3.0, nullptr);
                    if (id == detailId (Motion, 1)) param.setProperty ("value", 0.95, nullptr);
                }
                for (const char* retired : { "lock_midi", "lock_transpose", "lock_reference" })
                {
                    juce::ValueTree old ("PARAM");
                    old.setProperty ("id", retired, nullptr);
                    old.setProperty ("value", 1.0, nullptr);
                    live.appendChild (old, nullptr);
                }
            });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const auto rep = q.getLastStateLoadReport();
            const auto arch = q.workingArch();
            bool detailsMiddle = true;
            for (int d = 0; d < detailsPerKnob; ++d) detailsMiddle = detailsMiddle && std::abs (q.value (detailId (Motion, d)) - 0.5f) < 1.0e-4f;
            check (r.wasOk() && q.value (knobIds[Motion]) == 0.0f && juce::roundToInt (q.value (modeIds[Motion])) == MotionChorus && detailsMiddle
                       && arch.knobs[Motion] == 0.0f && arch.modes[Motion] == MotionChorus && ! rep.summary.contains ("unknown")
                       && q.apvts.getParameter ("lock_midi") == nullptr,
                   "Lock-era session (architecture v1, Lock at 0.8): loads with Motion off (knob 0, Chorus, shaping centred) and no unknown settings; report: \"" + rep.summary + "\"");
        }
        {   // A v0.3 session (format 3): Lock era whatever its architecture says. Its live
            // snapshot has a damaged architecture and scene 1 an intact one; both load with
            // Motion off.
            const auto blob = edited ([&] (juce::ValueTree& t)
            {
                t.setProperty ("version", 3, nullptr);
                auto setLock = [] (juce::ValueTree snap)
                {
                    for (auto param : snap)
                    {
                        const auto id = param.getProperty ("id").toString();
                        if (id == knobIds[Motion]) param.setProperty ("value", 0.75, nullptr);
                        if (id == modeIds[Motion]) param.setProperty ("value", 2.0, nullptr);
                    }
                };
                auto live = liveParams (t);
                setLock (live);
                live.getChildWithName ("ARCH").setProperty ("json", "{ damaged", nullptr);
                auto scene = t.getChildWithName ("SCENES").getChild (0);
                if (scene.isValid()) setLock (scene);
            });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const bool liveOff = q.value (knobIds[Motion]) == 0.0f && juce::roundToInt (q.value (modeIds[Motion])) == MotionChorus && q.workingArch().knobs[Motion] == 0.0f;
            q.selectScene (0);
            const bool sceneOff = q.value (knobIds[Motion]) == 0.0f && juce::roundToInt (q.value (modeIds[Motion])) == MotionChorus;
            check (r.wasOk() && liveOff && sceneOff,
                   juce::String::formatted ("v0.3 session (format 3, Lock 0.75 Melodic, live architecture damaged): Motion off live (%s) and in scene 1 (%s)", liveOff ? "yes" : "no", sceneOff ? "yes" : "no"));
        }
        {   // A current session keeps its Motion settings.
            VocalEngineProcessor a;
            a.loadPreset (2);
            setParam (a, knobIds[Motion], 0.8f);
            setParam (a, modeIds[Motion], (float) MotionPhaser);
            setParam (a, detailId (Motion, 1).toRawUTF8(), 0.9f);
            VocalEngineProcessor q;
            load (q, save (a));
            check (std::abs (q.value (knobIds[Motion]) - 0.8f) < 1.0e-4f && juce::roundToInt (q.value (modeIds[Motion])) == MotionPhaser
                       && std::abs (q.value (detailId (Motion, 1)) - 0.9f) < 1.0e-4f,
                   "A session saved with Motion (Phaser at 0.8) reloads with it unchanged");
        }
        {   // Version 4: loads what it understands and says so.
            const auto blob = edited ([] (juce::ValueTree& t) { t.setProperty ("version", VocalEngineProcessor::stateVersion + 1, nullptr); });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const auto rep = q.getLastStateLoadReport();
            check (r.wasOk() && paramsOf (q) == values && q.selectedAB() == 1 && rep.outcome == Report::Outcome::repaired && rep.summary.contains ("newer version"),
                   "State version 4 loads what it can and reports it: \"" + rep.summary + "\"");
        }
        {   // Missing parameters -> defaults; out of range -> clamped; unknown mode -> default mode.
            const auto blob = edited ([&] (juce::ValueTree& t)
            {
                auto live = liveParams (t);
                live.removeChild (live.getChildWithProperty ("id", detailId (Presence, 3)), nullptr);
                live.getChildWithProperty ("id", knobIds[Impact]).setProperty ("value", 1.0e9, nullptr);
                live.getChildWithProperty ("id", modeIds[Texture]).setProperty ("value", 99, nullptr);
                live.getChildWithProperty ("id", pid::outGain).setProperty ("value", "loud", nullptr);
            });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const auto rep = q.getLastStateLoadReport();
            const bool repaired = std::abs (q.value (detailId (Presence, 3)) - 0.5f) < 1.0e-4f && sameValue (q.value (knobIds[Impact]), 1.0f)
                               && juce::roundToInt (q.value (modeIds[Texture])) == 0 && sameValue (q.value (pid::outGain), 0.0f)
                               && paramsLegal (q);
            auto expected = values;   // everything else exactly as saved
            const auto missingId = detailId (Presence, 3);   // named: the list below only holds pointers
            for (const auto* id : { missingId.toRawUTF8(), knobIds[Impact], modeIds[Texture], pid::outGain })
            {
                auto* prm = dynamic_cast<juce::RangedAudioParameter*> (q.apvts.getParameter (id));
                expected[(size_t) prm->getParameterIndex()] = prm->convertFrom0to1 (prm->getValue());
            }
            const auto got = paramsOf (q);
            bool restKept = got.size() == expected.size();
            for (size_t i = 0; restKept && i < got.size(); ++i) restKept = sameValue (got[i], expected[i]);
            check (r.wasOk() && repaired && restKept && rep.outcome == Report::Outcome::repaired && rep.details.size() >= 2,
                   "Missing -> default, out of range -> clamped, unknown mode -> default mode, the rest kept: \"" + rep.summary + "\"");
        }
        {   // A preset index this build does not have: params kept, preset becomes custom.
            const auto blob = edited ([&] (juce::ValueTree& t)
            {
                t.setProperty ("preset", 999, nullptr);
                liveParams (t).setProperty ("preset", 999, nullptr);
            });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const auto rep = q.getLastStateLoadReport();
            check (r.wasOk() && paramsOf (q) == values && q.getCurrentProgram() == -1 && q.presetDisplayName() == p.presetDisplayName()
                       && sameOverrides (q.workingArch(), p.workingArch()) && rep.outcome == Report::Outcome::repaired,
                   "Unknown preset index 999: every parameter and the architecture kept, program is custom (-1): \"" + rep.summary + "\"");
        }
        {   // Unknown modes inside the architecture fall back to the default mode.
            const auto blob = edited ([&] (juce::ValueTree& t)
            {
                auto arch = liveParams (t).getChildWithName ("ARCH");
                auto json = juce::JSON::parse (arch.getProperty ("json").toString());
                json.getDynamicObject()->setProperty ("modes", juce::Array<juce::var> { 1, 42, 0, 0, 7, 1 });
                json.getDynamicObject()->setProperty ("knobs", juce::Array<juce::var> { 0.5, 3.0, 0.5, 0.5, 0.5, -1.0 });
                arch.setProperty ("json", juce::JSON::toString (json), nullptr);
            });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const auto arch = q.workingArch();
            check (r.wasOk() && arch.modes[Impact] == 1 && arch.modes[Motion] == 0 && arch.modes[Layers] == 0 && juce::exactlyEqual (arch.knobs[Motion], 1.0f)
                       && juce::exactlyEqual (arch.knobs[Space], 0.0f) && paramsOf (q) == values,
                   "Architecture with unknown modes and out-of-range knobs loads repaired (modes -> default, knobs clamped)");
        }
        {   // Missing scene section and bad selections: repaired, live settings intact.
            const auto blob = edited ([] (juce::ValueTree& t)
            {
                t.removeChild (t.getChildWithName ("SCENES"), nullptr);
                t.setProperty ("ab", 9, nullptr);
            });
            VocalEngineProcessor q;
            const auto r = load (q, blob);
            const auto rep = q.getLastStateLoadReport();
            VocalEngineProcessor again;
            check (r.wasOk() && paramsOf (q) == values && q.selectedAB() == 0 && rep.outcome == Report::Outcome::repaired && load (again, save (q)).wasOk(),
                   "Missing scenes and an unknown A/B selection: live settings kept, the rest repaired: \"" + rep.summary + "\"");
        }
        {   // Truly unreadable data is still refused, reported, and changes nothing.
            VocalEngineProcessor q;
            q.loadPreset (4);
            const auto before = save (q);
            juce::MemoryBlock noise (3000);
            juce::Random (5).fillBitsRandomly (noise.getData(), noise.getSize());
            const auto r1 = load (q, noise);
            const auto rep1 = q.getLastStateLoadReport();
            const auto noParams = edited ([&] (juce::ValueTree& t) { t.removeChild (liveParams (t), nullptr); });
            const auto r2 = load (q, noParams);
            const auto oldVersion = edited ([] (juce::ValueTree& t) { t.setProperty ("version", 1, nullptr); });
            const auto r3 = load (q, oldVersion);
            q.setStateInformation (noise.getData(), (int) noise.getSize());
            const auto rep4 = q.getLastStateLoadReport();
            check (r1.failed() && r2.failed() && r3.failed() && rep1.outcome == Report::Outcome::refused && rep1.summary.isNotEmpty()
                       && rep4.outcome == Report::Outcome::refused && rep4.revision > rep1.revision && save (q) == before,
                   "Unreadable data (random bytes, no settings, bad version) is refused, reported (\"" + rep1.summary + "\"), state unchanged");
        }
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- S2: undo restores the scene and A/B selection with the stored slots\n");
    {
        // The review's scenario: switch scene, undo, switch back.
        VocalEngineProcessor p;
        setParam (p, knobIds[Impact], 0.2f);    // scene 1
        p.selectScene (1);
        setParam (p, knobIds[Impact], 0.7f);    // scene 2's own sound
        p.selectScene (0);
        p.selectScene (1);                      // back on scene 2 (0.7)
        p.undo();                               // undo the switch: scene 1 again
        const bool undone = p.selectedScene() == 0 && std::abs (p.value (knobIds[Impact]) - 0.2f) < 1.0e-4f;
        p.selectScene (1);                      // scene 2 must still hold 0.7
        const bool kept = std::abs (p.value (knobIds[Impact]) - 0.7f) < 1.0e-4f;
        p.selectScene (0);
        const bool scene1 = std::abs (p.value (knobIds[Impact]) - 0.2f) < 1.0e-4f;
        check (undone && kept && scene1, juce::String::formatted ("Undo after a scene switch: shows scene %d and plays it; switching back finds scene 2 intact (%s)",
                                                                 p.selectedScene() + 1, kept ? "0.7 kept" : "OVERWRITTEN"));

        VocalEngineProcessor q;
        setParam (q, pid::outGain, -3.0f);      // side A
        q.selectAB (1);
        setParam (q, pid::outGain, -9.0f);      // side B
        q.selectAB (0);
        q.undo();                               // back to side B
        const bool onB = q.selectedAB() == 1 && std::abs (q.value (pid::outGain) + 9.0f) < 1.0e-4f;
        q.redo();                               // and forward to side A
        const bool onA = q.selectedAB() == 0 && std::abs (q.value (pid::outGain) + 3.0f) < 1.0e-4f;
        q.copyAB();                             // overwrites B with A ...
        q.undo();                               // ... and undo brings B back
        q.selectAB (1);
        const bool bBack = std::abs (q.value (pid::outGain) + 9.0f) < 1.0e-4f;
        check (onB && onA && bBack, "Undo/redo across A/B switches keep side and sound together; undoing Copy restores the overwritten side");
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- S3: undo changes only what differs, inside host gestures\n");
    {
        VocalEngineProcessor p;
        HostSpy spy;
        p.addListener (&spy);
        p.captureUndo();
        setParam (p, knobIds[Impact], 0.9f);
        setParam (p, busId (BusLead, BusLevel).toRawUTF8(), -5.0f);
        spy.clear();
        p.undo();
        const auto impact = p.apvts.getParameter (knobIds[Impact])->getParameterIndex();
        const auto level = p.apvts.getParameter (busId (BusLead, BusLevel))->getParameterIndex();
        std::vector<int> changed = spy.changed;
        std::sort (changed.begin(), changed.end());
        changed.erase (std::unique (changed.begin(), changed.end()), changed.end());
        std::vector<int> expected { impact, level };
        std::sort (expected.begin(), expected.end());
        auto begun = spy.begun, ended = spy.ended;
        std::sort (begun.begin(), begun.end()); std::sort (ended.begin(), ended.end());
        check (changed == expected && begun == expected && ended == expected,
               juce::String::formatted ("Undo of two edits: %d parameter(s) sent to the host, %d gesture begin(s), %d end(s) (expect 2/2/2)",
                                        (int) changed.size(), (int) begun.size(), (int) ended.size()));
        p.removeListener (&spy);
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- S4: every gesture is one undo step\n");
    {
        VocalEngineProcessor p;
        const bool startClean = ! p.canUndo();
        gesture (p, modeIds[Space], { 1.0f, 2.0f, 3.0f });   // a mode box
        gesture (p, pid::quality, { 0.0f });                 // Quality
        gesture (p, pid::key, { 4.0f });                     // Key
        gesture (p, pid::morphAmount, { 0.1f, 0.2f, 0.3f, 0.4f });   // morph drag
        gesture (p, smartLockId (SmartSpace), { 1.0f });     // Smart Lock
        gesture (p, pid::bypass, { 1.0f });                  // Bypass
        gesture (p, busId (BusDelay, BusLevel), { -3.0f, -6.0f });   // Mixer
        gesture (p, mapLockIds[Layers], { 1.0f });           // map lock
        p.undo();
        const bool lastUndone = juce::exactlyEqual (p.value (mapLockIds[Layers]), 0.0f) && sameValue (p.value (busId (BusDelay, BusLevel)), -6.0f);
        p.undo(); p.undo();
        const bool bypassUndone = juce::exactlyEqual (p.value (pid::bypass), 0.0f) && std::abs (p.value (pid::morphAmount) - 0.4f) < 1.0e-4f;
        p.redo(); p.redo(); p.redo();
        const int steps = undoDepth (p);
        const bool allBack = juce::roundToInt (p.value (modeIds[Space])) == 0 && juce::roundToInt (p.value (pid::quality)) == QualityMix
                          && juce::roundToInt (p.value (pid::key)) == 9 && juce::exactlyEqual (p.value (pid::morphAmount), 0.0f);
        check (startClean && lastUndone && bypassUndone && steps == 8 && allBack,
               juce::String::formatted ("8 gestures (mode, Quality, Key, morph drag, Smart Lock, Bypass, Mixer, map lock) = %d undo steps, each undone on its own", steps));

        VocalEngineProcessor q;
        q.captureUndo();                                     // the editor's explicit capture ...
        q.captureUndo();                                     // (a repeat with nothing changed)
        gesture (q, knobIds[Texture], { 0.3f, 0.4f });       // ... then the slider's gesture
        const int one = undoDepth (q);
        check (one == 1, juce::String::formatted ("Explicit captureUndo() (twice) plus the gesture it precedes: %d step (expect 1)", one));

        VocalEngineProcessor r;
        r.loadPreset (3);
        r.selectModule (6, ve::rack::eq);
        r.applyPlan ({ { ve::Edit::Param, knobIds[Space], 0.9f, "Space" }, { ve::Edit::Pin, "Deess", 0.4f, "De-ess" } });
        const int internal = undoDepth (r);
        check (internal == 3, juce::String::formatted ("Preset load, module swap and a plan (which set parameters with gestures) record %d steps (expect 3)", internal));

        // A gesture from another thread is recorded on the message thread, from its start value.
        VocalEngineProcessor t;
        // canUndo() off the message thread reads the history without flushing (on the message
        // thread it flushes first so the Undo button is current), so check it on that thread.
        bool deferred = false;
        std::thread ([&t, &gesture, &deferred] { gesture (t, pid::outGain, { -2.0f, -4.0f }); deferred = ! t.canUndo(); }).join();
        t.flushPendingGestureUndo();
        t.undo();
        check (deferred && sameValue (t.value (pid::outGain), 0.0f) && ! t.canUndo(),
               "A gesture from another thread: no step recorded off the message thread; flushed later as one step that restores the start value");

        // Pins: wheel/keyboard steps on one pin coalesce; a drag is one step.
        VocalEngineProcessor u;
        for (int i = 0; i < 6; ++i) u.setPinned ((int) EP::ReverbSend, 0.1f + 0.05f * (float) i);
        u.setPinned ((int) EP::Deess, 0.3f);                 // another pin: a new step
        juce::Thread::sleep ((int) VocalEngineProcessor::pinCoalesceMs + 100);
        u.setPinned ((int) EP::Deess, 0.5f);                 // after the window: a new step
        u.beginPinEdit ((int) EP::Warmth);
        for (int i = 0; i < 10; ++i) u.setPinned ((int) EP::Warmth, (float) i * 0.2f);
        u.endPinEdit();
        u.undo();
        const bool dragUndone = ! std::isfinite (u.workingArch().overrides[(size_t) EP::Warmth]);
        const int pinSteps = 1 + undoDepth (u);
        check (pinSteps == 4 && dragUndone && ! std::isfinite (u.workingArch().overrides[(size_t) EP::ReverbSend]),
               juce::String::formatted ("Pin edits: 6 quick steps on one pin, another pin, the same pin later, a 10-step drag = %d undo steps (expect 4)", pinSteps));
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- S5: host programs\n");
    {
        auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ve-state-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
        tmp.createDirectory();
        const auto file = tmp.getChildFile ("My Lead.vepreset");
        {
            auto arch = factoryPresets()[(size_t) stPreset ("Atmospheric")];
            arch.name = "My Lead";
            auto* root = new juce::DynamicObject();
            root->setProperty ("format", "sattari-vocal-engine-user-preset");
            root->setProperty ("version", 1);
            root->setProperty ("arch", toVar (arch));
            root->setProperty ("params", juce::var (new juce::DynamicObject()));
            file.replaceWithText (juce::JSON::toString (juce::var (root)));
        }
        VocalEngineProcessor p;
        HostSpy spy;
        p.addListener (&spy);
        p.loadPreset (2);
        const bool told = spy.programChanges > 0;
        spy.clear();
        const auto r = p.loadUserPreset (file);
        const bool custom = r.wasOk() && p.getCurrentProgram() == -1 && p.getProgramName (p.getCurrentProgram()) == "My Lead" && spy.programChanges > 0;
        const auto blob = save (p);
        VocalEngineProcessor q;
        load (q, blob);
        const bool reloaded = q.getCurrentProgram() == -1 && q.presetDisplayName() == "My Lead";
        check (told && custom && reloaded, juce::String::formatted ("User preset: program %d \"%s\", host told the program changed, kept after reload",
                                                                   p.getCurrentProgram(), p.getProgramName (p.getCurrentProgram()).toRawUTF8()));
        {
            // A user preset saved with Lock (v0.3): its Lock values are not read as Motion.
            const auto old = tmp.getChildFile ("Tuned Lead.vepreset");
            auto arch = factoryPresets()[(size_t) stPreset ("Atmospheric")];
            arch.name = "Tuned Lead";
            auto archVar = toVar (arch);
            archVar.getDynamicObject()->setProperty ("version", 1);
            if (auto* knobs = archVar["knobs"].getArray()) knobs->getReference (Motion) = 0.9;
            auto* params = new juce::DynamicObject();
            params->setProperty (knobIds[Motion], 0.9);
            params->setProperty (modeIds[Motion], 4);
            params->setProperty (detailId (Motion, 0), 1.0);
            params->setProperty ("lock_midi", 1);
            auto* root = new juce::DynamicObject();
            root->setProperty ("format", "sattari-vocal-engine-user-preset");
            root->setProperty ("version", 1);
            root->setProperty ("arch", archVar);
            root->setProperty ("params", juce::var (params));
            old.replaceWithText (juce::JSON::toString (juce::var (root)));
            VocalEngineProcessor u;
            const auto r2 = u.loadUserPreset (old);
            check (r2.wasOk() && u.value (knobIds[Motion]) == 0.0f && juce::roundToInt (u.value (modeIds[Motion])) == MotionChorus
                       && std::abs (u.value (detailId (Motion, 0)) - 1.0f) > 0.1f,
                   juce::String::formatted ("Lock-era user preset: loads with Motion off (knob %.2f, mode %d)", u.value (knobIds[Motion]), juce::roundToInt (u.value (modeIds[Motion]))));
        }

        // A host program change is one undo step; asking for the current program is a no-op.
        VocalEngineProcessor h;
        richSession (h);
        const auto before = paramsOf (h);
        const auto beforeArch = h.workingArch();
        const int program = h.getCurrentProgram();
        h.setCurrentProgram (program);                       // e.g. re-sent by the host after a load
        const bool untouched = paramsOf (h) == before;
        h.setCurrentProgram ((program + 1) % h.getNumPrograms());
        const bool loaded = h.getCurrentProgram() == (program + 1) % h.getNumPrograms() && paramsOf (h) != before;
        h.undo();
        check (untouched && loaded && paramsOf (h) == before && sameOverrides (h.workingArch(), beforeArch) && h.getCurrentProgram() == program,
               "Host setCurrentProgram: the current program changes nothing; another program is one undo step (details, mixer, pins back)");
        p.removeListener (&spy);
        tmp.deleteRecursively();
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- Minor: Smart Lock Space, Morph Target\n");
    {
        VocalEngineProcessor p;
        const int from = stPreset ("Atmospheric"), to = stPreset ("Clean Rap");
        p.loadPreset (from);
        setParam (p, smartLockId (SmartSpace).toRawUTF8(), 1.0f);
        p.loadPreset (to);
        bool held = true, differs = false;
        const auto working = p.workingArch();
        for (int c = 0; c < 4; ++c)
        {
            const auto& a = factoryPresets()[(size_t) from].corners[(size_t) c];
            const auto& w = working.corners[(size_t) c];
            const auto& b = factoryPresets()[(size_t) to].corners[(size_t) c];
            held = held && juce::exactlyEqual (w.reverbDuck, a.reverbDuck) && juce::exactlyEqual (w.delayDuck, a.delayDuck) && juce::exactlyEqual (w.delaySend, a.delaySend);
            differs = differs || ! juce::exactlyEqual (a.reverbDuck, b.reverbDuck) || ! juce::exactlyEqual (a.delayDuck, b.delayDuck) || ! juce::exactlyEqual (a.delaySend, b.delaySend);
        }
        check (held, juce::String ("Smart Lock Space keeps the Performance Map duck and send offsets") + (differs ? "" : " (presets share them)"));

        auto* target = dynamic_cast<juce::AudioParameterChoice*> (p.apvts.getParameter (pid::morphTarget));
        setParam (p, pid::morphTarget, 3.0f);
        VocalEngineProcessor q;
        load (q, save (p));
        check (target != nullptr && target->choices.size() == morphTargetSlots && juce::roundToInt (q.value (pid::morphTarget)) == 3
                   && target->choices[1] == factoryPresets()[1].name,
               juce::String::formatted ("Morph Target has a fixed %d-slot list (automation mapping independent of the factory list); slot 3 recalls as 3",
                                        target != nullptr ? target->choices.size() : 0));
    }

    // ---------------------------------------------------------------------------------
    std::printf ("-- B4: deep nesting is refused without recursion\n");
    {
        VocalEngineProcessor p;
        p.loadPreset (stPreset ("Drill"));
        const auto good = save (p);
        auto t = treeOf (good);
        t.getChildWithName ("VocalEngine").getChildWithName ("ARCH").setProperty ("json", juce::String::repeatedString ("[", 300000), nullptr);
        VocalEngineProcessor q;
        const auto r = load (q, blobOf (t));
        const auto rep = q.getLastStateLoadReport();
        check (r.wasOk() && rep.summary.contains ("architecture") && q.workingArch().name == "Drill" && paramsOf (q) == paramsOf (p),
               "ARCH of 300k '[': not parsed, the preset's architecture used, settings loaded: \"" + rep.summary + "\"");

        juce::String xmlText ("<VocalEngine preset=\"0\">");
        xmlText << juce::String::repeatedString ("<a>", 200000) << juce::String::repeatedString ("</a>", 200000) << "</VocalEngine>";
        juce::MemoryBlock xml;
        {
            juce::MemoryOutputStream out (xml, false);
            out.writeInt (0x21324356);
            out.writeInt ((int) xmlText.getNumBytesAsUTF8() + 1);
            out << xmlText;
            out.writeByte (0);
        }
        VocalEngineProcessor x;
        x.loadPreset (4);
        const auto before = save (x);
        const auto rx = load (x, xml);
        check (rx.failed() && save (x) == before, "v0.1 XML nested 200k deep: refused without crashing, state unchanged (" + rx.getErrorMessage() + ")");

        auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ve-deep-" + juce::String (juce::Random::getSystemRandom().nextInt64()) + ".vepreset");
        tmp.replaceWithText ("{\"format\": \"sattari-vocal-engine-user-preset\", \"arch\": " + juce::String::repeatedString ("[", 1500000) + "}");
        const auto rp = x.loadUserPreset (tmp);
        tmp.deleteFile();
        check (rp.failed() && save (x) == before, "A 1.5 MB .vepreset of '[': refused without crashing (" + rp.getErrorMessage() + ")");
        // The real documents are shallow: measure every factory architecture.
        int deepest = 0;
        for (const auto& preset : factoryPresets())
        {
            const auto json = juce::JSON::toString (toVar (preset), true);
            int depth = 1;
            while (! ve::jsonNestingWithin (json, depth)) ++depth;
            deepest = std::max (deepest, depth);
        }
        check (deepest < ve::maximumJsonDepth, juce::String::formatted ("Factory architectures nest %d deep (session ARCH), %d in a .vepreset; the limit is %d",
                                                                        deepest, deepest + 1, ve::maximumJsonDepth));
        check (ve::jsonNestingWithin ("{\"a\": \"[[[[[[[[[[[[[[[[[[[[\", 'b': ['x]]]]', 1]}", 3) && ! ve::jsonNestingWithin ("[[[[\"]\"", 3),
               "JSON nesting scan ignores brackets inside strings and counts the rest");
    }
}
