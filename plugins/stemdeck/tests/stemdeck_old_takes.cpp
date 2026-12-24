// Takes recorded before 2026-12-17 must play as they were heard.
//
// tests/fixtures/old-takes holds event streams recorded by the code of commit 239424f
// (before synced tracks landed on the grid), each with a hash of every block that code's
// own replay put out. This replays the same streams in the current code and compares.
//
// One source file, two builds. `record <folder>` was compiled against 239424f
// (STEMDECK_OLD_CODE=1) and wrote the fixture; it must not be run against newer code, or
// the fixture would only prove that the code agrees with itself.
//
// tests/fixtures/old-takes-6de08af does the same for the takes in between: they land on
// the grid, but Groove still holds the average tempo (STEMDECK_MAKE_FIXTURE=1, 6de08af).
//
//   StemDeckOldTakes check <folder>              OLD_TAKES_AUDIO=<dir> adds the size of
//   StemDeckOldTakes record <folder>             any difference (raw float stereo)
//
// Sample identity is only claimed on the machine kind that made the fixture: the FFT and
// maths libraries differ between processors and macOS versions. Elsewhere the place in
// the song is compared instead, every 8th block.
//
// `nudge` and `mode-changes` move the beat grid during the take. The recording builds'
// replays ignored those moves; their live passes did not. Their references were
// made again on 2026-12-23 by the same old builds: for 6de08af its live pass (what was
// heard), for 239424f, whose streams all play one block early, its replay with the grid
// moves asked for (never more than that block, 11 ms, from its live pass).
//
//   StemDeckOldTakes live .                      this code's own grid moves, take = replay
//
// Material: a generated click track with a fixed, hand-written beat grid, so neither the
// analysis nor the neural model is part of what is compared.
#include "MainPluginProcessor.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <chrono>
#include <thread>
#include <atomic>
#include <memory>
#include <vector>

namespace
{
using P = MainPluginProcessor;
constexpr double kSourceRate = 44100.0, kRate = 48000.0, kSeconds = 90.0;
constexpr int kBlock = 512, kPlaceEvery = 8;

void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
void set (P& p, const juce::String& id, float v)
{
    auto* q = p.parameters().getParameter (id);
    if (q == nullptr) { std::cout << "no parameter " << id << std::endl; std::exit (2); }
    q->setValueNotifyingHost (q->convertTo0to1 (v));
}

// 120 to 124 BPM, so a beat map is not a straight line.
std::vector<double> beatTimes()
{
    std::vector<double> t;
    for (double x = 0.25; x < kSeconds - 1.0; x += 60.0 / (120.0 + 4.0 * x / kSeconds)) t.push_back (x);
    return t;
}
double beatAt (int i) { static const auto t = beatTimes(); return t[(size_t) i]; }

juce::File writeSong (const juce::File& dir)
{
    const auto f = dir.getChildFile ("old-take-song.wav");
    const int n = (int) (kSeconds * kSourceRate);
    juce::AudioBuffer<float> b (2, n); b.clear();
    for (int i = 0; i < n; ++i)
    {
        const double s = i / kSourceRate;
        const float v = (float) (0.10 * std::sin (s * 196.0 * juce::MathConstants<double>::twoPi)
                               + 0.05 * std::sin (s * 311.0 * juce::MathConstants<double>::twoPi));
        b.setSample (0, i, v); b.setSample (1, i, 0.8f * v);
    }
    int k = 0;
    for (double t : beatTimes())
    {
        const int at = (int) std::round (t * kSourceRate);
        const double accent = k++ % 4 == 0 ? 1.0 : 0.7;
        for (int i = 0; i < 2600 && at + i < n; ++i)
        {
            const double s = i / kSourceRate;
            const float v = (float) (accent * (0.5 * std::exp (-s * 60.0) * std::sin (440.0 * s) + 0.25 * std::exp (-s * 300.0) * std::sin (11300.0 * s)));
            b.addSample (0, at + i, v); b.addSample (1, at + i, v);
        }
    }
    f.deleteFile();
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = f.createOutputStream())
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (kSourceRate).withNumChannels (2).withBitsPerSample (16)))
            w->writeFromAudioSampleBuffer (b, 0, n);
    return f;
}

// The song's analysis, written by hand and put in the cache the load reads.
void storeAnalysis (const juce::File& song)
{
    TrackAnalysis a;
    a.sampleRate = kSourceRate; a.durationSeconds = kSeconds; a.rmsDb = -18.0f;
    for (double t : beatTimes()) { a.beatGridSamples.push_back (t * kSourceRate); a.transientAnchorSamples.push_back (t * kSourceRate); }
    a.detectedBpm = 122.0f; a.downbeatSample = a.beatGridSamples.front(); a.beatsPerBar = 4;
    for (int s = 0; s < (int) kSeconds; s += 2) a.tempoCurve.push_back ({ s * kSourceRate, 120.0f + 4.0f * (float) s / (float) kSeconds });
    a.keyPitchClass = 7; a.keyConfidence = 0.9f;
    a.beatSource = TrackAnalysis::Source::neural; a.tempoCheck = TrackAnalysis::TempoCheck::agreed;
    a.analysisVersion = 1;
    AnalysisCache().store (AnalysisCache::hashFile (song), a);
}

struct Step { double atSecond; std::function<void (P&)> move; };
struct Scenario
{
    const char* name; double seconds; int mode; bool keyLock; std::vector<Step> steps;
    std::function<void (P&)> setup = {};
    bool twoChannels = false;
};

void start (P& p)            { p.setPerformanceTransportPlaying (true); set (p, "deckAPlay", 0.0f); }
void play (P& p, bool on)    { set (p, "deckAPlay", on ? 1.0f : 0.0f); }
void cue (P& p, int beat)    { p.seekDeckSeconds (0, beatAt (beat)); }

std::vector<Scenario> scenarios()
{
    const std::vector<Step> cueWaitPlay { { 0.1, start }, { 0.5, [] (P& p) { cue (p, 40); } }, { 2.3, [] (P& p) { play (p, true); } } };
    const auto with = [&] (std::vector<Step> more) { auto s = cueWaitPlay; s.insert (s.end(), more.begin(), more.end()); return s; };
    return {
        { "strict-cue-play", 24, 0, true, cueWaitPlay },
        { "groove-cue-play", 24, 1, true, cueWaitPlay },
        { "anchor-cue-play", 24, 2, true, cueWaitPlay },
        { "drift-cue-play",  24, 3, true, cueWaitPlay },
        { "strict-far-cue",  24, 0, true, { { 0.1, start }, { 0.5, [] (P& p) { cue (p, 120); } }, { 3.1, [] (P& p) { play (p, true); } } } },
        { "never-cued",      16, 0, true, { { 0.1, start }, { 2.9, [] (P& p) { play (p, true); } } } },
        { "play-with-transport", 16, 0, true, { { 0.4, [] (P& p) { p.setPerformanceTransportPlaying (true); } } } },
        { "pause-resume",    30, 0, true, with ({ { 9.0, [] (P& p) { play (p, false); } }, { 15.7, [] (P& p) { play (p, true); } } }) },
        { "pause-resume-groove", 30, 1, true, with ({ { 9.0, [] (P& p) { play (p, false); } }, { 15.7, [] (P& p) { play (p, true); } } }) },
        { "beat-jumps",      28, 0, true, with ({ { 8.0, [] (P& p) { p.beatJumpDeck (0, 2.0); } }, { 14.0, [] (P& p) { p.beatJumpDeck (0, -1.0); } }, { 20.0, [] (P& p) { p.beatJumpDeck (0, 0.25); } } }) },
        { "beat-jumps-anchor", 28, 2, true, with ({ { 8.0, [] (P& p) { p.beatJumpDeck (0, 2.0); } }, { 14.0, [] (P& p) { p.beatJumpDeck (0, -1.0); } } }) },
        { "loop",            30, 0, true, with ({ { 8.0, [] (P& p) { p.setDeckLoopSeconds (0, beatAt (56), beatAt (60)); } }, { 8.2, [] (P& p) { p.setDeckLoopActive (0, true); } },
                                                  { 20.0, [] (P& p) { p.setDeckLoopActive (0, false); } }, { 24.0, [] (P& p) { p.clearDeckLoop (0); } } }) },
        { "nudge",           28, 0, true, with ({ { 1.0, [] (P& p) { set (p, "deckABeatOffset", 0.1f); } }, { 10.0, [] (P& p) { set (p, "deckABeatOffset", -0.05f); } }, { 18.0, [] (P& p) { set (p, "deckADownbeat", 1.0f); } } }) },
        { "sync-mid-play",   30, 0, true, with ({ { 8.0, [] (P& p) { set (p, "deckASync", 0.0f); } }, { 15.3, [] (P& p) { set (p, "deckASync", 1.0f); } } }) },
        { "starts-unsynced", 24, 0, true, with ({ { 9.3, [] (P& p) { set (p, "deckASync", 1.0f); } } }), [] (P& p) { set (p, "deckASync", 0.0f); } },
        { "mode-changes",    36, 0, true, with ({ { 8.0, [] (P& p) { set (p, "deckASyncMode", 1.0f); } }, { 14.0, [] (P& p) { set (p, "deckASyncMode", 2.0f); } },
                                                  { 20.0, [] (P& p) { set (p, "deckASyncMode", 3.0f); } }, { 26.0, [] (P& p) { set (p, "deckASyncMode", 0.0f); } } }) },
        { "seek-while-playing", 24, 0, true, with ({ { 8.0, [] (P& p) { p.seekDeckSeconds (0, beatAt (90) + 0.2); } }, { 16.0, [] (P& p) { cue (p, 12); } } }) },
        { "tempo-ride",      28, 0, true, with ({ { 8.0, [] (P& p) { set (p, "masterBpm", 126.5f); } }, { 16.0, [] (P& p) { set (p, "masterBpm", 121.0f); } } }) },
        { "knob-off-tempo",  24, 0, true, cueWaitPlay, [] (P& p) { set (p, "deckABpm", 122.1f); } },
        { "no-key-lock",     28, 0, false, with ({ { 9.0, [] (P& p) { p.beatJumpDeck (0, 1.0); } }, { 16.0, [] (P& p) { play (p, false); } }, { 19.3, [] (P& p) { play (p, true); } } }) },
        { "stem-pitch",      24, 0, true, with ({ { 9.0, [] (P& p) { p.beatJumpDeck (0, 1.0); } } }), [] (P& p) { set (p, "deckAStemVocalsPitch", 2.0f); } },
        { "two-channels",    30, 0, true, with ({ { 6.0, [] (P& p) { p.seekDeckSeconds (1, beatAt (80)); } }, { 8.7, [] (P& p) { set (p, "deckBPlay", 1.0f); } } }), {}, true },
        { "loop-roll",       26, 0, true, with ({ { 8.0, [] (P& p) { p.beginDeckLoopRoll (0, 0.25); } }, { 10.1, [] (P& p) { p.endDeckLoopRoll (0); } },
                                                  { 16.0, [] (P& p) { p.beginDeckLoopRoll (0, 1.0); } }, { 19.4, [] (P& p) { p.endDeckLoopRoll (0); } } }) },
        { "hot-cues",        24, 0, true, with ({ { 5.0, [] (P& p) { p.setHotCue (0, 1, beatAt (70) + 0.05); } }, { 9.0, [] (P& p) { p.jumpToHotCue (0, 1); } }, { 15.0, [] (P& p) { p.rewindDeck (0); } } }) },
        { "take-starts-playing", 20, 0, true, { { 8.0, [] (P& p) { p.beatJumpDeck (0, -1.0); } } },
          [] (P& p) { p.setPerformanceTransportPlaying (true); } },
    };
}

std::unique_ptr<P> makeRig (const juce::File& song, const Scenario& s, const stemdeck::events::Header& header)
{
    auto p = std::make_unique<P>();
    p->prepareToPlay (kRate, kBlock);
    p->setNonRealtime (true);
   #if ! STEMDECK_OLD_CODE
    p->adoptStreamRules (header);
   #else
    juce::ignoreUnused (header);
   #endif
    for (int deck = 0; deck < (s.twoChannels ? 2 : 1); ++deck)
    {
        p->loadDeckFileAsync (deck, song, false);   // restored: no neural pass, no stem split
        for (int i = 0; i < 2000 && p->deckAt (deck).getRefinedAnalysis() == nullptr; ++i) pump (10);
    }
    pump (100);
    for (const juce::String deck : { "deckA", "deckB" })
    { set (*p, deck + "Play", 0.0f); set (*p, deck + "Sync", 1.0f); set (*p, deck + "SyncMode", (float) s.mode); set (*p, deck + "KeyLock", s.keyLock ? 1.0f : 0.0f); }
    set (*p, "hostSync", 0.0f); set (*p, "beatSync", 1.0f); set (*p, "masterBpm", 124.0f); set (*p, "crossfader", s.twoChannels ? 0.5f : 0.0f);
    if (s.setup) s.setup (*p);
    pump (150);
    p->serviceDeferredActions();
    return p;
}

struct Played { std::vector<std::uint32_t> blocks; std::vector<double> places; std::vector<float> audio; };

void addBlock (Played& out, P& p, const juce::AudioBuffer<float>& b)
{
    std::uint32_t h = 2166136261u;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < kBlock; ++i)
        {
            std::uint32_t bits; const float v = b.getSample (ch, i); std::memcpy (&bits, &v, 4);
            for (int k = 0; k < 4; ++k) { h ^= (bits >> (k * 8)) & 0xFF; h *= 16777619u; }
        }
    for (int i = 0; i < kBlock; ++i) { out.audio.push_back (b.getSample (0, i)); out.audio.push_back (b.getSample (1, i)); }
    if (out.blocks.size() % kPlaceEvery == 0) out.places.push_back (p.getDeckPlayheadSeconds (0));
    out.blocks.push_back (h);
}

// `stream` empty: perform the steps. Otherwise apply the stream at its own samples.
Played run (P& p, const Scenario& s, const juce::File& take, const std::vector<stemdeck::events::Event>* stream, bool letGridsLand = true)
{
    Played out;
    if (! p.beginMasterRecording (take)) { std::cout << "  FAIL the take did not start" << std::endl; return out; }
    std::vector<stemdeck::events::Event> sorted;
    if (stream != nullptr) { sorted = *stream; std::stable_sort (sorted.begin(), sorted.end()); }
    size_t next = 0, step = 0;
    juce::AudioBuffer<float> b (2, kBlock); juce::MidiBuffer midi;
    for (int n = 0; n < (int) (s.seconds * kRate / kBlock); ++n)
    {
        bool moved = false;
        if (stream != nullptr)
            for (const auto end = (std::int64_t) (n + 1) * kBlock; next < sorted.size() && sorted[next].atSample < end; ++next)
            { p.applyEvent (sorted[next]); moved = true; }
        else
            for (; step < s.steps.size() && s.steps[step].atSecond * kRate <= (double) n * kBlock; ++step)
            { s.steps[step].move (p); moved = true; }
        // Beat grids are built on this thread and picked up by a later block. Let them land
        // here, so both codes and both passes change grid in the same block.
        if (moved && letGridsLand) pump (30);
        if (moved || n % 64 == 0) p.serviceDeferredActions();
        b.clear(); p.processBlock (b, midi);
        addBlock (out, p, b);
    }
    p.stopMasterRecording();
    return out;
}

juce::String machine()
{
   #if JUCE_ARM
    const juce::String cpu = "arm64";
   #else
    const juce::String cpu = "x86";
   #endif
    return cpu + " " + juce::SystemStats::getOperatingSystemName();
}

bool writeReference (const juce::File& f, const Played& r)
{
    f.deleteFile(); juce::FileOutputStream os (f); if (os.failedToOpen()) return false;
    os.writeString (machine()); os.writeInt ((int) r.blocks.size()); os.writeInt ((int) r.places.size());
    for (auto h : r.blocks) os.writeInt ((int) h);
    for (auto x : r.places) os.writeDouble (x);
    return true;
}
bool readReference (const juce::File& f, juce::String& made, Played& r)
{
    juce::FileInputStream is (f); if (is.failedToOpen()) return false;
    made = is.readString(); const int n = is.readInt(), m = is.readInt();
    if (n <= 0 || n > 100000 || m < 0 || m > n) return false;
    for (int i = 0; i < n; ++i) r.blocks.push_back ((std::uint32_t) is.readInt());
    for (int i = 0; i < m; ++i) r.places.push_back (is.readDouble());
    return true;
}
}

// The rules the recording build plays by.
static stemdeck::events::Header recordedWith()
{
    stemdeck::events::Header h;
   #if ! STEMDECK_OLD_CODE
    h.reserved = stemdeck::events::kFlagLandsOnGrid;
   #endif
    return h;
}

// `live`: this code's own takes. A move of the beat grid during a take must sound at the
// same sample in the take and in its replay, with no help from the message loop. Replays
// ignored such moves altogether until 2026-12-23, and the fixtures did not show it, because
// a fixture's reference was the old code's replay.
#if ! STEMDECK_OLD_CODE && ! STEMDECK_MAKE_FIXTURE
static int checkLive (const juce::File& song, const juce::File& work)
{
    int failures = 0;
    const std::vector<Step> begin { { 0.1, start }, { 0.5, [] (P& p) { cue (p, 40); } }, { 2.3, [] (P& p) { play (p, true); } } };
    const auto with = [&] (std::vector<Step> more) { auto s = begin; s.insert (s.end(), more.begin(), more.end()); return s; };
    const std::vector<Scenario> cases {
        { "nudge",        16, 0, true, with ({ { 6.0, [] (P& p) { set (p, "deckABeatOffset", 0.1f); } }, { 11.0, [] (P& p) { set (p, "deckABeatOffset", -0.05f); } } }) },
        { "downbeat",     14, 0, true, with ({ { 7.0, [] (P& p) { set (p, "deckADownbeat", 1.0f); } } }) },
        { "mode-changes", 22, 0, true, with ({ { 6.0, [] (P& p) { set (p, "deckASyncMode", 1.0f); } }, { 11.0, [] (P& p) { set (p, "deckASyncMode", 2.0f); } }, { 16.0, [] (P& p) { set (p, "deckASyncMode", 0.0f); } } }) },
        { "half-time",    14, 0, true, with ({ { 7.0, [] (P& p) { set (p, "deckATempoInterpretation", 1.0f); } } }) },
        { "tempo-knob",   16, 0, true, with ({ { 6.0, [] (P& p) { set (p, "deckABpm", 123.0f); } }, { 6.2, [] (P& p) { set (p, "deckABpm", 124.5f); } }, { 11.0, [] (P& p) { set (p, "deckABpm", 122.0f); } } }) },
    };
    for (auto s : cases)
    {
        const auto file = [&] (const char* what) { return work.getChildFile (juce::String (s.name) + what + ".wav"); };
        stemdeck::events::Header header = recordedWith(); std::vector<stemdeck::events::Event> stream;
        header.reserved = stemdeck::events::kFlagLandsOnGrid | stemdeck::events::kFlagGrooveFollows | stemdeck::events::kFlagCoherentStemPitch;
        Played live, replay, unmoved;
        { auto p = makeRig (song, s, header); live = run (*p, s, file ("-live"), nullptr, false);
          if (stemdeck::events::Reader::read (p->getLastIntentStreamFile(), header, stream) != stemdeck::events::LoadResult::ok) stream.clear(); }
        if (! stream.empty()) { auto p = makeRig (song, s, header); replay = run (*p, s, file ("-replay"), &stream, false); }
        { auto still = s; still.steps = begin; auto p = makeRig (song, still, header); unmoved = run (*p, still, file ("-unmoved"), nullptr, false); }
        int different = 0, first = -1;
        for (size_t i = 0; i < juce::jmin (live.blocks.size(), replay.blocks.size()); ++i) if (live.blocks[i] != replay.blocks[i]) { ++different; if (first < 0) first = (int) i; }
        const bool heard = live.blocks != unmoved.blocks;         // else the case proves nothing
        const bool ok = heard && ! live.blocks.empty() && live.blocks.size() == replay.blocks.size() && different == 0;
        if (! ok) ++failures;
        std::cout << (ok ? "  ok   " : "  FAIL ") << s.name << " live: " << (int) stream.size() << " events, "
                  << (heard ? "the moves are heard, " : "THE MOVES ARE NOT HEARD, ")
                  << (different == 0 ? juce::String ("the replay is sample-identical") : juce::String (different) + " blocks differ, first at " + juce::String (first * kBlock / kRate, 2) + " s") << std::endl;
    }
    // The same controls moved by a DAW on its audio thread, on every block of a ramp, two
    // of them at once: each move must sound in the block it is stamped with.
    {
        Scenario s { "daw-automation", 14, 0, true, {} };
        stemdeck::events::Header header = recordedWith(); std::vector<stemdeck::events::Event> stream;
        header.reserved = stemdeck::events::kFlagLandsOnGrid | stemdeck::events::kFlagGrooveFollows | stemdeck::events::kFlagCoherentStemPitch;
        Played live, replay;
        const int blocks = (int) (s.seconds * kRate / kBlock);
        {
            auto p = makeRig (song, s, header);
            if (! p->beginMasterRecording (work.getChildFile ("daw-live.wav"))) { std::cout << "  FAIL the take did not start" << std::endl; return failures + 1; }
            std::atomic<bool> done { false };
            std::thread audio ([&]
            {
                const auto host = [&] (const char* id, float v) { if (auto* q = p->parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (v)); };
                juce::AudioBuffer<float> b (2, kBlock); juce::MidiBuffer midi;
                double next = juce::Time::getMillisecondCounterHiRes();
                for (int n = 0; n < blocks; ++n)
                {
                    if (n >= 400 && n < 600) host ("deckABpm", 124.0f - 0.01f * (float) (n - 400));
                    if (n >= 500 && n < 700) host ("deckABeatOffset", 0.0005f * (float) (n - 500));
                    if (n == 800) host ("deckASyncMode", 1.0f);
                    if (n == 900) { host ("deckASyncMode", 0.0f); host ("deckADownbeat", 1.0f); }
                    b.clear(); p->processBlock (b, midi); addBlock (live, *p, b);
                    next += 1000.0 * kBlock / kRate;
                    const double wait = next - juce::Time::getMillisecondCounterHiRes();
                    if (wait > 0.0) std::this_thread::sleep_for (std::chrono::microseconds ((int) (wait * 1000.0)));
                }
                done = true;
            });
            pump (60); start (*p); pump (200); cue (*p, 40); pump (600); play (*p, true);
            while (! done) { pump (15); p->serviceDeferredActions(); }
            audio.join();
            p->stopMasterRecording(); pump (50);
            if (stemdeck::events::Reader::read (p->getLastIntentStreamFile(), header, stream) != stemdeck::events::LoadResult::ok) stream.clear();
        }
        int grid = 0;
        for (const auto& e : stream)
            if (e.type == stemdeck::events::EventType::param
                && (e.param.id == stemdeck::events::ParamId::bpmSource || e.param.id == stemdeck::events::ParamId::beatOffset)) ++grid;
        if (! stream.empty()) { auto p = makeRig (song, s, header); replay = run (*p, s, work.getChildFile ("daw-replay.wav"), &stream, false); }
        int different = 0, first = -1;
        for (size_t i = 0; i < juce::jmin (live.blocks.size(), replay.blocks.size()); ++i) if (live.blocks[i] != replay.blocks[i]) { ++different; if (first < 0) first = (int) i; }
        const bool ok = grid > 100 && live.blocks.size() == replay.blocks.size() && different == 0;
        if (! ok) ++failures;
        std::cout << (ok ? "  ok   " : "  FAIL ") << "moved by a DAW on its audio thread: " << grid << " tempo and nudge moves in the take, "
                  << (different == 0 ? juce::String ("the replay is sample-identical") : juce::String (different) + " blocks differ, first at block " + juce::String (first)) << std::endl;
    }
    return failures;
}
#endif

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 3) { std::cout << "check|record <folder> [scenario]" << std::endl; return 2; }
    const juce::String what = argv[1], only = argc > 3 ? juce::String (argv[3]) : juce::String();
    const juce::File folder { juce::String (argv[2]) };
    const auto audioPath = juce::SystemStats::getEnvironmentVariable ("OLD_TAKES_AUDIO", {});
    const auto work = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-old-takes", "", false);
    work.createDirectory();
    const auto song = writeSong (work);
    storeAnalysis (song);
    int failures = 0, ran = 0;
   #if ! STEMDECK_OLD_CODE && ! STEMDECK_MAKE_FIXTURE
    if (what == "live")
    {
        failures = checkLive (song, work);
        work.deleteRecursively();
        std::cout << (failures == 0 ? "GRID_MOVES_OK" : "GRID_MOVES_FAILED") << std::endl;
        return failures == 0 ? 0 : 1;
    }
   #endif
   #if ! STEMDECK_OLD_CODE && ! STEMDECK_MAKE_FIXTURE
    if (what == "record") { std::cout << "record is only for the builds the fixtures came from" << std::endl; return 2; }
   #else
    folder.createDirectory();
    if (only.isEmpty()) folder.getChildFile ("song.txt").replaceWithText (AnalysisCache::hashFile (song) + "\n");
   #endif
    if (folder.getChildFile ("song.txt").loadFileAsString().trim() != AnalysisCache::hashFile (song))
    { std::cout << "  FAIL the generated song is not the one the fixture was made with" << std::endl; ++failures; }

    const int cases = folder.getChildFile ("cases.txt").loadFileAsString().getIntValue();
    for (const auto& s : scenarios())
    {
        if (only.isNotEmpty() && only != s.name) continue;
        // A fixture may hold only some of the cases; cases.txt counts them.
        if (what == "check" && only.isEmpty() && cases > 0 && ! folder.getChildFile (juce::String (s.name) + ".sdev").existsAsFile()) continue;
        ++ran;
        const auto streamFile = folder.getChildFile (juce::String (s.name) + ".sdev"), refFile = folder.getChildFile (juce::String (s.name) + ".ref");
        if (what == "record")
        {
            Played live;
            { auto p = makeRig (song, s, recordedWith()); live = run (*p, s, work.getChildFile (juce::String (s.name) + "-live.wav"), nullptr); p->getLastIntentStreamFile().copyFileTo (streamFile); }
        }
        stemdeck::events::Header header; std::vector<stemdeck::events::Event> stream;
        if (stemdeck::events::Reader::read (streamFile, header, stream) != stemdeck::events::LoadResult::ok || stream.empty())
        { std::cout << "  FAIL " << s.name << ": no stream" << std::endl; ++failures; continue; }
        Played now;
        { auto p = makeRig (song, s, header); now = run (*p, s, work.getChildFile (juce::String (s.name) + "-replay.wav"), &stream); }
        const juce::File audioFile = audioPath.isEmpty() ? juce::File() : juce::File (audioPath).getChildFile (juce::String (s.name) + ".f32");
        if (what == "record")
        {
            writeReference (refFile, now);
            if (audioPath.isNotEmpty()) audioFile.replaceWithData (now.audio.data(), now.audio.size() * sizeof (float));
            float top = 0.0f; for (float v : now.audio) top = juce::jmax (top, std::abs (v));
            // The same stream again: a reference that does not repeat proves nothing.
            Played again; { auto p = makeRig (song, s, header); again = run (*p, s, work.getChildFile (juce::String (s.name) + "-again.wav"), &stream); }
            const bool repeats = again.blocks == now.blocks;
            if (! repeats || top < 0.05f) ++failures;
            std::cout << (repeats ? "  ok   " : "  FAIL ") << s.name << ": " << (int) stream.size() << " events, header flags " << header.reserved
                      << ", peak " << juce::String (top, 2) << (repeats ? ", repeats" : ", does NOT repeat") << ", ends at " << juce::String (now.places.back(), 3) << " s" << std::endl;
            continue;
        }
        Played ref; juce::String made;
        if (! readReference (refFile, made, ref)) { std::cout << "  FAIL " << s.name << ": no reference" << std::endl; ++failures; continue; }
        const size_t n = juce::jmin (ref.blocks.size(), now.blocks.size());
        int different = 0, first = -1; double place = 0.0;
        for (size_t i = 0; i < n; ++i) if (ref.blocks[i] != now.blocks[i]) { ++different; if (first < 0) first = (int) i; }
        for (size_t i = 0; i < juce::jmin (ref.places.size(), now.places.size()); ++i) place = juce::jmax (place, std::abs (ref.places[i] - now.places[i]) * 1000.0);
        const bool sameMachine = made == machine(), sameLength = ref.blocks.size() == now.blocks.size();
        const bool ok = sameLength && (sameMachine ? different == 0 : place < 0.05);
        if (! ok) ++failures;
        std::cout << (ok ? "  ok   " : "  FAIL ") << s.name << ": ";
        if (different == 0) std::cout << "sample-identical, " << (int) n << " blocks";
        else std::cout << different << " of " << (int) n << " blocks differ, first at " << juce::String (first * kBlock / kRate, 2) << " s; place in the song off by up to " << juce::String (place, 3) << " ms";
        if (! sameMachine) std::cout << " (reference made on " << made << ", so only the place is checked)";
        juce::MemoryBlock old;
        if (different > 0 && audioPath.isNotEmpty() && audioFile.loadFileAsData (old))
        {
            const auto* a = static_cast<const float*> (old.getData()); const size_t m = juce::jmin (old.getSize() / sizeof (float), now.audio.size());
            double e = 0, r = 0; float peak = 0; for (size_t i = 0; i < m; ++i) { const double d = (double) now.audio[i] - a[i]; e += d * d; r += (double) a[i] * a[i]; peak = juce::jmax (peak, (float) std::abs (d)); }
            std::cout << "; difference " << juce::String (10.0 * std::log10 ((e + 1e-30) / (r + 1e-30)), 1) << " dB against the sound, largest sample " << juce::String (peak, 6);
        }
        std::cout << std::endl;
    }
    work.deleteRecursively();
    if (ran == 0 || (what == "check" && only.isEmpty() && cases > 0 && ran != cases)) { std::cout << "  FAIL " << ran << " cases, the fixture has " << cases << std::endl; ++failures; }
    std::cout << (failures == 0 ? "OLD_TAKES_OK" : "OLD_TAKES_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
