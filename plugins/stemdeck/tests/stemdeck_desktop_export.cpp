// Desktop export through the real editor: performs a two-track take, lets it split into
// stems, opens the Export page and presses its own buttons, then reads back every file.
//
//   StemDeckDesktopExport [picture folder] [song A] [song B]
//
// Generated audio unless two songs are given. What is checked:
//   mix      the WAV plays the arrangement (the stems' sum, master level included)
//   stems    same length as the mix; summed here, they match the mix's own WAV
//   Live set unzipped and parsed: clip places, names, colours, fades, tempo, markers and
//            paths; then played by a small stand-in for Live (clip, fade, gain, fader,
//            warp markers, tempo) and compared with the stems
//   cue      parsed: times are the handovers of the arrangement, and follow an edit
//   share    the page folder: the audio decodes to the mix's length and level, mix.js parses
//            and its tracks and rows are the arrangement's, the page names every track;
//            the pure text (escaping, a title that looks like markup) is checked too.
//            With a picture folder, a copy is left there as "share-sample" to open.
//            No browser is run here.
//   cancel   leaves no folder behind, and an existing mix file as it was
//   page     every control has a name, a tooltip and a real hit target; nothing overlaps
// Ableton Live itself is not run.
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include "AbletonSet.h"
#include "ArrangementMixdownJob.h"
#include "SharePage.h"
#include <iostream>
#include <set>

[[noreturn]] static void finish (int code) { std::cout.flush(); std::cerr.flush(); std::_Exit (code); }

struct StemDeckArrangementTestAccess
{
    using View = MainPluginEditor::ArrangementRecorderView;
    using Page = stemdeck::blocks::BlocksExportView;
    static constexpr double rate = 48000.0;
    MainPluginProcessor& proc;
    MainPluginEditor& e;
    juce::File dir, pictures, songA, songB;
    int failures = 0;

    void check (bool ok, const juce::String& what)
    {
        std::cout << (ok ? "  OK    " : "  FAIL  ") << what << std::endl;
        if (! ok) ++failures;
    }
    static void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
    void set (const juce::String& id, float v) { if (auto* q = proc.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (v)); }

    static void write (const juce::File& f, const juce::AudioBuffer<float>& b, double sr)
    {
        f.deleteFile(); std::unique_ptr<juce::OutputStream> os (f.createOutputStream()); juce::WavAudioFormat wav;
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16))) w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
    }
    static juce::AudioBuffer<float> read (const juce::File& f)
    {
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (f));
        if (r == nullptr) return {};
        juce::AudioBuffer<float> b (2, (int) r->lengthInSamples);
        r->read (&b, 0, b.getNumSamples(), 0, true, true);
        return b;
    }
    // Difference of b from a, in dB under a, over [from, to) samples.
    static double difference (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int from = 0, int to = std::numeric_limits<int>::max())
    {
        double err = 0.0, ref = 1.0e-20;
        to = juce::jmin (to, juce::jmax (a.getNumSamples(), b.getNumSamples()));
        for (int c = 0; c < 2; ++c)
            for (int i = from; i < to; ++i)
            {
                const double x = i < a.getNumSamples() ? a.getSample (c, i) : 0.0f, y = i < b.getNumSamples() ? b.getSample (c, i) : 0.0f;
                err += (x - y) * (x - y); ref += x * x;
            }
        return 10.0 * std::log10 (err / ref + 1.0e-20);
    }
    void picture (const juce::String& name)
    {
        if (pictures == juce::File()) return;
        const auto image = e.createComponentSnapshot (e.getLocalBounds());
        const auto file = pictures.getChildFile (name + "-" + juce::String (e.getWidth()) + ".png"); file.deleteFile();
        juce::FileOutputStream out (file); juce::PNGImageFormat().writeImageToStream (image, out);
    }

    // ── The take: A alone, B brought in at 40 s, vocals over at 56 s, A faded out 56 to 72 s ──
    bool perform()
    {
        const char* titles[] { "Ann Vale - Night Ferry", "Glass Harbour" };
        for (int d = 0; d < 2; ++d)
        {
            const auto& song = d == 0 ? songA : songB;
            auto track = song;
            if (song == juce::File())
            {
                constexpr double sr = 24000.0; const int n = (int) (sr * 110.0);
                juce::AudioBuffer<float> mix (2, n); mix.clear();
                std::array<juce::AudioBuffer<float>, 4> stems;
                for (int s = 0; s < 4; ++s)
                {
                    auto& b = stems[(size_t) s]; b.setSize (2, n);
                    for (int i = 0; i < n; ++i)
                    {
                        const double t = i / sr, x = t * juce::MathConstants<double>::twoPi, ph = std::fmod (t, 0.5) / 0.5;
                        const double v = s == 0 ? 0.3 * std::abs (std::sin (x * 0.31)) * std::sin (x * 520.0 * (1 + d * 0.1))
                                       : s == 1 ? 0.5 * std::exp (-ph * 9.0) * std::sin (x * 110.0 * (2.0 - ph))
                                       : s == 2 ? 0.3 * std::sin (x * 55.0 * (1 + d * 0.2)) : 0.2 * std::sin (x * 330.0 * (1 + d * 0.05));
                        b.setSample (0, i, (float) (v * 0.4)); b.setSample (1, i, (float) (v * 0.3));
                    }
                    for (int c = 0; c < 2; ++c) mix.addFrom (c, 0, b, c, 0, n);
                }
                track = dir.getChildFile (juce::String (titles[d]) + ".wav");
                write (track, mix, sr);
                proc.loadDeckFileAsync (d, track, {});
                for (int i = 0; i < 500 && proc.getDeckPath (d) != track.getFullPathName(); ++i) pump (20);
                for (int s = 0; s < 4; ++s)
                {
                    const auto f = dir.getChildFile (juce::String (titles[d]) + "-" + juce::String (s) + ".wav");
                    write (f, stems[(size_t) s], sr);
                    proc.loadDeckStemFileAsync (d, stemdeck::stemprint::kPlayerLane[(size_t) s], f, {});
                }
                for (int i = 0; i < 500; ++i)
                {
                    bool ready = true;
                    for (const int lane : stemdeck::stemprint::kPlayerLane) ready = ready && proc.getDeckStemPath (d, lane).isNotEmpty();
                    if (ready) break;
                    pump (20);
                }
                set (juce::String (d == 0 ? "deckA" : "deckB") + "StemFullGain", 0.0f);
            }
            else
            {
                proc.loadDeckFileAsync (d, track, {});
                for (int i = 0; i < 1500 && proc.getDeckPath (d) != track.getFullPathName(); ++i) pump (20);
            }
            set (juce::String (d == 0 ? "deckA" : "deckB") + "Play", 0.0f);
        }
        set ("beatSync", 0.0f); set ("masterBpm", 120.0f); set ("master", -6.0f);
        pump (200);
        proc.setNonRealtime (true);
        if (! proc.beginMasterRecording (dir.getChildFile ("take.wav"))) return false;
        juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
        const auto stem = [] (int display) { return stemdeck::blocks::kDisplayToProcessorStem[(size_t) display]; };
        for (int blk = 0; blk < (int) (100.0 * rate / 512.0); ++blk)
        {
            const double t = blk * 512.0 / rate; const auto now = [&] (double when) { return t >= when && t - 512.0 / rate < when; };
            if (now (0.0))  set ("deckAPlay", 1.0f);
            if (now (40.0)) { proc.setStemMutedDispatched (1, stem (0), true); set ("deckBFader", 0.0f); set ("deckBPlay", 1.0f); }
            if (t >= 40.0 && t <= 56.0) set ("deckBFader", (float) ((t - 40.0) / 16.0));
            if (now (56.0)) { proc.setStemMutedDispatched (0, stem (0), true); proc.setStemMutedDispatched (1, stem (0), false); }
            if (t >= 56.0 && t <= 72.0) set ("deckAFader", (float) (1.0 - (t - 56.0) / 16.0));
            if (now (73.0)) set ("deckAPlay", 0.0f);
            if (now (80.0)) set ("masterBpm", 124.0f);           // the set must carry this as a tempo step
            audio.clear(); proc.processBlock (audio, midi);
            if (blk % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (3); }
        }
        const bool whole = proc.getRecorderDroppedBlockCount() == 0;
        proc.stopMasterRecording();
        proc.setNonRealtime (false);
        e.loadLastArrangementIntoView ("Export take");
        e.selectPrimarySurface (MainPluginEditor::PrimarySurface::arranger);
        const auto master = e.arrangementView.getTakeMaster();
        for (int i = 0; i < 9000 && proc.getStemPrintStatus (master) != nullptr
                        && proc.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (50);
        pump (800);
        return whole;
    }

    // Press a button on the page and wait for that export to end.
    struct Outcome { bool finished = false, ok = false; juce::File file; };
    Outcome press (Page::Action a, const juce::File& to, bool cancelAtOnce = false, const juce::String& runningPicture = {})
    {
        Outcome out;
        e.exportDestinationForTests = [to] (const juce::File&) { return to; };
        e.onExportFinished = [&out] (bool ok, const juce::File& f) { out.finished = true; out.ok = ok; out.file = f; };
        auto& b = e.exportPage.button (a);
        if (! e.exportPage.isVisible() || ! b.isEnabled()) { check (false, b.getTitle() + ": the button is not there to press"); return out; }
        b.triggerClick();
        bool snapped = false;
        for (int i = 0; i < 60000 && ! out.finished; ++i)
        {
            pump (10);
            if (e.activeExport == nullptr) continue;
            if (runningPicture.isNotEmpty() && ! snapped && e.activeExport->progress.load() > 0.3f) { pump (60); picture (runningPicture); snapped = true; }
            if (cancelAtOnce && e.activeExport->progress.load() > 0.02f && ! e.activeExport->cancelled.load())
            {
                e.refreshExportPage();
                check (e.exportPage.cancelButton().isVisible() && e.exportPage.cancelButton().getWidth() >= 60, "Cancel is on the bar while an export runs");
                e.exportPage.cancelButton().triggerClick();
            }
        }
        e.onExportFinished = nullptr;
        pump (100);
        std::cout << "        " << e.exportPage.getFacts().words << std::endl;
        return out;
    }

    // ── A small stand-in for Live: plays the .als the way its numbers say ──
    struct LiveClip { juce::String name; double start, end, loopStart; float gain; double fadeIn, fadeOut; int colour; juce::String path; std::vector<std::pair<double, double>> markers; bool warped; };
    struct LiveTrack { juce::String name; int colour; std::vector<LiveClip> clips; std::vector<std::pair<double, double>> volume; };
    struct LiveDoc { double bpm = 0.0; std::vector<std::pair<double, double>> tempo; std::vector<LiveTrack> tracks; std::vector<std::pair<double, juce::String>> locators; };

    static double val (const juce::XmlElement* x, std::initializer_list<const char*> path, juce::String* text = nullptr)
    {
        for (auto p : path) { if (x == nullptr) return -1.0e9; x = x->getChildByName (p); }
        if (x == nullptr) return -1.0e9;
        if (text != nullptr) *text = x->getStringAttribute ("Value");
        return x->getStringAttribute ("Value") == "true" ? 1.0 : x->getDoubleAttribute ("Value");
    }
    bool parse (const juce::File& als, LiveDoc& doc)
    {
        juce::FileInputStream in (als);
        juce::GZIPDecompressorInputStream gz (&in, false, juce::GZIPDecompressorInputStream::gzipFormat);
        const auto xml = juce::parseXML (gz.readEntireStreamAsString());
        if (xml == nullptr || ! xml->hasTagName ("Ableton")) return false;
        auto* live = xml->getChildByName ("LiveSet");
        auto* main = live->getChildByName ("MainTrack");
        if (main == nullptr) return false;
        doc.bpm = val (main, { "DeviceChain", "Mixer", "Tempo", "Manual" });
        const int tempoId = main->getChildByName ("DeviceChain")->getChildByName ("Mixer")->getChildByName ("Tempo")->getChildByName ("AutomationTarget")->getIntAttribute ("Id");
        auto envelope = [] (const juce::XmlElement* track, int id)
        {
            std::vector<std::pair<double, double>> out;
            for (auto* env : track->getChildByName ("AutomationEnvelopes")->getChildByName ("Envelopes")->getChildIterator())
                if ((int) val (env, { "EnvelopeTarget", "PointeeId" }) == id)
                    for (auto* ev : env->getChildByName ("Automation")->getChildByName ("Events")->getChildIterator()) out.emplace_back (ev->getDoubleAttribute ("Time"), ev->getDoubleAttribute ("Value"));
            return out;
        };
        doc.tempo = envelope (main, tempoId);
        juce::SortedSet<int> ids; bool unique = true; int top = 0;
        std::function<void (const juce::XmlElement&)> walk = [&] (const juce::XmlElement& x)
        {
            if (x.hasAttribute ("Id") && (x.getTagName().endsWith ("Target") || x.hasTagName ("Pointee"))) { const int id = x.getIntAttribute ("Id"); unique = unique && ids.add (id); top = juce::jmax (top, id); }
            for (auto* c : x.getChildIterator()) walk (*c);
        };
        walk (*live);
        check (unique && val (live, { "NextPointeeId" }) > top, "Live set: every automation target has its own id");
        for (auto* l : live->getChildByName ("Locators")->getChildByName ("Locators")->getChildIterator())
        { juce::String name; val (l, { "Name" }, &name); doc.locators.emplace_back (val (l, { "Time" }), name); }
        for (auto* t : live->getChildByName ("Tracks")->getChildWithTagNameIterator ("AudioTrack"))
        {
            LiveTrack track; val (t, { "Name", "UserName" }, &track.name); track.colour = (int) val (t, { "Color" });
            auto* volume = t->getChildByName ("DeviceChain")->getChildByName ("Mixer")->getChildByName ("Volume");
            track.volume = envelope (t, volume->getChildByName ("AutomationTarget")->getIntAttribute ("Id"));
            if (track.volume.empty()) track.volume.emplace_back (0.0, val (volume, { "Manual" }));
            for (auto* c : t->getChildByName ("DeviceChain")->getChildByName ("MainSequencer")->getChildByName ("Sample")->getChildByName ("ArrangerAutomation")->getChildByName ("Events")->getChildIterator())
            {
                LiveClip k; val (c, { "Name" }, &k.name); val (c, { "SampleRef", "FileRef", "RelativePath" }, &k.path);
                k.start = val (c, { "CurrentStart" }); k.end = val (c, { "CurrentEnd" }); k.loopStart = val (c, { "Loop", "LoopStart" });
                k.gain = (float) val (c, { "SampleVolume" }); k.colour = (int) val (c, { "Color" }); k.warped = val (c, { "IsWarped" }) > 0.5;
                const bool fades = val (c, { "Fade" }) > 0.5;
                k.fadeIn = fades ? val (c, { "Fades", "FadeInLength" }) : 0.0; k.fadeOut = fades ? val (c, { "Fades", "FadeOutLength" }) : 0.0;
                for (auto* m : c->getChildByName ("WarpMarkers")->getChildIterator()) k.markers.emplace_back (m->getDoubleAttribute ("BeatTime"), m->getDoubleAttribute ("SecTime"));
                if (std::abs (c->getDoubleAttribute ("Time") - k.start) > 1.0e-9) check (false, "Live set: a clip's Time and CurrentStart disagree");
                track.clips.push_back (std::move (k));
            }
            doc.tracks.push_back (std::move (track));
        }
        return true;
    }
    static double line (const std::vector<std::pair<double, double>>& p, double x)      // Live: the later of two points at one time wins
    {
        auto next = std::upper_bound (p.begin(), p.end(), x, [] (double v, const auto& q) { return v < q.first; });
        if (next == p.begin()) return next->second;
        if (next == p.end()) return p.back().second;
        const auto& a = *(next - 1);
        return a.second + (next->second - a.second) * (x - a.first) / juce::jmax (1.0e-12, next->first - a.first);
    }
    static double warp (const std::vector<std::pair<double, double>>& m, double beat)   // beats to seconds, extended at the ends
    {
        size_t i = 1; while (i + 1 < m.size() && beat > m[i].first) ++i;
        return m[i - 1].second + (m[i].second - m[i - 1].second) * (beat - m[i - 1].first) / (m[i].first - m[i - 1].first);
    }
    juce::AudioBuffer<float> play (const LiveDoc& doc, const juce::File& folder, int length)
    {
        // beats at each sample, from the tempo events (steps)
        std::vector<double> beatAt ((size_t) length);
        double beat = 0.0;
        for (int i = 0; i < length; ++i) { beatAt[(size_t) i] = beat; beat += line (doc.tempo, beat + 1.0e-7) / 60.0 / rate; }
        juce::AudioBuffer<float> out (2, length); out.clear();
        for (const auto& t : doc.tracks)
            for (const auto& c : t.clips)
            {
                const auto audio = read (folder.getChildFile (c.path));
                const auto first = (int) (std::lower_bound (beatAt.begin(), beatAt.end(), c.start - 1.0e-6) - beatAt.begin());
                for (int i = first; i < length && beatAt[(size_t) i] < c.end; ++i)
                {
                    const double b = beatAt[(size_t) i];
                    const int at = juce::roundToInt (warp (c.markers, b - c.start + c.loopStart) * rate);
                    if (! juce::isPositiveAndBelow (at, audio.getNumSamples())) continue;
                    double g = c.gain * line (t.volume, b);
                    if (c.fadeIn > 0.0)  g *= juce::jlimit (0.0, 1.0, (b - c.start) / c.fadeIn);
                    if (c.fadeOut > 0.0) g *= juce::jlimit (0.0, 1.0, (c.end - b) / c.fadeOut);
                    for (int ch = 0; ch < 2; ++ch) out.addSample (ch, i, (float) (g * audio.getSample (ch, at)));
                }
            }
        return out;
    }

    juce::AudioBuffer<float> checkStems (const juce::File& folder, const juce::File& mixFile, const juce::String& what, double limitDb)
    {
        const auto mix = read (mixFile);
        juce::AudioBuffer<float> sum (2, mix.getNumSamples()); sum.clear();
        int count = 0; bool lengths = true;
        for (const auto& f : folder.findChildFiles (juce::File::findFiles, false, "*.wav"))
        {
            if (f.getFileName() == "Mix before limiter.wav") continue;
            const auto b = read (f);
            lengths = lengths && b.getNumSamples() == mix.getNumSamples();
            std::cout << "        " << f.getFileName() << ", peak " << juce::String (juce::Decibels::gainToDecibels (b.getMagnitude (0, b.getNumSamples())), 1) << " dB" << std::endl;
            for (int c = 0; c < 2; ++c) sum.addFrom (c, 0, b, c, 0, juce::jmin (b.getNumSamples(), sum.getNumSamples()));
            ++count;
        }
        const double db = difference (mix, sum);
        check (count > 0 && lengths, what + ": " + juce::String (count) + " stems, each as long as the mix (" + juce::String (mix.getNumSamples() / rate, 2) + " s)");
        check (db < limitDb, what + ": the stems add up to " + mixFile.getFileName() + ", " + juce::String (db, 1) + " dB apart");
        return sum;
    }

    void checkPage (const juce::String& state)
    {
        auto& page = e.exportPage;
        juce::Array<juce::Rectangle<int>> placed; bool ok = true;
        for (auto* c : page.getChildren())
        {
            auto* b = dynamic_cast<juce::Button*> (c);
            if (b == nullptr || ! b->isVisible()) continue;
            const auto r = b->getBounds();
            const bool good = page.getLocalBounds().contains (r) && r.getWidth() >= stemdeck::tokens::hitMin && r.getHeight() >= stemdeck::tokens::hitMin
                           && b->getTitle().isNotEmpty() && b->getTooltip().isNotEmpty()
                           && std::none_of (placed.begin(), placed.end(), [&] (const auto& o) { return o.intersects (r); });
            if (! good) std::cout << "        bad control: " << b->getButtonText() << " " << r.toString() << std::endl;
            ok = ok && good; placed.add (r);
        }
        check (ok && placed.size() >= 14, "Export page at " + juce::String (e.getWidth()) + ", " + state + ": " + juce::String (placed.size()) + " controls, all named, reachable and apart");
    }

    void run()
    {
        const bool generated = songA == juce::File();
        check (perform(), "the take recorded whole");
        auto& view = e.arrangementView;
        check (view.hasStemBlocks(), "the take was split into stems");
        e.setSize (1280, 800);
        e.showExportCenter(); pump (200);
        checkPage ("ready"); picture ("ready");
        e.setSize (1680, 1050); pump (100); checkPage ("ready"); picture ("ready");
        e.setSize (1024, 630); pump (100); checkPage ("ready"); picture ("ready");
        e.setSize (1280, 800); pump (100);

        // ── Mix and stems ───────────────────────────────────────────────────
        const auto out = dir.getChildFile ("out"); out.createDirectory();
        const auto mixFile = out.getChildFile ("My Mix.wav");
        check (press (Page::mix, mixFile).ok && mixFile.existsAsFile(), "mix exported");
        const auto stemsFolder = out.getChildFile ("My Mix Stems");
        check (press (Page::stems, stemsFolder, false, "running").ok, "stems exported");
        picture ("done"); checkPage ("done");
        const auto sum = checkStems (stemsFolder, stemsFolder.getChildFile ("Mix before limiter.wav"), "stems", -100.0);
        // This take stays under the ceiling and auto master is off, so the limiter passes
        // it through and the finished mix must BE the stems' sum (to 24 bits).
        const auto mix = read (mixFile);
        if (generated) check (mix.getNumSamples() == sum.getNumSamples() && difference (sum, mix) < -90.0, "the exported mix is the stems' sum, " + juce::String (difference (sum, mix), 1) + " dB apart");

        // ── Live set ────────────────────────────────────────────────────────
        const auto project = out.getChildFile ("My Mix Project");
        const auto liveSet = press (Page::liveSet, project);
        check (liveSet.ok && liveSet.file == project.getChildFile ("My Mix.als"), "Live set exported");
        checkSet (project, sum, "Live set", -40.0);

        // ── Cue sheet ───────────────────────────────────────────────────────
        const double first = checkCue (out.getChildFile ("My Mix.cue"), "My Mix.wav", Page::tracklist);
        if (generated) check (first > 52.0 && first < 60.0, "the handover is where B has more of the mix than A: " + juce::String (first, 2) + " s");

        // ── Share page ──────────────────────────────────────────────────────
        checkShare (out.getChildFile ("My Mix Share"), mix, first);

        // ── An edit: every stem handed over 8 s later, and echo on one lane ──
        for (int lane = 0; lane < View::numLanes; ++lane)
            if (view.getTrackState (lane).type == View::TrackType::StemLayer)
                for (int c = 0; c < (int) view.getClips()[(size_t) lane].size(); ++c)
                    if (view.getClips()[(size_t) lane][(size_t) c].active && view.getClips()[(size_t) lane][(size_t) c].sourceChannel == 0) view.moveEdge (lane, c, true, 8.0, true);
        int other = -1;
        for (int lane = 0; lane < View::numLanes; ++lane) if (view.getTrackState (lane).name == "Other") other = lane;
        if (other >= 0) { auto& curve = view.editAuto[(size_t) other].curves[(size_t) View::echoAuto]; curve = { { 0.0, 0.35f }, { 99.0, 0.35f } }; }
        pump (200);
        const double second = checkCue (out.getChildFile ("Edited.cue"), "Edited.wav", Page::tracklist);
        if (generated) check (std::abs (second - first - 8.0) < 0.2, "handing over 8 s later moves the cue by " + juce::String (second - first, 2) + " s");
        // A master that does something: the filter is linear, auto master is not.
        set ("masterFxX", 0.62f); set ("smartMasterOn", 1.0f);
        view.capturedMaster.fxX.clear(); view.capturedMaster.smartOn.clear();
        const auto edited = out.getChildFile ("Edited Stems");
        check (press (Page::stems, edited).ok, "stems of the edited mix exported");
        checkStems (edited, edited.getChildFile ("Mix before limiter.wav"), "edited, master filter on", -60.0);
        check (edited.getChildFile ("Read me.txt").loadFileAsString().contains ("auto master"), "the notes say auto master is not in the stems");
        set ("masterFxX", 0.5f); set ("smartMasterOn", 0.0f);
        const auto plain = out.getChildFile ("Edited plain Stems");
        press (Page::stems, plain);
        const auto plainSum = read (plain.getChildFile ("Mix before limiter.wav"));
        const auto project2 = out.getChildFile ("Edited Project");
        check (press (Page::liveSet, project2).ok, "Live set of the edited mix exported");
        checkSet (project2, plainSum, "edited Live set, echo on Other", -40.0);

        // ── Cancel ──────────────────────────────────────────────────────────
        const auto before = mixFile.hashCode64(); const auto size = mixFile.getSize(); const auto time = mixFile.getLastModificationTime();
        const auto cancelled = press (Page::mix, mixFile, true);
        check (cancelled.finished && ! cancelled.ok && mixFile.getSize() == size && mixFile.getLastModificationTime() == time && mixFile.hashCode64() == before,
               "a cancelled mix leaves the file that was there");
        const auto gone = out.getChildFile ("Gone Stems");
        check (! press (Page::stems, gone, true).ok && ! gone.exists(), "cancelled stems leave no folder");
        check (! press (Page::sharePage, out.getChildFile ("Gone Share"), true).ok && ! out.getChildFile ("Gone Share").exists(), "a cancelled share page leaves no folder");
        check (! press (Page::liveSet, out.getChildFile ("Gone Project"), true).ok && ! out.getChildFile ("Gone Project").exists(), "a cancelled Live set leaves no folder");
        int strays = 0;
        for (const auto& f : out.findChildFiles (juce::File::findFiles, false, "*")) if (f.getFileName().contains ("temp")) ++strays;
        check (strays == 0, "no unfinished files are left");

        // ── The way in and out ──────────────────────────────────────────────
        e.exportPage.getChildComponent (0);
        if (auto* back = dynamic_cast<juce::Button*> (e.exportPage.findChildWithID ("export-close"))) back->triggerClick();
        pump (200);
        check (! e.exportPage.isVisible() && e.blocksArrange.isVisible(), "Back returns to Arrange");
        e.showExportCenter(); e.selectPrimarySurface (MainPluginEditor::PrimarySurface::perform); pump (100);
        check (! e.exportPage.isVisible(), "choosing another screen closes the page");
    }

    void checkShare (const juce::File& folder, const juce::AudioBuffer<float>& mix, double handover)
    {
        namespace share = stemdeck::share;
        const auto done = press (Page::sharePage, folder);
        check (done.ok && done.file == folder.getChildFile ("index.html") && done.file.existsAsFile(), "share page exported");
        const auto script = folder.getChildFile ("mix.js").loadFileAsString();
        const auto data = juce::JSON::parse (script.fromFirstOccurrenceOf ("=", false, false).upToLastOccurrenceOf (";", false, false));
        check (script.startsWith ("window.SONGBOARD_MIX = ") && data.isObject() && ! script.containsChar ('<'), "share page: mix.js is one object, with no markup in it");
        const auto audio = folder.getChildFile (data["audio"].toString());
        const auto heard = read (audio);
        const double seconds = (double) data["seconds"], mixSeconds = mix.getNumSamples() / rate;
        check (audio.existsAsFile() && heard.getNumSamples() > 0, "share page: " + audio.getFileName() + " decodes (" + juce::File::descriptionOfSizeInBytes (audio.getSize())
                                                                      + " against " + juce::File::descriptionOfSizeInBytes ((juce::int64) (mix.getNumSamples() * 6)) + " as a 24-bit WAV)");
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (audio));
        const double heardSeconds = reader != nullptr ? (double) reader->lengthInSamples / reader->sampleRate : 0.0;
        check (std::abs (seconds - mixSeconds) < 0.01 && std::abs (heardSeconds - mixSeconds) < 0.1,
               "share page: the audio is as long as the mix (" + juce::String (heardSeconds, 2) + " s against " + juce::String (mixSeconds, 2) + " s)");
        // A lossy file is not the mix sample for sample. Its level over each 10 s must be the mix's.
        double worst = 0.0;
        if (reader != nullptr && std::abs (reader->sampleRate - rate) < 1.0)
            for (int from = 0; from + (int) (10 * rate) <= juce::jmin (mix.getNumSamples(), heard.getNumSamples()); from += (int) (10 * rate))
            {
                const double a = mix.getRMSLevel (0, from, (int) (10 * rate)), b = heard.getRMSLevel (0, from, (int) (10 * rate));
                if (a > 1.0e-4) worst = juce::jmax (worst, std::abs (juce::Decibels::gainToDecibels (b / a)));
            }
        check (worst < 0.3, "share page: every 10 s of the audio is at the mix's level, within " + juce::String (worst, 2) + " dB");
        const double db = difference (mix, heard);
        std::cout << "        the audio against the mix WAV: " << juce::String (db, 1) << " dB apart (lossy unless FLAC; not graded)" << std::endl;

        const auto list = e.arrangementTracklist (0.0);
        const auto* tracks = data["tracks"].getArray();
        bool same = tracks != nullptr && tracks->size() == (int) list.entries.size();
        for (int i = 0; same && i < tracks->size(); ++i)
            same = std::abs ((double) (*tracks)[i]["t"] - list.entries[(size_t) i].seconds) < 0.002 && (*tracks)[i]["title"].toString() == list.entries[(size_t) i].title
                && (*tracks)[i]["artist"].toString() == list.entries[(size_t) i].artist;
        check (same && tracks->size() == 2 && std::abs ((double) (*tracks)[1]["t"] - handover) < 0.002, "share page: the tracks and their times are the cue sheet's");

        int blocks = 0, wanted = 0; bool placed = true, stems = true; std::set<juce::String> seen;
        const auto* rows = data["rows"].getArray();
        for (int lane = 0; lane < View::numLanes; ++lane)
            for (const auto& c : e.arrangementView.getClips()[(size_t) lane])
            {
                View::LaneClip copy = c; stemdeck::offline::MixdownClip m;
                if (e.arrangementView.getTrackState (lane).type != View::TrackType::StemLayer || ! e.arrangementView.laneAudible (lane) || ! e.mixdownClipFor (lane, copy, m)) continue;
                ++wanted;
                bool found = false;
                if (rows != nullptr)
                    for (const auto& r : *rows)
                        if ((int) r["stem"] == c.performed->stem && r["channel"].toString() == juce::String::charToString ((juce::juce_wchar) ('A' + c.sourceChannel)))
                            for (const auto& b : *r["blocks"].getArray())
                                found = found || (std::abs ((double) b[0] - m.timelineStart) < 0.002 && std::abs ((double) b[1] - juce::jmin (seconds, m.timelineStart + m.length)) < 0.002);
                placed = placed && found;
            }
        if (rows != nullptr)
            for (const auto& r : *rows)
            {
                const int stem = r["stem"]; blocks += r["blocks"].size();
                if (stem >= 0) { stems = stems && r["name"].toString() == stemdeck::blocks::stemName (stem); seen.insert (r["name"].toString() + r["channel"].toString()); }
                std::cout << "        " << r["name"].toString() << " " << r["channel"].toString() << ": " << r["blocks"].size() << " blocks" << std::endl;
            }
        check (wanted > 0 && placed && blocks >= wanted, "share page: all " + juce::String (wanted) + " stem blocks are on it, at their places");
        check (stems && seen.size() == 8, "share page: a row for each stem of each channel, named as in Arrange (" + juce::String ((int) seen.size()) + ")");
        const auto* peaks = data["peaks"].getArray();
        int top = 0; bool inRange = peaks != nullptr;
        if (peaks != nullptr) for (const auto& v : *peaks) { top = juce::jmax (top, (int) v); inRange = inRange && (int) v >= 0 && (int) v <= 255; }
        check (inRange && peaks->size() == share::PeakFolder::countFor (seconds) && top > 40, "share page: " + juce::String (peaks != nullptr ? peaks->size() : 0) + " level values for the waveform");

        const auto html = done.file.loadFileAsString();
        bool named = html.contains ("<title>My Mix</title>") && ! html.contains ("{{");
        for (const auto& t : list.entries) named = named && html.contains (share::escaped (t.title));
        check (named && html.contains ("src=\"mix.js\"") && ! html.contains ("http://") && ! html.contains ("https://"),
               "share page: index.html names the mix and every track, and loads nothing from anywhere else");
        check (folder.getChildFile ("Read me.txt").loadFileAsString().contains (audio.getFileName()) && folder.getNumberOfChildFiles (juce::File::findFilesAndDirectories) == 4,
               "share page: four files, and the notes name them");

        // The text on its own: names that look like markup stay words.
        share::Mix odd;
        odd.title = "<script>alert(1)</script> & \"Friends\" {{TRACKS}}"; odd.audio = "mix.m4a"; odd.seconds = 3725.0; odd.bpm = 124.04;
        odd.tracks = { { 0.0, "</li><img src=x onerror=alert(1)>", "A & B" }, { 3600.4, "Late", {} } };
        odd.rows = { { "Vocals", "A", 0, { { 0.0, 10.0, 1.0, 2.0, "</script>" }, { 5.0, 5.0, 0, 0, "empty" } } } };
        const auto page = share::page (odd), js = share::dataScript (odd);
        check (! page.contains ("<script>alert") && ! page.contains ("<img") && page.contains ("&lt;script&gt;alert(1)&lt;/script&gt; &amp; &quot;Friends&quot; {{TRACKS}}")
               && page.contains ("1:00:00") && page.contains ("1:02:05"), "share page: a title or track that looks like markup is written as words");
        const auto back = juce::JSON::parse (js.fromFirstOccurrenceOf ("=", false, false).upToLastOccurrenceOf (";", false, false));
        check (! js.containsChar ('<') && back["title"].toString() == odd.title && back["names"][0].toString() == "</script>" && back["rows"][0]["blocks"].size() == 1
               && (double) back["bpm"] == 124.04, "share page: mix.js keeps such names whole and drops an empty block");

        if (pictures != juce::File())
        {
            const auto sample = pictures.getChildFile ("share-sample"); sample.deleteRecursively();
            folder.copyDirectoryTo (sample);
            std::cout << "        a copy to open: " << sample.getChildFile ("index.html").getFullPathName() << std::endl;
        }
    }

    double checkCue (const juce::File& file, const juce::String& wav, Page::Action a)
    {
        check (press (a, file).ok && file.existsAsFile(), "cue sheet exported");
        const auto lines = juce::StringArray::fromLines (file.loadFileAsString());
        int tracks = 0; std::vector<double> times; bool order = true; juce::StringArray titles;
        for (const auto& raw : lines)
        {
            const auto l = raw.trim();
            if (l.startsWith ("FILE ")) check (l == "FILE \"" + wav + "\" WAVE", "cue names the mix: " + l);
            if (l.startsWith ("TRACK ")) { ++tracks; order = order && l == "TRACK " + juce::String (tracks).paddedLeft ('0', 2) + " AUDIO"; }
            if (l.startsWith ("TITLE ") && tracks > 0) titles.add (l.fromFirstOccurrenceOf ("\"", false, false).upToLastOccurrenceOf ("\"", false, false));
            if (l.startsWith ("INDEX 01 "))
            {
                const auto p = juce::StringArray::fromTokens (l.substring (9), ":", "");
                order = order && p.size() == 3 && p[1].getIntValue() < 60 && p[2].getIntValue() < 75;
                times.push_back (p[0].getIntValue() * 60.0 + p[1].getIntValue() + p[2].getIntValue() / 75.0);
            }
        }
        std::cout << file.loadFileAsString() << file.getSiblingFile (file.getFileNameWithoutExtension() + " tracklist.txt").loadFileAsString() << std::endl;
        check (order && tracks == 2 && times.size() == 2 && times[0] == 0.0 && times[1] > 0.0, "cue: two tracks, valid times, the first at zero");
        if (songA == juce::File()) check (titles.size() == 2 && titles[0] == "Night Ferry" && titles[1] == "Glass Harbour" && file.loadFileAsString().contains ("PERFORMER \"Ann Vale\""), "cue: titles and artist");
        check (file.getSiblingFile (file.getFileNameWithoutExtension() + " tracklist.txt").existsAsFile(), "the tracklist is beside it");
        return times.size() > 1 ? times[1] : -1.0;
    }

    void checkSet (const juce::File& folder, const juce::AudioBuffer<float>& stemsSum, const juce::String& what, double limitDb)
    {
        LiveDoc doc;
        const auto als = folder.findChildFiles (juce::File::findFiles, false, "*.als");
        if (als.isEmpty() || ! parse (als[0], doc)) { check (false, what + ": could not be read back"); return; }
        const auto near = [] (double a, double b) { return std::abs (a - b) < 1.0e-3; };
        check (near (doc.bpm, 120.0) && std::any_of (doc.tempo.begin(), doc.tempo.end(), [&] (const auto& t) { return near (t.second, 124.0) && std::abs (t.first - 160.0) < 0.1; }),
               what + ": 120 BPM, stepping to 124 at beat 160");
        check (doc.locators.size() == 2 && doc.locators[0].second == e.arrangementTracklist (0.0).entries[0].title, what + ": a marker for each track");
        const auto beats = [&] (double s) { return s <= 80.0 ? s * 2.0 : 160.0 + (s - 80.0) * 124.0 / 60.0; };     // as performed above
        int clips = 0, wanted = 0; bool places = true, files = true, overlap = false, colours = true, warped = true;
        for (const auto& t : doc.tracks)
        {
            std::cout << "        " << t.name << ": ";
            double last = -1.0;
            for (const auto& c : t.clips)
            {
                std::cout << c.name << " " << juce::String (c.start, 2) << "-" << juce::String (c.end, 2) << "  ";
                ++clips; overlap = overlap || c.start < last - 1.0e-6; last = c.end;
                files = files && ! c.path.startsWithChar ('/') && folder.getChildFile (c.path).existsAsFile();
                warped = warped && c.warped && c.markers.size() >= 2;
                for (int s = 0; s < 4; ++s)
                    if (t.name.startsWith (stemdeck::blocks::stemName (s))) colours = colours && c.colour == stemdeck::ableton::nearestColour (stemdeck::tokens::blockFill (s)) && t.colour == c.colour;
            }
            std::cout << t.volume.size() << " level points" << std::endl;
        }
        for (int lane = 0; lane < View::numLanes; ++lane)
            for (const auto& c : e.arrangementView.getClips()[(size_t) lane])
            {
                MainPluginEditor::ArrangementRecorderView::LaneClip copy = c;
                stemdeck::offline::MixdownClip m;
                if (! e.arrangementView.laneAudible (lane) || ! e.mixdownClipFor (lane, copy, m)) continue;
                const bool rings = ! m.echoAutomation.empty() && std::any_of (m.echoAutomation.begin(), m.echoAutomation.end(), [] (const auto& p) { return p.second > 0.0005f; });
                if (e.arrangementView.getTrackState (lane).type != View::TrackType::StemLayer) continue;     // silent mic and send lanes are left out
                ++wanted;
                bool found = false;
                // An edge has a clip fade, or (since 2026-12-17) no fade because the block's
                // level is the live 30 ms glide to silence there: then the track's volume
                // must reach silence at that edge.
                const auto edgeOk = [&] (const LiveTrack& t, const LiveClip& k, bool start)
                {
                    if ((start ? k.fadeIn : k.fadeOut) > 0.0) return true;
                    double top = 0.0;
                    for (int i = 1; i < 20; ++i) top = juce::jmax (top, line (t.volume, k.start + (k.end - k.start) * i / 20.0));
                    const double edge = line (t.volume, start ? k.start : k.end);
                    if (edge > 0.01 * top) std::cout << "        " << t.name << " " << k.name << ": no " << (start ? "fade in" : "fade out")
                                                     << ", and the volume there is " << juce::String (edge / juce::jmax (1.0e-9, top), 3) << " of its top" << std::endl;
                    return top > 0.0 && edge <= 0.01 * top;
                };
                for (const auto& t : doc.tracks) for (const auto& k : t.clips)
                    found = found || (std::abs (k.start - beats (c.timelineStartSeconds)) < 0.03 && (rings || std::abs (k.end - beats (c.timelineEndSeconds())) < 0.03)
                                      && (rings || (edgeOk (t, k, true) && edgeOk (t, k, false))));
                places = places && found;
            }
        check (clips >= wanted && wanted > 0 && places, what + ": all " + juce::String (wanted) + " blocks are clips at their beats, with their fades or the live glide to silence");
        check (files, what + ": every clip points to a WAV in its own folder");
        check (! overlap, what + ": no two clips overlap on a track");
        check (colours && warped, what + ": stem colours right, every clip warped");
        const auto again = play (doc, folder, stemsSum.getNumSamples());
        auto atFader = again; atFader.applyGain (juce::Decibels::decibelsToGain (-6.0f));       // the master level is not in the set
        const double db = difference (stemsSum, atFader);
        check (db < limitDb, what + ": played back from its own numbers it is the mix, " + juce::String (db, 1) + " dB apart");
    }
};

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-desktop-export", "", false);
    dir.createDirectory();
    int failures = 1;
    {
        auto proc = std::make_unique<MainPluginProcessor>();
        proc->prepareToPlay (48000.0, 512);
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc->createEditor());
        auto* editor = dynamic_cast<MainPluginEditor*> (ed.get());
        if (editor == nullptr) { std::cerr << "no editor\n"; return 1; }
        ed->setSize (1280, 800);
        StemDeckArrangementTestAccess test { *proc, *editor, dir, {}, {}, {} };
        if (argc > 1 && juce::String (argv[1]).isNotEmpty()) { test.pictures = juce::File (juce::String::fromUTF8 (argv[1])); test.pictures.createDirectory(); }
        if (argc > 3) { test.songA = juce::File (juce::String::fromUTF8 (argv[2])); test.songB = juce::File (juce::String::fromUTF8 (argv[3])); }
        test.run();
        failures = test.failures;
        ed.reset();
    }
    dir.deleteRecursively();
    std::cout << (failures == 0 ? "DESKTOP_EXPORT_OK" : "DESKTOP_EXPORT_FAIL " + std::to_string (failures)) << std::endl;
    finish (failures == 0 ? 0 : 2);
}
