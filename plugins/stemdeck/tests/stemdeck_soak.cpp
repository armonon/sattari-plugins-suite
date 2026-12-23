// Long-mix soak: a 65-minute performance on real songs, watched for leaks and drops.
//
//   StemDeckSoak <folder of songs> [minutes]      (default 65)
//   SOAK_REALTIME=1   pace the audio thread to the wall clock (a live set) instead of
//                     running it flat out with the recorders waiting for the disk
//   SOAK_AI=<n>       ask for AI stems on up to n songs (default 4; 0 for none)
//   SOAK_SETTLE=<s>   also read memory 5/15/30/60 s into each empty point (up to s)
//   SOAK_LEAK_MB=<n>  keep n MB more alive each cycle (to show R5 catches a leak)
//   SOAK_OUT=<dir>    where takes, stem caches and the CSV go (default: a temp folder,
//                     deleted at the end unless a rule failed)
//
// The performance, in cycles of 5 minutes of audio (13 cycles = 65 minutes):
//   * four track channels; at the start of each cycle a new song is loaded on each
//     (the folder in turn), three of them play, with sync and key lock
//   * a take runs for the whole cycle; stem prints are on every other take
//   * a built-in insert with 128 samples of latency is hosted on channel 1's vocal stem;
//     its gain moves every 3 s and it is bypassed and un-bypassed every 20 s
//   * a stem switch every 2 s, the crossfader every second, a loop and a seek in the
//     second half of each cycle
//   * mid-take, the fourth channel loads a song and plays it, and channel 2 is stopped,
//     cleared and loaded again
//   * between takes, an input channel is added and removed (refused during a take)
//   * AI stems are asked for on one new song per cycle, up to SOAK_AI
//   * after each take every channel is cleared: the "empty point", where memory,
//     threads and open files are compared across cycles
//
// Audio runs on its own thread under the host's callback lock, as AudioProcessorPlayer
// does; the moves come from the message thread, as from the UI.
//
// PASS RULES (written 2026-12-17, before the first run):
//   R1 Every sample the processor puts out is finite, and every take's master file has
//      sound in it (RMS above -60 dBFS).
//   R2 No recorder drops a block in any take.
//   R3 No captured move is dropped (getDroppedCaptureEventCount stays 0).
//   R4 No missed chain lock on the insert's chain.
//   R5 Memory at the empty points from cycle 4 on: the last is at most 80 MB above the
//      cycle-4 one, and the least-squares slope is at most 5 MB per cycle. Peak
//      footprint at any sample under 8 GB.
//      Changed 2026-12-19: the 80 MB and slope bounds are on LIVE memory (malloc bytes
//      in use plus mapped audio pages), not on the footprint. The footprint at an empty
//      point also counts freed blocks macOS malloc keeps dirty for reuse
//      (MALLOC_LARGE/SMALL "(empty)" in vmmap; malloc_zone_pressure_relief does not hand
//      them back). With live memory flat at 346-349 MB, that put the empty-point
//      footprint anywhere from 1.2 to 5.3 GB, in no order, and failed the slope by noise.
//      The footprint is still sampled once a second for the 8 GB peak, and reported.
//      The empty point is now read when no load, print or AI job is left, plus 15 s
//      (it was 1.5 s after the clear, while that work still held up to 1.6 GB).
//      SOAK_LEAK_MB=<n> keeps n MB more alive each cycle, to show the rule catches a leak.
//   R6 Threads at each empty point from cycle 4 on: at most 2 more than the most seen at
//      the empty points of cycles 1-3.
//   R7 Open files at each empty point from cycle 4 on: at most 2 more than the most seen
//      at the empty points of cycles 1-3.
//   R8 Every take writes a readable master file within one block of the take's length
//      and a readable event stream with moves in it.
//   R9 The run finishes: no crash, no hang (a step that waits more than 10 minutes fails).
//   Realtime mode adds nothing to these: deadline misses are reported, not graded,
//   because this Mac is shared with builds.
#include "MainPluginProcessor.h"
#include "EventStream.h"
#include "LargeAudioBuffer.h"
#include <malloc/malloc.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <mach/mach.h>
#include <libproc.h>
#include <unistd.h>
#include <atomic>
#include <cmath>
#include <iostream>
#include <thread>
#include <vector>

struct StemDeckAutoStemTestAccess
{
    static StemProvider& provider (MainPluginProcessor& processor) { return processor.stemProvider; }
    static int loadJobs (MainPluginProcessor& processor) { return processor.loadPool->getNumJobs() + processor.refinePool->getNumJobs(); }
    static int printJobs (MainPluginProcessor& processor) { return processor.stemPrintPool != nullptr ? processor.stemPrintPool->getNumJobs() : 0; }
};

namespace
{
using P = MainPluginProcessor;
constexpr double kRate = 48000.0;
constexpr int kBlock = 512;
constexpr double kCycleSeconds = 300.0;
constexpr int kChannels = 4;

int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void note (const juce::String& s) { std::cout << "  ..   " << s << std::endl; }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

// ── What the OS says about this process ─────────────────────────────────────
double footprintMb()
{
    task_vm_info_data_t info {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS) return -1.0;
    return (double) info.phys_footprint / (1024.0 * 1024.0);
}
// Live malloc bytes (in use) and what malloc holds from the system (allocated), all zones.
void mallocMb (double& inUse, double& held)
{
    malloc_statistics_t st {};
    malloc_zone_statistics (nullptr, &st);
    inUse = (double) st.size_in_use / (1024.0 * 1024.0);
    held = (double) st.size_allocated / (1024.0 * 1024.0);
}
double mappedMb() { return (double) stemdeck::largebuf::liveMappedBytes().load() / (1024.0 * 1024.0); }
int threadCount()
{
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads (mach_task_self(), &threads, &count) != KERN_SUCCESS) return -1;
    for (mach_msg_type_number_t i = 0; i < count; ++i) mach_port_deallocate (mach_task_self(), threads[i]);
    vm_deallocate (mach_task_self(), (vm_address_t) threads, count * sizeof (thread_t));
    return (int) count;
}
int openFileCount()
{
    const int bytes = proc_pidinfo (getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (bytes <= 0) return -1;
    std::vector<proc_fdinfo> fds ((size_t) bytes / sizeof (proc_fdinfo) + 32);
    const int got = proc_pidinfo (getpid(), PROC_PIDLISTFDS, 0, fds.data(), (int) (fds.size() * sizeof (proc_fdinfo)));
    return got <= 0 ? -1 : got / (int) sizeof (proc_fdinfo);
}

// ── The hosted insert: smoothed gain and a 128-sample delay, so it has latency,
// state and a parameter that the take's log must follow. ────────────────────────
class SoakInsert final : public juce::AudioProcessor
{
public:
    static constexpr int kLatency = 128;
    SoakInsert() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                    .withOutput ("Out", juce::AudioChannelSet::stereo()))
    {
        addParameter (gain = new juce::AudioParameterFloat (juce::ParameterID { "gain", 1 }, "Gain", 0.0f, 1.0f, 0.8f));
        setLatencySamples (kLatency);
    }
    const juce::String getName() const override { return "Soak insert"; }
    void prepareToPlay (double, int) override { for (auto& l : line) l.assign (kLatency, 0.0f); pos = 0; smoothed = gain->get(); }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override
    { return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainOutputChannelSet() == l.getMainInputChannelSet(); }
    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer&) override
    {
        const float target = gain->get();
        const int n = audio.getNumSamples();
        int p = pos;
        float g = smoothed;
        for (int i = 0; i < n; ++i)
        {
            g += (target - g) * 0.002f;
            for (int c = 0; c < juce::jmin (2, audio.getNumChannels()); ++c)
            {
                auto& l = line[(size_t) c];
                const float out = l[(size_t) p];
                l[(size_t) p] = audio.getSample (c, i);
                audio.setSample (c, i, out * g);
            }
            p = (p + 1) % kLatency;
        }
        pos = p;
        smoothed = g;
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
    void getStateInformation (juce::MemoryBlock& d) override { juce::MemoryOutputStream (d, false).writeFloat (gain->get()); }
    void setStateInformation (const void* d, int size) override
    { if (size >= 4) *gain = juce::MemoryInputStream (d, (size_t) size, false).readFloat(); }
private:
    juce::AudioParameterFloat* gain = nullptr;
    std::array<std::vector<float>, 2> line;
    int pos = 0;
    float smoothed = 0.8f;
};

struct Sample
{
    double audioMinutes = 0, wallSeconds = 0, footprint = 0, mallocInUse = 0, mallocHeld = 0, mapped = 0;
    int aiJobs = 0;
    int threads = 0, files = 0, recorderDrops = 0, captureDrops = 0, lockMisses = 0, deadlineMisses = 0;
    bool emptyPoint = false;
    int cycle = 0;
};

double slope (const std::vector<double>& y)
{
    const int n = (int) y.size();
    if (n < 2) return 0.0;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < n; ++i) { sx += i; sy += y[(size_t) i]; sxx += (double) i * i; sxy += i * y[(size_t) i]; }
    return (n * sxy - sx * sy) / (n * sxx - sx * sx);
}

double fileRmsDb (const juce::File& f, juce::int64& length)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    length = r != nullptr ? r->lengthInSamples : -1;
    if (r == nullptr || r->lengthInSamples <= 0) return -400.0;
    double sum = 0;
    juce::int64 count = 0;
    juce::AudioBuffer<float> b ((int) r->numChannels, 65536);
    for (juce::int64 at = 0; at < r->lengthInSamples; at += b.getNumSamples())
    {
        const int n = (int) juce::jmin ((juce::int64) b.getNumSamples(), r->lengthInSamples - at);
        r->read (&b, 0, n, at, true, true);
        for (int c = 0; c < b.getNumChannels(); ++c)
            for (int i = 0; i < n; ++i) { const double v = b.getSample (c, i); sum += v * v; }
        count += (juce::int64) n * b.getNumChannels();
    }
    return 10.0 * std::log10 (sum / (double) juce::jmax ((juce::int64) 1, count) + 1e-30);
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    if (argc < 2) { std::cerr << "usage: StemDeckSoak <folder of songs> [minutes]" << std::endl; return 2; }
    const juce::File songDir (juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]));
    const double minutes = argc > 2 ? juce::String (argv[2]).getDoubleValue() : 65.0;
    const bool realtime = juce::SystemStats::getEnvironmentVariable ("SOAK_REALTIME", {}) == "1";
    const int aiLimit = juce::SystemStats::getEnvironmentVariable ("SOAK_AI", "4").getIntValue();
    const int leakMb = juce::SystemStats::getEnvironmentVariable ("SOAK_LEAK_MB", "0").getIntValue();
    std::vector<std::vector<char>> leaked;   // SOAK_LEAK_MB: a deliberate leak, to test R5
    const double settleSeconds = juce::SystemStats::getEnvironmentVariable ("SOAK_SETTLE", "0").getDoubleValue();
    const auto outEnv = juce::SystemStats::getEnvironmentVariable ("SOAK_OUT", {});
    const juce::File out = outEnv.isNotEmpty() ? juce::File (outEnv)
                         : juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-soak", {}, false);
    out.createDirectory();

    juce::Array<juce::File> songs;
    songDir.findChildFiles (songs, juce::File::findFiles, false, "*.mp3;*.wav;*.flac;*.aiff");
    songs.sort();
    if (songs.size() < kChannels) { std::cerr << "need at least " << kChannels << " songs in " << songDir.getFullPathName() << std::endl; return 2; }
    const int cycles = juce::jmax (1, juce::roundToInt (minutes * 60.0 / kCycleSeconds));
    std::cout << "--- StemDeck soak: " << cycles << " cycles of " << kCycleSeconds / 60.0 << " min, "
              << songs.size() << " songs from " << songDir.getFullPathName() << ", "
              << (realtime ? "paced to the wall clock" : "offline (as fast as it goes)") << ", AI stems on up to "
              << aiLimit << " songs" << std::endl;

    std::vector<Sample> samples;
    const auto began = juce::Time::getMillisecondCounterHiRes();
    double peakFootprint = 0;
    bool timedOut = false;
    int takesChecked = 0;
    {
        P p;
        p.setPlayConfigDetails (2, 2, kRate, kBlock);
        p.prepareToPlay (kRate, kBlock);
        p.setNonRealtime (! realtime);
        StemDeckAutoStemTestAccess::provider (p).setCacheRoot (out.getChildFile ("stem-cache"));

        auto set = [&p] (const juce::String& id, float v)
        {
            auto* q = p.parameters().getParameter (id);
            if (q == nullptr) { std::cout << "no parameter " << id << std::endl; std::exit (2); }
            q->setValueNotifyingHost (q->convertTo0to1 (v));
        };
        const char* deckNames[kChannels] { "deckA", "deckB", "deckC", "deckD" };

        while (p.getNumChannels() < kChannels && p.addChannel (ChannelType::trackDeck) >= 0) {}
        int trackChannels = 0;
        for (int c = 0; c < p.getNumChannels(); ++c) if (p.getChannelType (c) == ChannelType::trackDeck) ++trackChannels;
        check (trackChannels >= kChannels, "four track channels (" + juce::String (trackChannels) + ")");

        const int insertChain = (int) HostGraph::stemChain (0, 3);   // channel 1's vocal stem
        check (p.addBuiltInChainProcessor (insertChain, [] { return std::make_unique<SoakInsert>(); }),
               "a 128-sample insert is hosted on channel 1's vocal stem");

        // The audio thread. It holds the callback lock while it renders, as a host does.
        std::atomic<juce::int64> clock { 0 }, allowUntil { 0 };
        std::atomic<bool> running { true }, nonFinite { false };
        std::atomic<float> blockPeak { 0.0f };
        std::thread audio ([&]
        {
            juce::AudioBuffer<float> buffer (2, kBlock);
            juce::MidiBuffer midi;
            const auto start = juce::Time::getMillisecondCounterHiRes();
            while (running.load())
            {
                if (clock.load() >= allowUntil.load()) { std::this_thread::sleep_for (std::chrono::microseconds (200)); continue; }
                if (realtime)
                {
                    const double due = start + (double) clock.load() / kRate * 1000.0;
                    const double now = juce::Time::getMillisecondCounterHiRes();
                    if (now < due) { std::this_thread::sleep_for (std::chrono::microseconds ((int) juce::jmin (2000.0, (due - now) * 1000.0))); continue; }
                }
                buffer.clear();
                midi.clear();
                {
                    const juce::ScopedLock host (p.getCallbackLock());
                    p.processBlock (buffer, midi);
                }
                float peak = 0.0f;
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < kBlock; ++i)
                    {
                        const float v = buffer.getSample (c, i);
                        if (! std::isfinite (v)) nonFinite.store (true);
                        peak = juce::jmax (peak, std::abs (v));
                    }
                if (peak > blockPeak.load()) blockPeak.store (peak);
                clock.fetch_add (kBlock);
            }
        });

        // The footprint once a second from its own thread, for the peak (the message
        // thread is busy in waits for long stretches).
        std::atomic<bool> watching { true };
        std::atomic<double> watchedPeak { 0.0 };
        std::thread watcher ([&]
        {
            while (watching.load())
            {
                const double f = footprintMb();
                if (f > watchedPeak.load()) watchedPeak.store (f);
                std::this_thread::sleep_for (std::chrono::seconds (1));
            }
        });
        std::vector<juce::File> aiSongs;
        auto sampleNow = [&] (int cycle, bool empty)
        {
            Sample s;
            s.audioMinutes = (double) clock.load() / kRate / 60.0;
            s.wallSeconds = (juce::Time::getMillisecondCounterHiRes() - began) / 1000.0;
            s.footprint = footprintMb();
            mallocMb (s.mallocInUse, s.mallocHeld);
            s.mapped = mappedMb();
            for (const auto& f : aiSongs)
            {
                const auto st = StemDeckAutoStemTestAccess::provider (p).getStatusForSource (f);
                s.aiJobs += (st.jobRunning || st.jobQueued) ? 1 : 0;
            }
            s.threads = threadCount();
            s.files = openFileCount();
            s.recorderDrops = p.getRecorderDroppedBlockCount();
            s.captureDrops = p.getDroppedCaptureEventCount();
            s.lockMisses = p.getChainLockMisses (insertChain);
            s.deadlineMisses = p.getAudioDeadlineMissCount();
            s.emptyPoint = empty;
            s.cycle = cycle;
            peakFootprint = juce::jmax (peakFootprint, s.footprint);
            samples.push_back (s);
            return s;
        };

        // Run the audio to `seconds` into the cycle (offline: exactly; realtime: wait).
        juce::int64 cycleStart = 0;
        juce::int64 nextSample = (juce::int64) (30.0 * kRate);   // a sample every 30 s of audio
        auto runTo = [&] (double seconds)
        {
            const auto target = cycleStart + (juce::int64) (seconds * kRate);
            allowUntil.store (realtime ? std::numeric_limits<juce::int64>::max() : target);
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + 600000.0;
            while (clock.load() < target)
            {
                pump (2);
                if (clock.load() >= nextSample) { sampleNow (-1, false); nextSample += (juce::int64) (30.0 * kRate); }
                if (juce::Time::getMillisecondCounterHiRes() > deadline) { timedOut = true; return false; }
            }
            return true;
        };
        // Let the audio run on while the message thread waits for something.
        auto waitFor = [&] (const std::function<bool()>& done, double ms)
        {
            if (! realtime) allowUntil.store (std::numeric_limits<juce::int64>::max());
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + ms;
            while (! done() && juce::Time::getMillisecondCounterHiRes() < deadline) pump (5);
            if (! realtime) allowUntil.store (clock.load());
            return done();
        };
        // While the message thread waits (loads, the end of a take), audio keeps coming,
        // but in offline mode it is parked so the cycle's clock stays where the script is.
        auto waitParked = [&] (const std::function<bool()>& done, double ms)
        {
            if (! realtime) allowUntil.store (clock.load());
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + ms;
            while (! done() && juce::Time::getMillisecondCounterHiRes() < deadline) pump (5);
            return done();
        };

        int nextSong = 0, aiAsked = 0;
        juce::Random random (20261217);
        auto loadInto = [&] (int deck)
        {
            const auto song = songs[nextSong++ % songs.size()];
            p.loadDeckFileAsync (deck, song, true);
            const bool ok = waitParked ([&] { return p.getDeckPath (deck) == song.getFullPathName() && p.getDeckLoadedAudio (deck) != nullptr; }, 600000.0);
            if (! ok) { timedOut = true; check (false, "channel " + juce::String (deck + 1) + " loads " + song.getFileName()); }
            return ok;
        };
        auto play = [&] (int deck, bool on)
        {
            set (juce::String (deckNames[deck]) + "Play", on ? 1.0f : 0.0f);
        };

        set ("hostSync", 0.0f); set ("beatSync", 1.0f); set ("masterBpm", 124.0f); set ("crossfader", 0.5f);
        p.setStemPrintingEnabled (false);
        allowUntil.store ((juce::int64) (0.5 * kRate));
        waitParked ([&] { return clock.load() >= (juce::int64) (0.5 * kRate); }, 10000.0);
        sampleNow (0, true);
        note ("start: " + juce::String (samples.back().footprint, 0) + " MB, " + juce::String (samples.back().threads)
              + " threads, " + juce::String (samples.back().files) + " open files");

        for (int cycle = 1; cycle <= cycles && ! timedOut; ++cycle)
        {
            cycleStart = clock.load();
            // Between takes: add and remove an input channel.
            const int added = p.addChannel (ChannelType::input);
            if (added >= 0) p.removeChannel (added);
            // A new song on every channel; three play.
            for (int d = 0; d < kChannels && ! timedOut; ++d) loadInto (d);
            if (timedOut) break;
            for (int d = 0; d < kChannels; ++d)
            {
                const juce::String n (deckNames[d]);
                set (n + "Fader", 1.0f); set (n + "Sync", 1.0f); set (n + "KeyLock", random.nextBool() ? 1.0f : 0.0f);
            }
            if (aiAsked < aiLimit)
            {
                aiSongs.push_back (juce::File (p.getDeckPath (cycle % kChannels)));
                p.requestDeckAiStemsAsync (cycle % kChannels);
                ++aiAsked;
            }
            for (int d = 0; d < 3; ++d) play (d, true);

            const auto takeDir = out.getChildFile ("take-" + juce::String (cycle));
            takeDir.createDirectory();
            p.setStemPrintingEnabled (cycle % 2 == 0);
            const auto takeFile = takeDir.getChildFile ("take.wav");
            if (! p.beginMasterRecording (takeFile)) { check (false, "take " + juce::String (cycle) + " starts"); break; }
            const auto takeStart = clock.load();
            check (p.addChannel (ChannelType::input) < 0, "cycle " + juce::String (cycle) + ": adding a channel is refused during a take");

            bool bypassed = false;
            int loopsSet = 0;
            for (double t = 1.0; t < kCycleSeconds && ! timedOut; t += 1.0)
            {
                if (! runTo (t)) break;
                const int whole = (int) t;
                set ("crossfader", 0.5f + 0.45f * (float) std::sin (t * 0.21));
                if (whole % 2 == 0) p.setStemMutedDispatched (random.nextInt (3), random.nextInt (4), random.nextBool());
                if (whole % 3 == 0) p.setInsertParameterDispatched (insertChain, 0, 0, 0, 0.3f + 0.6f * random.nextFloat());
                if (whole % 20 == 0) { bypassed = ! bypassed; p.setInsertBypassDispatched (insertChain, 0, bypassed); }
                if (whole == 90) loadInto (3);
                if (whole == 100) play (3, true);
                if (whole == 150) { play (1, false); p.clearDeck (1); }
                if (whole == 160) { loadInto (1); play (1, true); }
                if (whole == 200) { const double at = 30.0 + random.nextDouble() * 60.0; p.setDeckLoopSeconds (0, at, at + 4.0); p.setDeckLoopActive (0, true); ++loopsSet; }
                if (whole == 216) p.setDeckLoopActive (0, false);
                if (whole == 240) p.seekDeckSeconds (2, 20.0 + random.nextDouble() * 60.0);
            }
            if (timedOut) break;
            const auto takeEnd = clock.load();
            // The stop waits for the master's tail, which needs callbacks: let audio run.
            if (! realtime) allowUntil.store (std::numeric_limits<juce::int64>::max());
            const auto master = p.stopMasterRecording();
            const auto stream = p.getLastIntentStreamFile();
            if (! realtime) allowUntil.store (clock.load());
            if (cycle % 2 == 0)
            {
                waitParked ([&] { const auto* s = p.getStemPrintStatus (master); return s == nullptr || s->state != P::StemPrintState::printing; }, 600000.0);
                const auto* s = p.getStemPrintStatus (master);
                note ("take " + juce::String (cycle) + " stem prints: " + (s == nullptr ? juce::String ("none")
                      : s->state == P::StemPrintState::ready ? juce::String ("ready") : "failed: " + s->message));
            }
            // R8, R1 for the take.
            juce::int64 length = -1;
            const double rms = fileRmsDb (master, length);
            const auto expected = takeEnd - takeStart;
            check (length >= 0 && std::abs ((double) (length - expected)) <= kBlock + 1,
                   "take " + juce::String (cycle) + ": master file " + juce::String (length) + " samples for a take of "
                       + juce::String (expected));
            check (rms > -60.0, "take " + juce::String (cycle) + ": master has sound (" + juce::String (rms, 1) + " dBFS RMS)");
            stemdeck::events::Header header;
            std::vector<stemdeck::events::Event> events;
            const bool readable = stemdeck::events::Reader::read (stream, header, events) == stemdeck::events::LoadResult::ok;
            check (readable && events.size() > 100, "take " + juce::String (cycle) + ": event stream readable, "
                                                         + juce::String ((int) events.size()) + " events");
            ++takesChecked;

            // The empty point: every channel stopped and cleared.
            for (int d = 0; d < kChannels; ++d) { play (d, false); p.clearDeck (d); }
            p.setDeckLoopActive (0, false);
            allowUntil.store (clock.load() + (juce::int64) (2.0 * kRate));
            waitParked ([&] { return false; }, realtime ? 2000.0 : 1500.0);
            allowUntil.store (clock.load());
            p.cancelStemPrints();
            takeDir.deleteRecursively();
            if (leakMb > 0) leaked.emplace_back ((size_t) leakMb << 20, (char) 1);
            // SOAK_SETTLE=<s>: sample the empty point again after waiting, to tell memory
            // still being let go (jobs finishing, lazy frees) from memory that stays.
            double waited = 0.0;
            for (const double wait : { 5.0, 15.0, 30.0, 60.0 })
            {
                if (wait > settleSeconds) break;
                waitParked ([&] { return false; }, (wait - waited) * 1000.0);
                waited = wait;
                const auto settled = sampleNow (-2 - cycle, false);
                note ("  cycle " + juce::String (cycle) + " empty + " + juce::String (wait, 0) + " s: " + juce::String (settled.footprint, 0)
                      + " MB footprint, malloc " + juce::String (settled.mallocInUse, 0) + " in use / " + juce::String (settled.mallocHeld, 0)
                      + " held, mapped " + juce::String (settled.mapped, 0) + " MB, AI jobs " + juce::String (settled.aiJobs)
                      + ", load jobs " + juce::String (StemDeckAutoStemTestAccess::loadJobs (p))
                      + ", print jobs " + juce::String (StemDeckAutoStemTestAccess::printJobs (p)));
            }
            // The empty point is read once the work the take started has ended (loads,
            // analysis, prints, AI jobs), plus 15 s. Read 1.5 s after the clear, it caught
            // that work still holding up to 1.6 GB live (a decoded song, the neural pass,
            // a cancelled print unwinding); by +15 s it was always back near 345 MB.
            const auto idleFrom = juce::Time::getMillisecondCounterHiRes();
            waitParked ([&]
            {
                if (StemDeckAutoStemTestAccess::loadJobs (p) > 0 || StemDeckAutoStemTestAccess::printJobs (p) > 0) return false;
                for (const auto& f : aiSongs)
                {
                    const auto st = StemDeckAutoStemTestAccess::provider (p).getStatusForSource (f);
                    if (st.jobRunning || st.jobQueued) return false;
                }
                return true;
            }, 120000.0);
            waitParked ([&] { return false; }, 15000.0);
            const auto s = sampleNow (cycle, true);
            note ("  empty point read " + juce::String ((juce::Time::getMillisecondCounterHiRes() - idleFrom) / 1000.0, 1)
                  + " s after the clear");
            note ("cycle " + juce::String (cycle) + " done at " + juce::String (s.audioMinutes, 1) + " audio min, "
                  + juce::String (s.wallSeconds / 60.0, 1) + " wall min: " + juce::String (s.footprint, 0) + " MB, "
                  + juce::String (s.threads) + " threads, " + juce::String (s.files) + " files, drops "
                  + juce::String (s.recorderDrops) + "/" + juce::String (s.captureDrops) + ", lock misses "
                  + juce::String (s.lockMisses) + ", deadline misses " + juce::String (s.deadlineMisses)
                  + ", AI stems asked " + juce::String (aiAsked) + "; malloc " + juce::String (s.mallocInUse, 0) + " in use / "
                  + juce::String (s.mallocHeld, 0) + " held, mapped " + juce::String (s.mapped, 0) + " MB, AI jobs " + juce::String (s.aiJobs));
        }

        running.store (false);
        audio.join();
        watching.store (false);
        watcher.join();
        peakFootprint = juce::jmax (peakFootprint, watchedPeak.load());
        check (! nonFinite.load(), "R1 every sample put out was finite");
        note ("loudest block peak " + juce::String (blockPeak.load(), 3));
    }

    // ── Grade ─────────────────────────────────────────────────────────────────
    std::vector<Sample> empty;
    for (const auto& s : samples) if (s.emptyPoint && s.cycle > 0) empty.push_back (s);
    check (! timedOut, "R9 no step waited more than 10 minutes");
    check (takesChecked == cycles, "R9 every cycle finished (" + juce::String (takesChecked) + " of " + juce::String (cycles) + ")");
    const auto& last = samples.back();
    check (last.recorderDrops == 0, "R2 recorders dropped " + juce::String (last.recorderDrops) + " blocks");
    check (last.captureDrops == 0, "R3 captured moves dropped: " + juce::String (last.captureDrops));
    check (last.lockMisses == 0, "R4 missed chain locks on the insert's chain: " + juce::String (last.lockMisses));
    check (peakFootprint < 8192.0, "R5 peak footprint " + juce::String (peakFootprint, 0) + " MB (under 8192)");
    if (empty.size() >= 4)
    {
        std::vector<double> mem, foot;
        int warmThreads = 0, warmFiles = 0;
        for (const auto& s : empty)
            if (s.cycle <= 3) { warmThreads = juce::jmax (warmThreads, s.threads); warmFiles = juce::jmax (warmFiles, s.files); }
            else { mem.push_back (s.mallocInUse + s.mapped); foot.push_back (s.footprint); }
        if (! mem.empty())
        {
            juce::String footText;
            for (const auto f : foot) footText << juce::String (f, 0) << " ";
            note ("footprint at the empty points from cycle 4 (reported, not graded): " + footText.trim() + " MB, slope "
                  + juce::String (slope (foot), 1) + " MB per cycle");
            check (mem.back() - mem.front() <= 80.0, "R5 live memory at the empty points, cycle 4 to the last: "
                       + juce::String (mem.front(), 0) + " -> " + juce::String (mem.back(), 0) + " MB (at most +80)");
            check (slope (mem) <= 5.0, "R5 live memory slope " + juce::String (slope (mem), 2) + " MB per cycle (at most 5)");
        }
        int worstThreads = 0, worstFiles = 0;
        for (const auto& s : empty)
            if (s.cycle > 3) { worstThreads = juce::jmax (worstThreads, s.threads); worstFiles = juce::jmax (worstFiles, s.files); }
        check (worstThreads <= warmThreads + 2, "R6 threads at the empty points: at most " + juce::String (worstThreads)
                                                    + " after cycle 3, " + juce::String (warmThreads) + " before");
        check (worstFiles <= warmFiles + 2, "R7 open files at the empty points: at most " + juce::String (worstFiles)
                                                + " after cycle 3, " + juce::String (warmFiles) + " before");
    }
    else
        note ("fewer than 4 cycles: R5-R7 need cycle 4 and later, not graded");

    juce::String csv ("audio_min,wall_s,footprint_mb,threads,open_files,recorder_drops,capture_drops,lock_misses,deadline_misses,empty_point,cycle,malloc_in_use_mb,malloc_held_mb,mapped_mb,ai_jobs\n");
    for (const auto& s : samples)
        csv << juce::String (s.audioMinutes, 3) << "," << juce::String (s.wallSeconds, 1) << "," << juce::String (s.footprint, 1) << ","
            << s.threads << "," << s.files << "," << s.recorderDrops << "," << s.captureDrops << "," << s.lockMisses << ","
            << s.deadlineMisses << "," << (s.emptyPoint ? 1 : 0) << "," << s.cycle << "," << juce::String (s.mallocInUse, 1) << ","
            << juce::String (s.mallocHeld, 1) << "," << juce::String (s.mapped, 1) << "," << s.aiJobs << "\n";
    const auto csvFile = out.getSiblingFile (out.getFileName() + ".csv");
    csvFile.replaceWithText (csv);
    note ("samples: " + csvFile.getFullPathName() + ", wall time " + juce::String ((juce::Time::getMillisecondCounterHiRes() - began) / 60000.0, 1) + " min");
    if (failures == 0) out.deleteRecursively();
    else note ("kept for a look: " + out.getFullPathName());
    std::cout << (failures == 0 ? "SOAK_OK" : "SOAK_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
