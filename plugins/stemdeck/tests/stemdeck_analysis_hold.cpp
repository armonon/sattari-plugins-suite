// Neural refinement must not move a grid in use (MainPluginProcessor_Loading.cpp,
// refineAnalysisAsync -> applyWaitingDeckAnalyses).
//
// The neural beat/key pass finishes seconds after a song is playable. It used to
// publish the moment it finished, so a take that started right after loading had
// its grid swapped halfway through: loops and sync jumped, and the take ran on two
// analysis versions that a replay could not reproduce.
//
// A. Real processor, real models. Load a song, start a captured take at once with
//    the deck playing synced, let the neural pass finish mid-take, and prove:
//    the analysis and the grid the audio thread uses did not change during the take,
//    "accept now" is refused mid-take, the result still waits after the take while
//    the deck plays, and it is applied at the next stop. The take's event log names
//    the version it ran on.
// B. Replay. A fresh processor (whose cache now holds the newer neural version as
//    the newest) pins the take's version and renders sample-identically to the
//    live take. Rendering on the newer version instead must differ, or the pin
//    proves nothing.
// C. A deck playing outside any take holds the result too, and the user can accept
//    it at once.
//
// Material: a generated click/tone track, unique per run so the analysis cache is
// cold and the take starts on the DSP grid. This proves the mechanism. It says
// nothing about how either grid fits real music.
#include "MainPluginProcessor.h"
#include "NeuralBeatEngine.h"
#include "AnalysisCache.h"
#include "EventStream.h"
#include "BlocksModel.h"
#include "DeckBarGrid.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <iostream>
#include <cmath>
#include <cstring>
#include <vector>
#include <functional>
#include <thread>
#include <atomic>
#include <algorithm>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void info (const juce::String& what) { std::cout << "  ..   " << what << std::endl; }

constexpr int kBlock = 512;
constexpr double kRate = 48000.0;

struct Hasher
{
    std::uint64_t h = 1469598103934665603ULL;
    std::vector<std::uint64_t> perBlock;   // running hash after each block
    std::vector<float> peak;               // block peak, to tell silence from music
    void add (const juce::AudioBuffer<float>& b, int n)
    {
        perBlock.push_back (h);
        peak.push_back (b.getMagnitude (0, n));
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
            for (int i = 0; i < n; ++i)
            {
                std::uint32_t bits; const float v = b.getSample (ch, i);
                std::memcpy (&bits, &v, sizeof (bits));
                for (int k = 0; k < 4; ++k) { h ^= (bits >> (k * 8)) & 0xFF; h *= 1099511628211ULL; }
            }
        perBlock.back() = h;
    }
};

// First block where two passes differ, or -1.
int firstDifference (const Hasher& a, const Hasher& b)
{
    const auto n = std::min (a.perBlock.size(), b.perBlock.size());
    for (size_t i = 0; i < n; ++i)
        if (a.perBlock[i] != b.perBlock[i]) return (int) i;
    return a.perBlock.size() == b.perBlock.size() ? -1 : (int) n;
}

// 123.4 BPM click over a tone, with a run-unique noise floor so the content hash
// (and so the analysis cache) is new every run.
juce::File makeTrack (const juce::File& dir, double seconds, int sr)
{
    auto f = dir.getChildFile ("analysis-hold-src.wav");
    const int n = (int) (seconds * sr);
    juce::AudioBuffer<float> buf (2, n);
    const double beat = 60.0 / 123.4 * sr;
    juce::Random rng (juce::Time::currentTimeMillis());
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        const double ph = std::fmod ((double) i, beat) / beat;
        const float v = (float) (0.5 * std::exp (-ph * 14.0) * std::sin (t * 58.0 * juce::MathConstants<double>::twoPi)
                               + 0.3 * std::exp (-ph * 40.0) * std::sin (t * 3100.0 * juce::MathConstants<double>::twoPi)
                               + 0.18 * std::sin (t * 196.0 * juce::MathConstants<double>::twoPi))
                      + (rng.nextFloat() - 0.5f) * 0.002f;
        buf.setSample (0, i, v);
        buf.setSample (1, i, v * 0.93f);
    }
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = f.createOutputStream())
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}
                                                  .withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
            w->writeFromAudioSampleBuffer (buf, 0, n);
    return f;
}

void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

void setParam (MainPluginProcessor& p, const juce::String& id, float normalised)
{
    if (auto* param = p.parameters().getParameter (id))
        param->setValueNotifyingHost (normalised);
}

void setFloat (MainPluginProcessor& p, const juce::String& id, float value)
{
    if (auto* param = dynamic_cast<juce::AudioParameterFloat*> (p.parameters().getParameter (id)))
        param->setValueNotifyingHost (param->convertTo0to1 (value));
}

// Same conditions in every pass: deck A playing, synced to a 128 BPM project, so
// the grid decides where in the song every block reads from.
void configure (MainPluginProcessor& p)
{
    setFloat (p, "masterBpm", 128.0f);
    setParam (p, "beatSync", 1.0f);
    setParam (p, "deckASync", 1.0f);
    setParam (p, "deckAPlay", 1.0f);
    // The grid for these settings is built on the message thread (it allocates);
    // until it is published the deck renders on the previous one. Let it land, so
    // every pass starts on the same grid rather than on message-thread timing.
    pump (150);
}

bool waitFor (const std::function<bool()>& done, double ms)
{
    const double deadline = juce::Time::getMillisecondCounterHiRes() + ms;
    while (! done() && juce::Time::getMillisecondCounterHiRes() < deadline)
        pump (5);
    return done();
}

bool sameGrid (const TrackAnalysis& a, const TrackAnalysis& b)
{
    return a.analysisVersion == b.analysisVersion
        && a.beatGridSamples == b.beatGridSamples
        && a.downbeatSample == b.downbeatSample
        && a.detectedBpm == b.detectedBpm;
}

juce::String gridSummary (const TrackAnalysis& a)
{
    return "v" + juce::String ((int) a.analysisVersion) + ", "
         + juce::String (a.detectedBpm, 3) + " BPM, "
         + juce::String ((int) a.beatGridSamples.size()) + " beats, first at "
         + (a.beatGridSamples.empty() ? juce::String ("-") : juce::String (a.beatGridSamples.front(), 1))
         + (a.beatSource == TrackAnalysis::Source::neural ? " (neural)" : " (dsp)");
}


// A replay pass, the way the app replays a take: fresh processor, the song restored
// (no neural pass), the same starting settings, then the take's intent stream
// applied on its own clock. `keep` drops events, to replay the stream as an older
// build wrote or read it (no trackLoad before 2026-12-12, no stemTier before that).
using Keep = std::function<bool (const stemdeck::events::Event&)>;
bool isTrackLoad (const stemdeck::events::Event& e) { return e.type == stemdeck::events::EventType::trackLoad; }
bool isStemTier (const stemdeck::events::Event& e)
{ return e.type == stemdeck::events::EventType::param && e.param.id == stemdeck::events::ParamId::stemTier; }

Hasher renderReplay (const juce::File& track, const juce::File& takeDir,
                     const std::vector<stemdeck::events::Event>& stream, const Keep& keep,
                     int blocks, TrackAnalysis& used, const juce::String& name,
                     const std::function<void (MainPluginProcessor&)>& setup = {})
{
    MainPluginProcessor proc;
    proc.prepareToPlay (kRate, kBlock);
    proc.setNonRealtime (true);
    proc.loadDeckFileAsync (0, track, false);   // a restore: no neural pass, no stem split
    waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0);
    pump (50);
    configure (proc);
    if (setup) setup (proc);
    proc.beginMasterRecording (takeDir.getChildFile ("replay-" + name + ".wav"));
    auto sorted = stream;
    std::stable_sort (sorted.begin(), sorted.end());
    size_t next = 0;
    Hasher h;
    juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b)
    {
        const std::int64_t end = (std::int64_t) (b + 1) * kBlock;
        while (next < sorted.size() && sorted[next].atSample < end)
        {
            const auto& e = sorted[next++];
            if (keep (e)) proc.applyEvent (e);
        }
        if (b == 0) used = proc.getDeckAnalysis (0);
        buf.clear(); proc.processBlock (buf, midi); h.add (buf, kBlock);
        if (b % 32 == 31) { pump (1); proc.serviceDeferredActions(); }
    }
    proc.stopMasterRecording();
    return h;
}
} // namespace

// --fresh <song>...: load each song as a user import, wait for the neural pass and
// apply it, then say which engine the channel's beats came from. Run it with
// CFFIXED_USER_HOME set to an empty folder for an empty analysis cache. That moves
// ~/Library, so the beat and key models are not found there either: name them with
// SATTARI_STEMDECK_BEAT_MODEL / SATTARI_STEMDECK_KEY_MODEL, or the run says so.
int freshLoads (int argc, char** argv)
{
    const auto beatModel = NeuralBeatEngine::defaultModelFile();
    const bool haveModel = NeuralBeatEngine::isCompiledIn() && beatModel.existsAsFile();
    info ("analysis cache " + AnalysisCache::defaultDbFile().getFullPathName()
          + (AnalysisCache::defaultDbFile().existsAsFile() ? " (exists)" : " (new)"));
    info ("beat model " + beatModel.getFullPathName() + (haveModel ? " (found)" : " (NOT FOUND)"));
    for (int i = 2; i < argc; ++i)
    {
        const juce::File song (juce::File::getCurrentWorkingDirectory().getChildFile (argv[i]));
        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        proc.setNonRealtime (true);
        proc.loadDeckFileAsync (0, song);   // a user import: neural pass on
        const bool dsp = waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 120000.0);
        proc.cancelDeckAiStems (0);
        const auto first = proc.getDeckAnalysis (0);
        const bool queued = proc.isDeckAnalysisRefining (0);
        waitFor ([&] { proc.serviceDeferredActions();
                       return ! proc.isDeckAnalysisRefining (0) && ! proc.hasWaitingDeckAnalysis (0); }, 600000.0);
        for (int k = 0; k < 5; ++k) { pump (20); proc.serviceDeferredActions(); }
        const auto end = proc.getDeckAnalysis (0);
        info (song.getFileName() + ": load " + gridSummary (first) + " v" + juce::String ((int) first.analysisVersion)
              + ", neural pass " + (queued ? "queued" : "NOT queued")
              + "; ends " + gridSummary (end) + " v" + juce::String ((int) end.analysisVersion));
        check (dsp, song.getFileName() + ": analysis published");
        if (haveModel)
            check (end.beatSource == TrackAnalysis::Source::neural,
                   song.getFileName() + ": ends on neural beats (model present)");
    }
    std::cout << (failures == 0 ? "FRESH_OK" : "FRESH_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}

// --bars-probe: the generated song StemDeckPerformSurface draws (kicks every 0.5 s,
// 64 bars), loaded the same way with no models, and what the bar grid makes of it.
int barsProbe()
{
    for (const char* id : { "SATTARI_STEMDECK_NEURAL_MODEL", "SATTARI_STEMDECK_BEAT_MODEL", "SATTARI_STEMDECK_KEY_MODEL" })
        setenv (id, "/nonexistent/model.onnx", 1);
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("bars-probe", "", false);
    dir.createDirectory();
    const int sr = 44100, bars = 64;
    juce::AudioBuffer<float> b (2, sr * 2 * bars);
    juce::Random random (11);
    const double pi2 = juce::MathConstants<double>::twoPi, hz = 220.0;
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
    const auto file = dir.getChildFile ("song.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os = file.createOutputStream();
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
            w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
    }
    MainPluginProcessor proc;
    proc.setPlayConfigDetails (2, 2, 44100.0, 512);
    proc.setNonRealtime (true);
    proc.prepareToPlay (44100.0, 512);
    proc.loadDeckFileAsync (0, file);
    waitFor ([&] { return proc.getDeckBeatGridLines (0).size() > 8; }, 60000.0);
    proc.cancelDeckAiStems (0);
    for (int i = 0; i < 20; ++i) { pump (20); proc.serviceDeferredActions(); }
    const auto a = proc.getDeckAnalysis (0);
    auto param = [&] (const char* id) { auto* p = proc.parameters().getParameter (id); return p != nullptr ? juce::String (p->getCurrentValueAsText()) + " (" + juce::String (p->getValue(), 4) + ")" : juce::String ("-"); };
    info ("analysis " + juce::String (a.detectedBpm, 3) + " BPM, " + juce::String ((int) a.beatGridSamples.size()) + " beats, per bar "
          + juce::String (a.beatsPerBar) + ", downbeat " + juce::String (a.downbeatSample / a.sampleRate, 3) + " s, rate " + juce::String (a.sampleRate));
    juce::String first; for (size_t i = 0; i < 12 && i < a.beatGridSamples.size(); ++i) first << juce::String (a.beatGridSamples[i] / a.sampleRate, 3) << " ";
    info ("analysed beats: " + first);
    for (const char* id : { "deckABpm", "deckATempoInterpretation", "deckASyncMode", "deckADownbeat", "deckABeatOffset", "deckASync", "masterBpm" })
        info (juce::String (id) + " = " + param (id));
    const auto rep = BeatSyncEngine::describeFollow (a, (float) proc.parameters().getParameter ("deckABpm")->convertFrom0to1 (proc.parameters().getParameter ("deckABpm")->getValue()));
    info ("follow: " + juce::String (rep.follows ? "yes" : "no") + ", beats " + juce::String (rep.beats) + ", used " + juce::String (rep.used) + ", " + rep.reason);
    const auto bg = proc.getDeckBarGrid (0);
    juce::String bl; for (size_t i = 0; i < 16 && i < bg.seconds.size(); ++i) bl << juce::String (bg.seconds[i], 3) << "/" << juce::String (bg.count[i], 1) << " ";
    info ("bar grid " + juce::String ((int) bg.seconds.size()) + " lines: " + bl);
    const auto gl = proc.getDeckBeatGridLines (0);
    juce::String ll; for (size_t i = 0; i < 16 && i < gl.size(); ++i) ll << juce::String (gl[i].sourceSeconds, 3) << (gl[i].downbeat ? "D " : " ");
    info ("beat lines " + juce::String ((int) gl.size()) + ": " + ll);
    dir.deleteRecursively();
    return 0;
}

// --line-up <A> <B> [line-up s] [second line-up s, B leading] [B's sync mode]: the phone's
// flow on the desktop processor, at the default settings (Sync on, project 120 BPM). A plays
// from the start, B from 4 s, Line up (matchDecksToLeader A -> B, as the board's button) at
// 12 s, the crossfader goes A -> B from 30 to 46 s, to 60 s. Every second: the board's
// beat-match line and each channel's place on its bar grid (2026-12-18, FMAK 121208 + 121213
// and 112315 + 112369; manual, needs the songs).
int lineUpFlow (int argc, char** argv)
{
    namespace blk = stemdeck::blocks;
    const auto here = juce::File::getCurrentWorkingDirectory();
    const juce::File files[2] { here.getChildFile (argv[2]), here.getChildFile (argv[3]) };
    const double lineUpAt = argc > 4 ? juce::String (argv[4]).getDoubleValue() : 12.0;
    const double againAt = argc > 5 ? juce::String (argv[5]).getDoubleValue() : -1.0;   // a second Line up, B leading (after the fade)
    const int modeB = argc > 6 ? juce::String (argv[6]).getIntValue() : -1;               // B's sync mode: 0 Strict, 1 Groove, 2 Anchor
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("lineup-flow", "", false);
    dir.createDirectory();
    constexpr double rate = 48000.0, startB = 4.0, fadeFrom = 30.0, fadeTo = 46.0, end = 60.0;
    {
        MainPluginProcessor proc;
        proc.prepareToPlay (rate, 512);
        auto set = [&] (const juce::String& id, float v)
        { if (auto* p = proc.parameters().getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (v)); };
        auto get = [&] (const juce::String& id) { auto* p = proc.parameters().getParameter (id); return p != nullptr ? p->convertFrom0to1 (p->getValue()) : 0.0f; };
        set ("crossfader", 0.0f);
        for (int d = 0; d < 2; ++d)
        {
            proc.loadDeckFileAsync (d, files[d], true);
            for (int i = 0; i < 3000 && proc.getDeckPath (d) != files[d].getFullPathName(); ++i) pump (20);
            for (int i = 0; i < 6000 && (proc.getDeckAnalysis (d).beatGridSamples.empty() || proc.isDeckAnalysisRefining (d)); ++i) pump (50);
            pump (500);
            if (proc.hasWaitingDeckAnalysis (d)) proc.applyWaitingDeckAnalysis (d);
            const auto an = proc.getDeckAnalysis (d);
            const juce::String id (d == 0 ? "deckA" : "deckB");
            set (id + "Fader", 1.0f);
            if (d == 1 && modeB >= 0) set (id + "SyncMode", (float) modeB);
            std::cout << "  ..   " << files[d].getFileName() << ": " << juce::String (an.detectedBpm, 2) << " BPM, " << (int) an.beatGridSamples.size() << " beats from "
                      << (an.beatSource == TrackAnalysis::Source::neural ? "the neural model" : "DSP") << ", " << an.beatsPerBar << " per bar, downbeat "
                      << juce::String (an.downbeatSample / juce::jmax (1.0, an.sampleRate), 3) << " s, sync mode " << get (id + "SyncMode")
                      << ", key lock " << get (id + "KeyLock");
            const auto rep = BeatSyncEngine::describeFollow (an, get (id + "Bpm"));
            std::cout << ", Strict " << (rep.follows ? "follows the beats" : "plays straight: " + rep.reason) << " (" << rep.used << " of " << rep.beats << " beats used)" << std::endl;
        }
        auto side = [&] (int d)
        {
            blk::BeatSide s; s.letter = d == 0 ? "A" : "B";
            const juce::String id (d == 0 ? "deckA" : "deckB");
            s.playing = get (id + "Play") > 0.5f;
            auto bars = proc.getDeckBarGrid (d);
            int first = 0;
            for (int i = 0; i < (int) bars.count.size(); ++i)
                if (const double c = bars.count[(size_t) i]; c >= 0.0 && std::abs (c - bars.meter * std::round (c / bars.meter)) < 1.0e-6) { first = i; break; }
            const double source = get (id + "Bpm");
            const double track = source * BeatSyncEngine::interpretationFactor (BeatSyncEngine::tempoInterpretationFromChoice (juce::roundToInt (get (id + "TempoInterpretation"))));
            const bool synced = get ("beatSync") > 0.5f && get (id + "Sync") > 0.5f;
            s.bpm = synced ? get ("masterBpm") : track;
            const double t = proc.getDeckPlayheadSeconds (d);
            s.now = blk::beatAt (blk::BeatGrid { bars.seconds, first, bars.meter, bars.count, bars.unsteady }, t);
            s.meter = bars.meter;
            return std::make_pair (s, bars.countAt (t));
        };
        proc.setNonRealtime (true);
        juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi;
        double nextLog = 0.0; bool lined = false;
        for (int blk = 0; blk * 512.0 / rate < end; ++blk)
        {
            const double t = blk * 512.0 / rate, dt = 512.0 / rate;
            if (blk == 0) set ("deckAPlay", 1.0f);
            if (t >= startB && t - dt < startB) set ("deckBPlay", 1.0f);
            if (! lined && t >= lineUpAt)
            {
                lined = true;
                std::cout << "  ..   Line up at " << juce::String (t, 2) << " s: " << (proc.matchDecksToLeader (0, 4, 1) ? "done" : "refused")
                          << ", master " << get ("masterBpm") << " BPM, A sync " << get ("deckASync") << " B sync " << get ("deckBSync") << std::endl;
            }
            if (againAt > 0.0 && t >= againAt && t - dt < againAt)
                std::cout << "  ..   Line up again at " << juce::String (t, 2) << " s, B leading: " << (proc.matchDecksToLeader (1, 4, 0) ? "done" : "refused")
                          << ", master " << get ("masterBpm") << " BPM" << std::endl;
            if (t >= fadeFrom && t <= fadeTo) set ("crossfader", (float) ((t - fadeFrom) / (fadeTo - fadeFrom)));
            audio.clear(); proc.processBlock (audio, midi);
            if (blk % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (1); }
            if (t >= nextLog)
            {
                nextLog += 1.0;
                const auto [a, ca] = side (0);
                const auto [b, cb] = side (1);
                const auto m = blk::describeBeatMatch (a, b);
                double diff = cb - ca; diff -= 4.0 * std::floor (diff / 4.0 + 0.5);
                std::cout << "  " << juce::String (t, 1) << " s  A " << juce::String (proc.getDeckPlayheadSeconds (0), 3) << " s count " << juce::String (ca, 3)
                          << " | B " << juce::String (proc.getDeckPlayheadSeconds (1), 3) << " s count " << juce::String (cb, 3)
                          << " | B-A " << juce::String (diff, 3) << " beats | " << (m.text.isEmpty() ? juce::String ("-") : m.text) << std::endl;
            }
        }
        proc.setNonRealtime (false);
        pump (500);
    }
    dir.deleteRecursively();
    return 0;
}

// Alone with --reopen (about half a minute).
void reopenKeepsTempo (const juce::File& track)
{
    // ── Reopening a project keeps its tempo ─────────────────────────────────
    std::cout << "Reopening a project keeps a nudged tempo" << std::endl;
    for (const float nudge : { 0.0f, 0.7f })
    {
        juce::MemoryBlock saved;
        float analysed = 0.0f, set = 0.0f;
        {
            MainPluginProcessor proc;
            proc.prepareToPlay (kRate, kBlock);
            proc.loadDeckFileAsync (0, track);
            waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr && ! proc.isDeckAnalysisRefining (0); }, 120000.0);
            proc.serviceDeferredActions(); pump (50);
            proc.cancelDeckAiStems (0);
            analysed = proc.getDeckAnalysis (0).detectedBpm;
            set = juce::jlimit (40.0f, 240.0f, analysed) + nudge;
            setFloat (proc, "deckABpm", set);
            proc.getStateInformation (saved);
        }
        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        proc.setStateInformation (saved.getData(), (int) saved.getSize());
        waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0);
        pump (200);
        const float now = proc.parameters().getRawParameterValue ("deckABpm")->load();
        info ("analysed " + juce::String (analysed, 3) + ", saved " + juce::String (set, 3) + ", after reopening " + juce::String (now, 3));
        check (std::abs (now - set) < 0.01f, nudge > 0.0f ? "a nudged tempo survives reopening" : "an untouched tempo survives reopening");
        proc.cancelDeckAiStems (0);

        // And it PLAYS at that tempo. Until 2026-12-22 a reopened song kept the empty
        // beat grid (120 BPM) until its tempo was touched: with the project at 128 BPM a
        // 125 BPM song ran at 128/120, so nothing lined up.
        // Touch nothing on the channel but Play: writing its sync mode or tempo, even to the
        // same value, rebuilds the grid and hides the bug. Sync is on by default.
        setFloat (proc, "masterBpm", 131.0f);
        pump (100);
        setParam (proc, "deckAPlay", 1.0f);
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        auto play = [&] (double seconds)
        {
            for (int b = 0; b < (int) (seconds * kRate / kBlock); ++b) { buf.clear(); proc.processBlock (buf, midi); }
        };
        play (1.0);
        const double from = proc.deckAt (0).getPlayheadReferenceSamples();
        const int blocks = (int) (8.0 * kRate / kBlock);
        play (8.0);
        const double moved = proc.deckAt (0).getPlayheadReferenceSamples() - from;
        const double speed = moved / (blocks * (double) kBlock) * kRate / proc.deckAt (0).getLoadedAudio()->sourceSampleRate;
        info ("project 131 BPM, song " + juce::String (set, 2) + ": plays at x" + juce::String (speed, 5)
              + ", should be x" + juce::String (131.0 / set, 5));
        check (std::abs (speed * set / 131.0 - 1.0) < 0.001, "a reopened song plays at the project tempo");
    }
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc > 3 && std::strcmp (argv[1], "--line-up") == 0)
        return lineUpFlow (argc, argv);
    if (argc > 1 && std::strcmp (argv[1], "--bars-probe") == 0)
        return barsProbe();
    if (argc > 1 && std::strcmp (argv[1], "--fresh") == 0)
        return freshLoads (argc, argv);
    if (argc > 1 && std::strcmp (argv[1], "--reopen") == 0)
    {
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-reopen", "", false);
        dir.createDirectory();
        reopenKeepsTempo (makeTrack (dir, 30.0, 44100));
        dir.deleteRecursively();
        std::cout << (failures == 0 ? "REOPEN_OK" : "REOPEN_FAILED") << std::endl;
        return failures == 0 ? 0 : 1;
    }
    {
        // 2026-12-18: a Strict channel that plays at one speed (its beats were not followed:
        // DSP beats, or a song whose beat wanders) is counted on that line. The bar count
        // used to follow its analysed beats, so the board and Line up read a song as drifting
        // or 2 beats off while the sound kept time (FMAK 121213; every DSP-only phone run).
        std::cout << "The bar count follows what Strict plays" << std::endl;
        constexpr double sr = 48000.0;
        TrackAnalysis a; a.sampleRate = sr; a.durationSeconds = 120.0; a.detectedBpm = 120.0f;
        a.beatSource = TrackAnalysis::Source::dsp; a.beatsPerBar = 4;
        for (int i = 0; i < 230; ++i) a.beatGridSamples.push_back ((0.5 + 0.5 * i + 0.04 * std::sin (i * 0.3)) * sr);   // wanders 40 ms
        a.downbeatSample = a.beatGridSamples.front();
        const auto g = BeatSyncEngine::makeGrid (a, 120.0f, 0.0f, 0.0f, BeatSyncEngine::TempoInterpretation::normal, BeatSyncEngine::SyncMode::strict);
        const auto bars = stemdeck::DeckBarGrid::make (g, 4, sr, a.durationSeconds * sr);
        double worst = 0.0;
        for (size_t i = 1; i < bars.seconds.size(); ++i) worst = std::max (worst, std::abs (bars.seconds[i] - bars.seconds[i - 1] - 0.5));
        check (g.followBeat.empty() && bars.seconds.size() > 200 && worst < 1.0e-4,
               "a straight Strict channel's beats are 0.5 s apart, as played (worst " + juce::String (worst * 1000.0, 3) + " ms off)");
        namespace blk = stemdeck::blocks;
        blk::BeatSide sa, sb; sa.letter = "A"; sb.letter = "B"; sa.playing = sb.playing = true; sa.bpm = sb.bpm = 120.0;
        sa.now.known = sb.now.known = true; sb.now.unsteady = true;
        const auto m = blk::describeBeatMatch (sa, sb);
        check (m.state == blk::BeatMatch::State::unsteady && m.text == "B's beat isn't steady, so it plays to a straight line",
               "an unsteady side is named instead of a ms figure (" + m.text + ")");
    }
    std::cout << "Neural refinement held back during a take" << std::endl;

    if (! (NeuralBeatEngine::isCompiledIn() && NeuralBeatEngine::defaultModelFile().existsAsFile()))
    {
        check (false, "beat model compiled in and installed (this contract needs the real neural pass)");
        std::cout << "ANALYSIS_HOLD_FAILED" << std::endl;
        return 1;
    }

    const auto work = juce::File::getSpecialLocation (juce::File::tempDirectory)
                          .getNonexistentChildFile ("stemdeck-analysis-hold", "", false);
    work.createDirectory();
    const auto track = makeTrack (work, 30.0, 44100);

    std::uint32_t takeVersion = 0, appliedVersion = 0;
    Hasher liveHash;
    int takeBlocks = 0;
    TrackAnalysis takeAnalysis, appliedAnalysis;
    std::vector<stemdeck::events::Event> takeStream;

    // ── First-song tempo, in the processor (2026-12-19) ─────────────────────
    // The first song a user loads sets the project tempo (rounded to 0.01) and follows
    // its neural answer. A load the user did not make (replay, restore, test) does not,
    // and the rule stops once anything plays or the user sets a tempo.
    std::cout << "The first song a user loads sets the project tempo" << std::endl;
    {
        // Its own song (another length, so another content hash): section A needs a cold cache.
        const auto songDir = work.getChildFile ("first-song"); songDir.createDirectory();
        const auto track = makeTrack (songDir, 20.0, 44100);
        auto project = [] (MainPluginProcessor& p) { return p.parameters().getRawParameterValue ("masterBpm")->load(); };
        auto settle = [&] (MainPluginProcessor& p)
        {
            waitFor ([&] { return p.deckAt (0).getRefinedAnalysis() != nullptr && ! p.isDeckAnalysisRefining (0); }, 60000.0);
            pump (300);   // the processor's 30 Hz timer writes it
        };
        {
            MainPluginProcessor p; p.prepareToPlay (kRate, kBlock);
            p.noteUserSongLoad (0); p.loadDeckFileAsync (0, track);
            settle (p); p.cancelDeckAiStems (0);
            const float song = std::round (p.parameters().getRawParameterValue ("deckABpm")->load() * 100.0f) / 100.0f;
            check (std::abs (project (p) - song) < 0.006f && std::abs (song - 123.4f) < 0.5f,
                   "a user's first song: project " + juce::String (project (p), 2) + " BPM, song " + juce::String (song, 2));
            setFloat (p, "masterBpm", 125.0f); pump (300);
            check (std::abs (project (p) - 125.0f) < 0.001f, "a tempo the user sets is kept (" + juce::String (project (p), 2) + ")");
        }
        {
            MainPluginProcessor p; p.prepareToPlay (kRate, kBlock);
            p.loadDeckFileAsync (0, track);
            settle (p); p.cancelDeckAiStems (0);
            check (std::abs (project (p) - 120.0f) < 0.001f, "a load the user did not make keeps the project tempo (" + juce::String (project (p), 2) + ")");
        }
        {
            MainPluginProcessor p; p.prepareToPlay (kRate, kBlock);
            p.noteUserSongLoad (0); p.loadDeckFileAsync (0, track);
            setParam (p, "deckAPlay", 1.0f); pump (100);
            settle (p); p.cancelDeckAiStems (0);
            check (std::abs (project (p) - 120.0f) < 0.001f, "once a channel plays, the tempo is left alone (" + juce::String (project (p), 2) + ")");
        }
    }

    // ── A ────────────────────────────────────────────────────────────────────
    std::cout << "A. neural pass lands mid-take" << std::endl;
    {
        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        proc.setNonRealtime (true);
        proc.loadDeckFileAsync (0, track);   // a user import: neural pass on
        check (waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0),
               "DSP analysis published (deck playable)");
        // Separation would publish stem lanes mid-take and change the audio for a
        // reason unrelated to the grid; this contract is about analysis only.
        proc.cancelDeckAiStems (0);
        check (proc.isDeckAnalysisRefining (0), "neural pass queued behind the DSP result");

        configure (proc);
        const auto before = proc.deckAt (0).getRefinedAnalysis();
        takeAnalysis = *before;
        takeVersion = takeAnalysis.analysisVersion;
        info ("take starts on " + gridSummary (takeAnalysis));
        check (takeAnalysis.beatSource != TrackAnalysis::Source::neural,
               "take starts on the DSP grid (cold cache)");

        check (proc.beginMasterRecording (work.getChildFile ("take.wav")), "take started");
        check (proc.isIntentCaptureActive(), "intent capture running");

        Hasher h;
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        bool gridHeld = true, analysisHeld = true;
        int landedAt = -1;
        const int maxBlocks = 4000;   // ~42 s of take; the neural pass needs ~1-3 s wall
        for (int b = 0; b < maxBlocks; ++b)
        {
            buf.clear(); proc.processBlock (buf, midi); h.add (buf, kBlock);
            ++takeBlocks;

            // Give the worker and the 30 Hz timer real time while the take runs.
            if (landedAt < 0) pump (4);
            else if (b % 32 == 31) pump (1);
            proc.serviceDeferredActions();

            const auto now = proc.deckAt (0).getRefinedAnalysis();
            analysisHeld = analysisHeld && now == before;
            gridHeld = gridHeld && now != nullptr && sameGrid (*now, takeAnalysis);

            if (landedAt < 0 && proc.hasWaitingDeckAnalysis (0))
            {
                landedAt = b;
                appliedAnalysis = proc.getWaitingDeckAnalysis (0);
                info ("neural result finished at block " + juce::String (b) + " ("
                      + juce::String (b * kBlock / kRate, 2) + " s into the take): "
                      + gridSummary (appliedAnalysis));
                check (! proc.applyWaitingDeckAnalysis (0), "accepting it mid-take is refused");
                check (proc.hasWaitingDeckAnalysis (0), "and it is still waiting");
            }
            if (landedAt >= 0 && b >= landedAt + 300) break;   // ~3 s more take, timer ticking
        }
        check (landedAt >= 0, "neural pass finished during the take");
        check (! sameGrid (appliedAnalysis, takeAnalysis),
               "the neural grid differs from the take's grid (else the hold proves nothing)");
        check (analysisHeld, "the deck's analysis object did not change during the take");
        check (gridHeld, "the grid did not move during the take");
        check (proc.getDeckAnalysis (0).analysisVersion == takeVersion,
               "the deck still reads the take's version at the end of the take");
        // Fast-tier lanes may be in (they arrive before the cancel); at unity they play
        // the original exactly. What must not appear is a neural or full stem set.
        check (proc.getDeckStemTier (0) == MainPluginProcessor::stemTierFast || proc.getDeckStemTier (0) == MainPluginProcessor::stemTierNone,
               "no separated stem set appeared (separation cancelled), tier " + juce::String (proc.getDeckStemTier (0)));
        liveHash = h;

        const auto logFile = proc.getLastPerformanceEventLogFile();
        proc.stopMasterRecording();

        // The take's intent stream, read back from the file the app wrote.
        stemdeck::events::Header header;
        check (stemdeck::events::Reader::read (proc.getLastIntentStreamFile(), header, takeStream)
                   == stemdeck::events::LoadResult::ok,
               "take's intent stream read back from " + proc.getLastIntentStreamFile().getFileName());
        int pins = 0;
        for (const auto& e : takeStream)
            if (e.type == stemdeck::events::EventType::trackLoad
                && e.trackLoad.analysisVersion == takeVersion
                && e.trackLoad.contentHash == AnalysisCache::hashFile64 (track))
                ++pins;
        check (pins == 1, "the stream names the take's analysis version once (trackLoad v"
                              + juce::String ((int) takeVersion) + ")");

        // The take's log names the version it ran on.
        bool logged = false;
        const auto log = juce::JSON::parse (logFile);
        if (const auto* evs = log.getProperty ("events", {}).getArray())
            for (const auto& e : *evs)
                if (e.getProperty ("type", {}).toString() == "analysis_version"
                    && e.getProperty ("value", {}).toString().getIntValue() == (int) takeVersion)
                    logged = true;
        check (logged, "take log records analysis_version " + juce::String ((int) takeVersion));

        // Take over, deck still playing: still held.
        for (int i = 0; i < 5; ++i) { pump (40); proc.serviceDeferredActions(); }
        check (proc.hasWaitingDeckAnalysis (0) && proc.getDeckAnalysis (0).analysisVersion == takeVersion,
               "after the take, still held while the deck plays");

        // Stop the deck: applied on the next timer tick, with no further call.
        setParam (proc, "deckAPlay", 0.0f);
        check (waitFor ([&] { return ! proc.hasWaitingDeckAnalysis (0); }, 2000.0),
               "applied at the next stop by the timer");
        const auto after = proc.getDeckAnalysis (0);
        appliedVersion = after.analysisVersion;
        info ("deck now on " + gridSummary (after));
        check (appliedVersion > takeVersion && sameGrid (after, appliedAnalysis),
               "the deck now reads the neural version");
        check (after.beatSource == TrackAnalysis::Source::neural,
               "a fresh load (empty cache row) ends on neural beats");
        // The audio thread picks it up from the published grid, without rebuilding.
        buf.clear(); proc.processBlock (buf, midi);
        check (proc.getDeckBeatGridLines (0).size() > 0, "grid lines available after the swap");
    }

    // ── B ────────────────────────────────────────────────────────────────────
    std::cout << "B. replaying the take's stream pins its version" << std::endl;
    {
        TrackAnalysis used;
        const auto pinned = renderReplay (track, work, takeStream, [] (const auto&) { return true; }, takeBlocks, used, "pinned");
        check (used.analysisVersion == takeVersion && sameGrid (used, takeAnalysis),
               "replay renders on the take's grid although the cache's newest is v"
                   + juce::String ((int) appliedVersion));
        const int diff = firstDifference (pinned, liveHash);
        if (diff >= 0)
            info ("first differing block " + juce::String (diff) + " (live peak "
                  + juce::String (diff < (int) liveHash.peak.size() ? liveHash.peak[(size_t) diff] : -1.0f, 4)
                  + ", replay peak "
                  + juce::String (diff < (int) pinned.peak.size() ? pinned.peak[(size_t) diff] : -1.0f, 4) + ")");
        check (diff < 0, diff < 0 ? "STREAM REPLAY IS SAMPLE-IDENTICAL TO THE TAKE"
                                  : "stream replay DIVERGED from the take");

        // What every replay did before the stream carried the version.
        TrackAnalysis newest;
        const auto unpinned = renderReplay (track, work, takeStream, [] (const auto& e) { return ! isTrackLoad (e); }, takeBlocks, newest, "unpinned");
        info ("without trackLoad the replay plays " + gridSummary (newest) + ", first differs at block "
              + juce::String (firstDifference (unpinned, liveHash)));
        check (newest.analysisVersion != takeVersion && firstDifference (unpinned, liveHash) >= 0,
               "without the stream's trackLoad the replay differs (so the stream is what pins it)");
    }

    // ── C ────────────────────────────────────────────────────────────────────
    std::cout << "C. playing outside a take: held, and the user can accept it" << std::endl;
    {
        // A second copy, so the load is cold again and lands on DSP first.
        auto dir2 = work.getChildFile ("c2"); dir2.createDirectory();
        const auto t2 = makeTrack (dir2, 30.0, 44100);

        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        proc.setNonRealtime (true);
        proc.loadDeckFileAsync (0, t2);
        waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 120000.0);
        proc.cancelDeckAiStems (0);
        configure (proc);
        const auto start = proc.getDeckAnalysis (0).analysisVersion;
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        const bool landed = waitFor ([&]
        {
            buf.clear(); proc.processBlock (buf, midi);
            proc.serviceDeferredActions();
            return proc.hasWaitingDeckAnalysis (0);
        }, 120000.0);   // a ceiling: part A shows the pass takes ~22 s on a quiet Mac
        check (! proc.isIntentCaptureActive() && landed, "neural result held while the deck plays, no take");
        check (proc.isDeckAnalysisSwapHeld (0) && proc.getDeckAnalysis (0).analysisVersion == start,
               "deck still on its load-time version");
        check (proc.applyWaitingDeckAnalysis (0), "user accepts it");
        check (! proc.hasWaitingDeckAnalysis (0) && proc.getDeckAnalysis (0).analysisVersion > start,
               "applied at once, deck still playing");
        check (! proc.isDeckAnalysisRefining (0), "nothing left in flight");
    }

    // ── D ────────────────────────────────────────────────────────────────────
    std::cout << "D. reloading a song does not add cache rows" << std::endl;
    {
        AnalysisCache cache;
        const auto hash = AnalysisCache::hashFile (track);
        const auto rowsBefore = cache.latestVersion (hash);
        info ("cache holds v1..v" + juce::String ((int) rowsBefore) + " for the take's song");
        for (int load = 1; load <= 2; ++load)
        {
            MainPluginProcessor proc;
            proc.prepareToPlay (kRate, kBlock);
            proc.loadDeckFileAsync (0, track);   // a user import: the neural pass runs again
            waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0);
            proc.cancelDeckAiStems (0);
            waitFor ([&] { proc.serviceDeferredActions();
                           return ! proc.isDeckAnalysisRefining (0); }, 60000.0);
            for (int i = 0; i < 5; ++i) { pump (20); proc.serviceDeferredActions(); }
            const auto now = cache.latestVersion (hash);
            check (now == rowsBefore, "reload " + juce::String (load) + ": the neural pass reran and the cache still ends at v"
                                          + juce::String ((int) now));
            check (! proc.hasWaitingDeckAnalysis (0)
                       && proc.getDeckAnalysis (0).analysisVersion == rowsBefore,
                   "reload " + juce::String (load) + ": the channel plays the cached version, no \"new grid\" offered");
        }
    }

    // ── E ────────────────────────────────────────────────────────────────────
    std::cout << "E. matching versions, on a throwaway database" << std::endl;
    {
        const auto db = work.getChildFile ("cache-unit.sqlite");
        AnalysisCache cache (db);
        TrackAnalysis v1;
        v1.sampleRate = 44100.0; v1.durationSeconds = 30.0; v1.detectedBpm = 123.4f;
        v1.beatGridSamples = { 100.0, 21540.5, 42981.0 }; v1.downbeatSample = 100.0;
        v1.tempoCurve = { { 0.0, 123.4f } }; v1.keyPitchClass = 9; v1.keyConfidence = 0.7f;
        v1.analysisVersion = 1;
        cache.store ("h", v1);
        auto v2 = v1; v2.beatGridSamples[1] = 21541.0; v2.beatSource = TrackAnalysis::Source::neural;
        v2.analysisVersion = 2;
        cache.store ("h", v2);

        auto again = v2; again.analysisVersion = 99;   // a rerun's own number is ignored
        check (cache.findMatchingVersion ("h", again) == 2, "an identical rerun matches the version that holds it");
        auto asV1 = v1; asV1.analysisVersion = 7;
        check (cache.findMatchingVersion ("h", asV1) == 1, "an answer equal to an older version reuses that one");
        auto moved = v2; moved.beatGridSamples[2] += 0.5;
        check (cache.findMatchingVersion ("h", moved) == 0, "a beat half a sample away is a new version");
        auto disputed = v2; disputed.tempoCheck = TrackAnalysis::TempoCheck::disputed; disputed.alternateBpm = 82.3f;
        check (cache.findMatchingVersion ("h", disputed) == 0, "a changed tempo check is a new version");
        auto lowKey = v2; lowKey.keyLowConfidence = true;
        check (cache.findMatchingVersion ("h", lowKey) == 0, "a changed key trust flag is a new version");
        check (cache.findMatchingVersion ("other", v1) == 0, "another song never matches");
        TrackAnalysis pinned;
        check (cache.lookup ("h", pinned, 1) && pinned.analysisVersion == 1
                   && pinned.beatGridSamples == v1.beatGridSamples,
               "v1 is still there for a take pinned to it");
    }

    // ── F ────────────────────────────────────────────────────────────────────
    std::cout << "F. the take's stem set is pinned on replay" << std::endl;
    {
        // A stream from before the stemTier event existed: Part A's take with those
        // events removed must still replay exactly (old takes are not broken).
        TrackAnalysis used;
        const auto old = renderReplay (track, work, takeStream, [] (const auto& e) { return ! isStemTier (e); }, takeBlocks, used, "old-stream");
        check (firstDifference (old, liveHash) < 0, "a stream with no stemTier event (recorded before it existed) replays sample-identical");

        // A take on fast-tier stems, two stems switched off mid-take from the UI,
        // offline so the fast windows are computed the same way live and in replay.
        const int blocks = 700;
        Hasher live;
        std::vector<stemdeck::events::Event> stream;
        {
            MainPluginProcessor proc;
            proc.prepareToPlay (kRate, kBlock);
            proc.setNonRealtime (true);
            proc.loadDeckFileAsync (0, track, false);
            waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0);
            pump (50);
            configure (proc);
            proc.pinDeckStemTier (0, MainPluginProcessor::stemTierFast);
            pump (50);
            check (proc.getDeckStemTier (0) == MainPluginProcessor::stemTierFast, "live channel plays fast-tier stems");
            check (proc.beginMasterRecording (work.getChildFile ("tier-take.wav")), "fast-tier take started");
            juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
            for (int b = 0; b < blocks; ++b)
            {
                if (b == 120) proc.setStemMutedDispatched (0, 0, true);
                if (b == 420) proc.setStemMutedDispatched (0, 2, true);
                buf.clear(); proc.processBlock (buf, midi); live.add (buf, kBlock);
                if (b % 32 == 31) { pump (1); proc.serviceDeferredActions(); }
            }
            proc.stopMasterRecording();
            pump (100);
            stemdeck::events::Header header;
            check (stemdeck::events::Reader::read (proc.getLastIntentStreamFile(), header, stream)
                       == stemdeck::events::LoadResult::ok, "fast-tier take stream reads back");
            check ((header.reserved & stemdeck::events::kFlagSoundingClock) != 0, "a new take is marked as stamped where events sound");
            check ((header.reserved & stemdeck::events::kFlagLandsOnGrid) != 0, "a new take is marked as landing on the grid");
            check ((header.reserved & stemdeck::events::kFlagGrooveFollows) != 0, "a new take is marked with the Groove rule it was heard with");
            int tiers = 0, fast = 0;
            for (const auto& e : stream)
                if (isStemTier (e)) { ++tiers; fast += juce::roundToInt (e.param.value) == MainPluginProcessor::stemTierFast; }
            check (tiers == 1 && fast == 1, "the stream holds one stemTier event, fast (" + juce::String (tiers) + " found)");
        }
        const auto pinned = renderReplay (track, work, stream, [] (const auto&) { return true; }, blocks, used, "tier-pinned");
        const int diff = firstDifference (pinned, live);
        check (diff < 0, diff < 0 ? juce::String ("FAST-TIER REPLAY IS SAMPLE-IDENTICAL TO THE TAKE")
                                  : "fast-tier replay differs from block " + juce::String (diff));
        const auto dropped = renderReplay (track, work, stream, [] (const auto& e) { return ! isStemTier (e); }, blocks, used, "tier-dropped");
        info ("without stemTier the replay first differs at block " + juce::String (firstDifference (dropped, live)));
        check (firstDifference (dropped, live) >= 0, "without the stemTier event the replay differs (so the event is what pins it)");
    }

    // ── H ────────────────────────────────────────────────────────────────────
    std::cout << "H. a move from the UI is stamped where it first sounds" << std::endl;
    {
        // Until 2026-12-13 it was stamped at the start of the block before, so replay
        // played every UI move one block early. Two moves: one between blocks, one made
        // while a block renders on another thread (as in the app).
        const int blocks = 400, between = 150, during = 260, inGap = 300;
        // Runs something in the gap between a parameter's raw write and the processor
        // hearing of it. A host, an attachment and mapped MIDI all write that way.
        struct GapListener : juce::AudioProcessorValueTreeState::Listener
        {
            std::function<void()> inTheGap;
            void parameterChanged (const juce::String&, float) override { if (auto f = std::exchange (inTheGap, nullptr)) f(); }
        };
        auto take = [&] (bool includeDuring, Hasher& live, std::vector<stemdeck::events::Event>& stream, std::int64_t& duringStart)
        {
            MainPluginProcessor proc;
            proc.prepareToPlay (kRate, kBlock);
            proc.setNonRealtime (true);
            proc.loadDeckFileAsync (0, track, false);
            waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0);
            pump (50);
            configure (proc);
            proc.pinDeckStemTier (0, MainPluginProcessor::stemTierFast);
            pump (50);
            check (proc.beginMasterRecording (work.getChildFile (includeDuring ? "clock-take-during.wav" : "clock-take.wav")), "clock take started");
            juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
            for (int b = 0; b < blocks; ++b)
            {
                if (b == between) proc.setStemMutedDispatched (0, 1, true);
                // Whole-channel mute is not a parameter: it waits for the next block.
                if (b == between + 50 || b == between + 53) proc.toggleChannelMute (0);
                buf.clear();
                if (includeDuring && b == during + 80)
                {
                    std::atomic<bool> done { false };
                    std::thread audio ([&] { proc.processBlock (buf, midi); done = true; });
                    while (proc.dispatcher().getClockSamples() != (std::int64_t) b * kBlock && ! done) std::this_thread::yield();
                    proc.toggleChannelMute (0);
                    audio.join();
                }
                else if (b == during && includeDuring)
                {
                    std::atomic<bool> done { false };
                    std::thread audio ([&] { proc.processBlock (buf, midi); done = true; });
                    // Once the block has started (its clock is published), move from here.
                    while (proc.dispatcher().getClockSamples() != (std::int64_t) b * kBlock && ! done) std::this_thread::yield();
                    duringStart = proc.dispatcher().getClockSamples();
                    proc.setStemMutedDispatched (0, 3, true);
                    audio.join();
                }
                else if (b == inGap && includeDuring)
                {
                    // A whole block renders inside the gap: it must not play the value yet.
                    GapListener gap;
                    auto& state = proc.parameters();
                    const juce::String id ("deckAFilter");
                    auto* processorListener = (juce::AudioProcessorValueTreeState::Listener*) &proc;   // a private base: only this cast may
                    state.removeParameterListener (id, processorListener);
                    state.addParameterListener (id, &gap);      // called first
                    state.addParameterListener (id, processorListener);
                    bool ran = false;
                    gap.inTheGap = [&] { std::thread audio ([&] { proc.processBlock (buf, midi); }); audio.join(); ran = true; };
                    state.getParameter (id)->setValueNotifyingHost (0.15f);
                    state.removeParameterListener (id, &gap);
                    check (ran, "a block rendered between the parameter write and its event");
                }
                else proc.processBlock (buf, midi);
                live.add (buf, kBlock);
                if (b % 32 == 31) { pump (1); proc.serviceDeferredActions(); }
            }
            proc.stopMasterRecording();
            pump (100);
            stemdeck::events::Header header;
            check (stemdeck::events::Reader::read (proc.getLastIntentStreamFile(), header, stream) == stemdeck::events::LoadResult::ok,
                   "clock take stream reads back");
        };
        Hasher live, liveDuring;
        std::vector<stemdeck::events::Event> stream, streamDuring;
        std::int64_t duringStart = -1, unused = -1;
        take (false, live, stream, unused);
        take (true, liveDuring, streamDuring, duringStart);
        std::int64_t atBetween = -1, atDuring = -1;
        for (const auto& e : streamDuring)
            if (e.type == stemdeck::events::EventType::param && e.param.id == stemdeck::events::ParamId::stemMute)
                (atBetween < 0 ? atBetween : atDuring) = e.atSample;   // sorted: the between move first
        info ("move between blocks " + juce::String (between - 1) + " and " + juce::String (between) + " stamped at block "
              + juce::String ((double) atBetween / kBlock, 2) + "; move during block " + juce::String (during) + " (started at sample "
              + juce::String (duringStart) + ") stamped at block " + juce::String ((double) atDuring / kBlock, 2));
        check (atBetween == (std::int64_t) between * kBlock, "a move between blocks is stamped at the next block, where it first sounds");
        check (atDuring == (std::int64_t) (during + 1) * kBlock, "a move during a block is stamped at the next block");
        TrackAnalysis used;
        const auto replay = renderReplay (track, work, stream, [] (const auto&) { return true; }, blocks, used, "clock");
        const int diff = firstDifference (replay, live);
        check (diff < 0, diff < 0 ? juce::String ("A UI MOVE BETWEEN BLOCKS REPLAYS SAMPLE-IDENTICAL") : "replay differs from block " + juce::String (diff));
        // A move that lands while a block renders: the block plays from the copy of the
        // parameters it took at its start, so the move first sounds in the next block,
        // where it is stamped.
        const auto replayDuring = renderReplay (track, work, streamDuring, [] (const auto&) { return true; }, blocks, used, "clock-during");
        const int diffDuring = firstDifference (replayDuring, liveDuring);
        check (diffDuring < 0, diffDuring < 0 ? juce::String ("A UI MOVE MADE WHILE A BLOCK RENDERS REPLAYS SAMPLE-IDENTICAL")
                                              : "a move made while block " + juce::String (during) + " rendered: replay first differs at block " + juce::String (diffDuring));

        std::int64_t atGap = -1;
        auto early = streamDuring;
        for (auto& e : early)
            if (e.type == stemdeck::events::EventType::param && e.param.id == stemdeck::events::ParamId::filter) { atGap = e.atSample; e.atSample -= kBlock; }
        check (atGap == (std::int64_t) (inGap + 1) * kBlock, "a parameter written before its event is stamped at the next block");
        const int diffEarly = firstDifference (renderReplay (track, work, early, [] (const auto&) { return true; }, blocks, used, "clock-gap-early"), liveDuring);
        check (diffEarly == inGap, "and playing it in the block that rendered in between would be heard (first differs at block " + juce::String (diffEarly) + ")");

        // The same take as an older build wrote it: UI moves one block early, no flag.
        // It must replay exactly as the old code replayed it: the moves one block early.
        auto old = stream;
        for (auto& e : old)
            if (e.type == stemdeck::events::EventType::param && e.param.id == stemdeck::events::ParamId::stemMute) e.atSample -= kBlock;
        const auto oldA = renderReplay (track, work, old, [] (const auto&) { return true; }, blocks, used, "clock-old-a");
        const auto oldB = renderReplay (track, work, old, [] (const auto&) { return true; }, blocks, used, "clock-old-b");
        check (firstDifference (oldA, oldB) < 0, "an old-format stream replays the same every time");
        info ("old-format stream first differs from the take at block " + juce::String (firstDifference (oldA, live)));
        // Its move lands a block early, so it differs from the take from that move on,
        // never before it, and before the next move (the channel mute at between+50).
        // Exactly which block depends on the stem's level there (a gain ramps in).
        const int oldDiff = firstDifference (oldA, live);
        check (oldDiff >= between - 1 && oldDiff < between + 50,
               "an old-format stream still plays its move a block early, as it always did, and nothing else moves");
    }

    // ── G ────────────────────────────────────────────────────────────────────
    std::cout << "G. closing the app while the neural pass runs neither crashes nor hangs" << std::endl;
    {
        // Three points: as the load starts, mid-pass, and with a result parked. The
        // editor is open each time, as in the app; it goes first, as a host does it.
        const char* when[] { "just after the load", "while the neural pass runs", "with a new grid waiting" };
        for (int point = 0; point < 3; ++point)
        {
            // A song the cache has not seen, or the pass matches the cached version
            // (part D) and nothing waits.
            const auto dir = work.getChildFile ("close-" + juce::String (point));
            dir.createDirectory();
            const auto song = makeTrack (dir, 30.0, 44100);
            auto proc = std::make_unique<MainPluginProcessor>();
            proc->prepareToPlay (kRate, kBlock);
            std::unique_ptr<juce::AudioProcessorEditor> ed (proc->createEditor());
            if (ed != nullptr) ed->setSize (1280, 800);
            configure (*proc);
            proc->loadDeckFileAsync (0, song);
            if (point >= 1) waitFor ([&] { return proc->isDeckAnalysisRefining (0); }, 60000.0);
            if (point == 2) setParam (*proc, "deckAPlay", 1.0f);   // held only while it plays
            if (point == 2) waitFor ([&] { return proc->hasWaitingDeckAnalysis (0); }, 600000.0);
            const bool reached = point == 0 || (point == 1 ? proc->isDeckAnalysisRefining (0) : proc->hasWaitingDeckAnalysis (0));
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            ed.reset();
            proc.reset();
            const double ms = juce::Time::getMillisecondCounterHiRes() - t0;
            info (juce::String (when[point]) + ": state reached " + (reached ? "yes" : "NO") + ", closed in " + juce::String (ms, 0) + " ms");
            check (reached, juce::String ("reached the state: ") + when[point]);
            check (ms < 15000.0, juce::String ("closed without hanging ") + when[point]);
            pump (200);   // a closure posted by a finished job must find nothing to touch
        }
    }

    // ── K ────────────────────────────────────────────────────────────────────
    std::cout << "K. a song loads while neural passes run and wait" << std::endl;
    {
        // Until 2026-12-22 the pass shared the two load workers behind a lock: one
        // running and one waiting took both, and the next song waited for a pass to end.
        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        std::array<juce::File, 4> songs;
        for (int i = 0; i < 4; ++i)
        {
            const auto dir = work.getChildFile ("busy-" + juce::String (i));
            dir.createDirectory();
            songs[(size_t) i] = makeTrack (dir, 240.0 + i, 44100);
        }
        for (int d = 0; d < 3; ++d) proc.loadDeckFileAsync (d, songs[(size_t) d]);
        const auto passes = [&] { int n = 0; for (int d = 0; d < 3; ++d) n += proc.isDeckAnalysisRefining (d) ? 1 : 0; return n; };
        check (waitFor ([&] { return passes() == 3; }, 60000.0), "three neural passes queued at once");
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        proc.loadDeckFileAsync (3, songs[3], false);
        const bool loaded = waitFor ([&] { return proc.getDeckLoadedAudio (3) != nullptr; }, 120000.0);
        info ("loaded in " + juce::String (juce::Time::getMillisecondCounterHiRes() - t0, 0) + " ms with " + juce::String (passes()) + " of 3 passes still to finish");
        check (loaded && passes() >= 2, "the fourth song did not wait for the passes");

        // Clearing the channels ends their passes: nothing works on for a song that is gone.
        const double t1 = juce::Time::getMillisecondCounterHiRes();
        for (int d = 0; d < 3; ++d) proc.clearDeck (d);
        const bool ended = waitFor ([&] { return passes() == 0; }, 120000.0);
        info ("passes ended " + juce::String (juce::Time::getMillisecondCounterHiRes() - t1, 0) + " ms after clearing");
        check (ended, "the passes of cleared channels end");
    }

    // ── J ────────────────────────────────────────────────────────────────────
    std::cout << "J. a long take with UI moves and host automation drops nothing and replays exactly" << std::endl;
    {
        // The audio runs on its own thread at about real time. Before every block it
        // writes a host automation value (the channel fader, as a DAW does on its audio
        // thread); the UI switches stems at 60 Hz on the message thread meanwhile.
        const int blocks = 5200;   // about 60 s at 512 / 44.1 kHz
        Hasher live;
        std::vector<stemdeck::events::Event> stream;
        int dropped = -1, uiMoves = 0, directWrites = 0, otherMoves = 0;
        {
            MainPluginProcessor proc;
            proc.prepareToPlay (kRate, kBlock);
            proc.setNonRealtime (true);
            proc.loadDeckFileAsync (0, track, false);
            waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0);
            pump (50);
            configure (proc);
            check (proc.beginMasterRecording (work.getChildFile ("stress-take.wav")), "stress take started");
            std::atomic<bool> done { false };
            std::thread audio ([&]
            {
                juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
                auto* fader = proc.parameters().getParameter ("deckAFader");
                const double blockMs = 1000.0 * kBlock / kRate;
                double next = juce::Time::getMillisecondCounterHiRes();
                Hasher h;
                for (int b = 0; b < blocks; ++b)
                {
                    if (fader != nullptr) fader->setValueNotifyingHost (0.55f + 0.4f * std::sin ((float) b * 0.013f));
                    buf.clear(); proc.processBlock (buf, midi); h.add (buf, kBlock);
                    next += blockMs;
                    const double wait = next - juce::Time::getMillisecondCounterHiRes();
                    if (wait > 0.0) std::this_thread::sleep_for (std::chrono::microseconds ((int) (wait * 1000.0)));
                }
                live = h;
                done = true;
            });
            int stem = 0;
            while (! done)
            {
                proc.setStemMutedDispatched (0, stem % 4, (stem / 4) % 2 == 0);
                ++stem; ++uiMoves;
                // A host, an attachment or mapped MIDI writes the parameter first and the
                // take hears of it after: the block must not play it before its stamp.
                if (stem % 3 == 0)
                    if (auto* p = proc.parameters().getParameter (stem % 2 == 0 ? "deckAFilter" : "deckALow"))
                        { p->setValueNotifyingHost (0.5f + 0.3f * std::sin ((float) stem * 0.37f)); ++directWrites; }
                // State outside the parameters: deck transport and whole-channel mute.
                if (stem % 41 == 0) { proc.beatJumpDeck (0, (stem / 41) % 3 == 0 ? -1.0 : 0.25); ++otherMoves; }
                if (stem % 97 == 0) { proc.setDeckLoopSeconds (0, 4.0, 5.0); proc.setDeckLoopActive (0, true); ++otherMoves; }
                if (stem % 97 == 20) { proc.clearDeckLoop (0); ++otherMoves; }
                if (stem % 61 == 0 || stem % 61 == 4) { proc.toggleChannelMute (0); ++otherMoves; }
                pump (16);                       // ~60 Hz, and the 30 Hz timer drains the queue
            }
            audio.join();
            proc.stopMasterRecording();
            pump (100);
            dropped = proc.getDroppedCaptureEventCount();
            stemdeck::events::Header header;
            check (stemdeck::events::Reader::read (proc.getLastIntentStreamFile(), header, stream) == stemdeck::events::LoadResult::ok,
                   "stress take stream reads back");
        }
        int host = 0, ui = 0;
        for (const auto& e : stream)
            if (e.type == stemdeck::events::EventType::param)
            {
                if (e.param.id == stemdeck::events::ParamId::channelFader) ++host;
                if (e.param.id == stemdeck::events::ParamId::stemMute) ++ui;
            }
        info (juce::String (MainPluginProcessor().getParameters().size()) + " parameters copied per block");
        info (juce::String (blocks) + " blocks, " + juce::String (host) + " host automation events and " + juce::String (ui)
              + " of " + juce::String (uiMoves) + " UI moves captured, plus " + juce::String (directWrites) + " direct parameter writes and "
              + juce::String (otherMoves) + " seek, loop and channel mute moves, " + juce::String (dropped) + " dropped");
        check (dropped == 0, "no control event dropped");
        check (ui == uiMoves, "every UI move is in the take");
        // (A host write of an unchanged value sends no event, so fewer than one per block.)
        TrackAnalysis used;
        const auto replay = renderReplay (track, work, stream, [] (const auto&) { return true; }, blocks, used, "stress");
        const int diff = firstDifference (replay, live);
        check (diff < 0, diff < 0 ? juce::String ("STRESS TAKE REPLAYS SAMPLE-IDENTICAL") : "stress replay differs from block " + juce::String (diff));
    }

    // ── I ────────────────────────────────────────────────────────────────────
    std::cout << "I. many processors opened, run and closed back to back never hang" << std::endl;
    {
        // The 70-minute hang (2026-12-13): the loudness meter's thread was force-killed
        // at teardown on a loaded machine and died holding its event's mutex; the next
        // processor's audio thread then waited on it forever. A watchdog turns a hang
        // into a failure here, besides ctest's timeout.
        std::atomic<int> cycle { -1 };
        std::atomic<bool> finished { false };
        std::thread watchdog ([&]
        {
            int last = -2; double since = juce::Time::getMillisecondCounterHiRes();
            while (! finished)
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (200));
                if (cycle != last) { last = cycle; since = juce::Time::getMillisecondCounterHiRes(); continue; }
                if (juce::Time::getMillisecondCounterHiRes() - since > 120000.0)
                {
                    std::cout << "  FAIL cycle " << last << " made no progress for 120 s: hung" << std::endl
                              << "ANALYSIS_HOLD_FAILED" << std::endl;
                    std::_Exit (1);
                }
            }
        });
        double worst = 0.0;
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        for (int c = 0; c < 24; ++c)
        {
            cycle = c;
            auto proc = std::make_unique<MainPluginProcessor>();
            proc->prepareToPlay (kRate, kBlock);
            proc->setNonRealtime (true);
            // Fill the meter's backlog faster than real time, then close at once.
            for (int b = 0; b < 160; ++b)
            {
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < kBlock; ++i) buf.setSample (ch, i, 0.3f * std::sin ((float) (b * kBlock + i) * 0.05f));
                proc->processBlock (buf, midi);
            }
            const double t0 = juce::Time::getMillisecondCounterHiRes();
            proc.reset();
            worst = juce::jmax (worst, juce::Time::getMillisecondCounterHiRes() - t0);
        }
        finished = true;
        watchdog.join();
        info ("24 processors closed with a full loudness backlog, slowest close " + juce::String (worst, 0) + " ms");
        check (worst < 15000.0, "every close finished promptly");
    }

    reopenKeepsTempo (track);

    work.deleteRecursively();
    std::cout << (failures == 0 ? "ANALYSIS_HOLD_OK" : "ANALYSIS_HOLD_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
