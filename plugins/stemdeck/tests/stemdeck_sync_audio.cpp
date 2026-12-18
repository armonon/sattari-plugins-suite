#include "DeckPlayer.h"
#include "WarpEngine.h"
#include "TransportSync.h"
#include "MainPluginProcessor.h"
#include "BlocksModel.h"
#include <iostream>
#include <cmath>

static int failures = 0;
static void check (bool ok, const char* message)
{
    if (! ok) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}

static std::shared_ptr<DeckPlayer::LoadedAudio> clicks (double sr, double bpm)
{
    auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
    audio->sourceSampleRate = sr;
    audio->audio.setSize (2, (int) (sr * 40));
    audio->audio.clear();
    audio->analysis.sampleRate = sr;
    audio->analysis.detectedBpm = (float) bpm;
    audio->analysis.durationSeconds = 40;
    for (double t = 0; t < 40; t += 60.0 / bpm)
        audio->analysis.beatGridSamples.push_back (t * sr);
    for (double t = 0; t < 39.9; t += 60.0 / bpm)
        for (int j = 0; j < (int) (sr * 0.005); ++j)
        {
            const float s = (float) (0.8 * std::sin (j * 0.43) * std::exp (-j / (sr * 0.001)));
            for (int ch = 0; ch < 2; ++ch) audio->audio.setSample (ch, (int) std::round (t * sr) + j, s);
        }
    return audio;
}

static void renderPair (bool keyLock, int block, double sr)
{
    DeckPlayer a, b;
    a.prepare (sr, block, 2); b.prepare (sr, block, 2);
    a.setLoadedAudio (clicks (sr, 120)); b.setLoadedAudio (clicks (sr, 100));
    BeatSyncEngine::TrackBeatGrid ga, gb;
    ga.userBpm = 120; gb.userBpm = 100;
    WarpEngine warp;
    TransportSync clock;
    const int n = (int) (sr * 18);
    juce::AudioBuffer<float> outA (2, n), outB (2, n), bufA (2, block), bufB (2, block);
    outA.clear(); outB.clear();
    std::array<float, DeckPlayer::numStemLanes> gains {}; gains[0] = 1;
    std::vector<int> expected;
    bool sought = false;
    for (int at = 0; at < n; at += block)
    {
        const int count = juce::jmin (block, n - at);
        const double bpm = at < (int) (sr * 8) ? 120 : 124;
        const auto transport = clock.update (nullptr, bpm, true, count, sr);
        const bool keyLockNow = keyLock && (at < sr * 14 || at >= sr * 15);
        const auto pa = warp.makePlan (transport, ga, sr, sr * 40, 0, keyLockNow, true, false);
        const auto pb = warp.makePlan (transport, gb, sr, sr * 40, 0, keyLockNow, true, false);
        if (! sought && at >= (int) (sr * 12))
        {
            a.seekToSamples (pa.beatSync.lockedSourcePositionSamples + sr * 2);
            b.seekToSamples (pb.beatSync.lockedSourcePositionSamples + sr * 2.4);
            sought = true;
        }
        const double nextBeat = std::ceil (transport.ppqPosition - 1e-8);
        const int offset = (int) std::round ((nextBeat - transport.ppqPosition) * sr * 60 / bpm);
        if (offset >= 0 && offset < count && at > sr && at < n - sr / 2)
            expected.push_back (at + offset);
        bufA.clear(); bufB.clear();
        a.process (bufA, 0, count, true, 0, 1, 0, 0, 0, 0, 1, pa.timePitch, gains, {}, pa.beatSync);
        b.process (bufB, 0, count, true, 0, 1, 0, 0, 0, 0, 1, pb.timePitch, gains, {}, pb.beatSync);
        outA.copyFrom (0, at, bufA, 0, 0, count); outB.copyFrom (0, at, bufB, 0, 0, count);
    }
    double maximumMs = 0, absoluteMs = 0;
    for (int beat : expected)
    {
        auto peak = [&] (const auto& audio)
        {
            int index = beat; float magnitude = 0;
            for (int i = beat - (int) (sr * .12); i <= beat + (int) (sr * .12); ++i)
                if (std::abs (audio.getSample (0, i)) > magnitude)
                { magnitude = std::abs (audio.getSample (0, i)); index = i; }
            check (magnitude > .03f, "missing audible click");
            return index;
        };
        const int ia = peak (outA), ib = peak (outB);
        maximumMs = std::max (maximumMs, std::abs (ia - ib) * 1000.0 / sr);
        absoluteMs = std::max (absoluteMs, std::max (std::abs (ia - beat), std::abs (ib - beat)) * 1000.0 / sr);
    }
    std::cout << "AUDIO_PAIR keyLock=" << keyLock << " sr=" << sr << " block=" << block
              << " beats=" << expected.size() << " max_pair_ms=" << maximumMs
              << " max_clock_ms=" << absoluteMs << std::endl;
    check (maximumMs < (keyLock ? 10.0 : 2.0), "audible two-deck transient alignment");
    check (absoluteMs < (keyLock ? 10.0 : 2.0), "audible alignment to continuous clock");
}

static void matchAllContract()
{
    MainPluginProcessor processor;
    auto set = [&] (const char* id, float value)
    {
        auto* p = processor.parameters().getParameter (id);
        check (p != nullptr, "missing sync parameter");
        if (p) p->setValueNotifyingHost (p->convertTo0to1 (value));
    };
    processor.prepareToPlay (48000, 256);
    processor.deckAt (0).setLoadedAudio (clicks (48000, 120));
    processor.deckAt (1).setLoadedAudio (clicks (48000, 100));
    set ("deckABpm", 120); set ("deckBBpm", 100);
    set ("deckBSyncMode", 2); set ("deckBBeatOffset", .25f);
    processor.deckAt (0).seekToSamples (2.125 * 48000);
    processor.deckAt (1).seekToSamples (3.48 * 48000);
    check (processor.matchDecksToLeader (0), "Match All rejected loaded leader");
    check (std::abs (processor.deckAt (0).getPlayheadReferenceSamples() / 48000 - 2.125) < 1e-6,
           "Match All moved the leader");
    check (std::abs (processor.parameters().getRawParameterValue ("deckBBpm")->load() - 100) < .001f
        && std::abs (processor.parameters().getRawParameterValue ("deckBSyncMode")->load() - 2) < .001f
        && std::abs (processor.parameters().getRawParameterValue ("deckBBeatOffset")->load() - .25f) < .001f,
        "Match All overwrote source BPM, warp mode or grid edits");
    const double followerBeat = processor.deckAt (1).getPlayheadReferenceSamples() / 28800;
    check (std::abs (std::remainder (followerBeat - .25 - 4.25, 1.0)) < 1e-5,
           "Match All failed to align actual source beat phase");
    set ("deckAPlay", 1); set ("deckBPlay", 1);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
    juce::AudioBuffer<float> block (2, 256); block.clear(); juce::MidiBuffer midi;
    processor.processBlock (block, midi);
    check (processor.getDeckSyncPhase (0).active, "standalone sync indicator is still armed while playing");
    processor.releaseResources();
}

// "Line up" and the message under the crossfader must count the same bars. Two songs with
// pickup beats before bar 1, one with a half-time stretch (beats found only every second
// beat), in every sync mode, from many places: after Line up both must be on the same beat
// of the bar, judged by the songs' true bars and by what the board would say.
static void lineUpContract()
{
    MainPluginProcessor processor;
    processor.prepareToPlay (48000, 256);
    auto set = [&] (const char* id, float value)
    { if (auto* p = processor.parameters().getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (value)); };
    struct Song { double bpm, first; int pickup; };
    const Song songs[2] { { 120.0, 0.30, 2 }, { 100.0, 0.45, 3 } };
    for (int d = 0; d < 2; ++d)
    {
        auto audio = clicks (48000, songs[d].bpm);
        auto& a = audio->analysis;
        a.beatGridSamples.clear(); a.beatsPerBar = 4; a.beatSource = TrackAnalysis::Source::neural;
        const double beat = 60.0 / songs[d].bpm;
        for (int i = 0; songs[d].first + i * beat < 39.5; ++i)
            if (d == 0 || i < 24 || i > 40 || i % 2 == 1)
                a.beatGridSamples.push_back ((songs[d].first + i * beat) * 48000);
        a.downbeatSample = (songs[d].first + (songs[d].pickup + 4) * beat) * 48000;
        processor.deckAt (d).setLoadedAudio (audio);
    }
    set ("deckABpm", 120); set ("deckBBpm", 100);
    auto trueBeat = [&] (int d, double seconds) { return (seconds - songs[d].first) * songs[d].bpm / 60.0 - songs[d].pickup; };
    int checked = 0, wrong = 0, unclear = 0;
    for (int mode = 0; mode < 4; ++mode)
        for (const float shift : { 0.0f, 0.25f })      // B's grid shifted by hand: its beats are a quarter later
            for (const double from : { 0.9, 4.1, 7.37, 12.6, 18.05, 25.8 })
                for (const double lead : { 6.0, 6.5, 7.13, 8.74 })
                {
                    set ("deckASyncMode", (float) mode); set ("deckBSyncMode", (float) mode); set ("deckBBeatOffset", shift);
                    processor.deckAt (0).seekToSamples (lead * 48000); processor.deckAt (1).seekToSamples (from * 48000);
                    check (processor.matchDecksToLeader (0, 4, 1), "Line up refused");
                    const double a = processor.deckAt (0).getPlayheadReferenceSamples() / 48000, b = processor.deckAt (1).getPlayheadReferenceSamples() / 48000;
                    ++checked;
                    // Line up moves B by at most half a bar, unless that would go before the song's start.
                    const double beatOff = std::remainder (trueBeat (1, b) - shift - trueBeat (0, a), 4.0);
                    if (std::abs (beatOff) > 0.01 || (std::abs (b - from) > 2.05 * 0.6 && b - 4.0 * 0.6 >= 0.0))
                        if (wrong++ < 5) std::cout << "  wrong: mode " << mode << " shift " << shift << " from " << from << " lead " << lead
                                                   << ": B at " << b << " s, " << beatOff << " beats off, moved " << (b - from) << " s\n";
                    stemdeck::blocks::BeatSide sides[2];
                    for (int d = 0; d < 2; ++d)
                    {
                        auto bars = processor.getDeckBarGrid (d);
                        sides[d] = { d == 0 ? "A" : "B", true, 120.0, bars.meter, stemdeck::blocks::beatAt ({ bars.seconds, 0, bars.meter, bars.count }, d == 0 ? a : b) };
                    }
                    if (const auto match = stemdeck::blocks::describeBeatMatch (sides[0], sides[1]); match.text != "Beats and bars line up")
                    { if (unclear++ < 5) std::cout << "  mode " << mode << " shift " << shift << " from " << from << " lead " << lead << ": " << match.text << "\n"; }
                }
    std::cout << "LINE_UP places=" << checked << " on_the_wrong_beat=" << wrong << " message_not_cleared=" << unclear << std::endl;
    check (wrong == 0, "Line up did not land on the leader's beat of the bar");
    check (unclear == 0, "the message did not clear after Line up");
    // The lines drawn on the waveform open bars at the same places.
    set ("deckBBeatOffset", 0.0f);
    for (int mode = 0; mode < 4; ++mode)
    {
        set ("deckBSyncMode", (float) mode);
        int downbeats = 0;
        for (const auto& line : processor.getDeckBeatGridLines (1))
            if (line.downbeat)
            { ++downbeats; check (std::abs (std::remainder (trueBeat (1, line.sourceSeconds), 4.0)) < 0.01, "a bar line is drawn on the wrong beat"); }
        check (downbeats > 8, "bar lines are missing");
    }
    processor.releaseResources();
}

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    TransportSync clock;
    for (int i = 0; i < 600; ++i) clock.update (nullptr, 120, true, 48000, 48000);
    const auto changed = clock.update (nullptr, 122, true, 480, 48000);
    check (std::abs (changed.ppqPosition - 1200) < 1e-7, "BPM change re-timed history");
    const auto published = clock.getSnapshot();
    check (published.hostPlaying && std::abs (published.bpm - 122) < 1e-9 && std::abs (published.ppqPosition - changed.ppqPosition) < 1e-9,
           "UI must see effective standalone transport");
    const auto paused = clock.update (nullptr, 130, false, 48000, 48000);
    check (std::abs (clock.update (nullptr, 130, false, 48000, 48000).ppqPosition - paused.ppqPosition) < 1e-9,
           "stopped clock must not drift");
    struct Host : juce::AudioPlayHead
    {
        bool playing = true;
        juce::Optional<PositionInfo> getPosition() const override
        { PositionInfo p; p.setBpm (110); p.setPpqPosition (80); p.setIsPlaying (playing); return p; }
    } host;
    const auto hostClock = clock.update (&host, 130, true, 480, 48000);
    check (std::abs (hostClock.ppqPosition - 80) < 1e-9, "playing host must own beat position");
    host.playing = false;
    const auto handoff = clock.update (&host, 130, true, 480, 48000);
    check (std::abs (handoff.ppqPosition - (80 + 110.0 / 6000)) < 1e-9,
           "host-to-internal handoff must retain phase");
    BeatSyncEngine::TrackBeatGrid grid; grid.userBpm = 100;
    WarpEngine warp;
    const auto independent = warp.makePlan ({ 130, true, 12 }, grid, 48000, 480000, 0, true, false, false);
    check (std::abs (independent.timePitch.tempoRatio - 1) < 1e-9 && ! independent.beatSync.hasLockedSourcePosition,
           "sync off must restore independent speed");
    for (bool keyLock : { false, true })
        for (int block : { 64, 128, 512 })
            for (double sr : { 44100.0, 48000.0 }) renderPair (keyLock, block, sr);
    matchAllContract();
    lineUpContract();
    return failures == 0 ? 0 : 1;
}
