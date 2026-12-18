// The master leaves late: plug-ins on the master chain plus the limiter's lookahead.
// This checks that (1) the recorded master file still lines up with the channel
// files, with a 300-sample latency insert on the master, both when the audio callback
// runs on its own thread (the tail is recorded live) and when the test drives it
// (the fallback), and (2) the headphone cue is held back by the same amount, so a
// cued channel is in time with the same channel on the master, for an input
// channel's post-chain tap and a track's pre-fader tap with channel compensation.
// Generated test signals only.

#include "MainPluginProcessor.h"

#include <atomic>
#include <cmath>
#include <iostream>
#include <thread>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;

// A pure delay that reports exactly its delay.
class PureDelay final : public juce::AudioProcessor
{
public:
    static constexpr int kLatency = 300;
    PureDelay() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                    .withOutput ("Out", juce::AudioChannelSet::stereo()))
    { setLatencySamples (kLatency); }
    const juce::String getName() const override { return "Pure delay"; }
    void prepareToPlay (double, int) override { for (auto& l : line) l.assign (kLatency, 0.0f); pos = 0; }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override
    { return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainOutputChannelSet() == l.getMainInputChannelSet(); }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            for (int c = 0; c < 2; ++c)
            {
                auto* s = b.getWritePointer (c);
                const float out = line[(size_t) c][(size_t) pos];
                line[(size_t) c][(size_t) pos] = s[i];
                s[i] = out;
            }
            pos = (pos + 1) % kLatency;
        }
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
    std::array<std::vector<float>, 2> line;
    int pos = 0;
};

// Broadband, so a correlation has one sharp peak. Well below the ceiling.
float signalAt (juce::int64 i, int c)
{
    const double t = (double) i;
    juce::uint32 h = (juce::uint32) (i * 2654435761u) ^ (juce::uint32) (c * 40503u);
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    const double noise = ((double) (h & 0xffff) / 65535.0 - 0.5);
    return (float) (0.12 * noise + 0.08 * std::sin (0.013 * t + c) + 0.05 * std::sin (0.0021 * t));
}

juce::AudioBuffer<float> readAll (const juce::File& f)
{
    juce::AudioFormatManager m; m.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (m.createReaderFor (f));
    juce::AudioBuffer<float> b;
    if (r != nullptr) { b.setSize (2, (int) r->lengthInSamples); r->read (&b, 0, b.getNumSamples(), 0, true, true); }
    return b;
}

// Lag of b against a (b[i + lag] ~ a[i]) with the highest normalised correlation,
// over [from, to) of a, channel 0.
std::pair<int, double> bestLag (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b,
                                int from, int to, int maxLag)
{
    int lag = 0; double best = -2.0;
    for (int d = -maxLag; d <= maxLag; ++d)
    {
        double xy = 0, xx = 0, yy = 0;
        for (int i = from; i < to; ++i)
        {
            const int j = i + d;
            if (j < 0 || j >= b.getNumSamples() || i >= a.getNumSamples()) continue;
            const double p = a.getSample (0, i), q = b.getSample (0, j);
            xy += p * q; xx += p * p; yy += q * q;
        }
        if (xx > 0 && yy > 0)
            if (const double c = xy / std::sqrt (xx * yy); c > best) { best = c; lag = d; }
    }
    return { lag, best };
}

// What is left of b after the best gain at lag 0, against a, in dB, over [from, to).
double residualDb (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int from, int to)
{
    double ab = 0, aa = 0;
    for (int c = 0; c < 2; ++c)
        for (int i = from; i < to; ++i) { ab += (double) a.getSample (c, i) * b.getSample (c, i); aa += (double) a.getSample (c, i) * a.getSample (c, i); }
    const double g = aa > 0 ? ab / aa : 1.0;
    double e = 0, r = 0;
    for (int c = 0; c < 2; ++c)
        for (int i = from; i < to; ++i)
        {
            const double d = (double) b.getSample (c, i) - g * a.getSample (c, i);
            e += d * d; r += (double) b.getSample (c, i) * b.getSample (c, i);
        }
    return 10.0 * std::log10 ((e + 1e-30) / (r + 1e-30));
}

// An input channel monitored to the master, recorded, with or without a latency insert
// on the master, driven from this thread or from an audio thread of its own.
void masterFileCase (const juce::File& dir, bool masterInsert, bool ownAudioThread, int stallMs = 0)
{
    const juce::String name = juce::String (masterInsert ? "300-sample insert on the master" : "no master insert")
                            + (ownAudioThread ? ", audio on its own thread" : ", audio driven by the test")
                            + (stallMs > 0 ? ", the audio thread stalls " + juce::String (stallMs) + " ms at the stop (a busy Mac)" : juce::String());
    std::cout << name << std::endl;
    MainPluginProcessor p;
    p.setPlayConfigDetails (2, 2, kRate, kBlock);
    p.prepareToPlay (kRate, kBlock);
    // The blocks come faster than real time. The recorders must wait for the disk, or they
    // drop blocks (written as silence) and this measures the disk, not the alignment.
    p.setNonRealtime (true);
    const int index = p.addChannel (ChannelType::input);
    const int slot = p.getChannelSlot (index);
    check (index >= 0 && slot >= 0, "an input channel is added");
    p.setInputSourceDispatched (index, 0);
    p.setInputMonitorDispatched (index, true);
    p.setInputArmedDispatched (index, true);   // an unarmed input records silence
    if (masterInsert)
        check (p.addBuiltInChainProcessor ((int) HostGraph::Chain::master, [] { return std::make_unique<PureDelay>(); }),
               "a latency insert is hosted on the master");
    const int delay = p.getMasterOutputDelaySamples();
    check (delay == p.getMasterLimiterLatency() + (masterInsert ? PureDelay::kLatency : 0),
           "the master delay is the insert plus the limiter: " + juce::String (delay) + " samples");
    check (p.getLatencySamples() >= delay, "the host is told about it");

    std::atomic<juce::int64> clock { 0 };
    std::atomic<bool> running { true };
    juce::MidiBuffer midi;
    auto runBlock = [&p, &clock] (juce::MidiBuffer& m)
    {
        juce::AudioBuffer<float> device (2, kBlock);
        const auto at = clock.load();
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < kBlock; ++i) device.setSample (c, i, signalAt (at + i, 0));
        m.clear();
        // Every JUCE host (AudioProcessorPlayer, the AU and VST3 wrappers) holds the
        // callback lock around processBlock, and stopMasterRecording relies on it to
        // keep an in-flight block apart from the stop. MA_HOST_LOCK=0 drops it, to show
        // what happens without (the stop then races a block, and the tail is wrong).
        static const bool hostLock = juce::SystemStats::getEnvironmentVariable ("MA_HOST_LOCK", "1") != "0";
        if (hostLock)
        {
            const juce::ScopedLock sl (p.getCallbackLock());
            p.processBlock (device, m);
        }
        else
            p.processBlock (device, m);
        clock.fetch_add (kBlock);
    };
    for (int b = 0; b < 40; ++b) runBlock (midi);

    const auto take = dir.getNonexistentChildFile (juce::String (masterInsert ? "insert" : "plain") + (ownAudioThread ? "-thread" : "-test")
                                                       + (stallMs > 0 ? "-stall" : ""), ".wav", false);
    juce::File masterFile, channelFile;
    if (ownAudioThread)
    {
        std::atomic<bool> stall { false };
        std::thread audio ([&]
        {
            juce::MidiBuffer m;
            while (running.load())
            {
                if (stall.exchange (false)) std::this_thread::sleep_for (std::chrono::milliseconds (stallMs));
                runBlock (m);
                std::this_thread::sleep_for (std::chrono::microseconds (500));
            }
        });
        const auto waitBlocks = [&] (juce::int64 blocks)
        {
            const auto target = clock.load() + blocks * kBlock;
            while (clock.load() < target) std::this_thread::sleep_for (std::chrono::milliseconds (1));
        };
        waitBlocks (4);
        check (p.beginMasterRecording (take), "recording starts");
        waitBlocks (600);
        if (stallMs > 0) stall = true;
        masterFile = p.stopMasterRecording();
        // If the tail had to be written by the fallback, the audio thread did not run
        // within the stop's wait: say so, rather than report a misaligned master.
        check (p.getLastMasterTailFallback() == 0,
               "the take's tail (" + juce::String (p.getLastMasterTailToCome()) + " samples) came from the audio thread"
                   + (p.getLastMasterTailFallback() > 0
                          ? " - " + juce::String (p.getLastMasterTailFallback()) + " were written by the fallback: the audio thread "
                                "did not run for over a second after the stop (a stalled callback, e.g. a very busy Mac)"
                          : juce::String()));
        waitBlocks (4);
        running.store (false);
        audio.join();
    }
    else
    {
        check (p.beginMasterRecording (take), "recording starts");
        for (int b = 0; b < 600; ++b) runBlock (midi);
        masterFile = p.stopMasterRecording();
    }
    check (p.getRecorderDroppedBlockCount() == 0, "the recorders dropped nothing (" + juce::String (p.getRecorderDroppedBlockCount()) + " blocks)");
    channelFile = p.getLastDeckPrintedRecordingFile (slot);
    const auto master = readAll (masterFile), channel = readAll (channelFile);
    check (master.getNumSamples() > 0 && channel.getNumSamples() > 0, "both files were written");
    std::cout << "  ..   master peak " << master.getMagnitude (0, master.getNumSamples()) << ", channel peak "
              << channel.getMagnitude (0, channel.getNumSamples()) << " (" << channelFile.getFileName() << ")" << std::endl;
    if (master.getNumSamples() == 0 || channel.getNumSamples() == 0) return;
    check (master.getNumSamples() == channel.getNumSamples(),
           "the master file is as long as the channel file (" + juce::String (master.getNumSamples()) + " / "
               + juce::String (channel.getNumSamples()) + ", the take ran " + juce::String (p.getRecordedSamples()) + " samples)");
    {
        int first = -1;
        const int m = juce::jmin (master.getNumSamples(), channel.getNumSamples());
        for (int i = 0; i < m && first < 0; ++i)
            for (int c = 0; c < 2; ++c)
                if (std::abs (master.getSample (c, i) - channel.getSample (c, i)) > 1.0e-4f) { first = i; break; }
        if (first >= 0)
            std::cout << "  ..   the files first differ at sample " << first << " of " << m << " (" << (m - first) << " from the end)" << std::endl;
    }

    const int n = juce::jmin (master.getNumSamples(), channel.getNumSamples());
    const auto [lag, corr] = bestLag (channel, master, 2000, n - 2000, 1500);
    check (lag == 0 && corr > 0.999, "the master lines up with the channel file: best lag " + juce::String (lag)
                                         + " samples, correlation " + juce::String (corr, 5));
    // The whole file, last samples included. Recorded live, the tail is the take's
    // own end. Driven by the test, the limiter's held samples are exact and what
    // the master insert still held is written as silence (said in the header).
    const int lostToInsert = (masterInsert && ! ownAudioThread) ? PureDelay::kLatency : 0;
    const double body = residualDb (channel, master, 0, n - lostToInsert);
    check (body < -90.0, "master against the channel file, first sample to "
                             + juce::String (lostToInsert > 0 ? "the insert's held tail" : "the last") + ": "
                             + juce::String (body, 1) + " dB left over");
    if (lostToInsert > 0)
        check (master.getMagnitude (n - lostToInsert, lostToInsert) == 0.0f,
               "with no callback after the stop, what the insert held is silence");
}

// The cue against the master output, block by block, for one channel.
void cueCase (bool trackDeck, const juce::File& dir)
{
    std::cout << (trackDeck ? "cue: a track's pre-fader tap, with compensation from another channel's insert"
                            : "cue: an input channel's post-chain tap") << std::endl;
    MainPluginProcessor p;
    auto layout = p.getBusesLayout();
    layout.inputBuses.set (0, juce::AudioChannelSet::stereo());
    layout.outputBuses.set (0, juce::AudioChannelSet::stereo());
    layout.outputBuses.set (1, juce::AudioChannelSet::stereo());
    check (p.setBusesLayout (layout), "a stereo cue bus is enabled");
    p.prepareToPlay (kRate, kBlock);
    check (p.hasDedicatedCueOutput(), "the processor sees the cue bus");
    check (p.addBuiltInChainProcessor ((int) HostGraph::Chain::master, [] { return std::make_unique<PureDelay>(); }),
           "a latency insert is hosted on the master");

    int index = -1;
    if (trackDeck)
    {
        // A generated track on channel 1, an insert on channel 2's chain: channel 1
        // is held back by 300 samples of compensation before it reaches the master.
        while (p.getNumChannels() < 2) p.addChannel();
        index = 0;
        const auto wav = dir.getChildFile ("cue-track.wav");
        {
            const int len = (int) (kRate * 20);
            juce::AudioBuffer<float> b (2, len);
            for (int c = 0; c < 2; ++c) for (int i = 0; i < len; ++i) b.setSample (c, i, signalAt (i, c));
            std::unique_ptr<juce::OutputStream> os (wav.createOutputStream());
            juce::WavAudioFormat fmt;
            auto w = fmt.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (kRate).withNumChannels (2).withBitsPerSample (24));
            check (w != nullptr && w->writeFromAudioSampleBuffer (b, 0, len), "a generated track is written");
        }
        p.loadDeckFileAsync (0, wav, {});
        for (int i = 0; i < 500 && p.getDeckPath (0) != wav.getFullPathName(); ++i)
            juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        check (p.getDeckPath (0) == wav.getFullPathName(), "the track is loaded");
        check (p.addBuiltInChainProcessor ((int) HostGraph::Chain::deckB, [] { return std::make_unique<PureDelay>(); }),
               "a latency insert is hosted on channel 2");
        auto set = [&p] (const juce::String& id, float v)
        { if (auto* q = p.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        set ("beatSync", 0.0f); set ("hostSync", 0.0f); set ("deckAKeyLock", 0.0f); set ("deckASync", 0.0f);
        set ("deckAPlay", 1.0f);
    }
    else
    {
        index = p.addChannel (ChannelType::input);
        p.setInputSourceDispatched (index, 0);
        p.setInputMonitorDispatched (index, true);
    }
    p.setChannelCueEnabled (index, true);

    const int blocks = 400;
    juce::AudioBuffer<float> master (2, blocks * kBlock), cue (2, blocks * kBlock);
    juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b)
    {
        juce::AudioBuffer<float> device (4, kBlock);
        device.clear();
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < kBlock; ++i) device.setSample (c, i, trackDeck ? 0.0f : signalAt ((juce::int64) b * kBlock + i, 0));
        midi.clear();
        p.processBlock (device, midi);
        for (int c = 0; c < 2; ++c)
        {
            master.copyFrom (c, b * kBlock, device, c, 0, kBlock);
            cue.copyFrom (c, b * kBlock, device, c + 2, 0, kBlock);
        }
    }
    const int masterDelay = p.getMasterOutputDelaySamples();
    std::cout << "  ..   master delay " << masterDelay << " samples; without the hold-back the cue would lead by "
              << masterDelay + (trackDeck ? 2 * PureDelay::kLatency : 0) << std::endl;
    check (cue.getMagnitude (0, cue.getNumSamples()) > 0.01f && master.getMagnitude (0, master.getNumSamples()) > 0.01f,
           "both the cue and the master carry the channel");
    const int from = 100 * kBlock, to = blocks * kBlock - 4000;
    const auto [lag, corr] = bestLag (cue, master, from, to, 2000);
    check (lag == 0 && corr > 0.999, "the cue is in time with the master: best lag " + juce::String (lag)
                                         + " samples, correlation " + juce::String (corr, 5));
    if (! trackDeck)
        check (residualDb (cue, master, from, to) < -90.0, "the cued input is the master's input, sample for sample");
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-master-alignment", {}, false);
    dir.createDirectory();
    // MA_REPEAT=n: run the own-thread insert case n times and count failures (it once
    // failed under load in a suite run).
    if (const int repeat = juce::SystemStats::getEnvironmentVariable ("MA_REPEAT", "0").getIntValue(); repeat > 0)
    {
        int failedRuns = 0;
        for (int r = 0; r < repeat; ++r)
        {
            const int before = failures;
            masterFileCase (dir, true, true);
            if (failures > before) ++failedRuns;
        }
        std::cout << "REPEAT: " << failedRuns << " of " << repeat << " runs failed" << std::endl;
        dir.deleteRecursively();
        return failedRuns == 0 ? 0 : 1;
    }
    masterFileCase (dir, false, false);
    masterFileCase (dir, false, true);
    masterFileCase (dir, true, true);
    masterFileCase (dir, true, false);
    masterFileCase (dir, true, true, 300);
    cueCase (false, dir);
    cueCase (true, dir);
    dir.deleteRecursively();
    std::cout << (failures == 0 ? "MASTER_ALIGNMENT_OK" : "MASTER_ALIGNMENT_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
