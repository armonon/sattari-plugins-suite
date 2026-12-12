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
#include <juce_audio_formats/juce_audio_formats.h>
#include <iostream>
#include <cmath>
#include <cstring>
#include <vector>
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

bool noStems (MainPluginProcessor& p)
{
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        if (p.deckAt (0).getStemAudio (lane) != nullptr) return false;
    return true;
}

// A replay pass: fresh processor, no neural pass, optionally pinned to `version`.
Hasher renderReplay (const juce::File& track, const juce::File& takeDir,
                            std::uint32_t version, int blocks, TrackAnalysis& used)
{
    MainPluginProcessor proc;
    proc.prepareToPlay (kRate, kBlock);
    proc.setNonRealtime (true);
    proc.loadDeckFileAsync (0, track, false);   // a restore: no neural pass, no stem split
    waitFor ([&] { return proc.deckAt (0).getRefinedAnalysis() != nullptr; }, 20000.0);
    if (version != 0)
        check (proc.pinDeckAnalysisVersion (0, version),
               "replay: pinned the take's analysis version " + juce::String ((int) version));
    pump (50);
    configure (proc);
    used = proc.getDeckAnalysis (0);
    proc.beginMasterRecording (takeDir.getChildFile ("replay-" + juce::String ((int) version) + ".wav"));
    Hasher h;
    juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b)
    {
        buf.clear(); proc.processBlock (buf, midi); h.add (buf, kBlock);
        if (b % 32 == 31) { pump (1); proc.serviceDeferredActions(); }
    }
    proc.stopMasterRecording();
    return h;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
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
        check (noStems (proc), "no stem lanes appeared (separation cancelled)");
        liveHash = h;

        const auto logFile = proc.getLastPerformanceEventLogFile();
        proc.stopMasterRecording();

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
        // The audio thread picks it up from the published grid, without rebuilding.
        buf.clear(); proc.processBlock (buf, midi);
        check (proc.getDeckBeatGridLines (0).size() > 0, "grid lines available after the swap");
    }

    // ── B ────────────────────────────────────────────────────────────────────
    std::cout << "B. replay pins the take's version" << std::endl;
    {
        TrackAnalysis used;
        const auto pinned = renderReplay (track, work, takeVersion, takeBlocks, used);
        check (used.analysisVersion == takeVersion && sameGrid (used, takeAnalysis),
               "replay renders on the take's grid although the cache's newest is v"
                   + juce::String ((int) appliedVersion));
        const int diff = firstDifference (pinned, liveHash);
        if (diff >= 0)
            info ("first differing block " + juce::String (diff) + " (live peak "
                  + juce::String (diff < (int) liveHash.peak.size() ? liveHash.peak[(size_t) diff] : -1.0f, 4)
                  + ", replay peak "
                  + juce::String (diff < (int) pinned.peak.size() ? pinned.peak[(size_t) diff] : -1.0f, 4) + ")");
        check (diff < 0, diff < 0 ? "PINNED REPLAY IS SAMPLE-IDENTICAL TO THE TAKE"
                                  : "pinned replay DIVERGED from the take");

        TrackAnalysis newest;
        const auto unpinned = renderReplay (track, work, 0, takeBlocks, newest);
        info ("unpinned replay loads " + gridSummary (newest) + ", first differs at block "
              + juce::String (firstDifference (unpinned, liveHash)));
        check (newest.analysisVersion != takeVersion && firstDifference (unpinned, liveHash) >= 0,
               "rendering on the newer version differs (so the pin is what makes replay identical)");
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

    work.deleteRecursively();
    std::cout << (failures == 0 ? "ANALYSIS_HOLD_OK" : "ANALYSIS_HOLD_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
