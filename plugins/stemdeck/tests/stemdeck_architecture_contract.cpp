#include "ArrangementBuilder.h"
#include "HostGraph.h"
#include "PerformanceRecorder.h"
#include "PluginSandboxClient.h"
#include "StemProvider.h"
#include "WarpEngine.h"
#include "TempoPanel.h"
#include "TestPlatform.h"

#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <thread>
#include <string>

struct StemDeckPluginSandboxTestAccess
{
    static juce::CriticalSection& bridgeLock (PluginSandboxClient& client)
    { return client.audioBridgeLock; }
    static void attach (PluginSandboxClient& client, stemdeck::sandbox::SharedAudio& audio)
    {
        client.shared = &audio;
        client.ready.store (true, std::memory_order_release);
    }
    static void simulateHelperCrash (PluginSandboxClient& client)
    {
        client.intentionalStop.store (false, std::memory_order_release);
        client.ready.store (true, std::memory_order_release);
        client.lastDescription = {};
        client.handleConnectionLost();
    }
};

namespace
{
[[noreturn]] void fail (const std::string& message)
{
    std::cerr << "FAIL: " << message << '\n';
    std::exit (1);
}

void expectContains (const juce::String& text, const juce::String& needle, const std::string& context)
{
    if (! text.contains (needle))
        fail (context + " missing: " + needle.toStdString());
}

juce::File makeTempDir()
{
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                   .getNonexistentChildFile ("stemdeck-architecture-contract", {}, false);
    if (! dir.createDirectory())
        fail ("could not create temp directory: " + dir.getFullPathName().toStdString());
    return dir;
}

// Strict sync follows a song's slow drift when the neural beats are trusted. A
// performance that drifts from 120 to 122 BPM over three minutes ends ~1.5 s
// away from a straight 121 BPM line; Strict used to play the straight line, so
// the beats slid off the project grid. It must now land each beat within 5 ms,
// and stay a straight line for DSP beats (whose lists had whole sections at the
// wrong tempo on real songs) and for a tempo the user typed in.
void expectStrictSyncFollowsDrift()
{
    constexpr double sr = 44100.0, seconds = 180.0;
    TrackAnalysis a;
    a.sampleRate = sr; a.durationSeconds = seconds;
    // Tempo rises linearly from 120 to 122 BPM: beat k at t(k).
    double t = 0.5;
    while (t < seconds - 0.5)
    {
        a.beatGridSamples.push_back (t * sr);
        const double bpm = 120.0 + 2.0 * t / seconds;
        t += 60.0 / bpm;
    }
    a.detectedBpm = (float) (60.0 * (double) (a.beatGridSamples.size() - 1)
                             / ((a.beatGridSamples.back() - a.beatGridSamples.front()) / sr));
    a.downbeatSample = a.beatGridSamples[4];
    const double length = sr * seconds;

    auto worstMs = [&] (TrackAnalysis an, float userBpm)
    {
        const auto grid = BeatSyncEngine::makeGrid (an, userBpm, 0.0f, 0.0f,
            BeatSyncEngine::TempoInterpretation::normal, BeatSyncEngine::SyncMode::strict);
        const double beatLength = sr * 60.0 / grid.effectiveSourceBpm();
        const double downbeatProjectBeat = an.downbeatSample / beatLength;
        double worst = 0.0;
        for (int k = 0; k + 4 < (int) an.beatGridSamples.size(); k += 7)
        {
            TransportSync::Snapshot transport;
            transport.bpm = 128.0; transport.hostPlaying = true;
            transport.ppqPosition = downbeatProjectBeat + k;
            const auto plan = BeatSyncEngine::makePlaybackPlan (transport, grid, sr, length, true, false);
            if (! plan.hasLockedSourcePosition) fail ("strict sync did not lock a source position");
            worst = std::max (worst, std::abs (plan.lockedSourcePositionSamples
                                               - an.beatGridSamples[(size_t) k + 4]) / sr * 1000.0);
        }
        return worst;
    };

    auto neural = a; neural.beatSource = TrackAnalysis::Source::neural;
    const double followed = worstMs (neural, neural.detectedBpm);
    if (followed > 5.0)
        fail ("strict sync with neural beats is " + std::to_string (followed) + " ms off a drifting song's beats");
    auto dsp = a; dsp.beatSource = TrackAnalysis::Source::dsp;
    const double straight = worstMs (dsp, dsp.detectedBpm);
    if (straight < 100.0)
        fail ("strict sync followed DSP beats (" + std::to_string (straight) + " ms); they are not trusted");
    const double typed = worstMs (neural, neural.detectedBpm + 1.0f);
    if (typed < 100.0)
        fail ("strict sync followed the beats although the user set the tempo");
    // The playback rate must match the map's local speed, or phase correction
    // fights it: at the end the song is at ~122 BPM, not the average.
    {
        const auto grid = BeatSyncEngine::makeGrid (neural, neural.detectedBpm, 0.0f, 0.0f,
            BeatSyncEngine::TempoInterpretation::normal, BeatSyncEngine::SyncMode::strict);
        TransportSync::Snapshot transport; transport.bpm = 128.0; transport.hostPlaying = true;
        transport.ppqPosition = (double) neural.beatGridSamples.size() - 20.0;
        const auto plan = BeatSyncEngine::makePlaybackPlan (transport, grid, sr, length, true, false);
        const double localBpm = 120.0 + 2.0 * ((double) neural.beatGridSamples.size() - 16.0) / (double) neural.beatGridSamples.size();
        if (std::abs (plan.tempoRatio - 128.0 / localBpm) > 0.002)
            fail ("strict sync plays at x" + std::to_string (plan.tempoRatio) + " near the end; the local tempo needs x"
                  + std::to_string (128.0 / localBpm));
    }
    std::cout << "strict sync follows drift: " << followed << " ms with neural beats, "
              << straight << " ms straight (DSP), " << typed << " ms with a typed tempo\n";
}

// Groove follows a song's tempo over about 16 beats and leaves its feel alone: here the
// song goes from 120 to 124 BPM and every second beat is played 12 ms late. Until
// 2026-12-17 Groove held the average tempo, so the song drifted off the grid.
void expectGrooveFollowsTempoAndKeepsFeel()
{
    constexpr double sr = 48000.0, beatMs = 60000.0 / 122.0, beat = sr * 60.0 / 122.0;
    TrackAnalysis a;
    a.sampleRate = sr; a.durationSeconds = 180.0; a.detectedBpm = 122.0f; a.beatSource = TrackAnalysis::Source::neural;
    for (double t = 0.5; t < 178.0; t += 60.0 / (120.0 + 4.0 * t / 180.0))
        a.beatGridSamples.push_back ((t + (a.beatGridSamples.size() % 2 == 1 ? 0.012 : 0.0)) * sr);
    a.downbeatSample = a.beatGridSamples.front();
    const auto spread = [&] (BeatSyncEngine::Rules rules, double& feelMs)
    {
        const auto g = BeatSyncEngine::makeGrid (a, a.detectedBpm, 0.0f, 0.0f, BeatSyncEngine::TempoInterpretation::normal,
                                                 BeatSyncEngine::SyncMode::groove, rules);
        std::vector<double> at;   // each beat's place against the project's beats
        for (double s : a.beatGridSamples)
            at.push_back (BeatSyncEngine::projectBeatForSourceSample (g, s, beat, a.durationSeconds * sr) * beatMs);
        double lowest = 1.0e9, highest = -1.0e9, feel = 0.0, place = 0.0; int n = 0;
        for (size_t i = 8; i + 9 < at.size(); i += 2)
        {
            const double late = std::remainder (at[i + 1] - at[i], beatMs);
            place += std::remainder (at[i] - (n == 0 ? at[8] : at[i - 2]), beatMs);   // unwrapped
            feel += late; ++n;
            lowest = juce::jmin (lowest, place + 0.5 * late); highest = juce::jmax (highest, place + 0.5 * late);
        }
        feelMs = feel / juce::jmax (1, n);
        return highest - lowest;
    };
    double feel = 0.0, oldFeel = 0.0;
    const double off = spread (BeatSyncEngine::Rules::current, feel), before = spread (BeatSyncEngine::Rules::driftingGroove, oldFeel);
    std::cout << "Groove on a song that speeds up: beats stay within " << off << " ms (the old rule " << before
              << " ms), beats 12 ms late are kept at " << feel << " ms (the old rule " << oldFeel << " ms)\n";
    if (off > 6.0)     fail ("Groove does not follow a gradual tempo change: " + std::to_string (off) + " ms");
    if (before < 40.0) fail ("the old Groove rule should drift on this song, or the test proves nothing");
    if (feel < 10.0 || feel > 14.0) fail ("Groove changed the song's feel: beats 12 ms late became " + std::to_string (feel) + " ms");
}

// A detected tempo that is a simple ratio of the truth (174 BPM read as 116,
// 87, 348...) must be correctable by TempoInterpretation in EVERY sync mode.
// Anchor and Groove used to map one analysed beat to one project beat no matter
// what the interpretation said, so the correction silently did nothing there.
void expectTempoInterpretationCorrectsTheGrid()
{
    using TI = BeatSyncEngine::TempoInterpretation;
    constexpr double sr = 48000.0;

    // Each case is a realistic misreading: the detected BPM stays inside the
    // engine's 40-240 range (174 read as 116, 116 read as 174, 87 vs 174...).
    struct Case { TI interpretation; double trueBpm; const char* name; };
    const Case cases[] = {
        { TI::threeHalves, 174.0, "x1.5 (174 read as 116)" },
        { TI::twoThirds,   116.0, "x2/3 (116 read as 174)" },
        { TI::doubleTime,  174.0, "double-time (174 read as 87)" },
        { TI::halfTime,     87.0, "half-time (87 read as 174)" },
    };

    for (const auto& c : cases)
    {
        const double trueBpm = c.trueBpm;
        const double trueBeat = sr * 60.0 / trueBpm;
        for (const auto mode : { BeatSyncEngine::SyncMode::anchor, BeatSyncEngine::SyncMode::groove,
                                 BeatSyncEngine::SyncMode::strict })
        {
            TrackAnalysis analysis;
            analysis.sampleRate = sr;
            analysis.durationSeconds = 60.0;
            analysis.detectedBpm = (float) (trueBpm / BeatSyncEngine::interpretationFactor (c.interpretation));
            const double analysedBeat = trueBeat * BeatSyncEngine::interpretationFactor (c.interpretation);
            for (double s = analysedBeat; s < sr * 58.0; s += analysedBeat)
                analysis.beatGridSamples.push_back (s);
            analysis.downbeatSample = analysis.beatGridSamples[4];

            const auto grid = BeatSyncEngine::makeGrid (analysis, analysis.detectedBpm, 0.0f, 0.0f,
                                                        c.interpretation, mode);
            if (std::abs (grid.effectiveSourceBpm() - trueBpm) > 0.05)
                fail (std::string ("interpretation ") + c.name + " did not yield the true BPM");

            const double beatLength = sr * 60.0 / grid.effectiveSourceBpm();
            const double downbeatProjectBeat = analysis.downbeatSample / beatLength;
            for (int k = 1; k <= 24; ++k)
            {
                const double want = analysis.downbeatSample + k * trueBeat;
                const double got = BeatSyncEngine::sourceSampleForProjectBeat (
                    grid, downbeatProjectBeat + k, beatLength, sr * 60.0);
                // Strict follows the nominal grid and Groove clamps its push to
                // 20% of a beat; both land on the true beat here because the
                // corrected grid is uniform. Allow a sample of rounding.
                if (std::abs (got - want) > 1.5)
                    fail (std::string ("interpretation ") + c.name + " in sync mode "
                          + std::to_string ((int) mode) + ": project beat +" + std::to_string (k)
                          + " landed at " + std::to_string (got) + ", true beat is " + std::to_string (want));
            }

            // At a master tempo equal to the true tempo the track must play at
            // its own speed: ratio 1, not 1.5 / 0.67 / 2 / 0.5.
            const auto plan = BeatSyncEngine::makePlaybackPlan (
                { trueBpm, true, downbeatProjectBeat + 8.3 }, grid, sr, sr * 60.0, true);
            if (std::abs (plan.tempoRatio - 1.0f) > 0.002f)
                fail (std::string ("interpretation ") + c.name + " in sync mode " + std::to_string ((int) mode)
                      + ": tempo ratio at the true tempo is " + std::to_string (plan.tempoRatio));
        }
    }

    // The tempo panel mirrors the choice indices without including this engine.
    const TI expected[] = { TI::halfTime, TI::doubleTime, TI::threeHalves, TI::twoThirds };
    for (int i = 0; i < stemdeck::kTempoCorrectionCount; ++i)
        if (BeatSyncEngine::tempoInterpretationFromChoice (stemdeck::kTempoCorrectionChoice[i]) != expected[i])
            fail ("TempoPanel correction choice " + std::to_string (i) + " does not match TempoInterpretation");

    // NORMAL must be bit-for-bit what it was: captured sessions replay against it.
    TrackAnalysis analysis;
    analysis.sampleRate = sr;
    analysis.durationSeconds = 16.0;
    analysis.detectedBpm = 120.0f;
    analysis.beatGridSamples = { 24000.0, 48000.0, 73000.0, 96000.0 };
    analysis.downbeatSample = 48000.0;
    const auto normal = BeatSyncEngine::makeGrid (analysis, 120.0f, 0.0f, 0.0f, TI::normal,
                                                  BeatSyncEngine::SyncMode::anchor);
    for (size_t i = 0; i < normal.warpMarkers.size(); ++i)
        if (std::abs (normal.warpMarkers[i].projectBeat - (2.0 + (double) i - 1.0)) > 1.0e-9)
            fail ("normal interpretation changed the anchor grid's project beats");
}

void expectWarpEngineContract()
{
    WarpEngine warp;
    warp.prepare (48000.0, 512, 2);

    TrackAnalysis analysis;
    analysis.sampleRate = 48000.0;
    analysis.detectedBpm = 90.0f;
    analysis.durationSeconds = 16.0;
    analysis.downbeatSample = 68000.0;
    // A deliberately accelerating grid. At project beat 2.125 (the nominal
    // coordinate of the detected downbeat), Anchor Sync must land on the real
    // analysed sample 68000 rather than the fixed-90-BPM sample 68000 only by
    // coincidence elsewhere in the grid.
    analysis.beatGridSamples = { 0.0, 34000.0, 68000.0, 100000.0 };
    analysis.transientAnchorSamples = { 100.0, 34200.0, 68100.0 };

    const auto grid = BeatSyncEngine::makeGrid (analysis,
                                                90.0f,
                                                0.0f,
                                                0.0f,
                                                BeatSyncEngine::TempoInterpretation::normal,
                                                BeatSyncEngine::SyncMode::strict);

    const auto plan = warp.makePlan ({ 120.0, true, 8.0 }, grid, 48000.0, 48000.0 * 16.0, 3.0f, true, true);
    if (! plan.beatSync.hasLockedSourcePosition)
        fail ("WarpEngine strict beat-sync plan did not lock source position");
    if (std::abs (plan.deck.tempoRatio - (120.0f / 90.0f)) > 0.001f)
        fail ("WarpEngine tempo ratio did not use per-deck source BPM");
    if (! plan.timePitch.pitchPreservingActive)
        fail ("WarpEngine did not preserve pitch for a key-lock tempo move");
    if (! plan.backend.available)
        fail ("WarpEngine selected backend is not available");
    expectContains (plan.statusLabel, "Warp:", "WarpEngine status label");
    expectContains (plan.statusLabel, "backend:", "WarpEngine status label");

    const auto anchorGrid = BeatSyncEngine::makeGrid (
        analysis, 90.0f, 0.0f,
        (float) (-analysis.downbeatSample / 32000.0),
        BeatSyncEngine::TempoInterpretation::normal,
        BeatSyncEngine::SyncMode::anchor);
    const auto anchorPlan = BeatSyncEngine::makePlaybackPlan (
        { 90.0, true, 0.0 }, anchorGrid, 48000.0, 48000.0 * 16.0, true);
    if (! anchorPlan.hasLockedSourcePosition
        || std::abs (anchorPlan.lockedSourcePositionSamples
                     - analysis.downbeatSample) > 1.0)
        fail ("Anchor Sync did not map the detected variable-tempo downbeat to the master downbeat");

    const auto strictGrid = BeatSyncEngine::makeGrid (
        analysis, 90.0f, 0.0f, 0.0f,
        BeatSyncEngine::TempoInterpretation::normal,
        BeatSyncEngine::SyncMode::strict);
    const auto variableAnchorGrid = BeatSyncEngine::makeGrid (
        analysis, 90.0f, 0.0f, 0.0f,
        BeatSyncEngine::TempoInterpretation::normal,
        BeatSyncEngine::SyncMode::anchor);
    double secondBeatProjectCoordinate = 0.0;
    for (const auto& marker : variableAnchorGrid.warpMarkers)
        if (! marker.transientAnchor
            && std::abs (marker.sourceSample - 34000.0) <= 1.0)
            secondBeatProjectCoordinate = marker.projectBeat;
    const auto strictAtAnalysedBeat = BeatSyncEngine::makePlaybackPlan (
        { 90.0, true, secondBeatProjectCoordinate }, strictGrid,
        48000.0, 48000.0 * 16.0, true);
    const auto anchorAtAnalysedBeat = BeatSyncEngine::makePlaybackPlan (
        { 90.0, true, secondBeatProjectCoordinate }, variableAnchorGrid,
        48000.0, 48000.0 * 16.0, true);
    if (std::abs (strictAtAnalysedBeat.lockedSourcePositionSamples
                  - secondBeatProjectCoordinate * 32000.0) > 1.0)
        fail ("Strict Sync no longer follows the nominal fixed-BPM grid");
    if (std::abs (anchorAtAnalysedBeat.lockedSourcePositionSamples - 34000.0) > 1.0)
        fail ("Anchor Sync discarded the analysed variable-tempo beat position");

    auto correctedGrid = variableAnchorGrid;
    BeatSyncEngine::WarpMarker correction {
        secondBeatProjectCoordinate, 0.0, 36000.0, false
    };
    BeatSyncEngine::applyUserWarpMarkers (correctedGrid, { correction });
    const double correctedSample = BeatSyncEngine::sourceSampleForProjectBeat (
        correctedGrid, secondBeatProjectCoordinate, 32000.0, 48000.0 * 16.0);
    if (std::abs (correctedSample - 36000.0) > 1.0)
        fail ("user beat-grid correction was not shared by the authoritative warp map");
    int markersAtBeat = 0;
    for (const auto& marker : correctedGrid.warpMarkers)
        if (std::abs (marker.projectBeat - secondBeatProjectCoordinate) < 0.01)
            ++markersAtBeat;
    if (markersAtBeat != 1)
        fail ("user correction did not replace the analysed marker at its project beat");
}

void expectPluginHelperRecoveryContract()
{
    {
        auto shared = std::make_unique<stemdeck::sandbox::SharedAudio>();
        PluginSandboxClient isolated;
        isolated.prepare (48000.0, 32, 2);
        StemDeckPluginSandboxTestAccess::attach (isolated, *shared);
        juce::AudioBuffer<float> signal (2, 32);
        juce::MidiBuffer events;
        for (int scenario = 0; scenario < 4; ++scenario)
        {
            for (int ch = 0; ch < 2; ++ch)
                juce::FloatVectorOperations::fill (signal.getWritePointer (ch), 0.2f, 32);
            for (auto& slot : shared->slots)
                slot.state = stemdeck::sandbox::inputReady;
            auto& result = shared->slots[0];
            result.state = stemdeck::sandbox::outputReady;
            result.sequence = 10;
            result.samples = scenario == 1 ? 64 : 32;
            result.channels = scenario == 2 ? 1 : 2;
            for (int ch = 0; ch < 2; ++ch)
                juce::FloatVectorOperations::fill (
                    result.audio + (size_t) ch * stemdeck::sandbox::maxSamples, 0.7f, 64);
            if (scenario == 3)
                result.audio[stemdeck::sandbox::maxSamples + 31] = std::numeric_limits<float>::quiet_NaN();
            isolated.process (signal, events);
            const float expected = scenario == 0 ? 0.7f : 0.2f;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 32; ++i)
                    if (! std::isfinite (signal.getSample (ch, i))
                        || std::abs (signal.getSample (ch, i) - expected) > 1.0e-6f)
                        fail ("sandbox result validation corrupted dry audio");
            if (result.state != stemdeck::sandbox::free)
                fail ("invalid/old-size sandbox result was not recycled");
        }
        // A restart holding the mapping lock must never stall the audio thread.
        // Keep a valid wet result queued so this also verifies the dry fallback.
        auto& result = shared->slots[0];
        result.state = stemdeck::sandbox::outputReady;
        result.channels = 2;
        result.samples = 32;
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill (
                result.audio + (size_t) ch * stemdeck::sandbox::maxSamples, 0.7f, 32);
        std::atomic<bool> held { false }, release { false };
        std::thread restarting ([&]
        {
            const juce::ScopedLock lock (StemDeckPluginSandboxTestAccess::bridgeLock (isolated));
            held.store (true, std::memory_order_release);
            for (int i = 0; i < 1000 && ! release.load (std::memory_order_acquire); ++i)
                juce::Thread::sleep (1);
        });
        while (! held.load (std::memory_order_acquire))
            std::this_thread::yield();
        isolated.process (signal, events);
        release.store (true, std::memory_order_release);
        restarting.join();
        if (std::abs (signal.getSample (0, 0) - 0.2f) > 1.0e-6f
            || result.state != stemdeck::sandbox::outputReady)
            fail ("sandbox restart contention did not immediately preserve dry audio");
        std::cout << "Sandbox valid, non-finite and mismatched-layout result checks passed\n";
    }
    PluginSandboxClient client;
    client.prepare (48000.0, 512, 2);
    juce::AudioBuffer<float> dry (2, 32);
    for (int ch = 0; ch < dry.getNumChannels(); ++ch)
        for (int i = 0; i < dry.getNumSamples(); ++i)
            dry.setSample (ch, i, (float) (i + 1) / 64.0f);
    const auto before = dry.getSample (0, 11);
    StemDeckPluginSandboxTestAccess::simulateHelperCrash (client);
    juce::MidiBuffer midi;
    client.process (dry, midi);
    if (! client.hasCrashed() || client.isReady()
        || std::abs (dry.getSample (0, 11) - before) > 1.0e-7f
        || ! client.status().containsIgnoreCase ("dry-bypassed"))
        fail ("crashed plugin helper did not fail dry with an explicit recovery state");
}

void expectPerformanceRecorderWritesEditableSourceArrangement()
{
    auto dir = makeTempDir();
    auto master = dir.getChildFile ("set.wav");
    auto mic = dir.getChildFile ("set-mic.wav");
    std::array<juce::File, PerformanceRecorder::numDecks> deckFiles;
    std::array<juce::File, PerformanceRecorder::numDecks> printedDeckFiles;
    std::array<juce::String, PerformanceRecorder::numDecks> channelNames;
    std::array<juce::String, PerformanceRecorder::numDecks> channelTypes;
    std::array<juce::int64, PerformanceRecorder::numDecks> channelIds;
    channelIds.fill (-1);
    for (int i = 0; i < PerformanceRecorder::numDecks; ++i)
    {
        deckFiles[(size_t) i] = dir.getChildFile ("set-deck-" + juce::String::charToString ((juce_wchar) ('A' + i)) + ".wav");
        printedDeckFiles[(size_t) i] = dir.getChildFile ("set-deck-" + juce::String::charToString ((juce_wchar) ('A' + i)) + "-print.wav");
        channelNames[(size_t) i] = "Deck " + juce::String::charToString ((juce_wchar) ('A' + i));
        channelTypes[(size_t) i] = "trackDeck";
        channelIds[(size_t) i] = i;
    }
    channelNames[1] = "Vocal";
    channelTypes[1] = "input";
    channelIds[1] = 99;

    PerformanceRecorder recorder;
    recorder.begin (master, 48000.0);
    recorder.logEvent (0, "track_loaded", "Deck A", "full_mix", "source.wav", dir.getChildFile ("source.wav").getFullPathName());
    recorder.logEvent (4800, "play_start", "Deck A", "play", "on", dir.getChildFile ("source.wav").getFullPathName());
    recorder.logEvent (9600, "parameter_change", "Deck A", "fader", "0.7500");
    recorder.logEvent (10000, "parameter_change", "Deck A", "reverb_mix", "0.4200");
    recorder.logEvent (10400, "parameter_change", "Deck A", "echo_mix", "0.3000");
    recorder.logEvent (12000, "parameter_change", {}, "crossfader", "0.2500");
    recorder.logEvent (12400, "parameter_change", {}, "master_fx_x", "0.6500");
    recorder.logEvent (12800, "effect_toggle", {}, "smart_master_on", "on");
    recorder.logEvent (13200, "parameter_change", {}, "limiter_ceiling", "-1.5000");
    recorder.logEvent (14400, "sync_change", "Deck A", "sync_mode", "2");
    recorder.logEvent (16000, "mic_start", {}, "mic_monitor", "on");
    recorder.logEvent (24000, "play_stop", "Deck A", "play", "off");
    recorder.logEvent (26000, "mic_stop", {}, "mic_monitor", "off");

    const auto arrangement = recorder.finishAndWrite (
        48000, master, mic, deckFiles, printedDeckFiles,
        channelNames, channelTypes, channelIds);
    const auto eventLog = recorder.getEventLogFile();

    if (! arrangement.existsAsFile() || ! eventLog.existsAsFile())
        fail ("PerformanceRecorder did not write arrangement/event log JSON files");

    const auto arrangementText = arrangement.loadFileAsString();
    const auto eventLogText = eventLog.loadFileAsString();
    expectContains (arrangementText, "SattariStemDeck.arrangement.v3", "arrangement JSON");
    expectContains (arrangementText, "Deck A", "arrangement JSON");
    expectContains (arrangementText, "channelId", "arrangement JSON");
    expectContains (arrangementText, "slotIndex", "arrangement JSON");
    expectContains (arrangementText, "input_lane", "arrangement JSON");
    expectContains (arrangementText, "Vocal", "arrangement JSON");
    expectContains (arrangementText, "sourceDeckAudio", "arrangement JSON");
    expectContains (arrangementText, "printedDeckAudio", "arrangement JSON");
    expectContains (arrangementText, "pre_fader_pre_insert", "arrangement JSON");
    expectContains (arrangementText, "reverb_mix", "arrangement JSON");
    expectContains (arrangementText, "echo_mix", "arrangement JSON");
    expectContains (arrangementText, "master_fx_x", "arrangement JSON");
    expectContains (arrangementText, "smart_master_on", "arrangement JSON");
    expectContains (arrangementText, "limiter_ceiling", "arrangement JSON");
    expectContains (arrangementText, "Cues + Loops", "arrangement JSON");
    expectContains (arrangementText, "Master Output", "arrangement JSON");
    expectContains (arrangementText, "Add New Track", "arrangement JSON");
    expectContains (eventLogText, "SattariStemDeck.performanceLog.v3", "event log JSON");
    expectContains (eventLogText, "record_stop", "event log JSON");

    dir.deleteRecursively();
}

void expectStemProviderOfflineCacheBoundary()
{
    auto dir = makeTempDir();
    auto source = dir.getChildFile ("source.wav");
    source.replaceWithText ("not decoded in this contract\n");

    StemProvider provider;
    provider.setCacheRoot (dir.getChildFile ("stem-cache"));

    const auto result = provider.inspectCache (source);
    if (result.allCoreStemsReady)
        fail ("StemProvider claimed all core stems ready without cached stem WAVs");
    if (! result.stems[(size_t) DeckPlayer::fullMixStem].ready)
        fail ("StemProvider did not mark source full mix ready");
    if (result.stems[(size_t) DeckPlayer::drumsStem].ready)
        fail ("StemProvider marked missing drums cache ready");
    if (! result.cacheDirectory.exists())
        fail ("StemProvider did not create cache directory");
    expectContains (result.message, "Offline stem cache inspected", "stem cache result");

    const auto status = provider.getStatusForSource (source);
    if (status.readyCoreStems != 0 || status.allCoreStemsReady)
        fail ("StemProvider premium status claimed uncached stems were ready");
    expectContains (status.headline, "AI", "stem provider premium status");

    dir.deleteRecursively();
}

void expectStemProviderRunsConfiguredOfflineSeparator()
{
    auto dir = makeTempDir();
    auto source = dir.getChildFile ("source.wav");
    source.replaceWithText ("fake audio payload\n");

    auto separator = dir.getChildFile ("fake-separator.sh");
    {
        std::ofstream stream (separator.getFullPathName().toStdString(), std::ios::binary);
        stream << "#!/bin/sh\n"
               << "set -eu\n"
               << "out=\n"
               << "while [ $# -gt 0 ]; do\n"
               << "  case \"$1\" in\n"
               << "    --output-dir) out=\"$2\"; shift 2 ;;\n"
               << "    *) shift ;;\n"
               << "  esac\n"
               << "done\n"
               << "out=$(printf '%s' \"$out\" | sed 's/^\"//;s/\"$//')\n"
               << "mkdir -p \"$out\"\n"
               << "for stem in drums bass music vocals; do printf '%s\\n' \"$stem\" > \"$out/$stem.wav\"; done\n";
    }
    separator.setExecutePermission (true);

    StemProvider provider;
    provider.setCacheRoot (dir.getChildFile ("stem-cache"));
    provider.setSeparatorCommand (testplatform::useExeSeparator() ? testplatform::exeSeparatorCommand (dir.getChildFile ("runs.txt"))
                                                                  : "/bin/bash " + separator.getFullPathName());

    juce::String separatorMessage;
    const auto cacheDirectory = provider.getCacheDirectoryForSource (source);
    if (! StemProvider::runSeparatorCommand (provider.getSeparatorCommand(), source, cacheDirectory, separatorMessage))
        fail ("StemProvider configured offline separator command failed: " + separatorMessage.toStdString());

    auto result = provider.inspectCache (source);
    if (! result.allCoreStemsReady)
        fail ("StemProvider configured offline separator did not produce all core stems");
    expectContains (separatorMessage, "Offline separator generated cached stems", "stem separator result");

    const auto status = provider.getStatusForSource (source);
    if (status.readyCoreStems != 4 || ! status.allCoreStemsReady)
        fail ("StemProvider premium status did not report four cached AI stems");
    expectContains (status.headline, "AI stems ready", "stem provider premium ready status");

    for (int lane : { DeckPlayer::drumsStem, DeckPlayer::bassStem, DeckPlayer::musicStem, DeckPlayer::vocalsStem })
        if (! result.stems[(size_t) lane].file.existsAsFile())
            fail ("configured offline separator missing cached stem lane " + std::to_string (lane));

    dir.deleteRecursively();
}

void expectHostGraphNoPluginPassThroughIsSafe()
{
    HostGraph graph;
    graph.prepare (44100.0, 128, 2);

    juce::AudioBuffer<float> buffer (2, 128);
    buffer.clear();
    buffer.setSample (0, 0, 0.25f);
    juce::MidiBuffer midi;
    graph.processChain (HostGraph::Chain::deckA, buffer, midi);

    if (std::abs (buffer.getSample (0, 0) - 0.25f) > 0.0001f)
        fail ("HostGraph empty chain changed audio");
    const auto state = graph.createState();
    if (state.getType() != juce::Identifier ("HOST_GRAPH")
        || (int) state.getProperty ("version", 0) != 3)
        fail ("HostGraph did not create a versioned rack state");
    graph.setChainMix (HostGraph::Chain::deckA, 0.37f);
    graph.setChainBypassed (HostGraph::Chain::deckA, true);
    const auto routedState = graph.createState();
    HostGraph restoredGraph;
    restoredGraph.prepare (44100.0, 128, 2);
    if (! restoredGraph.restoreState (routedState).isEmpty()
        || std::abs (restoredGraph.getChainMix (HostGraph::Chain::deckA) - 0.37f) > 0.001f
        || ! restoredGraph.isChainBypassed (HostGraph::Chain::deckA))
        fail ("HostGraph did not preserve chain mix/bypass state");
    graph.setChainMix (HostGraph::Chain::deckA, 1.0f);
    graph.setChainBypassed (HostGraph::Chain::deckA, false);
    if (! graph.restoreState (state).isEmpty())
        fail ("HostGraph empty rack state produced restore warnings");

    buffer.clear();
    buffer.setSample (0, 0, 0.25f);
    graph.processChain (HostGraph::Chain::deckA, buffer, midi);
    if (std::abs (buffer.getSample (0, 0) - 0.25f) > 0.0001f)
        fail ("HostGraph empty state round-trip changed audio");

    graph.setEmergencyBypass (true);
    if (! graph.isEmergencyBypassed())
        fail ("HostGraph did not enter emergency dry bypass");
    buffer.clear();
    buffer.setSample (0, 0, 0.25f);
    graph.processChain (HostGraph::Chain::deckA, buffer, midi);
    if (std::abs (buffer.getSample (0, 0) - 0.25f) > 0.0001f)
        fail ("HostGraph emergency bypass changed dry audio");
    graph.setEmergencyBypass (false);
    if (graph.isEmergencyBypassed())
        fail ("HostGraph emergency bypass did not disengage");
    expectContains (graph.getStatusSummary(), "HostGraph", "HostGraph status");

    juce::PluginDescription untrusted;
    untrusted.name = "Untrusted Example";
    // Metadata is attacker-controlled: claiming to be Sattari must not bypass
    // the approved product/file identity allowlist.
    untrusted.manufacturerName = "Sattari";
    bool callbackRan = false;
    bool unexpectedlyLoaded = false;
    juce::String rejection;
    graph.loadPluginToChainAsync (
        HostGraph::Chain::deckA, untrusted,
        [&] (bool loaded, juce::String message)
        {
            callbackRan = true;
            unexpectedlyLoaded = loaded;
            rejection = std::move (message);
        });
    for (int tries = 0; tries < 40 && ! callbackRan; ++tries)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
    if (! callbackRan || unexpectedlyLoaded)
        fail ("HostGraph did not keep an untrusted plug-in out of the app process");
    expectContains (rejection, "Sandbox helper", "HostGraph sandbox availability");
}
}

int main (int argc, char** argv)
{
    if (const int code = testplatform::runAsSeparator (argc, argv); code >= 0) return code;
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    expectTempoInterpretationCorrectsTheGrid();
    expectGrooveFollowsTempoAndKeepsFeel();
    expectStrictSyncFollowsDrift();
    expectWarpEngineContract();
    expectPerformanceRecorderWritesEditableSourceArrangement();
    expectStemProviderOfflineCacheBoundary();
    expectStemProviderRunsConfiguredOfflineSeparator();
    expectHostGraphNoPluginPassThroughIsSafe();
    expectPluginHelperRecoveryContract();

    std::cout << "StemDeck architecture contract ok\n"
              << "  warp_engine=ready\n"
              << "  arrangement_v3=editable-source\n"
              << "  offline_stem_cache=guarded\n"
              << "  offline_separator_command=ready\n"
              << "  host_graph_empty_chain=stateful-pass-through\n"
              << "  host_graph_emergency_bypass=reversible-dry-path\n"
              << "  third_party_plugins=helper-process-only\n";
    return 0;
}
