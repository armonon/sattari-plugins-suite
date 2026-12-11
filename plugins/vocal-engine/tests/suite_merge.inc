// Integration checks for the pieces that join the DSP, state and UI work. Included inside main().
    std::printf ("== Integration: load report banner, editor size, bounded Assistant files\n");
    {
        const auto saveOf = [] (VocalEngineProcessor& p) { juce::MemoryBlock b; p.getStateInformation (b); return b; };
        const auto treeOf = [] (const juce::MemoryBlock& b) { return juce::ValueTree::readFromData (b.getData(), b.getSize()); };
        const auto blobOf = [] (const juce::ValueTree& t) { juce::MemoryOutputStream out; t.writeToStream (out); return out.getMemoryBlock(); };
        const auto editorOf = [] (VocalEngineProcessor& p) { return std::unique_ptr<VocalEngineEditor> (dynamic_cast<VocalEngineEditor*> (p.createEditor())); };

        {   // A session that needed repair shows its summary in the editor; a clean one shows nothing.
            VocalEngineProcessor p;
            p.prepareToPlay (sr, 512);
            auto t = treeOf (saveOf (p));
            juce::ValueTree extra ("PARAM");
            extra.setProperty ("id", "future_param", nullptr);
            extra.setProperty ("value", 0.5, nullptr);
            t.getChildWithName ("VocalEngine").addChild (extra, 0, nullptr);
            const auto repaired = blobOf (t);

            VocalEngineProcessor q;
            q.prepareToPlay (sr, 512);
            auto ed = editorOf (q);
            ed->refreshStateReport();
            const bool quietBefore = ed->shownStateReport().isEmpty();
            q.setStateInformation (repaired.getData(), (int) repaired.getSize());
            ed->refreshStateReport();
            const auto shown = ed->shownStateReport();
            const auto clean = saveOf (p);
            q.setStateInformation (clean.getData(), (int) clean.getSize());
            ed->refreshStateReport();
            check (quietBefore && shown.isNotEmpty() && ed->shownStateReport().isEmpty(),
                   "Load report banner: hidden before, shows \"" + shown + "\" after a repaired load, hidden after a clean load");
        }

        {   // The editor size the user chose is saved with the session and comes back.
            VocalEngineProcessor p;
            p.prepareToPlay (sr, 512);
            {
                auto ed = editorOf (p);
                ed->setSize (1600, 900);
            }
            const auto blob = saveOf (p);
            VocalEngineProcessor q;
            q.prepareToPlay (sr, 512);
            const auto r = q.restoreState (blob.getData(), (int) blob.getSize());
            auto ed = editorOf (q);
            check (r.wasOk() && p.editorWidth.load() == 1600 && q.editorWidth.load() == 1600 && ed->getWidth() == 1600,
                   juce::String::formatted ("Editor size saved with the session: chose 1600, reopened at %d", ed->getWidth()));
        }

        {   // pluginval "Plugin state restoration": a switch left at an in-between raw value (still
            // "off") must read exactly its saved value after setStateInformation.
            VocalEngineProcessor p;
            p.prepareToPlay (sr, 512);
            const auto saved = saveOf (p);
            int wrong = 0, tried = 0;
            for (auto* param : p.getParameters())
                if (dynamic_cast<juce::AudioParameterBool*> (param) != nullptr)
                {
                    auto* b = static_cast<juce::AudioProcessorParameter*> (param);   // as a host sees it
                    const float original = b->getValue();
                    b->setValue (original < 0.5f ? 0.26f : 0.74f);
                    p.setStateInformation (saved.getData(), (int) saved.getSize());
                    ++tried;
                    if (std::abs (b->getValue() - original) > 1.0e-6f) ++wrong;
                }
            check (tried > 0 && wrong == 0, juce::String::formatted ("Switches left at in-between raw values return exactly on restore: %d of %d wrong", wrong, tried));
        }

        {   // Match a Reference reads MP3 on every platform (README claim).
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            check (formats.findFormatForFileExtension ("mp3") != nullptr, "Match a Reference: an MP3 decoder is registered on this platform");
        }

        {   // Hostile Assistant files (deep nesting) are refused without crashing.
            const auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ve_merge_" + juce::String (juce::Random::getSystemRandom().nextInt64()));
            tmp.createDirectory();
            const auto file = tmp.getChildFile ("qa.json");
            file.replaceWithText (juce::String::repeatedString ("[", 300000));
            assistant::CustomActions actions (file);
            const bool survived = actions.list().empty();
            tmp.deleteRecursively();
            check (survived, "Assistant: a 300k-deep Quick Actions file is refused without a stack overflow");
        }
    }

    std::printf ("== Integration: undo after the independent review\n");
    {
        const auto pinOf = [] (VocalEngineProcessor& p, EP ep) { return p.workingArch().overrides[(size_t) ep]; };
        auto knob = [] (VocalEngineProcessor& p) { return p.apvts.getParameter (knobIds[Impact]); };

        {   // A click that moves nothing records nothing (and so keeps Redo).
            VocalEngineProcessor p;
            auto* k = knob (p);
            k->beginChangeGesture(); k->endChangeGesture();
            const bool none = ! p.canUndo();
            k->beginChangeGesture(); k->setValueNotifyingHost (0.9f); k->endChangeGesture();
            const bool one = p.canUndo();
            p.undo();
            check (none && one && std::abs (k->getValue() - 0.9f) > 0.01f && ! p.canUndo(),
                   "Gesture undo: a click without a change records nothing; a real drag is one step and undoes");
        }

        {   // A gesture whose end never arrives does not stop other parameters recording.
            VocalEngineProcessor p;
            p.apvts.getParameter (knobIds[Space])->beginChangeGesture();   // never ended
            auto* k = knob (p);
            k->beginChangeGesture(); k->setValueNotifyingHost (0.85f); k->endChangeGesture();
            check (p.canUndo(), "Gesture undo: a gesture left open elsewhere does not block recording");
        }

        {   // Ten keyboard steps on a pinned value (each a short drag) are one undo step; unpinning is its own.
            VocalEngineProcessor p;
            p.setPinned ((int) EP::ReverbSend, 0.2f);
            for (int i = 1; i <= 10; ++i) { p.beginPinEdit ((int) EP::ReverbSend); p.setPinned ((int) EP::ReverbSend, 0.2f + 0.02f * (float) i); p.endPinEdit(); }
            const float stepped = pinOf (p, EP::ReverbSend);
            p.undo();
            const bool back = std::abs (pinOf (p, EP::ReverbSend) - 0.2f) < 1.0e-5f;
            p.redo();
            p.setPinned ((int) EP::ReverbSend, std::numeric_limits<float>::quiet_NaN());
            p.undo();
            const bool unpinOwnStep = std::abs (pinOf (p, EP::ReverbSend) - stepped) < 1.0e-5f;
            check (back && unpinOwnStep, "Pins: 10 keyboard steps undo in one step; an unpin right after is its own step");
        }

        {   // OneUndoStep: several controls (macro Reverse / Clear, Apply as B) revert with one Undo.
            VocalEngineProcessor p;
            const auto low = ve::rack::macroId (0, "low1"), high = ve::rack::macroId (0, "high1");
            p.set (low, 0.2f); p.set (high, 0.7f);
            while (p.canUndo()) p.undo();
            p.set (low, 0.2f); p.set (high, 0.7f);
            {
                const VocalEngineProcessor::OneUndoStep step (p);
                p.set (low, 0.7f); p.set (high, 0.2f);
                p.selectAB (1);
            }
            p.undo();
            check (std::abs (p.value (low) - 0.2f) < 1.0e-4f && std::abs (p.value (high) - 0.7f) < 1.0e-4f && p.selectedAB() == 0,
                   "OneUndoStep: reversing a macro range and switching A/B undo together in one step");
        }

        {   // Morph Target: the menu and the parameter agree both ways.
            VocalEngineProcessor p;
            auto ed = std::unique_ptr<VocalEngineEditor> (dynamic_cast<VocalEngineEditor*> (p.createEditor()));
            juce::ComboBox* box = nullptr;
            std::function<void (juce::Component*)> findBox = [&] (juce::Component* c)
            {
                if (auto* b = dynamic_cast<juce::ComboBox*> (c); b != nullptr && b->getTitle() == "Morph target") box = b;
                for (auto* child : c->getChildren()) findBox (child);
            };
            findBox (ed.get());
            bool menuToParam = box != nullptr, paramToMenu = box != nullptr;
            const int presets = (int) factoryPresets().size();
            for (int i = 0; box != nullptr && i < presets; ++i)
            {
                box->setSelectedId (i + 1, juce::sendNotificationSync);
                menuToParam = menuToParam && juce::roundToInt (p.value (pid::morphTarget)) == i;
                p.set (pid::morphTarget, (float) ((i + 3) % presets));
                ed->syncMorphTarget();
                paramToMenu = paramToMenu && box->getSelectedId() == (i + 3) % presets + 1;
            }
            check (menuToParam && paramToMenu, juce::String::formatted ("Morph Target: every one of %d presets maps menu <-> parameter exactly", presets));
        }

        {   // No deadlock: a host thread loading sessions while the user drags knobs (JUCE holds the
            // parameter's lock while it calls our gesture listener).
            auto p = std::make_shared<VocalEngineProcessor>();
            juce::MemoryBlock blob;
            p->getStateInformation (blob);
            auto done = std::make_shared<std::atomic<bool>> (false);
            std::thread host ([p, blob, done]
            {
                for (int i = 0; i < 300; ++i) p->setStateInformation (blob.getData(), (int) blob.getSize());
                done->store (true);
            });
            const auto start = std::chrono::steady_clock::now();
            int drags = 0;
            while (! done->load() && std::chrono::steady_clock::now() - start < std::chrono::seconds (90))
            {
                auto* k = p->apvts.getParameter (knobIds[Impact]);
                k->beginChangeGesture(); k->setValueNotifyingHost ((float) (drags % 10) / 10.0f); k->endChangeGesture();
                ++drags;
                p->flushPendingGestureUndo();
            }
            const bool finished = done->load();
            check (finished, juce::String::formatted ("No deadlock: 300 session loads on a host thread during %d knob drags", drags));
            if (! finished) { std::printf ("\nFAILED: deadlock, abandoning the remaining checks\n"); std::fflush (stdout); std::_Exit (1); }
            host.join();
        }

        {   // Mono hosts: mono -> mono runs the outR == nullptr path; mono -> stereo reads one input twice.
            const auto input = phrasesAt (4.0, 48000.0);
            const auto run = [&input] (int numIn, int numOut, bool randomBlocks)
            {
                VocalEngineProcessor p;
                juce::AudioProcessor::BusesLayout layout;
                layout.inputBuses.add (numIn == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
                layout.outputBuses.add (numOut == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
                const bool accepted = p.setBusesLayout (layout);
                p.loadPreset (1);
                p.prepareToPlay (48000.0, 512);
                juce::Random rng (7);
                juce::MidiBuffer midi;
                std::vector<float> outL;
                bool finite = true;
                for (size_t pos = 0; pos < input.size();)
                {
                    const int n = (int) std::min<size_t> (randomBlocks ? (size_t) rng.nextInt ({ 1, 512 }) : 512, input.size() - pos);
                    juce::AudioBuffer<float> b (std::max (numIn, numOut), n);
                    b.clear();
                    for (int ch = 0; ch < numIn; ++ch) std::copy (input.begin() + (long) pos, input.begin() + (long) pos + n, b.getWritePointer (ch));
                    p.processBlock (b, midi);
                    for (int i = 0; i < n; ++i)
                    {
                        float v = 0.0f;
                        for (int ch = 0; ch < numOut; ++ch) { finite = finite && std::isfinite (b.getSample (ch, i)); v += b.getSample (ch, i); }
                        outL.push_back (v / (float) numOut);
                    }
                    pos += (size_t) n;
                }
                double sum = 0.0; float peak = 0.0f;
                for (float v : outL) { sum += (double) v * v; peak = std::max (peak, std::abs (v)); }
                return std::make_tuple (accepted, finite, 10.0 * std::log10 (sum / (double) outL.size() + 1.0e-20), 20.0f * std::log10 (peak + 1.0e-20f), outL);
            };
            const auto [okS, finS, rmsS, peakS, stereo] = run (2, 2, false);
            const auto [okM, finM, rmsM, peakM, mono] = run (1, 1, false);
            const auto [okMS, finMS, rmsMS, peakMS, monoStereo] = run (1, 2, false);
            const auto [okR, finR, rmsR, peakR, monoRandom] = run (1, 1, true);
            float diff = 0.0f;
            for (size_t i = 0; i < mono.size(); ++i) diff = std::max (diff, std::abs (mono[i] - monoRandom[i]));
            check (okS && okM && okMS && finM && finMS && finR && std::abs (rmsM - rmsS) < 3.0 && std::abs (rmsMS - rmsS) < 3.0
                       && peakM <= -0.99f && peakMS <= -0.99f && diff == 0.0f,
                   juce::String::formatted ("Mono hosts: mono->mono rms %.1f dB, mono->stereo %.1f dB vs stereo %.1f dB; peaks %.2f / %.2f dBFS; mono at random blocks differs by %g",
                                            rmsM, rmsMS, rmsS, peakM, peakMS, (double) diff));
        }

        {   // A quality switch on the audio thread reaches the host's latency through the message thread.
            VocalEngineProcessor p;
            p.prepareToPlay (48000.0, 256);
            p.apvts.getParameter (pid::quality)->setValueNotifyingHost (p.apvts.getParameter (pid::quality)->convertTo0to1 ((float) QualityTracking));
            const int tracking = p.getLatencyForQuality (QualityTracking), mix = p.getLatencyForQuality (QualityMix);
            std::thread ([&p] { juce::AudioBuffer<float> b (2, 256); juce::MidiBuffer m; for (int i = 0; i < 40; ++i) { b.clear(); p.processBlock (b, m); } }).join();
            juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
            const int before = p.getLatencySamples();
            p.apvts.getParameter (pid::quality)->setValueNotifyingHost (p.apvts.getParameter (pid::quality)->convertTo0to1 ((float) QualityMix));
            std::thread ([&p] { juce::AudioBuffer<float> b (2, 256); juce::MidiBuffer m; for (int i = 0; i < 40; ++i) { b.clear(); p.processBlock (b, m); } }).join();
            juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
            check (before == tracking && p.getLatencySamples() == mix,
                   juce::String::formatted ("Latency change from the audio thread reaches the host via the message thread: %d -> %d samples (expect %d -> %d)",
                                            before, p.getLatencySamples(), tracking, mix));
        }

        {   // The FFT difference function agrees with YIN's direct sum (Layers and the Performance Map's pitch sense use it).
            juce::Random rng (11);
            int frames = 0, voicedMismatch = 0;
            double worstCents = 0.0;
            for (double rate : { 44100.0, 48000.0, 96000.0 })
            {
                sattari::dsp::PitchDetector direct, fast;
                fast.setFastDifference (true);
                direct.prepare (rate, 65.0f, 1050.0f, 0.045f);
                fast.prepare (rate, 65.0f, 1050.0f, 0.045f);
                std::vector<float> x ((size_t) direct.windowLength());
                for (int trial = 0; trial < 120; ++trial)
                {
                    const double f = 70.0 * std::pow (2.0, (trial % 60) / 12.0);
                    const float noise = (float) (trial % 7) * 0.08f, amp = trial % 5 == 0 ? 0.002f : 0.5f;
                    double ph = 0.0;
                    for (auto& v : x)
                    {
                        ph += juce::MathConstants<double>::twoPi * f / rate;
                        v = amp * (float) (std::sin (ph) + 0.5 * std::sin (2.0 * ph + 0.3) + 0.25 * std::sin (3.0 * ph)) + noise * amp * (rng.nextFloat() * 2.0f - 1.0f);
                    }
                    direct.pushBlock (x.data(), (int) x.size());
                    fast.pushBlock (x.data(), (int) x.size());
                    const auto a = direct.analyse (0.1f), b = fast.analyse (0.1f);
                    ++frames;
                    if (a.voiced != b.voiced) ++voicedMismatch;
                    else if (a.voiced) worstCents = std::max (worstCents, std::abs (1200.0 * std::log2 ((double) b.frequencyHz / (double) a.frequencyHz)));
                }
            }
            check (voicedMismatch == 0 && worstCents < 0.05,
                   juce::String::formatted ("Fast pitch analysis matches the direct YIN sum: %d frames at 44.1/48/96 kHz, %d voicing differences, worst %.4f cents",
                                            frames, voicedMismatch, worstCents));
        }

        {   // Gestures from a host's non-UI thread: each one its own step, in order; an XY pair is one.
            VocalEngineProcessor p;
            auto* a = p.apvts.getParameter (knobIds[Impact]);
            auto* b = p.apvts.getParameter (knobIds[Texture]);
            auto* c = p.apvts.getParameter (knobIds[Space]);
            const float a0 = a->getValue(), b0 = b->getValue(), c0 = c->getValue();
            std::thread ([&] {
                a->beginChangeGesture(); a->setValueNotifyingHost (0.9f); a->endChangeGesture();
                b->beginChangeGesture(); b->setValueNotifyingHost (0.8f); b->endChangeGesture();
                a->beginChangeGesture(); a->setValueNotifyingHost (0.2f); a->endChangeGesture();
                b->beginChangeGesture(); c->beginChangeGesture();       // an XY control: two at once
                b->setValueNotifyingHost (0.1f); c->setValueNotifyingHost (0.7f);
                b->endChangeGesture(); c->endChangeGesture();
            }).join();
            const auto near = [] (float x, float y) { return std::abs (x - y) < 1.0e-4f; };
            p.undo(); const bool xy = near (b->getValue(), 0.8f) && near (c->getValue(), c0) && near (a->getValue(), 0.2f);
            p.undo(); const bool third = near (a->getValue(), 0.9f) && near (b->getValue(), 0.8f);
            p.undo(); const bool second = near (b->getValue(), b0) && near (a->getValue(), 0.9f);
            p.undo(); const bool first = near (a->getValue(), a0);
            check (xy && third && second && first && ! p.canUndo(),
                   "Host-thread gestures: 3 in a row are 3 undo steps in order; an XY pair (two begins, two ends) is 1");

            // The session saved at 0.3; the knob moved to 0.6 without a gesture, then a host-thread
            // gesture took it to 0.95 and the host loaded the session before any flush. Replaying
            // the gesture would make Undo put 0.6 onto the loaded session.
            VocalEngineProcessor q;
            auto* k = q.apvts.getParameter (knobIds[Impact]);
            k->setValueNotifyingHost (0.3f);
            juce::MemoryBlock saved; q.getStateInformation (saved);
            k->setValueNotifyingHost (0.6f);
            std::thread ([&] {
                k->beginChangeGesture(); k->setValueNotifyingHost (0.95f); k->endChangeGesture();
                q.setStateInformation (saved.getData(), (int) saved.getSize());
            }).join();
            const bool loaded = near (k->getValue(), 0.3f);
            bool replayed = false;
            for (int i = 0; i < 10 && q.canUndo(); ++i) { q.undo(); replayed = replayed || near (k->getValue(), 0.6f); }
            check (loaded && ! replayed, "A gesture queued before a host state load is not replayed onto the loaded session");
        }

        {   // Every built-in Quick Action moves the sound the way its description says, from Clean Rap.
            struct Want { std::vector<std::pair<EP, int>> all, any; };   // all must move that way; at least one of any must
            const auto up = [] (EP e) { return std::make_pair (e, 1); };
            const auto down = [] (EP e) { return std::make_pair (e, -1); };
            const std::vector<Want> wants {
                { {}, { up (EP::CompRatio), down (EP::CompThreshDb) } },                                   // More Aggressive (and grit, below)
                { {}, { down (EP::CompRatio), up (EP::CompThreshDb) } },                                   // Smoother (and softer highs, below)
                { { up (EP::PresenceDb), up (EP::AirDb) }, {} },                                           // Brighter
                { {}, { down (EP::AirDb), down (EP::PresenceDb) } },                                       // Warmer: darker top (and warmth, below)
                { { up (EP::PresenceDb), down (EP::MudDb) }, {} },                                         // Clearer
                { {}, { up (EP::WideMix), up (EP::DoubleWidth), up (EP::DoubleMix) } },                    // Wider: stereo layers (and room, below)
                { { up (EP::DoubleMix) }, {} },                                                            // Add Doubles
                { { up (EP::HarmonyMix) }, {} },                                                           // Add Harmonies
                { { up (EP::ChoirMix) }, {} },                                                             // Add Choir
                { { up (EP::ReverbSend) }, {} },                                                           // More Space
                { { down (EP::ReverbSend) }, {} },                                                         // Drier
                { {}, { up (EP::ThrowAmount), up (EP::DelaySend) } },                                      // Delay Throws
                { {}, { up (EP::AtmosSend), up (EP::ReverbSize) } },                                       // Atmosphere
                { { up (EP::MotionMix) }, {} },                                                            // Chorus
                { { up (EP::MotionMix) }, {} },                                                            // Phaser
                { { up (EP::MotionMix) }, {} },                                                            // Auto-Wah
                { { up (EP::Deess) }, { down (EP::PresenceDb), down (EP::AirDb) } },                       // Less Harsh
                { { up (EP::PresenceDb) }, { up (EP::CompRatio), down (EP::CompThreshDb), up (EP::ParallelMix) } },   // Radio Ready
                { { up (EP::LoFi) }, {} },                                                                 // Lo-Fi
            };
            // Second conditions from the descriptions ("and a little grit", "softer highs", ...).
            const std::vector<std::vector<std::pair<EP, int>>> alsoAny {
                { up (EP::Drive), up (EP::SatMix), up (EP::LoFi) }, { down (EP::PresenceDb), down (EP::AirDb), up (EP::Deess) }, {},
                { up (EP::Warmth), up (EP::BodyDb), up (EP::SatMix) }, {}, { up (EP::ReverbWidth), up (EP::ReverbSize) },
                {}, {}, {}, {}, { down (EP::DelaySend), down (EP::ThrowAmount) }, {}, {}, {}, {}, {}, {}, {}, {} };
            const int n = (int) assistant::builtInActions().size();
            juce::StringArray wrong;
            for (int i = 0; i < n && i < (int) wants.size(); ++i)
            {
                VocalEngineProcessor p;
                p.loadPreset (presetIndex ("Clean Rap"));
                render512 (p, tone (0.3, 220.0, 0.3f));
                const auto before = assistant::contextFrom (p);
                p.applyPlan (assistant::quickAction (i, before).plan);
                render512 (p, tone (0.3, 220.0, 0.3f));
                const auto after = assistant::contextFrom (p);
                const auto moved = [&] (const std::pair<EP, int>& w)
                {
                    const float d = at (after.settings, w.first) - at (before.settings, w.first);
                    const float tol = 1.0e-3f * std::max (1.0f, epInfo (w.first).max - epInfo (w.first).min);
                    return w.second > 0 ? d > tol : d < -tol;
                };
                const auto anyOf = [&] (const std::vector<std::pair<EP, int>>& list) { return list.empty() || std::any_of (list.begin(), list.end(), moved); };
                const bool ok = std::all_of (wants[(size_t) i].all.begin(), wants[(size_t) i].all.end(), moved)
                             && anyOf (wants[(size_t) i].any) && anyOf (alsoAny[(size_t) i]);
                if (! ok)
                {
                    juce::String what;
                    for (int e = 0; e < numEP; ++e)
                    {
                        const float d = before.settings[(size_t) e] - after.settings[(size_t) e];
                        if (std::abs (d) > 1.0e-4f) what << epInfo ((EP) e).id << (d < 0 ? "+ " : "- ");
                    }
                    wrong.add (juce::String (assistant::builtInActions()[(size_t) i].name) + " [" + what.trim() + "]");
                }
            }
            // Reset Details: a moved detail goes back to the centre.
            VocalEngineProcessor r;
            r.loadPreset (presetIndex ("Clean Rap"));
            setParam (r, detailId (Presence, 0).toRawUTF8(), 0.9f);
            r.applyPlan (assistant::quickAction (19, assistant::contextFrom (r)).plan);
            const bool reset = std::abs (r.value (detailId (Presence, 0)) - 0.5f) < 1.0e-4f;
            check (wrong.isEmpty() && reset && n == 20,
                   juce::String::formatted ("Quick Actions move the sound the way they say: %d of %d", n - wrong.size() - (reset ? 0 : 1), n)
                       + (wrong.isEmpty() ? juce::String() : "; wrong: " + wrong.joinIntoString ("; ")));
        }

        {   // Layers -> Face (about 4200 samples of latency) -> Space: the returns are not early.
            const auto onset = [&] (bool spaceOn)
            {
                VocalEngineProcessor p;
                p.loadPreset (presetIndex ("Atmospheric"));
                setParam (p, pid::quality, (float) QualityTracking);
                p.selectModule (6, ve::rack::space);
                p.selectModule (5, ve::rack::face);
                p.prepareToPlay (48000.0, 256);
                p.setSlotBypass (6, ! spaceOn);
                juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
                for (int i = 0; i < 40; ++i) { block.clear(); p.processBlock (block, midi); }   // settle
                const auto burst = tone (0.05, 220.0, 0.5f);
                int first = -1;
                for (int b = 0; b < 200 && first < 0; ++b)
                {
                    block.clear();
                    for (int i = 0; i < 256; ++i)
                    {
                        const size_t k = (size_t) (b * 256 + i);
                        if (k < burst.size()) { block.setSample (0, i, burst[k]); block.setSample (1, i, burst[k]); }
                    }
                    p.processBlock (block, midi);
                    for (int i = 0; i < 256 && first < 0; ++i)
                        if (std::abs (block.getSample (0, i)) > 1.0e-4f || std::abs (block.getSample (1, i)) > 1.0e-4f) first = b * 256 + i;
                }
                return std::make_pair (first, p.getLatencySamples());
            };
            const auto [dry, latency] = onset (false);
            const auto [wet, latencyWet] = onset (true);
            check (dry >= 0 && wet >= dry - 64 && latency == latencyWet && latency > 4000,
                   juce::String::formatted ("Layers -> Face -> Space: the returns start at sample %d, the dry signal at %d (latency %d): sends follow the slot latencies",
                                            wet, dry, latency));
        }
    }
