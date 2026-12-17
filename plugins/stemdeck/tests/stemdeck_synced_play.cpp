// A synced channel must land on the project grid whenever Play is pressed,
// however long after it was cued, and stay there.
//
// The real processor at 48 kHz plays a 44.1 kHz click track whose tempo rises from
// 120 to 122 BPM (so Strict follows the beats and its map is not a straight line).
// The deck is cued on one of its beats while stopped, the transport runs on for a
// fractional number of beats, then Play is pressed. Every click in the output is
// placed against the project grid (the transport's beat at each block).
//
// It must also keep a nudge set by hand, go on from where it was paused, keep the beat
// through jumps and loops, and leave takes from before 2026-12-17 sounding as they did
// (Setup::oldRule is the code path they replay through, so it shows the fault).
//
// It used to fail two ways (DeckPlayer kept "cue minus locked position" as a fixed
// sample offset when the cue was consumed):
//   - the click landed wherever Play fell between two beats (here 0.37 beat late);
//   - a sample offset many beats long, on a map whose speed differs between the cue
//     and the locked position, drifts in beats as the song goes on.
//
// Material: a generated click track, unique per run so the analysis cache is cold.
// This proves the mechanism; it says nothing about how the grid fits real music.
#include "MainPluginProcessor.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
void set (MainPluginProcessor& p, const juce::String& id, float v)
{
    auto* q = p.parameters().getParameter (id);
    if (q == nullptr) { std::cout << "no parameter " << id << std::endl; std::exit (2); }
    q->setValueNotifyingHost (q->convertTo0to1 (v));
}

constexpr double kSourceRate = 44100.0, kHostRate = 48000.0, kSeconds = 150.0;
constexpr int kBlock = 512;

std::vector<double> clickTimes()
{
    std::vector<double> t;
    for (double x = 0.237; x < kSeconds - 1.0; x += 60.0 / (120.0 + 2.0 * x / kSeconds)) t.push_back (x);
    return t;
}

juce::File writeClicks()
{
    const auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                       .getChildFile ("stemdeck-synced-play-" + juce::String (juce::Time::currentTimeMillis()) + ".wav");
    const int n = (int) (kSeconds * kSourceRate);
    juce::AudioBuffer<float> b (2, n); b.clear();
    juce::Random rng (juce::Time::currentTimeMillis());
    for (int i = 0; i < n; ++i) { const float v = (rng.nextFloat() - 0.5f) * 0.001f; b.setSample (0, i, v); b.setSample (1, i, v); }
    int k = 0;
    for (double t : clickTimes())
    {
        const int at = (int) std::round (t * kSourceRate);
        const float accent = (k++ % 4 == 0) ? 1.0f : 0.7f;
        for (int i = 0; i < (int) (0.06 * kSourceRate) && at + i < n; ++i)
        {
            const double s = i / kSourceRate;
            const float v = accent * (float) (0.6 * std::exp (-s * 60.0) * std::sin (juce::MathConstants<double>::twoPi * 70.0 * s)
                                            + 0.35 * std::exp (-s * 300.0) * std::sin (juce::MathConstants<double>::twoPi * 1800.0 * s));
            b.addSample (0, at + i, v); b.addSample (1, at + i, v);
        }
    }
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = f.createOutputStream())
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}
                                                  .withSampleRate (kSourceRate).withNumChannels (2).withBitsPerSample (24)))
            w->writeFromAudioSampleBuffer (b, 0, n);
    return f;
}

struct Landing { double firstMs = 0, earlyMs = 0, lateMs = 0; int clicks = 0; };

struct Setup
{
    int mode = 0;                // 0 Strict, 1 Groove, 2 Anchor
    float knobNudge = 0.0f;      // BPM added to the analysed tempo
    float gridNudge = 0.0f;      // beats, set by hand before Play
    bool oldRule = false;        // as a take from before 2026-12-17 is replayed
};

// One processor with the song loaded, the project running and the deck stopped.
struct Rig
{
    MainPluginProcessor p;
    juce::AudioBuffer<float> block { 2, kBlock };
    juce::MidiBuffer midi;
    double analysisLateMs = 0.0;

    explicit Rig (const juce::File& song, const Setup& how)
    {
        p.prepareToPlay (kHostRate, kBlock);
        p.loadDeckFileAsync (0, song, true);
        for (int i = 0; i < 1500 && p.getDeckPath (0) != song.getFullPathName(); ++i) pump (10);
        for (int i = 0; i < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++i) pump (10);
        pump (200);
        p.serviceDeferredActions();
        const auto an = p.getDeckAnalysis (0);
        const auto follow = BeatSyncEngine::describeFollow (an, an.detectedBpm);
        check (follow.follows, "Strict follows this track's tempo change (" + juce::String (an.detectedBpm, 3) + " BPM, "
                               + juce::String (follow.used) + "/" + juce::String (follow.beats) + " beats)");
        const float knob = p.parameters().getRawParameterValue ("deckABpm")->load();
        check (std::abs (knob - an.detectedBpm) < 0.011f, "the tempo knob holds the neural tempo (" + juce::String (knob, 3) + ")");

        // The app lands the beats it FOUND. The neural model places these synthetic
        // clicks late by a steady amount (17 ms; on real songs it does not, see the FMAK
        // report), which is the analysis, not the sync under test, so it is taken out.
        std::vector<double> late;
        const auto times = clickTimes();
        for (const double beat : an.beatGridSamples)
        {
            double nearest = 1.0e9;
            for (const double t : times) if (const double d = beat / an.sampleRate - t; std::abs (d) < std::abs (nearest)) nearest = d;
            late.push_back (nearest * 1000.0);
        }
        std::sort (late.begin(), late.end());
        analysisLateMs = late.empty() ? 0.0 : late[late.size() / 2];

        stemdeck::events::Header header;
        if (! how.oldRule) header.reserved |= stemdeck::events::kFlagLandsOnGrid;
        p.adoptStreamRules (header);
        if (how.knobNudge != 0.0f) set (p, "deckABpm", an.detectedBpm + how.knobNudge);
        if (how.gridNudge != 0.0f) set (p, "deckABeatOffset", how.gridNudge);
        set (p, "hostSync", 0.0f); set (p, "beatSync", 1.0f); set (p, "deckASync", 1.0f);
        set (p, "deckASyncMode", (float) how.mode); set (p, "masterBpm", 124.0f); set (p, "deckAKeyLock", 1.0f);
        set (p, "crossfader", 0.0f);
        pump (30);
        p.setNonRealtime (true);
        // Starting the transport also presses Play on every loaded deck, so the deck is
        // stopped again before a block.
        p.setPerformanceTransportPlaying (true);
        set (p, "deckAPlay", 0.0f);
        for (int i = 0; i < 8; ++i) { block.clear(); p.processBlock (block, midi); }
    }

    void play (bool on) { set (p, "deckAPlay", on ? 1.0f : 0.0f); p.serviceDeferredActions(); }

    // The project runs on for `beats` with the deck stopped.
    void wait (double beats)
    {
        const double from = p.getTransportSnapshot().ppqPosition;
        float loudest = 0.0f; int n = 0;
        for (; n < 20000 && p.getTransportSnapshot().ppqPosition < from + beats; ++n)
        {
            block.clear(); p.processBlock (block, midi);
            if (n > 20) loudest = std::max (loudest, block.getMagnitude (0, kBlock));   // after the tail of a stop
        }
        check (n < 20000 && loudest < 0.002f, "the transport ran on while the deck stayed silent");
    }

    // Render, and place every click against the project grid.
    Landing render (double seconds)
    {
        const int blocks = (int) (seconds * kHostRate / kBlock);
        std::vector<float> out ((size_t) blocks * kBlock);
        std::vector<double> ppq ((size_t) blocks);
        for (int b = 0; b < blocks; ++b)
        {
            block.clear(); p.processBlock (block, midi);
            ppq[(size_t) b] = p.getTransportSnapshot().ppqPosition;   // the beat at this block's start
            for (int i = 0; i < kBlock; ++i) out[(size_t) (b * kBlock + i)] = 0.5f * (block.getSample (0, i) + block.getSample (1, i));
            if (b % 64 == 0) p.serviceDeferredActions();
        }
        const int latency = p.getLatencySamples();
        // A click: the first sample over a quarter of the loudest peak after 150 ms without one.
        float top = 0.0f; for (float v : out) top = std::max (top, std::abs (v));
        std::vector<double> errorsMs, at;
        const int gap = (int) (0.15 * kHostRate);
        int sinceLoud = gap;
        const double beatMs = 60000.0 / 124.0;
        for (size_t i = 0; i < out.size(); ++i)
        {
            if (std::abs (out[i]) <= 0.25f * top) { ++sinceLoud; continue; }
            if (sinceLoud >= gap)
                if (const double s = (double) i - latency; s >= 0)
                {
                    const size_t b = (size_t) s / kBlock;
                    const double beat = ppq[b] + (s - (double) b * kBlock) * 124.0 / (60.0 * kHostRate);
                    errorsMs.push_back (std::remainder ((beat - std::round (beat)) * beatMs + analysisLateMs, beatMs));
                    at.push_back ((double) i / kHostRate);
                }
            sinceLoud = 0;
        }
        Landing r; r.clicks = (int) errorsMs.size();
        if (errorsMs.empty()) return r;
        r.firstMs = errorsMs.front();
        auto medianOf = [] (std::vector<double> v) { std::sort (v.begin(), v.end()); return v.empty() ? 0.0 : v[v.size() / 2]; };
        std::vector<double> early, lateOnes;
        for (size_t i = 0; i < errorsMs.size(); ++i)
        {
            if (at[i] < 10.0) early.push_back (errorsMs[i]);
            if (at[i] > seconds - 15.0) lateOnes.push_back (errorsMs[i]);
        }
        r.earlyMs = medianOf (early); r.lateMs = medianOf (lateOnes);
        return r;
    }
};

juce::String say (const Landing& r)
{
    return juce::String (r.clicks) + " clicks; first " + juce::String (r.firstMs, 1) + " ms, first 10 s "
         + juce::String (r.earlyMs, 1) + " ms, last 15 s " + juce::String (r.lateMs, 1) + " ms";
}

// Cue on source beat `cueBeat`, run the transport `waitBeats` with the deck stopped,
// press Play and render `seconds`.
Landing cueWaitPlay (const juce::File& song, int cueBeat, double waitBeats, double seconds, const Setup& how, const juce::String& name)
{
    Rig rig (song, how);
    const double cue = clickTimes()[(size_t) cueBeat];
    rig.p.seekDeckSeconds (0, cue);
    rig.p.serviceDeferredActions();
    rig.wait (waitBeats);
    rig.play (true);
    rig.block.clear(); rig.p.processBlock (rig.block, rig.midi);
    const double moved = (rig.p.getDeckPlayheadSeconds (0) - cue) * 1000.0;
    const auto r = rig.render (seconds);
    std::cout << "  ..   " << name << ": " << say (r) << "; started " << moved << " ms from the cue" << std::endl;
    if (! how.oldRule)
        check (std::abs (moved) < 250.0 + 12.0, name + ": Play starts within half a beat of the cue");
    check (r.clicks > seconds, name + ": the deck played its clicks");
    return r;
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    const auto song = writeClicks();
    std::cout << "synced Play lands on the grid (generated click track, 120->122 BPM, 44.1 kHz into 48 kHz)" << std::endl;
    const auto lands = [] (const Landing& r, const juce::String& name, double limit = 8.0)
    {
        check (std::abs (r.firstMs) < 20.0, name + ": the first click lands on a grid beat (" + juce::String (r.firstMs, 1) + " ms)");
        check (std::abs (r.earlyMs) < limit, name + ": the first 10 s sit on the grid (" + juce::String (r.earlyMs, 1) + " ms)");
        check (std::abs (r.lateMs) < limit, name + ": the end is still on the grid (" + juce::String (r.lateMs, 1) + " ms)");
    };

    // Cued on beat 40, Play pressed 37.37 beats later: a fraction of a beat off any beat.
    const auto near = cueWaitPlay (song, 40, 37.37, 60.0, {}, "near cue");
    lands (near, "near cue");
    // ~150 beats from where the project would put the deck.
    lands (cueWaitPlay (song, 160, 8.61, 60.0, {}, "far cue"), "far cue");

    // The tempo knob a hair off the song's tempo (under 0.1%, still "the song's tempo").
    { Setup how; how.knobNudge = 0.1f;
      const auto c = cueWaitPlay (song, 40, 12.5, 60.0, how, "knob 0.1 BPM off");
      check (std::abs (c.earlyMs - near.earlyMs) < 2.0 && std::abs (c.lateMs - near.lateMs) < 2.0,
             "knob a hair off: the same as with the knob on the song's tempo (" + juce::String (c.earlyMs - near.earlyMs, 1)
             + " and " + juce::String (c.lateMs - near.lateMs, 1) + " ms)"); }

    // The other modes that hold a place on the grid (Free Drift does not, by design).
    for (int mode : { 1, 2 })
    { Setup how; how.mode = mode; const juce::String name = mode == 1 ? "Groove" : "Anchor";
      const auto r = cueWaitPlay (song, 160, 8.61, 40.0, how, name);
      if (mode == 2) lands (r, name);
      // Groove plays at the song's average tempo, so it drifts on this track by design
      // (about 2 ms a second here). What sync owes it is the landing.
      else check (std::abs (r.firstMs) < 20.0, name + ": the first click lands on a grid beat (" + juce::String (r.firstMs, 1) + " ms)"); }

    // The rule old takes are replayed with: this is the fault, kept on purpose.
    { Setup how; how.oldRule = true;
      const auto o = cueWaitPlay (song, 40, 37.37, 60.0, how, "old rule, near cue");
      const auto f = cueWaitPlay (song, 160, 8.61, 60.0, how, "old rule, far cue");
      check (std::abs (o.earlyMs) > 60.0 && std::abs (f.earlyMs) > 60.0, "the old rule still starts off the grid, as old takes were heard");
      // That they sound exactly as they did is StemDeckOldTakes' job, against the old code.
      check (std::abs (o.earlyMs - f.earlyMs) > 30.0, "under the old rule the error depends on the cue"); }

    // A nudge set by hand is the user's: the track lands that far from the grid, and stays.
    { Setup how; how.gridNudge = 0.1f;
      const auto n = cueWaitPlay (song, 40, 37.37, 40.0, how, "nudged 0.1 beat");
      const double want = -0.1 * 60000.0 / 124.0;
      check (std::abs (n.earlyMs - want) < 8.0 && std::abs (n.lateMs - want) < 8.0,
             "a manual nudge is kept (" + juce::String (n.earlyMs, 1) + " ms, wanted " + juce::String (want, 1) + ")"); }

    {
        Rig rig (song, {});
        auto& p = rig.p;
        const auto where = [&] { return p.getDeckPlayheadSeconds (0); };
        const auto one = [&] { rig.block.clear(); p.processBlock (rig.block, rig.midi); };
        p.seekDeckSeconds (0, clickTimes()[40]); p.serviceDeferredActions();
        rig.wait (3.3); rig.play (true); rig.render (8.0);

        // Pause, wait, Play with no new cue: from where it stopped, on the grid.
        rig.play (false); one();
        const double paused = where();
        rig.wait (21.4); rig.play (true); one();
        const double moved = (where() - paused) * 1000.0;
        check (std::abs (moved) < 262.0, "Play after a pause goes on from where it stopped (" + juce::String (moved, 1) + " ms away)");
        auto r = rig.render (20.0); std::cout << "  ..   after a pause: " << say (r) << std::endl;
        lands (r, "after a pause");

        // A beat jump while playing keeps the beat.
        double before = where(); p.beatJumpDeck (0, 2.0); p.serviceDeferredActions(); one();
        std::cout << "  ..   beat jump moved " << where() - before << " s" << std::endl;
        check (where() - before > 3.0, "the beat jump moved the track");
        r = rig.render (20.0); std::cout << "  ..   after a beat jump: " << say (r) << std::endl;
        check (std::abs (r.earlyMs) < 12.0 && std::abs (r.lateMs) < 12.0, "a beat jump stays on the grid");

        // A four-beat loop.
        const auto times = clickTimes();
        size_t k = 0; while (times[k] < where() + 1.0) ++k;
        p.setDeckLoopSeconds (0, times[k], times[k + 4]); p.setDeckLoopActive (0, true); p.serviceDeferredActions();
        r = rig.render (20.0); std::cout << "  ..   in a four-beat loop: " << say (r) << std::endl;
        check (where() >= times[k] - 0.1 && where() <= times[k + 4] + 0.1, "the track is in its loop");
        check (std::abs (r.earlyMs) < 12.0 && std::abs (r.lateMs) < 12.0, "a loop stays on the grid");
        p.setDeckLoopActive (0, false); p.clearDeckLoop (0); p.serviceDeferredActions(); rig.render (1.0);

        // Sync switched off and on again while it plays: on the grid, from where it is.
        set (p, "deckASync", 0.0f); p.serviceDeferredActions(); rig.render (7.0);
        before = where();
        set (p, "deckASync", 1.0f); p.serviceDeferredActions(); one();
        const double hop = (where() - before) * 1000.0;
        check (std::abs (hop) < 262.0, "Sync on while playing moves the track under half a beat (" + juce::String (hop, 1) + " ms)");
        r = rig.render (20.0); std::cout << "  ..   Sync on while playing: " << say (r) << std::endl;
        check (std::abs (r.earlyMs) < 12.0 && std::abs (r.lateMs) < 12.0, "Sync on while playing lands on the grid");

        // A jump to a chosen place while playing goes exactly there.
        const double target = times[60] + 0.2;
        p.seekDeckSeconds (0, target); p.serviceDeferredActions(); one();
        const double off = (where() - target) * 1000.0;
        check (off > -2.0 && off < 14.0, "a jump while playing goes where it was sent (" + juce::String (off, 1) + " ms)");
    }

    // A song the old code analysed: its stored beats are 35 ms early. A new load must not
    // use them (it would sit 35 ms off a song analysed today), and an old take, pinned to
    // that version, must.
    {
        const auto other = writeClicks();
        const auto hash = AnalysisCache::hashFile (other);
        const auto lateness = [] (const TrackAnalysis& a)
        {
            const auto times = clickTimes(); std::vector<double> off;
            for (double beat : a.beatGridSamples)
            {
                double nearest = 1.0e9;
                for (double t : times) if (const double d = beat / a.sampleRate - t; std::abs (d) < std::abs (nearest)) nearest = d;
                off.push_back (nearest * 1000.0);
            }
            std::sort (off.begin(), off.end()); return off.empty() ? 999.0 : off[off.size() / 2];
        };
        TrackAnalysis old;
        {
            juce::AudioFormatManager fm; fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (other));
            juce::AudioBuffer<float> b (2, (int) rd->lengthInSamples); rd->read (&b, 0, b.getNumSamples(), 0, true, true);
            old = TrackAnalyzer::analyze (b, rd->sampleRate);
        }
        for (auto& beat : old.beatGridSamples) beat -= 1536.0;   // as the old code stored them
        old.downbeatSample -= 1536.0; old.method = 1; old.analysisVersion = 1;
        AnalysisCache cache; cache.store (hash, old);
        std::cout << "  ..   old stored beats are " << juce::String (lateness (old), 1) << " ms from the clicks" << std::endl;

        Rig rig (other, {});
        const auto now = rig.p.getDeckAnalysis (0);
        check (now.method == TrackAnalysis::kMethod && now.analysisVersion > 1, "a new load is analysed again (v" + juce::String ((int) now.analysisVersion) + "), not given the old beats");
        TrackAnalysis dsp;
        check (cache.lookup (hash, dsp, 2) && dsp.beatSource == TrackAnalysis::Source::dsp && std::abs (lateness (dsp)) < 12.0,
               "its first, DSP beats sit on the clicks (" + juce::String (lateness (dsp), 1) + " ms)");
        rig.play (false);
        check (rig.p.pinDeckAnalysisVersion (0, 1) && rig.p.getDeckAnalysis (0).beatGridSamples == old.beatGridSamples
                   && rig.p.getDeckAnalysis (0).method == 1, "an old take still gets its own beats, to the sample");
        TrackAnalysis again;
        check (cache.lookup (hash, again) && again.method == TrackAnalysis::kMethod, "the next new load still gets the new beats");
        other.deleteFile();
    }

    song.deleteFile();
    std::cout << (failures == 0 ? "PASS" : "FAIL") << std::endl;
    return failures == 0 ? 0 : 1;
}
