// Always-on capture, slices 3 and 5: "keep the last two minutes" gives the take that
// Record would have made.
//
// Two processors play the same scripted set, block for block: two generated songs, a
// blend, a stem switched off, a seek, a tempo change, a mute. One never records and is
// asked to keep the window afterwards. The other presses Record at the very block that
// window starts on. Then the two takes are compared, file against file:
//   * the master, and each channel's clean recording
//   * every stem print
//   * the arrangement: tempo, blocks and automation lanes
// It also checks that a kept window leaves playback alone (the same output samples),
// that a song loaded before the window is where it should be in the stream, and that
// keeping is refused while a take runs.
//
// Generated songs, no AI models, blocks driven from this thread. Hosted plug-ins, live
// inputs and real songs are not covered here.
#include "MainPluginProcessor.h"
#include "EventStream.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <functional>
#include <iostream>
#include <vector>

namespace
{
constexpr int kBlock = 512;
constexpr double kRate = 48000.0;
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
bool waitFor (const std::function<bool()>& ready, double ms)
{
    const auto until = juce::Time::getMillisecondCounterHiRes() + ms;
    while (! ready()) { if (juce::Time::getMillisecondCounterHiRes() > until) return false; pump (10); }
    return true;
}

juce::File makeSong (const juce::File& dir, const juce::String& name, double bpm, double hz, int seed)
{
    const int seconds = 60, n = (int) (seconds * kRate);
    juce::AudioBuffer<float> b (2, n);
    juce::Random random (seed);
    const double beat = 60.0 / bpm * kRate, pi2 = juce::MathConstants<double>::twoPi;
    for (int i = 0; i < n; ++i)
    {
        const double inBeat = std::fmod ((double) i, beat) / kRate, t = i / kRate;
        double s = 0.5 * std::exp (-inBeat * 30.0) * std::sin (pi2 * 55.0 * inBeat)
                 + 0.12 * std::sin (pi2 * hz * t) + 0.08 * std::sin (pi2 * hz * 5.0 * t);
        if (std::fmod ((double) i + beat * 0.5, beat) / kRate < 0.02) s += 0.1 * (random.nextDouble() * 2.0 - 1.0);
        b.setSample (0, i, (float) s);
        b.setSample (1, i, (float) (s * 0.9));
    }
    const auto file = dir.getChildFile (name + ".wav");
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os = file.createOutputStream();
    if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (kRate).withNumChannels (2).withBitsPerSample (24)))
        w->writeFromAudioSampleBuffer (b, 0, n);
    return file;
}

struct Rig
{
    MainPluginProcessor proc;
    juce::AudioBuffer<float> buffer { 2, kBlock };
    juce::MidiBuffer midi;
    std::vector<float> heard;              // left channel of everything it played
    int blocks = 0;

    Rig (bool rolling, const juce::File& a, const juce::File& b)
    {
        proc.setPlayConfigDetails (2, 2, kRate, kBlock);
        proc.setNonRealtime (true);
        proc.prepareToPlay (kRate, kBlock);
        proc.setStemPrintingEnabled (true);
        proc.loadDeckFileAsync (0, a, false);   // restores: no neural pass, no stem split
        proc.loadDeckFileAsync (1, b, false);
        check (waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr && proc.deckAt (1).getRefinedAnalysis() != nullptr; }, 60000.0), "songs analysed");
        for (int i = 0; i < 10; ++i) { pump (10); proc.serviceDeferredActions(); }
        set ("masterBpm", 124.0f); set ("crossfader", 0.0f);
        // From here no message loop runs, so the 30 Hz timer does not: run() services by block count.
        if (rolling) proc.setRollingCaptureEnabled (true);
    }
    void set (const juce::String& id, float value)
    {
        if (auto* p = proc.parameters().getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (value));
        else check (false, "parameter exists: " + id);
    }
    void moves()
    {
        switch (blocks)
        {
            case 20:   set ("deckAPlay", 1.0f); break;
            case 900:  set ("deckBPlay", 1.0f); break;
            case 1100: set ("crossfader", 0.4f); break;
            case 1101: set ("crossfader", 0.5f); break;
            case 1200: proc.setStemMutedDispatched (0, 0, true); break;
            case 1300: set ("deckAFilter", 0.7f); set ("deckBLow", -6.0f); break;
            case 1400: proc.seekDeckSeconds (1, 20.0); break;
            case 1500: set ("masterBpm", 126.0f); break;
            case 1700: proc.toggleChannelMute (0); break;
            case 1800: proc.toggleChannelMute (0); break;
            case 1900: set ("crossfader", 1.0f); break;
            case 2100: set ("deckAPlay", 0.0f); break;
            default: break;
        }
    }
    void run (int until, int recordAt = -1, const juce::File& take = {})
    {
        while (blocks < until)
        {
            if (blocks == recordAt) check (proc.beginMasterRecording (take), "Record pressed on the window's first block");
            moves();
            buffer.clear(); midi.clear();
            proc.processBlock (buffer, midi);
            heard.insert (heard.end(), buffer.getReadPointer (0), buffer.getReadPointer (0) + kBlock);
            ++blocks;
            if (blocks % 3 == 0) proc.serviceDeferredActions();   // about the app's 30 Hz timer
        }
    }
};

juce::AudioBuffer<float> readFile (const juce::File& f)
{
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (f));
    if (r == nullptr) return {};
    juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
    r->read (&b, 0, b.getNumSamples(), 0, true, true);
    return b;
}
// Largest sample difference over the kept length, and the reference's own peak.
void compare (const juce::File& kept, const juce::File& recorded, int length, const juce::String& what, float limit)
{
    const auto a = readFile (kept), b = readFile (recorded);
    if (a.getNumSamples() < length || b.getNumSamples() < length)
    { check (false, what + ": both files are there and long enough (" + juce::String (a.getNumSamples()) + " / " + juce::String (b.getNumSamples()) + " of " + juce::String (length) + ")"); return; }
    float worst = 0.0f, peak = 0.0f; int at = 0;
    for (int c = 0; c < juce::jmin (a.getNumChannels(), b.getNumChannels()); ++c)
        for (int i = 0; i < length; ++i)
        {
            const float d = std::abs (a.getSample (c, i) - b.getSample (c, i));
            if (d > worst) { worst = d; at = i; }
            peak = juce::jmax (peak, std::abs (b.getSample (c, i)));
        }
    check (worst <= limit && peak > 0.001f, what + ": matches the recording (largest difference " + juce::String (worst, 8)
           + (worst > 0.0f ? " at " + juce::String (at / kRate, 3) + " s" : juce::String()) + ", peak " + juce::String (peak, 3) + ")");
}
bool printsReady (MainPluginProcessor& p, const juce::File& master)
{
    return waitFor ([&] { const auto* s = p.getStemPrintStatus (master);
                          return s != nullptr && s->state != MainPluginProcessor::StemPrintState::printing; }, 900000.0)   // a busy Mac prints slowly
        && p.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::ready;
}
// The stem prints. What they are printed FROM must match exactly: every move logged in
// one take is in the other, at the same sample, with the same values. What may differ is
// the heartbeats (records that repeat the one before, on a clock that starts at a mark)
// and the first record's speed, which a take guesses and a window has measured.
// The printed audio cannot be held to exact: the key lock's transient decisions tip on
// differences far below hearing. So the yardstick is the printer itself: the recorded
// take printed again with its positions moved by a billionth of a sample.
void comparePrints (const juce::File& dir, const juce::String& deck, int length)
{
    namespace sp = stemdeck::stemprint;
    const auto kept = sp::loadRedrive (dir.getChildFile ("kept-deck-" + deck + ".drive.json")), take = sp::loadRedrive (dir.getChildFile ("take-deck-" + deck + ".drive.json"));
    check (kept != nullptr && take != nullptr && ! kept->drive.empty() && ! take->drive.empty(), "drive " + deck + ": both takes have one");
    if (kept == nullptr || take == nullptr || kept->drive.empty() || take->drive.empty()) return;
    auto song = [] (const sp::Redrive& r, std::uint32_t id) { const auto it = r.tracks.find (id); return it != r.tracks.end() ? it->second.original.getFullPathName() : juce::String(); };
    auto same = [&] (const sp::DriveRecord& a, const sp::Redrive& ra, const sp::DriveRecord& b, const sp::Redrive& rb)
    {
        return song (ra, a.track) == song (rb, b.track) && a.play == b.play && a.synced == b.synced && a.keepPitch == b.keepPitch && a.original == b.original
            && a.directStems == b.directStems && a.stemPlugins == b.stemPlugins && a.slip == b.slip && a.loopOn == b.loopOn
            && std::abs (a.loopIn - b.loopIn) < 1.0e-9 && std::abs (a.loopOut - b.loopOut) < 1.0e-9 && std::abs (a.seek - b.seek) < 1.0e-9
            && std::abs (a.syncOffset - b.syncOffset) < 1.0e-9 && std::abs (a.tempo - b.tempo) < 1.0e-9f && std::abs (a.pitch - b.pitch) < 1.0e-9f && std::abs (a.rate - b.rate) < 1.0e-9f
            && std::abs (a.trim - b.trim) < 1.0e-9f && std::abs (a.level - b.level) < 1.0e-9f
            && a.stemPitch == b.stemPitch && a.stemGain == b.stemGain && a.stemFilter == b.stemFilter && a.stemSend == b.stemSend;
    };
    int shared = 0, moves = 0, wrong = 0;
    auto against = [&] (const sp::Redrive& x, const sp::Redrive& y, bool count)
    {
        for (size_t i = 0; i < x.drive.size(); ++i)
        {
            const auto& a = x.drive[i];
            if (a.sample >= length) break;
            const auto b = std::find_if (y.drive.begin(), y.drive.end(), [&] (const auto& d) { return d.sample == a.sample; });
            auto before = i > 0 ? x.drive[i - 1] : a;
            before.seek = -1.0;                       // a jump is over by the next record
            const bool heartbeat = i > 0 && a.seek < 0.0 && same (a, x, before, x);
            if (b == y.drive.end()) { if (! heartbeat) ++wrong; continue; }
            if (! same (a, x, *b, y) || std::abs (a.position - b->position) > 1.0e-6 || std::abs (a.locked - b->locked) > 1.0e-6) ++wrong;
            if (count) { ++shared; moves += heartbeat ? 0 : 1; }
        }
    };
    against (*kept, *take, true); against (*take, *kept, false);
    check (wrong == 0 && moves > 1, "drive " + deck + ": every move is in both takes, at the same sample (" + juce::String (moves) + " moves, " + juce::String (shared) + " shared records, " + juce::String (wrong) + " wrong)");

    const char* stems[] { "vocals", "drums", "bass", "other" };
    for (int stem = 0; stem < sp::kStems; ++stem)
    {
        sp::RenderSpec spec;
        spec.drive = take->drive; spec.tracks = take->tracks; spec.sampleRate = take->sampleRate; spec.length = take->length;
        for (auto& r : spec.drive) r.locked += 1.0e-9;
        const auto recorded = dir.getChildFile ("take-deck-" + deck + "-" + stems[stem] + ".flac"), nudged = dir.getChildFile ("nudged-" + deck + "-" + stems[stem] + ".flac");
        check (sp::renderStem (spec, stem, nudged, [] { return false; }), "printed again, nudged");
        const auto a = readFile (nudged), b = readFile (recorded);
        float own = 0.0f;
        for (int c = 0; c < juce::jmin (a.getNumChannels(), b.getNumChannels()); ++c)
            for (int i = 0; i < juce::jmin (length, a.getNumSamples(), b.getNumSamples()); ++i) own = juce::jmax (own, std::abs (a.getSample (c, i) - b.getSample (c, i)));
        compare (dir.getChildFile ("kept-deck-" + deck + "-" + stems[stem] + ".flac"), recorded, length, "print " + deck + " " + stems[stem] + " (the printer's own spread " + juce::String (own, 8) + ")",
                 juce::jmax (2.0e-4f, own * 1.5f));
    }
}
// The arrangement as text, without what must differ (paths, and values as printed at
// the start, where the take's log rounds some to two places).
juce::String blocksOf (const juce::var& json, double seconds)
{
    juce::String out;
    if (const auto* lanes = json.getProperty ("lanes", {}).getArray())
        for (const auto& lane : *lanes)
            if (const auto* clips = lane.getProperty ("clips", {}).getArray())
                for (const auto& clip : *clips)
                    if (clip.getProperty ("type", {}).toString() == "song_clip")
                        out << lane.getProperty ("id", {}).toString() << " " << juce::File (clip.getProperty ("source", {}).toString()).getFileName() << " "
                            << juce::String ((double) clip.getProperty ("startSeconds", 0.0), 4) << "-"
                            << juce::String (juce::jmin (seconds, (double) clip.getProperty ("endSeconds", 0.0)), 4) << "; ";
    return out;
}
} // namespace

// An argument keeps the files in that folder, to look at a difference.
int main (int argc, char** argv)
{
    for (const char* id : { "SATTARI_STEMDECK_NEURAL_MODEL", "SATTARI_STEMDECK_BEAT_MODEL", "SATTARI_STEMDECK_KEY_MODEL" })
        setenv (id, "/nonexistent/model.onnx", 1);
    juce::ScopedJuceInitialiser_GUI init;
    std::cout << "A kept window against a recorded take" << std::endl;
    const auto dir = (argc > 1 ? juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]) : juce::File::getSpecialLocation (juce::File::tempDirectory)).getNonexistentChildFile ("stemdeck-rolling-keep", "", false);
    dir.createDirectory();
    const auto songA = makeSong (dir, "song-a", 124.0, 110.0, 1), songB = makeSong (dir, "song-b", 122.0, 146.8, 2);
    constexpr int kEnd = 2300;                                  // 24.5 s

    Rig keeper (true, songA, songB);
    keeper.run (kEnd);
    const auto cut = keeper.proc.cutRollingCapture (15.0);      // starts mid-song, in the middle of things
    check (cut.valid && cut.startSample % kBlock == 0 && cut.startSample > 0, "the window starts on a block, mid-set (block " + juce::String ((int) (cut.startSample / kBlock)) + ")");
    const auto keptFile = dir.getChildFile ("kept.wav");
    juce::String error;
    const auto kept = keeper.proc.keepRollingTake (keptFile, 15.0, error);
    check (kept == keptFile, "kept" + (error.isNotEmpty() ? ": " + error : juce::String()));

    Rig recorder (false, songA, songB);
    const auto takeFile = dir.getChildFile ("take.wav");
    recorder.run (kEnd, (int) (cut.startSample / kBlock), takeFile);
    check (! recorder.proc.keepRollingTake (dir.getChildFile ("no.wav"), 15.0, error).existsAsFile() && error.isNotEmpty(), "keeping is refused while a take runs");
    recorder.proc.stopMasterRecording();

    check (keeper.heard == recorder.heard, "playback is the same, sample for sample, with always-on capture on");
    const int length = (int) cut.lengthSamples;
    check (length > 14 * (int) kRate, "about 15 s were kept (" + juce::String (length / kRate, 2) + " s)");
    compare (keptFile, takeFile, length, "master", 0.0f);
    for (const char* deck : { "A", "B" })
        compare (dir.getChildFile (juce::String ("kept-deck-") + deck + "-source.wav"), dir.getChildFile (juce::String ("take-deck-") + deck + "-source.wav"),
                 length, juce::String ("channel ") + deck, 0.0f);

    check (printsReady (keeper.proc, keptFile) && printsReady (recorder.proc, takeFile), "both takes' stems are printed");
    for (const char* deck : { "A", "B" })
        comparePrints (dir, deck, length - 4096);

    const auto keptJson = juce::JSON::parse (dir.getChildFile ("kept-arrangement.json")), takeJson = juce::JSON::parse (dir.getChildFile ("take-arrangement.json"));
    const double seconds = length / kRate;
    const auto keptBlocks = blocksOf (keptJson, seconds), takeBlocks = blocksOf (takeJson, seconds);
    check (keptBlocks.isNotEmpty() && keptBlocks == takeBlocks, "the same blocks in Arrange\n         kept " + keptBlocks + "\n         take " + takeBlocks);
    check (std::abs ((double) keptJson["performedBpm"] - (double) takeJson["performedBpm"]) < 0.01 && (bool) keptJson["performedTempoVaried"] == (bool) takeJson["performedTempoVaried"],
           "the same performed tempo (" + juce::String ((double) keptJson["performedBpm"], 2) + ")");
    check (keeper.proc.getMasterRecordingTarget() == keptFile && keeper.proc.getLastArrangementFile().existsAsFile(), "it is the last take now");

    // The stream: song B is where it was at the window's first sample.
    double seekA = -1.0;
    for (std::size_t i = 0; i < cut.stateEvents; ++i)
        if (cut.events[i].type == stemdeck::events::EventType::transport && seekA < 0.0) seekA = cut.events[i].transport.positionBeats;
    check (seekA > 1.0 && ! cut.drive.decks[0].empty() && cut.drive.decks[0].front().sample == 0, "the stream says where the song was (" + juce::String (seekA, 2) + " beats in)");

    // A normal take after a kept one owns "last take" again.
    check (keeper.proc.beginMasterRecording (dir.getChildFile ("after.wav")), "Record works after keeping");
    keeper.run (kEnd + 50);
    keeper.proc.stopMasterRecording();
    check (keeper.proc.getMasterRecordingTarget() == dir.getChildFile ("after.wav"), "and the new take is the last take");
    keeper.proc.setStemPrintingEnabled (false);
    if (argc < 2) dir.deleteRecursively();
    std::cout << (failures == 0 ? "ROLLING_KEEP_OK" : "ROLLING_KEEP_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
