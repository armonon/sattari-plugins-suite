// The phone app from end to end, through its real buttons: load two songs, line
// them up, switch stems, record, edit, aim the export at a loudness, then read the
// written file back and measure it.
//
//   StemDeckMobileFlow                        two generated grooves (124 and 128 BPM)
//   StemDeckMobileFlow songA songB [seconds]  real songs; prints what it measures
//
// The audio callback runs on its own thread at real-time pace, as on a phone, so
// moves land between blocks while the screen is being used.
#include "MainPluginProcessor.h"
#include "MobilePluginEditor.h"
#include "MobileArrangement.h"
#include "MobileChannelCard.h"
#include "MobileLibrary.h"
#include "LoudnessMeter.h"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace
{
int checks = 0, failures = 0;
void check (bool ok, const juce::String& what)
{
    ++checks; if (! ok) ++failures;
    std::cout << (ok ? "  ok    " : "  FAIL  ") << what << "\n" << std::flush;
}
void info (const juce::String& what) { std::cout << "  info  " << what << "\n" << std::flush; }
void pump (int ms)
{
    const auto until = juce::Time::getMillisecondCounterHiRes() + ms;
    while (juce::Time::getMillisecondCounterHiRes() < until) juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
}
template <class F> bool waitFor (F done, int ms)
{
    const auto until = juce::Time::getMillisecondCounterHiRes() + ms;
    while (! done()) { if (juce::Time::getMillisecondCounterHiRes() > until) return false; pump (20); }
    return true;
}
juce::Component* find (juce::Component& c, const juce::String& title)
{
    if (! c.isVisible()) return nullptr;
    if (c.getTitle() == title || c.getName() == title) return &c;
    for (auto* child : c.getChildren()) if (auto* found = find (*child, title)) return found;
    return nullptr;
}
template <class T> T* findType (juce::Component& c)
{
    if (auto* t = dynamic_cast<T*> (&c)) return t;
    for (auto* child : c.getChildren()) if (auto* t = findType<T> (*child)) return t;
    return nullptr;
}
bool press (juce::Component& root, const juce::String& title)
{
    auto* b = dynamic_cast<juce::Button*> (find (root, title));
    const bool ok = b != nullptr && b->isEnabled();
    if (ok) { b->triggerClick(); pump (120); }
    check (ok, "press \"" + title + "\"");
    return ok;
}
bool firstMenuItem (juce::Component& root, const juce::String& title)
{
    auto* b = dynamic_cast<juce::Button*> (find (root, title));
    if (b == nullptr || ! b->isEnabled() || ! b->onClick) return false;
    b->onClick();
    auto* menu = juce::Component::getCurrentlyModalComponent();
    if (menu == nullptr) return false;
    menu->keyPressed (juce::KeyPress (juce::KeyPress::downKey));
    menu->keyPressed (juce::KeyPress (juce::KeyPress::returnKey));
    pump (150);
    return true;
}
constexpr double kRate = 44100.0;
constexpr int kBlock = 256;

juce::File groove (const juce::File& dir, const juce::String& name, double bpm, double root)
{
    const int length = (int) (kRate * 48.0);
    juce::AudioBuffer<float> audio (2, length); audio.clear();
    juce::Random noise (7);
    const double beat = 60.0 / bpm;
    for (int i = 0; i < length; ++i)
    {
        const double t = i / kRate, at = std::fmod (t, beat), half = std::fmod (t + beat / 2, beat);
        const int bar = (int) (t / (beat * 4));
        double v = 0.75 * std::exp (-at * 16) * std::sin (2 * juce::MathConstants<double>::pi * (48 * at + 5 * (1 - std::exp (-at * 45))));
        v += 0.18 * std::exp (-half * 70) * (noise.nextDouble() * 2 - 1);
        const double step = root * (bar % 4 == 2 ? 1.189207 : bar % 4 == 3 ? 0.890899 : 1.0);
        v += 0.14 * std::sin (2 * juce::MathConstants<double>::pi * step * t) * (1 - std::exp (-at * 12));
        for (double ratio : { 4.0, 4.756828, 5.993228 }) v += 0.045 * std::sin (2 * juce::MathConstants<double>::pi * step * ratio * t);
        audio.setSample (0, i, (float) v); audio.setSample (1, i, (float) v);
    }
    const auto file = dir.getChildFile (name + ".wav");
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (kRate).withNumChannels (2).withBitsPerSample (24));
    return writer != nullptr && writer->writeFromAudioSampleBuffer (audio, 0, length) ? file : juce::File();
}
bool read (const juce::File& file, juce::AudioBuffer<float>& audio, double& rate, int& bits)
{
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr) return false;
    audio.setSize (2, (int) reader->lengthInSamples); rate = reader->sampleRate; bits = (int) reader->bitsPerSample;
    return reader->read (&audio, 0, audio.getNumSamples(), 0, true, true);
}
// How far B's hits sit from A's, in ms, from the two channels' own recordings.
double hitsApart (const juce::File& a, const juce::File& b)
{
    juce::AudioBuffer<float> x, y; double rate = 0; int bits = 0;
    if (! read (a, x, rate, bits) || ! read (b, y, rate, bits)) return 1.0e9;
    const int hop = (int) (rate / 1000.0);
    // Where the top end jumps: hats and clicks, sharp to a millisecond. (Plain level
    // follows the waves of the bass note instead, and read 139 ms on two grooves
    // whose hits were 1 ms apart.)
    const auto onsets = [hop] (const juce::AudioBuffer<float>& s)
    {
        const float* d = s.getReadPointer (0);
        std::vector<double> e, out; double top = 0;
        for (int i = 2; i + hop < s.getNumSamples(); i += hop)
        {
            double sum = 0; for (int k = i; k < i + hop; ++k) { const double v = d[k] - 2.0 * d[k - 1] + d[k - 2]; sum += v * v; }
            e.push_back (std::sqrt (sum)); top = juce::jmax (top, e.back());
        }
        for (size_t i = 3; i < e.size(); ++i) out.push_back (juce::jmax (0.0, e[i] - juce::jmax (e[i - 1], e[i - 2], e[i - 3]) - .02 * top));
        return out;
    };
    const auto p = onsets (x), q = onsets (y); const int n = (int) juce::jmin (p.size(), q.size());
    double best = -1; int at = 0;
    for (int lag = -200; lag <= 200; ++lag)
    {
        double sum = 0; for (int i = juce::jmax (0, -lag); i < n && i + lag < n; ++i) sum += p[(size_t) i] * q[(size_t) (i + lag)];
        if (sum > best) { best = sum; at = lag; }
    }
    return at;
}
// The phone's audio device.
struct Device
{
    explicit Device (MainPluginProcessor& p) : processor (p), thread ([this] { run(); }) {}
    ~Device() { stop = true; thread.join(); }
    void run()
    {
        juce::AudioBuffer<float> audio (juce::jmax (2, processor.getTotalNumInputChannels(), processor.getTotalNumOutputChannels()), kBlock); juce::MidiBuffer midi;
        auto next = juce::Time::getMillisecondCounterHiRes();
        while (! stop)
        {
            audio.clear(); midi.clear();
            { const juce::ScopedLock lock (processor.getCallbackLock()); processor.processBlock (audio, midi); }
            peak = juce::jmax (peak.load(), audio.getMagnitude (0, kBlock));
            next += 1000.0 * kBlock / kRate;
            const auto now = juce::Time::getMillisecondCounterHiRes();
            if (next < now - 200) next = now;             // a busy Mac: do not sprint to catch up
            if (next > now) juce::Thread::sleep ((int) (next - now) + 1);
        }
    }
    MainPluginProcessor& processor; std::atomic<bool> stop { false }; std::atomic<float> peak { 0.0f }; std::thread thread;
};
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("songboard-flow-" + juce::Uuid().toString());
    root.createDirectory(); setenv ("STEMDECK_MOBILE_DATA_DIR", root.getFullPathName().toRawUTF8(), 1);
    setenv ("STEMDECK_PREVIEW_SAFE_TOP", "59", 1); setenv ("STEMDECK_PREVIEW_SAFE_BOTTOM", "34", 1);
    const bool real = argc > 2;
    const int seconds = argc > 3 ? juce::String (argv[3]).getIntValue() : 10;
    const auto a = real ? juce::File (argv[1]) : groove (root, "Night Ferry", 124.0, 55.0);
    const auto b = real ? juce::File (argv[2]) : groove (root, "Slow Glass", 128.0, 65.4);
    std::cout << (real ? "REAL SONGS: " : "GENERATED AUDIO: ") << a.getFileNameWithoutExtension() << " + " << b.getFileNameWithoutExtension() << "\n";
    {
        // The two songs are already in the library, and safely on disk, before the app opens.
        MobileLibraryStore store (root); store.addFile (a); store.addFile (b);
        check (waitFor ([&] { return store.getEntries().size() >= 2; }, 60000), "both songs are in the library"); pump (500);
    }
    {
        MainPluginProcessor processor; processor.setPlayConfigDetails (processor.getTotalNumInputChannels(), processor.getTotalNumOutputChannels(), kRate, kBlock);
        processor.prepareToPlay (kRate, kBlock);
        MobilePluginEditor editor (processor);
        editor.setSize (390, 844); editor.addToDesktop (juce::ComponentPeer::windowIsTemporary); editor.setVisible (true);
        Device device (processor);
        pump (300);

        // ── Load a song on A and one on B ───────────────────────────────────
        press (editor, "Channel A"); press (editor, "Choose audio for channel A");
        editor.openLibraryEntryForPreview (a); press (editor, "Load on channel A");
        check (waitFor ([&] { return processor.getDeckStemReadiness (0).sourcePlayable; }, 20000), "channel A can play");
        press (editor, "Channel B"); press (editor, "Choose audio for channel B");
        editor.openLibraryEntryForPreview (b); press (editor, "Load on channel B");
        check (waitFor ([&] { return processor.getDeckStemReadiness (1).sourcePlayable; }, 20000), "channel B can play");
        check (waitFor ([&] { return processor.getDeckAnalysis (0).detectedBpm > 1 && processor.getDeckAnalysis (1).detectedBpm > 1; }, 120000), "both tempos found");
        info ("A " + juce::String (processor.getDeckAnalysis (0).detectedBpm, 2) + " BPM, B " + juce::String (processor.getDeckAnalysis (1).detectedBpm, 2) + " BPM");
        if (! real) check (std::abs (processor.getDeckAnalysis (0).detectedBpm - 124) < .3 && std::abs (processor.getDeckAnalysis (1).detectedBpm - 128) < .3, "the two tempos are the ones that were written");
        {
            // The first song loaded from the phone's library sets the project tempo
            // (MainPluginProcessor::noteUserSongLoad, its 30 Hz timer writes it), even though
            // B was dropped before A's tempo was known. Nothing has played yet.
            auto project = [&] { return processor.parameters().getRawParameterValue ("masterBpm")->load(); };
            auto songA = [&] { return std::round (processor.parameters().getRawParameterValue ("deckABpm")->load() * 100.0f) / 100.0f; };
            const bool set = waitFor ([&] { return std::abs (project() - songA()) < .006f; }, 3000);
            info ("project " + juce::String (project(), 2) + " BPM, channel A " + juce::String (songA(), 2) + " BPM");
            check (set && (real || std::abs (songA() - 120.0f) > .5f), "the first song loaded on the phone sets the project tempo");
        }

        // ── Play together and line up ───────────────────────────────────────
        press (editor, "Play or pause session"); pump (600);
        press (editor, "Line up the beats of the two channels"); pump (1500);
        stemdeck::mobile::ChannelFacts facts (processor);
        const auto inTime = [&] { const auto match = facts.crossfade (facts.all()).match; return match.state == stemdeck::blocks::BeatMatch::State::good; };
        check (waitFor (inTime, 4000), "the screen says the beats line up (\"" + facts.crossfade (facts.all()).match.text + "\")");
        check (device.peak > .05f, "sound comes out");

        // ── Record while mixing ─────────────────────────────────────────────
        if (auto* fader = dynamic_cast<juce::Slider*> (find (editor, "Crossfader between A and B"))) fader->setValue (0.0, juce::sendNotificationSync); else check (false, "crossfader");
        press (editor, "Record this mix"); check (processor.isMasterRecording(), "recording started");
        pump (seconds * 300);
        press (editor, "Channel A"); press (editor, "Vocals, channel A, on");
        check (waitFor ([&] { return processor.isStemMuted (0, 3); }, 500), "the vocal of A is off"); pump (600);
        press (editor, "Vocals, channel A, off");
        check (waitFor ([&] { return ! processor.isStemMuted (0, 3); }, 500), "and on again");
        if (auto* fader = dynamic_cast<juce::Slider*> (find (editor, "Crossfader between A and B")))
            for (int i = 1; i <= 20; ++i) { fader->setValue (i / 20.0, juce::sendNotificationSync); pump (seconds * 15); }
        check (inTime(), "still in time after the fade (\"" + facts.crossfade (facts.all()).match.text + "\")");
        pump (seconds * 200);
        check (processor.getRecorderDroppedBlockCount() == 0, "no audio dropped while recording");
        check (processor.getDroppedCaptureEventCount() == 0, "no move dropped while recording");
        press (editor, "Stop recording and open editable take"); pump (600);
        check (! processor.isMasterRecording(), "recording stopped");
        MobileLibraryStore store (root); const auto folder = store.recordingsDirectory();
        juce::File channelA, channelB;
        for (const auto& f : folder.findChildFiles (juce::File::findFiles, true, "*-deck-*"))
        {
            if (f.getFileNameWithoutExtension().endsWithIgnoreCase ("-deck-A-source")) channelA = f;
            if (f.getFileNameWithoutExtension().endsWithIgnoreCase ("-deck-B-source")) channelB = f;
        }
        if (channelA.existsAsFile() && channelB.existsAsFile())
        {
            const double apart = hitsApart (channelA, channelB);
            if (real) info ("hits of B against A in the recordings: " + juce::String (apart, 0) + " ms (loose on real music)");
            else check (std::abs (apart) <= 6.0, "measured in the recordings, B's hits sit " + juce::String (apart, 0) + " ms from A's");
        }
        else check (false, "each channel was recorded on its own");

        // ── Edit ────────────────────────────────────────────────────────────
        auto* edit = findType<MobileArrangementView> (editor);
        check (edit != nullptr && edit->isVisible() && edit->hasContent(), "the take opens in Edit with its parts");
        const double before = edit != nullptr ? (double) edit->captureState().getProperty ("clips", {}).size() : 0;
        if (edit != nullptr) edit->setCursorSeconds (seconds * .25);
        check (firstMenuItem (editor, "Edit clip or track"), "split the part at the playhead from the menu");
        check (edit != nullptr && (double) edit->captureState().getProperty ("clips", {}).size() == before + 1, "there is one more part than before");
        if (auto* level = dynamic_cast<juce::Slider*> (find (editor, "Selected clip level")))
        { level->onDragStart(); level->setValue (-4.0, juce::sendNotificationSync); level->onDragEnd(); }
        else check (false, "the part's level slider");
        if (processor.isPerformanceTransportPlaying())      // the songs play on after a take; the button says Pause
        { press (editor, "Play or pause session"); check (! processor.isPerformanceTransportPlaying(), "the songs stop first"); }
        press (editor, "Play or pause session");
        check (waitFor ([&] { return processor.isArrangementPlaying(); }, 10000), "the edit plays"); device.peak = 0; pump (900);
        check (device.peak > .03f, "and is heard"); press (editor, "Play or pause session");

        // ── Aim the export, write it, read it back ─────────────────────────
        press (editor, "Perform"); press (editor, "Master level, loudness and export level");
        auto* target = dynamic_cast<juce::ComboBox*> (find (editor, "Export loudness"));
        check (target != nullptr, "the master page offers the export loudness");
        if (target != nullptr) { target->setSelectedId (3, juce::sendNotificationSync); pump (60); }
        check (processor.getExportLoudnessTarget() == -14.0, "aimed at -14 LUFS");
        press (editor, "Close performance tools"); press (editor, "Edit");
        check (firstMenuItem (editor, "Export mix or aligned tracks"), "export the edited mix from the menu");
        check (waitFor ([&] { return edit != nullptr && ! edit->isExporting(); }, 120000), "the export finishes"); pump (300);
        juce::File written; for (const auto& f : folder.findChildFiles (juce::File::findFiles, false, "Songboard Mix *.wav")) written = f;
        juce::AudioBuffer<float> audio; double rate = 0; int bits = 0;
        if (! read (written, audio, rate, bits)) check (false, "the exported file opens");
        else
        {
            const auto m = stemdeck::LoudnessMeter::measure (audio, rate);
            info (written.getFileName() + ": " + juce::String (audio.getNumSamples() / rate, 2) + " s, " + juce::String (rate, 0) + " Hz, " + juce::String (bits) + " bit");
            check (std::abs (m.integratedLufs + 14.0) <= .3, "the file reads " + juce::String (m.integratedLufs, 2) + " LUFS (asked for -14)");
            const float ceiling = processor.parameters().getRawParameterValue ("limiterCeiling")->load();
            check (m.truePeakDb <= ceiling + .05, "its true peak is " + juce::String (m.truePeakDb, 2) + " dBTP (ceiling " + juce::String (ceiling, 1) + ")");
            const auto report = edit != nullptr ? edit->getExportReport() : juce::String();
            check (report.contains (juce::String (m.integratedLufs, 1) + " LUFS"), "the app reports the same: \"" + report + "\"");
        }
    }
    if (failures == 0) root.deleteRecursively(); else std::cout << "Files kept in " << root.getFullPathName() << "\n";
    std::cout << (failures == 0 ? "PASS " : "FAIL ") << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
