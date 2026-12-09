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
    }
