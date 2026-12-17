// Session clip grid contract (SessionClipLauncher + MainPluginProcessor_Session).
//
// Part A — launcher timing, pure: quantized targets, fire offset, seek pre-roll,
//          quantized stop, one-shot auto-stop, release.
// Part B — real processor, real deck: a launched clip plays inside its section,
//          loops in place, switches on the bar, stops, and stays phase-locked to
//          the project grid.
// Part C — capture/replay: a performance made of clip launches replays
//          sample-identically (the same standard as StemDeckReplayHash).
// Part D — Session -> Arrangement: a captured take of clip launches comes back
//          as one arranger region per launch, named after the clip, cut on the
//          bar, silent where the channel was stopped, and a plain song region
//          once the channel's own Play button takes over.
//
// Material: a generated 126 BPM click/tone track. This proves the mechanism and
// its determinism. It says nothing about how launches sound on real music.
#include "TestPlatform.h"
#include "MainPluginProcessor.h"
#include "LoopExtension.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <iostream>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

using namespace stemdeck;

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void info (const juce::String& what) { std::cout << "  ..   " << what << std::endl; }

struct Hasher
{
    std::uint64_t h = 1469598103934665603ULL;
    void add (const juce::AudioBuffer<float>& b, int n)
    {
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
            for (int i = 0; i < n; ++i)
            {
                std::uint32_t bits; const float v = b.getSample (ch, i);
                std::memcpy (&bits, &v, sizeof (bits));
                for (int k = 0; k < 4; ++k) { h ^= (bits >> (k * 8)) & 0xFF; h *= 1099511628211ULL; }
            }
    }
};

juce::File makeTrack (double seconds, int sr)
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile ("stemdeck-session-clips-src.wav");
    if (f.existsAsFile() && f.getSize() > 1000) return f;
    const int n = (int) (seconds * sr);
    juce::AudioBuffer<float> buf (2, n);
    const double beat = 60.0 / 126.0 * sr;
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        const double ph = std::fmod ((double) i, beat) / beat;
        const float v = (float) (0.5 * std::exp (-ph * 14.0) * std::sin (t * 58.0 * juce::MathConstants<double>::twoPi)
                               + 0.22 * std::sin (t * 196.0 * juce::MathConstants<double>::twoPi));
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

void settle (MainPluginProcessor& p, const juce::File& track)
{
    // A real import: neural pass on. It used to hot-swap the grid whenever it
    // landed, so this test passed or failed on timing. Now a finished pass waits
    // while a take runs or the deck plays (StemDeckAnalysisHold). Here we wait for
    // it to finish and be applied, so the live and replay passes both start on the
    // neural version. The automatic stem split is cancelled: stems landing mid-pass
    // would change the audio for reasons unrelated to clips.
    p.loadDeckFileAsync (0, track);
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 30000.0;
    while (p.deckAt (0).getRefinedAnalysis() == nullptr
           && juce::Time::getMillisecondCounterHiRes() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
    p.cancelDeckAiStems (0);
    while ((p.isDeckAnalysisRefining (0) || p.hasWaitingDeckAnalysis (0))
           && juce::Time::getMillisecondCounterHiRes() < deadline)
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        p.serviceDeferredActions();
    }
    check (! p.isDeckAnalysisRefining (0) && ! p.hasWaitingDeckAnalysis (0),
           "neural pass finished and applied before the take");
    bool stems = false;
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        stems = stems || p.deckAt (0).getStemAudio (lane) != nullptr;
    check (! stems, "no stem lanes published (split cancelled)");
    for (int i = 0; i < 60; ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
}

void defineClips (MainPluginProcessor& p, const juce::File& track)
{
    MainPluginProcessor::SessionClip a; a.name = "A"; a.path = track.getFullPathName();
    a.startBeat = 8.0; a.lengthBeats = 4.0; a.loop = true;
    MainPluginProcessor::SessionClip b = a; b.name = "B"; b.startBeat = 24.0;
    MainPluginProcessor::SessionClip c = a; c.name = "C one-shot"; c.startBeat = 0.0; c.loop = false; c.lengthBeats = 2.0;
    check (p.setSessionClip (0, 0, a), "cell (ch0, scene0) stored");
    check (p.setSessionClip (0, 1, b), "cell (ch0, scene1) stored");
    check (p.setSessionClip (0, 2, c), "cell (ch0, scene2) stored");
}

// ── Part A ───────────────────────────────────────────────────────────────────
void partA()
{
    std::cout << "A. launcher timing" << std::endl;
    check (SessionClipLauncher::quantizedTarget (0.0, 4) == 0.0, "launch at beat 0 targets beat 0 (immediate from stop)");
    check (SessionClipLauncher::quantizedTarget (0.01, 4) == 4.0, "launch just after a bar waits for the next bar");
    check (SessionClipLauncher::quantizedTarget (5.5, 1) == 6.0, "beat quantum");
    check (SessionClipLauncher::quantizedTarget (5.5, 0) == 5.5, "quantum 0 is immediate");

    SessionClipLauncher L;
    const double rate = 48000.0, bpm = 120.0; const int n = 512;
    const double beatsPerBlock = n * bpm / (60.0 * rate);
    SessionClipLauncher::Launch l;
    l.slot = 2; l.scene = 3; l.startSamples = 100000.0; l.endSamples = 200000.0;
    l.sourceBpm = 120.0; l.sourceRate = 48000.0; l.lengthBeats = 4.0; l.loop = true; l.synced = true; l.quantumBeats = 4;

    double ppq = 1.3;
    std::array<SessionClipLauncher::Fire, 32> fires {};
    // A launch from an IDLE clock fires at once, wherever the clock froze.
    {
        SessionClipLauncher idle;
        idle.queueLaunch (l);
        const int k = idle.beginBlock (n, rate, bpm, 8.013, true, fires.data(), (int) fires.size());
        check (k == 1 && fires[0].kind == SessionClipLauncher::Fire::Kind::launch && fires[0].offset == 0,
               "launch from an idle clock fires immediately, not on the next bar");
        // Frozen 0.013 beats past bar 8: placed ON bar 8, entering the clip 0.013
        // beats in (source runs at the same 120 BPM / 48 kHz here: 1 beat = 24000).
        check (std::abs (fires[0].seekSamples - (l.startSamples + 0.013 * 24000.0)) < 1.0,
               "idle launch just past a bar lands on the bar (seek advanced "
               + juce::String (fires[0].seekSamples - l.startSamples, 1) + " samples)");
        check (std::abs (fires[0].loopPeriodSeconds - 2.0) < 1.0e-9, "loop period = 4 beats at 120 BPM = 2 s");
        SessionClipLauncher mid;
        mid.queueLaunch (l);
        mid.beginBlock (n, rate, bpm, 9.5, true, fires.data(), (int) fires.size());
        check (std::abs (fires[0].seekSamples - l.startSamples) < 1.0,
               "frozen mid-bar: starts at the clip start, at once");
    }
    // The clock is running from here: launches quantize.
    L.beginBlock (n, rate, bpm, ppq - beatsPerBlock, true, fires.data(), (int) fires.size());
    check (L.queueLaunch (l), "launch queued");
    check (L.hasActivity(), "a queued launch keeps the clock running");
    check (L.uiQueuedScene (2) == 3, "UI sees the queued cell");

    int firedAtBlock = -1; SessionClipLauncher::Fire fire;
    for (int b = 0; b < 200 && firedAtBlock < 0; ++b, ppq += beatsPerBlock)
    {
        const int k = L.beginBlock (n, rate, bpm, ppq, true, fires.data(), (int) fires.size());
        if (k > 0) { firedAtBlock = b; fire = fires[0]; }
        else check (b == 0 || ! L.isPlaying (2), "nothing plays before the target bar") ;
        if (firedAtBlock >= 0)
        {
            const double expectedOffset = (4.0 - ppq) / (bpm / (60.0 * rate));
            check (ppq <= 4.0 && ppq + beatsPerBlock > 4.0, "fires in the block containing beat 4");
            check (std::abs (fire.offset - expectedOffset) <= 0.5, "fire offset is the target's sample within the block ("
                   + juce::String (fire.offset) + ")");
            check (std::abs (fire.seekSamples - (l.startSamples - fire.offset)) < 1.0e-6,
                   "seek is pre-rolled so the clip's first sample lands on the beat");
            check (fire.loopIn == l.startSamples && fire.loopOut == l.endSamples && fire.loop, "loop region = the clip");
            check (L.owns (2) && L.isPlaying (2) && L.uiPlayingScene (2) == 3, "channel is in Session and playing");
        }
    }
    check (firedAtBlock >= 0, "launch fired");

    // Quantized stop.
    check (L.queueStop (2, 4), "stop queued");
    bool stopped = false;
    for (int b = 0; b < 200 && ! stopped; ++b, ppq += beatsPerBlock)
    {
        const double startPpq = ppq;
        const int k = L.beginBlock (n, rate, bpm, ppq, true, fires.data(), (int) fires.size());
        if (k > 0 && fires[0].kind == SessionClipLauncher::Fire::Kind::stop)
        {
            stopped = true;
            check (std::fmod (std::ceil (startPpq), 4.0) == 0.0 || std::floor (startPpq / 4.0) != std::floor ((startPpq + beatsPerBlock) / 4.0),
                   "stop lands on a bar boundary");
        }
    }
    check (stopped && ! L.isPlaying (2) && L.owns (2), "stopped, channel still owned by Session (silent)");
    L.releaseFromAudioThread (2);
    check (! L.owns (2), "release hands the channel back to its own transport");

    // One-shot auto-stop after lengthBeats.
    l.loop = false; l.lengthBeats = 2.0; l.quantumBeats = 0;
    L.queueLaunch (l);
    double firedBeat = -1.0; bool autoStopped = false;
    for (int b = 0; b < 400 && ! autoStopped; ++b, ppq += beatsPerBlock)
    {
        const int k = L.beginBlock (n, rate, bpm, ppq, true, fires.data(), (int) fires.size());
        for (int i = 0; i < k; ++i)
        {
            if (fires[(size_t) i].kind == SessionClipLauncher::Fire::Kind::launch) firedBeat = ppq;
            else { autoStopped = true; check (firedBeat >= 0.0 && ppq - firedBeat <= 2.0 + 1.0e-6
                                              && ppq + beatsPerBlock - firedBeat >= 2.0, "one-shot stops itself after its length"); }
        }
    }
    check (autoStopped, "one-shot clip auto-stopped");

    // Transport stopped: nothing fires, ever.
    SessionClipLauncher M; l.quantumBeats = 4; M.queueLaunch (l);
    int count = 0;
    for (int b = 0; b < 50; ++b) count += M.beginBlock (n, rate, bpm, 10.0, false, fires.data(), (int) fires.size());
    check (count == 0, "nothing fires while the transport is stopped");
}

// ── Part B ───────────────────────────────────────────────────────────────────
void partB (const juce::File& track)
{
    std::cout << "B. real processor" << std::endl;
    constexpr int kBlock = 512; constexpr double kRate = 48000.0;
    MainPluginProcessor proc;
    proc.prepareToPlay (kRate, kBlock);
    settle (proc, track);
    check (proc.deckAt (0).getLoadedAudio() != nullptr, "track loaded");
    check (proc.parameters().getRawParameterValue ("beatSync")->load() > 0.5f, "Project Grid is on by default");
    check (proc.parameters().getRawParameterValue ("deckAKeyLock")->load() > 0.5f, "Key Lock is on by default");
    defineClips (proc, track);
    check (proc.getSessionQuantumBeats() == 4, "default launch quantum is one bar");

    juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
    auto run = [&] (int blocks) { for (int i = 0; i < blocks; ++i) { buf.clear(); proc.processBlock (buf, midi); } };

    check (proc.launchSessionClip (0, 0), "launch scene-0 clip on a stopped project");
    run (4);
    const auto st = proc.getSessionChannelState (0);
    check (st.playingScene == 0 && st.inSession, "clip is playing and the channel is in Session");
    const double in = proc.deckAt (0).getLoopInSamples(), out = proc.deckAt (0).getLoopOutSamples();
    check (proc.deckAt (0).isLoopActive() && out > in, "deck loop region set to the clip");
    info ("clip A section " + juce::String (in, 0) + " .. " + juce::String (out, 0) + " source samples");

    // 4 beats at 126 BPM ~ 1.9 s ~ 180 blocks; run long enough to loop twice.
    bool inside = true; double minPos = 1e18, maxPos = -1;
    for (int i = 0; i < 420; ++i)
    {
        run (1);
        const double pos = proc.deckAt (0).getPlayheadReferenceSamples();
        minPos = std::min (minPos, pos); maxPos = std::max (maxPos, pos);
        inside = inside && pos >= in - 2048.0 && pos <= out + 2048.0;
    }
    check (inside, "playhead stays inside the clip while it loops (" + juce::String (minPos, 0) + " .. " + juce::String (maxPos, 0) + ")");
    check (maxPos - minPos > (out - in) * 0.8, "the whole clip section is heard, not a stuck playhead");
    const auto phase = proc.getDeckSyncPhase (0);
    check (phase.active, "deck is on the project grid while the clip plays");
    info ("grid phase offset " + juce::String (phase.offset, 3) + (phase.locked ? " (locked)" : " (NOT locked)"));
    check (phase.locked, "launched clip is phase-locked to the grid");

    // Switch to scene 1 on the next bar.
    check (proc.launchSessionClip (0, 1), "launch scene-1 clip while scene 0 plays");
    run (1);
    check (proc.getSessionChannelState (0).queuedScene == 1, "scene 1 shows as queued until the bar");
    bool switched = false;
    for (int i = 0; i < 200 && ! switched; ++i) { run (1); switched = proc.getSessionChannelState (0).playingScene == 1; }
    check (switched, "switched to scene 1 on the bar");
    const double in2 = proc.deckAt (0).getLoopInSamples();
    check (in2 > out, "scene-1 clip is a later section of the track");
    run (20);
    const double pos2 = proc.deckAt (0).getPlayheadReferenceSamples();
    check (pos2 >= in2 - 2048.0 && pos2 <= proc.deckAt (0).getLoopOutSamples() + 2048.0, "playhead moved into the new clip");

    // Quantized stop silences the channel.
    proc.stopSessionChannel (0);
    bool stopped = false;
    for (int i = 0; i < 200 && ! stopped; ++i) { run (1); stopped = proc.getSessionChannelState (0).playingScene < 0; }
    check (stopped, "quantized stop");
    run (8);
    buf.clear(); proc.processBlock (buf, midi);
    check (buf.getMagnitude (0, kBlock) < 1.0e-4f, "a stopped Session channel is silent");

    // Scene row launch.
    proc.launchSessionScene (1);
    bool sceneOn = false;
    for (int i = 0; i < 200 && ! sceneOn; ++i) { run (1); sceneOn = proc.getSessionChannelState (0).playingScene == 1; }
    check (sceneOn, "launching scene row 1 starts its cells");

    // The channel's own Play button hands the transport back.
    if (auto* p = proc.parameters().getParameter ("deckAPlay")) p->setValueNotifyingHost (1.0f);
    run (2);
    check (! proc.getSessionChannelState (0).inSession, "channel Play button leaves Session mode");

    // A clip made for a channel that no longer occupies the slot is ignored.
    MainPluginProcessor::SessionClip none = proc.getSessionClip (5, 0);
    check (! none.isValid(), "empty cell reads as empty");
}

// ── Part C ───────────────────────────────────────────────────────────────────
void partC (const juce::File& track)
{
    std::cout << "C. capture -> replay" << std::endl;
    constexpr int kBlock = 512; constexpr double kRate = 48000.0; constexpr int kBlocks = 700;
    struct Action { int atBlock; int kind; int scene; };   // kind 0 launch, 1 stop, 2 scene
    const Action script[] = { { 10, 0, 0 }, { 150, 0, 1 }, { 260, 2, 0 }, { 400, 0, 2 }, { 520, 1, 0 }, { 600, 0, 1 } };

    std::vector<events::Event> stream; Hasher live, replay;
    {
        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        settle (proc, track);
        defineClips (proc, track);
        proc.dispatcher().beginCapture();
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        for (int b = 0; b < kBlocks; ++b)
        {
            proc.dispatcher().setClockSamples ((std::int64_t) b * kBlock);
            for (const auto& a : script)
                if (a.atBlock == b)
                {
                    if (a.kind == 0) proc.launchSessionClip (0, a.scene);
                    else if (a.kind == 1) proc.stopSessionChannel (0);
                    else proc.launchSessionScene (a.scene);
                }
            buf.clear(); proc.processBlock (buf, midi); live.add (buf, kBlock);
        }
        proc.dispatcher().endCapture();
        stream = proc.dispatcher().takeRecorded();
    }
    int clipEvents = 0;
    for (const auto& e : stream)
        if (e.type == events::EventType::param
            && (e.param.id == events::ParamId::sessionClipLaunch || e.param.id == events::ParamId::sessionClipStop))
            ++clipEvents;
    check (clipEvents >= 6, "clip launches/stops captured as intent (" + juce::String (clipEvents) + " events)");
    check (live.h != Hasher{}.h, "live pass produced audio");

    {
        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        settle (proc, track);
        defineClips (proc, track);
        auto sorted = stream; std::stable_sort (sorted.begin(), sorted.end());
        size_t next = 0;
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        for (int b = 0; b < kBlocks; ++b)
        {
            const std::int64_t end = (std::int64_t) (b + 1) * kBlock;
            while (next < sorted.size() && sorted[next].atSample < end) proc.applyEvent (sorted[next++]);
            buf.clear(); proc.processBlock (buf, midi); replay.add (buf, kBlock);
        }
        check (next == sorted.size(), "every captured event applied");
    }
    check (live.h == replay.h, live.h == replay.h ? "SESSION CLIP REPLAY IS SAMPLE-IDENTICAL"
                                                  : "session clip replay DIVERGED from the live pass");

    // An edited cell must refuse the old launch rather than play other music.
    {
        MainPluginProcessor proc;
        proc.prepareToPlay (kRate, kBlock);
        settle (proc, track);
        defineClips (proc, track);
        auto edited = proc.getSessionClip (0, 0); edited.startBeat = 40.0;
        proc.setSessionClip (0, 0, edited);
        for (const auto& e : stream)
            if (e.type == events::EventType::param && e.param.id == events::ParamId::sessionClipLaunch && e.param.index == 0)
            { proc.applyEvent (e); break; }
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        for (int i = 0; i < 4; ++i) { buf.clear(); proc.processBlock (buf, midi); }
        check (proc.getSessionChannelState (0).playingScene < 0, "replay refuses a launch whose cell was edited");
    }
}
// ── Part D ───────────────────────────────────────────────────────────────────
void partD (const juce::File& track)
{
    std::cout << "D. session -> arrangement" << std::endl;
    constexpr int kBlock = 512; constexpr double kRate = 48000.0; constexpr int kBlocks = 900;
    MainPluginProcessor proc;
    proc.prepareToPlay (kRate, kBlock);
    // The loop below renders far faster than realtime, exactly like a DAW's
    // offline bounce: say so, or the capture taps drop blocks when they outrun
    // the disk and the print gets silent holes (it did, nondeterministically).
    proc.setNonRealtime (true);
    settle (proc, track);
    defineClips (proc, track);

    const auto takeDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getNonexistentChildFile ("stemdeck-session-take", "", false);
    takeDir.createDirectory();
    check (proc.beginMasterRecording (takeDir.getChildFile ("take.wav")), "capture started");

    // Launch A, switch to B on the bar, stop on the bar, relaunch A from the idle
    // clock, then the channel's own
    // Play button takes over. Deferred actions are serviced only every 64 blocks
    // (and finally at stop), so Session events reach the log late and out of
    // order with the audio-thread play edges — the builder must still cut right.
    juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
    for (int b = 0; b < kBlocks; ++b)
    {
        if (b == 10)  proc.launchSessionClip (0, 0);
        if (b == 200) proc.launchSessionClip (0, 1);
        if (b == 420) proc.stopSessionChannel (0);
        if (b == 680) proc.launchSessionClip (0, 0);
        if (b == 800)
            if (auto* p = proc.parameters().getParameter ("deckAPlay")) p->setValueNotifyingHost (1.0f);
        buf.clear(); proc.processBlock (buf, midi);
        if (b % 64 == 63) proc.serviceDeferredActions();
        if (b == 740)
        {
            // The relaunch came from an idle clock frozen just past bar 12: it
            // must have entered on the bar, i.e. be phase-locked to the grid.
            const auto ph = proc.getDeckSyncPhase (0);
            info ("relaunch grid phase offset " + juce::String (ph.offset, 3) + (ph.locked ? " (locked)" : " (NOT locked)"));
            check (ph.active && ph.locked && std::abs (ph.offset) < 0.05, "idle-clock relaunch is on the project grid");
        }
    }
    proc.stopMasterRecording();
    const auto arrangementFile = proc.getLastArrangementFile();
    const auto json = juce::JSON::parse (arrangementFile);
    check (json.getProperty ("schema", {}).toString().startsWith ("SattariStemDeck.arrangement."), "arrangement written");

    juce::var lane;
    if (const auto* lanes = json.getProperty ("lanes", {}).getArray())
        for (const auto& l : *lanes)
            if ((int) l.getProperty ("slotIndex", -1) == 0) lane = l;
    if (std::getenv ("SESSION_TAKE_DEBUG") != nullptr)
    {
        const auto log = juce::JSON::parse (juce::File (json.getProperty ("eventLog", {}).toString()));
        if (const auto* evs = log.getProperty ("events", {}).getArray())
            for (const auto& e : *evs)
            {
                const auto t = e.getProperty ("type", {}).toString();
                if (t.startsWith ("clip_") || t.startsWith ("play_"))
                    info ("event " + t + " " + e.getProperty ("deck", {}).toString() + " @" + juce::String ((double) e.getProperty ("timeSeconds", 0.0), 3));
            }
    }
    const auto* clips = lane.getProperty ("clips", {}).getArray();
    check (clips != nullptr, "channel A lane present");
    if (clips == nullptr) { takeDir.deleteRecursively(); return; }

    struct R { juce::String type, label; int scene; double start, end, period; };
    std::vector<R> regions;
    for (const auto& c : *clips)
    {
        regions.push_back ({ c.getProperty ("type", {}).toString(), c.getProperty ("label", {}).toString(),
                             (int) c.getProperty ("sessionScene", -1),
                             (double) c.getProperty ("startSeconds", 0.0), (double) c.getProperty ("endSeconds", 0.0),
                             (double) c.getProperty ("loopPeriodSeconds", 0.0) });
        info (regions.back().type + " '" + regions.back().label + "' scene " + juce::String (regions.back().scene)
              + "  " + juce::String (regions.back().start, 3) + " .. " + juce::String (regions.back().end, 3) + " s");
    }
    check (regions.size() == 4, "four regions: A, B, A, then the Play-button song region (" + juce::String ((int) regions.size()) + ")");
    if (regions.size() != 4) { takeDir.deleteRecursively(); return; }

    const double sec = kBlock / kRate;
    check (regions[0].type == "session_clip" && regions[0].label == "A" && regions[0].scene == 0, "region 1 is clip A, named after it");
    check (regions[1].type == "session_clip" && regions[1].label == "B" && regions[1].scene == 1, "region 2 is clip B");
    check (regions[2].type == "session_clip" && regions[2].label == "A", "region 3 is the relaunched clip A");
    check (regions[3].type == "song_clip" && regions[3].scene < 0 && regions[3].label.isEmpty(),
           "region 4 is a plain song region once Play takes over");
    check (std::abs (regions[0].start - 10 * sec) <= sec, "A starts at the launch (immediate from a stopped project)");
    check (std::abs (regions[0].end - regions[1].start) < 1.0e-9, "A -> B is a cut, not a gap");
    check (regions[2].start - regions[1].end > 1.0, "the stopped stretch between B and the relaunch is not a region");
    check (std::abs (regions[2].end - regions[3].start) < 1.0e-9 && std::abs (regions[3].start - 800 * sec) <= sec,
           "Play-button takeover cuts at its block");
    check (std::abs (regions[3].end - kBlocks * sec) <= 2 * sec, "the last region runs to the end of the take");

    const double bpm0 = proc.parameters().getRawParameterValue ("masterBpm")->load();
    check (std::abs (regions[0].period - 4.0 * 60.0 / bpm0) < 1.0e-6 && std::abs (regions[1].period - regions[0].period) < 1.0e-9,
           "looping session regions carry their cycle (4 beats = " + juce::String (regions[0].period, 4) + " s)");
    check (regions[3].period == 0.0, "the song region has no loop cycle");

    // Session boundaries are on the project bar (4 beats), to within a block.
    const double bpm = proc.parameters().getRawParameterValue ("masterBpm")->load();
    const double barSec = 4.0 * 60.0 / bpm;
    auto onBar = [&] (double fromA)
    {
        const double bars = (fromA - regions[0].start) / barSec;
        return std::abs (bars - std::round (bars)) * barSec <= sec;
    };
    check (onBar (regions[1].start), "switch to B lands on a bar");
    check (onBar (regions[1].end),   "quantized stop lands on a bar");
    check (std::abs (regions[2].start - 680 * sec) <= sec,
           "relaunch after the channel stopped starts at once (the clock was idle), not a bar later");

    // The regions describe the print: audible inside, silent in the stopped gap.
    const juce::File print (lane.getProperty ("renderedAudio", {}).toString());
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    if (std::unique_ptr<juce::AudioFormatReader> reader { fm.createReaderFor (print) })
    {
        auto rms = [&] (double a, double b)
        {
            const auto s0 = (juce::int64) (a * reader->sampleRate), n = (juce::int64) ((b - a) * reader->sampleRate);
            juce::AudioBuffer<float> chunk (2, (int) n);
            reader->read (&chunk, 0, (int) n, s0, true, true);
            return chunk.getRMSLevel (0, 0, (int) n);
        };
        const float inB   = rms (regions[1].start + 0.1, regions[1].end - 0.1);
        const float gap   = rms (regions[1].end + 0.1, regions[2].start - 0.1);
        const float inA2  = rms (regions[2].start + 0.1, regions[2].end - 0.1);
        info ("print RMS: B " + juce::String (inB, 4) + ", stopped gap " + juce::String (gap, 6) + ", A again " + juce::String (inA2, 4));
        check (inB > 0.01f && inA2 > 0.01f, "the print is audible inside the session regions");
        check (gap < 1.0e-4f, "the print is silent where no region was cut");

        // Loop extension on the real print: region A (two cycles) dragged out by
        // three more cycles. The written file is the region, then the last cycle
        // repeated — compared sample for sample against the print.
        const auto ext = takeDir.getChildFile ("ext.wav");
        const double P = regions[0].period;
        check (stemdeck::loopext::canExtend (regions[0].start, regions[0].end, P), "region A holds a whole cycle");
        check (stemdeck::loopext::write (fm, print, regions[0].start, regions[0].end, P,
                                         (regions[0].end - regions[0].start) + 3.0 * P, ext), "extension written");
        if (std::unique_ptr<juce::AudioFormatReader> er { fm.createReaderFor (ext) })
        {
            const double sr = reader->sampleRate;
            const auto regionN = (juce::int64) std::llround ((regions[0].end - regions[0].start) * sr);
            const auto s0 = (juce::int64) std::llround (regions[0].start * sr);
            const auto e = s0 + regionN;
            const auto Pn = (juce::int64) std::llround (P * sr);
            check (std::abs ((double) er->lengthInSamples - (double) (regionN + 3 * Pn)) <= 1.0, "extended length = region + 3 cycles");
            juce::AudioBuffer<float> got (2, (int) er->lengthInSamples), src (2, (int) (e - s0));
            er->read (&got, 0, got.getNumSamples(), 0, true, true);
            reader->read (&src, 0, src.getNumSamples(), s0, true, true);
            float worstRegion = 0.0f, worstRepeat = 0.0f;
            for (int i = 0; i < got.getNumSamples(); ++i)
            {
                // The writer never reads the region's last sample (it can carry the
                // switch to the next clip): that position wraps one more cycle back.
                const auto k = (i - regionN) % Pn;
                const auto j = i < regionN ? i : (int) (k == Pn - 1 ? regionN - 1 - Pn : regionN - Pn + k);
                const float d = std::abs (got.getSample (0, i) - src.getSample (0, j));
                (i < regionN ? worstRegion : worstRepeat) = std::max (i < regionN ? worstRegion : worstRepeat, d);
            }
            info ("extension max error: region " + juce::String (worstRegion, 7) + ", repeats " + juce::String (worstRepeat, 7));
            check (worstRegion < 1.0e-4f && worstRepeat < 1.0e-4f, "extension = the region, then its last cycle repeated (24-bit exact)");
            // Seam: the repeat continues the performed loop the way the deck did.
            // The print's own cycle-to-cycle step is the reference for "seamless".
            float seam = 0.0f, natural = 0.0f;
            for (int i = 1; i < 64; ++i)
            {
                seam    = std::max (seam,    std::abs (got.getSample (0, (int) regionN + i) - got.getSample (0, (int) regionN + i - 1)));
                natural = std::max (natural, std::abs (src.getSample (0, (int) (regionN - Pn) + i) - src.getSample (0, (int) (regionN - Pn) + i - 1)));
            }
            check (seam <= natural * 1.5f + 1.0e-4f, "no click at the first repeat (step " + juce::String (seam, 5)
                   + " vs the loop's own " + juce::String (natural, 5) + ")");
        }
        else
            check (false, "extension readable");
    }
    else
        check (false, "channel print readable (" + print.getFullPathName() + ")");
    takeDir.deleteRecursively();
}
// ── Part E ───────────────────────────────────────────────────────────────────
// A cycle that is not a whole number of samples (4 beats at 126 BPM at 44.1 kHz
// is 84000.0 exactly, so use a deliberately awkward period). Repeats must keep
// the phase of the original signal, not drift half a sample per cycle.
void partE()
{
    std::cout << "E. loop extension, fractional cycle" << std::endl;
    const double sr = 44100.0, Pn = 4410.37;   // samples per cycle
    const int region = (int) std::floor (3.0 * Pn);
    juce::AudioBuffer<float> b (1, region);
    auto signal = [&] (double n) { return (float) (0.5 * std::sin (juce::MathConstants<double>::twoPi * n / Pn)
                                                  + 0.25 * std::sin (juce::MathConstants<double>::twoPi * 3.0 * n / Pn)); };
    for (int i = 0; i < region; ++i) b.setSample (0, i, signal (i));
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-loopext", "", false);
    dir.createDirectory();
    const auto src = dir.getChildFile ("src.wav"), dst = dir.getChildFile ("dst.wav");
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os = src.createOutputStream();
        auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions {}.withSampleRate (sr).withNumChannels (1).withBitsPerSample (32));
        w->writeFromAudioSampleBuffer (b, 0, region);
    }
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    const double regionSec = region / sr, periodSec = Pn / sr;
    check (! stemdeck::loopext::canExtend (0.0, 0.5 * periodSec, periodSec), "less than one cycle cannot be extended");
    check (stemdeck::loopext::write (fm, src, 0.0, regionSec, periodSec, regionSec + 40.0 * periodSec, dst), "40 cycles written");
    std::unique_ptr<juce::AudioFormatReader> r { fm.createReaderFor (dst) };
    check (r != nullptr, "readable");
    if (r == nullptr) { dir.deleteRecursively(); return; }
    juce::AudioBuffer<float> got (1, (int) r->lengthInSamples);
    r->read (&got, 0, got.getNumSamples(), 0, true, true);
    float worstEarly = 0.0f, worstLate = 0.0f;
    for (int i = region; i < got.getNumSamples(); ++i)
    {
        const float d = std::abs (got.getSample (0, i) - signal (i));
        (i < region + (int) (5 * Pn) ? worstEarly : worstLate) = std::max (i < region + (int) (5 * Pn) ? worstEarly : worstLate, d);
    }
    info ("deviation from the continued signal: first cycles " + juce::String (worstEarly, 5) + ", after 35+ cycles " + juce::String (worstLate, 5));
    // Linear interpolation of this content is good to ~1e-3; a drift of half a
    // sample per cycle would reach ~20 samples of phase error by cycle 40 (~0.1+).
    check (worstEarly < 2.0e-3f && worstLate < 2.0e-3f, "repeats stay in phase over 40 cycles (no per-cycle drift)");
    dir.deleteRecursively();
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    std::cout << "Session clip grid contract" << std::endl;
    testplatform::setEnvironment ("SATTARI_STEMDECK_BEAT_MODEL", juce::File::getSpecialLocation (juce::File::tempDirectory)
                                      .getChildFile ("__stemdeck_session_clips_dsp_only__.onnx").getFullPathName());
    const auto track = makeTrack (30.0, 44100);
    partA();
    partB (track);
    partC (track);
    partD (track);
    partE();
    std::cout << (failures == 0 ? "SESSIONCLIPS_OK" : "SESSIONCLIPS_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
