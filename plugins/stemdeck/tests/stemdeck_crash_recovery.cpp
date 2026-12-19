// A take survives kill -9 (2026-12-17).
//
// The parent starts this program again as a child. The child plays a generated song
// on a real-time-paced audio thread, records a take and makes moves (crossfader, EQ,
// filter, stem switches, a seek) from its message thread, as the app would. After about
// 12 s of take the parent kills it with SIGKILL: no destructor, no Stop, no flush.
//
// Then the parent does what the app's recovery offer does (stemdeck::takejournal::
// recover, the same function the offer calls):
//   1. the journal is found and the take rebuilt: master WAV repaired, intent stream
//      and arrangement written, journal deleted;
//   2. the rebuilt arrangement reads and says it was recovered;
//   3. the recovered take REPLAYS: a fresh processor applies the recovered stream and
//      records its own master, and that master equals the recovered one sample for
//      sample (both 24-bit) up to the point the journal vouches for.
// The parent also checks that a clean Stop leaves no journal behind.
//
// Material: one generated click/tone song. Run three times (different kill points).
// Not covered: the recovery popup itself (the test calls the function it calls), AI
// stems, hosted plug-ins, more than one channel.
#include "MainPluginProcessor.h"
#include "EventStream.h"
#include "TakeJournal.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <cmath>
#include <csignal>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace
{
constexpr double kRate = 48000.0;
constexpr int kBlock = 512;
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void info (const juce::String& s) { std::cout << "  ..   " << s << std::endl; }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
bool waitFor (const std::function<bool()>& done, double ms)
{
    const double deadline = juce::Time::getMillisecondCounterHiRes() + ms;
    while (! done() && juce::Time::getMillisecondCounterHiRes() < deadline) pump (5);
    return done();
}
void setFloat (MainPluginProcessor& p, const juce::String& id, float value)
{
    if (auto* q = p.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (value));
}

juce::File makeSong (const juce::File& dir)
{
    const auto f = dir.getChildFile ("song.wav");
    const int sr = 44100, n = 60 * sr;
    juce::AudioBuffer<float> b (2, n);
    const double beat = 60.0 / 124.0 * sr;
    juce::Random rng (99);
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr, ph = std::fmod ((double) i, beat) / beat;
        const float v = (float) (0.45 * std::exp (-ph * 16.0) * std::sin (t * 60.0 * juce::MathConstants<double>::twoPi)
                               + 0.15 * std::sin (t * 330.0 * juce::MathConstants<double>::twoPi)
                               + 0.08 * std::sin (t * 2700.0 * juce::MathConstants<double>::twoPi))
                      + (rng.nextFloat() - 0.5f) * 0.01f;
        b.setSample (0, i, v); b.setSample (1, i, v * 0.8f);
    }
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = f.createOutputStream())
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
            w->writeFromAudioSampleBuffer (b, 0, n);
    return f;
}

void prepare (MainPluginProcessor& p, const juce::File& song)
{
    p.setPlayConfigDetails (2, 2, kRate, kBlock);
    p.prepareToPlay (kRate, kBlock);
    p.loadDeckFileAsync (0, song, false);
    waitFor ([&] { return p.deckAt (0).getRefinedAnalysis() != nullptr; }, 30000.0);
    pump (50);
    setFloat (p, "masterBpm", 124.0f);
    setFloat (p, "beatSync", 1.0f);
    setFloat (p, "deckASync", 1.0f);
    setFloat (p, "deckAPlay", 1.0f);
    pump (150);
}

// ── child: record until killed ───────────────────────────────────────────────
int runChild (const juce::File& dir, const juce::File& song)
{
    MainPluginProcessor p;
    prepare (p, song);
    const auto take = dir.getChildFile ("take.wav");
    if (! p.beginMasterRecording (take)) { std::cout << "CHILD_TAKE_FAILED" << std::endl; return 2; }
    std::atomic<bool> stop { false };
    std::thread audio ([&]
    {
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        const double blockMs = 1000.0 * kBlock / kRate;
        double next = juce::Time::getMillisecondCounterHiRes();
        while (! stop)
        {
            buf.clear(); midi.clear();
            {
                const juce::ScopedLock host (p.getCallbackLock());
                p.processBlock (buf, midi);
            }
            next += blockMs;
            const double wait = next - juce::Time::getMillisecondCounterHiRes();
            if (wait > 0) std::this_thread::sleep_for (std::chrono::microseconds ((int) (wait * 1000)));
        }
    });
    dir.getChildFile ("child.pid").replaceWithText (juce::String ((int) getpid()));
    juce::Random random (7);
    for (int tick = 0;; ++tick)
    {
        pump (20);
        if (tick % 3 == 0) setFloat (p, "crossfader", random.nextFloat());
        if (tick % 5 == 0) setFloat (p, "deckAHigh", -random.nextFloat() * 12.0f);
        if (tick % 7 == 0) setFloat (p, "deckAFilter", random.nextFloat() * 1.6f - 0.8f);
        if (tick % 11 == 0) p.setStemMutedDispatched (0, random.nextInt (4), random.nextBool());
        if (tick % 97 == 50) p.seekDeckSeconds (0, 5.0 + random.nextDouble() * 30.0);
        if (tick % 50 == 0) std::cout << "CHILD_RECORDED " << p.getRecordedSamples() << std::endl;
    }
}

struct Wav { juce::AudioBuffer<float> audio; double rate = 0; };
Wav readWav (const juce::File& f)
{
    Wav w;
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> r (wav.createReaderFor (f.createInputStream().release(), true));
    if (r == nullptr) return w;
    w.rate = r->sampleRate;
    w.audio.setSize ((int) r->numChannels, (int) r->lengthInSamples);
    r->read (&w.audio, 0, (int) r->lengthInSamples, 0, true, true);
    return w;
}

// ── parent ──────────────────────────────────────────────────────────────────
void killedTake (const juce::File& self, const juce::File& dir, const juce::File& song, int run)
{
    std::cout << "Run " << run << ": take killed mid-take" << std::endl;
    const auto take = dir.getChildFile ("take.wav");
    dir.getChildFile ("child.pid").deleteFile();
    juce::ChildProcess child;
    check (child.start (juce::StringArray { self.getFullPathName(), "child", dir.getFullPathName(), song.getFullPathName() }),
           "child started");
    check (waitFor ([&] { return dir.getChildFile ("child.pid").existsAsFile(); }, 60000.0), "child is recording");
    const int pid = dir.getChildFile ("child.pid").loadFileAsString().getIntValue();
    // 10-14 s into the take, at a point no block or second boundary was chosen for.
    std::this_thread::sleep_for (std::chrono::milliseconds (10000 + run * 1730));
    check (stemdeck::takejournal::infoFile (take).existsAsFile(), "journal on disk while the take runs");
    check (pid > 0 && ::kill (pid, SIGKILL) == 0, "child killed with SIGKILL");
    child.waitForProcessToFinish (10000);
    check (stemdeck::takejournal::findJournals (dir).size() == 1, "the interrupted take is found by its journal");

    const auto recovered = stemdeck::takejournal::recover (stemdeck::takejournal::infoFile (take));
    check (recovered.ok, "recovered: " + recovered.message);
    if (! recovered.ok) return;
    info (juce::String ((double) recovered.samples / kRate, 2) + " s of take, stream complete to "
          + juce::String ((double) recovered.coveredSamples / kRate, 2) + " s, " + juce::String (recovered.streamEvents)
          + " stream events, " + juce::String (recovered.performanceEvents) + " log events");
    check (recovered.samples > (juce::int64) (8.0 * kRate), "more than 8 s of audio came back");
    check (recovered.coveredSamples > recovered.samples - (juce::int64) (3.0 * kRate),
           "the stream is complete to within 3 s of the end");
    check (recovered.streamEvents > 50, "the moves came back");
    check (! stemdeck::takejournal::infoFile (take).existsAsFile(), "journal removed after recovery");
    const auto arrangement = juce::JSON::parse (recovered.arrangement);
    check ((bool) arrangement.getProperty ("recoveredFromCrash", false), "the arrangement is marked as recovered");
    const auto* lanes = arrangement.getProperty ("lanes", {}).getArray();
    check (lanes != nullptr && ! lanes->isEmpty(), "the arrangement has lanes");

    // Replay the recovered stream on a fresh processor, recording its own master.
    stemdeck::events::Header header;
    std::vector<stemdeck::events::Event> stream;
    check (stemdeck::events::Reader::read (recovered.stream, header, stream) == stemdeck::events::LoadResult::ok,
           "the recovered stream reads");
    const auto replayTake = dir.getChildFile ("replay.wav");
    {
        MainPluginProcessor p;
        p.setNonRealtime (true);
        prepare (p, song);
        p.beginMasterRecording (replayTake);
        std::stable_sort (stream.begin(), stream.end());
        size_t next = 0;
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        const int blocks = (int) (recovered.samples / kBlock) + 4;
        for (int b = 0; b < blocks; ++b)
        {
            const std::int64_t end = (std::int64_t) (b + 1) * kBlock;
            while (next < stream.size() && stream[next].atSample < end) p.applyEvent (stream[next++]);
            buf.clear(); midi.clear();
            p.processBlock (buf, midi);
            if (b % 32 == 31) { pump (1); p.serviceDeferredActions(); }
        }
        p.stopMasterRecording (false);
    }
    const auto live = readWav (recovered.master), again = readWav (replayTake);
    const int n = (int) juce::jmin ((juce::int64) live.audio.getNumSamples(), (juce::int64) again.audio.getNumSamples(), recovered.coveredSamples);
    int firstDiff = -1;
    double level = 0;
    for (int i = 0; i < n && firstDiff < 0; ++i)
        for (int c = 0; c < 2; ++c)
        {
            level = juce::jmax (level, (double) std::abs (live.audio.getSample (c, i)));
            if (live.audio.getSample (c, i) != again.audio.getSample (c, i)) { firstDiff = i; break; }
        }
    check (level > 0.01, "the recovered take is not silent");
    check (n > (int) (6.0 * kRate) && firstDiff < 0,
           firstDiff < 0 ? "RECOVERED TAKE REPLAYS SAMPLE-IDENTICAL over " + juce::String ((double) n / kRate, 2) + " s"
                         : "replay differs from sample " + juce::String (firstDiff) + " (" + juce::String ((double) firstDiff / kRate, 3) + " s)");
    for (const auto& f : dir.findChildFiles (juce::File::findFiles, false, "take*"))  f.deleteFile();
    for (const auto& f : dir.findChildFiles (juce::File::findFiles, false, "replay*")) f.deleteFile();
}

void cleanStop (const juce::File& dir, const juce::File& song)
{
    std::cout << "A clean Stop leaves no journal" << std::endl;
    MainPluginProcessor p;
    p.setNonRealtime (true);
    prepare (p, song);
    const auto take = dir.getChildFile ("clean.wav");
    p.beginMasterRecording (take);
    juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
    for (int b = 0; b < 400; ++b)
    {
        if (b == 100) setFloat (p, "crossfader", 0.5f);
        buf.clear(); midi.clear(); p.processBlock (buf, midi);
        if (b % 50 == 49) { pump (1); p.checkpointTakeJournalForTesting(); }
    }
    check (stemdeck::takejournal::infoFile (take).existsAsFile(), "journal written during the take");
    p.stopMasterRecording (false);
    check (! stemdeck::takejournal::infoFile (take).existsAsFile()
           && ! stemdeck::takejournal::streamFile (take).existsAsFile()
           && ! stemdeck::takejournal::eventsFile (take).existsAsFile(), "journal gone after Stop");
    check (p.getLastIntentStreamFile().existsAsFile(), "the normal stream is written");
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc >= 4 && juce::String (argv[1]) == "child")
        return runChild (juce::File (argv[2]), juce::File (argv[3]));

    const auto self = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-crash", {}, false);
    dir.createDirectory();
    const auto song = makeSong (dir);
    cleanStop (dir, song);
    for (int run = 0; run < 3; ++run) killedTake (self, dir, song, run);
    dir.deleteRecursively();
    std::cout << (failures == 0 ? "CRASH_RECOVERY_OK" : "CRASH_RECOVERY_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
