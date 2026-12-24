// Regression checks for the ui fixes from REVIEW-v0.3.md. Included inside main().
std::printf ("== Editor fixes (REVIEW-v0.3 B2, U1-U8, minor UI)\n");
{
    auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
    std::function<void (juce::Component*, const std::function<void (juce::Component*)>&)> walk;
    walk = [&walk] (juce::Component* c, const std::function<void (juce::Component*)>& fn)
    {
        fn (c);
        for (auto* child : c->getChildren()) walk (child, fn);
    };
    auto find = [&walk] (juce::Component* root, const std::function<bool (juce::Component*)>& match) -> juce::Component*
    {
        juce::Component* found = nullptr;
        walk (root, [&] (juce::Component* c) { if (found == nullptr && match (c)) found = c; });
        return found;
    };
    auto button = [&find] (juce::Component* root, const juce::String& text)
    {
        return dynamic_cast<juce::Button*> (find (root, [&text] (juce::Component* c)
        {
            auto* b = dynamic_cast<juce::Button*> (c);
            return b != nullptr && b->getButtonText() == text;
        }));
    };
    auto makeEditor = [] (VocalEngineProcessor& proc)
    {
        return std::unique_ptr<VocalEngineEditor> (dynamic_cast<VocalEngineEditor*> (proc.createEditor()));
    };
    auto assistantOf = [&find] (juce::Component* root)
    {
        return dynamic_cast<ve::ui::AssistantPanel*> (find (root, [] (juce::Component* c) { return dynamic_cast<ve::ui::AssistantPanel*> (c) != nullptr; }));
    };
    auto calloutsOnDesktop = []
    {
        int n = 0;
        for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i)
            n += dynamic_cast<juce::CallOutBox*> (juce::Desktop::getInstance().getComponent (i)) != nullptr ? 1 : 0;
        return n;
    };
    auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ve-ui-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
    tmp.createDirectory();
    // A phrased harmonic tone, written as a WAV at any rate.
    auto writeWav = [] (const juce::File& f, double rate, double seconds, int channels)
    {
        f.deleteFile();
        std::unique_ptr<juce::OutputStream> stream (f.createOutputStream().release());
        auto writer = juce::WavAudioFormat().createWriterFor (stream, juce::AudioFormatWriterOptions().withSampleRate (rate)
                                                                          .withNumChannels (channels).withBitsPerSample (16));
        if (writer == nullptr) return false;
        const int block = 8192;
        juce::AudioBuffer<float> buf (channels, block);
        double phase = 0.0;
        const auto total = (juce::int64) (rate * seconds);
        for (juce::int64 pos = 0; pos < total; pos += block)
        {
            const int n = (int) std::min<juce::int64> (block, total - pos);
            for (int i = 0; i < n; ++i)
            {
                const double t = (double) (pos + i) / rate;
                const double local = std::fmod (t, 0.5);
                phase += 220.0 / rate;
                phase -= std::floor (phase);
                float s = 0.0f;
                for (int h = 1; h <= 8; ++h) s += (float) std::sin (juce::MathConstants<double>::twoPi * phase * h) / (float) h;
                s *= local < 0.4 ? 0.25f : 0.0f;
                for (int c = 0; c < channels; ++c) buf.setSample (c, i, c == 0 ? s : s * 0.8f);
            }
            writer->writeFromAudioSampleBuffer (buf, 0, n);
        }
        return true;
    };

   #if JUCE_LINUX
    // Test harness only. In a plugin process, JUCE leaves Xlib's default X error handler in place,
    // and that handler exits the program. Under a bare Xvfb with no window manager, the _NET_WM_*
    // atoms do not exist, so the first real desktop window (the Save dialog or the Edit pop-up)
    // makes JUCE query the atom 0x0. Install the same do-nothing handler that JUCE installs for
    // standalone apps. This has no effect on plugin code.
    static juce::DynamicLibrary x11;
    if (x11.open ("libX11.so.6"))
        if (auto* setHandler = (void* (*) (int (*) (void*, void*))) x11.getFunction ("XSetErrorHandler"))
            setHandler ([] (void*, void*) { return 0; });
   #endif

    // ---- B2: closing the editor while "Save preset" is open ----
    {
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        auto* save = button (ed.get(), "Save");
        if (save != nullptr && save->onClick) save->onClick();
        const bool open = dynamic_cast<juce::AlertWindow*> (juce::Component::getCurrentlyModalComponent()) != nullptr;
        ed.reset();
        pump (200);   // JUCE delivers the dialog's modal callback (result 0) now
        check (open && juce::Component::getCurrentlyModalComponent() == nullptr,
               "B2: closing the editor with the Save preset dialog open closes it; the late modal callback is harmless");
    }

    // ---- U2: the rack's Edit pop-up does not outlive the editor ----
    {
        VocalEngineProcessor p;
        p.selectModule (6, ve::rack::deess);
        auto ed = makeEditor (p);
        // A TabbedComponent keeps only the current page in the hierarchy: show Studio > Rack.
        if (auto* tabs = dynamic_cast<juce::TabbedComponent*> (find (ed.get(), [] (juce::Component* c) { return dynamic_cast<juce::TabbedComponent*> (c) != nullptr; })))
            for (int i = 0; i < tabs->getNumTabs(); ++i)
                if (tabs->getTabNames()[i] == "Rack") tabs->setCurrentTabIndex (i);
        juce::Button* edit = nullptr;
        walk (ed.get(), [&] (juce::Component* c)
        {
            if (auto* strip = dynamic_cast<ve::ui::SlotStrip*> (c))
            {
                strip->refresh (0);
                if (auto* b = button (strip, "Edit"); b != nullptr && b->isEnabled()) edit = b;
            }
        });
        if (edit != nullptr && edit->onClick) edit->onClick();
        const int opened = calloutsOnDesktop();
        ed.reset();
        const int after = calloutsOnDesktop();
        pump (100);
        check (edit != nullptr && opened == 1 && after == 0 && calloutsOnDesktop() == 0,
               juce::String::formatted ("U2: the rack Edit pop-up closes with the editor (Edit %s, %d open, %d left after closing)",
                                                 edit != nullptr ? "found" : "missing", opened, after));
    }

    // ---- U1: reference analysis is owned, cancellable and joined ----
    {
        const auto longFile = tmp.getChildFile ("long.wav");
        writeWav (longFile, 48000.0, 90.0, 2);
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        auto* panel = assistantOf (ed.get());
        if (panel != nullptr) panel->analyseReference (longFile);
        for (int i = 0; i < 200 && assistant::analysesRunning() == 0; ++i) juce::Thread::sleep (2);
        const bool started = assistant::analysesRunning() > 0;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        ed.reset();
        const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
        const int stillRunning = assistant::analysesRunning();
        pump (100);
        check (started && ms < 1000.0 && stillRunning == 0,
               juce::String::formatted ("U1: closing the editor mid-analysis (90 s WAV) joins the worker in %.0f ms; %d analyses left running", ms, stillRunning));

        std::atomic<bool> flag { false };
        assistant::AudioFeatures f;
        juce::Result r = juce::Result::ok();
        std::thread worker ([&] { r = assistant::analyseFile (longFile, f, &flag); });
        juce::Thread::sleep (30);
        const auto c0 = juce::Time::getMillisecondCounterHiRes();
        flag.store (true);
        worker.join();
        const double cancelMs = juce::Time::getMillisecondCounterHiRes() - c0;
        check (r.failed() && cancelMs < 300.0, juce::String::formatted ("U1: analyseFile stops %.0f ms after it is cancelled", cancelMs));

        // Chunked, decimated reading measures the same thing at 48 kHz and 192 kHz.
        const auto at48 = tmp.getChildFile ("ref48.wav"), at192 = tmp.getChildFile ("ref192.wav");
        writeWav (at48, 48000.0, 6.0, 2);
        writeWav (at192, 192000.0, 6.0, 2);
        assistant::AudioFeatures a, b;
        const bool ok = assistant::analyseFile (at48, a).wasOk() && assistant::analyseFile (at192, b).wasOk();
        check (ok && std::abs (a.lufs - b.lufs) < 1.0f && a.medianHz > 0 && std::abs (b.medianHz / a.medianHz - 1.0f) < 0.03f
                  && std::abs (a.width - b.width) < 0.02f,
               juce::String::formatted ("U1: a 192 kHz reference reads like the 48 kHz one (%.1f vs %.1f dB, %.0f vs %.0f Hz, width %.2f vs %.2f)",
                                        a.lufs, b.lufs, a.medianHz, b.medianHz, a.width, b.width));
    }

    // ---- Repeated open/close ----
    {
        VocalEngineProcessor p;
        render512 (p, tone (0.2, 220.0, 0.3f));
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 50; ++i)
        {
            auto ed = makeEditor (p);
            if (i % 10 == 0) pump (5);
        }
        pump (20);
        check (true, juce::String::formatted ("Editor opened and closed 50 times (%.0f ms)", juce::Time::getMillisecondCounterHiRes() - t0));
    }

    // ---- U5: accessibility ----
    {
        VocalEngineProcessor p;
        p.selectModule (6, ve::rack::deess);
        auto ed = makeEditor (p);
        if (auto* panel = assistantOf (ed.get())) panel->present (assistant::quickAction (0, assistant::contextFrom (p)));
        int interactive = 0;
        juce::StringArray untitled, unfocusable;
        const std::function<void (juce::Component*)> inspect = [&] (juce::Component* c)
        {
            const bool isInteractive = dynamic_cast<juce::Button*> (c) != nullptr || dynamic_cast<juce::Slider*> (c) != nullptr
                                    || dynamic_cast<juce::ComboBox*> (c) != nullptr || dynamic_cast<juce::TextEditor*> (c) != nullptr
                                    || dynamic_cast<ve::ui::MapPad*> (c) != nullptr || dynamic_cast<ve::ui::Meter*> (c) != nullptr;
            if (! isInteractive || ! c->isAccessible()) return;
            ++interactive;
            if (c->getTitle().trim().isEmpty())
                untitled.add (juce::String (typeid (*c).name()) + (dynamic_cast<juce::Button*> (c) ? " '" + dynamic_cast<juce::Button*> (c)->getButtonText() + "'" : juce::String()));
            // JUCE reports a disabled component as not wanting focus (an unpinned Studio value, say);
            // its Pin toggle is what the keyboard reaches. Every enabled slider must take focus.
            if (auto* s = dynamic_cast<juce::Slider*> (c); s != nullptr && s->isEnabled() && ! s->getWantsKeyboardFocus()) unfocusable.add (s->getTitle());
        };
        walk (ed.get(), inspect);
        // A TabbedComponent keeps only the current page in the hierarchy: visit the other Studio pages too.
        if (auto* tabs = dynamic_cast<juce::TabbedComponent*> (find (ed.get(), [] (juce::Component* c) { return dynamic_cast<juce::TabbedComponent*> (c) != nullptr; })))
        {
            for (int i = 1; i < tabs->getNumTabs(); ++i)
            {
                tabs->setCurrentTabIndex (i);
                if (auto* page = tabs->getCurrentContentComponent()) walk (page, inspect);
            }
            tabs->setCurrentTabIndex (0);
        }
        check (interactive > 150 && untitled.isEmpty(),
               juce::String::formatted ("U5: %d interactive components, %d without a title", interactive, untitled.size())
                   + (untitled.isEmpty() ? juce::String() : ": " + untitled.joinIntoString (", ").substring (0, 300)));
        check (unfocusable.isEmpty(), juce::String::formatted ("U5: every slider takes keyboard focus (%d do not)", unfocusable.size())
                                           + (unfocusable.isEmpty() ? juce::String() : ": " + unfocusable.joinIntoString (", ").substring (0, 300)));

        // The Performance Map and the meters announce a role and a value.
        int announced = 0;
        walk (ed.get(), [&] (juce::Component* c)
        {
            if (dynamic_cast<ve::ui::MapPad*> (c) == nullptr && dynamic_cast<ve::ui::Meter*> (c) == nullptr) return;
            const auto handler = c->createAccessibilityHandler();
            if (handler != nullptr && handler->getRole() != juce::AccessibilityRole::unspecified && handler->getValueInterface() != nullptr
                && handler->getValueInterface()->getCurrentValueAsString().isNotEmpty())
                ++announced;
        });
        check (announced >= 3, juce::String::formatted ("U5: Performance Map and level meters have a role and a value for screen readers (%d)", announced));

        // Arrow keys step a knob as one complete host gesture.
        struct GestureCounter : juce::AudioProcessorParameter::Listener
        {
            int begins = 0, ends = 0, values = 0;
            void parameterValueChanged (int, float) override { ++values; }
            void parameterGestureChanged (int, bool starting) override { (starting ? begins : ends)++; }
        } counter;
        auto* impact = p.apvts.getParameter (knobIds[Impact]);
        impact->addListener (&counter);
        auto* knob = dynamic_cast<juce::Slider*> (find (ed.get(), [] (juce::Component* c) { return dynamic_cast<juce::Slider*> (c) != nullptr && c->getTitle() == "Impact"; }));
        const float before = p.value (knobIds[Impact]);
        if (knob != nullptr) knob->keyPressed (juce::KeyPress (juce::KeyPress::upKey));
        impact->removeListener (&counter);
        check (knob != nullptr && p.value (knobIds[Impact]) > before && counter.begins == 1 && counter.ends == 1 && counter.values >= 1,
               juce::String::formatted ("U5: an arrow key on the Impact knob is one host gesture (%d begin, %d end, %d values)", counter.begins, counter.ends, counter.values));

        ve::ui::Look look;
        juce::Slider s;
        s.setLookAndFeel (&look);
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        s.setBounds (0, 0, 200, 24);

        // U7: a disabled slider looks disabled.
        juce::Image enabledImage (juce::Image::ARGB, 200, 24, true), disabledImage (juce::Image::ARGB, 200, 24, true);
        { juce::Graphics g (enabledImage); look.drawLinearSlider (g, 0, 0, 200, 24, 100.0f, 0, 0, juce::Slider::LinearHorizontal, s); }
        s.setEnabled (false);
        { juce::Graphics g (disabledImage); look.drawLinearSlider (g, 0, 0, 200, 24, 100.0f, 0, 0, juce::Slider::LinearHorizontal, s); }
        int dimmed = 0;
        for (int y = 0; y < 24; ++y) for (int x = 0; x < 200; ++x) dimmed += enabledImage.getPixelAt (x, y) != disabledImage.getPixelAt (x, y) ? 1 : 0;
        s.setLookAndFeel (nullptr);
        check (dimmed > 100, juce::String::formatted ("U7: a disabled slider is drawn differently from an enabled one (%d pixels differ)", dimmed));
    }

    // ---- U5 + minor: overlays are opaque and the main screen behind them leaves focus ----
    {
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        juce::StringArray behind;
        bool opaque = true;
        for (const juce::String name : { "Mixer", "Studio" })
        {
            auto* b = button (ed.get(), name);
            if (b == nullptr) { behind.add ("no " + name + " button"); continue; }
            b->setToggleState (true, juce::dontSendNotification);
            if (b->onClick) b->onClick();
            juce::Component* overlay = nullptr;
            for (auto* c : ed->getChildren())
                if (dynamic_cast<ve::ui::MixerPanel*> (c) != nullptr || dynamic_cast<ve::ui::StudioPanel*> (c) != nullptr)
                    if (c->isVisible()) overlay = c;
            if (overlay == nullptr) { behind.add ("no " + name + " overlay"); continue; }
            opaque = opaque && overlay->isOpaque();
            for (auto* c : ed->getChildren())
            {
                if (c == overlay || ! c->isVisible() || ! c->getBounds().intersects (overlay->getBounds())) continue;
                walk (c, [&] (juce::Component* x)
                {
                    bool shown = true;
                    for (auto* a = x; a != nullptr && a != ed.get(); a = a->getParentComponent()) shown = shown && a->isVisible();
                    if (shown && x->getWantsKeyboardFocus()) behind.add (name + ": " + x->getTitle());
                });
            }
            b->setToggleState (false, juce::dontSendNotification);
            if (b->onClick) b->onClick();
        }
        check (opaque && behind.isEmpty(), "U5: Mixer and Studio overlays are opaque and nothing behind them takes keyboard focus"
                                               + (behind.isEmpty() ? juce::String() : " (" + behind.joinIntoString (", ").substring (0, 200) + ")"));
    }

    // ---- U6: resizable at a fixed aspect ratio; everything stays inside ----
    {
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        juce::StringArray problems;
        auto inspect = [&] (const juce::String& state)
        {
            const auto bounds = ed->getLocalBounds().expanded (1);
            std::vector<juce::Component*> header;
            for (auto* c : ed->getChildren())
            {
                if (! c->isVisible() || dynamic_cast<juce::TooltipWindow*> (c) != nullptr) continue;
                if (! bounds.contains (c->getBoundsInParent()))
                    problems.add (state + ": " + c->getTitle() + c->getName() + " outside the window " + c->getBoundsInParent().toString());
                if (c->getBounds().getBottom() <= 60) header.push_back (c);
                for (auto* g : c->getChildren())
                    if (g->isVisible() && dynamic_cast<juce::Viewport*> (c) == nullptr && ! c->getLocalBounds().expanded (1).contains (g->getBounds()))
                        problems.add (state + ": " + g->getTitle() + " outside " + c->getTitle());
            }
            for (size_t i = 0; i < header.size(); ++i)
                for (size_t j = i + 1; j < header.size(); ++j)
                    if (header[i]->getBounds().intersects (header[j]->getBounds()))
                        problems.add (state + ": header " + header[i]->getTitle() + header[i]->getName() + " overlaps " + header[j]->getTitle() + header[j]->getName());
        };
        const bool resizable = ed->isResizable() && ed->getConstrainer() != nullptr
                            && std::abs (ed->getConstrainer()->getFixedAspectRatio() - (double) VocalEngineEditor::baseWidth / VocalEngineEditor::baseHeight) < 1e-6;
        const int minH = VocalEngineEditor::minWidth * VocalEngineEditor::baseHeight / VocalEngineEditor::baseWidth;
        const int maxH = VocalEngineEditor::maxWidth * VocalEngineEditor::baseHeight / VocalEngineEditor::baseWidth;
        for (auto [w, h] : { std::pair<int, int> { VocalEngineEditor::minWidth, minH }, { VocalEngineEditor::maxWidth, maxH }, { 1280, 720 } })
        {
            ed->setSize (w, h);
            const auto size = juce::String (w) + "x" + juce::String (h);
            inspect (size);
            if (auto* b = button (ed.get(), "Assistant")) { b->setToggleState (true, juce::dontSendNotification); b->onClick(); inspect (size + " +Assistant"); }
            if (auto* b = button (ed.get(), "Studio"))    { b->setToggleState (true, juce::dontSendNotification); b->onClick(); inspect (size + " +Studio"); b->setToggleState (false, juce::dontSendNotification); b->onClick(); }
            if (auto* b = button (ed.get(), "Assistant")) { b->setToggleState (false, juce::dontSendNotification); b->onClick(); }
        }
        // The smallest size fits a 1366x768 laptop with the host's window chrome.
        check (resizable && VocalEngineEditor::minWidth <= 1000 && minH <= 600 && problems.isEmpty(),
               juce::String::formatted ("U6: resizable %dx%d to %dx%d at a fixed aspect ratio; ", VocalEngineEditor::minWidth, minH, VocalEngineEditor::maxWidth, maxH)
                   + (problems.isEmpty() ? juce::String ("every control stays inside and the header never overlaps") : problems.joinIntoString ("; ").substring (0, 400)));

        ed->setSize (1600, 900);
        ed.reset();
        ed = makeEditor (p);
        check (ed->getWidth() == 1600 && ed->getHeight() == 900, "U6: reopening the editor keeps the size the user chose (" + ed->getBounds().toString() + ")");
    }

    // ---- U3, U4: Assistant status is always visible; Apply as B asks before overwriting ----
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Clean Rap"));
        render512 (p, tone (0.3, 220.0, 0.3f));
        auto ed = makeEditor (p);
        auto* panel = assistantOf (ed.get());
        bool statusFixed = false;
        if (panel != nullptr)
        {
            panel->setBounds (0, 0, 360, 600);
            panel->present (assistant::quickAction (5, assistant::contextFrom (p)));
            auto* label = dynamic_cast<juce::Label*> (find (panel, [panel] (juce::Component* c)
            {
                auto* l = dynamic_cast<juce::Label*> (c);
                return l != nullptr && l->getText() == panel->statusText();
            }));
            statusFixed = label != nullptr && label->getParentComponent() == panel && panel->getLocalBounds().contains (label->getBounds())
                       && label->getY() < 100 && panel->statusText().contains ("proposed");
        }
        check (statusFixed, "U4: the Assistant status line sits at the top of the panel, outside the scrolling area: \"" + (panel ? panel->statusText() : juce::String()) + "\"");

        // B holds a different version; Match is off.
        setParam (p, pid::abMatch, 0.0f);
        p.selectAB (1);
        setParam (p, knobIds[Space], 0.9f);
        p.selectAB (0);
        setParam (p, knobIds[Space], 0.2f);
        const float impactA = p.value (knobIds[Impact]);
        const Plan plan { { Edit::Param, knobIds[Impact], 0.95f, "Impact 95%" } };
        if (panel != nullptr) panel->applyPlan (plan, true);
        auto* dialog = dynamic_cast<juce::AlertWindow*> (juce::Component::getCurrentlyModalComponent());
        const bool askedFirst = dialog != nullptr && std::abs (assistant::valueIn (p.comparisonSnapshot (1), knobIds[Space]) - 0.9f) < 1e-4f
                             && p.selectedAB() == 0;
        if (dialog != nullptr) dialog->exitModalState (1);
        for (int i = 0; i < 40 && p.selectedAB() != 1; ++i) pump (50);   // macOS delivers the answer after more than 100 ms
        const bool applied = p.selectedAB() == 1 && std::abs (p.value (knobIds[Impact]) - 0.95f) < 0.01f
                          && std::abs (assistant::valueIn (p.comparisonSnapshot (0), knobIds[Impact]) - impactA) < 1e-4f
                          && std::abs (p.value (knobIds[Space]) - 0.2f) < 1e-3f;
        check (askedFirst && applied && p.value (pid::abMatch) < 0.5f,
               "U3: Apply as B asks before replacing a different B, keeps the current sound on A, and leaves Match as it was");
        check (panel != nullptr && panel->statusText().contains ("Match"), "U3: the status says how to compare: \"" + (panel ? panel->statusText() : juce::String()) + "\"");

        // Cancelling changes nothing.
        p.selectAB (0);
        if (panel != nullptr) panel->applyPlan ({ { Edit::Param, knobIds[Texture], 0.05f, "Texture 5%" } }, true);
        if (auto* d = dynamic_cast<juce::AlertWindow*> (juce::Component::getCurrentlyModalComponent())) d->exitModalState (0);
        pump (500);   // long enough for a wrongly applied change to arrive
        check (p.selectedAB() == 0 && std::abs (p.value (knobIds[Texture]) - 0.05f) > 0.01f, "U3: cancelling Apply as B changes nothing");
    }

    // ---- U8: picking the loaded preset again reloads it ----
    {
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        ed->choosePreset (presetIndex ("Clean Rap") + 1);
        const float preset = p.value (knobIds[Impact]);
        setParam (p, knobIds[Impact], preset > 0.5f ? 0.05f : 0.95f);
        ed->choosePreset (presetIndex ("Clean Rap") + 1);
        check (std::abs (p.value (knobIds[Impact]) - preset) < 1e-4f, "U8: choosing the loaded preset again reloads it, dropping the tweak");
    }

    // ---- U7 + minor: Studio > Processors ----
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Melodic Trap"));
        render512 (p, tone (0.5, 220.0, 0.4f));
        auto ed = makeEditor (p);
        int sliders = 0, wheel = 0;
        juce::StringArray rawReadouts;
        walk (ed.get(), [&] (juce::Component* c)
        {
            if (dynamic_cast<ve::ui::ProcessorsPage*> (c) == nullptr) return;
            walk (c, [&] (juce::Component* x)
            {
                if (auto* s = dynamic_cast<juce::Slider*> (x)) { ++sliders; wheel += s->isScrollWheelEnabled() ? 1 : 0; }
                if (auto* l = dynamic_cast<juce::Label*> (x); l != nullptr && l->getText().startsWith ("now "))
                {
                    const auto number = l->getText().fromFirstOccurrenceOf ("now ", false, false).initialSectionContainingOnly ("+-0123456789.");   // "3.81:1" -> "3.81"
                    if (number.fromFirstOccurrenceOf (".", false, false).length() > 2) rawReadouts.add (l->getText());
                }
            });
        });
        check (sliders > 40 && wheel == 0, juce::String::formatted ("U7: the mouse wheel scrolls Studio > Processors and never moves a pinned value (%d of %d sliders take the wheel)", wheel, sliders));
        check (rawReadouts.isEmpty(), "Studio \"now\" readouts are rounded with units" + (rawReadouts.isEmpty() ? juce::String() : ": " + rawReadouts.joinIntoString (", ")));
    }

    // ---- Learn My Voice: errors and Cancel ----
    {
        VocalEngineProcessor unprepared;
        auto ed = makeEditor (unprepared);
        auto* panel = assistantOf (ed.get());
        if (auto* b = panel != nullptr ? button (panel, "Learn my voice (10 s)") : nullptr) b->onClick();
        check (panel != nullptr && panel->statusText().contains ("not running"),
               "Learn my voice says so when the plugin is not processing audio: \"" + (panel ? panel->statusText() : juce::String()) + "\"");
    }
    {
        VocalEngineProcessor p;
        render512 (p, tone (0.2, 220.0, 0.3f));
        auto ed = makeEditor (p);
        auto* panel = assistantOf (ed.get());
        juce::String listening, cancelled, timedOut;
        if (auto* b = panel != nullptr ? button (panel, "Learn my voice (10 s)") : nullptr)
        {
            b->onClick();
            listening = panel->statusText();
            b->onClick();   // now "Cancel"
            cancelled = panel->statusText();
            b->onClick();
            pump (4600);    // no audio arrives
            timedOut = panel->statusText();
        }
        check (listening.contains ("Listening") && cancelled.contains ("Stopped") && timedOut.contains ("No audio"),
               "Learn my voice can be cancelled and reports when no audio arrives (\"" + timedOut + "\")");
    }

    // ---- State-load report banner (placeholder for the processor getter) ----
    {
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        const bool hiddenByDefault = ed->shownStateReport().isEmpty();
        ed->stateReport = [] { return juce::String ("This session was saved by a newer version; 2 settings were reset."); };
        ed->refreshStateReport();
        const auto shown = ed->shownStateReport();
        if (auto* dismiss = button (ed.get(), "Dismiss")) dismiss->onClick();
        ed->refreshStateReport();
        check (hiddenByDefault && shown.contains ("newer version") && ed->shownStateReport().isEmpty(),
               "State-load report: a non-modal banner shows the report and can be dismissed");
    }
    {
        // Simple / Detailed: Sound Shaping is hidden until asked for, says how many of its
        // sliders are changed, and the choice is saved with the session. The panel shows the
        // shaping of the selected knob; selecting each knob in turn reaches all six strips.
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, detailId (Texture, 1).toRawUTF8(), 0.8f);
        setParam (p, detailId (Space, 0).toRawUTF8(), 0.2f);
        auto ed = makeEditor (p);
        pump (20);
        int visibleStrips = 0, strips = 0;
        ve::ui::DetailStrip* visible = nullptr;
        auto countStrips = [&] (juce::Component* root)
        {
            visibleStrips = strips = 0; visible = nullptr;
            walk (root, [&] (juce::Component* c)
            {
                if (auto* d = dynamic_cast<ve::ui::DetailStrip*> (c)) { ++strips; if (c->isVisible()) { ++visibleStrips; visible = d; } }
            });
        };
        auto stripFor = [&] (juce::Component* root, int k)
        {
            std::vector<ve::ui::DetailStrip*> all;
            walk (root, [&] (juce::Component* c) { if (auto* d = dynamic_cast<ve::ui::DetailStrip*> (c)) all.push_back (d); });
            return juce::isPositiveAndBelow (k, (int) all.size()) ? all[(size_t) k] : nullptr;
        };
        auto selectKnobIn = [&] (juce::Component* root, int k)
        {
            if (auto* knob = dynamic_cast<ve::ui::ParamSlider*> (find (root, [k] (juce::Component* c) { return dynamic_cast<ve::ui::ParamSlider*> (c) != nullptr && c->getTitle() == knobNames[k]; })))
                if (knob->onFocusGained != nullptr) knob->onFocusGained();
            pump (5);
        };
        countStrips (ed.get());
        auto* toggle = dynamic_cast<juce::Button*> (find (ed.get(), [] (juce::Component* c)
        { auto* b = dynamic_cast<juce::Button*> (c); return b != nullptr && b->getButtonText().startsWith ("Sound shaping"); }));
        const bool simple = strips == NumKnobs && visibleStrips == 0 && toggle != nullptr && toggle->getButtonText().contains ("(2 changed)");
        if (toggle != nullptr) toggle->triggerClick();
        pump (20);
        bool detailed = toggle != nullptr && toggle->getButtonText() == "Hide sound shaping";
        for (int k = 0; k < NumKnobs; ++k)
        {
            selectKnobIn (ed.get(), k);
            countStrips (ed.get());
            detailed = detailed && visibleStrips == 1 && visible == stripFor (ed.get(), k) && ! visible->getBounds().isEmpty();
        }
        juce::MemoryBlock saved;
        p.getStateInformation (saved);
        ed.reset();
        VocalEngineProcessor q;
        q.setStateInformation (saved.getData(), (int) saved.getSize());
        auto ed2 = makeEditor (q);
        pump (20);
        countStrips (ed2.get());
        check (simple && detailed && q.editorDetails.load() == 1 && visibleStrips == 1,
               "Simple view by default: Sound Shaping hidden with \"(2 changed)\" on its button; one click shows the selected knob's shaping, every knob's strip is reached by selecting it; the choice is saved with the session");
        ed2.reset();
    }
    {
        // More: the main screen starts with the knobs, their modes and shaping, the levels,
        // scenes and A/B. Quality, Key, Scale, Expression, Morph, Smart Lock, Copy and Match
        // are folded behind More: hidden, never removed, and the choice is saved with the session.
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        pump (5);
        auto* more = dynamic_cast<juce::Button*> (find (ed.get(), [] (juce::Component* c) { return c->getTitle() == "More controls"; }));
        const juce::StringArray folded { "Quality", "Key", "Scale", "Expression", "Morph amount", "Morph target", "Copy", "Match" };
        auto shownCount = [&]
        {
            int n = 0, total = 0;
            walk (ed.get(), [&] (juce::Component* c)
            {
                const bool named = folded.contains (c->getTitle()) || (dynamic_cast<juce::Button*> (c) != nullptr && folded.contains (static_cast<juce::Button*> (c)->getButtonText()));
                const bool smartLock = dynamic_cast<juce::ToggleButton*> (c) != nullptr && c->getTitle().startsWith ("Smart Lock");
                if (! named && ! smartLock) return;
                ++total;
                bool shown = true;
                for (auto* a = c; a != nullptr && a != ed.get(); a = a->getParentComponent()) shown = shown && a->isVisible();
                if (shown && ! c->getBounds().isEmpty()) ++n;
            });
            return std::pair { n, total };
        };
        const auto before = shownCount();
        if (more != nullptr) { more->triggerClick(); pump (5); }
        const auto after = shownCount();
        juce::MemoryBlock saved;
        p.getStateInformation (saved);
        ed.reset();
        VocalEngineProcessor q;
        q.setStateInformation (saved.getData(), (int) saved.getSize());
        auto ed2 = makeEditor (q);
        pump (5);
        auto* more2 = dynamic_cast<juce::Button*> (find (ed2.get(), [] (juce::Component* c) { return c->getTitle() == "More controls"; }));
        check (more != nullptr && before.first == 0 && after.first == after.second && after.second >= 8 + NumSmartLocks
                   && q.editorMore.load() == 1 && more2 != nullptr && more2->getToggleState(),
               juce::String::formatted ("More: the main screen folds away %d controls (Quality, Key, Scale, Expression, Morph, Smart Lock, Copy, Match); "
                                        "%d shown before, %d after one click; the choice is saved with the session", after.second, before.first, after.first));
        ed2.reset();
    }
    {
        // Text contrast (WCAG 2.1 AA, 4.5:1 for normal text) for every text colour on every
        // surface it is drawn on, main screen and Scope panel.
        auto lum = [] (juce::Colour c)
        {
            auto ch = [] (juce::uint8 v) { const double x = v / 255.0; return x <= 0.03928 ? x / 12.92 : std::pow ((x + 0.055) / 1.055, 2.4); };
            return 0.2126 * ch (c.getRed()) + 0.7152 * ch (c.getGreen()) + 0.0722 * ch (c.getBlue());
        };
        auto ratio = [&] (juce::Colour a, juce::Colour b) { const double la = lum (a), lb = lum (b); return (std::max (la, lb) + 0.05) / (std::min (la, lb) + 0.05); };
        double worst = 100.0;
        juce::String worstPair;
        for (auto [fg, fgName] : { std::pair { ve::ui::text, "text" }, std::pair { ve::ui::quietText, "quiet text" }, std::pair { ve::ui::toggleText, "toggle text" }, std::pair { ve::ui::accent, "accent" } })
            for (auto [bg, bgName] : { std::pair { ve::ui::background, "background" }, std::pair { ve::ui::panel, "panel" }, std::pair { ve::ui::track, "track" } })
                if (const double r = ratio (fg, bg); r < worst) { worst = r; worstPair = juce::String (fgName) + " on " + bgName; }
        // Scope panel: dark ink on the lab grey (both ends of its gradient), phosphor on the tube.
        for (auto bg : { juce::Colour (0xffa3aaa6), juce::Colour (0xff8b938f) })
            if (const double r = ratio (juce::Colour (0xff1e2326), bg); r < worst) { worst = r; worstPair = "Scope ink on grey"; }
        if (const double r = ratio (juce::Colour (0xff7dffb4), juce::Colour (0xff0d2a1a)); r < worst) { worst = r; worstPair = "Scope phosphor text"; }
        // Console surfaces: name plates, lit mode buttons, solid accent buttons, the strips.
        for (auto [fg, bg, name] : { std::tuple { ve::ui::accent, ve::ui::plate, "name plate" },
                                     std::tuple { ve::ui::accent, ve::ui::accentDim, "selected mode" },
                                     std::tuple { ve::ui::onAccent, ve::ui::accent, "text on an accent button" },
                                     std::tuple { ve::ui::text, ve::ui::stripTop, "text on a strip" },
                                     std::tuple { ve::ui::quietText, ve::ui::stripTop, "quiet text on a strip" },
                                     std::tuple { ve::ui::quietText, ve::ui::stripBottom, "quiet text on a strip" } })
            if (const double r = ratio (fg, bg); r < worst) { worst = r; worstPair = name; }
        check (worst >= 4.5, juce::String::formatted ("Text contrast meets WCAG AA everywhere: lowest %.2f:1 (", worst) + worstPair + ")");
    }
    {
        // ---- U9: the Console layout ----
        VocalEngineProcessor p;
        auto ed = makeEditor (p);
        pump (5);

        // Each strip's mode buttons: one per mode, and a click is one complete host gesture.
        struct GestureCounter : juce::AudioProcessorParameter::Listener
        {
            int begins = 0, ends = 0;
            void parameterValueChanged (int, float) override {}
            void parameterGestureChanged (int, bool starting) override { (starting ? begins : ends)++; }
        };
        juce::StringArray modeProblems;
        for (int k = 0; k < NumKnobs; ++k)
        {
            const auto title = juce::String (knobNames[k]) + " mode";
            auto* selector = dynamic_cast<ve::ui::ModeSelector*> (find (ed.get(), [&] (juce::Component* c) { return dynamic_cast<ve::ui::ModeSelector*> (c) != nullptr && c->getTitle() == title; }));
            if (selector == nullptr) { modeProblems.add (title + " missing"); continue; }
            const int n = modeChoices (k).size();
            if (selector->count() != n) modeProblems.add (title + juce::String::formatted (" has %d buttons for %d modes", selector->count(), n));
            const int target = (juce::roundToInt (p.value (modeIds[k])) + 1) % n;
            auto* button = dynamic_cast<juce::Button*> (selector->getChildComponent (target));
            GestureCounter counter;
            auto* param = p.apvts.getParameter (modeIds[k]);
            param->addListener (&counter);
            if (button != nullptr) { button->triggerClick(); pump (5); }
            param->removeListener (&counter);
            if (juce::roundToInt (p.value (modeIds[k])) != target || selector->selected() != target || counter.begins != 1 || counter.ends != 1)
                modeProblems.add (title + juce::String::formatted (": clicked %d, now %d (%d begin, %d end)", target, juce::roundToInt (p.value (modeIds[k])), counter.begins, counter.ends));
        }
        check (modeProblems.isEmpty(), "U9: every strip has one lit button per mode, and a click selects it as one host gesture"
                                           + (modeProblems.isEmpty() ? juce::String() : ": " + modeProblems.joinIntoString ("; ")));

        // Nothing on the main screen overlaps or leaves the window: Simple, Detailed, and with
        // the Assistant open (the strips narrow and the master section loses the Map).
        auto layoutProblems = [&] (const char* state)
        {
            juce::StringArray problems;
            std::vector<juce::Component*> shown;
            for (auto* c : ed->getChildren())
            {
                if (! c->isVisible() || c->getBounds().isEmpty()) continue;
                if (dynamic_cast<juce::TooltipWindow*> (c) != nullptr || dynamic_cast<juce::ResizableCornerComponent*> (c) != nullptr
                    || dynamic_cast<juce::ResizableBorderComponent*> (c) != nullptr || dynamic_cast<ve::ui::AssistantPanel*> (c) != nullptr)
                    continue;
                shown.push_back (c);
            }
            auto name = [] (juce::Component* c)
            {
                if (auto* l = dynamic_cast<juce::Label*> (c)) return "label '" + l->getText() + "'";
                if (auto* b = dynamic_cast<juce::Button*> (c)) return "button '" + b->getButtonText() + "'";
                return c->getTitle().isNotEmpty() ? c->getTitle() : juce::String (typeid (*c).name());
            };
            const juce::Rectangle<int> window (0, 0, VocalEngineEditor::baseWidth, VocalEngineEditor::baseHeight);
            for (size_t i = 0; i < shown.size(); ++i)
            {
                if (! window.contains (shown[i]->getBounds())) problems.add (name (shown[i]) + " leaves the window");
                for (size_t j = i + 1; j < shown.size(); ++j)
                    if (shown[i]->getBounds().intersects (shown[j]->getBounds()))
                        problems.add (name (shown[i]) + " overlaps " + name (shown[j]));
            }
            return problems.isEmpty() ? juce::String() : juce::String (state) + ": " + problems.joinIntoString (", ");
        };
        juce::StringArray layout;
        auto* details = dynamic_cast<juce::Button*> (find (ed.get(), [] (juce::Component* c) { return c->getTitle() == "Sound shaping"; }));
        auto* assistantButton = dynamic_cast<juce::Button*> (find (ed.get(), [] (juce::Component* c) { return c->getTitle() == "Assistant"; }));
        int stripsShown = 0;
        if (auto problems = layoutProblems ("Simple"); problems.isNotEmpty()) layout.add (problems);
        if (details != nullptr) { details->triggerClick(); pump (5); }
        walk (ed.get(), [&] (juce::Component* c) { if (dynamic_cast<ve::ui::DetailStrip*> (c) != nullptr && c->isVisible()) ++stripsShown; });
        if (auto problems = layoutProblems ("Detailed"); problems.isNotEmpty()) layout.add (problems);
        // Each knob's shaping row, selected in turn, fits the same space.
        for (int k = 0; k < NumKnobs; ++k)
            if (auto* knob = dynamic_cast<ve::ui::ParamSlider*> (find (ed.get(), [k] (juce::Component* c) { return dynamic_cast<ve::ui::ParamSlider*> (c) != nullptr && c->getTitle() == knobNames[k]; })))
            {
                if (knob->onFocusGained != nullptr) knob->onFocusGained();
                pump (2);
                if (auto problems = layoutProblems (knobNames[k]); problems.isNotEmpty()) layout.add (problems);
            }
        auto* moreButton = dynamic_cast<juce::Button*> (find (ed.get(), [] (juce::Component* c) { return c->getTitle() == "More controls"; }));
        if (moreButton != nullptr) { moreButton->triggerClick(); pump (5); }
        if (auto problems = layoutProblems ("Detailed with More"); problems.isNotEmpty()) layout.add (problems);
        if (assistantButton != nullptr) { assistantButton->triggerClick(); pump (5); }
        if (auto problems = layoutProblems ("Detailed with More and the Assistant"); problems.isNotEmpty()) layout.add (problems);
        check (details != nullptr && moreButton != nullptr && assistantButton != nullptr && stripsShown == 1 && layout.isEmpty(),   // Detailed shows the selected knob's strip
               "U9: no control on the main screen overlaps another or leaves the window (Simple, Detailed, More, Assistant open)"
                   + (layout.isEmpty() ? juce::String() : ": " + layout.joinIntoString (" | ").substring (0, 600)));
        ed.reset();
    }
    tmp.deleteRecursively();
}
