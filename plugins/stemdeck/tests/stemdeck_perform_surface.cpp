// The Perform surface and mixer, two ways.
//
//   StemDeckPerformSurface --measure [W] [H] [songA] [songB]
//       Opens a real window, plays two songs through the real processor at real-time
//       pace, and reports for the board, the channel page and the mixer: window paints
//       a second, paint time, and how long the UI thread keeps a message waiting.
//       Run by hand on a quiet Mac. Without songs it plays two generated grooves.
//
//   StemDeckPerformSurface [folder for pictures]
//       The contract: the zoomed waveform shows the beats the sound uses, dragging it is one
//       captured move, a section lands on the bar, the mixer's EQ, filter and meters are
//       real on every channel type, and nothing is clipped or covered at three sizes.
//       Generated songs with known beats and sections. No claim about real music.
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include "WaveformDisplay.h"
#include <iostream>
#include <thread>

namespace
{
[[noreturn]] void leave (int code) { std::cout.flush(); std::cerr.flush(); std::_Exit (code); }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
double now() { return juce::Time::getMillisecondCounterHiRes(); }

juce::File groove (const juce::File& dir, const juce::String& name, double bpm, std::array<double, 3> chord, double seconds)
{
    const int sr = 44100;
    juce::AudioBuffer<float> track (2, (int) (sr * seconds));
    juce::Random random (7);
    const double beat = 60.0 / bpm, pi2 = juce::MathConstants<double>::twoPi;
    for (int i = 0; i < track.getNumSamples(); ++i)
    {
        const double t = (double) i / sr;
        const int count = (int) (t / beat);
        const double in = t - count * beat, off = std::fmod (t + beat * 0.5, beat);
        double s = 0.75 * std::exp (-in * 22.0) * std::sin (pi2 * (52.0 * in + 4.0 * (1.0 - std::exp (-in * 40.0))));
        if (count % 2 == 1) s += 0.22 * std::exp (-in * 30.0) * (random.nextDouble() * 2.0 - 1.0);
        s += 0.07 * std::exp (-off * 70.0) * (random.nextDouble() * 2.0 - 1.0);
        for (const double hz : chord) s += (count % 4 == 0 ? 0.11 : 0.07) * std::sin (pi2 * hz * t);
        for (int ch = 0; ch < 2; ++ch) track.setSample (ch, i, (float) juce::jlimit (-1.0, 1.0, s));
    }
    const auto file = dir.getChildFile (name + ".wav");
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = file.createOutputStream())
        if (auto writer = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
            writer->writeFromAudioSampleBuffer (track, 0, track.getNumSamples());
    return file;
}

double percentile (std::vector<double> v, double p)
{
    if (v.empty()) return 0.0;
    std::sort (v.begin(), v.end());
    return v[(size_t) juce::jlimit (0, (int) v.size() - 1, (int) (p * (double) (v.size() - 1) + 0.5))];
}

// Sits where a cached image would, so every paint of the window is seen and timed.
struct PaintProbe final : juce::CachedComponentImage
{
    explicit PaintProbe (juce::Component& c) : owner (c) {}
    void paint (juce::Graphics& g) override
    {
        const double from = now();
        area += (double) g.getClipBounds().getWidth() * g.getClipBounds().getHeight();
        owner.paintEntireComponent (g, false);
        ms.push_back (now() - from); at.push_back (from);
    }
    bool invalidateAll() override { return true; }
    bool invalidate (const juce::Rectangle<int>&) override { return true; }
    void releaseResources() override {}
    void reset() { ms.clear(); at.clear(); area = 0.0; }
    juce::Component& owner;
    std::vector<double> ms, at;
    double area = 0.0;
};

void report (const char* name, MainPluginEditor& ed, PaintProbe& probe, double seconds)
{
    pump (800);
    probe.reset();
    std::atomic<bool> stop { false };
    std::vector<double> waits;                    // message thread only
    std::thread poster ([&]
    {
        while (! stop.load())
        {
            const double posted = now();
            juce::MessageManager::callAsync ([&waits, posted] { waits.push_back (now() - posted); });
            juce::Thread::sleep (7);
        }
    });
    const double from = now();
    pump ((int) (seconds * 1000.0));
    const double took = (now() - from) * 0.001;
    stop = true; poster.join(); pump (50);
    std::vector<double> gaps;
    for (size_t i = 1; i < probe.at.size(); ++i) gaps.push_back (probe.at[i] - probe.at[i - 1]);
    double busy = 0.0; for (double v : probe.ms) busy += v;
    std::cout << juce::String (name).paddedRight (' ', 9)
              << " paints/s " << juce::String ((double) probe.ms.size() / took, 1)
              << " | gap ms median " << juce::String (percentile (gaps, 0.5), 1) << " p95 " << juce::String (percentile (gaps, 0.95), 1) << " worst " << juce::String (percentile (gaps, 1.0), 1)
              << " | paint ms median " << juce::String (percentile (probe.ms, 0.5), 2) << " p95 " << juce::String (percentile (probe.ms, 0.95), 2) << " worst " << juce::String (percentile (probe.ms, 1.0), 2)
              << " | painting " << juce::String (100.0 * busy / (took * 1000.0), 1) << "% of the UI thread"
              << " | message wait ms p95 " << juce::String (percentile (waits, 0.95), 1) << " worst " << juce::String (percentile (waits, 1.0), 1) << "\n";
    juce::ignoreUnused (ed);
}

int measure (juce::StringArray args)
{
    // Measure drawing, not a neural model running beside it.
    for (const char* id : { "SATTARI_STEMDECK_NEURAL_MODEL", "SATTARI_STEMDECK_BEAT_MODEL", "SATTARI_STEMDECK_KEY_MODEL" })
        setenv (id, "/nonexistent/model.onnx", 1);
    const int W = args.size() > 0 ? args[0].getIntValue() : 1280, H = args.size() > 1 ? args[1].getIntValue() : 800;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-perform", "", false);
    dir.createDirectory();
    const auto a = args.size() > 2 ? juce::File (args[2]) : groove (dir, "Night Ferry", 120.0, { 220.0, 261.63, 329.63 }, 180.0);
    const auto b = args.size() > 3 ? juce::File (args[3]) : groove (dir, "Slow Glass", 126.0, { 233.08, 293.66, 349.23 }, 180.0);

    MainPluginProcessor proc;
    proc.setPlayConfigDetails (2, 2, 44100.0, 512);
    proc.prepareToPlay (44100.0, 512);
    proc.loadDeckFileAsync (0, a);
    proc.loadDeckFileAsync (1, b);
    std::unique_ptr<juce::AudioProcessorEditor> owned (proc.createEditor());
    auto* ed = dynamic_cast<MainPluginEditor*> (owned.get());
    if (ed == nullptr) return 1;
    // Inside a plain window: JUCE asks a cached image only for a component with a parent.
    juce::Component window;
    window.setOpaque (true);
    window.setSize (W, H);
    window.addAndMakeVisible (*ed);
    ed->setBounds (0, 0, W, H);
    window.setVisible (true);
    window.addToDesktop (juce::ComponentPeer::windowIsTemporary | juce::ComponentPeer::windowIgnoresKeyPresses);
    window.setTopLeftPosition (60, 60);
    window.setAlwaysOnTop (true);                // a covered window is not painted
    auto* probe = new PaintProbe (*ed);
    ed->setCachedComponentImage (probe);
    for (int i = 0; i < 400 && (proc.getDeckBeatGridLines (0).empty() || proc.getDeckBeatGridLines (1).empty()); ++i) pump (100);
    pump (3000);

    std::atomic<bool> stop { false };
    std::thread audio ([&]                        // the device callback, at real-time pace
    {
        juce::AudioBuffer<float> block (2, 512); juce::MidiBuffer midi;
        double due = now();
        while (! stop.load())
        {
            block.clear(); proc.processBlock (block, midi);
            due += 512.0 * 1000.0 / 44100.0;
            const double wait = due - now();
            if (wait > 0.0) std::this_thread::sleep_for (std::chrono::duration<double, std::milli> (wait)); else due = now();
        }
    });
    for (int d = 0; d < 2; ++d) { proc.seekDeckSeconds (d, 30.0); }
    for (const char* id : { "deckAPlay", "deckBPlay" }) proc.parameters().getParameter (id)->setValueNotifyingHost (1.0f);

    std::cout << W << "x" << H << " at scale " << (ed->getPeer() != nullptr ? ed->getPeer()->getPlatformScaleFactor() : 1.0)
              << ", " << a.getFileName() << " + " << b.getFileName() << "\n";
    using S = MainPluginEditor::PrimarySurface;
    ed->selectPrimarySurface (S::perform);
    report ("board", *ed, *probe, 8.0);
    if (auto* board = dynamic_cast<stemdeck::blocks::BlocksPerformView*> (ed->findChildWithID ("blocks-perform")))
        board->callbacks.onMore (0);
    report ("channel", *ed, *probe, 8.0);
    ed->selectPrimarySurface (S::mixer);
    report ("mixer", *ed, *probe, 8.0);
    stop = true; audio.join();
    owned.reset();
    dir.deleteRecursively();
    return 0;
}
// ── The contract ────────────────────────────────────────────────────────────
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) leave (1);
}

// 64 bars at 120 BPM with the same drums throughout. Pads fill bars 17 to 32 and 41 to 56,
// so there are five parts. Two minutes, so it is streamed like any real song (sections
// never appeared on those before).
juce::File arranged (const juce::File& dir, const juce::String& name, double hz)
{
    const int sr = 44100, bars = 64;
    juce::AudioBuffer<float> b (2, sr * 2 * bars);
    juce::Random random (11);
    const double pi2 = juce::MathConstants<double>::twoPi;
    for (int i = 0; i < b.getNumSamples(); ++i)
    {
        const double t = (double) i / sr, in = std::fmod (t, 0.5), off = std::fmod (t + 0.25, 0.5);
        const int beat = (int) (t * 2.0), bar = beat / 4;
        const bool full = (bar >= 16 && bar < 32) || (bar >= 40 && bar < 56);
        double s = (beat % 4 == 0 ? 0.5 : 0.4) * std::exp (-in * 22.0) * std::sin (pi2 * (52.0 * in + 4.0 * (1.0 - std::exp (-in * 40.0))));
        if (beat % 2 == 1) s += 0.12 * std::exp (-in * 30.0) * (random.nextDouble() * 2.0 - 1.0);
        s += 0.04 * std::exp (-off * 70.0) * (random.nextDouble() * 2.0 - 1.0);
        for (const double f : { hz, hz * 1.26, hz * 1.5 }) s += (full ? 0.15 : beat % 4 == 0 ? 0.02 : 0.01) * std::sin (pi2 * f * t);
        for (int ch = 0; ch < 2; ++ch) b.setSample (ch, i, (float) juce::jlimit (-1.0, 1.0, s));
    }
    const auto file = dir.getChildFile (name + ".wav");
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os = file.createOutputStream();
    if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
        w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
    return file;
}

struct Rig
{
    MainPluginProcessor proc;
    std::unique_ptr<juce::AudioProcessorEditor> owned;
    MainPluginEditor* ed = nullptr;
    stemdeck::blocks::BlocksPerformView* board = nullptr;
    juce::AudioBuffer<float> block { 2, 512 };
    juce::MidiBuffer midi;

    Rig()
    {
        proc.setPlayConfigDetails (2, 2, 44100.0, 512);
        proc.setNonRealtime (true);                         // disk streaming keeps up with the test
        proc.prepareToPlay (44100.0, 512);
        owned.reset (proc.createEditor());
        ed = dynamic_cast<MainPluginEditor*> (owned.get());
        check (ed != nullptr, "the editor opens");
        ed->setSize (1280, 800);
        board = dynamic_cast<stemdeck::blocks::BlocksPerformView*> (ed->findChildWithID ("blocks-perform"));
        check (board != nullptr, "Perform opens on the board");
    }
    void run (int blocks, int size = 512)
    {
        juce::AudioBuffer<float> part (block.getArrayOfWritePointers(), 2, size);
        for (int i = 0; i < blocks; ++i) { part.clear(); proc.processBlock (part, midi); }
    }
    void load (int slot, const juce::File& f)
    {
        proc.loadDeckFileAsync (slot, f);
        until ([&] { return juce::File (proc.getDeckPath (slot)) == f && proc.getDeckBeatGridLines (slot).size() > 8; }, "channel " + juce::String (slot + 1) + " loads and finds its beats");
        proc.cancelDeckAiStems (slot);
    }
    template <typename Done> void until (Done&& done, const juce::String& what)
    {
        for (int i = 0; i < 2400 && ! done(); ++i) { run (1); pump (50); }
        check (done(), what);
    }
    void set (const char* id, float norm) { proc.parameters().getParameter (id)->setValueNotifyingHost (norm); }
    double at (int slot) { return proc.getDeckPlayheadSeconds (slot); }
    void settle() { run (2); pump (300); }                  // the model is pushed by a 10 Hz timer
};

juce::MouseEvent mouse (juce::Component& c, juce::Point<int> down, juce::Point<int> at, bool dragged)
{
    const auto t = juce::Time::getCurrentTime();
    return { juce::Desktop::getInstance().getMainMouseSource(), at.toFloat(), juce::ModifierKeys::leftButtonModifier,
             juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, juce::MouseInputSource::defaultRotation,
             juce::MouseInputSource::defaultTiltX, juce::MouseInputSource::defaultTiltY, &c, &c, t, down.toFloat(), t, 1, dragged };
}

int seeksIn (const std::vector<stemdeck::events::Event>& events)
{
    int n = 0;
    for (const auto& e : events)
        n += e.type == stemdeck::events::EventType::transport && e.transport.action == stemdeck::events::TransportAction::seek;
    return n;
}

// Nothing on this page is clipped, covers anything else, or is too small to hit.
void tidy (juce::Component& page, const juce::String& where)
{
    for (int i = 0; i < page.getNumChildComponents(); ++i)
    {
        auto* c = page.getChildComponent (i);
        if (! c->isVisible() || c->getBounds().isEmpty()) continue;
        const auto name = c->getTitle().isNotEmpty() ? c->getTitle() : c->getName();
        if (! page.getLocalBounds().contains (c->getBounds())) check (false, where + ": " + name + " is clipped, " + c->getBounds().toString());
        if (dynamic_cast<juce::Slider*> (c) != nullptr && c->getHeight() < 24) check (false, where + ": " + name + " is too thin to hit, " + c->getBounds().toString());
        if (dynamic_cast<juce::Slider*> (c) != nullptr || dynamic_cast<juce::Button*> (c) != nullptr)
            if (name.isEmpty()) check (false, where + ": a control has no name at " + c->getBounds().toString());
        for (int k = i + 1; k < page.getNumChildComponents(); ++k)
        {
            auto* o = page.getChildComponent (k);
            if (o->isVisible() && c->getBounds().intersects (o->getBounds()))
                check (false, where + ": " + name + " " + c->getBounds().toString() + " overlaps " + o->getTitle() + " " + o->getBounds().toString());
        }
    }
    check (true, where + ": nothing clipped, covered or too small");
}

void picture (juce::Component& c, const juce::File& dir, const juce::String& name)
{
    if (dir == juce::File()) return;
    dir.createDirectory();
    const auto f = dir.getChildFile (name + ".png"); f.deleteFile();
    juce::FileOutputStream os (f);
    juce::PNGImageFormat().writeImageToStream (c.createComponentSnapshot (c.getLocalBounds()), os);
}

int contract (const juce::File& pictures)
{
    for (const char* id : { "SATTARI_STEMDECK_NEURAL_MODEL", "SATTARI_STEMDECK_BEAT_MODEL", "SATTARI_STEMDECK_KEY_MODEL" })
        setenv (id, "/nonexistent/model.onnx", 1);
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-surface", "", false);
    dir.createDirectory();
    const auto songA = arranged (dir, "Night Ferry", 220.0);
    const auto songB = arranged (dir, "A Very Long Song Name That Will Not Fit In Any Column (Extended Warehouse Mix) [Remastered]", 246.94);

    Rig rig;
    auto& proc = rig.proc; auto& board = *rig.board; auto& wave = board.zoomedWave();
    using namespace stemdeck::blocks;
    using S = MainPluginEditor::PrimarySurface;

    std::cout << "idle\n";
    rig.settle();
    check (! wave.isVisible(), "no song: no waveform strip, the board stays calm");

    std::cout << "two channels, zoomed\n";
    rig.load (0, songA); rig.load (1, songB);
    rig.until ([&] { return wave.lane (0).detail != nullptr && wave.lane (1).detail != nullptr && board.getModel().channels[0].sections != nullptr && board.getModel().channels[1].sections != nullptr; },
               "both waveforms and both sets of sections arrive");
    check (wave.isVisible() && wave.getHeight() >= 60, "the strip is shown (" + wave.getBounds().toString() + ")");
    for (int slot = 0; slot < 2; ++slot)
    {
        // The beats the channel plays on and Line up moves by (DeckBarGrid, 2026-12-17).
        const auto sound = proc.getDeckBarGrid (slot).seconds;
        const auto& drawn = wave.lane (slot).grid->seconds;
        bool same = sound.size() == drawn.size();
        for (size_t i = 0; same && i < drawn.size(); ++i) same = std::abs (sound[i] - drawn[i]) < 1.0e-6;
        check (same, "lane " + juce::String (slot + 1) + " draws the " + juce::String ((int) drawn.size()) + " beats the sound uses");
        // And the picture is where the sound is: wherever a line falls on a generated kick,
        // the drawn peaks rise on that line, not before it. (Whether the beat tracker put the
        // line on the kick is the analysis's job; it is printed, not judged, here.)
        const auto& d = *wave.lane (slot).detail;
        int close = 0, onKick = 0, lines = 0, bareMisses = 0;
        // Where the loud pads play just before a kick, pad and kick can partly cancel in the
        // peak, so a miss there is the test signal. Where only the drums play, none is allowed.
        const auto padsLoud = [] (double t) { const int bar = (int) (t / 2.0); return (bar >= 16 && bar < 32) || (bar >= 40 && bar < 56); };
        for (size_t i = 8; i < drawn.size(); ++i, ++lines)
        {
            const double b = std::round (drawn[i] / 0.5) * 0.5;      // the nearest generated kick
            if (std::abs (drawn[i] - b) >= 0.015) continue;
            ++onKick;
            const float before = WaveDetail::peakBetween (d.mix, (b - 0.03) * d.binsPerSecond, (b - 0.005) * d.binsPerSecond);
            const float after  = WaveDetail::peakBetween (d.mix, b * d.binsPerSecond, (b + 0.02) * d.binsPerSecond);
            if (after > before + 0.15f) ++close;   // the kick adds about 0.4 on top of whatever plays
            else
            {
                bareMisses += (padsLoud (b - 0.03) || padsLoud (b + 0.02)) ? 0 : 1;
                std::cout << "       miss at " << b << " s: " << before << " -> " << after << (padsLoud (b - 0.03) ? " (pads loud)" : "") << "\n";
            }
        }
        std::cout << "       analysis: " << proc.getDeckAnalysis (slot).detectedBpm << " BPM, line spacing " << (drawn[9] - drawn[8])
                  << " s, " << onKick << " of " << lines << " lines on a generated kick\n";
        check (onKick >= 20 && bareMisses == 0 && close * 10 >= onKick * 9, "the drawn kicks rise on their lines (" + juce::String (close) + " of " + juce::String (onKick) + ")");
    }

    std::cout << "the channel wave page marks bars on the count Line up uses\n";
    {
        // Given a count, a line opens a bar where the count is a whole bar, not every 4th line.
        // Here the first bar is the third line and bars are 3 beats: bars on lines 2 and 5.
        // The old rule (every 4th line from index 0) marked 0 and 4.
        juce::AudioFormatManager formats; juce::AudioThumbnailCache cache (1);
        WaveformDisplay unit (formats, cache, "A");
        unit.setBeatGrid ({ 0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0 }, { -2.0, -1.0, 0.0, 1.0, 2.0, 3.0, 4.0 }, 3);
        juce::String marked;
        for (size_t i = 0; i < 7; ++i) if (unit.beatOpensBar (i)) marked << (marked.isEmpty() ? "" : " ") << (int) i;
        check (marked == "2 5", "3-beat bars from the third line are drawn on lines 2 and 5 (drew " + marked + ")");
        unit.setBeatGridSeconds ({ 0.0, 0.5, 1.0, 1.5, 2.0, 2.5 });
        unit.setBeatSyncState (false, 1);
        check (! unit.beatOpensBar (0) && unit.beatOpensBar (1) && unit.beatOpensBar (5), "without a count, every 4th line from the downbeat index, as before");
    }

    std::cout << "it moves with the sound and is not redrawn\n";
    proc.seekDeckSeconds (0, 40.0); proc.seekDeckSeconds (1, 40.0);
    rig.set ("deckAPlay", 1.0f); rig.set ("deckBPlay", 1.0f);
    rig.settle();
    const float scale = 1.0f;
    auto shot = [&] { return wave.createComponentSnapshot (wave.getLocalBounds(), true, scale); };
    board.step (512.0 / 44100.0); (void) shot();          // the frame timer has caught up with the seek
    const int tiles = wave.tilesDrawn();
    wave.lastReset = {};
    double worst = 0.0;
    for (int f = 0; f < 60; ++f)
    {
        rig.run (1); board.step (512.0 / 44100.0); (void) shot();
        for (int i = 0; i < 2; ++i) worst = juce::jmax (worst, std::abs (wave.drawnPosition (i) - rig.at (i)));
    }
    check (worst < 0.03, "drawn within " + juce::String (worst * 1000.0, 1) + " ms of the playhead for 60 blocks");
    check (wave.tilesDrawn() - tiles <= 4, "60 moving frames drew " + juce::String (wave.tilesDrawn() - tiles) + " new tiles" + (wave.lastReset.isEmpty() ? juce::String() : ", thrown away for " + wave.lastReset));
    {
        // The line on screen is where the beat is: look for it in the picture.
        rig.set ("deckAPlay", 0.0f); rig.set ("deckBPlay", 0.0f); rig.settle(); board.step (0.0);
        const auto img = shot();
        int found = 0, looked = 0;
        const auto lane = wave.laneBounds (0); const auto& g = *wave.lane (0).grid;
        const int left = wave.playheadX() - lane.getX();
        for (size_t i = (size_t) (g.firstDownbeat % g.meter); i < g.seconds.size(); i += (size_t) g.meter)
        {
            const double t = g.seconds[i], per = (wave.secondsAt (0, wave.playheadX() + 100) - wave.secondsAt (0, wave.playheadX())) / 100.0;
            const int x = wave.playheadX() + juce::roundToInt ((t - wave.drawnPosition (0)) / per);
            if (x < lane.getX() + 20 || x > lane.getRight() - 20 || std::abs (x - wave.playheadX()) < 8) continue;
            ++looked;
            float darkest = 1.0f;
            for (int dx = -2; dx <= 1; ++dx) darkest = juce::jmin (darkest, img.getPixelAt (x + dx, lane.getY() + 22).getBrightness());
            if (darkest < 0.6f) ++found;
        }
        juce::ignoreUnused (left);
        check (looked >= 3 && found == looked, "bar lines are drawn on the bars (" + juce::String (found) + " of " + juce::String (looked) + ")");
    }

    std::cout << "a drag is one captured move\n";
    check (proc.beginMasterRecording (dir.getChildFile ("take.wav")), "a take starts");
    rig.run (4);
    {
        const double was = rig.at (1), per = wave.secondsAt (1, wave.playheadX() + 1) - wave.secondsAt (1, wave.playheadX());
        const int seeks = seeksIn (proc.getIntentCaptureSnapshot());
        const auto from = wave.laneBounds (1).getCentre();
        wave.mouseDown (mouse (wave, from, from, false));
        for (int dx = 10; dx <= 60; dx += 10) wave.mouseDrag (mouse (wave, from, from.translated (dx, 0), true));
        rig.run (2);
        check (std::abs (rig.at (1) - was) < 0.001, "nothing moves until you let go");
        wave.mouseUp (mouse (wave, from, from.translated (60, 0), true));
        rig.run (2);
        check (std::abs (rig.at (1) - (was - 60.0 * per)) < 0.002, "the lower channel moved " + juce::String (60.0 * per * 1000.0, 0) + " ms with the hand");
        check (seeksIn (proc.getIntentCaptureSnapshot()) == seeks + 1, "one move in the take");
    }

    std::cout << "sections, tapped\n";
    {
        const auto sections = *board.getModel().channels[0].sections;
        juce::String list; for (const auto& s : sections) list << s.name << " " << juce::String (s.start, 2) << "  ";
        std::cout << "       " << list << "\n";
        check (sections.size() == 5, "the five parts of the generated song are found");
        const double want[] { 0.0, 32.0, 64.0, 80.0, 112.0 };
        for (size_t i = 0; i < 5; ++i) 
        {
            // Which beat is the "one" is the analysis's guess, so a part may start up to a bar off.
            const auto& g = *wave.lane (0).grid;
            const auto b = beatAt (g, sections[i].start + 0.001);
            check (std::abs (sections[i].start - want[i]) < 2.0 && b.inBar == 0, sections[i].name + " starts on a bar line, where the song was made to change");
        }
        auto& strip = *board.positionStrip (0);
        check (strip.sectionAt (strip.markX (2)) == 2, "its mark can be hit");
        const int seeks = seeksIn (proc.getIntentCaptureSnapshot());
        strip.mouseDown (mouse (strip, { strip.markX (2), strip.getHeight() / 2 }, { strip.markX (2), strip.getHeight() / 2 }, false));
        rig.run (2);
        check (std::abs (rig.at (0) - sections[2].start) < 0.003, "stopped: lands on the bar line (" + juce::String (rig.at (0), 3) + ")");
        check (seeksIn (proc.getIntentCaptureSnapshot()) == seeks + 1, "through the captured seek");
        rig.set ("deckAPlay", 1.0f); rig.run (70);
        const auto& g = *wave.lane (0).grid;
        const auto before = beatAt (g, rig.at (0));
        strip.mouseDown (mouse (strip, { strip.markX (3), strip.getHeight() / 2 }, { strip.markX (3), strip.getHeight() / 2 }, false));
        rig.run (1);
        const auto after = beatAt (g, rig.at (0));
        const double slip = std::remainder ((after.inBar + after.phase) - (before.inBar + before.phase) - 512.0 / 44100.0 * 2.0, 4.0);
        check (std::abs (rig.at (0) - sections[3].start) < 1.05, "playing: lands at the next part (" + juce::String (rig.at (0), 3) + ")");
        check (std::abs (slip) < 0.02, "and keeps its place in the bar (slip " + juce::String (slip * 500.0, 1) + " ms)");

        // The same sections, spelled out on the channel's own page.
        board.callbacks.onMore (0); pump (300);
        auto* page = dynamic_cast<BlocksChannelView*> (rig.ed->findChildWithID ("blocks-channel"));
        check (page != nullptr && page->isVisible() && page->sectionRow().count() == 5, "the channel page lists them");
        rig.set ("deckAPlay", 0.0f); rig.run (2);
        page->sectionRow().part (1).triggerClick(); pump (100); rig.run (2);
        check (std::abs (rig.at (0) - sections[1].start) < 0.003, "and its button jumps there too");
        tidy (*page, "channel page 1280x800");
        rig.ed->selectPrimarySurface (S::perform); pump (200);
    }

    std::cout << "the mixer moves the sound, and the take has it\n";
    proc.stopMasterRecording(); rig.run (2);                 // channels join between takes, not in one
    const int input = proc.addChannel (ChannelType::input), keys = proc.addChannel (ChannelType::midiInstrument);
    check (input >= 0 && keys >= 0, "an input and an instrument join");
    check (proc.beginMasterRecording (dir.getChildFile ("take2.wav")), "a second take starts");
    rig.run (4);
    rig.ed->selectPrimarySurface (S::mixer); rig.settle();
    auto* mixer = dynamic_cast<MixerView*> (rig.ed->findChildWithID ("mixer-workspace"));
    check (mixer != nullptr && mixer->isVisible(), "the mixer opens");
    if (mixer == nullptr) leave (1);
    rig.until ([&] { return mixer->numStrips() == (int) board.getModel().channels.size() && mixer->numStrips() >= 4; },
               "the mixer shows every channel (" + juce::String (mixer->numStrips()) + " strips, " + juce::String ((int) board.getModel().channels.size())
               + " on the board, " + juce::String (proc.getNumChannels()) + " in the processor)");
    auto stripOf = [&] (int channel)
    {
        const auto id = proc.getChannelId (channel);
        for (int i = 0; i < (int) board.getModel().channels.size(); ++i) if (board.getModel().channels[(size_t) i].id == (juce::int64) id) return i;
        return -1;
    };
    const auto tones = { MixerView::high, MixerView::mid, MixerView::low, MixerView::filter };
    {
        const auto before = proc.getIntentCaptureEventCount();
        for (const auto t : tones) mixer->tone (0, t)->setValue (0.25, juce::sendNotificationSync);
        for (const char* id : { "deckAHigh", "deckAMid", "deckALow", "deckAFilter" })
            check (std::abs (proc.parameters().getParameter (id)->getValue() - 0.25f) < 0.01f, juce::String (id) + " follows the mixer");
        rig.run (2);
        check (proc.getIntentCaptureEventCount() >= before + 4, "four moves on a track are in the take");
        for (const auto t : tones) mixer->tone (0, t)->setValue (0.5, juce::sendNotificationSync);
    }
    for (const int c : { input, keys })
    {
        const int strip = stripOf (c);
        check (strip >= 0 && mixer->tone (strip, MixerView::low) != nullptr, "strip for channel " + juce::String (c + 1));
        const auto before = proc.getIntentCaptureEventCount();
        for (const auto t : tones) mixer->tone (strip, t)->setValue (0.25, juce::sendNotificationSync);
        rig.run (2);
        float high = 0, mid = 0, low = 0, filter = 0;
        auto* body = proc.getChannelBody (c);
        if (auto* in = dynamic_cast<InputBody*> (body))          { high = in->getHighDb(); mid = in->getMidDb(); low = in->getLowDb(); filter = in->getFilter(); }
        if (auto* mi = dynamic_cast<MidiInstrumentBody*> (body)) { high = mi->getHighDb(); mid = mi->getMidDb(); low = mi->getLowDb(); filter = mi->getFilter(); }
        check (std::abs (high + 12.0f) < 0.1f && std::abs (mid + 12.0f) < 0.1f && std::abs (low + 12.0f) < 0.1f && std::abs (filter - 0.25f) < 0.01f,
               juce::String (c == input ? "input" : "instrument") + ": high, mid, low and filter reach the sound");
        check (proc.getIntentCaptureEventCount() >= before + 4, "and are in the take");
        for (const auto t : tones) mixer->tone (strip, t)->setValue (0.5, juce::sendNotificationSync);
    }
    proc.stopMasterRecording();

    std::cout << "meters\n";
    {
        proc.seekDeckSeconds (0, 40.0); rig.set ("deckAPlay", 1.0f);
        rig.run (90); pump (200); mixer->step (0.016);
        const float loud = juce::jmax (proc.getChannelMeter (0, 0), proc.getChannelMeter (0, 1));
        check (loud > 0.2f && loud < 1.5f, "a playing track reads " + juce::String (juce::Decibels::gainToDecibels (loud), 1) + " dB");
        check (mixer->meter (0)->peakShown (0) > 0.2f, "and the mixer shows it");
        check (proc.getChannelMeter (proc.getChannelSlot (keys), 0) == 0.0f, "a silent instrument reads nothing (it used to show 60%)");
        auto fall = [&] (int size)
        {
            proc.seekDeckSeconds (0, 40.0); rig.set ("deckAPlay", 1.0f); rig.run (90);
            rig.set ("deckAPlay", 0.0f); rig.run (20);               // the stop fade is over
            const float from = proc.getChannelMeter (0, 0);
            rig.run (44100 / 2 / size, size);
            return juce::Decibels::gainToDecibels (from, -200.0f) - juce::Decibels::gainToDecibels (proc.getChannelMeter (0, 0), -200.0f);
        };
        const float big = fall (512), small = fall (64);
        check (std::abs (big - 12.0f) < 0.5f && std::abs (small - 12.0f) < 0.5f,
               "falls 24 dB a second whatever the block size (" + juce::String (big, 1) + " and " + juce::String (small, 1) + " dB in half a second)");
    }

    std::cout << "four channels, an input, an instrument and an idle one\n";
    // The processor starts with idle channels; two of them get songs, the rest stay idle.
    std::vector<int> spare;
    for (int c = 0; c < proc.getNumChannels(); ++c)
        if (proc.getChannelType (c) == ChannelType::trackDeck && proc.getDeckPath (proc.getChannelSlot (c)).isEmpty()) spare.push_back (c);
    while (spare.size() < 3) { const int c = proc.addChannel(); if (c < 0) break; spare.push_back (c); }
    check (spare.size() >= 3, "two channels to fill and one left idle (" + juce::String ((int) spare.size()) + " free)");
    const int third = spare[0], fourth = spare[1];

    // A channel page left open stays open: Perform comes back on it, not on an empty board.
    rig.ed->selectPrimarySurface (S::perform); rig.settle();
    if (auto* page = rig.ed->findChildWithID ("blocks-channel"))
        check (page->isVisible() && page->getWidth() > 0 && ! board.isVisible(), "Perform comes back on the channel page that was left open");
    else check (false, "Perform comes back on the channel page that was left open");
    rig.ed->showChannelBoard(); rig.settle();                // its "Board" button

    // Stay on the mixer, load the third and fourth songs there, resize there, then go to
    // Perform: the board and its waveform strip are there with no extra step.
    rig.ed->selectPrimarySurface (S::mixer); rig.settle();
    rig.load (proc.getChannelSlot (third), songB); rig.load (proc.getChannelSlot (fourth), songA);
    for (const auto size : { juce::Point<int> (1280, 800), juce::Point<int> (1680, 1050), juce::Point<int> (1024, 630) })
    {
        rig.ed->setSize (size.x, size.y); rig.settle();          // resized while the mixer is showing
        const auto name = juce::String (size.x) + "x" + juce::String (size.y);
        rig.ed->selectPrimarySurface (S::perform); rig.settle();
        check (board.isVisible() && board.getWidth() > 0, "from the mixer, Perform shows the board at " + name);
        tidy (board, "board " + name);
        check (wave.isVisible() && wave.getHeight() >= 60, "the waveform keeps its place at " + name + " (" + juce::String (wave.getHeight()) + " px)");
        picture (*rig.ed, pictures, "board-" + name);
        rig.ed->selectPrimarySurface (S::mixer); rig.settle();
        tidy (*mixer, "mixer " + name);
        int shown = 0;
        for (int i = 0; i < mixer->numStrips(); ++i)
        {
            if (! mixer->level (i)->isVisible()) continue;
            ++shown;
            for (const auto t : tones) check (mixer->tone (i, t)->isVisible(), "strip " + juce::String (i + 1) + " has its tone controls at " + name);
            check (mixer->meter (i)->isVisible() && mixer->meter (i)->getHeight() >= 90, "and a meter worth reading");
        }
        check (shown >= 3, juce::String (shown) + " strips fit");
        picture (*rig.ed, pictures, "mixer-" + name);
        rig.ed->selectPrimarySurface (S::perform); board.callbacks.onMore (1); rig.settle();
        if (auto* page = rig.ed->findChildWithID ("blocks-channel")) { tidy (*page, "channel " + name); picture (*rig.ed, pictures, "channel-" + name); }
        rig.ed->showChannelBoard(); rig.ed->selectPrimarySurface (S::mixer); rig.settle();   // the next size starts on the mixer
    }
    dir.deleteRecursively();
    std::cout << "PERFORM_SURFACE_OK\n";
    return 0;
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    juce::StringArray args;
    for (int i = 1; i < argc; ++i) args.add (argv[i]);
    if (args.size() > 0 && args[0] == "--measure") { args.remove (0); leave (measure (args)); }
    leave (contract (args.isEmpty() ? juce::File() : juce::File::getCurrentWorkingDirectory().getChildFile (args[0])));
}
