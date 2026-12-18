// The moves that could sound a block before their stamp now sound at it (2026-12-17).
//
// Each part runs a captured take with the audio on its own thread, as fast as it goes,
// holding the host's callback lock while it renders (as AudioProcessorPlayer does). The
// message thread makes moves at random moments, so many land while a block renders.
//
// A. A hosted insert on a stem: parameter moves and insert bypass. A fresh processor
//    replays the take's stream (each move applied before the block it is stamped at)
//    and must match the live take sample for sample.
// B. Session clips: launches (immediate and on the beat), stops and a release. Same
//    replay, same rule.
// C. A song loaded into a PLAYING channel mid-take: the trackLoad written when its audio
//    is published is stamped at the first block that plays the new audio, and the one
//    written when its analysis lands at the first block that uses that analysis.
//    (Not replayed: the app has no replay that loads songs; the stamp is the claim.)
// D. Adding or removing a channel during a take is refused, so it cannot sound early.
//
// Material: generated tones and clicks. This proves the stamping. It says nothing
// about real songs or real plug-ins (the insert is built in, not a VST3).
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include "EventStream.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <thread>
#include <vector>

// The editor's own paths, as a user reaches them (friend of MainPluginEditor).
struct StemDeckArrangementTestAccess
{
    static juce::String status (MainPluginEditor& e) { return e.recordStatus.getText(); }
    static void dropOnChannelSlot (MainPluginEditor& e, int slot, const juce::File& file)
    {
        MainPluginEditor::DropTarget target;
        target.kind = MainPluginEditor::DropTarget::Kind::deck;
        target.index = slot;
        e.handleAudioFilesDrop (juce::Array<juce::File> { file }, target);
    }
    static void removeChannel (MainPluginEditor& e, int index) { e.requestChannelRemoval (index); }
};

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

struct Hasher
{
    std::uint64_t h = 1469598103934665603ULL;
    std::vector<std::uint64_t> perBlock;
    void add (const juce::AudioBuffer<float>& b)
    {
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                std::uint32_t bits; const float v = b.getSample (ch, i);
                std::memcpy (&bits, &v, sizeof (bits));
                for (int k = 0; k < 4; ++k) { h ^= (bits >> (k * 8)) & 0xFF; h *= 1099511628211ULL; }
            }
        perBlock.push_back (h);
    }
};
int firstDifference (const Hasher& a, const Hasher& b)
{
    const auto n = std::min (a.perBlock.size(), b.perBlock.size());
    for (size_t i = 0; i < n; ++i) if (a.perBlock[i] != b.perBlock[i]) return (int) i;
    return a.perBlock.size() == b.perBlock.size() ? -1 : (int) n;
}

// A 124 BPM click over a tone at `toneHz`, unique bytes per run.
juce::File makeSong (const juce::File& dir, const juce::String& name, double toneHz, double seconds)
{
    const auto f = dir.getChildFile (name + ".wav");
    const int sr = 44100, n = (int) (seconds * sr);
    juce::AudioBuffer<float> b (2, n);
    const double beat = 60.0 / 124.0 * sr;
    juce::Random rng (juce::Time::currentTimeMillis() + (juce::int64) toneHz);
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr, ph = std::fmod ((double) i, beat) / beat;
        const float v = (float) (0.45 * std::exp (-ph * 16.0) * std::sin (t * 60.0 * juce::MathConstants<double>::twoPi)
                               + 0.2 * std::sin (t * toneHz * juce::MathConstants<double>::twoPi))
                      + (rng.nextFloat() - 0.5f) * 0.002f;
        b.setSample (0, i, v); b.setSample (1, i, v * 0.9f);
    }
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = f.createOutputStream())
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
            w->writeFromAudioSampleBuffer (b, 0, n);
    return f;
}

// A built-in insert whose sound depends on its parameter at every sample: gain and a
// one-pole low-pass, 64 samples of latency.
class ExactInsert final : public juce::AudioProcessor
{
public:
    ExactInsert() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                     .withOutput ("Out", juce::AudioChannelSet::stereo()))
    {
        addParameter (amount = new juce::AudioParameterFloat (juce::ParameterID { "amount", 1 }, "Amount", 0.0f, 1.0f, 0.5f));
        setLatencySamples (64);
    }
    const juce::String getName() const override { return "Exact insert"; }
    void prepareToPlay (double, int) override { for (auto& l : line) l.assign (64, 0.0f); pos = 0; state = { 0.0f, 0.0f }; }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override
    { return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainOutputChannelSet() == l.getMainInputChannelSet(); }
    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer&) override
    {
        const float a = amount->get(), coeff = 0.02f + 0.9f * a, gain = 0.2f + 1.2f * a;
        int p = pos;
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            for (int c = 0; c < juce::jmin (2, audio.getNumChannels()); ++c)
            {
                auto& l = line[(size_t) c];
                const float delayed = l[(size_t) p];
                l[(size_t) p] = audio.getSample (c, i);
                state[(size_t) c] += coeff * (delayed - state[(size_t) c]);
                audio.setSample (c, i, state[(size_t) c] * gain);
            }
            p = (p + 1) % 64;
        }
        pos = p;
    }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}
private:
    juce::AudioParameterFloat* amount = nullptr;
    std::array<std::vector<float>, 2> line;
    std::array<float, 2> state {};
    int pos = 0;
};

using Setup = std::function<void (MainPluginProcessor&)>;

// Channel 1 plays `song`, synced at 124. setup() adds what the part needs.
void prepare (MainPluginProcessor& p, const juce::File& song, const Setup& setup)
{
    p.setPlayConfigDetails (2, 2, kRate, kBlock);
    p.prepareToPlay (kRate, kBlock);
    p.setNonRealtime (true);
    p.loadDeckFileAsync (0, song, false);
    waitFor ([&] { return p.deckAt (0).getRefinedAnalysis() != nullptr; }, 30000.0);
    pump (50);
    setFloat (p, "masterBpm", 124.0f);
    setFloat (p, "beatSync", 1.0f);
    setFloat (p, "deckASync", 1.0f);
    if (setup) setup (p);
    setFloat (p, "deckAPlay", 1.0f);
    pump (150);
}

struct LiveTake
{
    Hasher hash;
    std::vector<stemdeck::events::Event> stream;
    int blocks = 0;
};

// The live take: `blocks` blocks on an audio thread; `moves` is called on the message
// thread with the block count so far until the audio is done. perBlock (audio thread,
// under the callback lock, after each block) sees what that block used.
LiveTake runLive (MainPluginProcessor& p, const juce::File& take, int blocks,
                  const std::function<void (int)>& moves,
                  const std::function<void (int)>& perBlock = {})
{
    LiveTake live;
    live.blocks = blocks;
    check (p.beginMasterRecording (take), "take starts");
    std::atomic<int> done { 0 };
    std::atomic<bool> finished { false };
    std::thread audio ([&]
    {
        juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
        for (int b = 0; b < blocks; ++b)
        {
            buf.clear(); midi.clear();
            {
                const juce::ScopedLock host (p.getCallbackLock());
                p.processBlock (buf, midi);
                if (perBlock) perBlock (b);
            }
            live.hash.add (buf);
            done.store (b + 1);
            // A little slack now and then, so moves also land between blocks.
            if (b % 7 == 0) std::this_thread::sleep_for (std::chrono::microseconds (300));
        }
        finished = true;
    });
    while (! finished) { moves (done.load()); pump (1); }
    audio.join();
    p.stopMasterRecording (false);
    pump (50);
    stemdeck::events::Header header;
    check (stemdeck::events::Reader::read (p.getLastIntentStreamFile(), header, live.stream) == stemdeck::events::LoadResult::ok,
           "the take's stream reads back");
    return live;
}

Hasher replay (const juce::File& song, const juce::File& take, const Setup& setup,
               const std::vector<stemdeck::events::Event>& stream, int blocks)
{
    MainPluginProcessor p;
    prepare (p, song, setup);
    p.beginMasterRecording (take);
    auto sorted = stream;
    std::stable_sort (sorted.begin(), sorted.end());
    size_t next = 0;
    Hasher h;
    juce::AudioBuffer<float> buf (2, kBlock); juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b)
    {
        const std::int64_t end = (std::int64_t) (b + 1) * kBlock;
        while (next < sorted.size() && sorted[next].atSample < end) p.applyEvent (sorted[next++]);
        buf.clear(); midi.clear();
        p.processBlock (buf, midi);
        h.add (buf);
        if (b % 32 == 31) { pump (1); p.serviceDeferredActions(); }
    }
    p.stopMasterRecording (false);
    return h;
}

int count (const std::vector<stemdeck::events::Event>& s, stemdeck::events::ParamId id)
{
    int n = 0;
    for (const auto& e : s) if (e.type == stemdeck::events::EventType::param && e.param.id == id) ++n;
    return n;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-exact-capture", {}, false);
    dir.createDirectory();
    const auto songA = makeSong (dir, "song-a", 220.0, 40.0);
    const auto songB = makeSong (dir, "song-b", 880.0, 40.0);
    const int insertChain = (int) HostGraph::stemChain (0, 3);   // channel 1's vocal stem
    juce::Random random (17);

    // ── A ────────────────────────────────────────────────────────────────────
    std::cout << "A. hosted insert: parameter and bypass moves made while blocks render" << std::endl;
    {
        const Setup setup = [insertChain] (MainPluginProcessor& p)
        {
            check (p.addBuiltInChainProcessor (insertChain, [] { return std::make_unique<ExactInsert>(); }), "insert hosted on the vocal stem");
        };
        const int blocks = 3000;
        LiveTake live;
        int moves = 0, notExact = -1, lockMisses = -1;
        {
            MainPluginProcessor p;
            prepare (p, songA, setup);
            bool bypassed = false;
            ExactInsert probe;   // the app passes the parameter's stable id, as here
            const auto stableId = HostGraph::stableParameterId (*probe.getParameters()[0], 0);
            live = runLive (p, dir.getChildFile ("a-live.wav"), blocks, [&] (int done)
            {
                // Before the first blocks the audio counts as idle, and an idle move
                // applies at once on this thread (not the case this part measures).
                if (done < 4) return;
                if (random.nextInt (3) == 0) { bypassed = ! bypassed; p.setInsertBypassDispatched (insertChain, 0, bypassed); }
                else p.setInsertParameterDispatched (insertChain, 0, 0, stableId, random.nextFloat());
                ++moves;
                std::this_thread::sleep_for (std::chrono::microseconds (random.nextInt (900)));
            });
            notExact = p.getInsertMovesNotExact();
            lockMisses = p.getChainLockMisses (insertChain);
        }
        const int captured = count (live.stream, stemdeck::events::ParamId::insertParam) + count (live.stream, stemdeck::events::ParamId::insertBypass);
        info (juce::String (blocks) + " blocks, " + juce::String (moves) + " insert moves, " + juce::String (captured) + " captured");
        check (captured == moves, "every insert move is in the take");
        check (notExact == 0, "no insert move dropped or late (" + juce::String (notExact) + ")");
        check (lockMisses == 0, "no missed chain lock (" + juce::String (lockMisses) + ")");
        const auto again = replay (songA, dir.getChildFile ("a-replay.wav"), setup, live.stream, blocks);
        const int diff = firstDifference (again, live.hash);
        check (diff < 0, diff < 0 ? juce::String ("INSERT MOVES REPLAY SAMPLE-IDENTICAL") : "replay differs from block " + juce::String (diff));
    }

    // ── B ────────────────────────────────────────────────────────────────────
    std::cout << "B. session clips: launches, stops and a release made while blocks render" << std::endl;
    {
        const Setup setup = [songA] (MainPluginProcessor& p)
        {
            for (int scene = 0; scene < 3; ++scene)
            {
                MainPluginProcessor::SessionClip clip;
                clip.name = "clip " + juce::String (scene);
                clip.path = songA.getFullPathName();
                clip.startBeat = 8.0 * scene;
                clip.lengthBeats = scene == 2 ? 2.0 : 4.0;
                clip.loop = scene != 1;
                check (p.setSessionClip (0, scene, clip), "clip " + juce::String (scene) + " set");
            }
        };
        const int blocks = 3000;
        LiveTake live;
        int launches = 0, stops = 0;
        {
            MainPluginProcessor p;
            prepare (p, songA, setup);
            live = runLive (p, dir.getChildFile ("b-live.wav"), blocks, [&] (int done)
            {
                const int r = random.nextInt (10);
                p.setSessionQuantumBeats (r < 5 ? 0 : 1);
                if (r < 7) { p.launchSessionClip (0, random.nextInt (3)); ++launches; }
                else if (r < 9) { p.stopSessionChannel (0); ++stops; }
                if (done > blocks - 200 && done < blocks - 150) p.launchSessionScene (1);
                std::this_thread::sleep_for (std::chrono::microseconds (2000 + random.nextInt (9000)));
            });
        }
        info (juce::String (launches) + " launches and " + juce::String (stops) + " stops; "
              + juce::String (count (live.stream, stemdeck::events::ParamId::sessionClipLaunch)) + " launch events captured");
        check (count (live.stream, stemdeck::events::ParamId::sessionClipLaunch) >= launches, "every launch is in the take");
        const auto again = replay (songA, dir.getChildFile ("b-replay.wav"), setup, live.stream, blocks);
        const int diff = firstDifference (again, live.hash);
        check (diff < 0, diff < 0 ? juce::String ("SESSION LAUNCHES REPLAY SAMPLE-IDENTICAL") : "replay differs from block " + juce::String (diff));
    }

    // ── C ────────────────────────────────────────────────────────────────────
    std::cout << "C. a song loaded into a playing channel mid-take is stamped where it is first heard" << std::endl;
    {
        for (int run = 0; run < 3; ++run)
        {
            MainPluginProcessor p;
            prepare (p, songA, {});
            std::vector<const void*> audioUsed (4000, nullptr), analysisUsed (4000, nullptr);
            bool asked = false;
            const auto live = runLive (p, dir.getChildFile ("c-live-" + juce::String (run) + ".wav"), 4000, [&] (int done)
            {
                if (! asked && done > 300 + run * 97) { p.loadDeckFileAsync (0, songB, false); asked = true; }
                std::this_thread::sleep_for (std::chrono::microseconds (random.nextInt (700)));
            },
            [&] (int b)
            {
                audioUsed[(size_t) b] = p.deckAt (0).getLoadedAudio().get();
                analysisUsed[(size_t) b] = p.deckAt (0).getRefinedAnalysis().get();
            });
            auto firstChange = [] (const std::vector<const void*>& v)
            {
                for (size_t b = 1; b < v.size(); ++b) if (v[b] != v[b - 1]) return (int) b;
                return -1;
            };
            int audioStamp = -1, analysisStamp = -1;
            for (const auto& e : live.stream)
                if (e.type == stemdeck::events::EventType::trackLoad && e.atSample > 0)
                {
                    if (e.trackLoad.analysisVersion == 0 && audioStamp < 0) audioStamp = (int) (e.atSample / kBlock);
                    if (e.trackLoad.analysisVersion != 0 && analysisStamp < 0) analysisStamp = (int) (e.atSample / kBlock);
                }
            const int heard = firstChange (audioUsed), gridFrom = firstChange (analysisUsed);
            check (heard > 0 && audioStamp == heard, "run " + juce::String (run) + ": new audio first played in block " + juce::String (heard)
                                                        + ", its trackLoad stamped at block " + juce::String (audioStamp));
            check (gridFrom > 0 && analysisStamp == gridFrom, "run " + juce::String (run) + ": its analysis first used in block " + juce::String (gridFrom)
                                                                 + ", its trackLoad stamped at block " + juce::String (analysisStamp));
        }
    }

    // ── D ────────────────────────────────────────────────────────────────────
    std::cout << "D. adding or removing a channel during a take is refused" << std::endl;
    {
        MainPluginProcessor p;
        prepare (p, songA, {});
        const int before = p.getNumChannels();
        bool tried = false, addRefused = false, removeRefused = false;
        juce::String addWhy, removeWhy;
        check (p.whyChannelCannotBeAdded().isEmpty(), "no reason given before the take (adding is allowed)");
        const auto live = runLive (p, dir.getChildFile ("d-live.wav"), 200, [&] (int done)
        {
            if (! tried && done > 50)
            {
                tried = true;
                addRefused = p.addChannel (ChannelType::input) < 0;
                removeRefused = ! p.removeChannel (p.getNumChannels() - 1);
                addWhy = p.whyChannelCannotBeAdded (ChannelType::input);
                removeWhy = p.whyChannelCannotBeRemoved (p.getNumChannels() - 1);
            }
        });
        check (tried && addRefused, "adding a channel mid-take is refused");
        check (tried && removeRefused, "removing a channel mid-take is refused");
        check (addWhy.contains ("take") && addWhy.contains ("Stop"), "the user is told why: \"" + addWhy + "\"");
        check (removeWhy.contains ("take") && removeWhy.contains ("Stop"), "the user is told why: \"" + removeWhy + "\"");
        check (p.getNumChannels() == before, "the channel list did not change");
        bool any = false;
        for (const auto& e : live.stream)
            any = any || e.type == stemdeck::events::EventType::channelAdd || e.type == stemdeck::events::EventType::channelRemove;
        check (! any, "no channel add or remove in the take's stream");
    }

    // ── E ────────────────────────────────────────────────────────────────────
    std::cout << "E. the app says why, in its status line, through its own add and remove paths" << std::endl;
    {
        MainPluginProcessor p;
        prepare (p, songA, {});
        std::unique_ptr<juce::AudioProcessorEditor> base (p.createEditor());
        auto* editor = dynamic_cast<MainPluginEditor*> (base.get());
        check (editor != nullptr, "editor opens");
        if (editor != nullptr)
        {
            editor->setSize (1280, 800);
            const int channels = p.getNumChannels();
            p.beginMasterRecording (dir.getChildFile ("e-live.wav"));
            int freeSlot = -1;
            for (int slot = 0; slot < MainPluginProcessor::numDecks && freeSlot < 0; ++slot)
            {
                bool used = false;
                for (int ch = 0; ch < p.getNumChannels(); ++ch) used = used || p.getChannelSlot (ch) == slot;
                if (! used) freeSlot = slot;
            }
            check (freeSlot >= 0, "a free channel slot to drop on");
            StemDeckArrangementTestAccess::dropOnChannelSlot (*editor, freeSlot, songB);
            const auto afterDrop = StemDeckArrangementTestAccess::status (*editor);
            check (p.getNumChannels() == channels, "a song dropped on an empty slot mid-take adds no channel");
            check (afterDrop == p.whyChannelCannotBeAdded(), "status line: \"" + afterDrop + "\"");
            StemDeckArrangementTestAccess::removeChannel (*editor, p.getNumChannels() - 1);
            const auto afterRemove = StemDeckArrangementTestAccess::status (*editor);
            check (p.getNumChannels() == channels, "removing mid-take removes nothing");
            check (afterRemove == p.whyChannelCannotBeRemoved (p.getNumChannels() - 1), "status line: \"" + afterRemove + "\"");
            p.stopMasterRecording (false);
        }
        base.reset();
    }

    dir.deleteRecursively();
    std::cout << (failures == 0 ? "EXACT_CAPTURE_OK" : "EXACT_CAPTURE_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
