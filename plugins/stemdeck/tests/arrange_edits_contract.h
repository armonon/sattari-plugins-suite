// Included inside StemDeckArrangementTestAccess (stemdeck_editor_render.cpp).
//
// The Arrange screen worked the way a hand works it: real mouse drags on the block ends,
// the handover pills and the buttons, on a performed take. Then everything is undone,
// redone, saved and opened again, and the exported audio is compared sample by sample.
// Returns an empty string, or what went wrong. Generated audio only.

    struct Pointer
    {
        // One press, drag and release. Positions are worked out afresh for every event, as
        // JUCE does: the thing being dragged moves under the pointer.
        static void drag (juce::Component& c, juce::Point<int> at, int dx, juce::ModifierKeys keys, const std::function<void()>& beforeRelease = {})
        {
            const auto held = juce::ModifierKeys (keys.getRawFlags() | juce::ModifierKeys::leftButtonModifier);
            const auto down = c.localPointToGlobal (at.toFloat());
            const auto time = juce::Time::getCurrentTime();
            const juce::Component::SafePointer<juce::Component> safe (&c);
            const auto event = [&] (juce::Point<float> screen, juce::ModifierKeys mods, bool moved)
            {
                return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), safe->getLocalPoint (nullptr, screen), mods,
                                         1.0f, 0.0f, 0.0f, 0.0f, 0.0f, safe, safe, time + juce::RelativeTime (moved ? 0.5 : 0.0), safe->getLocalPoint (nullptr, down), time, 1, moved);
            };
            const auto send = [&] (void (juce::Component::*what) (const juce::MouseEvent&), const juce::MouseEvent& e) { (safe->*what) (e); };
            send (&juce::Component::mouseDown, event (down, held, false));
            // On the way there it overshoots: the result must depend on where the pointer ends.
            for (const double part : { 0.3, 0.8, 1.4, 1.0 })
                if (safe != nullptr) send (&juce::Component::mouseDrag, event (down.translated ((float) (dx * part), 0.0f), held, true));
            if (beforeRelease) beforeRelease();
            if (safe != nullptr) send (&juce::Component::mouseUp, event (down.translated ((float) dx, 0.0f), keys, true));
            juce::MessageManager::getInstance()->runDispatchLoopUntil (120);
        }
    };

    static juce::AudioBuffer<float> exportMix (MainPluginEditor& e, const juce::File& file)
    {
        bool done = false, ok = false;
        juce::AudioBuffer<float> out;
        if (! e.exportArrangementMixdownTo (file, 0.0, {}, [&] (const auto& r) { ok = r.ok; done = true; })) return out;
        for (int i = 0; i < 6000 && ! done; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (! ok || reader == nullptr) return out;
        out.setSize (2, (int) reader->lengthInSamples);
        reader->read (&out, 0, out.getNumSamples(), 0, true, true);
        reader.reset(); file.deleteFile();
        return out;
    }
    // dB of the difference against the first; silence-for-silence reads -200.
    static double apart (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
    {
        if (a.getNumSamples() == 0 || a.getNumSamples() != b.getNumSamples()) return 100.0;
        double err = 0.0, ref = 1.0e-12;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < a.getNumSamples(); ++i) { const double x = a.getSample (c, i), y = b.getSample (c, i); err += (x - y) * (x - y); ref += x * x; }
        return err == 0.0 ? -200.0 : 10.0 * std::log10 (err / ref);
    }
    // What an older version would have written: the same arrangement without the new fields.
    static juce::ValueTree withoutNewFields (const juce::ValueTree& arrangement)
    {
        auto old = arrangement.createCopy();
        auto automation = old.getChildWithName ("MASTERAUTO");
        for (int i = automation.getNumChildren(); --i >= 0;)
            if (automation.getChild (i).getProperty ("id").toString().startsWith ("clock_")) automation.removeChild (i, nullptr);
        for (auto lane : old) for (auto clip : lane) clip.removeProperty ("handoverMoves", nullptr);
        return old;
    }
    static juce::String whereDifferent (const juce::ValueTree& a, const juce::ValueTree& b, juce::String path = {})
    {
        path << "/" << a.getType().toString();
        if (a.getType() != b.getType()) return path + " is " + b.getType().toString();
        for (int i = 0; i < juce::jmax (a.getNumProperties(), b.getNumProperties()); ++i)
        {
            const auto name = i < a.getNumProperties() ? a.getPropertyName (i) : b.getPropertyName (i);
            const auto x = a.getProperty (name), y = b.getProperty (name);
            if (x.isDouble() || y.isDouble())          // a saved file keeps 16 digits
                if (std::abs ((double) x - (double) y) <= 1.0e-9 * juce::jmax (1.0, std::abs ((double) x))) continue;
            if (x != y) return path + "." + name.toString() + ": " + a.getProperty (name).toString().substring (0, 60) + " / " + b.getProperty (name).toString().substring (0, 60);
        }
        if (a.getNumChildren() != b.getNumChildren()) return path + " has " + juce::String (a.getNumChildren()) + " / " + juce::String (b.getNumChildren()) + " children";
        for (int i = 0; i < a.getNumChildren(); ++i)
            if (const auto inside = whereDifferent (a.getChild (i), b.getChild (i), path + "[" + juce::String (i) + "]"); inside.isNotEmpty()) return inside;
        return {};
    }

    static juce::String arrangeEdits (MainPluginProcessor& proc, MainPluginEditor& e, const juce::File& dir, int lane)
    {
        auto& view = e.arrangementView; auto& board = e.blocksArrange;
        // Goes on after a failure, so one run says everything that is wrong.
        juce::StringArray problems;
        const auto fail = [&problems] (const juce::String& what) { std::cout << "  FAIL " << what << std::endl; problems.add (what); };
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto button = [&] (const juce::String& id) -> juce::Button*
        { for (auto* c : board.getChildren()) if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && (b->getComponentID() == id || b->getButtonText() == id)) return b; return nullptr; };
        auto press = [&] (const juce::String& id)
        { auto* b = button (id); if (b == nullptr || ! b->isVisible() || ! b->isEnabled()) return false; b->triggerClick(); pump (150); return true; };
        // ARRANGE_PICTURES=<folder> keeps pictures of the states worth looking at.
        const auto picture = [&] (const juce::String& name)
        {
            const auto folder = juce::SystemStats::getEnvironmentVariable ("ARRANGE_PICTURES", {});
            if (folder.isEmpty()) return;
            const auto image = e.createComponentSnapshot (e.getLocalBounds(), false, 1.0f, juce::SoftwareImageType {});
            const auto file = juce::File (folder).getChildFile (name + "-" + juce::String (e.getWidth()) + ".png");
            file.deleteFile();
            if (auto out = file.createOutputStream()) juce::PNGImageFormat().writeImageToStream (image, *out);
        };
        const juce::ModifierKeys plain, cmd (juce::ModifierKeys::commandModifier), shift (juce::ModifierKeys::shiftModifier), alt (juce::ModifierKeys::altModifier);
        using U = stemdeck::blocks::BarGrid::Unit;
        const auto state = [&]
        {
            auto s = view.toState();     // where the cursor or selection is, is not an edit
            for (const auto* p : { "cursorSeconds", "mode" }) s.removeProperty (p, nullptr);
            return s;
        };
        const auto clipsOf = [&] (int l) -> const std::vector<MainPluginEditor::ArrangementRecorderView::LaneClip>& { return view.getClips()[(size_t) l]; };
        const auto dragPixels = [&] (double seconds) { return juce::roundToInt (seconds / board.secondsPerPixel()); };

        // ── The grid is the take's own ───────────────────────────────────────
        const auto held = board.getModel().grid;       // the screen replaces its own as the mix changes
        const auto& grid = *held;
        if (grid.isEstimated()) fail ("a new take's bar numbers are only an estimate: its clock was not logged");
        if (std::abs (grid.timeAtBar (32.0) - 64.0) > 0.03) fail ("bar 33 at 120 BPM should be at 64 s, it is at " + juce::String (grid.timeAtBar (32.0), 4));
        if (board.rulerBars().size() < 4 || board.rulerBars().front().second != 1) fail ("the ruler does not start at bar 1");
        for (const auto& [t, bar] : board.rulerBars())
            if (std::abs (t - 2.0 * (bar - 1)) > 0.03) fail ("bar " + juce::String (bar) + " is written at " + juce::String (t, 3) + " s");

        const auto original = state(), asPerformed = view.toState();
        const auto untouched = exportMix (e, dir.getChildFile ("check-untouched.wav"));
        if (untouched.getNumSamples() < 48000 * 150) return "the mix did not export";

        // ── A take and a project from an older version ───────────────────────
        {
            const auto oldState = withoutNewFields (view.toState());
            view.fromState (juce::ValueTree::fromXml (oldState.toXmlString()));
            e.refreshBlocksArrange();
            if (! board.getModel().grid->isEstimated()) fail ("an old project does not say that its bar numbers are an estimate");
            picture ("estimated");
            if (! view.hasStemBlocks()) fail ("an old project lost its stem blocks");
            const double d = apart (untouched, exportMix (e, dir.getChildFile ("old-project.wav")));
            std::cout << "  project without the new fields: exported audio differs by " << d << " dB" << std::endl;
            if (d > -190.0) fail ("an old project does not play as before");

            // The take file itself, with every clock note taken out as if never written.
            const auto canonical = proc.getLastArrangementFile();
            auto json = juce::JSON::parse (canonical);
            int removed = 0;
            if (auto* lanes = json.getProperty ("lanes", {}).getArray())
                for (auto& l : *lanes)
                    if (auto* automation = l.getProperty ("automationLanes", {}).getArray())
                        for (auto& a : *automation)
                            if (auto* points = a.getProperty ("points", {}).getArray())
                                removed += points->removeIf ([] (const juce::var& p) { return p.getProperty ("parameter", {}).toString() == "master_clock"; });
            if (removed < 1) fail ("the take file has no clock notes");
            std::cout << "  clock notes in a 200 s take: " << removed << std::endl;
            const auto oldTake = canonical.getSiblingFile ("old-take.json");
            oldTake.replaceWithText (juce::JSON::toString (json));
            const bool opened = view.setArrangementFromCapture (oldTake, "old take");
            const auto fromOld = withoutNewFields (state());
            view.setArrangementFromCapture (canonical, "new take");
            const auto fromNew = withoutNewFields (state());
            if (! opened) fail ("an old take does not open");
            if (const auto where = whereDifferent (fromOld, fromNew); where.isNotEmpty()) fail ("an old take opens differently at " + where);

            view.fromState (asPerformed);
            e.refreshBlocksArrange();
            e.history.clear(); view.setUndoStacks ({});
            if (const auto where = whereDifferent (original, state()); where.isNotEmpty()) fail ("saving and opening changes the arrangement at " + where);
        }

        // ── Block ends ───────────────────────────────────────────────────────
        juce::StringArray steps;
        const auto did = [&] (const juce::String& what) { steps.add (what); return e.history.size() == steps.size() ? juce::String() : "\"" + what + "\" made " + juce::String (e.history.size() - steps.size() + 1) + " undo steps"; };
        board.callbacks.onSelect (lane, 0);
        const double end0 = clipsOf (lane)[0].timelineEndSeconds(), next0 = clipsOf (lane)[1].timelineStartSeconds;
        juce::String readout;
        Pointer::drag (board.endGrip(), board.endGrip().getLocalBounds().getCentre(), dragPixels (7.4), plain, [&] { readout = board.readout(); picture ("edge-drag"); });
        double end = clipsOf (lane)[0].timelineEndSeconds();
        if (std::abs (end - grid.snap (end, U::bar)) > 1.0e-6 || std::abs (end - end0 - 7.4) > 1.2) fail ("the dragged end did not land on a bar line: " + juce::String (end0, 3) + " to " + juce::String (end, 3));
        if (std::abs ((clipsOf (lane)[1].timelineStartSeconds - next0) - (end - end0)) > 1.0e-6) fail ("the next vocal did not follow the drag");
        if (! readout.startsWith ("Bar ") || ! readout.contains ("later")) fail ("no readout while dragging, got \"" + readout + "\"");
        std::cout << "  dragging says: " << readout << std::endl;
        if (board.readout().isNotEmpty()) fail ("the readout stays after the drag");
        if (const auto p = did ("end to a bar"); p.isNotEmpty()) fail (p);

        Pointer::drag (board.endGrip(), board.endGrip().getLocalBounds().getCentre(), dragPixels (-2.7), cmd);
        end = clipsOf (lane)[0].timelineEndSeconds();
        if (std::abs (end - grid.snap (end, U::beat)) < 0.01) fail ("holding Cmd still snapped, to " + juce::String (end, 4));
        if (const auto p = did ("end anywhere"); p.isNotEmpty()) fail (p);

        // Back within a few pixels of where it was: nothing happened, and no step.
        Pointer::drag (board.endGrip(), board.endGrip().getLocalBounds().getCentre(), 2, plain);
        if (e.history.size() != steps.size() || std::abs (clipsOf (lane)[0].timelineEndSeconds() - end) > 1.0e-9) fail ("a drag back to where it was is an edit");

        // Zoomed in until beats show, it lands on beats.
        for (int i = 0; i < 12 && board.snapUnit() != U::beat; ++i) if (! press ("arrange-zoom-in")) fail ("cannot zoom in far enough to see beats");
        if (! board.boardArea().contains (board.xForTime (end), board.boardArea().getCentreY())) fail ("zooming in lost the selected block's end");
        Pointer::drag (board.endGrip(), board.endGrip().getLocalBounds().getCentre(), dragPixels (1.6), plain, [&] { picture ("zoomed-to-beats"); });
        end = clipsOf (lane)[0].timelineEndSeconds();
        if (std::abs (end - grid.snap (end, U::beat)) > 1.0e-6) fail ("zoomed in, the end did not land on a beat: " + juce::String (end, 4));
        if (const auto p = did ("end to a beat"); p.isNotEmpty()) fail (p);
        if (! press ("arrange-zoom-fit") || board.snapUnit() != U::bar) fail ("Fit does not show the whole mix");

        // ── The handover as one thing ────────────────────────────────────────
        const auto& handovers = board.getModel().handovers;
        if (handovers.size() != 1 || handovers[0].name != "A to B") return "expected one handover, A to B, got " + juce::String ((int) handovers.size());
        struct Was { int lane, clip; double start, end, shift; std::vector<std::pair<double, float>> level, bass; bool out; };
        const auto look = [&]
        {
            std::vector<Was> all;
            for (int l = 0; l < MainPluginEditor::ArrangementRecorderView::numEditableLanes; ++l)
                for (int i = 0; i < (int) clipsOf (l).size(); ++i)
                    if (const auto& c = clipsOf (l)[(size_t) i]; c.active && c.performed != nullptr)
                    { const auto a = view.automationForClip (l, c); all.push_back ({ l, i, c.timelineStartSeconds, c.timelineEndSeconds(), c.timelineStartSeconds - c.trimStartSeconds, a.gain, a.low, c.sourceChannel == 0 }); }
            return all;
        };
        const auto h0 = view.handovers()[0];
        const auto before = look();
        auto* pill = board.handoverComponent (0);
        if (pill == nullptr || pill->getHeight() < 28) return "the handover has no pill to take hold of";
        // B was started at 64 s: there is nothing of it before that, and it says so.
        Pointer::drag (*pill, pill->getLocalBounds().getCentre(), dragPixels (-8.0), plain, [&] { readout = board.readout(); });
        if (e.history.size() != steps.size() || ! readout.contains ("B had not started before this")) fail ("moving a handover to before B began says \"" + readout + "\"");
        Pointer::drag (*pill, pill->getLocalBounds().getCentre(), dragPixels (8.3), plain, [&] { readout = board.readout(); picture ("handover-drag"); });
        std::cout << "  moving the handover says: " << readout << std::endl;
        if (const auto p = did ("handover 4 bars later"); p.isNotEmpty()) fail (p);
        const auto moved = look();
        if (moved.size() != before.size()) fail ("moving the handover changed the number of blocks");
        int together = 0;
        for (size_t i = 0; i < before.size(); ++i)
        {
            const auto& x = before[i]; const auto& y = moved[i];
            if (std::abs (x.shift - y.shift) > 1.0e-6) fail ("a block slipped against its own song when the handover moved");
            for (const auto& edge : h0.edges)
                if (edge.lane == x.lane && edge.clip == x.clip)
                {
                    const double ds = y.start - x.start, de = y.end - x.end;
                    if (std::abs (ds - (edge.start ? 8.0 : 0.0)) > 0.01 || std::abs (de - (edge.end ? 8.0 : 0.0)) > 0.01)
                        fail ("in the handover, one block moved by " + juce::String (ds, 3) + " and " + juce::String (de, 3) + " s instead of 8");
                    ++together;
                    // Its shape: the level at any moment of it is the level 8 s later now.
                    const double from = juce::jmax (h0.start, x.start) + 0.2, to = juce::jmin (h0.end, x.end) - 0.2;
                    for (double t = from; t < to; t += 0.1)
                    {
                        const float a = stemdeck::blocks::curveAt (x.level, t - x.shift), b = stemdeck::blocks::curveAt (y.level, t + 8.0 - y.shift);
                        if (std::abs (a - b) > 0.02f) fail ("the handover lost its shape: " + juce::String (a, 3) + " became " + juce::String (b, 3) + " at " + juce::String (t, 1) + " s");
                    }
                }
        }
        if (together < 6) fail ("only " + juce::String (together) + " blocks are part of the handover");
        std::cout << "  " << together << " blocks moved together" << std::endl;

        if (! press ("8 bars later")) fail ("no working '8 bars later' button for a handover");
        if (std::abs (view.handovers()[0].start - h0.start - 24.0) > 0.01) fail ("'8 bars later' moved the handover by " + juce::String (view.handovers()[0].start - h0.start - 8.0, 3) + " s");
        if (const auto p = did ("handover 8 bars later"); p.isNotEmpty()) fail (p);
        if (! pill->keyPressed (juce::KeyPress (juce::KeyPress::leftKey)) || std::abs (view.handovers()[0].start - h0.start - 22.0) > 0.01) fail ("the arrow key does not move the handover a bar");
        if (const auto p = did ("handover a bar earlier"); p.isNotEmpty()) fail (p);

        // Shift: B comes along, so the whole rest of the mix lands 4 bars sooner.
        const auto hand = look();
        Pointer::drag (*pill, pill->getLocalBounds().getCentre(), dragPixels (-8.2), shift, [&] { readout = board.readout(); });
        const auto slid = look();
        for (size_t i = 0; i < hand.size(); ++i)
            if (std::abs ((slid[i].shift - hand[i].shift) - (hand[i].out ? 0.0 : -8.0)) > 0.01)
                fail (juce::String (hand[i].out ? "A" : "B") + " moved in time by " + juce::String (slid[i].shift - hand[i].shift, 3) + " s in a Shift drag (" + readout + ")");
        if (const auto p = did ("song and handover 4 bars earlier"); p.isNotEmpty()) fail (p);

        picture ("edited");

        // ── Undo everything, redo everything, save, open ─────────────────────
        const auto edited = state();
        const auto changed = exportMix (e, dir.getChildFile ("check-edited.wav"));
        if (juce::SystemStats::getEnvironmentVariable ("ARRANGE_KEEP", {}).isNotEmpty()) keepProject (e, dir, "edited");
        if (apart (untouched, changed) < -20.0) fail ("the edits are not in the exported audio");
        auto* undo = button ("arrange-undo"); auto* redo = button ("arrange-redo");
        if (undo == nullptr || redo == nullptr) return "Undo or Redo is missing";
        if (! undo->getTitle().startsWith ("Undo: Move handover A to B")) fail ("Undo does not name its step: \"" + undo->getTitle() + "\"");
        const auto undoAll = [&] (int count) -> juce::String
        {
            for (int i = 0; i < count; ++i) if (! press ("arrange-undo")) return "Undo stopped after " + juce::String (i) + " of " + juce::String (count) + " steps";
            return undo->isEnabled() && e.history.canUndo() ? "there is more to undo than was done: " + undo->getTitle() : juce::String();
        };
        if (const auto p = undoAll (steps.size()); p.isNotEmpty()) fail (p);
        if (const auto where = whereDifferent (original, state()); where.isNotEmpty()) fail ("undoing everything left a difference at " + where);
        const double back = apart (untouched, exportMix (e, dir.getChildFile ("undone.wav")));
        for (int i = 0; i < steps.size(); ++i) if (! press ("arrange-redo")) fail ("Redo stopped after " + juce::String (i) + " steps");
        if (redo->isEnabled()) fail ("there is more to redo than was undone");
        if (const auto where = whereDifferent (edited, state()); where.isNotEmpty()) fail ("redoing everything left a difference at " + where);
        const double forth = apart (changed, exportMix (e, dir.getChildFile ("redone.wav")));
        const auto project = dir.getChildFile ("Session.stemdeck");
        project.replaceWithText (e.makeProjectState().toXmlString());
        e.restoreProjectState (juce::ValueTree::fromXml (project.loadFileAsString()), "test project", project);
        pump (1500);
        if (const auto where = whereDifferent (edited, state()); where.isNotEmpty()) fail ("saving and opening left a difference at " + where);
        const double reopened = apart (changed, exportMix (e, dir.getChildFile ("reopened.wav")));
        std::cout << "  exported audio against its own first export: undo all " << back << " dB, redo all " << forth << " dB, saved and opened " << reopened << " dB (-200 = identical)" << std::endl;
        if (back > -190.0 || forth > -190.0 || reopened > -190.0) fail ("the exported audio is not the same after undo, redo or opening");

        // ── One order across the app ─────────────────────────────────────────
        const auto bpm = [&] { return proc.parameters().getRawParameterValue ("deckABpm")->load(); };
        const float bpm0 = bpm();
        const int channels = proc.getNumChannels(), already = e.history.size();
        view.toggleLaneMute (lane);                                         // arrangement
        e.beginGridEdit (0, "Nudge grid");                                  // grid
        if (auto* q = proc.parameters().getParameter ("deckABpm")) q->setValueNotifyingHost (q->convertTo0to1 (bpm0 + 3.0f));
        e.checkpointSessionUndo ("Add source"); const bool added = proc.addChannel (ChannelType::input) >= 0;    // session
        view.toggleLaneSolo (lane);                                         // arrangement again
        pump (200);
        if (! added || e.history.size() != already + 4) fail ("four steps of three kinds were not recorded in order");
        struct Step { const char* label; std::function<bool()> undone; };
        for (const auto& s : std::initializer_list<Step> {
                 { "Solo row", [&] { return ! view.isLaneSoloed (lane) && proc.getNumChannels() == channels + 1; } },
                 { "Add source", [&] { if (std::abs (bpm() - bpm0 - 3.0f) > 0.01f) std::cout << "  NOTE undoing \"Add source\" reloads the channels, and channel A's tempo came back as " << bpm() << ", not the " << bpm0 + 3.0f << " set before it" << std::endl;
                                       return proc.getNumChannels() == channels && view.isLaneMuted (lane); } },
                 { "Nudge grid, channel A", [&] { return std::abs (bpm() - bpm0) < 0.01f && view.isLaneMuted (lane); } },
                 { "Silence row", [&] { return ! view.isLaneMuted (lane); } } })
        {
            if (e.undoStepName (false) != s.label) fail ("the next undo should be \"" + juce::String (s.label) + "\", it is \"" + e.undoStepName (false) + "\"");
            e.undoLastAction(); pump (400);
            if (! s.undone()) fail ("\"" + juce::String (s.label) + "\" was not undone on its own");
        }
        for (int i = 0; i < 4; ++i) { e.redoLastAction(); pump (400); }
        if (! view.isLaneSoloed (lane) || ! view.isLaneMuted (lane) || proc.getNumChannels() != channels + 1 || std::abs (bpm() - bpm0 - 3.0f) > 0.01f) fail ("redo did not bring the four steps back");
        for (int i = 0; i < 4; ++i) { e.undoLastAction(); pump (400); }
        if (const auto where = whereDifferent (edited, state()); where.isNotEmpty()) fail ("undoing across kinds left a difference at " + where);

        // ── A take in between ────────────────────────────────────────────────
        const auto snapshots = MainPluginEditor::sessionSnapshotsDirectory();   // a take start writes one: ours go again
        juce::StringArray already_; for (const auto& f : snapshots.findChildFiles (juce::File::findFiles, false)) already_.add (f.getFullPathName());
        const auto takes = e.performanceTakeHistory.size();
        e.startRecordingNow (dir.getChildFile ("second.wav"));
        if (! proc.isMasterRecording()) return "the second take did not start";
        proc.setNonRealtime (true);
        {
            juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
            for (int i = 0; i < 300; ++i)
            {
                audio.clear(); proc.processBlock (audio, midi);
                if (i == 150)
                {
                    e.refreshUndoControls(); e.refreshBlocksArrange();
                    if (e.undoButton.isEnabled() || undo->isEnabled()) fail ("Undo is offered while a take runs");
                    if (e.stepHistory (false) || e.stepHistory (true) || ! proc.isMasterRecording()) fail ("Undo reached into a running take");
                }
                if (i % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (3); }
            }
        }
        e.toggleRecording();                                                // the Record button
        proc.setNonRealtime (false);
        pump (800);
        for (const auto& f : snapshots.findChildFiles (juce::File::findFiles, false))
            if (! already_.contains (f.getFullPathName()) && f.loadFileAsString().contains (dir.getFileName())) f.deleteFile();
        if (e.performanceTakeHistory.size() != takes + 1) fail ("the second take is not in the list");
        while (e.undoStepName (false) == "Split into stems") e.undoLastAction();
        if (! e.undoStepName (false).startsWith ("Record take")) fail ("after a take, Undo should name it, it says \"" + e.undoStepName (false) + "\"");
        e.undoLastAction(); pump (300);
        if (const auto where = whereDifferent (edited, state()); where.isNotEmpty()) fail ("undoing a take did not bring the arrangement back, at " + where);
        if (e.performanceTakeHistory.size() != takes + 1) fail ("undoing a take lost the recording from the list");
        if (e.history.size() != already) fail ("the edits from before the take are gone: " + juce::String (e.history.size()) + " of " + juce::String (already) + " left");
        e.redoLastAction(); pump (300);
        if (view.getTakeMaster() != dir.getChildFile ("second.wav")) fail ("redo did not bring the take back");
        e.undoLastAction(); pump (300);
        e.selectPrimarySurface (MainPluginEditor::PrimarySurface::arranger);
        // Every edit from before that take can still be undone.
        for (int i = 0; i < already; ++i) e.undoLastAction();
        pump (200);
        if (const auto where = whereDifferent (original, state()); where.isNotEmpty()) fail ("undoing past a take left a difference at " + where);
        if (e.history.canUndo()) fail ("there is more to undo than was done");
        e.refreshBlocksArrange();

        // ── Sections ─────────────────────────────────────────────────────────
        for (int i = 0; i < 400 && board.getModel().songs.size() < 2; ++i) { pump (50); e.refreshBlocksArrange(); }
        for (const auto& song : board.getModel().songs)
        {
            std::cout << "  sections of " << song.letter << ":";
            for (const auto& s : song.sections) std::cout << " " << s.name << " " << s.start << "-" << s.end;
            std::cout << std::endl;
            for (size_t i = 1; i < song.sections.size(); ++i) if (song.sections[i].start < song.sections[i - 1].end - 0.01) fail ("sections overlap");
        }
        if (board.getModel().songs.empty()) fail ("no section markers");
        return problems.joinIntoString ("; ");
    }
