// Renders the WHOLE perform window offline to a PNG. The component-level renders
// (deckstrip / toolbar / waveform) each look fine in isolation; the problems that
// actually show up on screen -- inconsistent radii, mismatched button weights,
// crowded panels -- only appear in context. This is that gate.
//
//   StemDeckEditorRender [out.png] [W] [H] [channels] [typed] [tab] [loaded] [surface] [recording] [scenario]
//     default ~/Desktop/StemDeck-demo/editor.png at 1680x1050
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include <juce_graphics/juce_graphics.h>
#include <iostream>
#include <memory>

// Arranger internals for the session-take scenarios (friend of the editor and
// of ArrangementRecorderView).
// A failed check must leave the way success does (std::_Exit). std::exit runs static
// destructors while main's processor, editor and their worker threads are still alive
// (locals are never destroyed by exit), so a neural job still running then aborts on a
// destroyed mutex: "mutex lock failed: Invalid argument". That masked the real failure
// message and read as a teardown crash. Real processor teardown mid-refinement is
// tested in StemDeckAnalysisHold (part G) and StemDeckReplayHash.
[[noreturn]] static void failExit() { std::cout.flush(); std::cerr.flush(); std::_Exit (2); }

struct StemDeckArrangementTestAccess
{
    static void loadLastTake (MainPluginEditor& e) { e.loadLastArrangementIntoView ("Session take"); }
    // Drag lane 0 / region `clip`'s end out by `cycles` loop cycles. materialize=false
    // leaves it mid-drag (the preview); true writes the repeats as release does.
    static bool extendLoop (MainPluginEditor& e, int clip, double cycles, bool materialize)
    {
        auto& v = e.arrangementView;
        if (juce::isPositiveAndBelow (clip, (int) v.clips[0].size()))
        {
            auto& c = v.clips[0][(size_t) clip];
            if (! c.canLoopExtend()) return false;
            c.trimEndSeconds = c.loopRecordedEndSeconds + cycles * c.loopPeriodSeconds;
            const bool ok = ! materialize || v.materializeLoopExtension (0, clip);
            v.repaint();
            return ok;
        }
        return false;
    }
    // keep: the header's own button, then wait for the take to land in Arrange.
    // Returns what went wrong, or nothing.
    static juce::String pressKeep (MainPluginEditor& e, const juce::File& folder)
    {
        e.keepFolder = folder;
        if (! e.topKeepButton.isVisible() || e.topKeepButton.getWidth() < stemdeck::tokens::hitMin) return "the Keep button is not on screen";
        if (! e.topKeepButton.isEnabled()) return "the Keep button is off";
        auto clips = [&e] { int n = 0; for (const auto& lane : e.arrangementView.clips) n += (int) lane.size(); return n; };
        if (clips() != 0) return "Arrange was not empty before";
        const bool inArrange = e.blocksArrange.isVisible();
        e.topKeepButton.onClick();
        for (int i = 0; i < 400 && clips() == 0; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
        std::cout << "keep: " << e.recordStatus.getText() << " (" << clips() << " blocks)" << std::endl;
        if (clips() == 0) return "nothing landed in Arrange: " + e.recordStatus.getText();
        if (e.blocksArrange.isVisible() != inArrange) return "the screen changed";
        return {};
    }
    static void showTimeline (MainPluginEditor& e) { e.showArrangeDetail (true); }
    // RENDER_OPEN=export photographs the Export Center over whatever the scenario built.
    static void showExport (MainPluginEditor& e) { e.showExportCenter(); }
    static void showPanel (MainPluginEditor& e, const juce::String& which)
    {
        if (which == "export") e.showExportCenter();
        else if (which == "guide") e.showOnboarding (true);
        else if (which == "history") e.showSessionHistory();
        else if (which == "health") e.showDiagnostics();
    }

    // channel-arrange: two whole channels (no stems), one crossfaded in and out and the
    // other at half fader. Arrange must play each channel at the level that was heard.
    // Until 2026-12-11 it ignored the crossfader, mute and solo, and read the fader
    // as a gain knob (full fader played 9.5 dB hot). Returns an empty string, or what
    // went wrong.
    // Each run writes several hundred MB of takes and prints. Delete them when the
    // check ends: they piled up to 22 GB in ~/Library/Caches and filled the disk
    // (2026-12-12). Deleting files a channel still has open is safe on macOS.
    struct DeleteOnExit
    {
        juce::File dir;
        ~DeleteOnExit() { if (dir != juce::File()) dir.deleteRecursively(); }
    };

    static juce::String channelArrange (MainPluginProcessor& proc, MainPluginEditor& e)
    {
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-channel-arrange", "", false);
        dir.createDirectory();
        const DeleteOnExit cleanup { dir };
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto set = [&] (const juce::String& id, float v) { if (auto* q = proc.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        for (int d = 0; d < 2; ++d)
        {
            constexpr double rate = 48000.0; const int n = (int) (rate * 80.0);
            juce::AudioBuffer<float> b (2, n);
            for (int i = 0; i < n; ++i)
            {
                const double t = i / rate, ph = std::fmod (t, 0.5) / 0.5;
                const float v = (float) (0.25 * std::sin (t * juce::MathConstants<double>::twoPi * (d == 0 ? 220.0 : 330.0))
                                         + 0.3 * std::exp (-ph * 12.0) * std::sin (t * juce::MathConstants<double>::twoPi * (d == 0 ? 90.0 : 140.0)));
                b.setSample (0, i, v); b.setSample (1, i, v * 0.8f);
            }
            const auto track = dir.getChildFile (d == 0 ? "Left.wav" : "Right.wav");
            { std::unique_ptr<juce::OutputStream> os (track.createOutputStream()); juce::WavAudioFormat wav;
              if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (rate).withNumChannels (2).withBitsPerSample (24))) w->writeFromAudioSampleBuffer (b, 0, n); }
            proc.loadDeckFileAsync (d, track, {});
            for (int i = 0; i < 300 && proc.getDeckPath (d) != track.getFullPathName(); ++i) pump (20);
            set (juce::String (d == 0 ? "deckA" : "deckB") + "Play", 0.0f);
        }
        set ("beatSync", 0.0f); set ("masterBpm", 120.0f);
        proc.setDeckCfSide (0, 0); proc.setDeckCfSide (1, 2);
        set ("crossfader", 0.0f); set ("deckAFader", 1.0f); set ("deckBFader", 0.5f);
        pump (200);
        proc.setNonRealtime (true);
        if (! proc.beginMasterRecording (dir.getChildFile ("take.wav"))) return "recording did not start";
        {
            juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
            const int total = (int) (64.0 * 48000.0 / 512.0);
            for (int blk = 0; blk < total; ++blk)
            {
                const double t = blk * 512.0 / 48000.0;
                if (blk == 0) { set ("deckAPlay", 1.0f); set ("deckBPlay", 1.0f); }
                if (t >= 20.0 && t <= 30.0) set ("crossfader", (float) ((t - 20.0) / 10.0));
                if (t >= 45.0 && t < 45.02) set ("crossfader", 0.5f);
                audio.clear(); proc.processBlock (audio, midi);
                if (blk % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (3); }
            }
            if (proc.getRecorderDroppedBlockCount() > 0) return "the recording dropped blocks";
            proc.stopMasterRecording();
        }
        proc.setNonRealtime (false);
        loadLastTake (e);
        pump (600);
        auto& view = e.arrangementView;
        if (view.hasStemBlocks()) return "the take was split into stems; this check is for whole channels";
        // Arrange draws a channel at the level it plays, and a level that holds is logged once.
        {
            const auto drawn = [&] (int lane, double from, double to)
            {
                const auto peaks = view.clipPeaks (lane, 0, 640);
                float most = 0.0f; const double end = view.getClips()[(size_t) lane][0].lengthSeconds();
                for (int i = (int) (640 * from / end); i < (int) (640 * to / end); ++i) most = juce::jmax (most, peaks[(size_t) i]);
                return most;
            };
            if (view.getClips()[0].empty() || view.getClips()[1].empty()) return "a channel has no block";
            // The waveforms are read on another thread, a stretch at a time. On a busy Mac
            // 600 ms is not always enough, and a stretch that has not arrived reads as silence.
            for (int i = 0; i < 600 && (drawn (0, 5, 15) <= 0.0f || drawn (1, 33, 43) <= 0.0f); ++i) pump (100);
            const float aHeard = drawn (0, 5, 15), aAway = drawn (0, 33, 43), bAway = drawn (1, 5, 15), bHeard = drawn (1, 33, 43);
            std::cout << "  drawn: A " << aHeard << " heard, " << aAway << " faded away; B " << bAway << " before, " << bHeard << " at half fader" << std::endl;
            if (aHeard < 0.3f || aAway > 0.001f || bAway > 0.001f || bHeard < 0.1f || bHeard > 0.65f * aHeard) return "a channel is not drawn at the level it plays";
            if (view.clipIsTurnedDown (0, 0) || view.clipIsTurnedDown (1, 0)) return "a channel that was heard is called not heard";
            int held = 0;
            const auto log = juce::JSON::parse (dir.getChildFile ("take-events.json"));
            if (const auto* events = log.getProperty ("events", {}).getArray())
            {
                for (const auto& ev : *events)
                    if (ev.getProperty ("parameter", {}).toString() == "send" && (double) ev.getProperty ("timeSeconds", 0.0) > 31.0 && (double) ev.getProperty ("timeSeconds", 0.0) < 44.0) ++held;
            }
            else return "the take's event log cannot be read";
            if (held > 0) return "a level that did not move was logged " + juce::String (held) + " times";
        }
        // (No waiting here: once its stems are printed the take turns into stem rows, and
        // the quick split's rows are phase shifted against the performance.)
        if (view.hasStemBlocks()) return "the take was split into stems before it was played";
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (view.getTakeMaster()));
        if (reader == nullptr) return "the take's master file cannot be read";
        juce::AudioBuffer<float> live (2, (int) reader->lengthInSamples), again (2, live.getNumSamples());
        reader->read (&live, 0, live.getNumSamples(), 0, true, true); again.clear();
        set ("deckAPlay", 0.0f); set ("deckBPlay", 0.0f); set ("crossfader", 0.5f); set ("deckBFader", 1.0f);
        proc.setNonRealtime (true);
        juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
        for (int i = 0; i < 100; ++i) { audio.clear(); proc.processBlock (audio, midi); }
        e.startArrangementPlayback();
        pump (800);
        int at = 0;
        for (int blk = 0; blk < 20000 && at + 512 <= again.getNumSamples(); ++blk)
        {
            const bool playing = proc.isArrangementPlaying();
            audio.clear(); proc.processBlock (audio, midi);
            if (playing) { for (int c = 0; c < 2; ++c) again.copyFrom (c, at, audio, c, 0, 512); at += 512; }
            if (blk % 16 == 15) pump (3);
        }
        proc.stopArrangement(); proc.setNonRealtime (false); pump (50);
        if (at < (int) (60.0 * 48000.0)) return "the arrangement stopped early, after " + juce::String (at / 48000.0) + " s";
        juce::String problems;
        const auto compare = [&] (const char* what, double from, double to)
        {
            const int a = (int) (from * 48000.0), n = (int) ((to - from) * 48000.0);
            double best = 1.0e9; int lag = 0;
            for (int d = -2048; d <= 2048; ++d)
            {
                double err = 0.0, ref = 1.0e-12;
                for (int i = 0; i < n; i += 37) { const double x = live.getSample (0, a + i), y = again.getSample (0, a + i + d); err += (x - y) * (x - y); ref += x * x; }
                if (err / ref < best) { best = err / ref; lag = d; }
            }
            double ga = 0, gb = 1.0e-12; for (int i = 0; i < n; ++i) { ga += again.getSample (0, a + i + lag) * again.getSample (0, a + i + lag); gb += live.getSample (0, a + i) * live.getSample (0, a + i); }
            const double db = 10.0 * std::log10 (best + 1.0e-12);
            std::cout << "  whole-channel playback vs performance, " << what << ": difference " << juce::String (db, 1) << " dB, level "
                      << juce::String (10.0 * std::log10 (ga / gb + 1.0e-12), 2) << " dB, " << lag << " samples apart" << std::endl;
            if (db > -30.0) problems << what << " plays back " << juce::String (db, 1) << " dB from the performance; ";
        };
        compare ("A alone at full fader", 5.0, 15.0);
        compare ("crossfading A to B", 21.0, 29.0);
        compare ("B alone at half fader", 33.0, 43.0);
        compare ("both, crossfader centred", 48.0, 58.0);
        return problems;
    }

    // Files made by one version and opened by another. ARRANGE_KEEP=<folder> keeps the
    // blocks-arrange take and saves its project with the mix it exports. The compat-open
    // scenario opens <folder>/<name>.stemdeck and exports it again. Both use only what
    // commit 9e6779b already had, so the same lines run in an older build.
    static bool keepProject (MainPluginEditor& e, const juce::File& dir, const juce::String& name, const juce::String& suffix = {})
    {
        if (suffix.isEmpty()) dir.getChildFile (name + ".stemdeck").replaceWithText (e.makeProjectState().toXmlString());
        bool done = false, ok = false;
        if (! e.exportArrangementMixdownTo (dir.getChildFile (name + suffix + ".wav"), 0.0, {}, [&] (const auto& r) { ok = r.ok; done = true; })) return false;
        for (int i = 0; i < 6000 && ! done; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        return ok;
    }
    static juce::String compatOpen (MainPluginEditor& e)
    {
        const juce::File dir (juce::SystemStats::getEnvironmentVariable ("ARRANGE_KEEP", {}));
        for (const juce::String name : { "untouched", "edited" })
        {
            const auto project = dir.getChildFile (name + ".stemdeck");
            if (! project.existsAsFile()) continue;
            e.restoreProjectState (juce::ValueTree::fromXml (project.loadFileAsString()), name, project);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (1500);
            if (! e.arrangementView.hasStemBlocks()) return name + " has no stem blocks";
            if (! keepProject (e, dir, name, "-opened")) return name + " did not export";
        }
        return {};
    }

#include "arrange_edits_contract.h"

    // blocks-arrange: perform two generated tracks, switch vocals over, fade one out, let
    // the take split into stems, then drive the Arrange screen's own buttons and check
    // the clips. Returns an empty string, or what went wrong.
    static juce::String blocksArrange (MainPluginProcessor& proc, MainPluginEditor& e)
    {
        const auto kept = juce::SystemStats::getEnvironmentVariable ("ARRANGE_KEEP", {});    // see compatOpen
        const auto dir = kept.isNotEmpty() ? juce::File (kept)
                                           : juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-blocks-arrange", "", false);
        dir.createDirectory();
        const DeleteOnExit cleanup { kept.isNotEmpty() ? juce::File() : dir };
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto set = [&] (const juce::String& id, float v) { if (auto* q = proc.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        const char* titles[] { "Night Ferry", "Glass Harbour" };
        for (int d = 0; d < 2; ++d)
        {
            constexpr double rate = 24000.0, beat = 0.5; const int n = (int) (rate * 150.0);
            std::array<juce::AudioBuffer<float>, 4> stems; juce::AudioBuffer<float> mix (2, n); mix.clear();
            std::array<juce::File, 4> files;
            for (int s = 0; s < 4; ++s)
            {
                auto& b = stems[(size_t) s]; b.setSize (2, n);
                juce::Random random (d * 10 + s);
                std::array<float, 64> phrase; for (auto& v : phrase) v = 0.25f + 0.75f * random.nextFloat();
                for (int i = 0; i < n; ++i)
                {
                    const double t = i / rate, x = t * juce::MathConstants<double>::twoPi, ph = std::fmod (t, beat) / beat;
                    const float g = phrase[(size_t) ((int) (t / 4.0) % 64)];
                    float v = 0.0f;
                    if (s == 0) v = std::fmod (t, 32.0) < 8.0 ? 0.0f : (float) (0.5 * g * std::abs (std::sin (x * 0.31)) * std::sin (x * 520.0 * (1 + d * 0.1)));
                    if (s == 1) v = (float) ((std::fmod (t, 48.0) > 40.0 ? 0.05 : 0.8) * std::exp (-ph * 9.0) * std::sin (x * 110.0 * (2.0 - ph)));
                    if (s == 2) v = (float) (0.5 * g * (0.5 + 0.5 * std::sin (x * 0.125)) * std::sin (x * 55.0));
                    if (s == 3) v = (float) (0.3 * (0.5 + 0.5 * g) * std::sin (x * 330.0 * (1 + d * 0.05)));
                    b.setSample (0, i, v * 0.5f); b.setSample (1, i, v * 0.5f);
                }
                for (int c = 0; c < 2; ++c) mix.addFrom (c, 0, b, c, 0, n);
            }
            auto write = [&] (const juce::File& f, const juce::AudioBuffer<float>& b)
            {
                f.deleteFile(); std::unique_ptr<juce::OutputStream> os (f.createOutputStream()); juce::WavAudioFormat wav;
                if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (rate).withNumChannels (2).withBitsPerSample (16))) w->writeFromAudioSampleBuffer (b, 0, n);
            };
            const auto track = dir.getChildFile (juce::String (titles[d]) + ".wav");
            write (track, mix);
            proc.loadDeckFileAsync (d, track, {});
            for (int i = 0; i < 300 && proc.getDeckPath (d) != track.getFullPathName(); ++i) pump (20);
            for (int s = 0; s < 4; ++s)
            {
                files[(size_t) s] = dir.getChildFile (juce::String (titles[d]) + "-" + juce::String (s) + ".wav");
                write (files[(size_t) s], stems[(size_t) s]);
                proc.loadDeckStemFileAsync (d, stemdeck::stemprint::kPlayerLane[(size_t) s], files[(size_t) s], {});
            }
            for (int i = 0; i < 300; ++i)
            {
                bool ready = true;
                for (const int lane : stemdeck::stemprint::kPlayerLane) ready = ready && proc.getDeckStemPath (d, lane).isNotEmpty();
                if (ready) break;
                pump (20);
            }
            set (juce::String (d == 0 ? "deckA" : "deckB") + "StemFullGain", 0.0f);
            set (juce::String (d == 0 ? "deckA" : "deckB") + "Play", 0.0f);
        }
        set ("beatSync", 0.0f); set ("masterBpm", 120.0f);
        pump (200);
        proc.setNonRealtime (true);
        if (! proc.beginMasterRecording (dir.getChildFile ("take.wav"))) return "recording did not start";
        {
            juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
            const auto stem = [] (int display) { return stemdeck::blocks::kDisplayToProcessorStem[(size_t) display]; };
            const int total = (int) (200.0 * 48000.0 / 512.0);
            for (int blk = 0; blk < total; ++blk)
            {
                const double t = blk * 512.0 / 48000.0; const auto now = [&] (double when) { return t >= when && t - 512.0 / 48000.0 < when; };
                if (now (0.0))  set ("deckAPlay", 1.0f);
                if (now (64.0)) { proc.setStemMutedDispatched (1, stem (0), true); proc.setStemMutedDispatched (1, stem (2), true); set ("deckBFader", 0.0f); set ("deckBPlay", 1.0f); }
                if (t >= 64.0 && t <= 80.0) set ("deckBFader", (float) ((t - 64.0) / 16.0));
                if (now (72.0)) { proc.setStemMutedDispatched (0, stem (2), true); proc.setStemMutedDispatched (1, stem (2), false); }
                if (now (80.0)) { proc.setStemMutedDispatched (0, stem (0), true); proc.setStemMutedDispatched (1, stem (0), false); }
                if (t >= 80.0 && t <= 96.0) set ("deckAFader", (float) (1.0 - (t - 80.0) / 16.0));
                if (now (97.0)) set ("deckAPlay", 0.0f);
                audio.clear(); proc.processBlock (audio, midi);
                if (blk % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (3); }   // let the disk writer keep up
            }
            if (proc.getRecorderDroppedBlockCount() > 0) return "the recording dropped blocks";
            proc.stopMasterRecording();
        }
        proc.setNonRealtime (false);
        loadLastTake (e);
        e.selectPrimarySurface (MainPluginEditor::PrimarySurface::arranger);
        const auto master = e.arrangementView.getTakeMaster();
        // Printing is low priority by design, so a busy machine can take minutes.
        for (int i = 0; i < 6000 && proc.getStemPrintStatus (master) != nullptr
                        && proc.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (50);
        pump (600);
        auto& view = e.arrangementView;
        auto& board = e.blocksArrange;
        if (! board.isVisible()) return "the Blocks arrange screen is not showing";
        if (view.isVisible()) return "the full timeline is showing over it";
        if (! view.hasStemBlocks())
        {
            const auto* status = proc.getStemPrintStatus (master);
            return "the take was not switched to stems: " + (status == nullptr ? juce::String ("no print was started")
                : status->state == MainPluginProcessor::StemPrintState::printing ? "still printing at " + juce::String (status->progress * 100.0f, 0) + "%"
                : status->state == MainPluginProcessor::StemPrintState::failed ? "printing failed, " + status->message : juce::String ("printed, but not applied"));
        }
        if (board.getModel().rows.size() != 4)
        {
            juce::String names;
            for (const auto& row : board.getModel().rows) names << " [" << row.name << " x" << (int) row.blocks.size() << "]";
            return "expected four rows, got" + names;
        }
        const int lane = board.getModel().rows[0].lane;
        if (view.getClips()[(size_t) lane].size() != 2) return "expected two vocal blocks";
        auto* block = board.blockComponent (lane, 0);
        if (block == nullptr || ! block->isVisible()) return "the first vocal block is not on screen";
        board.callbacks.onSelect (lane, 0);
        auto press = [&] (const juce::String& text) -> bool       // by label, or by ID: Undo names its step
        {
            for (auto* c : board.getChildren())
                if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && (b->getButtonText() == text || b->getComponentID() == "arrange-" + text.toLowerCase()) && b->isVisible() && b->isEnabled())
                { b->triggerClick(); pump (300); return true; }
            return false;
        };
        // Nothing edited yet, so the blocks must play back as the mix that was performed.
        {
            juce::AudioFormatManager formats; formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (master));
            if (reader == nullptr) return "the take's master file cannot be read";
            juce::AudioBuffer<float> live (2, (int) reader->lengthInSamples), again (2, live.getNumSamples());
            reader->read (&live, 0, live.getNumSamples(), 0, true, true); again.clear();
            set ("deckAPlay", 0.0f); set ("deckBPlay", 0.0f); set ("deckAFader", 1.0f); set ("deckBFader", 1.0f);
            proc.setNonRealtime (true);
            juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
            for (int i = 0; i < 100; ++i) { audio.clear(); proc.processBlock (audio, midi); }
            e.startArrangementPlayback();
            pump (800);
            int at = 0;
            for (int blk = 0; blk < 30000 && at + 512 <= again.getNumSamples(); ++blk)
            {
                const bool playing = proc.isArrangementPlaying();
                audio.clear(); proc.processBlock (audio, midi);
                if (playing) { for (int c = 0; c < 2; ++c) again.copyFrom (c, at, audio, c, 0, 512); at += 512; }
                if (blk % 16 == 15) pump (3);
            }
            proc.stopArrangement(); proc.setNonRealtime (false); pump (50);
            const auto compare = [&] (const char* what, double from, double to) -> double
            {
                const int a = (int) (from * 48000.0), n = (int) ((to - from) * 48000.0);
                double best = 1.0e9; int lag = 0;
                for (int d = -2048; d <= 2048; ++d)
                {
                    double err = 0.0, ref = 1.0e-12;
                    for (int i = 0; i < n; i += 37) { const double x = live.getSample (0, a + i), y = again.getSample (0, a + i + d); err += (x - y) * (x - y); ref += x * x; }
                    if (err / ref < best) { best = err / ref; lag = d; }
                }
                const double db = 10.0 * std::log10 (best + 1.0e-12);
                std::cout << "  playback vs performance, " << what << ": difference " << db << " dB, " << lag << " samples apart" << std::endl;
                return db;
            };
            if (juce::SystemStats::getEnvironmentVariable ("BLOCKS_DUMP", {}).isNotEmpty())
                for (auto [name, buf] : { std::make_pair ("live", &live), std::make_pair ("again", &again) })
                {
                    const auto f = juce::File (juce::SystemStats::getEnvironmentVariable ("BLOCKS_DUMP", {})).getChildFile (juce::String (name) + ".wav"); f.deleteFile();
                    std::unique_ptr<juce::OutputStream> os (f.createOutputStream()); juce::WavAudioFormat wav;
                    if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (48000.0).withNumChannels (2).withBitsPerSample (24))) w->writeFromAudioSampleBuffer (*buf, 0, buf->getNumSamples());
                }
            if (at < (int) (190.0 * 48000.0)) return "the arrangement stopped early, after " + juce::String (at / 48000.0) + " s";
            const double solo = compare ("one track", 20.0, 40.0), blend = compare ("in the blend", 68.0, 96.0), after = compare ("after it", 110.0, 130.0);
            if (solo > -30.0 || blend > -30.0 || after > -30.0) return "the blocks do not play back as performed";
        }
        if (kept.isNotEmpty()) keepProject (e, dir, "untouched");
        if (const auto problem = arrangeEdits (proc, e, dir, lane); problem.isNotEmpty()) return problem;
        board.callbacks.onSelect (lane, 0);
        const auto a0 = view.getClips()[(size_t) lane][0], b0 = view.getClips()[(size_t) lane][1];
        if (! press ("8 bars longer")) return "no working '8 bars longer' button";
        const auto a1 = view.getClips()[(size_t) lane][0], b1 = view.getClips()[(size_t) lane][1];
        if (std::abs (a1.timelineEndSeconds() - a0.timelineEndSeconds() - 16.0) > 0.01) return "8 bars at 120 BPM should be 16 s, moved " + juce::String (a1.timelineEndSeconds() - a0.timelineEndSeconds());
        if (std::abs (b1.timelineStartSeconds - b0.timelineStartSeconds - 16.0) > 0.01) return "the next vocal did not follow";
        if (std::abs ((b1.timelineStartSeconds - b1.trimStartSeconds) - (b0.timelineStartSeconds - b0.trimStartSeconds)) > 1.0e-6) return "the next vocal slipped against its own track";
        if (! press ("Undo")) return "no working Undo button";
        if (std::abs (view.getClips()[(size_t) lane][0].timelineEndSeconds() - a0.timelineEndSeconds()) > 1.0e-6) return "undo did not put the end back";
        if (! press ("Fade the end") || view.getClips()[(size_t) lane][0].fadeOutSeconds < 7.9) return "the end did not fade";
        if (! press ("Cut the end") || view.getClips()[(size_t) lane][0].fadeOutSeconds > 0.1) return "the fade did not come off";
        board.callbacks.onSeek (70.0);
        pump (100);
        if (! press ("Give to B now") || std::abs (view.getClips()[(size_t) lane][1].timelineStartSeconds - 70.0) > 0.01
            || std::abs (view.getClips()[(size_t) lane][0].timelineEndSeconds() - 70.0) > 0.01) return "the vocal was not handed over at the red line";
        press ("Undo"); press ("Undo"); press ("Undo");
        // A save and reload keeps the blocks and what they play.
        const auto before = view.automationForClip (lane, view.getClips()[(size_t) lane][0]);
        view.fromState (view.toState());
        const auto after = view.automationForClip (lane, view.getClips()[(size_t) lane][0]);
        if (! view.hasStemBlocks() || before.gain.size() != after.gain.size()) return "saving lost the stem blocks";
        board.callbacks.onSelect (lane, 0);
        if (! press ("8 bars longer")) return "the block cannot be edited after reloading";
        // Nothing on the bar may overlap or leave the window.
        juce::Array<juce::Rectangle<int>> placed;
        for (auto* c : board.getChildren())
            if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->isVisible())
            {
                if (! board.getLocalBounds().contains (b->getBounds())) return b->getButtonText() + " is outside the window";
                for (const auto& other : placed) if (other.intersects (b->getBounds())) return b->getButtonText() + " overlaps another control";
                placed.add (b->getBounds());
            }
        board.callbacks.onSeek (88.0);
        pump (100);
        e.createComponentSnapshot (e.getLocalBounds());     // JUCE lets a clicked button go only after it was painted
        pump (400);
        // MENU_PICS=<folder>: the pop-ups nobody sees in a normal render.
        if (const auto pics = juce::SystemStats::getEnvironmentVariable ("MENU_PICS", {}); pics.isNotEmpty())
        {
            const auto save = [&] (juce::Component& c, const char* name)
            {
                const auto file = juce::File (pics).getChildFile (juce::String (name) + ".png"); file.deleteFile();
                juce::FileOutputStream os (file); juce::PNGImageFormat png;
                png.writeImageToStream (c.createComponentSnapshot (c.getLocalBounds(), true, 2.0f), os);
            };
            const auto popUp = [&] (const char* name)            // the newest window that is not the editor's
            {
                auto& desktop = juce::Desktop::getInstance();
                bool found = false;
                for (int i = desktop.getNumComponents(); --i >= 0 && ! found;)
                    if (auto* c = desktop.getComponent (i); c != e.getTopLevelComponent()) { save (*c, name); found = true; }
                std::cout << "  menu " << name << (found ? " drawn" : " NOT FOUND") << std::endl;
                juce::PopupMenu::dismissAllActiveMenus(); pump (50);
            };
            std::function<juce::Button* (juce::Component&, const juce::String&)> find = [&] (juce::Component& c, const juce::String& words) -> juce::Button*
            {
                if (auto* b = dynamic_cast<juce::Button*> (&c); b != nullptr && b->getTitle().contains (words)) return b;
                for (auto* child : c.getChildren()) if (auto* b = find (*child, words)) return b;
                return nullptr;
            };
            if (auto* b = find (board, "mute, delete")) { if (b->onClick) b->onClick(); popUp ("row-menu"); }
            { juce::PopupMenu m, sub; m.addSectionHeader ("Every kind of row"); m.addItem (1, "Plain"); m.addItem (2, "Ticked", true, true); m.addItem (3, "Cannot be picked", false);
              m.addSeparator(); sub.addItem (9, "Inside"); m.addSubMenu ("More of them", sub);
              stemdeck::inBlocksLook (m).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&board), [] (int) {}); popUp ("all-kinds"); }
            {
                stemdeck::blocks::LineUpButton line;
                line.set ({ stemdeck::blocks::BeatMatch::State::unsteady, "B's beat isn't steady, so it plays to a straight line" }, "B");
                line.setOpaque (false);
                struct Bar : juce::Component { void paint (juce::Graphics& g) override { g.fillAll (stemdeck::tokens::c (stemdeck::tokens::barFace)); } } bar;
                for (const auto& [width, name] : { std::pair<int, const char*> { 190, "unsteady-narrow" }, { 420, "unsteady-wide" } })
                { bar.setSize (width + 20, 40); line.setBounds (10, 8, width, 24); bar.addAndMakeVisible (line); save (bar, name); }
            }
            e.showExportCenter(); pump (400);
            e.showExportResult ("Wrote Friday set.wav. -14.0 LUFS, -1.1 dBTP.", false, dir.getChildFile ("Friday set.wav")); pump (300);
            save (e, "export-finished");
        }
        return {};
    }
};

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;

    const int W = argc >= 3 ? juce::String (argv[2]).getIntValue() : 1680;
    const int H = argc >= 4 ? juce::String (argv[3]).getIntValue() : 1050;

    MainPluginProcessor proc;
    proc.prepareToPlay (48000.0, 512);
    const auto scenario = argc >= 11 ? juce::String (argv[10]).toLowerCase()
                                     : juce::String();

    // Optional 4th arg: channel count to render (exercises add/remove live).
    if (argc >= 5)
    {
        const int want = juce::String (argv[4]).getIntValue();
        while (proc.getNumChannels() > want && proc.removeChannel (proc.getNumChannels() - 1)) {}
        while (proc.getNumChannels() < want && proc.addChannel() >= 0) {}
    }

    // Optional 5th arg: 1 adds typed channels after the decks. 2 deliberately
    // interleaves a removed/re-added TrackDeck with typed channels, reproducing
    // restored sessions where list index no longer equals permanent deck slot.
    const int typedMode = argc >= 6 ? juce::String (argv[5]).getIntValue() : 0;
    if (typedMode == 1)
    {
        proc.addChannel (ChannelType::input);
        proc.addChannel (ChannelType::midiInstrument);
    }
    else if (typedMode == 2)
    {
        if (proc.getNumChannels() > 2)
            proc.removeChannel (2);
        proc.addChannel (ChannelType::input);
        proc.addChannel (ChannelType::trackDeck);
        proc.addChannel (ChannelType::midiInstrument);
    }

    if (scenario == "focus-source-tone" || scenario == "focus-source-fx")
        for (int channel = 0; channel < proc.getNumChannels(); ++channel)
            if (proc.getChannelType (channel) != ChannelType::trackDeck)
            {
                proc.setChannelEditorPage (channel,
                    scenario == "focus-source-tone" ? 1 : 2);
                break;
            }

    // Optional 7th arg: write a short WAV and load it into deck 0, so the gate covers
    // the LOADED deck (WaveformRegion's vertical stem columns). Every render before
    // this one photographed an EMPTY deck, so the entire loaded layout — the part the
    // reference's §2 is about — was never actually looked at.
    juce::File tempWav;
    if (argc >= 8 && juce::String (argv[7]).getIntValue() != 0)
    {
        tempWav = juce::File::getSpecialLocation (juce::File::tempDirectory)
                      .getChildFile ("stemdeck-render-src.wav");
        const int sr = 44100, secs = 8;
        juce::AudioBuffer<float> buf (2, sr * secs);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < buf.getNumSamples(); ++i)
            {
                const float t = (float) i / (float) sr;
                // Deterministic: a 2 Hz amplitude pulse over a tone, so the drawn
                // envelope has visible structure without needing Random.
                const float env = 0.35f + 0.45f * std::abs (std::sin (t * juce::MathConstants<float>::pi * 2.0f));
                buf.setSample (ch, i, env * std::sin (t * 220.0f * juce::MathConstants<float>::twoPi));
            }
        tempWav.deleteFile();
        juce::WavAudioFormat wav;
        if (std::unique_ptr<juce::OutputStream> os = tempWav.createOutputStream())
        {
            const auto options = juce::AudioFormatWriterOptions{}
                                     .withSampleRate (sr)
                                     .withNumChannels (2)
                                     .withBitsPerSample (16);
            if (auto writer = wav.createWriterFor (os, options))
                writer->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
        }
        if (scenario == "blocks" || scenario == "blocks-grid" || scenario == "channel" || scenario == "mixer")
        {
            // Tracks with a beat and a chord, or tempo, key and beat have nothing to
            // show. Four kicks to the bar, a clap on 2 and 4, hats between.
            auto groove = [&] (const char* name, double bpm, std::array<double, 3> chord)
            {
                juce::AudioBuffer<float> track (2, sr * 24);
                juce::Random random (7);
                const double beat = 60.0 / bpm;
                for (int i = 0; i < track.getNumSamples(); ++i)
                {
                    const double t = (double) i / sr, pi2 = juce::MathConstants<double>::twoPi;
                    const int count = (int) (t / beat);
                    const double in = t - count * beat, off = std::fmod (t + beat * 0.5, beat);
                    double s = 0.75 * std::exp (-in * 22.0) * std::sin (pi2 * (52.0 * in + 4.0 * (1.0 - std::exp (-in * 40.0))));
                    if (count % 2 == 1) s += 0.22 * std::exp (-in * 30.0) * (random.nextDouble() * 2.0 - 1.0);
                    s += 0.07 * std::exp (-off * 70.0) * (random.nextDouble() * 2.0 - 1.0);
                    for (const double hz : chord) s += (count % 4 == 0 ? 0.11 : 0.07) * std::sin (pi2 * hz * t);
                    for (int ch = 0; ch < 2; ++ch) track.setSample (ch, i, (float) juce::jlimit (-1.0, 1.0, s));
                }
                const auto file = tempWav.getSiblingFile (name);
                file.deleteFile();
                if (std::unique_ptr<juce::OutputStream> os = file.createOutputStream())
                    if (auto writer = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
                        writer->writeFromAudioSampleBuffer (track, 0, track.getNumSamples());
                return file;
            };
            proc.loadDeckFileAsync (0, groove ("Night Ferry.wav", 120.0, { 220.0, 261.63, 329.63 }));      // A minor, 8A
            proc.loadDeckFileAsync (1, groove ("Slow Glass.wav", 126.0, { 233.08, 293.66, 349.23 }));       // B flat major, 6B
        }
        else
            proc.loadDeckFileAsync (0, tempWav);
        if (scenario == "focus-c")
        {
            // Regression for the live bug where widening C left parent-painted
            // deck frames at every intermediate position. Three loaded channels
            // plus five idle targets reproduces the exact width allocation.
            proc.loadDeckFileAsync (1, tempWav);
            proc.loadDeckFileAsync (2, tempWav);
        }
    }

    // Optional 9th arg: put the real recorder/dispatcher into the rolling state so
    // the persistent red HUD and writing badges can be visually gated.
    juce::File tempRecording;
    if (argc >= 10 && juce::String (argv[9]).getIntValue() != 0)
    {
        tempRecording = juce::File::getSpecialLocation (juce::File::tempDirectory)
                            .getChildFile ("stemdeck-editor-render-take.wav");
        // The recorder refuses to overwrite a non-empty file, and a take writes
        // sidecars (-mic, -send-return, -deck-*). Deleting only the main file
        // left the previous run's sidecars in place, so every run after the
        // first silently photographed the NOT-recording state.
        for (const auto& stale : tempRecording.getParentDirectory().findChildFiles (
                 juce::File::findFiles, false, tempRecording.getFileNameWithoutExtension() + "*.wav"))
            stale.deleteFile();
        if (! proc.beginMasterRecording (tempRecording))
        {
            std::cerr << "recording did not start; refusing to render a recording gate without it\n";
            return 3;
        }
    }

    // Session surface with a populated grid (needs the loaded-track arg).
    if (scenario == "session-clips" && tempWav.existsAsFile())
    {
        const char* names[] = { "Intro", "Groove", "Break", "Drop", "Outro" };
        const double starts[] = { 0.0, 4.0, 8.0, 12.0, 0.0 };
        for (int s = 0; s < 5; ++s)
        {
            MainPluginProcessor::SessionClip clip;
            clip.path = tempWav.getFullPathName();
            clip.name = juce::String (juce::CharPointer_UTF8 ("Render \xc2\xb7 ")) + names[s];
            clip.startBeat = starts[s];
            clip.lengthBeats = s == 3 ? 8.0 : 16.0;
            clip.loop = s != 4;
            proc.setSessionClip (0, s, clip);
        }
        proc.setSessionSceneName (0, "Intro");
        proc.setSessionSceneName (3, "Drop");
    }

    // keep: always-on capture, on as it is in the app. keep-perform photographs Perform
    // after the button was pressed, keep-arrange what landed in Arrange.
    const bool keeps = scenario.startsWith ("keep");
    if (keeps) proc.setRollingCaptureEnabled (true);
    std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
    if (ed == nullptr) { std::cerr << "no editor\n"; return 1; }
    ed->setSize (W, H);

    // The default render gates the simple performance surface. "tools" also
    // opens progressive disclosure so the professional controls cannot silently
    // become unreachable while simplifying the primary UI.
    if (scenario == "tools")
        for (int child = 0; child < ed->getNumChildComponents(); ++child)
            if (auto* button = dynamic_cast<juce::Button*> (ed->getChildComponent (child));
                button != nullptr && button->getButtonText() == "Tools")
            {
                button->triggerClick();
                break;
            }

    if (scenario == "master-output")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
            mpe->setMasterDetailVisible (true, true);

    // Optional 6th arg: select this segmented tab (0=CUE 1=LOOP 2=FX 3=SYNC 4=SRC) on
    // every deck, so each tab's panel can be photographed. Without this the gate only
    // ever sees CUE and a cropped LOOP/SYNC panel would ship unnoticed.
    if (argc >= 7)
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            const int tab = juce::String (argv[6]).getIntValue();
            for (int d = 0; d < proc.getNumTrackDecks(); ++d)
                mpe->selectDeckToolTab (d, tab);
        }

    // Optional 8th arg: primary surface name. The prior gate photographed only
    // PERFORM, leaving the other top-level destinations visually untested.
    if (argc >= 9)
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            const auto surface = juce::String (argv[8]).toLowerCase();
            using S = MainPluginEditor::PrimarySurface;
            mpe->selectPrimarySurface (surface == "library"  ? S::library
                                     : surface == "mixer"    ? S::mixer
                                     : surface == "arranger" ? S::arranger
                                     : surface == "files"    ? S::files
                                     : surface == "session"  ? S::session
                                                              : S::perform);
            if (scenario == "surface-stress")
            {
                // Regression for opposing fade/layout callbacks: rapid real-world
                // navigation must still end with one uncontested primary surface.
                mpe->selectPrimarySurface (S::perform);
                mpe->selectPrimarySurface (S::arranger);
                mpe->selectPrimarySurface (S::perform);
                mpe->selectPrimarySurface (S::arranger);
            }
            if (surface == "focus" || surface == "focus-exit")
                mpe->keyPressed (juce::KeyPress ('F'));
        }

    // One message pass so async layout / initial timers settle before we paint.
    juce::MessageManager::getInstance()->runDispatchLoopUntil (tempWav.existsAsFile() ? 2500 : 200);
    // Analysis takes as long as the machine lets it; a fixed wait tested the machine.
    if (scenario == "blocks" || scenario == "blocks-grid" || scenario == "channel" || scenario == "mixer")
        for (int tries = 0; tries < 240 && (proc.getDeckBeatGridLines (0).empty() || proc.getDeckBeatGridLines (1).empty()); ++tries)
            juce::MessageManager::getInstance()->runDispatchLoopUntil (250);
    if (scenario == "blocks" || scenario == "blocks-grid" || scenario == "channel" || scenario == "mixer")
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil (700);
        for (int d = 0; d < 2; ++d)
        {
            const auto a = proc.getDeckActiveAnalysis (d);
            std::cerr << "analysis " << d << ": " << a.detectedBpm << " BPM, " << a.beatGridSamples.size() << " beats, "
                      << proc.getDeckBeatGridLines (d).size() << " grid lines, version " << a.analysisVersion << "\n";
        }
    }

    // library-details, library-rules, library-copies: with SONGBOARD_LIBRARY_DIR set to
    // a folder filled by `StemDeckLibraryStore --demo`.
    if (scenario.startsWith ("library-"))
        for (auto* child : ed->getChildren())
            if (auto* library = dynamic_cast<MusicLibraryView*> (child))
            {
                for (int i = 0; i < 200 && ! library->isWorkIdle(); ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
                if (scenario == "library-rules" && library->showCrate ("Warm up")) library->editSmartCrate();
                if (scenario == "library-copies") library->showFilter (MusicLibraryView::duplicates);
                library->selectShownRow (0);
                juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
            }

    // session-take[-drag|-extend]: perform A, B (cut on the bar), stop, relaunch
    // A, then the channel's Play button, from the Session grid while capturing;
    // load the take exactly as the app does after stop, and show the Arranger.
    // Needs the loaded-deck arg. -drag photographs the "Drop loop" region dragged
    // half a cycle into the stopped stretch; -extend after release wrote it.
    if (scenario.startsWith ("session-take") && tempWav.existsAsFile())
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            MainPluginProcessor::SessionClip a; a.name = "Intro loop"; a.path = tempWav.getFullPathName();
            a.startBeat = 0.0; a.lengthBeats = 4.0; a.loop = true;
            auto b = a; b.name = "Drop loop"; b.startBeat = 4.0;
            proc.setSessionClip (0, 0, a);
            proc.setSessionClip (0, 1, b);
            const auto takeDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                     .getNonexistentChildFile ("stemdeck-render-session-take", "", false);
            takeDir.createDirectory();
            const StemDeckArrangementTestAccess::DeleteOnExit cleanup { takeDir };
            proc.setNonRealtime (true);
            if (proc.beginMasterRecording (takeDir.getChildFile ("take.wav")))
            {
                juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
                for (int blk = 0; blk < 900; ++blk)
                {
                    if (blk == 10)  proc.launchSessionClip (0, 0);
                    if (blk == 200) proc.launchSessionClip (0, 1);
                    if (blk == 420) proc.stopSessionChannel (0);
                    if (blk == 680) proc.launchSessionClip (0, 0);
                    if (blk == 800)
                        if (auto* play = proc.parameters().getParameter ("deckAPlay")) play->setValueNotifyingHost (1.0f);
                    audio.clear(); proc.processBlock (audio, midi);
                    if (blk % 64 == 63) proc.serviceDeferredActions();
                }
                proc.stopMasterRecording();
                if (auto* play = proc.parameters().getParameter ("deckAPlay")) play->setValueNotifyingHost (0.0f);
            }
            proc.setNonRealtime (false);
            StemDeckArrangementTestAccess::loadLastTake (*mpe);
            mpe->selectPrimarySurface (MainPluginEditor::PrimarySurface::arranger);
            if (! scenario.endsWith ("-blocks")) StemDeckArrangementTestAccess::showTimeline (*mpe);
            if (scenario == "session-take-drag" || scenario == "session-take-extend")
                std::cout << "loop extension "
                          << (StemDeckArrangementTestAccess::extendLoop (*mpe, 1, 0.5, scenario == "session-take-extend") ? "ok" : "FAILED")
                          << std::endl;
            juce::MessageManager::getInstance()->runDispatchLoopUntil (600);
        }

    if (keeps && tempWav.existsAsFile())
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                 .getNonexistentChildFile ("stemdeck-render-keep", "", false);
            dir.createDirectory();
            const StemDeckArrangementTestAccess::DeleteOnExit cleanup { dir };
            proc.setNonRealtime (true);
            if (auto* play = proc.parameters().getParameter ("deckAPlay")) play->setValueNotifyingHost (1.0f);
            juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
            for (int blk = 0; blk < 700; ++blk)     // 7.5 s
            {
                audio.clear(); proc.processBlock (audio, midi);
                if (blk % 3 == 2) proc.serviceDeferredActions();
            }
            juce::MessageManager::getInstance()->runDispatchLoopUntil (600);   // the editor's timer turns the button on
            const auto problem = StemDeckArrangementTestAccess::pressKeep (*mpe, dir);
            if (problem.isNotEmpty()) { std::cerr << "KEEP FAILED: " << problem << std::endl; failExit(); }
            std::cout << "KEEP_BUTTON_OK" << std::endl;
            auto printing = [&proc] { const auto* st = proc.getStemPrintStatus (proc.getMasterRecordingTarget());
                                      return st != nullptr && st->state == MainPluginProcessor::StemPrintState::printing; };
            for (int i = 0; i < 200 && printing(); ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
            proc.setNonRealtime (false);
            mpe->selectPrimarySurface (scenario == "keep-arrange" ? MainPluginEditor::PrimarySurface::arranger : MainPluginEditor::PrimarySurface::perform);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (900);
        }

    if (scenario == "channel-arrange")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
            if (const auto problem = StemDeckArrangementTestAccess::channelArrange (proc, *mpe); problem.isNotEmpty())
            {
                std::cerr << "Channel arrange: " << problem << std::endl;
                failExit();
            }

    if (scenario == "compat-open")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
            if (const auto problem = StemDeckArrangementTestAccess::compatOpen (*mpe); problem.isNotEmpty())
            {
                std::cerr << "Opening a kept project: " << problem << std::endl;
                failExit();
            }

    if (scenario == "blocks-arrange")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
            if (const auto problem = StemDeckArrangementTestAccess::blocksArrange (proc, *mpe); problem.isNotEmpty())
            {
                std::cerr << "Blocks arrange: " << problem << std::endl;
                failExit();
            }

    if (scenario == "focus-c")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            int stripIndex = 0;
            for (int child = 0; child < mpe->getNumChildComponents(); ++child)
                if (auto* strip = dynamic_cast<stemdeck::DeckStrip*> (mpe->getChildComponent (child)))
                {
                    if (stripIndex++ == 2 && strip->callbacks.onRequestFocus)
                    {
                        strip->callbacks.onRequestFocus();
                        break;
                    }
                }
            // Exercise every eased geometry frame, including the final snap.
            juce::MessageManager::getInstance()->runDispatchLoopUntil (500);
        }

    if (scenario.startsWith ("focus-source"))
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            // Typed channels normally enter as compact monitors while an existing
            // deck retains focus. Promote the first one so CI photographs the real
            // source editor (workflow tabs, meter, routing and FX affordance), not
            // merely its collapsed strip.
            for (int child = 0; child < mpe->getNumChildComponents(); ++child)
                if (auto* strip = dynamic_cast<stemdeck::ChannelStrip*> (
                        mpe->getChildComponent (child)); strip != nullptr)
                {
                    if (strip->onRequestFocus)
                        strip->onRequestFocus();
                    for (int c = 0; c < proc.getNumChannels(); ++c)     // the board's "More"
                        if (proc.getChannelType (c) != ChannelType::trackDeck) { mpe->showChannelTools (c); break; }
                    break;
                }
            juce::MessageManager::getInstance()->runDispatchLoopUntil (500);
        }

    // Perform opens on the Blocks board. The scenarios below photograph or gate one
    // channel's own page, so they open it the way the board's "More" button does.
    if (scenario == "master-dock")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
            mpe->setMasterDetailVisible (true, false);
    if (scenario == "detail")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            mpe->showChannelTools (0);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (500);
        }
    // source-input / source-midi: the Blocks page for a mic or MIDI channel. Its controls
    // must reach the channel through the captured (dispatched) path, and nothing on it
    // may overlap, clip or be too small to hit. Needs typed channels (5th arg 1).
    if (scenario == "source-input" || scenario == "source-midi")
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            using Page = stemdeck::blocks::BlocksSourceView;
            auto fail = [] (const juce::String& why) { std::cerr << "Source page: " << why << "\n"; failExit(); };
            auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
            const auto wanted = scenario == "source-input" ? ChannelType::input : ChannelType::midiInstrument;
            int idx = -1;
            for (int c = 0; c < proc.getNumChannels() && idx < 0; ++c) if (proc.getChannelType (c) == wanted) idx = c;
            if (idx < 0) fail ("no such channel; run with typed channels");
            mpe->showChannelTools (idx);
            pump (500);
            auto* page = dynamic_cast<Page*> (ed->findChildWithID ("blocks-source"));
            if (page == nullptr || ! page->isVisible()) fail ("not shown");
            for (int i = 0; i < page->getNumChildComponents(); ++i)
            {
                auto* c = page->getChildComponent (i);
                if (! c->isVisible()) continue;
                if (c->getHeight() < 28 || c->getWidth() < 44 || ! page->getLocalBounds().contains (c->getBounds()))
                    fail (c->getTitle() + " is clipped or too small to hit");
                for (int j = i + 1; j < page->getNumChildComponents(); ++j)
                    if (page->getChildComponent (j)->isVisible() && c->getBounds().intersects (page->getChildComponent (j)->getBounds()))
                        fail (c->getTitle() + " overlaps " + page->getChildComponent (j)->getTitle());
            }
            // The old strip must not show through.
            for (int i = 0; i < ed->getNumChildComponents(); ++i)
                if (auto* strip = dynamic_cast<stemdeck::ChannelStrip*> (ed->getChildComponent (i)); strip != nullptr && strip->isVisible())
                    fail ("the old channel strip is still showing");
            const bool input = wanted == ChannelType::input;
            if (page->shows (Page::hear) != input || page->shows (Page::record) != input)
                fail ("input-only controls shown on the wrong channel type");
            if (! proc.beginMasterRecording (juce::File::createTempFile (".wav"))) fail ("could not start a take");
            const auto before = proc.dispatcher().recordedEventCount();
            page->tone (Page::low).setValue (0.25, juce::sendNotificationSync);
            page->tone (Page::filter).setValue (0.8, juce::sendNotificationSync);
            page->tone (Page::level).setValue (0.25, juce::sendNotificationSync);
            auto* body = proc.getChannelBody (idx);
            float low = 0, filt = 0, gain = 0;
            if (auto* in = dynamic_cast<InputBody*> (body)) { low = in->getLowDb(); filt = in->getFilter(); gain = in->getInputGain(); }
            if (auto* mi = dynamic_cast<MidiInstrumentBody*> (body)) { low = mi->getLowDb(); filt = mi->getFilter(); gain = mi->getGain(); }
            if (std::abs (low + 12.0f) > 0.1f) fail ("Low does nothing (" + juce::String (low) + " dB)");
            if (std::abs (filt - 0.8f) > 0.01f) fail ("Filter does nothing");
            if (std::abs (gain - 0.5f) > 0.01f) fail ("Level does nothing (" + juce::String (gain) + ")");
            if (input)
            {
                page->tone (Page::squash).setValue (0.5, juce::sendNotificationSync);
                if (auto* in = dynamic_cast<InputBody*> (body); in == nullptr || std::abs (in->getCompRatio() - 3.5f) > 0.01f) fail ("Squash does nothing");
                page->tone (Page::echo).setValue (0.3, juce::sendNotificationSync);
                if (auto* in = dynamic_cast<InputBody*> (body); in == nullptr || std::abs (in->getEchoMix() - 0.3f) > 0.01f) fail ("Echo does nothing");
                const bool armed = dynamic_cast<InputBody*> (body)->isRecordArmed();
                page->act (Page::record).triggerClick(); pump (100);
                if (dynamic_cast<InputBody*> (body)->isRecordArmed() == armed) fail ("Record does nothing");
            }
            page->act (Page::mute).triggerClick(); pump (100);
            if (! proc.isChannelMuted (idx) || ! page->act (Page::mute).getToggleState()) fail ("Mute does nothing");
            page->act (Page::mute).triggerClick(); pump (100);
            if (proc.dispatcher().recordedEventCount() < before + (input ? 6u : 3u)) fail ("changes were not captured in the take");
            proc.stopMasterRecording();
            pump (300);
        }

    // The "new grid" chip: the neural pass parks a newer grid while a channel plays.
    // Tapping it applies it; during a take the tap is refused and the bar says why.
    // The PNG is taken mid-take, with the chip and that sentence showing.
    if (scenario == "blocks-grid")
    {
        auto* board = dynamic_cast<stemdeck::blocks::BlocksPerformView*> (ed->findChildWithID ("blocks-perform"));
        auto fail = [] (const juce::String& why) { std::cerr << "Grid chip: " << why << "\n"; failExit(); };
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        if (board == nullptr || ! board->isVisible() || board->getModel().channels.size() != 2) fail ("board with two channels not shown");
        for (int d = 0; d < 2; ++d) proc.cancelDeckAiStems (d);
        // The groove files are the same bytes every run, so the cache already holds their
        // neural answer and nothing new would wait (the cache reuses the version). Load
        // a copy with bytes no earlier run wrote, so a newer grid really arrives.
        const auto stamp = juce::Time::currentTimeMillis();
        for (int d = 0; d < 2; ++d)
            {
                const auto src = juce::File (proc.getDeckPath (d));
                for (const auto& old : src.getParentDirectory().findChildFiles (juce::File::findFiles, false, src.getFileNameWithoutExtension() + "-grid*.wav"))
                    old.deleteFile();
                const auto copy = src.getSiblingFile (src.getFileNameWithoutExtension() + "-grid.wav");
                juce::AudioFormatManager fm; fm.registerBasicFormats();
                if (std::unique_ptr<juce::AudioFormatReader> r { fm.createReaderFor (src) })
                {
                    // A silent tail whose length comes from this run's clock: the gain step
                    // alone mostly rounds to the same 16-bit file as an earlier run's, and a
                    // file the cache already holds never waits (failed 2026-12-19).
                    const int tail = 1 + (int) (stamp % 200000);
                    juce::AudioBuffer<float> buf ((int) r->numChannels, (int) r->lengthInSamples + tail);
                    buf.clear();
                    r->read (&buf, 0, (int) r->lengthInSamples, 0, true, true);
                    buf.applyGain (0.99f - 0.00001f * (float) (stamp % 997));
                    juce::WavAudioFormat wav;
                    if (std::unique_ptr<juce::OutputStream> os = copy.createOutputStream())
                        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (r->sampleRate).withNumChannels ((int) r->numChannels).withBitsPerSample (16)))
                            w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
                }
                proc.loadDeckFileAsync (d, copy);
                for (int tries = 0; tries < 240 && juce::File (proc.getDeckPath (d)) != copy; ++tries) pump (50);
                proc.cancelDeckAiStems (d);
                if (auto* play = proc.parameters().getParameter (d == 0 ? "deckAPlay" : "deckBPlay")) play->setValueNotifyingHost (1.0f);
            }
        // Waits on the condition; the ceiling (10 min) is only for a machine that never gets there.
        for (int tries = 0; tries < 2400 && ! (proc.hasWaitingDeckAnalysis (0) && proc.hasWaitingDeckAnalysis (1)); ++tries)
        {
            pump (250);
            if (tries % 40 == 0)
                for (int d = 0; d < 2; ++d)
                    std::cerr << "  t=" << tries / 4 << "s channel " << d << ": refining " << proc.isDeckAnalysisRefining (d)
                              << ", waiting " << proc.hasWaitingDeckAnalysis (d) << ", playing "
                              << proc.parameters().getRawParameterValue (d == 0 ? "deckAPlay" : "deckBPlay")->load()
                              << ", version " << proc.getDeckActiveAnalysis (d).analysisVersion << ", " << proc.getDeckPath (d) << "\n";
        }
        if (! proc.hasWaitingDeckAnalysis (0) || ! proc.hasWaitingDeckAnalysis (1)) fail ("no new grid waited while the channels played");
        pump (400);
        for (int c = 0; c < 2; ++c)
        {
            auto* chip = board->gridChip (c);
            if (chip == nullptr || ! chip->isVisible() || chip->getWidth() < 60 || chip->getHeight() < 20
                || ! board->getLocalBounds().contains (chip->getBounds())) fail ("chip missing, tiny or clipped on channel " + juce::String (c));
            const auto r = board->readouts (c);
            for (juce::Component* other : { (juce::Component*) r.tempo, (juce::Component*) r.key, (juce::Component*) r.beats })
                if (other != nullptr && other->isVisible() && other->getBounds().intersects (chip->getBounds())) fail ("chip overlaps tempo, key or beat");
        }
        // Not in a take: the tap applies it, and the chip goes.
        const auto before = proc.getDeckAnalysisStamp (1);
        board->gridChip (1)->triggerClick(); pump (400);
        if (proc.hasWaitingDeckAnalysis (1) || proc.getDeckAnalysisStamp (1) == before) fail ("the tap did not apply the new grid");
        if (board->gridChip (1)->isVisible()) fail ("the chip stayed after its grid was applied");
        // In a take: refused, said in plain words, and still waiting.
        const auto take = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("stemdeck-grid-chip-take.wav");
        for (const auto& stale : take.getParentDirectory().findChildFiles (juce::File::findFiles, false, take.getFileNameWithoutExtension() + "*"))
            stale.deleteFile();
        if (! proc.beginMasterRecording (take)) fail ("the take did not start");
        pump (300);
        const auto held = proc.getDeckAnalysisStamp (0);
        board->gridChip (0)->triggerClick(); pump (300);
        if (! proc.hasWaitingDeckAnalysis (0) || proc.getDeckAnalysisStamp (0) != held) fail ("the tap changed the grid mid-take");
        if (! board->gridChip (0)->isVisible()) fail ("the chip went away mid-take");
        if (! board->barSentence().detail.contains ("take")) fail ("the refusal was not explained: " + board->barSentence().detail);
        std::cerr << "grid chip: applied on B, refused mid-take on A: \"" << board->barSentence().headline << ". "
                  << board->barSentence().detail << "\"\n";
    }

    // The board itself: real controls, driven by real clicks, checked against the
    // processor rather than against what was drawn.
    if (scenario == "blocks")
    {
        auto* board = dynamic_cast<stemdeck::blocks::BlocksPerformView*> (ed->findChildWithID ("blocks-perform"));
        auto fail = [] (const char* why) { std::cerr << "Blocks board: " << why << "\n"; failExit(); };
        if (board == nullptr || ! board->isVisible()) fail ("not shown");
        if (board->getModel().channels.size() != 2) fail ("expected two loaded channels");
        for (int channel = 0; channel < 2; ++channel)
            for (int stem = 0; stem < 4; ++stem)
            {
                auto* block = board->stemBlock (channel, stem);
                if (block == nullptr || ! block->isVisible() || block->getWidth() < 100 || block->getHeight() < 28
                    || ! board->getLocalBounds().contains (block->getBounds())) fail ("a stem block is missing, tiny or clipped");
                if (stem > 0 && board->stemBlock (channel, stem - 1)->getBottom() > block->getY()) fail ("stem blocks overlap");
            }
        auto press = [&] (int channel, int stem)
        { board->stemBlock (channel, stem)->triggerClick(); juce::MessageManager::getInstance()->runDispatchLoopUntil (120); };
        const int lane[] { 3, 0, 1, 2 };
        press (0, 1); press (0, 2);                  // A: vocals and other
        press (1, 0); press (1, 3);                  // B: drums and bass
        for (int stem = 0; stem < 4; ++stem)
        {
            const bool onA = stem == 0 || stem == 3;
            if (proc.isStemMuted (0, lane[stem]) == onA || proc.isStemMuted (1, lane[stem]) != onA) fail ("a click did not reach the processor");
            if (board->stemBlock (0, stem)->getToggleState() != onA) fail ("a block shows the wrong state");
        }
        for (const char* id : { "deckAPlay", "deckBPlay" })
            if (auto* play = proc.parameters().getParameter (id)) play->setValueNotifyingHost (1.0f);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (300);

        // Tempo, key, beat and crossfader: there, readable, and wired to the processor.
        auto value = [&] (const char* id) { return proc.parameters().getRawParameterValue (id)->load(); };
        auto settle = [] (int ms = 700) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto r = board->readouts (channel);
            juce::Component* row[] { r.tempo, r.key, r.beats };
            for (int i = 0; i < 3; ++i)
            {
                if (row[i] == nullptr || ! row[i]->isVisible() || row[i]->getWidth() < 44 || row[i]->getHeight() < 20
                    || ! board->getLocalBounds().contains (row[i]->getBounds())) fail ("tempo, key or beat is missing or clipped");
                if (i > 0 && row[i - 1]->getRight() > row[i]->getX()) fail ("tempo, key and beat overlap");
            }
            const auto& c = board->getModel().channels[(size_t) channel];
            const bool synced = value ("beatSync") > 0.5f && value (channel == 0 ? "deckASync" : "deckBSync") > 0.5f;
            if (c.bpm <= 1.0 || (synced && std::abs (c.bpm - value ("masterBpm")) > 0.05)) fail ("the tempo shown is not the tempo played");
            std::cerr << "channel " << c.mix.letter << ": " << c.bpm << " BPM (track " << c.trackBpm << "), key " << c.key
                      << ", beats " << (c.hasBeats ? "found" : "none") << "\n";
        }
        if (! board->getModel().channels[0].hasBeats || ! board->getModel().channels[1].hasBeats) fail ("no beats found in a track with four kicks to the bar");
        {
            auto* beats = board->readouts (0).beats;
            auto stepFrom = beats->get();
            bool moved = false, jumped = false;
            for (int i = 0; i < 60; ++i)
            {
                proc.seekDeckSeconds (0, 2.0 + i * 0.1);
                juce::AudioBuffer<float> block (2, 512); juce::MidiBuffer midi; block.clear(); proc.processBlock (block, midi);
                settle (45);
                const auto now = beats->get();
                if (now.known && stepFrom.known && (now.bar != stepFrom.bar || now.inBar != stepFrom.inBar)) moved = true;
                // Kicks fall every half second, so a seek to between two of them must read mid-beat.
                if (i % 5 == 0 && i > 0 && now.known)
                {
                    proc.seekDeckSeconds (0, 4.25 + i * 0.1);
                    proc.processBlock (block, midi); settle (45);
                    const auto mid = beats->get();
                    const auto exact = board->callbacks.readBeat (0);
                    if (! mid.known || std::abs (exact.phase - 0.5) > 0.2) { std::cerr << "phase " << exact.phase << "\n"; fail ("the counter is not on the kick"); }
                }
                if (now.known && (now.inBar < 0 || now.inBar >= board->getModel().channels[0].beatsPerBar)) jumped = true;
                stepFrom = now;
            }
            if (! moved) fail ("the beat counter does not follow the track");
            if (jumped) fail ("the beat counter left the bar");
        }
        {
            // The seeks above left A off the beat on purpose. "Line up" must fix it, and
            // it must move the quieter side only.
            auto run = [&] (int blocks)
            {
                juce::AudioBuffer<float> block (2, 512); juce::MidiBuffer midi;
                for (int i = 0; i < blocks; ++i) { block.clear(); proc.processBlock (block, midi); }
                settle (200);
            };
            proc.seekDeckSeconds (0, 6.0); proc.seekDeckSeconds (1, 5.2); run (20);
            using State = stemdeck::blocks::BeatMatch::State;
            std::cerr << "before: " << board->getModel().crossfade.match.text << "\n";
            if (board->getModel().crossfade.match.state != State::off || ! board->lineUpButton().isEnabled()) fail ("two tracks off the beat are called in time");
            if (auto* p = proc.parameters().getParameter ("crossfader")) p->setValueNotifyingHost (0.2f);
            run (4);
            const double leader = proc.getDeckPlayheadSeconds (0);
            board->lineUpButton().triggerClick(); settle (200); run (20);
            std::cerr << "after: " << board->getModel().crossfade.match.text << "\n";
            if (board->getModel().crossfade.match.state != State::good) fail ("Line up did not line them up");
            if (std::abs (proc.getDeckPlayheadSeconds (0) - leader) > 0.4) fail ("Line up moved the channel people are hearing");
            // From any place in the bar, and with a detected downbeat that is not the song's
            // first beat, the message must clear. It once stayed at "Bars are 2 beats apart".
            for (const double from : { 2.1, 2.6, 3.1, 3.65, 4.3, 5.75, 7.2 })
            {
                proc.seekDeckSeconds (0, 6.25); proc.seekDeckSeconds (1, from); run (20);
                const auto was = board->getModel().crossfade.match.text;
                if (board->lineUpButton().isEnabled()) { board->lineUpButton().triggerClick(); settle (200); run (20); }
                std::cerr << "from " << from << " s: " << was << ", then " << board->getModel().crossfade.match.text << "\n";
                if (board->getModel().crossfade.match.state != State::good) fail ("the message stays after Line up");
            }
            if (auto* p = proc.parameters().getParameter ("crossfader")) p->setValueNotifyingHost (0.5f);
            proc.seekDeckSeconds (1, 5.2); run (20);                       // leave the button on show
        }
        auto& fader = board->crossfader();
        for (auto* c : { (juce::Component*) &fader, (juce::Component*) &board->crossfadeEnd (false), (juce::Component*) &board->crossfadeEnd (true) })
            if (! c->isVisible() || c->getWidth() < 34 || c->getHeight() < 20 || ! board->getLocalBounds().contains (c->getBounds()))
                fail ("the crossfader is missing or clipped");
        if (fader.getWidth() < 110) fail ("the crossfader is too short to mix with");
        if (std::abs (fader.getValue() - 0.5) > 0.001) fail ("the crossfader does not start in the middle");
        fader.setValue (0.0, juce::sendNotificationSync); settle();
        if (value ("crossfader") > 0.001f) fail ("the crossfader did not reach the processor");
        if (board->getModel().channels[1].mix.heard() || ! board->getModel().channels[0].mix.heard())
            fail ("the words ignore the crossfader");
        if (auto* p = proc.parameters().getParameter ("crossfader")) p->setValueNotifyingHost (0.75f);
        settle();
        if (std::abs (fader.getValue() - 0.75) > 0.001) fail ("the crossfader does not follow automation");
        if (auto* p = proc.parameters().getParameter ("crossfader")) p->setValueNotifyingHost (0.5f);
        settle();
    }

    // One channel opened up from the board's own "More" path.
    if (scenario == "channel")
    {
        auto fail = [] (const char* why) { std::cerr << "Channel page: " << why << "\n"; failExit(); };
        auto settle = [] (int ms = 700) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto value = [&] (const char* id) { return proc.parameters().getRawParameterValue (id)->load(); };
        auto* board = dynamic_cast<stemdeck::blocks::BlocksPerformView*> (ed->findChildWithID ("blocks-perform"));
        auto* page = dynamic_cast<stemdeck::blocks::BlocksChannelView*> (ed->findChildWithID ("blocks-channel"));
        if (board == nullptr || page == nullptr) fail ("missing");
        board->callbacks.onMore (0); settle (400);
        if (! page->isVisible() || board->isVisible()) fail ("More did not open it");
        std::vector<juce::Component*> shown;
        for (auto* c : page->getChildren()) if (c->isVisible()) shown.push_back (c);
        for (size_t i = 0; i < shown.size(); ++i)
        {
            if (! page->getLocalBounds().contains (shown[i]->getBounds())) fail ("a control is clipped");
            for (size_t j = i + 1; j < shown.size(); ++j)
                if (shown[i]->getBounds().intersects (shown[j]->getBounds())) { std::cerr << shown[i]->getTitle() << " / " << shown[j]->getTitle() << "\n"; fail ("controls overlap"); }
        }
        if (shown.size() != (size_t) page->getNumChildComponents()) fail ("a control had no room");
        using Page = stemdeck::blocks::BlocksChannelView;
        page->tone (Page::low).setValue (0.25, juce::sendNotificationSync);
        page->tone (Page::filter).setValue (0.3, juce::sendNotificationSync);
        page->stemLevel (0).setValue (0.25, juce::sendNotificationSync); settle();
        if (value ("deckALow") > -1.0f || value ("deckAFilter") > -0.3f || value ("deckAStemVocalsGain") > 60.0f) fail ("a level did not reach the processor");
        proc.seekDeckSeconds (0, 4.0);
        { juce::AudioBuffer<float> block (2, 512); juce::MidiBuffer midi; block.clear(); proc.processBlock (block, midi); }
        page->cue (0).triggerClick(); settle();
        if (std::abs (proc.getHotCue (0, 0) - 4.0) > 0.6) fail ("a cue was not set where the track is");
        if (! page->cue (0).getToggleState() || page->cue (1).getToggleState()) fail ("the cue pads show the wrong state");
        page->loop (3).triggerClick(); settle();                      // 8 beats
        const double length = proc.getDeckLoopOutSeconds (0) - proc.getDeckLoopInSeconds (0);
        if (! proc.isDeckLoopActive (0) || std::abs (length - 8.0 * 60.0 / board->getModel().channels[0].trackBpm) > 0.01) fail ("8 beats is not 8 beats");
        std::cerr << "loop of 8 beats: " << length << " s at " << board->getModel().channels[0].trackBpm << " BPM\n";
        if (! page->loop (3).getToggleState()) fail ("the loop size is not lit");
        page->loop (3).triggerClick(); settle();
        if (proc.isDeckLoopActive (0)) fail ("pressing the lit size did not stop the loop");
        page->stem (1).triggerClick(); settle();
        if (! proc.isStemMuted (0, 0)) fail ("the drums did not switch off");
        page->loop (2).triggerClick(); settle();
    }

    // The mixer moves the same level as Perform, plus the stem levels and gain.
    if (scenario == "mixer")
    {
        auto fail = [] (const char* why) { std::cerr << "Mixer: " << why << "\n"; failExit(); };
        auto settle = [] (int ms = 700) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto* mixer = dynamic_cast<MixerView*> (ed->findChildWithID ("mixer-workspace"));
        auto* board = dynamic_cast<stemdeck::blocks::BlocksPerformView*> (ed->findChildWithID ("blocks-perform"));
        if (mixer == nullptr || ! mixer->isVisible() || mixer->numStrips() != 2) fail ("expected two channels");
        mixer->level (0)->setValue (0.6, juce::sendNotificationSync);
        mixer->stemLevel (0, 1)->setValue (0.2, juce::sendNotificationSync); settle();
        if (std::abs (proc.parameters().getRawParameterValue ("deckAFader")->load() - 0.6f) > 0.01f) fail ("the level did not reach the processor");
        if (std::abs (board->getModel().channels[0].levelNorm - 0.6f) > 0.01f) fail ("Perform and the mixer disagree about the level");
        if (proc.parameters().getRawParameterValue ("deckAStemDrumsGain")->load() > 50.0f) fail ("a stem level did not reach the processor");
        for (auto* c : mixer->getChildren())
            if (c->isVisible() && ! mixer->getLocalBounds().contains (c->getBounds())) fail ("a control is clipped");
    }

    // Callouts dismiss themselves when this headless renderer has no foreground
    // window, so open them only after slower audio analysis has settled and paint
    // them before their foreground-check timer runs.
    if (argc >= 9)
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            const auto surface = juce::String (argv[8]).toLowerCase();
            if (surface == "palette")
                mpe->keyPressed (juce::KeyPress ('K', juce::ModifierKeys::commandModifier, 0));
            else if (surface == "inspector")
                mpe->keyPressed (juce::KeyPress ('I', juce::ModifierKeys::commandModifier, 0));
            else if (surface == "flow")
                for (int child = 0; child < mpe->getNumChildComponents(); ++child)
                    if (auto* button = dynamic_cast<juce::Button*> (mpe->getChildComponent (child));
                        button != nullptr && button->getButtonText().startsWith ("Flow"))
                    {
                        button->triggerClick();
                        break;
                    }
        }
    juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
    if (argc >= 9 && juce::String (argv[8]).equalsIgnoreCase ("focus-exit"))
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            mpe->keyPressed (juce::KeyPress ('F'));
            juce::MessageManager::getInstance()->runDispatchLoopUntil (300);
        }

    // The Master and Tools pages: every control on screen and inside it, and the real
    // ones pressed and checked against the processor.
    if (scenario == "master-dock" || scenario == "master-output")
    {
        auto fail = [] (const juce::String& why) { std::cerr << "Master pages: " << why << "\n"; failExit(); };
        auto value = [&proc] (const char* id) { return proc.parameters().getRawParameterValue (id)->load(); };
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        pump (300);
        auto* page = ed->findChildWithID (scenario == "master-dock" ? "blocks-master" : "blocks-tools");
        if (page == nullptr || ! page->isVisible()) { fail ("not shown"); return 2; }
        for (auto* c : page->getChildren())
            if (! c->isVisible() || c->getHeight() < 28 || c->getWidth() < 44 || ! page->getLocalBounds().contains (c->getBounds()))
                fail (c->getTitle() + " is missing, clipped or too small to hit (" + c->getBounds().toString() + " in " + page->getLocalBounds().toString() + ")");
        for (int i = 0; i < page->getNumChildComponents(); ++i)
            for (int j = i + 1; j < page->getNumChildComponents(); ++j)
                if (page->getChildComponent (i)->getBounds().intersects (page->getChildComponent (j)->getBounds()))
                    fail (page->getChildComponent (i)->getTitle() + " overlaps " + page->getChildComponent (j)->getTitle());
        if (auto* m = dynamic_cast<stemdeck::blocks::BlocksMasterView*> (page))
        {
            // A finished mix must be reachable from the master page, not only the gear menu.
            if (m->findChildWithID ("master-export") == nullptr) fail ("no Export mix on the master page");
            const double before = m->stemSlider (0).getValue();
            m->stemSlider (0).setValue (0.8, juce::sendNotificationSync);
            if (value ("masterStemVocalsGain") <= 101.0f) fail ("vocals level does not reach the mix");
            m->stemSlider (0).setValue (before, juce::sendNotificationSync);
            m->muteButton (1).triggerClick(); pump (200);
            if (value ("masterStemDrumsMute") < 0.5f) fail ("muting drums does nothing");
            m->muteButton (1).triggerClick(); pump (200);
            m->toneSlider (stemdeck::blocks::BlocksMasterView::filter).setValue (0.9, juce::sendNotificationSync); pump (200);
            if (value ("masterFxX") < 0.85f) fail ("the filter does nothing");
            m->toneSlider (stemdeck::blocks::BlocksMasterView::filter).setValue (0.5, juce::sendNotificationSync);
            m->targetButton (0).triggerClick(); pump (200);               // picking Streaming turns auto master on
            if (value ("smartMasterOn") < 0.5f) fail ("auto master does not turn on");
            m->autoButton().triggerClick(); pump (200);
            if (std::abs (value ("masterStemVocalsGain") - 100.0f) > 0.5f || value ("masterStemDrumsMute") > 0.5f || value ("smartMasterOn") > 0.5f) fail ("controls did not go back");
            // Export loudness: the -14 button sets the export target, "As is" clears it.
            for (auto* c : m->getChildren())
                if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->getTitle() == "Export loudness -14 LUFS") { b->triggerClick(); pump (200); }
            if (std::abs (proc.getExportLoudnessTarget() + 14.0) > 0.01) fail ("export loudness -14 does not reach the export");
            if (auto* b = dynamic_cast<juce::Button*> (m->findChildWithID ("export-loudness-as-is"))) { b->triggerClick(); pump (200); }
            if (proc.getExportLoudnessTarget() != 0.0) fail ("export loudness As is does not clear the target");
        }
        if (auto* t = dynamic_cast<stemdeck::blocks::BlocksToolsView*> (page))
        {
            using Tools = stemdeck::blocks::BlocksToolsView;
            const float grid = value ("beatSync");
            t->button (Tools::onGrid).triggerClick(); pump (200);
            if (std::abs (value ("beatSync") - grid) < 0.5f || t->button (Tools::onGrid).getToggleState() != (value ("beatSync") > 0.5f)) fail ("Keep tracks in time does not work");
            t->button (Tools::onGrid).triggerClick(); pump (200);
            t->button (Tools::click).triggerClick(); pump (200);
            if (! proc.isMetronomeEnabled()) fail ("Click does not work");
            t->button (Tools::click).triggerClick(); pump (200);
            t->button (Tools::keyLockAll).triggerClick(); pump (200);
            if (t->button (Tools::keyLockAll).getToggleState() != (value ("deckAKeyLock") > 0.5f)) fail ("Hold every key does not match the channels");
            t->button (Tools::keyLockAll).triggerClick(); pump (200);
        }
    }

    // A channel's tools: everything on screen, and pressed for real.
    if (scenario == "detail")
    {
        using Page = stemdeck::blocks::BlocksTrackToolsView;
        auto fail = [] (const juce::String& why) { std::cerr << "Channel tools: " << why << "\n"; failExit(); };
        auto value = [&proc] (const char* id) { return proc.parameters().getRawParameterValue (id)->load(); };
        auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
        auto* page = dynamic_cast<Page*> (ed->findChildWithID ("blocks-track-tools"));
        if (page == nullptr || ! page->isVisible()) { fail ("not shown"); return 2; }
        for (int i = 0; i < page->getNumChildComponents(); ++i)
        {
            auto* c = page->getChildComponent (i);
            if (! c->isVisible() || c->getHeight() < 28 || c->getWidth() < 44 || ! page->getLocalBounds().contains (c->getBounds()))
                fail (c->getTitle() + " is missing, clipped or too small to hit");
            for (int j = i + 1; j < page->getNumChildComponents(); ++j)
                if (c->getBounds().intersects (page->getChildComponent (j)->getBounds()))
                    fail (c->getTitle() + " overlaps " + page->getChildComponent (j)->getTitle());
        }
        page->stemTone (0, Page::stemEcho).setValue (0.4, juce::sendNotificationSync);
        if (std::abs (value ("deckAStemVocalsSend") - 0.4f) > 0.01f) fail ("vocal echo does nothing");
        page->stemTone (0, Page::stemEcho).setValue (0.0, juce::sendNotificationSync);
        page->stemTone (1, Page::stemFilter).setValue (0.2, juce::sendNotificationSync);
        if (value ("deckAStemDrumsFilt") > 0.25f) fail ("the drum filter does nothing");
        page->stemTone (1, Page::stemFilter).setValue (0.5, juce::sendNotificationSync);
        page->dial (Page::gridShift).setValue (0.6, juce::sendNotificationSync);
        if (value ("deckABeatOffset") < 0.5f) fail ("grid shift does nothing");
        page->dial (Page::gridShift).setValue (0.5, juce::sendNotificationSync);
        page->act (Page::slip).triggerClick(); pump (200);
        if (! proc.isDeckSlipEnabled (0) || ! page->act (Page::slip).getToggleState()) fail ("Keep place does not turn on");
        page->act (Page::slip).triggerClick(); pump (200);
        page->act (Page::introEnd).triggerClick(); pump (200);
        if (proc.getIntroEnd (0) < 0.0) fail ("the intro mark is not set");
        page->act (Page::introEnd).triggerClick(); pump (200);
        if (proc.getIntroEnd (0) >= 0.0) fail ("the intro mark is not cleared");
        pump (400);
    }

    if (const auto open = juce::SystemStats::getEnvironmentVariable ("RENDER_OPEN", {}); open.isNotEmpty())
        if (auto* mpe = dynamic_cast<MainPluginEditor*> (ed.get()))
        {
            StemDeckArrangementTestAccess::showPanel (*mpe, open);
            // A pop-up (CallOutBox) closes itself after 200 ms when the process is not
            // in front, which a render never is: wait less than that for those.
            juce::MessageManager::getInstance()->runDispatchLoopUntil (open == "export" ? 600 : 100);
            // RENDER_EXPORT_DONE=1 photographs the finished state (the result card) without
            // running an export: the words are the app's own finished line for a mix.
            if (open == "export" && juce::SystemStats::getEnvironmentVariable ("RENDER_EXPORT_DONE", {}).isNotEmpty())
            {
                std::function<juce::Component* (juce::Component&)> find = [&] (juce::Component& c) -> juce::Component*
                {
                    if (c.getComponentID() == "blocks-export") return &c;
                    for (auto* child : c.getChildren()) if (auto* hit = find (*child)) return hit;
                    return nullptr;
                };
                if (auto* page = dynamic_cast<stemdeck::blocks::BlocksExportView*> (find (*ed)))
                {
                    auto f = page->getFacts();
                    f.running = false; f.canShow = true; f.warns = false;
                    f.words = "Wrote Songboard Final Mix.wav: -13.6 LUFS, highest true peak -1.0 dBTP.";
                    page->setFacts (f);
                }
                else { std::cerr << "RENDER_EXPORT_DONE: no export page\n"; failExit(); }
            }
        }

    // Every primary surface must preserve the header tabs. This catches an overlay
    // laid out against the full editor instead of the workspace below the header.
    constexpr int headerBottom = 76;
    int navigationCount = 0;
    for (int child = 0; child < ed->getNumChildComponents(); ++child)
    {
        auto* component = ed->getChildComponent (child);
        if (component->getProperties().getWithDefault ("navNaked", false))
            if (component->getTitle() == "Perform" || component->getTitle() == "Arrange"
                || component->getTitle() == "Library")
            {
                ++navigationCount;
                if (! component->isVisible() || component->getWidth() < 44
                    || component->getHeight() < 44 || component->getBottom() > headerBottom)
                { std::cerr << "Navigation tab missing or clipped\n"; failExit(); }
            }
        if (component->isVisible()
            && (component->getComponentID() == "arrange-workspace"
                || component->getComponentID() == "mixer-workspace")
            && component->getY() < headerBottom)
        { std::cerr << "Primary surface overlaps the header\n"; failExit(); }
    }
    if (navigationCount != 3) { std::cerr << "Expected three workspace destinations\n"; failExit(); }

    // Global transport must survive every surface and the minimum working size.
    // Check the actual assembled components, not only the layout helper's math.
    std::array<juce::Rectangle<int>, 2> transportBounds;
    int transportCount = 0;
    for (int child = 0; child < ed->getNumChildComponents(); ++child)
    {
        auto* control = ed->getChildComponent (child);
        const auto id = control->getComponentID();
        if (id != "global-play" && id != "global-record") continue;
        ++transportCount;
        if (! control->isVisible() || control->getWidth() < 90 || control->getHeight() < 40
            || ! ed->getLocalBounds().contains (control->getBounds()))
        { std::cerr << "Global transport missing or clipped: " << id << "\n"; failExit(); }
        transportBounds[id == "global-play" ? 0 : 1] = control->getBounds();
    }
    if (transportCount != 2 || transportBounds[0].intersects (transportBounds[1]))
    { std::cerr << "Global play/record overlap or are missing\n"; failExit(); }

    // An expanded deck keeps its transport before the waveform at every tested
    // size. Check the assembled UI so future visual passes cannot bury it again.
    for (int child = 0; child < ed->getNumChildComponents(); ++child)
    {
        auto* wave = ed->getChildComponent (child);
        const auto id = wave->getComponentID();
        if (! wave->isVisible() || wave->getBounds().isEmpty() || ! id.endsWith ("-waveform")) continue;
        const auto prefix = id.dropLastCharacters (9);
        auto* play = ed->findChildWithID (prefix + "-play");
        auto* cue = ed->findChildWithID (prefix + "-cue");
        for (auto* control : { play, cue })
            if (control == nullptr || ! control->isVisible() || control->getWidth() < 40
                || control->getHeight() < 26 || control->getBottom() > wave->getY())
            { std::cerr << "Deck transport is missing or below its waveform: " << prefix << "\n"; failExit(); }
        if (play->getBounds().intersects (cue->getBounds()))
        { std::cerr << "Deck Play/Cue overlap: " << prefix << "\n"; failExit(); }
    }

    juce::Image img (juce::Image::ARGB, W, H, true);
    { juce::Graphics g (img); ed->paintEntireComponent (g, false); }

    const juce::File out = argc >= 2
        ? juce::File (juce::String (argv[1]))
        : juce::File::getSpecialLocation (juce::File::userHomeDirectory)
            .getChildFile ("Desktop").getChildFile ("StemDeck-demo").getChildFile ("editor.png");
    out.getParentDirectory().createDirectory(); out.deleteFile();
    juce::PNGImageFormat png;
    if (auto os = std::unique_ptr<juce::FileOutputStream> (out.createOutputStream()))
        png.writeImageToStream (img, *os);
    std::cout << "wrote " << out.getFullPathName() << " (" << W << "x" << H << ")\n";

    // The PNG is the whole product of this tool. Tracktion Engine keeps background
    // threads alive that don't join on a plain return, so leave immediately rather
    // than hanging the build gate on an orderly teardown we don't need.
    std::cout.flush();
    std::_Exit (0);
}
